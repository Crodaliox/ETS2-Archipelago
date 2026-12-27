"""Player options for the ETS2 Archipelago World."""

from dataclasses import dataclass

from Options import PerGameCommonOptions, Range, Toggle, Choice


class FillEmptyLocationsWithTemporaryJobs(Toggle):
    """Fill every otherwise-empty location with a Temporary Quick Job instead of Nothing."""

    display_name = "Fill Empty Locations With Temporary Quick Jobs"


class PermanentQuickJobCount(Range):
    """Number of Permanent Quick Job items included in the generated item pool."""

    display_name = "Number of Permanent Quick Jobs"
    range_start = 0
    range_end = 20
    default = 5


class CityDiscoveryRadius(Range):
    """Distance from a city centre at which ETS2 marks the city discovered for Archipelago."""

    display_name = "City Discovery Radius (meters)"
    range_start = 100
    range_end = 5000
    default = 1000


class DeliveryLocationCount(Range):
    """Number of ordinary delivery Locations available in the Archipelago World."""

    display_name = "Number of Delivery Locations"
    range_start = 0
    range_end = 1000
    default = 10


class DeliveryCitiesGoal(Range):
    """Number of target cities, each randomly selected for this seed and requiring a completed delivery."""

    display_name = "Delivery Cities Goal"
    range_start = 1
    range_end = 77
    default = 10


class RandomizeDeliveryCitiesGoal(Toggle):
    """Randomize the target-city count from 1 to the configured maximum; target city identities are always seed-randomized."""
    display_name = "Randomize Delivery Cities Goal"
    default = False


class DeliveryCityCounting(Choice):
    """Choose whether the source city, destination city, or both count after a completed delivery."""

    display_name = "Delivery City Counting"

    option_destination = 0
    option_both = 1
    option_source = 2

    default = 0


class LevelLocationCount(Range):
    """Number of player-level progression Locations available in the World."""

    display_name = "Number of Level Locations"
    range_start = 0
    range_end = 150
    default = 36


@dataclass
class ETS2Options(PerGameCommonOptions):
    fill_empty_locations_with_temporary_jobs: FillEmptyLocationsWithTemporaryJobs
    permanent_quick_job_count: PermanentQuickJobCount
    city_discovery_radius: CityDiscoveryRadius
    delivery_location_count: DeliveryLocationCount
    delivery_cities_goal: DeliveryCitiesGoal
    randomize_delivery_cities_goal: RandomizeDeliveryCitiesGoal
    delivery_city_counting: DeliveryCityCounting
    level_location_count: LevelLocationCount
