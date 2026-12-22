"""Item definitions for the ETS2 Archipelago World."""

from __future__ import annotations

from typing import TYPE_CHECKING

from BaseClasses import Item, ItemClassification

from .config import GAME_NAME
from .regions import ORIGIN_REGION_NAME

if TYPE_CHECKING:
    from .world import ETS2World




# Do not change already-published IDs. The two Quick Job IDs are retained from
# the original smoke-test World. New item IDs are allocated after them.
ITEM_ID_BASE = 0x455453320000  # "ETS2" marker in hexadecimal

# Human-readable Archipelago item name -> bridge item_kind expected by main.cpp.
# Keep all 26 entries here so their numeric IDs never shift. Four brand-only
# commands are retained for compatibility with old seeds, but are no longer
# placed in newly generated item pools (see BRAND_ONLY_TRUCK_ITEMS below).
TRUCK_ITEM_KIND_BY_NAME: dict[str, str] = {
    "Truck: DAF": "truck_daf",
    "Truck: DAF 2021": "truck_daf_2021",
    "Truck: DAF XD": "truck_daf_xd",
    "Truck: DAF XF Electric": "truck_daf_xf_electric",
    "Truck: DAF XF Euro 6": "truck_daf_xf_euro6",
    "Truck: Iveco": "truck_iveco",
    "Truck: Iveco Hi-Way": "truck_iveco_h",
    "Truck: Iveco S-Way": "truck_iveco_sway",
    "Truck: MAN": "truck_man",
    "Truck: MAN TGX 2020": "truck_man_tgx_2020",
    "Truck: MAN TGX Euro 6": "truck_man_tgx_euro6",
    "Truck: Mercedes-Benz": "truck_mercedes",
    "Truck: Mercedes-Benz Actros 2014": "truck_mercedes_actros_2014",
    "Truck: Renault E-Tech T": "truck_renault_etech_t",
    "Truck: Renault Magnum": "truck_renault_m",
    "Truck: Renault Premium": "truck_renault_p",
    "Truck: Renault T": "truck_renault_t",
    "Truck: Scania R": "truck_scania_r",
    "Truck: Scania R 2016": "truck_scania_r_2016",
    "Truck: Scania S 2016": "truck_scania_s_2016",
    "Truck: Scania S 2024": "truck_scania_s_2024e",
    "Truck: Scania Streamline": "truck_scania_streamline",
    "Truck: Volvo FH16": "truck_volvo_fh16",
    "Truck: Volvo FH16 2012": "truck_volvo_fh16_2012",
    "Truck: Volvo FH 2021": "truck_volvo_fh_2021",
    "Truck: Volvo FH 2024": "truck_volvo_fh_2024",
}

# These commands identify only a manufacturer, not a specific truck model.
# The user has tested at least `cheat truck iveco` and found no in-game effect.
# Exclude all four equivalent brand-only rewards from new seeds.
BRAND_ONLY_TRUCK_ITEMS = {
    "Truck: DAF",
    "Truck: Iveco",
    "Truck: MAN",
    "Truck: Mercedes-Benz",
}

# Only these model-specific truck rewards are added to newly generated pools.
SUPPORTED_TRUCK_ITEM_NAMES = tuple(
    name for name in TRUCK_ITEM_KIND_BY_NAME
    if name not in BRAND_ONLY_TRUCK_ITEMS
)

# Keep the original item IDs, including the four legacy brand-only entries.
ITEM_NAME_TO_ID: dict[str, int] = {
    "Temporary Quick Job": ITEM_ID_BASE + 1,
    "Permanent Quick Job": ITEM_ID_BASE + 2,
}

for offset, item_name in enumerate(TRUCK_ITEM_KIND_BY_NAME, start=3):
    ITEM_NAME_TO_ID[item_name] = ITEM_ID_BASE + offset

# A neutral filler item is needed because the number of city Locations is
# larger than the fixed progression-item pool. The C++ bridge will acknowledge
# and deliberately ignore its `no_effect` kind.
ITEM_NAME_TO_ID["Nothing"] = ITEM_ID_BASE + 100


class ETS2Item(Item):
    game = GAME_NAME


ITEM_CLASSIFICATIONS: dict[str, ItemClassification] = {
    "Temporary Quick Job": ItemClassification.progression,
    "Permanent Quick Job": ItemClassification.progression,
    # Keep classifications for legacy IDs so previously generated seeds remain
    # representable by the World data package.
    **{name: ItemClassification.progression for name in TRUCK_ITEM_KIND_BY_NAME},
    "Nothing": ItemClassification.filler,
}


def create_item(world: ETS2World, name: str) -> ETS2Item:
    """Create one ETS2 item with its registered ID and classification."""
    try:
        item_id = ITEM_NAME_TO_ID[name]
        classification = ITEM_CLASSIFICATIONS[name]
    except KeyError as exc:
        raise KeyError(f"Unknown {GAME_NAME} item: {name!r}") from exc

    return ETS2Item(name, classification, item_id, world.player)


def create_items(world: ETS2World) -> None:
    """Create configured rewards and fill the remaining locations."""

    # Nombre de Permanent Quick Jobs défini dans le YAML.
    permanent_job_count = int(
        world.options.permanent_quick_job_count.value
    )

    # Récompenses fixes.
    fixed_item_names = [
        "Temporary Quick Job",
        *("Permanent Quick Job" for _ in range(permanent_job_count)),
        *SUPPORTED_TRUCK_ITEM_NAMES,
    ]

    # Vérifier que le nombre d'objets ne dépasse pas le nombre de locations.
    actual_location_count = len(
        world.get_region(ORIGIN_REGION_NAME).locations
    )

    missing_item_count = actual_location_count - len(fixed_item_names)

    if missing_item_count < 0:
        raise ValueError(
            f"ETS2 has {len(fixed_item_names)} fixed items "
            f"(including {permanent_job_count} Permanent Quick Jobs) "
            f"but only {len(ORIGIN_REGION_NAME)} locations. "
            "Reduce the number of Permanent Quick Jobs or add more locations."
        )

    # Ajouter les récompenses fixes.
    world.multiworld.itempool.extend(
        world.create_item(name) for name in fixed_item_names
    )

    # Remplir les emplacements restants.
    use_temporary_jobs = bool(
        world.options.fill_empty_locations_with_temporary_jobs
    )

    filler_name = "Temporary Quick Job" if use_temporary_jobs else "Nothing"

    world.multiworld.itempool.extend(
        world.create_item(filler_name)
        for _ in range(missing_item_count)
    )
