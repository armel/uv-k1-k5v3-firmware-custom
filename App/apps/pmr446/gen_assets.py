#!/usr/bin/env python3
# Copyright 2026 Johan Denoyer (F4WAT) - https://github.com/jdenoy
# PMR446 assets: the firmware's CTCSS/DCS tables, read from App/dcs.c so they
# cannot drift, and the PMR446 numbering of the codes (38 CTCSS, 83 DCS).
#
#   ./gen_assets.py pmr446_assets.bin pmr446_assets.h
import os, re, sys
sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
from app_assets import Assets

src = open(os.path.join(HERE, "..", "..", "dcs.c")).read()
def c_array(name):
    body = re.search(name + r"\[[^]]*\]\s*=\s*\{([^}]*)\}", src).group(1)
    return [int(v, 0) for v in re.findall(r"0[xX][0-9a-fA-F]+|\d+", body)]

ctcss, dcs = c_array("CTCSS_Options"), c_array("DCS_OptionsLow")
ct_pmr = [i for i in range(len(ctcss)) if i not in c_array("CTCSS_ExtraIdx")]
dcs_pmr = [i for i in range(len(dcs)) if i not in c_array("DCS_ExtraIdx")]
if (len(ctcss), len(dcs), len(ct_pmr), len(dcs_pmr)) != (50, 104, 38, 83):
    sys.exit("App/dcs.c tables changed")

a = Assets("PMR446")
a.u16("CTCSS", ctcss)         # Hz x 10, by firmware index
a.u8("DCS_LOW", dcs)          # DCS code = DCS_LOW[i] | 0x100 from index 64
a.u8("PMR_CODES", ct_pmr + dcs_pmr)   # PMR446 number - 1 -> firmware index
a.u8("POWER_NAMES", b"".join(n.ljust(6, b"\0") for n in     # LOW1 to HIGH
     (b"20mW", b"125mW", b"250mW", b"500mW", b"1W", b"2W", b"5W")))
a.main()
