"""Region layout for the minimal ETS2 Archipelago World."""

from BaseClasses import Region


ORIGIN_REGION_NAME = "Career"


def create_regions(world) -> None:
    """Create the one starting region used by the prototype World."""
    career = Region(ORIGIN_REGION_NAME, world.player, world.multiworld)
    world.multiworld.regions.append(career)
