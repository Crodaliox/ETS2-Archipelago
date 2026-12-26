"""Base-game ETS2 city list used by the Archipelago World.

Only cities available without map DLCs are listed here. Keep the display names
stable because they are part of the Archipelago location datapackage.
"""

BASE_GAME_CITIES: tuple[str, ...] = (
    # Austria
    "Graz",
    "Innsbruck",
    "Klagenfurt am Wörthersee",
    "Linz",
    "Salzburg",
    "Wien",
    # Belgium
    "Antwerpen",
    "Brussel",
    "Liège",
    # Czech Republic
    "Brno",
    "Praha",
    # France
    "Calais",
    "Dijon",
    "Lille",
    "Lyon",
    "Metz",
    "Paris",
    "Reims",
    "Strasbourg",
    # Germany
    "Berlin",
    "Bremen",
    "Dortmund",
    "Dresden",
    "Duisburg",
    "Düsseldorf",
    "Erfurt",
    "Frankfurt am Main",
    "Hamburg",
    "Hannover",
    "Kassel",
    "Kiel",
    "Köln",
    "Leipzig",
    "Magdeburg",
    "Mannheim",
    "München",
    "Nürnberg",
    "Osnabrück",
    "Rostock",
    "Stuttgart",
    "Travemünde",
    # Italy - base-game cities only; Italia DLC cities are excluded.
    "Milano",
    "Torino",
    "Trieste",
    "Venezia",
    "Verona",
    # Luxembourg
    "Luxembourg",
    # Netherlands
    "Amsterdam",
    "Eindhoven",
    "Groningen",
    "Rotterdam",
    # Poland - western base-game cities only.
    "Poznań",
    "Szczecin",
    "Wrocław",
    # Slovakia
    "Bratislava",
    # Switzerland
    "Bern",
    "Genève",
    "Zürich",
    # United Kingdom
    "Aberdeen",
    "Birmingham",
    "Cambridge",
    "Cardiff",
    "Carlisle",
    "Dover",
    "Edinburgh",
    "Felixstowe",
    "Glasgow",
    "Grimsby",
    "Liverpool",
    "London",
    "Manchester",
    "Newcastle upon Tyne",
    "Plymouth",
    "Sheffield",
    "Southampton",
    "Swansea",
)

CITY_LOCATION_PREFIX = "City Discovered: "
DELIVERY_CITY_LOCATION_PREFIX = "Delivery City: "
DELIVERY_CITY_GOAL_LOCATION_PREFIX = "Delivery City Goal: "


def city_location_name(city_name: str) -> str:
    """Return the canonical Archipelago Location name for a city-discovery check."""
    return f"{CITY_LOCATION_PREFIX}{city_name}"


def delivery_city_location_name(city_name: str) -> str:
    """Return the reward Location name for a completed-delivery city check."""
    return f"{DELIVERY_CITY_LOCATION_PREFIX}{city_name}"


def delivery_city_goal_location_name(city_name: str) -> str:
    """Return the internal Location name used to count a city toward the final goal."""
    return f"{DELIVERY_CITY_GOAL_LOCATION_PREFIX}{city_name}"


if len(BASE_GAME_CITIES) != len(set(BASE_GAME_CITIES)):
    raise RuntimeError("BASE_GAME_CITIES contains duplicate city names")
