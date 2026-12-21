"""Configuration shared by the ETS2 Archipelago world and Launcher component."""

GAME_NAME = "Euro Truck Simulator 2"
CLIENT_DISPLAY_NAME = "Euro Truck Simulator 2 Client"

# The bridge binds to loopback only. The SPF plugin connects to this port.
BRIDGE_HOST = "127.0.0.1"
BRIDGE_PORT = 39821
BRIDGE_PROTOCOL_VERSION = 1

# Must match the names used by the future ETS2 world package.
# These are names, not numeric IDs: the IDs come from the world's datapackage.
ITEM_KIND_BY_NAME = {
    "Temporary Quick Job": "temporary_quick_job",
    "Permanent Quick Job": "permanent_quick_job",
}

# The state file is outside the Archipelago source tree so updates do not erase it.
STATE_DIRECTORY_NAME = "ETS2Archipelago"
STATE_FILE_NAME = "client_state.json"

# Archipelago location IDs are JSON numbers and must remain within exact JS integer range.
MAX_SAFE_LOCATION_ID = (2**53) - 1
