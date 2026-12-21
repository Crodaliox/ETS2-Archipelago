"""Access rules and completion condition for the minimal ETS2 World."""


REQUIRED_ITEMS = (
    "Temporary Quick Job",
    "Permanent Quick Job",
)


def set_rules(world) -> None:
    """The prototype is complete after both supported slot items are received.

    Both test delivery locations are reachable from the starting Career region;
    their checks are reported by the future SPF-to-Python bridge.
    """
    player = world.player
    world.multiworld.completion_condition[player] = (
        lambda state: state.has_all(REQUIRED_ITEMS, player)
    )
