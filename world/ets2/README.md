# Euro Truck Simulator 2 – Archipelago client (initial implementation)

This is the **client** part of the ETS2 Archipelago integration. It is designed to follow Archipelago's "Adding Games" client requirements and to run as a Launcher component inside an Archipelago source checkout.

It deliberately uses Archipelago's own `CommonClient.py` and `server_loop` rather than implementing a second WebSocket client. That gives it the project's existing WebSocket connection handling (including `ws://` and `wss://`), reconnect logic, slot authentication, saved last-server address, and network packet processing.

## Files

- `client.py`: `CommonContext` subclass, item/check/goal handling and CLI/GUI startup.
- `bridge.py`: loopback TCP server for communication with the SPF C++ plugin.
- `config.py`: game name, bridge endpoint, item name-to-kind mapping, and durable state path configuration.
- `components.py`: Archipelago Launcher component registration.
- `BRIDGE_PROTOCOL.md`: exact JSON messages required on the C++ side.

## Installation inside Archipelago

This client is intended to become part of the future ETS2 world package. In an Archipelago source checkout, create the future game package folder, for example:

```text
Archipelago/
  worlds/
    ets2/
      __init__.py          # the ETS2 World implementation will live here
      components.py
      client.py
      bridge.py
      config.py
```

Copy the four Python files into `worlds/ets2/`. The eventual `worlds/ets2/__init__.py` must import the Launcher component module, for example:

```python
from . import components
```

The future World implementation must use the exact game name configured in `config.py`. Its item table must include the exact names `Temporary Quick Job` and `Permanent Quick Job` (or we must update `ITEM_KIND_BY_NAME` to match the final item names):

```python
game = "Euro Truck Simulator 2"
```

The client can be tested independently for syntax, but it cannot authenticate as an ETS2 slot until the ETS2 World package and its datapackage are installed in the same Archipelago checkout and a room has been generated with that game name.

## How to launch

After the ETS2 World package is loaded by Archipelago, the Launcher will show **Euro Truck Simulator 2 Client**. It supports WebHost `archipelago://` slot links.

It can also be started manually from the Archipelago checkout:

```bash
python -m worlds.ets2.world --connect ws://127.0.0.1:38281 --name "PlayerName"
```

Or start without a connection argument and enter this in the client console:

```text
/connect host:port
```

The port is part of the connection address and can be changed with `/connect` at any time. The common client stores the last server address using Archipelago's standard client settings.

## Protocol behavior implemented

### WebSocket, reconnect and port handling

Delegated to `CommonClient.server_loop`. The client accepts connection addresses with a port and uses the Archipelago common connection flow rather than a custom protocol implementation.

### Item receipt and resynchronization

- Requests all item categories with `items_handling = 0b111` (own-world, remote-world, and starting-inventory items).
- Uses `ReceivedItems` and its absolute `index`.
- Persists the next item index per seed/team/slot.
- Sends each item to SPF in order and advances the cursor only after an SPF acknowledgement.
- Does not use source player/location as required fields; zero values are accepted.
- Repeated copies are distinct because each received copy has a different index.
- If the bridge is disconnected, item delivery pauses and retries after SPF reconnects.

**Important C++ requirement:** SPF must acknowledge each received item only after applying it durably (or deciding that the item is unsupported). It must deduplicate `(session_id, index)`. This makes retries safe if the TCP connection drops after application but before the acknowledgement.

### Location checks

SPF sends a `location_check` message using a datapackage location name or ID. Python persists the ID before acknowledging the event to SPF. It sends checks when connected and resubmits pending checks after reconnection/restart. Server-confirmed checks are removed from the local pending set.

For checks that occur while the Python client itself is not running, SPF should keep a local event queue and resend those events after reconnecting to the bridge. The Python client cannot persist an event it never received.

### Goal completion

SPF sends `goal_complete`. Python persists it and sends `StatusUpdate(CLIENT_GOAL)`. If disconnected, the status is sent after the next Archipelago connection.

## Local state file

The client stores synchronization data outside the Archipelago source tree:

- Windows: `%LOCALAPPDATA%/Archipelago/ETS2Archipelago/client_state.json`
- Other platforms: `~/.archipelago/ETS2Archipelago/client_state.json`

The file contains per-seed/team/slot item cursors, pending location IDs, and goal state. It contains no password.

## Current scope and next integration tasks

This is the Archipelago client and Launcher integration layer. The ETS2 `World` package is a separate required part of a complete new game, as stated in the official guide. It still needs its item/location ID tables, generation rules, options, regions, item pool, completion condition, and setup/game-info documentation.

The current SPF plugin also needs the TCP client side of `BRIDGE_PROTOCOL.md`:

1. Connect to `127.0.0.1:39821` and send the `hello` message.
2. Receive `received_item` messages and apply them to the existing temporary/permanent Quick Job counters (and future item types).
3. Persist processed `(session_id, index)` values and send `item_ack`.
4. Send `location_check` messages for game events, retaining/retrying them until `location_ack`.
5. Send `goal_complete` when the game goal is reached.

Until that C++ bridge code is implemented, the Python client can connect to an Archipelago room and listen for items, but item delivery will remain waiting for an SPF acknowledgement.

## Validation

The files are syntax-checked with Python's compiler. Full runtime testing requires the official Archipelago source tree (for `CommonClient`, `NetUtils`, and `worlds.LauncherComponents`), the future ETS2 World package, and the C++ bridge implementation.
