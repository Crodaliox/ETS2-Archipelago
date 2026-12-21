"""Location definitions for the minimal ETS2 Archipelago World."""

from __future__ import annotations

from BaseClasses import Location

from .config import GAME_NAME
from .regions import ORIGIN_REGION_NAME


# These are temporary smoke-test checks. Their IDs must not be changed after
# publishing seeds that use this datapackage.
LOCATION_ID_BASE = 0x455453330000  # distinct "ETS" marker for Location IDs

LOCATION_NAME_TO_ID: dict[str, int] = {
    "Test Delivery 1": LOCATION_ID_BASE + 1,
    "Test Delivery 2": LOCATION_ID_BASE + 2,
}


class ETS2Location(Location):
    game = GAME_NAME


def create_locations(world) -> None:
    """Put both prototype checks in the starting Career region."""
    career_region = world.get_region(ORIGIN_REGION_NAME)

    for location_name, location_id in LOCATION_NAME_TO_ID.items():
        career_region.locations.append(
            ETS2Location(world.player, location_name, location_id, career_region)
        )
