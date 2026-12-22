"""Location definitions for ETS2 delivery and base-game city checks."""

from __future__ import annotations

from BaseClasses import Location

from .cities import BASE_GAME_CITIES, city_location_name
from .config import GAME_NAME
from .regions import ORIGIN_REGION_NAME


# Preserve the two original smoke-test Location IDs.
LOCATION_ID_BASE = 0x455453330000  # distinct "ETS" marker for Location IDs

LOCATION_NAME_TO_ID: dict[str, int] = {
    "Test Delivery 1": LOCATION_ID_BASE + 1,
    "Test Delivery 2": LOCATION_ID_BASE + 2,
}

# Allocate city IDs from a separate offset so the existing delivery IDs stay
# unchanged. Names and IDs must remain stable once seeds are published.
CITY_LOCATION_ID_OFFSET = 0x100
for index, city_name in enumerate(BASE_GAME_CITIES):
    LOCATION_NAME_TO_ID[city_location_name(city_name)] = (
        LOCATION_ID_BASE + CITY_LOCATION_ID_OFFSET + index
    )


class ETS2Location(Location):
    game = GAME_NAME


def create_locations(world) -> None:
    """Add the two delivery test checks and one check for each base-game city."""
    career_region = world.get_region(ORIGIN_REGION_NAME)

    for location_name, location_id in LOCATION_NAME_TO_ID.items():
        career_region.locations.append(
            ETS2Location(world.player, location_name, location_id, career_region)
        )
