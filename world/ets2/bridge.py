"""Local JSON/TCP bridge between the Archipelago Python client and the SPF plugin.

The bridge listens only on 127.0.0.1. Messages are newline-delimited UTF-8 JSON.
See BRIDGE_PROTOCOL.md for the C++ side of the protocol.
"""

from __future__ import annotations

import asyncio
import json
import logging
from typing import Any, TYPE_CHECKING

from CommonClient import logger as ap_console_logger

from .config import BRIDGE_HOST, BRIDGE_PORT, BRIDGE_PROTOCOL_VERSION
from .locations import (
    DELIVERY_CITY_GOAL_LOCATION_ID_BY_REWARD_ID,
    DELIVERY_CITY_NAME_BY_REWARD_ID,
)

if TYPE_CHECKING:
    from .client import ETS2Context

logger = logging.getLogger("ETS2Bridge")
MAX_MESSAGE_BYTES = 64 * 1024


def _delivery_city_goal_settings(context: "ETS2Context") -> dict[str, Any]:
    """Return the resolved per-seed delivery-city goal settings for SPF."""
    try:
        goal = int(getattr(context, "delivery_cities_goal", 15))
    except (TypeError, ValueError):
        goal = 15
    if not 1 <= goal <= 1000:
        goal = 15

    try:
        counting_mode = int(getattr(context, "delivery_city_counting", 0))
    except (TypeError, ValueError):
        counting_mode = 0
    if counting_mode not in (0, 1, 2):
        counting_mode = 0

    return {
        "delivery_cities_goal": goal,
        # 0 = destination, 1 = source + destination, 2 = source.
        "delivery_city_counting": counting_mode,
        "delivery_cities_goal_randomized": bool(
            getattr(context, "delivery_cities_goal_randomized", False)
        ),
        "delivery_cities_goal_cities": list(
            getattr(context, "delivery_cities_goal_cities", [])
        ),
    }


def _log_delivery_city_goal(context: "ETS2Context") -> None:
    settings = _delivery_city_goal_settings(context)
    modes = {
        0: "destination only",
        1: "source and destination",
        2: "source only",
    }
    randomized = " (randomized for this seed)" if settings["delivery_cities_goal_randomized"] else ""
    logger.info(
        "[ETS2 GOAL] Complete deliveries in %s different cities | counting=%s%s",
        settings["delivery_cities_goal"],
        modes[settings["delivery_city_counting"]],
        randomized,
    )
    logger.info(
        "[ETS2 GOAL] Mandatory target cities: %s",
        ", ".join(settings["delivery_cities_goal_cities"]) or "NOT AVAILABLE",
    )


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
        logger.info("============================================================")
        logger.info("[ETS2 BRIDGE] LOCAL BRIDGE STARTED")
        sockets = self.server.sockets or []
        bound = ", ".join(str(sock.getsockname()) for sock in sockets)
        logger.info("[ETS2 BRIDGE] Listening on: %s", bound)
        logger.info("[ETS2 BRIDGE] Waiting for the Euro Truck Simulator 2 SPF plugin.")
        logger.info("")
        logger.info("[ETS2 BRIDGE] TO CONNECT ETS2:")
        logger.info("1. Keep this Archipelago client running.")
        logger.info("2. Launch Euro Truck Simulator 2 with SPF Framework.")
        logger.info("3. Make sure the ETS2Archipelago plugin is enabled in the Plugins tab.")
        logger.info("4. The plugin will automatically connect to %s:%s.", self.host, self.port)
        logger.info("To verify the connection, enter /bridge in the Archipelago client console.")
        logger.info("============================================================")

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

    def cancel_pending_items_for_session(self, session_id: str) -> None:
        """Wake in-flight item sends when the player switches to another local run."""
        prefix = f"{session_id}:"
        cancelled = 0
        for key, waiter in list(self._ack_waiters.items()):
            if key.startswith(prefix) and not waiter.done():
                waiter.cancel()
                cancelled += 1

        if cancelled:
            logger.info(
                "[ETS2 BRIDGE] Cancelled %s pending item ACK waiter(s) for inactive run %s",
                cancelled,
                session_id,
            )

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
                    raise ValueError("Incoming SPF bridge message is too large")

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
            was_current_connection = self.writer is writer
            if was_current_connection:
                self.writer = None
                self.connected.clear()

            writer.close()
            try:
                await writer.wait_closed()
            except (ConnectionError, OSError):
                pass

            if was_current_connection:
                logger.warning("[ETS2 BRIDGE] SPF PLUGIN DISCONNECTED")
                logger.info("[ETS2 BRIDGE] Waiting for ETS2 to reconnect.")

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

            slot_connected = self.context.is_archipelago_connected
            goal_settings = _delivery_city_goal_settings(self.context)
            if not slot_connected:
                # Never reuse target cities from a previous Archipelago slot.
                goal_settings["delivery_cities_goal_cities"] = []

            await self._send({
                "type": "welcome",
                "protocol": BRIDGE_PROTOCOL_VERSION,
                "game": self.context.game,
                "archipelago_connected": slot_connected,
                "session_id": self.context.session_id if slot_connected else None,
                "city_discovery_radius": int(self.context.city_discovery_radius),
                "delivery_location_count": int(self.context.delivery_location_count),
                "level_location_count": int(self.context.level_location_count),
                **goal_settings,
                "player_name": self.context.player_name,
            }, writer)
            self.connected.set()
            logger.info("============================================================")
            logger.info("[ETS2 BRIDGE] BRIDGE CONNECTED SUCCESSFULLY")
            logger.info("[ETS2 BRIDGE] SPF plugin connected at %s:%s.", self.host, self.port)
            if self.context.is_archipelago_connected:
                logger.info("[ETS2 BRIDGE] Archipelago server: CONNECTED")
                _log_delivery_city_goal(self.context)
                logger.info("[ETS2 BRIDGE] ETS2 and Archipelago can now communicate.")
            else:
                logger.warning("[ETS2 BRIDGE] The ETS2 plugin is connected, but no Archipelago slot is connected.")
                logger.info("Use /connect host:port to connect to your Archipelago server.")
            logger.info("============================================================")
            return

        if not self.connected.is_set() or writer is not self.writer:
            logger.warning("Ignoring SPF message before successful bridge handshake")
            return

        if kind == "log":
            # Display exactly one SPF status in the Archipelago console:
            # the local bridge is connected, but the Archipelago slot is not
            # connected yet. All other SPF log messages are intentionally hidden.
            log_message = message.get("message", "")
            expected_message = (
                "[AP SESSION] Local bridge connected; waiting for an Archipelago slot"
            )
            if log_message != expected_message:
                return

            raw_level = message.get("level", "warning")
            level = raw_level.strip().lower() if isinstance(raw_level, str) else "warning"
            display_message = (
                "[SPF] Local bridge from the SPF ETS2 plugin to Archipelago is "
                "connected. Waiting for an Archipelago slot."
            )
            if level in ("warning", "warn"):
                ap_console_logger.warning(display_message)
            elif level in ("error", "critical"):
                ap_console_logger.error(display_message)
            else:
                ap_console_logger.info(display_message)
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

                # Every Delivery City reward Location is checked and awards its
                # normal item, regardless of the final-goal target set.
                # Only a city selected for this seed also checks its internal
                # companion Location and awards the Delivery City Completed token.
                goal_city = DELIVERY_CITY_NAME_BY_REWARD_ID.get(location_id)
                required_goal_cities = set(self.context.delivery_cities_goal_cities)
                goal_location_id = DELIVERY_CITY_GOAL_LOCATION_ID_BY_REWARD_ID.get(location_id)
                if goal_location_id is not None and goal_city in required_goal_cities:
                    goal_accepted, _ = await self.context.queue_location_check({
                        "location_id": goal_location_id
                    })
                    if not goal_accepted:
                        raise ValueError(
                            f"Could not queue internal Delivery City Goal Location {goal_location_id}"
                        )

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
        slot_connected = self.context.is_archipelago_connected
        goal_settings = _delivery_city_goal_settings(self.context)
        if not slot_connected:
            goal_settings["delivery_cities_goal_cities"] = []

        await self._send({
            "type": "settings",
            "archipelago_connected": slot_connected,
            "session_id": self.context.session_id if slot_connected else None,
            "city_discovery_radius": int(self.context.city_discovery_radius),
            "delivery_location_count": int(self.context.delivery_location_count),
            "level_location_count": int(self.context.level_location_count),
            **goal_settings,
            "player_name": self.context.player_name,
        })
        _log_delivery_city_goal(self.context)

    async def send_item_and_wait(self, payload: dict[str, Any]) -> bool:
        """Send one item reliably, stopping retries if its local run is no longer active."""
        session_id = str(payload["session_id"])
        index = int(payload["index"])
        ack_key = f"{session_id}:{index}"

        while not self.context.exit_event.is_set():
            # An in-flight item belongs to the run that queued it. Never retry it
            # after /ets2run has selected a different run.
            if self.context.session_id != session_id:
                return False

            try:
                # Poll the connection event so a run switch can cancel this
                # send even while the SPF plugin is disconnected.
                await asyncio.wait_for(self.connected.wait(), timeout=0.5)
            except asyncio.TimeoutError:
                continue

            if self.context.exit_event.is_set() or self.context.session_id != session_id:
                return False

            loop = asyncio.get_running_loop()
            waiter: asyncio.Future[bool] = loop.create_future()
            self._ack_waiters[ack_key] = waiter

            try:
                if self.context.session_id != session_id:
                    return False

                await self._send(payload)
                applied = await asyncio.wait_for(asyncio.shield(waiter), timeout=10.0)

                if self.context.session_id != session_id:
                    return False
                if not applied:
                    raise RuntimeError(f"SPF plugin rejected item {index}; it will be retried")
                return True
            except asyncio.CancelledError:
                # Run switches cancel the old session's waiter. Shutdown remains
                # a normal cancellation; callers will discard the stale queue item.
                if self.context.session_id != session_id or self.context.exit_event.is_set():
                    return False
                raise
            except (asyncio.TimeoutError, ConnectionError, OSError, RuntimeError) as exc:
                if self.context.session_id != session_id:
                    return False
                logger.warning("Item %s not acknowledged yet (%s); retrying", index, exc)
                await asyncio.sleep(1.0)
            finally:
                current = self._ack_waiters.get(ack_key)
                if current is waiter:
                    self._ack_waiters.pop(ack_key, None)
                if not waiter.done():
                    waiter.cancel()

        return False
