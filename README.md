# Euro Truck Simulator 2 – Archipelago

**Current version: Alpha 0.1.2**

This project integrates **Euro Truck Simulator 2 (ETS2)** into [Archipelago](https://archipelago.gg/), the multi-game randomizer platform.

Instead of following the traditional progression system, players unlock various aspects of the game by receiving items from other players in the MultiWorld. Deliveries, city discoveries, player levels, trucks, and skill upgrades become part of the shared progression experience.

The integration is built around two main components:

- **Archipelago APWorld:** A custom Archipelago world written in Python. It defines the game's items, locations, regions, progression logic, configuration options, and victory conditions.
- **ETS2 Plugin:** A native C++ plugin that uses the **SPF framework** to interact with Euro Truck Simulator 2, monitor gameplay events, detect progression, apply received items, and communicate with Archipelago.

The integration is designed to work automatically. The SPF plugin and the Archipelago Client work together to handle progression tracking, location checks, and item synchronization.

**DLC Compatibility:** No DLC is required. Only the base game's content is supported for now; map DLC cities and DLC trucks are not included.

**Tested versions:** Euro Truck Simulator 2 **1.62**, SPF **1.2.9** and archipelago 0.6.7 & 0.6.8.

## Features

### Automatic Location Checks and items applied

The SPF plugin monitors ETS2 through SPF telemetry, Game World data, and hooks. The following events are reported automatically:

| Location pattern          | Trigger                                                                                     | Configuration                                                                                                              |
| ------------------------- | ------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------- |
| `Delivery N`              | A completed delivery. The counter advances during the Archipelago session.                  | `delivery_location_count`: 0–1000; default `10`. Locations are numbered from `Delivery 1`.                                 |
| `City Discovered: <City>` | The truck enters the configured horizontal proximity radius around a supported city centre. | `city_discovery_radius`: 100–5000 metres; default `1000`. This is independent of ETS2's own city-discovery flag and popup. |
| `Delivery City: <City>`   | The first completed delivery associated with a supported city.                              | One check per supported city and Archipelago session. The source/destination counting mode is configurable.                |
| `Level Reached: N`        | ETS2 reports that the player has reached a new level.                                       | `level_location_count`: 0–150; default `36`.                                                                               |

The city-related checks use the **76 supported base-game cities** listed by the World. Map-DLC cities are not included.

Proximity discovery and first-delivery checks are separate: driving near a city can trigger its discovery check, while a delivery triggers its delivery-city check.

Items received from Archipelago are handled automatically by the SPF plugin.



#### Quick Job Slots

- **Temporary Quick Job** — Adds one temporary Quick Job slot. One available temporary slot is consumed when a new mission starts.
- **Permanent Quick Job** — Adds one permanent Quick Job slot. Permanent slots are not consumed when a mission starts.

The plugin limits the number of Quick Job offers displayed to the sum of permanent slots and unused temporary slots.

If no Quick Job item has been received, the display limit is zero.

<img width="1081" height="1028" alt="Screenshot 2026-12-20 161511" src="https://github.com/user-attachments/assets/eca6a1ce-d331-42c2-a5c2-66c6dd0730aa" />


#### Trucks

**22 model-specific trucks** can be unlocked through Archipelago items.

The plugin waits until the game world is ready and no mission is active, enables developer cheats when required, runs `cheat truck <truck_id>`, and then issues the profile `save` command.

The reward remains queued until the save command is accepted.

Supported models:

- **DAF:** DAF 2021, DAF XD, DAF XF Electric, DAF XF Euro 6
- **Iveco:** Iveco Hi-Way, Iveco S-Way
- **MAN:** MAN TGX 2020, MAN TGX Euro 6
- **Mercedes-Benz:** Actros 2014
- **Renault:** E-Tech T, Magnum, Premium, T
- **Scania:** R, R 2016, S 2016, S 2024, Streamline
- **Volvo:** FH16, FH16 2012, FH 2021, FH 2024

#### Skill Upgrades

Skill upgrades are also randomized through Archipelago items.

There are six upgrade items for each of the following six ETS2 categories:

- Long Distance
- High Value Cargo
- Fragile Cargo
- Just-in-Time Delivery
- Eco Driving
- ADR

Each category has six upgrades, for a total of **36 skill upgrade items**.

Archipelago skill upgrades are prepared automatically when the corresponding items are received. However, ETS2 still requires the player to open the native Skills screen to apply the pending upgrades.
<img width="1716" height="957" alt="Screenshot 2027-01-01 131705" src="https://github.com/user-attachments/assets/7764a25f-e8eb-4d27-b774-2f8795d2af3a" />


You can open the Skills screen in either of the following ways:

- **When levelling up:** open the skill selection screen from the level-up prompt.
- **From the pause menu:** open the **Profile** tab in the top-left corner, then select **Skills**.
<img width="1847" height="1063" alt="Screenshot 2027-01-01 145329" src="https://github.com/user-attachments/assets/1cde7024-aab5-4f77-b25b-f1d8c460117b" />


**Current limitation:** you must reach **Level 1** before applying any skill upgrades. Skill application is blocked until the player has reached Level 1. Once you have reached Level 1, use either method above to open the Skills screen and apply the pending Archipelago upgrades.
<img width="1859" height="1063" alt="Screenshot 2027-01-01 145341" src="https://github.com/user-attachments/assets/4e1ddf76-54f0-40e4-b5be-06046c01b36d" />


#### Filler Items

Remaining item-pool locations receive either:

- `Nothing`
- `Temporary Quick Job`

The selected filler behaviour depends on the `fill_empty_locations_with_temporary_jobs` configuration option.

### Final Goal: Deliver in Every Required City

The final goal is to complete at least one delivery in **every city selected for the current seed**.

The target city identities are randomized for each seed.

`delivery_cities_goal` sets the number of required cities.

- With `randomize_delivery_cities_goal` disabled, the exact configured number is used.
- With it enabled, the number is randomized from 1 up to the configured value, capped at the 77 supported cities.

`delivery_city_counting` controls which city or cities from a completed delivery count toward the goal:

| Option        | Behaviour                        |
| ------------- | -------------------------------- |
| `destination` | Destination city only (default). |
| `source`      | Source city only.                |
| `both`        | Source and destination cities.   |

A first delivery in a city always triggers its normal `Delivery City: <City>` reward check.

Only cities selected as final-goal targets also contribute to final-goal progress.

If a fixed goal count greater than 76 is configured while randomization is disabled, seed generation fails because the World cannot select that many distinct supported cities.

<img width="742" height="741" alt="Screenshot 2026-12-27 120648" src="https://github.com/user-attachments/assets/2299765e-a5cc-47b9-a9fa-3488cbdbde96" />


### Online Tracker

A web tracker is included with the project to follow the final city goal during an Archipelago session.

Connect using the Archipelago server address and your player slot name. A room password can also be entered when needed. The tracker displays the overall goal progress, the list of required cities, and an interactive map of Europe. Cities are marked as completed, pending, or outside the current goal.

<img width="1871" height="940" alt="Screenshot 2026-12-30 121401" src="https://github.com/user-attachments/assets/b7e727ae-dcad-4821-8e32-a621dde9814f" />


The tracker files are available in the [`tracker/`](./tracker/) folder or in the .zip files named "tracker.zip" in the release.

## Dependencies & Requirements

### Runtime Dependencies

The following components are required to play Euro Truck Simulator 2 with this Archipelago integration:

| Dependency               | Version                      | Purpose                                                                              |
| ------------------------ | ---------------------------- | ------------------------------------------------------------------------------------ |
| Euro Truck Simulator 2   | 1.62                         | Target game (Windows x64).                                                           |
| SPF Framework            | 1.2.9                        | Provides access to game telemetry, Game World data, hooks, and internal game APIs.   |
| ETS2 Archipelago Plugin  | Alpha 0.1.2 (latest release) | Native C++ plugin responsible for game integration and progression synchronization.  |
| Archipelago              | 0.6.7 or later               | Provides MultiWorld generation, server, and client functionality.                    |
| ETS2 Archipelago APWorld | Corresponding release        | Defines the ETS2 world, items, locations, progression rules, and victory conditions. |

**DLC:** No additional DLC is required. Only base-game content is currently supported.

### Development Dependencies

These dependencies are only required if you want to build or modify the project from source.

#### C++ Plugin

- **C++20 compatible compiler** – Used to compile the native ETS2 plugin.
- **CMake** – Project configuration and build system.
- **Microsoft Visual C++ (MSVC)** – C++ compiler for Windows.
- **Windows SDK** – Required for Windows development.
- **SPF API Headers** – Required to access SPF framework APIs during compilation.

#### Archipelago APWorld

- **Python** – Required to develop and run the custom Archipelago world.
- **Archipelago source and development environment** – Provides the base classes, world generation API, item and location systems, and option definitions.

### SPF Internal Dependencies

SPF uses several third-party libraries and components internally to provide its functionality, including hooking, telemetry, user interface, and data management.

These dependencies are handled by SPF Framework and do not need to be installed separately by users of this project.

## Installation

The integration requires SPF Framework, the ETS2 Archipelago plugin, and the Archipelago APWorld.

### 1. Install SPF Framework

The ETS2 plugin relies on **SPF Framework v1.2.9** to interact with the game. SPF must be installed before installing the ETS2 Archipelago plugin.

1. Download **SPF Framework v1.2.9** from the [official GitHub releases page](https://github.com/TrackAndTruckDevs/SPF-Framework/releases).
2. Choose one of the following installation methods.

#### Option A: Automatic Installation (Recommended)

1. Download `spf-framework_v1.2.9.exe`.
2. Run the installer.
3. Let the installer detect your Euro Truck Simulator 2 installation directory.
4. Verify the installation path and complete the installation.

The installer automatically places the required framework files in the correct game directory.

#### Option B: Manual Installation

1. Download `spf-framework_v1.2.9.zip`.
2. Extract the archive.
3. Copy the contents directly into your ETS2 plugins directory:
   ```
   [ETS2 Installation Folder]\bin\win_x64\plugins\

   ```

After installation, the directory structure should look like this:

```
Euro Truck Simulator 2/
└── bin/
    └── win_x64/
        └── plugins/
            ├── spf-framework.dll
            ├── spfAssets/
            │   └── localization/
            └── spfPlugins/

```

**Important:** Make sure the files are extracted directly into the `plugins` directory, without creating an additional nested folder.

#### Verify SPF Installation

1. Launch Euro Truck Simulator 2.
2. When the game starts after Euro truck intro, an ETS2 notification should appear indicating that an SDK has been installed. This confirms that the game has detected the SPF SDK.
3. Once this notification has appeared, press **Delete** (default SPF hotkey) to open the SPF Framework interface.
4. Verify that SPF is loaded correctly.

You can now close the game and proceed with the plugin installation.

### 2. Install the ETS2 Archipelago Plugin

The ETS2 Archipelago plugin is a native C++ plugin designed to run through SPF Framework.

1. Download the ETS2 Archipelago plugin release.
2. Extract the plugin files.
3. Navigate to your ETS2 SPF plugins directory:
   ```
   [ETS2 Installation Folder]\bin\win_x64\plugins\spfPlugins\

   ```
4. Copy the `ETS2Archipelago` plugin folder into this directory. (The folder should contain the plugin DLL and any additional required files.)

The resulting directory structure should look similar to this:

```
Euro Truck Simulator 2/
└── bin/
    └── win_x64/
        └── plugins/
            ├── spf-framework.dll
            ├── spfAssets/
            └── spfPlugins/
                └── ETS2Archipelago/
                    ├── ETS2Archipelago.dll
                    └── ETS2Archipelago.ilk
                    └── ETS2Archipelago.pdb
                    └── config
                    └── logs

```

**Important:** Do not place the plugin DLL directly inside the main `plugins` directory. It must be inside its own subfolder under `spfPlugins`.

<img width="1216" height="216" alt="Screenshot 2026-12-30 133857" src="https://github.com/user-attachments/assets/7d2ee931-93bd-4899-abf0-37970e2351ce" />


#### Verify Plugin Installation

1. Launch Euro Truck Simulator 2.
2. Open the SPF interface using the **Delete** key.
3. Verify that the ETS2 Archipelago plugin is loaded correctly in SPF.

Once the plugin is loaded, it is ready to communicate with the Archipelago Client.

<img width="1901" height="1067" alt="Screenshot 2026-12-27 115028" src="https://github.com/user-attachments/assets/937c737e-0f8e-4a01-8aa9-4b9e03616707" />
You will see a warning message

### 3. Install the Archipelago APWorld

The APWorld must be installed in your Archipelago installation. It is required to generate ETS2 game worlds and participate in MultiWorld sessions.

1. Obtain the ETS2 Archipelago APWorld file (`.apworld`).
2. Open the Archipelago Launcher and click the **Install APWorld** button.
<img width="794" height="621" alt="image" src="https://github.com/user-attachments/assets/c54c6ae8-4c92-4e60-99aa-8ce6be863b72" />

3. Select the downloaded `.apworld` file.
4. Restart the Archipelago Launcher if it was already running.
5. Verify that Euro Truck Simulator 2 is available in the game generation options.
<img width="799" height="281" alt="image" src="https://github.com/user-attachments/assets/84166a3f-611c-44aa-bdb3-0d39f0ca2922" />

### 4. Generate and Connect

Once all components are installed, you can configure and start your Archipelago session.

1. Configure your player YAML file with the desired ETS2 options.
2. Generate an Archipelago MultiWorld using the Archipelago Launcher or generation tools.
3. Start the Archipelago server.
4. Launch the Archipelago Client and connect to your MultiWorld session.
5. Launch Euro Truck Simulator 2 with SPF and the ETS2 Archipelago plugin installed.

Once connected, You will see a quick notification saying that you're connected and ready to play and warning message are removed. 

And now you're good to begin !

## Configuration

**YAML Configuration Template**

The ETS2 world provides configurable options through its Archipelago YAML configuration.

Example:

```
name: ETS2_Template
game: Euro Truck Simulator 2

Euro Truck Simulator 2:
  # Final Goal
  delivery_cities_goal: 15
  randomize_delivery_cities_goal: false
  delivery_city_counting: destination

  # Quick Jobs and Item Pool
  fill_empty_locations_with_temporary_jobs: true
  permanent_quick_job_count: 5

  # Exploration and City Discovery
  city_discovery_radius: 1000

  # Player Level Progression
  level_location_count: 36

  # Delivery Locations
  delivery_location_count: 10
```

The available options allow players to customize the progression experience, including:

- Quick Job availability.
- City discovery radius.
- Number of delivery and level checks.
- Final delivery goal.
- City counting rules.
- Filler item behaviour.

Refer to the YAML configuration template for descriptions, accepted values, and default settings.

## Architecture

### Source Code Structure

The project source code is organized into three main parts:

- **C++ SPF Plugin:** `SPF plugin/src/main.cpp` contains the source code of the native ETS2 plugin.
- **Python APWorld:** `worlds/ets2/` contains the Python source files for the Archipelago world, including items, locations, regions, options, and progression logic.
- **Web Tracker:** `tracker/` contains the HTML, CSS, and JavaScript files for the online tracker.

The project consists of two complementary components.

### 1. Archipelago APWorld

The APWorld is the Python component responsible for generating the ETS2 world within Archipelago.

It defines:

- Items and their effects.
- Locations and their associated checks.
- Regions and access rules.
- Progression requirements.
- Player configuration options.
- Item pool and filler behaviour.
- Victory conditions.

The APWorld is responsible for generating the randomized experience and integrating ETS2 into the Archipelago MultiWorld generation system.

It determines what players need to unlock, which locations are available, and what is required to complete the game.

**YAML Configuration Template**

The project provides a YAML template to configure the ETS2 world in Archipelago. It includes all available player options, with descriptions, default values, and configurable ranges.

### 2. ETS2 Plugin – SPF

The ETS2 plugin is written in C++ and uses **SPF** to interact with the game.

SPF provides access to the game's internal systems through telemetry, Game World data, hooks, and other APIs. In particular, its hooking capabilities allow the plugin to intercept and modify certain game behaviours that would otherwise be inaccessible through standard telemetry.

These hooks are essential to the integration, notably for controlling Quick Job availability and blocking job offers when the player has no available Quick Job slots.

The plugin is responsible for:

- Detecting completed deliveries.
- Tracking discovered cities and player progression.
- Monitoring vehicle-related events.
- Managing and controlling Quick Job availability through game hooks.
- Blocking Quick Job offers when no slots are available.
- Applying truck and skill upgrade rewards.
- Communicating progression checks and received items with the Archipelago Client.
- Synchronizing game progression with the Archipelago session.
- Displaying Archipelago notifications through the game's interface.

The plugin and APWorld work together to connect the actual gameplay experience with Archipelago's randomized progression system.

## Automatic Integration

One of the main goals of this project is to make the Archipelago integration as seamless as possible.

Once the plugin is installed and connected to an Archipelago session, progression is handled automatically:

1. The SPF-based plugin monitors relevant events in Euro Truck Simulator 2.
2. When a progression condition is met, the corresponding Archipelago location is checked automatically through the Archipelago Client.
3. Items received from other players are processed and applied in-game.
4. The plugin and Archipelago Client synchronize the game's progression with the Archipelago session.
5. In-game notifications provide feedback about important events.

**No manual location check submission or item claiming is required during normal gameplay.**

Players can simply drive and progress through the game while the integration handles communication with Archipelago.

#### Multiple ETS2 Saves

You can use multiple ETS2 saves with the same Archipelago slot. Each save has its own **run**, which keeps its local game progression separate from the other saves.

The existing `default` run preserves the progress from saves used before this feature was added. To create a run for another save, first load that ETS2 profile, then enter the following command in the Archipelago Client:

```text
/ets2run new "My New Save"
```

The client creates and activates a new run. Use these commands to manage your runs:

| Command | Description |
| ------- | ----------- |
| `/ets2run` | Lists all available runs and shows the active one. |
| `/ets2run new "Save name"` | Creates and activates a new run for the currently loaded ETS2 save. |
| `/ets2run use <run_id>` | Switches to an existing run. Use the ID shown by `/ets2run`. |

When returning to a save, load its ETS2 profile first, then select the matching run with `/ets2run use <run_id>`.

Each run stores its own local progression, including skill upgrades, Quick Job slots, truck rewards, delivery counters, and city progress. The Archipelago session remains shared between all runs: items already received in the session are applied to a newly created run, while location checks and final-goal progress remain shared. A location that has already been checked in the MultiWorld cannot be checked again by another save. Creating a new run therefore gives you a separate ETS2 progression, not a new Archipelago session.

## Development

The project is developed using the following technologies:

| Component               | Language / Technology  |
| ----------------------- | ---------------------- |
| Archipelago World       | Python                 |
| ETS2 Integration Plugin | C++                    |
| Game integration        | SPF 1.2.9              |

The APWorld handles world generation and progression logic, while the SPF-based plugin provides the connection to the actual game.

## Project Status

**Current version: Alpha 0.1.2**

This project is currently in **early alpha development**.

Version `0.1.2` is an experimental release. Core integration features are being developed and tested, and some functionalities may be incomplete, subject to change, or contain bugs.

Compatibility has been tested with:

- **Euro Truck Simulator 2:** 1.62
- **SPF:** 1.2.9
- **DLC:** Base game only. No DLC required.

### Future Development

Planned features and improvements include:

- **DeathLink:** Add DeathLink support triggered when the player is towed.
- **Truck Dealership Integration:** Allow truck purchases at dealerships to trigger Archipelago checks and item exchanges.
- **Trailer Dealership Integration:** Allow trailer purchases at dealerships to trigger Archipelago checks and item exchanges.
- **DLC Support:** Add cities and trucks from Euro Truck Simulator 2 map and vehicle DLCs.
- **Change screenshot on the readme with the english version of the game:** (I forgot to put my game in english when i make the screen :( )
- **Randomize ADR Skill items:** Currently, when you receive an ADR skill, the items are always granted in a fixed order.
- **Add more items tracker to the tracker** Add the possibility to track truck you had unlock, skill progression and level location you've found 

### Long-Term Plans

- **American Truck Simulator:** Explore the possibility of porting the project to American Truck Simulator (ATS) in the distant future.
- **Add Hard Mode**: Added the option to lock all Archipelago deliveries for a specific country, and added Archipelago locations to unlock each country.

## Acknowledgements

- [Archipelago](https://archipelago.gg/) – For the MultiWorld randomizer framework.
- [SPF](https://github.com/TrackAndTruckDevs/SPF-Framework) – For providing the framework and APIs used to interact with Euro Truck Simulator 2.
- [SCS Software](https://www.scssoft.com/) – For developing Euro Truck Simulator 2.
