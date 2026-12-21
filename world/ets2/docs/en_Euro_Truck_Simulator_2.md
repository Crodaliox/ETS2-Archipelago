# Euro Truck Simulator 2

This is an early developer prototype of an Archipelago integration for **Euro Truck Simulator 2**.

The long-term goal is to turn ETS2 career progression into an Archipelago multiworld: deliveries,
city discoveries, level milestones, and vehicle purchases can become checks, while received items
can unlock or expand gameplay opportunities.

## Current prototype scope

This initial World is intentionally small. It contains:

- one starting region: `Career`;
- two temporary test checks: `Test Delivery 1` and `Test Delivery 2`;
- two progression items: `Temporary Quick Job` and `Permanent Quick Job`;
- a goal requiring both items.

The two test checks are placeholders used to verify Archipelago generation and client networking.
They are **not** the final delivery-location design. The final number and names of checks will be
based on the actual ETS2 progression rules and the generated slot options.

## Client and game integration status

The Python client and its local TCP bridge are separate from this World. At this stage, the C++ SPF
plugin does not yet implement the TCP bridge protocol, so items cannot yet be applied to ETS2 and
live game events cannot yet be reported as checks.

This World should be treated as a developer test package, not a finished playable release.
