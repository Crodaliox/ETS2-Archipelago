"""WebHost documentation configuration for the ETS2 World."""

from BaseClasses import Tutorial
from worlds.AutoWorld import WebWorld


class ETS2WebWorld(WebWorld):
    theme = "dirt"

    setup_en = Tutorial(
        "Euro Truck Simulator 2 Setup Guide",
        "Developer-test setup for the Euro Truck Simulator 2 Archipelago integration.",
        "English",
        "setup_en.md",
        "setup/en",
        ["ETS2 Archipelago contributors"],
    )
    tutorials = [setup_en]
