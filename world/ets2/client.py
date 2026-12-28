"""Archipelago client for Euro Truck Simulator 2.

This module is intended to live inside an Archipelago source checkout, under
worlds/ets2/. It uses Archipelago's CommonClient implementation for the
WebSocket protocol, reconnects, connection parsing, and launcher-compatible UI.
"""

from __future__ import annotations

import argparse
import asyncio
import hashlib
import json
import logging
import os
import sys
from pathlib import Path
from typing import Any, Iterable

# CommonClient imports are intentionally from the Archipelago checkout. This
# client is not a standalone replacement for CommonClient's protocol stack.
from CommonClient import (
    ClientCommandProcessor,
    CommonContext,
    get_base_parser,
    gui_enabled,
    handle_url_arg,
    logger,
    server_loop,
)
from NetUtils import ClientStatus, NetworkItem

from .bridge import LocalBridge
from .cities import BASE_GAME_CITIES, DELIVERY_CITY_GOAL_LOCATION_PREFIX
from .config import (
    GAME_NAME,
    ITEM_KIND_BY_NAME,
    MAX_SAFE_LOCATION_ID,
    STATE_DIRECTORY_NAME,
    STATE_FILE_NAME,
)


class DurableStateStore:
    """Small atomic JSON store for item cursor, pending checks, and goal state."""

    def __init__(self) -> None:
        if os.name == "nt" and os.environ.get("LOCALAPPDATA"):
            base = Path(os.environ["LOCALAPPDATA"]) / "Archipelago"
        else:
            base = Path.home() / ".archipelago"
        self.path = base / STATE_DIRECTORY_NAME / STATE_FILE_NAME
        self.data: dict[str, Any] = {"version": 1, "sessions": {}}
        self._load()

    def _load(self) -> None:
        try:
            if self.path.is_file():
                loaded = json.loads(self.path.read_text(encoding="utf-8"))
                if isinstance(loaded, dict) and isinstance(loaded.get("sessions"), dict):
                    self.data = loaded
        except (OSError, json.JSONDecodeError) as exc:
            logger.warning("Could not load ETS2 client state (%s); starting with an empty state", exc)

    def save(self) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        temporary = self.path.with_suffix(self.path.suffix + ".tmp")
        temporary.write_text(json.dumps(self.data, indent=2, sort_keys=True), encoding="utf-8")
        os.replace(temporary, self.path)

    def get_session(self, key: str) -> dict[str, Any]:
        sessions = self.data.setdefault("sessions", {})
        session = sessions.setdefault(key, {
            "next_item_index": 0,
            "pending_location_ids": [],
            "goal_complete": False,
        })
        session.setdefault("next_item_index", 0)
        session.setdefault("pending_location_ids", [])
        session.setdefault("goal_complete", False)
        return session


class ETS2CommandProcessor(ClientCommandProcessor):
    def _cmd_bridge(self) -> bool:
        """Show the two connection states."""
        ctx: ETS2Context = self.ctx
        ap_state = "CONNECTED" if ctx.is_archipelago_connected else "NOT CONNECTED"
        bridge_state = "CONNECTED" if ctx.bridge.connected.is_set() else "NOT CONNECTED"

        self.output(f"Archipelago: {ap_state}")
        self.output(f"ETS2 / SPF bridge: {bridge_state}")
        self.output(f"Bridge address: {ctx.bridge.host}:{ctx.bridge.port}")
        return True

    def _cmd_goal(self) -> bool:
        """Show progress and every mandatory city selected for this seed's final goal."""
        ctx: ETS2Context = self.ctx

        if not ctx.session_state or not ctx.session_id:
            self.output("Final goal: unavailable. Connect to your Archipelago slot first.")
            return True

        try:
            id_to_name = ctx.location_names[GAME_NAME]
        except (KeyError, AssertionError, AttributeError):
            self.output("Final goal: ETS2 location data is not loaded yet.")
            return True

        # The paired internal Goal Locations are checked only for this seed's
        # selected target cities. Use them (rather than the visible reward
        # Locations) to report actual final-goal progress.
        goal_city_location_ids: dict[str, int] = {}
        for raw_location_id, raw_location_name in id_to_name.items():
            location_name = str(raw_location_name)
            if not location_name.startswith(DELIVERY_CITY_GOAL_LOCATION_PREFIX):
                continue
            city_name = location_name[len(DELIVERY_CITY_GOAL_LOCATION_PREFIX):].strip()
            if city_name in BASE_GAME_CITIES:
                try:
                    goal_city_location_ids[city_name] = int(raw_location_id)
                except (TypeError, ValueError):
                    continue

        if not goal_city_location_ids:
            self.output("Final goal: no Delivery City Goal locations were found in the ETS2 datapackage.")
            return True

        # Combine server-confirmed checks, locally queued checks and checks
        # persisted while disconnected. This makes /goal useful immediately,
        # including before pending checks have been acknowledged by the server.
        checked_ids: set[int] = set()
        for attribute_name in ("checked_locations", "locations_checked"):
            values = getattr(ctx, attribute_name, set())
            try:
                checked_ids.update(int(value) for value in values)
            except (TypeError, ValueError):
                pass

        pending_ids = ctx.session_state.get("pending_location_ids", [])
        try:
            checked_ids.update(int(value) for value in pending_ids)
        except (TypeError, ValueError):
            pass

        # The final goal is not "any N cities": it is the exact seed-selected
        # set supplied by World.fill_slot_data(). Deliveries in other cities
        # still check their normal reward Locations, but never count here.
        required_city_set = set(ctx.delivery_cities_goal_cities)
        required_cities = [
            city for city in BASE_GAME_CITIES
            if city in required_city_set
        ]
        target = max(1, int(ctx.delivery_cities_goal))
        if len(required_cities) != target:
            self.output(
                "Final goal: the target-city list is missing or inconsistent. "
                "Regenerate the seed with the updated ETS2 World and reconnect."
            )
            return True

        completed_cities = [
            city for city in required_cities
            if city in goal_city_location_ids and goal_city_location_ids[city] in checked_ids
        ]
        remaining_cities = [
            city for city in required_cities
            if city not in completed_cities
        ]

        completed_count = len(completed_cities)
        still_needed = len(remaining_cities)
        counting_modes = {
            0: "Destination city only",
            1: "Source and destination cities",
            2: "Source city only",
        }
        counting_mode = counting_modes.get(
            int(ctx.delivery_city_counting), "Unknown"
        )

        self.output("========== ETS2 FINAL GOAL ==========")
        self.output(f"Progress: {min(completed_count, target)}/{target} different cities")
        self.output(f"Counting mode: {counting_mode}")

        if still_needed == 0:
            self.output("Final goal: COMPLETED")
            self.output("=====================================")
            return True

        self.output(f"Mandatory cities still to complete: {still_needed}")
        self.output("Required cities:")
        for city in required_cities:
            status = "COMPLETED" if city in completed_cities else "REQUIRED"
            self.output(f"  [{status}] {city}")
        self.output("You must complete at least one delivery in EVERY required city listed above.")
        self.output("=====================================")
        return True

    def _cmd_ets2state(self) -> bool:
        """Show the persisted ETS2 item/check synchronization state."""
        ctx: ETS2Context = self.ctx
        state = ctx.session_state or {}
        self.output(f"Archipelago session: {ctx.session_id or 'not connected'}")
        self.output(f"Next item index to apply: {state.get('next_item_index', 0)}")
        self.output(f"Pending local location checks: {len(state.get('pending_location_ids', []))}")
        self.output(f"Goal complete: {bool(state.get('goal_complete', False))}")
        return True


class ETS2Context(CommonContext):
    command_processor = ETS2CommandProcessor
    game = GAME_NAME
    items_handling = 0b111  # own-world, remote-world, and starting-inventory items
    want_slot_data = True

    def __init__(self, server_address: str | None = None, password: str | None = None) -> None:
        super().__init__(server_address, password)
        self.bridge = LocalBridge(self)
        self.state_store = DurableStateStore()
        self.session_id: str | None = None
        self.session_key: str | None = None
        self.session_state: dict[str, Any] | None = None
        self.city_discovery_radius = 1000
        self.delivery_location_count = 2
        self.level_location_count = 36

        # Final delivery-city goal settings.
        self.delivery_cities_goal = 15
        self.delivery_city_counting = 0
        self.delivery_cities_goal_randomized = False
        self.delivery_cities_goal_cities: list[str] = []

        self._item_queue: asyncio.Queue[tuple[str, int, NetworkItem]] = asyncio.Queue()
        self._item_buffer: dict[tuple[str, int], NetworkItem] = {}
        self._item_worker_task: asyncio.Task[None] | None = None
        self._slot_status_monitor_task: asyncio.Task[None] | None = None

    @property
    def is_archipelago_connected(self) -> bool:
        return bool(self.server and self.server.socket and self.server.socket.open and self.slot is not None)

    @property
    def player_name(self) -> str:
        """Return the connected Archipelago slot name for the in-game overlay."""
        slot_id = self.slot
        if slot_id is not None:
            try:
                slot_info = self.slot_info.get(slot_id)
                slot_name = getattr(slot_info, "name", None)
                if isinstance(slot_name, str) and slot_name.strip():
                    return slot_name.strip()
            except (AttributeError, TypeError):
                pass

        # Before the Connected packet, auth is the best available fallback.
        auth_name = getattr(self, "auth", None)
        if isinstance(auth_name, str) and auth_name.strip():
            return auth_name.strip()
        return "Archipelago"

    async def server_auth(self, password_requested: bool = False) -> None:
        if password_requested and not self.password:
            await super().server_auth(password_requested)
        await self.get_username()
        await self.send_connect()

    async def connection_closed(self) -> None:
        # A later connection must establish its own seed identity from RoomInfo.
        # Do not let a previous server's seed name survive a disconnect.
        self.server_seed_name = None
        await super().connection_closed()

    def make_gui(self):
        # To rename client name
        ui_class = super().make_gui()
        ui_class.base_title = "Archipelago ETS2 Client"
        return ui_class

    def _make_session_identity(self) -> tuple[str, str]:
        # Never use a shared placeholder such as "unknown-seed". Doing so makes
        # every new seed for the same team/slot reuse the same local item cursor
        # and the same C++ progression file.
        seed = getattr(self, "server_seed_name", None)
        if not isinstance(seed, str) or not seed.strip():
            raise RuntimeError(
                "Archipelago RoomInfo has not supplied server_seed_name yet; "
                "refusing to reuse a fallback session identity"
            )

        if self.team is None or self.slot is None:
            raise RuntimeError(
                "Archipelago team/slot identity is not available in Connected"
            )

        seed = seed.strip()
        team = int(self.team)
        slot = int(self.slot)
        plain = f"{seed}|{team}|{slot}"
        digest = hashlib.sha256(plain.encode("utf-8")).hexdigest()[:24]
        return plain, digest

    def on_package(self, cmd: str, args: dict) -> None:
        """Called by CommonClient after its built-in packet processing."""
        if cmd == "Connected":
            slot_data = args.get("slot_data", {})
            if not isinstance(slot_data, dict):
                slot_data = {}

            def read_slot_int(key: str, default: int, minimum: int, maximum: int) -> int:
                try:
                    value = int(slot_data.get(key, default))
                except (TypeError, ValueError):
                    logger.warning(
                        "[ETS2 CONFIG] Invalid slot option %s; using default %s",
                        key,
                        default,
                    )
                    return default

                if not minimum <= value <= maximum:
                    logger.warning(
                        "[ETS2 CONFIG] Slot option %s=%s is outside [%s, %s]; using default %s",
                        key,
                        value,
                        minimum,
                        maximum,
                        default,
                    )
                    return default

                return value

            # Existing slot settings.
            self.city_discovery_radius = read_slot_int(
                "city_discovery_radius", 1000, 100, 5000
            )
            self.delivery_location_count = read_slot_int(
                "delivery_location_count", 2, 0, 1000
            )
            self.level_location_count = read_slot_int(
                "level_location_count", 36, 0, 150
            )

            # Final delivery-city goal settings.
            self.delivery_cities_goal = read_slot_int(
                "delivery_cities_goal", 15, 1, 1000
            )
            self.delivery_city_counting = read_slot_int(
                "delivery_city_counting", 0, 0, 2
            )

            raw_randomized = slot_data.get("delivery_cities_goal_randomized", False)
            if isinstance(raw_randomized, bool):
                self.delivery_cities_goal_randomized = raw_randomized
            elif isinstance(raw_randomized, (int, float)):
                self.delivery_cities_goal_randomized = raw_randomized != 0
            elif isinstance(raw_randomized, str):
                self.delivery_cities_goal_randomized = (
                    raw_randomized.strip().lower() in ("true", "1", "yes")
                )
            else:
                self.delivery_cities_goal_randomized = False

            raw_goal_cities = slot_data.get("delivery_cities_goal_cities", [])
            if isinstance(raw_goal_cities, list):
                selected_cities = []
                seen_cities = set()
                for raw_city in raw_goal_cities:
                    if not isinstance(raw_city, str):
                        continue
                    city = raw_city.strip()
                    if city in BASE_GAME_CITIES and city not in seen_cities:
                        selected_cities.append(city)
                        seen_cities.add(city)
                self.delivery_cities_goal_cities = selected_cities
            else:
                self.delivery_cities_goal_cities = []

            if len(self.delivery_cities_goal_cities) != self.delivery_cities_goal:
                logger.error(
                    "[ETS2 GOAL] Slot data has %s target cities, but the resolved goal is %s. "
                    "The seed must be regenerated with the updated ETS2 World.",
                    len(self.delivery_cities_goal_cities),
                    self.delivery_cities_goal,
                )

            counting_modes = {
                0: "destination only",
                1: "source + destination",
                2: "source only",
            }

            logger.info(
                "[ETS2 CONFIG] City discovery radius: %s m",
                self.city_discovery_radius,
            )
            logger.info(
                "[ETS2 CONFIG] Delivery locations: %s",
                self.delivery_location_count,
            )
            logger.info(
                "[ETS2 CONFIG] Level locations: %s",
                self.level_location_count,
            )
            logger.info(
                "[ETS2 GOAL] Required delivery cities: %s",
                self.delivery_cities_goal,
            )
            logger.info(
                "[ETS2 GOAL] Counting mode: %s (value=%s)",
                counting_modes[self.delivery_city_counting],
                self.delivery_city_counting,
            )
            logger.info(
                "[ETS2 GOAL] Randomized goal size: %s",
                self.delivery_cities_goal_randomized,
            )
            logger.info(
                "[ETS2 GOAL] Required target cities: %s",
                ", ".join(self.delivery_cities_goal_cities) or "NOT AVAILABLE",
            )

            # Clear any previous connection identity before binding this slot.
            # This prevents queued items from a previous server/seed being applied
            # while the new Connected packet is being processed.
            self.session_id = None
            self.session_key = None
            self.session_state = None
            self._item_buffer.clear()

            try:
                plain_identity, session_id = self._make_session_identity()
            except (RuntimeError, TypeError, ValueError) as exc:
                logger.error(
                    "[ETS2 SESSION] Cannot establish a unique seed identity; "
                    "item delivery is paused: %s | server_seed_name=%r | team=%r | slot=%r",
                    exc,
                    self.server_seed_name,
                    self.team,
                    self.slot,
                )
                return

            self.session_id = session_id
            self.session_key = plain_identity
            self.session_state = self.state_store.get_session(plain_identity)
            self.finished_game = bool(self.session_state.get("goal_complete", False))

            logger.info(
                "[ETS2 SESSION] Identity established | seed=%s | team=%s | slot=%s | "
                "session_key=%s | session_id=%s | next_item_index=%s",
                self.server_seed_name,
                self.team,
                self.slot,
                plain_identity,
                session_id,
                self.session_state.get("next_item_index", 0),
            )

            # Explicitly announce that the Archipelago slot/session is ready.
            logger.info("[AP SESSION] Connected to Archipelago slot")

            # Restore locally detected checks before flushing them. This is what
            # lets a check survive an Archipelago disconnect or client restart.
            self.locations_checked.update(
                int(value) for value in self.session_state.get("pending_location_ids", [])
            )
            self._remove_server_confirmed_pending(args.get("checked_locations", []))
            self._schedule(self._flush_pending_locations(), "flush ETS2 pending locations")

            # Send the resolved Archipelago slot settings to the SPF plugin.
            # This is scheduled after the session identity has been initialized.
            self._schedule(
                self.bridge.send_settings(),
                "send ETS2 slot settings",
            )

            if self.finished_game:
                self._schedule(self._send_goal_status(), "restore ETS2 goal status")

            logger.info("")
            logger.info("============================================================")
            logger.info("[ARCHIPELAGO] SUCCESSFULLY CONNECTED TO SERVER")
            logger.info("[ARCHIPELAGO] Player: %s", self.player_name)
            logger.info("[ARCHIPELAGO] Session: %s", self.session_id)
            if self.bridge.connected.is_set():
                logger.info("[ETS2 BRIDGE] SPF bridge: CONNECTED")
                logger.info("[ETS2] All connections are operational.")
            else:
                logger.warning("[ETS2 BRIDGE] SPF bridge: WAITING FOR PLUGIN")
                logger.info("Launch ETS2 with SPF Framework and enable ETS2Archipelago.")
                logger.info(
                    "Bridge address: %s:%s",
                    self.bridge.host,
                    self.bridge.port,
                )
            logger.info("============================================================")
            logger.info("")

        elif cmd == "RoomInfo":
            # Do not rely on a particular CommonClient version to expose or
            # populate server_seed_name. The RoomInfo packet is authoritative,
            # and process_server_cmd dispatches this callback before Connected.
            raw_seed_name = args.get("seed_name")
            if isinstance(raw_seed_name, str) and raw_seed_name.strip():
                self.server_seed_name = raw_seed_name.strip()
                logger.info(
                    "[ETS2 SESSION] RoomInfo received | seed_name=%s",
                    self.server_seed_name,
                )
            else:
                self.server_seed_name = None
                logger.error(
                    "[ETS2 SESSION] RoomInfo did not contain a valid seed_name; "
                    "a safe per-seed session identity cannot be created"
                )

        elif cmd == "ReceivedItems":
            self._queue_received_items(args)

        elif cmd == "RoomUpdate" and "checked_locations" in args:
            self._remove_server_confirmed_pending(args["checked_locations"])

        # CommonClient itself handles RoomInfo, Connected, ReceivedItems,
        # RoomUpdate, server reconnects, and item-list resynchronization.

    async def _monitor_archipelago_slot_connection(self) -> None:
        """Push slot-connected/disconnected transitions to the SPF plugin."""
        previous_state = self.is_archipelago_connected

        while not self.exit_event.is_set():
            await asyncio.sleep(0.5)
            current_state = self.is_archipelago_connected

            if previous_state and not current_state:
                logger.warning(
                    "[AP SESSION] Archipelago slot disconnected; updating SPF bridge state"
                )
                try:
                    await self.bridge.send_settings()
                except (ConnectionError, OSError):
                    # If the local bridge is also down, the next welcome message
                    # will carry the current connection state when it reconnects.
                    pass

            # A new Connected packet already sends settings from on_package().
            previous_state = current_state

    def _schedule(self, coroutine, task_name: str) -> None:
        task = asyncio.create_task(coroutine, name=task_name)

        def report_failure(completed: asyncio.Task) -> None:
            try:
                completed.result()
            except asyncio.CancelledError:
                pass
            except Exception:
                logger.exception("Background task failed: %s", task_name)

        task.add_done_callback(report_failure)

    def _queue_received_items(self, args: dict) -> None:
        start_index = args.get("index", 0)
        raw_items = args.get("items", [])

        if not isinstance(start_index, int) or not isinstance(raw_items, list):
            logger.error(
                "[AP ITEM] Rejected malformed ReceivedItems packet | index=%r | items_type=%s",
                start_index,
                type(raw_items).__name__,
            )
            return

        if not self.session_key or not self.session_id or self.session_state is None:
            logger.error(
                "[AP ITEM] ReceivedItems arrived without an established ETS2 session; "
                "requesting resynchronization | packet_index=%s | count=%s | seed=%r | team=%r | slot=%r",
                start_index,
                len(raw_items),
                self.server_seed_name,
                self.team,
                self.slot,
            )
            # Do not silently drop a packet that CommonClient has already
            # appended. Sync asks the server to replay the authoritative list.
            self._schedule(
                self.send_msgs([{"cmd": "Sync"}]),
                "resync ETS2 received items without session",
            )
            return

        next_index = int(self.session_state.get("next_item_index", 0))

        # CommonClient validates ReceivedItems indices and updates ctx.items_received
        # before invoking on_package. Compare the decoded entries to ensure that
        # this packet was accepted rather than rejected and answered with Sync.
        end_index = start_index + len(raw_items)
        if end_index > len(self.items_received):
            logger.warning(
                "[AP ITEM] ReceivedItems packet not yet present in CommonClient list | "
                "end_index=%s | items_received=%s",
                end_index,
                len(self.items_received),
            )
            return

        for offset, raw_item in enumerate(raw_items):
            item_index = start_index + offset
            try:
                expected = raw_item if isinstance(raw_item, NetworkItem) else NetworkItem(*raw_item)
                accepted = self.items_received[item_index]
            except (TypeError, ValueError, IndexError):
                logger.exception("[AP ITEM] Invalid item entry at index %s", item_index)
                return

            if accepted != expected:
                logger.warning(
                    "[AP ITEM] ReceivedItems entry differs from CommonClient state | index=%s",
                    item_index,
                )
                return

            self._item_queue.put_nowait((self.session_key, item_index, accepted))


        if self._item_worker_task is None or self._item_worker_task.done():
            self._item_worker_task = asyncio.create_task(self._item_worker(), name="ETS2 received item worker")

    def _item_name(self, item: NetworkItem) -> str:
        # In a ReceivedItems packet, NetworkItem.player is the SENDING player
        # (the player whose world contains the source location). The item ID,
        # however, belongs to the RECEIVING game's item namespace. This client
        # is ETS2, so always resolve it against the ETS2 datapackage.
        try:
            name = self.item_names.lookup_in_game(item.item, GAME_NAME)
            if not name.startswith("Unknown item"):
                return name
        except (KeyError, AssertionError, AttributeError):
            logger.exception(
                "[AP ITEM] Could not resolve item id %s in target game %s",
                item.item,
                GAME_NAME,
            )
        return f"Unknown item #{item.item}"

    def _item_source_details(self, item: NetworkItem) -> tuple[str, str]:
        """Resolve an item's source player and source location for in-game notifications."""
        source_player_name = ""
        source_location_name = ""
        source_game = ""

        try:
            source_slot = self.slot_info.get(int(item.player))
        except (AttributeError, TypeError, ValueError):
            source_slot = None

        if source_slot is not None:
            candidate_name = getattr(source_slot, "name", None)
            if isinstance(candidate_name, str):
                source_player_name = candidate_name.strip()

            candidate_game = getattr(source_slot, "game", None)
            if isinstance(candidate_game, str):
                source_game = candidate_game

        try:
            source_location_id = int(item.location)
        except (TypeError, ValueError):
            source_location_id = 0

        if source_location_id <= 0:
            # Archipelago uses location 0 for source-less / starting inventory items.
            source_location_name = "Inventaire initial / sans location"
        elif source_game:
            try:
                game_locations = self.location_names.get(source_game, {})
                candidate_location = game_locations.get(source_location_id)
                if candidate_location:
                    source_location_name = str(candidate_location)
            except (AttributeError, TypeError):
                pass

        return source_player_name, source_location_name

    async def _item_worker(self) -> None:
        while not self.exit_event.is_set():
            session_key, index, item = await self._item_queue.get()
            try:
                # Never grant an item from a different seed/slot into the active game.
                if session_key != self.session_key or not self.session_state or not self.session_id:
                    continue

                next_index = int(self.session_state.get("next_item_index", 0))
                if index < next_index:
                    # Duplicate retransmission of an item already acknowledged.
                    continue

                buffer_key = (session_key, index)
                self._item_buffer[buffer_key] = item

                while self.session_key == session_key and self.session_state is not None:
                    next_index = int(self.session_state.get("next_item_index", 0))
                    expected_item = self._item_buffer.pop((session_key, next_index), None)
                    if expected_item is None:
                        if index > next_index:
                            logger.warning(
                                "Item index gap: received %s but waiting for %s; requesting item resync",
                                index,
                                next_index,
                            )
                            await self.send_msgs([{"cmd": "Sync"}])
                        break

                    await self._apply_received_item(next_index, expected_item)
            finally:
                self._item_queue.task_done()

    async def _apply_received_item(self, index: int, item: NetworkItem) -> None:
        if not self.session_state or not self.session_id:
            logger.error(
                "[AP ITEM] Cannot apply item because the ETS2 session is not initialized | index=%s",
                index,
            )
            return

        item_name = self._item_name(item)
        item_kind = ITEM_KIND_BY_NAME.get(item_name)
        source_player_name, source_location_name = self._item_source_details(item)

        try:
            source_slot = self.slot_info.get(int(item.player))
        except (AttributeError, TypeError, ValueError):
            source_slot = None
        source_game = getattr(source_slot, "game", "Unknown") if source_slot else "Unknown"

        # Every item generated for the ETS2 world must have an explicit bridge
        # mapping. Do not let the C++ plugin acknowledge and permanently discard
        # an ETS2 item because a display-name lookup silently used another game.
        if item_kind is None:
            logger.error(
                "[AP ITEM] No ITEM_KIND_BY_NAME mapping for received ETS2 item; "
                "item is NOT acknowledged and the cursor is NOT advanced | "
                "item_id=%s | item_name=%r | session_id=%s | index=%s",
                int(item.item),
                item_name,
                self.session_id,
                index,
            )
            await self.send_msgs([{"cmd": "Sync"}])
            await asyncio.sleep(0.5)
            return

        payload = {
            "type": "received_item",
            "protocol": 1,
            "session_id": self.session_id,
            "index": index,
            "item_id": int(item.item),
            "item_name": item_name,
            "item_kind": item_kind,
            "source_player": int(item.player),
            "source_location": int(item.location),
            "source_player_name": source_player_name,
            "source_location_name": source_location_name,
            "flags": int(item.flags),
        }

        # The cursor advances only after the SPF plugin acknowledges that it
        # has durably processed this exact (session_id, index) pair. On a bridge
        # disconnect or process restart the item is replayed, never silently lost.
        await self.bridge.send_item_and_wait(payload)

        self.session_state["next_item_index"] = index + 1
        self.state_store.save()


    def _location_name_to_id(self, name: str) -> int:
        if not isinstance(name, str) or not name.strip():
            raise ValueError("location_name must be a non-empty string")

        try:
            id_to_name = self.location_names[GAME_NAME]
        except (KeyError, AssertionError) as exc:
            raise KeyError(f"No location datapackage loaded for {GAME_NAME!r}") from exc

        wanted = name.strip().casefold()
        for location_id, location_name in id_to_name.items():
            if str(location_name).casefold() == wanted:
                return int(location_id)
        raise KeyError(f"Unknown ETS2 location name: {name!r}")

    def _validate_location_id(self, value: Any) -> int:
        if isinstance(value, bool) or not isinstance(value, int):
            raise ValueError("location_id must be an integer")
        if value <= 0 or value > MAX_SAFE_LOCATION_ID:
            raise ValueError("location_id is outside the supported Archipelago ID range")

        # Ensure the ID belongs to this game's local datapackage.
        try:
            if value not in self.location_names[GAME_NAME]:
                raise ValueError(f"Location ID {value} is not in the ETS2 datapackage")
        except KeyError as exc:
            raise KeyError(f"No location datapackage loaded for {GAME_NAME!r}") from exc
        return value

    async def queue_location_check(self, message: dict) -> tuple[bool, int]:
        if not self.session_key or self.session_state is None:
            raise ValueError("The client has not connected to an Archipelago slot yet")

        if "location_id" in message:
            location_id = self._validate_location_id(message["location_id"])
        else:
            location_id = self._location_name_to_id(message.get("location_name"))

        pending = set(int(value) for value in self.session_state.get("pending_location_ids", []))
        already_pending = location_id in pending
        already_checked = location_id in self.checked_locations

        if not already_checked:
            pending.add(location_id)
            self.session_state["pending_location_ids"] = sorted(pending)
            self.state_store.save()
            self.locations_checked.add(location_id)

            if self.is_archipelago_connected:
                await self.check_locations([location_id])

        # A duplicate is still an accepted, idempotent event: acknowledge it
        # to SPF so the plugin does not keep retrying the same event forever.
        return True, location_id

    def _remove_server_confirmed_pending(self, location_ids: Iterable[int]) -> None:
        if not self.session_state:
            return
        confirmed = {int(value) for value in location_ids}
        if not confirmed:
            return
        pending = set(int(value) for value in self.session_state.get("pending_location_ids", []))
        updated = pending - confirmed
        if updated != pending:
            self.session_state["pending_location_ids"] = sorted(updated)
            self.state_store.save()

    async def _flush_pending_locations(self) -> None:
        if not self.session_state or not self.is_archipelago_connected:
            return

        pending = {int(value) for value in self.session_state.get("pending_location_ids", [])}
        if not pending:
            return

        self.locations_checked.update(pending)
        newly_sent = await self.check_locations(pending)
        logger.info("Resubmitted %s pending ETS2 location checks", len(newly_sent))

    async def mark_goal_complete(self) -> None:
        if not self.session_state:
            raise ValueError("The client has not connected to an Archipelago slot yet")

        self.session_state["goal_complete"] = True
        self.state_store.save()
        self.finished_game = True

        if self.is_archipelago_connected:
            await self._send_goal_status()

    async def _send_goal_status(self) -> None:
        if self.is_archipelago_connected:
            await self.send_msgs([{"cmd": "StatusUpdate", "status": ClientStatus.CLIENT_GOAL}])
            logger.info("Sent goal completion status to Archipelago")


async def _main(argv: list[str] | None = None) -> None:
    parser = get_base_parser(description=f"{GAME_NAME} Archipelago client")
    parser.add_argument("--name", default=None, help="Archipelago slot/player name")
    parser.add_argument("url", nargs="?", help="Optional archipelago:// connection URI")
    args = parser.parse_args(argv)
    args = handle_url_arg(args, parser=parser)

    context = ETS2Context(args.connect, args.password)
    context.auth = args.name

    await context.bridge.start()
    context._item_worker_task = asyncio.create_task(context._item_worker(), name="ETS2 received item worker")
    context._slot_status_monitor_task = asyncio.create_task(
        context._monitor_archipelago_slot_connection(),
        name="ETS2 Archipelago slot status monitor",
    )

    logger.info("ETS2 Archipelago client started")
    logger.info("Waiting for SPF plugin on %s:%s", context.bridge.host, context.bridge.port)

    if context.server_address:
        context.server_task = asyncio.create_task(server_loop(context), name="Archipelago server loop")
    else:
        logger.info("No server address supplied. Use /connect host:port in the client window.")

    try:
        if gui_enabled:
            context.run_gui()
        context.run_cli()

        await context.exit_event.wait()
    finally:
        if context._slot_status_monitor_task is not None:
            context._slot_status_monitor_task.cancel()
            try:
                await context._slot_status_monitor_task
            except asyncio.CancelledError:
                pass
        await context.bridge.stop()
        await context.shutdown()


def run_client_process(*args: str) -> None:
    """Entry point used by the Archipelago Launcher component."""
    try:
        import colorama
        colorama.just_fix_windows_console()
    except ImportError:
        colorama = None

    asyncio.run(_main(list(args)))

    if colorama is not None:
        colorama.deinit()


if __name__ == "__main__":
    logging.getLogger().setLevel(logging.INFO)
    run_client_process(*sys.argv[1:])
