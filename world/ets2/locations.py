"""Location definitions for ETS2 deliveries, cities, and player levels."""

from __future__ import annotations

from BaseClasses import Location

from .cities import BASE_GAME_CITIES, city_location_name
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

# Keep the already-published city IDs unchanged.
CITY_LOCATION_ID_OFFSET = 0x100
for index, city_name in enumerate(BASE_GAME_CITIES):
    LOCATION_NAME_TO_ID[city_location_name(city_name)] = (
        LOCATION_ID_BASE + CITY_LOCATION_ID_OFFSET + index
    )

# New level Locations use a separate ID range, leaving both delivery and city
# IDs unchanged. IDs are stable regardless of the configured Location count.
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

# Fail early if future ranges are changed in a way that creates an ID collision.
if len(set(LOCATION_NAME_TO_ID.values())) != len(LOCATION_NAME_TO_ID):
    raise RuntimeError("ETS2 Location ID ranges overlap")


class ETS2Location(Location):
    game = GAME_NAME


def create_locations(world) -> None:
    """Add configured delivery and level checks, plus all base-game city checks."""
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

    # City Locations are always created.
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
