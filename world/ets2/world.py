"""Archipelago World implementation for Euro Truck Simulator 2."""

from worlds.AutoWorld import World

from . import items, locations, regions, rules
from .cities import BASE_GAME_CITIES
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

    delivery_cities_goal: int = 15
    delivery_cities_goal_was_randomized: bool = False
    delivery_cities_goal_cities: tuple[str, ...] = ()

    def generate_early(self) -> None:
        """Resolve the delivery-city goal once, deterministically for this seed."""
        configured_goal = int(self.options.delivery_cities_goal.value)
        available_cities = len(BASE_GAME_CITIES)

        self.delivery_cities_goal_was_randomized = bool(
            self.options.randomize_delivery_cities_goal.value
        )

        # This World currently creates delivery-city checks for base-game cities
        # only. For a fixed goal, reject an impossible value. In random mode the
        # configured number is an upper bound, capped by the available city list.
        if self.delivery_cities_goal_was_randomized:
            random_upper_bound = min(configured_goal, available_cities)
            self.delivery_cities_goal = self.random.randint(1, random_upper_bound)
        else:
            if configured_goal > available_cities:
                raise ValueError(
                    f"Delivery Cities Goal is {configured_goal}, but this ETS2 World "
                    f"currently supports only {available_cities} base-game cities. "
                    "Reduce Delivery Cities Goal or add more supported cities/DLCs."
                )
            self.delivery_cities_goal = configured_goal

        # The final goal is a fixed, seed-randomized set of cities.
        # Every selected city is mandatory; deliveries in other cities still
        # trigger their own normal Delivery City reward Locations, but do not
        # advance the final goal.
        selected = set(self.random.sample(BASE_GAME_CITIES, self.delivery_cities_goal))
        # Keep the canonical BASE_GAME_CITIES order for stable display/slot data.
        self.delivery_cities_goal_cities = tuple(
            city for city in BASE_GAME_CITIES if city in selected
        )

    def create_regions(self) -> None:
        regions.create_regions(self)
        locations.create_locations(self)

    def create_items(self) -> None:
        items.create_items(self)

    def set_rules(self) -> None:
        rules.set_rules(self)
        self.multiworld.completion_condition[self.player] = (
            lambda state: state.has(
                "Delivery City Completed",
                self.player,
                self.delivery_cities_goal,
            )
        )

    def create_item(self, name: str) -> items.ETS2Item:
        return items.create_item(self, name)

    def get_filler_item_name(self) -> str:
        # Neutral filler prevents city/level Locations from granting extra
        # Quick Job slots unless the corresponding YAML option is enabled.
        return "Nothing"

    def fill_slot_data(self) -> dict[str, object]:
        """Expose runtime settings and the exact per-seed goal cities."""
        return {
            "city_discovery_radius": int(self.options.city_discovery_radius.value),
            "delivery_location_count": int(self.options.delivery_location_count.value),
            "level_location_count": int(self.options.level_location_count.value),
            "delivery_cities_goal": int(self.delivery_cities_goal),
            "delivery_cities_goal_cities": list(self.delivery_cities_goal_cities),
            # 0 = destination, 1 = source + destination, 2 = source.
            "delivery_city_counting": int(self.options.delivery_city_counting.value),
            "delivery_cities_goal_randomized": int(self.delivery_cities_goal_was_randomized),
        }
