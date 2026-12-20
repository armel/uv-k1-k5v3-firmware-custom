#!/usr/bin/env python3
"""APRS DIGI read-only texts (the callsign is the radio's MyCall)."""
import os
import sys

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
from app_assets import Assets

a = Assets("APRSDIGI")
a.text("T_TITLE", "APRS DIGI")
a.text("T_WAIT", "WAIT")
a.text("T_HOLD", "HOLD")
a.text("T_TX", "TX")
a.text("T_DENIED", "DENIED")
a.text("T_NOCALL", "Set MyCall")   # MyCall empty or not AX.25
a.text("T_RX", "RX  ")
a.text("T_DIGI", "DIGI ")
a.text("T_DUPE", "DUP ")
a.text("T_DROP", "DROP ")
a.text("T_DBM", "dBm")
a.const("T_TITLE_CHARS", len("APRS DIGI"))

if __name__ == "__main__":
    a.main()
