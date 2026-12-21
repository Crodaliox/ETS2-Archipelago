# ETS2 SPF ↔ Archipelago client bridge protocol

The Python client opens a TCP server on `127.0.0.1:39821`. The SPF plugin connects to it. The bridge is loopback-only and uses UTF-8 JSON, one JSON object per line, with a maximum line size of 64 KiB.

All messages are JSON objects with a `type` property. Protocol version is currently `1`.

## Handshake

SPF → Python:

```json
{"type":"hello","protocol":1}
```

Python → SPF:

```json
{"type":"welcome","protocol":1,"game":"Euro Truck Simulator 2","archipelago_connected":true,"session_id":"..."}
```

The client must not send gameplay messages until it receives `welcome`.

## Delivering Archipelago items (Python → SPF)

```json
{
  "type":"received_item",
  "protocol":1,
  "session_id":"session-hash",
  "index":12,
  "item_id":123456,
  "item_name":"Temporary Quick Job",
  "item_kind":"temporary_quick_job",
  "source_player":2,
  "source_location":12345,
  "flags":0
}
```

SPF must process each `(session_id, index)` at most once and persist its own processed-item cursor/deduplication records. After the item has been applied durably (or deliberately ignored as an item not supported by this game), SPF sends:

```json
{"type":"item_ack","session_id":"session-hash","index":12,"applied":true}
```

The Python client advances its persisted Archipelago `ReceivedItems` cursor only after this acknowledgement. If the connection drops before the acknowledgement, it resends the same item. Therefore C++ handling must be idempotent by `(session_id, index)`; this is an at-least-once delivery protocol with acknowledgement, not an unsafe fire-and-forget message.

`source_player` and `source_location` may be `0` for server/admin/starting-inventory items. Do not reject an item because either field is zero. Duplicate item names/IDs are valid; `index` is the unique receipt identifier.

## Reporting a location check (SPF → Python)

Prefer a location name from the ETS2 world's datapackage:

```json
{"type":"location_check","event_id":"delivery-00042","location_name":"Delivery 42"}
```

Alternatively, after the world IDs are fixed, SPF may send the numeric ID:

```json
{"type":"location_check","event_id":"delivery-00042","location_id":123456}
```

Python → SPF:

```json
{"type":"location_ack","event_id":"delivery-00042","accepted":true,"location_id":123456}
```

The Python client persists pending location IDs before acknowledging the event to SPF. It sends pending checks to Archipelago when connected and removes them from its local pending set after the server confirms them. SPF should also retain and resend unacknowledged event IDs if the Python client is not running when a game event occurs.

## Goal complete (SPF → Python)

```json
{"type":"goal_complete","event_id":"goal-1"}
```

Python persists goal completion and sends Archipelago `StatusUpdate(CLIENT_GOAL)` immediately or after the next reconnection, then acknowledges:

```json
{"type":"goal_ack","event_id":"goal-1","accepted":true}
```

## Keepalive

SPF → Python:

```json
{"type":"ping"}
```

Python → SPF:

```json
{"type":"pong"}
```
