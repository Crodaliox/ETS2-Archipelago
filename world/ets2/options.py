"""Player options for the ETS2 Archipelago World."""

from dataclasses import dataclass

from Options import PerGameCommonOptions, Range, Toggle


class FillEmptyLocationsWithTemporaryJobs(Toggle):
    """Fill every otherwise-empty location with a Temporary Quick Job instead of Nothing."""

    display_name = "Fill Empty Locations With Temporary Quick Jobs"


class CityDiscoveryRadius(Range):
    """Distance from a city centre at which ETS2 marks the city discovered for Archipelago."""

    display_name = "City Discovery Radius (meters)"
    range_start = 100
    range_end = 5000
    default = 1000


@dataclass
class ETS2Options(PerGameCommonOptions):
    fill_empty_locations_with_temporary_jobs: FillEmptyLocationsWithTemporaryJobs
    city_discovery_radius: CityDiscoveryRadius