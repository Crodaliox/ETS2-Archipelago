"""Item definitions for the minimal ETS2 Archipelago World."""

from __future__ import annotations

from typing import TYPE_CHECKING

from BaseClasses import Item, ItemClassification

from .config import GAME_NAME

if TYPE_CHECKING:
    from .world import ETS2World


# Keep these names synchronized with config.ITEM_KIND_BY_NAME in the client.
# IDs are deliberately stable and below JavaScript's maximum safe integer.
ITEM_ID_BASE = 0x455453320000  # "ETS2" marker in hexadecimal

ITEM_NAME_TO_ID: dict[str, int] = {
    "Temporary Quick Job": ITEM_ID_BASE + 1,
    "Permanent Quick Job": ITEM_ID_BASE + 2,
}


class ETS2Item(Item):
    game = GAME_NAME


ITEM_CLASSIFICATIONS: dict[str, ItemClassification] = {
    "Temporary Quick Job": ItemClassification.progression,
    "Permanent Quick Job": ItemClassification.progression,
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
    """Add exactly one copy of each prototype item to the multiworld pool."""
    item_pool = [
        world.create_item("Temporary Quick Job"),
        world.create_item("Permanent Quick Job"),
    ]
    world.multiworld.itempool.extend(item_pool)
