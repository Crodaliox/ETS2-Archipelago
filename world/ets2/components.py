"""Launcher registration for the ETS2 Archipelago world.

Place this file in worlds/ets2/components.py and import it from
worlds/ets2/__init__.py when the ETS2 World package is created.
"""

from worlds.LauncherComponents import Component, Type, components, launch

from .config import CLIENT_DISPLAY_NAME, GAME_NAME


def run_ets2_client(*args: str) -> None:
    # Lazy import keeps CommonClient dependencies out of Launcher startup.
    from .client import run_client_process

    launch(run_client_process, name=CLIENT_DISPLAY_NAME, args=args)


components.append(
    Component(
        CLIENT_DISPLAY_NAME,
        func=run_ets2_client,
        game_name=GAME_NAME,
        component_type=Type.CLIENT,
        supports_uri=True,
        description="Connect Euro Truck Simulator 2 to an Archipelago multiworld.",
    )
)
