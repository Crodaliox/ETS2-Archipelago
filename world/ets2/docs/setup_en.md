# Euro Truck Simulator 2 Setup Guide

## Developer test setup

1. Install and run the Archipelago source checkout with a supported Python version.
2. Place this World package in `worlds/ets2/` alongside the ETS2 client modules (`client.py`,
   `bridge.py`, `components.py`, and `config.py`).
3. Run `ModuleUpdate.py` from the Archipelago repository if its dependencies have not yet been
   installed.
4. Generate a test multiworld that includes **Euro Truck Simulator 2**.
5. Start the ETS2 Archipelago client from the repository root with:

   ```powershell
   py -3.13 -m worlds.ets2.client
   ```

6. Connect the client to the generated room using its `/connect` command or a server address.

## Current limitations

This is only the first World-generation and client-connection test. The C++ SPF plugin bridge is
not implemented yet. Consequently, the client can connect to an Archipelago slot, but it cannot
apply received items to ETS2 until the plugin-side TCP protocol is implemented.

The two delivery locations are test placeholders. Do not use this prototype as a published or
finished ETS2 Archipelago game yet.
