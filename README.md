# ETS2 Archipelago

An automatic **Euro Truck Simulator 2 (ETS2) integration for Archipelago**, the multiworld randomizer.

The project is a development prototype (`world_version: 0.1.0`). Once the Archipelago client and the native SPF plugin are running, the integration automatically reports supported in-game events as Archipelago Location checks and applies incoming Archipelago items in ETS2. Players do not need to trigger checks or claim rewards manually.

> **Prototype notice:** This project relies on ETS2 memory signatures and game-specific behavior. It may stop working after an ETS2 update. Back up your ETS2 profile before using it.

## Features

### Automatic Location checks

The SPF plugin monitors ETS2 through SPF telemetry, Game World data, and hooks. The following events are reported automatically:

| Location pattern | Trigger | Configuration |
| --- | --- | --- |
| `Delivery N` | A completed delivery. The counter advances during the Archipelago session. | `delivery_location_count`: 0–1000; default `2`. Locations are numbered from `Delivery 1`. |
| `City Discovered: <City>` | The truck enters the configured horizontal proximity radius around a supported city centre. | `city_discovery_radius`: 100–5000 metres; default `1000`. This is independent of ETS2's own city-discovery flag and popup. |
| `Delivery City: <City>` | The first completed delivery associated with a supported city. | One check per supported city and Archipelago session. The source/destination counting mode is configurable. |
| `Level Reached: N` | ETS2 reports that the player has reached a new level. | `level_location_count`: 0–150; default `36`. |

The city-related checks use the **76 base-game cities** listed by the World. Map-DLC cities are not included. Proximity discovery and first-delivery checks are separate: driving near a city can trigger its discovery check, while a delivery triggers its delivery-city check.

### Items applied automatically

- **Temporary Quick Job** — adds one temporary Quick Job slot. One available temporary slot is consumed when a new mission starts.
- **Permanent Quick Job** — adds one permanent Quick Job slot. Permanent slots are not consumed when a mission starts.

  The plugin limits the number of Quick Job offers displayed to the sum of permanent slots and unused temporary slots. If no Quick Job item has been received, the display limit is zero.

- **22 model-specific trucks** — the plugin waits until the game world is ready and no mission is active, enables developer cheats when required, runs `cheat truck <truck_id>`, and then issues the profile `save` command. The reward remains queued until the save command is accepted.

  Supported models:
  - **DAF:** DAF 2021, DAF XD, DAF XF Electric, DAF XF Euro 6
  - **Iveco:** Iveco Hi-Way, Iveco S-Way
  - **MAN:** MAN TGX 2020, MAN TGX Euro 6
  - **Mercedes-Benz:** Actros 2014
  - **Renault:** E-Tech T, Magnum, Premium, T
  - **Scania:** R, R 2016, S 2016, S 2024, Streamline
  - **Volvo:** FH16, FH16 2012, FH 2021, FH 2024

- **Skill upgrades** — six upgrade items for each of the following six ETS2 categories: Long Distance, High Value Cargo, Fragile Cargo, Just-in-Time Delivery, Eco Driving, and ADR. Each category has six upgrades. The native plugin blocks vanilla manual skill-point allocation while its skill hooks are active; skill progression is applied through Archipelago items.
- **Filler** — remaining item-pool locations receive either `Nothing` or `Temporary Quick Job`, depending on `fill_empty_locations_with_temporary_jobs`.

### Final goal: deliver in every required city

The final goal is to complete at least one delivery in **every city selected for the current seed**. The target city identities are randomized for each seed.

`delivery_cities_goal` sets the number of required cities. With `randomize_delivery_cities_goal` disabled, that exact number is used. With it enabled, the number is randomized from 1 up to the configured value (capped at the 76 supported cities).

`delivery_city_counting` controls which city or cities from a completed delivery count toward the goal:

- `destination` — destination city only (default).
- `source` — source city only.
- `both` — source and destination cities.

A first delivery in a city always triggers its normal `Delivery City: <City>` reward check. Only cities selected as final-goal targets also contribute to final-goal progress. If a fixed goal count greater than 76 is configured while randomization is disabled, seed generation fails because the World cannot select that many distinct supported cities.

## How it works

The project has two runtime components:

1. A native C++ plugin named `ETS2Archipelago`, loaded by SPF Framework inside ETS2.
2. A Python Archipelago World and client, installed in an Archipelago source checkout under `worlds/ets2/`.

The Python client communicates with the Archipelago server using Archipelago's `CommonClient` infrastructure. Separately, it runs a local TCP bridge for the native plugin. The bridge listens only on `127.0.0.1:39821`. Messages are UTF-8 JSON objects, one per line.

```mermaid
flowchart LR
    ETS2[Euro Truck Simulator 2] <--> SPF[SPF Framework]
    SPF <--> CPP[ETS2Archipelago native C++ plugin]
    CPP <-->|TCP 127.0.0.1:39821\nnewline-delimited JSON| CLIENT[Python Archipelago client]
    CLIENT <-->|Archipelago protocol| SERVER[Archipelago server]
```

The plugin sends automatically detected Location checks to the client. The client queues and submits those checks to the Archipelago server. Incoming items travel in the opposite direction: the client sends each item to the plugin, waits for an acknowledgement, and advances its item cursor only after the plugin confirms that the item has been durably processed.

### Persistence and connection handling

On Windows, session state is stored in:

```text
%LOCALAPPDATA%\Archipelago\ETS2Archipelago\
```

The Python client stores its session synchronization state in `client_state.json`. The native plugin stores per-session progress in `plugin_state_<session-id>.ini` files. This state includes item progress and pending Location checks, along with relevant ETS2 progression counters and queued truck rewards.

Unacknowledged Location checks are retained and resubmitted after reconnection. Item delivery uses a session ID and item index so already-applied items are not applied a second time after a lost acknowledgement or restart. The client uses Archipelago's `CommonClient` connection handling; the SPF plugin also retries its local bridge connection.

The plugin displays in-game notifications for received items and connection status. Connection warnings remain visible while the corresponding connection is unavailable and are hidden when that state is resolved.

## Requirements

- **Euro Truck Simulator 2** running on Windows.
- **SPF Framework 1.2.8 or newer.** The plugin manifest declares `1.2.8` as its minimum framework version.
- **Archipelago source checkout 0.6.7 or newer.** The World metadata declares `0.6.7` as the minimum Archipelago version.
- **Python** installed and available from the command line. [TODO: specify the minimum supported Python version.]
- The local TCP port `39821` must be available on `127.0.0.1` for the Python bridge.
- A supported ETS2 base-game map installation. The Archipelago city list contains base-game cities only; map-DLC cities do not have checks.

## Setup tutorial

The setup below assumes that you are installing the Python World into an Archipelago source checkout and that SPF Framework is already available to ETS2.

### 1. Install the prerequisites

1. Install Euro Truck Simulator 2 and launch it once to confirm that the game starts normally.
2. Install SPF Framework **1.2.8 or newer** for ETS2.
3. Obtain an Archipelago source checkout **0.6.7 or newer**.
4. Install Python and make sure the `python` command is available in a terminal.

**Verify:** Open ETS2 and confirm that SPF Framework loads. In a terminal, run `python --version`. In the Archipelago source directory, confirm that the source checkout contains `CommonClient.py` and the `worlds` package.

[TODO: add the official SPF Framework download/documentation link and the supported Python version.]

### 2. Install the Python World

1. Copy the complete ETS2 World package from this repository into the `worlds` directory of your Archipelago source checkout.
2. The resulting installation path must be:

   ```text
   <Archipelago source checkout>/worlds/ets2/
   ```

3. Keep the package files together. Do not copy only `client.py`; the World and client import the other modules in the `ets2` package.

**Verify:** Confirm that `worlds/ets2/__init__.py`, `worlds/ets2/archipelago.json`, `worlds/ets2/client.py`, and `worlds/ets2/options.py` exist. When Archipelago loads its Worlds, `Euro Truck Simulator 2` should be available as a game for generation.

[TODO: confirm the source folder name in this repository. The public repository tree currently shows `world/ets2/`, while the Archipelago installation destination and the client package documentation use `worlds/ets2/`.]

### 3. Build and install the SPF plugin

1. Open the native plugin project in the `SPF Plugin` part of this repository.
2. Build the native plugin using the project’s configured C++ toolchain.
3. Make sure the plugin is identified to SPF Framework as **`ETS2Archipelago`**. Its manifest declares SPF Framework `1.2.8` as the minimum required version.
4. Copy the compiled plugin module into the SPF Framework plugin installation directory.
5. Start ETS2 and enable `ETS2Archipelago` in SPF Framework's Plugins tab.

**Verify:** SPF Framework's plugin list should show `ETS2Archipelago` as enabled. The SPF log should contain:

```text
ETS2 Archipelago Telemetry loaded.
```

[TODO: document the exact build system, compiler/toolchain, build configuration, build command, output binary filename, and SPF plugin installation directory.]

### 4. Create the player YAML and generate a seed

Create a player YAML file with the exact game name `Euro Truck Simulator 2`. This example uses the default values for the main progression settings:

```yaml
name: ETS2_Test
game: Euro Truck Simulator 2

Euro Truck Simulator 2:
  fill_empty_locations_with_temporary_jobs: false
  permanent_quick_job_count: 5
  city_discovery_radius: 1000
  delivery_location_count: 2
  delivery_cities_goal: 15
  randomize_delivery_cities_goal: false
  delivery_city_counting: destination
  level_location_count: 36
```

Use your Archipelago generation process to generate the multiworld seed from this YAML.

**Verify:** The generator should recognize the game as `Euro Truck Simulator 2` and accept the ETS2 options. For a fixed final-goal count, keep `delivery_cities_goal` at 76 or below.

To begin with a Quick Job slot instead of a zero-offer limit, use Archipelago's standard `start_inventory` setting, for example:

```yaml
start_inventory:
  Temporary Quick Job: 1
```

### 5. Start the Archipelago client

From the root of your Archipelago source checkout, run:

```bash
python -m worlds.ets2.client --connect host:port --name SlotName
```

Replace `host:port` with the address of your Archipelago server and `SlotName` with the player name used in the generated multiworld. This `--connect` address is the Archipelago server; it is not the local SPF bridge address.

**Verify:** The client should start and log that the local bridge is listening on `127.0.0.1:39821`, waiting for the ETS2 SPF plugin.

### 6. Launch ETS2 and enable the plugin

1. Keep the Python Archipelago client running.
2. Launch ETS2 with SPF Framework.
3. Open the SPF Framework Plugins tab and enable `ETS2Archipelago` if it is not already enabled.
4. Connect the client to the Archipelago server if you did not provide a server address at startup.

The plugin connects automatically to the local Python bridge at `127.0.0.1:39821`.

**Verify:** The Archipelago client log should report a successful SPF bridge connection. ETS2 should display a success notification once both the local bridge and the Archipelago slot are connected.

### 7. Verify the connection and final goal

In the Archipelago client console, enter:

```text
/bridge
```

Confirm that both `Archipelago` and `ETS2 / SPF bridge` are reported as `CONNECTED`. Then enter:

```text
/goal
```

The client should display the required cities selected for the seed and the current final-goal progress.

**Verify:** `/bridge` shows both connection states, and `/goal` displays the target-city list. You can also use `/ets2state` to inspect the local item/check synchronization state.

## YAML options

All option keys below belong under the `Euro Truck Simulator 2:` section of the player YAML.

| YAML key | Type / allowed values | Default | Description |
| --- | --- | --- | --- |
| `fill_empty_locations_with_temporary_jobs` | Toggle: `true` / `false` | `false` | Fill otherwise-empty item-pool locations with `Temporary Quick Job` instead of `Nothing`. |
| `permanent_quick_job_count` | Integer: 0–20 | `5` | Number of `Permanent Quick Job` items placed in the generated item pool. |
| `city_discovery_radius` | Integer: 100–5000 metres | `1000` | Horizontal distance from the city centre at which proximity discovery triggers. |
| `delivery_location_count` | Integer: 0–1000 | `2` | Number of completed-delivery checks (`Delivery 1` through `Delivery N`). |
| `delivery_cities_goal` | Integer: 1–1000 | `15` | Required number of target cities, or the maximum when random goal count is enabled. |
| `randomize_delivery_cities_goal` | Toggle: `true` / `false` | `false` | Randomize the target-city count from 1 to `delivery_cities_goal`. Target city identities are randomized for every seed either way. |
| `delivery_city_counting` | Choice: `destination`, `both`, `source` | `destination` | Choose which ends of a completed delivery count toward the final goal. |
| `level_location_count` | Integer: 0–150 | `36` | Number of level progression checks (`Level Reached: 1` through `Level Reached: N`). |

**Final-goal constraints:** The World supports 76 base-game cities. With `randomize_delivery_cities_goal: false`, values above 76 cause seed generation to fail. With randomization enabled, the configured value is treated as an upper bound and capped at 76.

## Client commands

Commands are entered in the Python Archipelago client's console.

| Command | Description |
| --- | --- |
| `/connect host:port` | Connect the client to the Archipelago server. This is provided by Archipelago's `CommonClient`. |
| `/bridge` | Show the Archipelago slot connection state, SPF bridge connection state, and local bridge address. |
| `/goal` | Show final-goal progress, the counting mode, and every mandatory target city for the current seed. |
| `/ets2state` | Show the current Archipelago session ID, next item index, number of pending local Location checks, and whether the goal is complete. |

## Known limitations

- **ETS2 version compatibility:** the plugin uses game-specific memory signatures and addresses. An ETS2 update may invalidate one or more hooks. [TODO: record the exact ETS2 version tested.]
- **Profile safety:** back up your ETS2 profile before playing. The plugin changes the truck and skill state and requests developer cheats to apply truck rewards.
- **No starting Quick Job slot by default:** until a `Temporary Quick Job` or `Permanent Quick Job` item is received, the Quick Job display limit is zero. Archipelago's `start_inventory` can be used to grant a starting item.
- **Base-game city list only:** only the 76 cities defined by the World have city checks. Map-DLC cities are not covered.
- **Truck reward timing:** truck rewards are applied only after the game world is ready and no mission is active. The plugin also needs the SPF GameConsole API to issue the truck and save commands.
- **Skill allocation:** vanilla manual skill-point allocation is blocked while the plugin's skill mutation hooks are active. Skill upgrades are granted through Archipelago items.
- **Local bridge only:** the Python bridge binds to `127.0.0.1:39821`; it is designed for the client and game plugin running on the same machine.

## Troubleshooting

The cases below correspond to connection states and error paths handled by the current client and plugin.

| Symptom or log message | What to check |
| --- | --- |
| In-game warning that the ETS2 Archipelago client is not connected | Start the Python client and check `/bridge`. The SPF plugin expects the local client bridge at `127.0.0.1:39821`. |
| `/bridge` shows the SPF bridge as connected but Archipelago as not connected | Connect the client to the Archipelago server with `/connect host:port`. The in-game warning remains until the slot connection is established. |
| `/goal` says the goal is unavailable because no slot is connected | Connect the client to the generated Archipelago slot, then run `/goal` again. |
| `/goal` reports that the target-city list is missing or inconsistent | The client cannot match the received goal list to the ETS2 Location data. Regenerate the seed with the updated ETS2 World and reconnect. |
| A truck item is received but the truck is not applied immediately | Truck rewards are queued until the game world is ready and no mission is active. The plugin then enables developer cheats if needed, issues `cheat truck <truck_id>`, and requests a profile save. |
| The log says the GameConsole API or required functions are unavailable | The plugin cannot apply queued truck rewards until the required SPF GameConsole functions are available. The reward remains queued. |
| The log reports a rejected truck command or profile save command | The truck reward remains queued for another attempt. Check the command rejection reason in the SPF log. |
| The log reports a missing hook signature or a failed hook registration | The plugin could not locate or register the expected ETS2 function. Check the ETS2 build being used; game updates can change these signatures. |
| The client reports an item index gap | The client requests an Archipelago item resynchronization and waits for the missing item index before applying later items. Keep the client connected and inspect `/ets2state`. |

## Project structure

The core source files are organized as follows:

```text
ETS2-Archipelago/
├── SPF Plugin/
│   └── main.cpp
└── world/ets2/                       # Python World source package in this repository
    ├── __init__.py
    ├── archipelago.json
    ├── bridge.py
    ├── cities.py
    ├── client.py
    ├── config.py
    ├── items.py
    ├── locations.py
    ├── options.py
    ├── regions.py
    ├── rules.py
    ├── web_world.py
    └── world.py
```

For installation into an Archipelago source checkout, the Python package must be available at:

```text
<Archipelago source checkout>/worlds/ets2/
```

The World metadata in `archipelago.json` identifies the game as `Euro Truck Simulator 2`, declares `world_version` `0.1.0`, and sets `minimum_ap_version` to `0.6.7`.

## License

[TODO: add the project's license and a `LICENSE` file, then replace this note with the license name.]
