"""Shared constants for the ETS2 Archipelago client and World."""

GAME_NAME = "Euro Truck Simulator 2"
CLIENT_DISPLAY_NAME = "Euro Truck Simulator 2 Client"

BRIDGE_HOST = "127.0.0.1"
BRIDGE_PORT = 39821
BRIDGE_PROTOCOL_VERSION = 1

# Must match the names and item_kind values in items.py and main.cpp.
ITEM_KIND_BY_NAME = {
    "Temporary Quick Job": "temporary_quick_job",
    "Permanent Quick Job": "permanent_quick_job",
    "Nothing": "no_effect",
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
    "Skill Upgrade: Long Distance": "skill_long_distance",
    "Skill Upgrade: High Value Cargo": "skill_high_value",
    "Skill Upgrade: Fragile Cargo": "skill_fragile",
    "Skill Upgrade: Just-in-Time Delivery": "skill_just_in_time",
    "Skill Upgrade: Eco Driving": "skill_eco_driving",
    "Skill Upgrade: ADR": "skill_adr",
    "Delivery City Completed": "delivery_city_completed",
}

STATE_DIRECTORY_NAME = "ETS2Archipelago"
STATE_FILE_NAME = "client_state.json"
MAX_SAFE_LOCATION_ID = (2**53) - 1
