"""Archipelago World implementation for Euro Truck Simulator 2."""

from worlds.AutoWorld import World

from . import items, locations, regions, rules
from .config import GAME_NAME
from .options import ETS2Options
from .web_world import ETS2WebWorld


class ETS2World(World):
    """ETS2 World with delivery, base-game city, and player-level checks."""

    game = GAME_NAME
    options_dataclass = ETS2Options
    options: ETS2Options
    web = ETS2WebWorld()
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
        # Neutral filler prevents city/level Locations from granting extra
        # Quick Job slots unless the corresponding YAML option is enabled.
        return "Nothing"

    def fill_slot_data(self) -> dict[str, int]:
        """Expose runtime settings needed by the ETS2 SPF plugin."""
        return {
            "city_discovery_radius": int(self.options.city_discovery_radius.value),
            "delivery_location_count": int(self.options.delivery_location_count.value),
            "level_location_count": int(self.options.level_location_count.value),
        }
