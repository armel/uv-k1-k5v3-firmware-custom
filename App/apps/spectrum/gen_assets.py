#!/usr/bin/env python3
# Spectrum read-only assets: the labels and gain tables of the TEXT and STILL
# leaves, read with api->asset_read into the buffer they print from.
import os
import struct
import sys

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
from app_assets import Assets

a = Assets("SPECTRUM")

# Modulation, top right: indexed by the setting, the last entry for any other
# value (the resident analyser's "?").
MOD = [" FM", " AM", "USB", "BYP", "RAW", "?"]
a.table("T_MOD", MOD)
a.const("T_MOD_UNKNOWN", len(MOD) - 1)

# Listening bandwidth, under it: indexed by listen_bw (0..2).
a.table("T_BW", ["  25k", "12.5k", "6.25k"])

# Status line in automatic mode, indexed by SP_AUTO_WEAK/NORMAL/STRONG: every
# label has the same length, copied as is into the line (T_AUTO_CHARS).
AUTO = ["A:WEAK", "A:NORM", "A:STRG"]
if len({len(s) for s in AUTO}) != 1:
    sys.exit("T_AUTO: the labels must have the same length")
a.table("T_AUTO", AUTO)
a.const("T_AUTO_CHARS", len(AUTO[0]))

# Gain menu of the STILL view, items 1..3: a record each, the name (NUL
# padded), then the gain in dB that each value of its REG_13 field selects
# (LNA short: 2 bits, LNA and PGA: 3 bits). One read per item.
GAIN_NAME = 5
GAIN = [
    ("LNAs", [-19, -16, -11, 0]),
    ("LNA",  [-24, -19, -14, -9, -6, -4, -2, 0]),
    ("PGA",  [-33, -27, -21, -15, -9, -6, -3, 0]),
]
blob = b""
for name, db in GAIN:
    if len(name) + 1 > GAIN_NAME or len(db) > 8:
        sys.exit(f"GAIN: {name} does not fit its record")
    blob += name.encode("ascii").ljust(GAIN_NAME, b"\x00")
    blob += struct.pack("<8b", *(db + [0] * (8 - len(db))))
a.raw("GAIN", blob)
a.const("GAIN_STRIDE", GAIN_NAME + 8)
a.const("GAIN_DB", GAIN_NAME)

if __name__ == "__main__":
    a.main()
