"""Local JSON/TCP bridge between the Archipelago Python client and the SPF plugin.

The bridge listens only on 127.0.0.1. Messages are newline-delimited UTF-8 JSON.
See BRIDGE_PROTOCOL.md for the C++ side of the protocol.
"""

from __future__ import annotations

import asyncio
import json
import logging
from typing import Any, TYPE_CHECKING

from .config import BRIDGE_HOST, BRIDGE_PORT, BRIDGE_PROTOCOL_VERSION

if TYPE_CHECKING:
    from .client import ETS2Context

logger = logging.getLogger("ETS2Bridge")
MAX_MESSAGE_BYTES = 64 * 1024


class LocalBridge:
    def __init__(self, context: "ETS2Context", host: str = BRIDGE_HOST, port: int = BRIDGE_PORT):
        self.context = context
        self.host = host
        self.port = port
        self.server: asyncio.AbstractServer | None = None
        self.writer: asyncio.StreamWriter | None = None
        self.connected = asyncio.Event()
        self._write_lock = asyncio.Lock()
        self._ack_waiters: dict[str, asyncio.Future[bool]] = {}

    async def start(self) -> None:
        self.server = await asyncio.start_server(
            self._handle_connection,
            host=self.host,
            port=self.port,
            limit=MAX_MESSAGE_BYTES,
        )
        sockets = self.server.sockets or []
        bound = ", ".join(str(sock.getsockname()) for sock in sockets)
        logger.info("SPF bridge listening on %s", bound)

    async def stop(self) -> None:
        self.connected.clear()
        if self.writer is not None:
            self.writer.close()
            try:
                await self.writer.wait_closed()
            except (ConnectionError, OSError):
                pass
            self.writer = None

        if self.server is not None:
            self.server.close()
            await self.server.wait_closed()
            self.server = None

        for waiter in self._ack_waiters.values():
            if not waiter.done():
                waiter.cancel()
        self._ack_waiters.clear()

    async def _send(self, payload: dict[str, Any], writer: asyncio.StreamWriter | None = None) -> None:
        target = writer or self.writer
        if target is None or target.is_closing():
            raise ConnectionError("SPF plugin is not connected")

        encoded = json.dumps(payload, separators=(",", ":"), ensure_ascii=False).encode("utf-8") + b"\n"
        if len(encoded) > MAX_MESSAGE_BYTES:
            raise ValueError("Bridge message exceeds the configured size limit")

        async with self._write_lock:
            target.write(encoded)
            await target.drain()

    async def _handle_connection(
        self,
        reader: asyncio.StreamReader,
        writer: asyncio.StreamWriter,
    ) -> None:
        peer = writer.get_extra_info("peername")
        logger.info("SPF plugin connected from %s; waiting for hello", peer)

        # Only one ETS2 plugin instance should control this bridge at a time.
        previous = self.writer
        if previous is not None and previous is not writer and not previous.is_closing():
            previous.close()
        self.writer = writer
        self.connected.clear()

        try:
            while not reader.at_eof():
                line = await reader.readline()
                if not line:
                    break
                if len(line) > MAX_MESSAGE_BYTES:
                    raise ValueError("Incoming bridge message is too large")

                try:
                    message = json.loads(line.decode("utf-8"))
                except (UnicodeDecodeError, json.JSONDecodeError) as exc:
                    logger.warning("Ignoring malformed SPF bridge message: %s", exc)
                    continue

                if not isinstance(message, dict):
                    logger.warning("Ignoring SPF bridge message that is not a JSON object")
                    continue

                await self._handle_message(message, writer)
        except (ConnectionError, OSError, asyncio.IncompleteReadError):
            logger.info("SPF plugin connection closed")
        except Exception:
            logger.exception("Error while handling SPF bridge connection")
        finally:
            if self.writer is writer:
                self.writer = None
                self.connected.clear()
            writer.close()
            try:
                await writer.wait_closed()
            except (ConnectionError, OSError):
                pass
            logger.info("SPF bridge client disconnected")

    async def _handle_message(self, message: dict[str, Any], writer: asyncio.StreamWriter) -> None:
        kind = message.get("type")

        if kind == "hello":
            version = message.get("protocol")
            if version != BRIDGE_PROTOCOL_VERSION:
                logger.error("SPF bridge protocol mismatch: plugin=%r client=%r", version, BRIDGE_PROTOCOL_VERSION)
                await self._send({
                    "type": "bridge_error",
                    "reason": "protocol_version_mismatch",
                    "expected": BRIDGE_PROTOCOL_VERSION,
                }, writer)
                writer.close()
                return

            self.connected.set()
            await self._send({
                "type": "welcome",
                "protocol": BRIDGE_PROTOCOL_VERSION,
                "game": self.context.game,
                "archipelago_connected": self.context.is_archipelago_connected,
                "session_id": self.context.session_id,
                "city_discovery_radius": int(self.context.city_discovery_radius),
                "delivery_location_count": int(self.context.delivery_location_count),
                "player_name": self.context.player_name,
            }, writer)
            logger.info("SPF plugin handshake completed")
            return

        if not self.connected.is_set() or writer is not self.writer:
            logger.warning("Ignoring SPF message before successful bridge handshake")
            return

        if kind == "item_ack":
            index = message.get("index")
            session_id = message.get("session_id")
            if not isinstance(index, int) or not isinstance(session_id, str):
                logger.warning("Ignoring malformed item acknowledgement")
                return
            key = f"{session_id}:{index}"
            waiter = self._ack_waiters.get(key)
            if waiter is not None and not waiter.done():
                waiter.set_result(bool(message.get("applied", True)))
            return

        if kind == "location_check":
            event_id = str(message.get("event_id", ""))
            try:
                accepted, location_id = await self.context.queue_location_check(message)
                await self._send({
                    "type": "location_ack",
                    "event_id": event_id,
                    "accepted": accepted,
                    "location_id": location_id,
                }, writer)
            except (ValueError, KeyError) as exc:
                logger.warning("Rejected location check from SPF plugin: %s", exc)
                await self._send({
                    "type": "location_ack",
                    "event_id": event_id,
                    "accepted": False,
                    "error": str(exc),
                }, writer)
            return

        if kind == "goal_complete":
            event_id = str(message.get("event_id", ""))
            await self.context.mark_goal_complete()
            await self._send({"type": "goal_ack", "event_id": event_id, "accepted": True}, writer)
            return

        if kind == "ping":
            await self._send({"type": "pong"}, writer)
            return

        logger.warning("Unknown SPF bridge message type: %r", kind)

    async def send_settings(self) -> None:
        """Push current slot settings to an already-connected SPF plugin."""

        if not self.connected.is_set() or self.writer is None:
            return

        await self._send({
            "type": "settings",
            "session_id": self.context.session_id,
            "city_discovery_radius": int(self.context.city_discovery_radius),
            "delivery_location_count": int(self.context.delivery_location_count),
            "player_name": self.context.player_name,
        })

    async def send_item_and_wait(self, payload: dict[str, Any]) -> None:
        """Send one item reliably; retry after disconnect/timeout until C++ acknowledges it."""
        session_id = str(payload["session_id"])
        index = int(payload["index"])
        ack_key = f"{session_id}:{index}"

        while not self.context.exit_event.is_set():
            await self.connected.wait()
            if self.context.exit_event.is_set():
                return

            loop = asyncio.get_running_loop()
            waiter: asyncio.Future[bool] = loop.create_future()
            self._ack_waiters[ack_key] = waiter

            try:
                await self._send(payload)
                applied = await asyncio.wait_for(asyncio.shield(waiter), timeout=10.0)
                if not applied:
                    raise RuntimeError(f"SPF plugin rejected item {index}; it will be retried")
                return
            except (asyncio.TimeoutError, ConnectionError, OSError, RuntimeError) as exc:
                logger.warning("Item %s not acknowledged yet (%s); retrying", index, exc)
                await asyncio.sleep(1.0)
            finally:
                current = self._ack_waiters.get(ack_key)
                if current is waiter:
                    self._ack_waiters.pop(ack_key, None)
                if not waiter.done():
                    waiter.cancel()
