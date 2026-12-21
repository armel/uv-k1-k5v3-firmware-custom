#!/usr/bin/env python3
"""Packed AirCopy UI texts, preloaded once before a transfer."""
import os
import sys

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
from app_assets import Assets

UI = [
    ("T_FLASH_CONTEXT", "RX LINK"),
    # The UI leaf replaces '?' with the MiB capacity from APP_FLASH_INFO.
    ("T_REPLACE_ALL", "REPLACE FULL ?MB?"),
    ("T_RESTART_AFTER", "RESTART REQUIRED AFTER COPY"),
    ("T_EXIT", "EXIT"),
    ("T_CANCEL", "CANCEL"),
    ("T_MENU", "MENU"),
    ("T_TITLE", "AIRCOPY"),
    ("T_AIR_FREQ", "434.50000"),
    ("T_UART", "UART 460800"),
    ("T_NO_POWER", "DO NOT POWER OFF"),
    ("T_INCOMPLETE", "COPY INCOMPLETE"),
    ("T_FLASH_REPLACED", "FLASH REPLACED"),
    ("T_SETTINGS_UPDATED", "SETTINGS UPDATED"),
]

RANGES = [
    "1-128",
    "129-256",
    "257-384",
    "385-512",
    "513-640",
    "641-768",
    "769-896",
    "897-1024",
    "SETTINGS",
    "ALL MEM+SET",
    "FLASH ?M",
]

ROLES = ["RX", "TX"]
LINKS = ["AIR", "LINK"]

# Indexed directly by AC_* status. READY and CONFIRM never reach a transfer
# leaf, but keeping every enum value makes the lookup branch-free.
STATUSES = [
    "READY",
    "CONFIRM",
    "TRANSFER",
    "TRANSFER OK",
    "TRANSFER FAILED",
    "CANCELLED",
    "POWER CYCLE",
]

a = Assets("AIRCOPY")
ui_size = 0
for name, text in UI:
    pad = -(len(text) + 1) % 4
    a.text(name, text + "\0" * pad)
    ui_size += len(text) + 1 + pad
a.table("T_RANGE", RANGES, stride=16)
a.table("T_ROLE", ROLES, stride=4)
a.table("T_LINK", LINKS, stride=5)
a.table("T_STATUS", STATUSES, stride=16)
a.u8("RANGE_WIDTH", [20, 28, 28, 28, 28, 28, 28, 32, 32, 44, 32])
ui_size += (len(RANGES) * 16 + len(ROLES) * 4 + len(LINKS) * 5 +
            len(STATUSES) * 16 + len(RANGES))
a.const("UI_SIZE", ui_size)
a.main()
