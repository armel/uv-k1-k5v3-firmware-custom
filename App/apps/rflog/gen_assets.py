#!/usr/bin/env python3
# RF Log read-only assets: texts, filter and TX power labels, the F icon.
#
#   ./gen_assets.py rflog_assets.bin rflog_assets.h
import os, sys
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from app_assets import Assets

a = Assets("RFLOG")
a.text("T_TITLE", "RF LOG")       # status bar, top left
a.text("T_NOLOG", "NO LOG")
a.text("T_CLEAR", "CLEAR LOG")
a.text("T_SURE", "SURE?")
a.text("T_WAIT", "CLEARING")
a.text("T_OFF", "OFF")          # status bar: RfLog is off, nothing new is logged
a.text("T_TX", "TX")
a.text("T_RX", "RX")
# Status-bar filter by g.filter (F_ALL, F_RX, F_TX).
a.table("FILTER", ["ALL", "RX", "TX"])
# TX power labels by level (OUTPUT_POWER_USER..OUTPUT_POWER_HIGH).
a.table("PWR_ID", ["USER", "LOW1", "LOW2", "LOW3", "LOW4", "LOW5", "MID", "HIGH"])
a.u8("BMP_F", [0x3e, 0x7f, 0x41, 0x75, 0x75, 0x75, 0x7d, 0x7f, 0x3e])
a.main()
