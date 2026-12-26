"""Location definitions for ETS2 deliveries, cities, and player levels."""

from __future__ import annotations

from BaseClasses import Location

from .cities import (
    BASE_GAME_CITIES,
    city_location_name,
    delivery_city_location_name,
    delivery_city_goal_location_name,
)
from .config import GAME_NAME
from .regions import ORIGIN_REGION_NAME


# Preserve all previously allocated delivery and city Location IDs.
LOCATION_ID_BASE = 0x455453330000

MAX_DELIVERY_LOCATIONS = 1000
DELIVERY_LOCATION_NAMES = [
    f"Delivery {index}"
    for index in range(1, MAX_DELIVERY_LOCATIONS + 1)
]

# Delivery 1-20 retain their original IDs. The extension range starts at
# 0x400 so it cannot collide with the existing city IDs at 0x100 + city index.
DELIVERY_EXTENSION_ID_OFFSET = 0x400
LOCATION_NAME_TO_ID: dict[str, int] = {
    name: (
        LOCATION_ID_BASE + delivery_number
        if delivery_number <= 20
        else LOCATION_ID_BASE + DELIVERY_EXTENSION_ID_OFFSET + (delivery_number - 21)
    )
    for delivery_number, name in enumerate(DELIVERY_LOCATION_NAMES, start=1)
}

# Keep the already-published city discovery IDs unchanged.
CITY_LOCATION_ID_OFFSET = 0x100
for index, city_name in enumerate(BASE_GAME_CITIES):
    LOCATION_NAME_TO_ID[city_location_name(city_name)] = (
        LOCATION_ID_BASE + CITY_LOCATION_ID_OFFSET + index
    )

# New level Locations use a separate ID range, leaving delivery and city IDs unchanged.
MAX_LEVEL_LOCATIONS = 150
LEVEL_LOCATION_ID_OFFSET = 0x1000
LEVEL_LOCATION_NAMES = [
    f"Level Reached: {level}"
    for level in range(1, MAX_LEVEL_LOCATIONS + 1)
]
for level, location_name in enumerate(LEVEL_LOCATION_NAMES, start=1):
    LOCATION_NAME_TO_ID[location_name] = (
        LOCATION_ID_BASE + LEVEL_LOCATION_ID_OFFSET + level
    )

# One independent, stable check per base-game city, triggered by the first
# completed delivery whose source/destination matches that city.
DELIVERY_CITY_LOCATION_ID_OFFSET = 0x2000
DELIVERY_CITY_LOCATION_NAMES = [
    delivery_city_location_name(city_name)
    for city_name in BASE_GAME_CITIES
]

# A second, internal Location carries the progression token used by the final
# goal. The visible Delivery City Location remains free to receive a normal
# randomized Archipelago item from the item pool.
DELIVERY_CITY_GOAL_LOCATION_ID_OFFSET = 0x3000
DELIVERY_CITY_GOAL_LOCATION_NAMES = [
    delivery_city_goal_location_name(city_name)
    for city_name in BASE_GAME_CITIES
]
DELIVERY_CITY_GOAL_LOCATION_ID_BY_REWARD_ID: dict[int, int] = {}
DELIVERY_CITY_NAME_BY_REWARD_ID: dict[int, str] = {}

for index, (reward_name, goal_name) in enumerate(zip(
    DELIVERY_CITY_LOCATION_NAMES,
    DELIVERY_CITY_GOAL_LOCATION_NAMES,
)):
    reward_id = LOCATION_ID_BASE + DELIVERY_CITY_LOCATION_ID_OFFSET + index
    goal_id = LOCATION_ID_BASE + DELIVERY_CITY_GOAL_LOCATION_ID_OFFSET + index
    LOCATION_NAME_TO_ID[reward_name] = reward_id
    LOCATION_NAME_TO_ID[goal_name] = goal_id
    DELIVERY_CITY_GOAL_LOCATION_ID_BY_REWARD_ID[reward_id] = goal_id
    DELIVERY_CITY_NAME_BY_REWARD_ID[reward_id] = BASE_GAME_CITIES[index]

# Fail early if future ranges are changed in a way that creates an ID collision.
if len(set(LOCATION_NAME_TO_ID.values())) != len(LOCATION_NAME_TO_ID):
    raise RuntimeError("ETS2 Location ID ranges overlap")


class ETS2Location(Location):
    game = GAME_NAME


def create_locations(world) -> None:
    """Add configured delivery and level checks, plus city checks."""
    career_region = world.get_region(ORIGIN_REGION_NAME)

    delivery_count = max(0, min(
        MAX_DELIVERY_LOCATIONS,
        int(world.options.delivery_location_count.value),
    ))
    for location_name in DELIVERY_LOCATION_NAMES[:delivery_count]:
        career_region.locations.append(
            ETS2Location(
                world.player,
                location_name,
                LOCATION_NAME_TO_ID[location_name],
                career_region,
            )
        )

    # City discovery Locations remain independent from delivery-city Locations.
    for city_name in BASE_GAME_CITIES:
        location_name = city_location_name(city_name)
        career_region.locations.append(
            ETS2Location(
                world.player,
                location_name,
                LOCATION_NAME_TO_ID[location_name],
                career_region,
            )
        )

    # Visible reward Location: it is left empty so normal Archipelago items
    # (trucks, skills, jobs, or filler) can be placed here by the item fill.
    for city_name in BASE_GAME_CITIES:
        location_name = delivery_city_location_name(city_name)
        career_region.locations.append(
            ETS2Location(
                world.player,
                location_name,
                LOCATION_NAME_TO_ID[location_name],
                career_region,
            )
        )

    # Paired internal Location: the bridge checks it automatically whenever
    # the matching visible Delivery City reward Location is checked, but only
    # target cities award the progression token required by the final goal.
    # Non-target companion Locations are locked to Nothing and never need to
    # be checked by the bridge.
    required_goal_cities = set(getattr(world, "delivery_cities_goal_cities", ()))
    for city_name in BASE_GAME_CITIES:
        location_name = delivery_city_goal_location_name(city_name)
        location = ETS2Location(
            world.player,
            location_name,
            LOCATION_NAME_TO_ID[location_name],
            career_region,
        )
        career_region.locations.append(location)
        goal_item_name = (
            "Delivery City Completed"
            if city_name in required_goal_cities
            else "Nothing"
        )
        location.place_locked_item(world.create_item(goal_item_name))

    level_count = max(0, min(
        MAX_LEVEL_LOCATIONS,
        int(world.options.level_location_count.value),
    ))
    for location_name in LEVEL_LOCATION_NAMES[:level_count]:
        career_region.locations.append(
            ETS2Location(
                world.player,
                location_name,
                LOCATION_NAME_TO_ID[location_name],
                career_region,
            )
        )
