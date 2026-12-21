"""Minimal Archipelago World implementation for Euro Truck Simulator 2."""

from worlds.AutoWorld import World

from . import items, locations, regions, rules
from .config import GAME_NAME
from .web_world import ETS2WebWorld


class ETS2World(World):
    """A small developer-test World for the Euro Truck Simulator 2 integration.

    This first version exists to validate World registration, seed generation,
    datapackage IDs, and the Python client's Archipelago connection. Its two
    delivery checks are placeholders, not the final gameplay check system.
    """

    game = GAME_NAME
    web = ETS2WebWorld()

    # The prototype currently has a single starting region and no region graph.
    topology_present = False
    origin_region_name = regions.ORIGIN_REGION_NAME

    item_name_to_id = items.ITEM_NAME_TO_ID
    location_name_to_id = locations.LOCATION_NAME_TO_ID

    def create_regions(self) -> None:
        regions.create_regions(self)
        locations.create_locations(self)

    def create_items(self) -> None:
        items.create_items(self)

    def set_rules(self) -> None:
        rules.set_rules(self)

    def create_item(self, name: str) -> items.ETS2Item:
        return items.create_item(self, name)

    def get_filler_item_name(self) -> str:
        # Quick-job slots are stackable in the planned client implementation,
        # so a repeated Temporary Quick Job is a valid replacement item.
        return "Temporary Quick Job"
