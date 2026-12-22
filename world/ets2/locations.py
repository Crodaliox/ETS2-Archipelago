
"""Location definitions for ETS2 delivery and base-game city checks."""

from __future__ import annotations

from BaseClasses import Location

from .cities import BASE_GAME_CITIES, city_location_name
from .config import GAME_NAME
from .regions import ORIGIN_REGION_NAME


# Preserve the original delivery Location IDs.
LOCATION_ID_BASE = 0x455453330000

MAX_DELIVERY_LOCATIONS = 20

# Delivery Locations available in the World.
DELIVERY_LOCATION_NAMES = [
    f"Delivery {index}"
    for index in range(1, MAX_DELIVERY_LOCATIONS + 1)
]

LOCATION_NAME_TO_ID: dict[str, int] = {
    name: LOCATION_ID_BASE + index
    for index, name in enumerate(DELIVERY_LOCATION_NAMES, start=1)
}


# Allocate city IDs from a separate offset.
CITY_LOCATION_ID_OFFSET = 0x100

for index, city_name in enumerate(BASE_GAME_CITIES):
    LOCATION_NAME_TO_ID[city_location_name(city_name)] = (
        LOCATION_ID_BASE + CITY_LOCATION_ID_OFFSET + index
    )


class ETS2Location(Location):
    game = GAME_NAME


def create_locations(world) -> None:
    """Add configured delivery checks and all base-game city checks."""

    career_region = world.get_region(ORIGIN_REGION_NAME)

    delivery_count = int(
        world.options.delivery_location_count.value
    )

    # Only create the number of delivery Locations selected in the YAML.
    for location_name in DELIVERY_LOCATION_NAMES[:delivery_count]:
        career_region.locations.append(
            ETS2Location(
                world.player,
                location_name,
                LOCATION_NAME_TO_ID[location_name],
                career_region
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
                career_region
            )
        )
