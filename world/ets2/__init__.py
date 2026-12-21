"""Archipelago World package for Euro Truck Simulator 2."""

# Register the optional Archipelago Launcher component.
from . import components as components

# Register the actual World implementation with Archipelago.
from .world import ETS2World as ETS2World

__all__ = ["ETS2World"]
