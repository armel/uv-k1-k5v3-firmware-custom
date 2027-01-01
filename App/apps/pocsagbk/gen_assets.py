#!/usr/bin/env python3
# POCSAG BK read-only assets: the screen texts and the status-bar marks.
#
# The UI texts come first, each padded to a multiple of 4 bytes: draw() reads
# them in one asset_read into a word-aligned stack block, so every text costs a
# 2-byte sp-relative add instead of a literal-pool load and a pool word.
#
#   ./gen_assets.py pocsagbk_assets.bin pocsagbk_assets.h
import os, sys
sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
from app_assets import Assets

# The title per dialect (key 6: DAPNET, ASTRID) and rate (key 5: 2400, 1200,
# 512), the same length, so draw() picks one by T_TITLE + 8 x (dialect x 4 +
# rate); the help's (MENU) in DAPNET's unused 4th slot (KEYS_TITLE). The
# version is in the .app header.
TITLES = tuple(d + r for d in ("DP", "AS") for r in ("2400", "1200", " 512", "    "))
TITLES = TITLES[:3] + (" KEYS ",) + TITLES[4:]
assert all(len(t) == len(TITLES[0]) and 4 <= len(t) <= 7 for t in TITLES)   # 8 B each
# key 4: a page without text, centred (NOTEXT_X): same length
NOTEXT = ("Tone Only", "Text Lost")
assert len(NOTEXT[0]) == len(NOTEXT[1])

UI = [
    ("T_TITLE",  TITLES[0]),
    ("T_DP1200", TITLES[1]),
    ("T_DP512",  TITLES[2]),
    ("T_KEYS",   TITLES[3]),               # MENU: the help
    ("T_AS2400", TITLES[4]),
    ("T_AS1200", TITLES[5]),
    ("T_AS512",  TITLES[6]),
    ("T_DBM",    "dBm  f"),                 # "-89dBm  f3  2400  2m15"
    ("T_SEP",    "  "),                     # 27 characters at most (a tiny row holds 32)
    ("T_TONE",   NOTEXT[0]),                # key 4: an address alone
    ("T_LOST",   NOTEXT[1]),                # key 4: characters came, none was read
    ("T_S",      "S"),                      # no page yet, or key 3: "S12 ok4500 fx40 bad12"
    ("T_OK",     " ok"),
    ("T_FX",     " fx"),
    ("T_BAD",    " bad"),
    ("T_ST",     "st"),                     # "st0 sl0 tr0 ck+42"
    ("T_SL",     " sl"),
    ("T_TR",     " tr"),
    ("T_CK",     " ck"),
    ("T_HINT",   "MENU: keys"),             # no page yet: centred on line 2
    ("T_HKEYS",  "2 Clear  3 Counters  UP/DN Pages"),   # the help: a tiny row
    ("T_HBACK",  "EXIT/MENU Back"),
]
assert len(UI[-2][1]) <= 32

a = Assets("POCSAGBK")
ui_size = 0
for name, s in UI:
    pad = -(len(s) + 1) % 4                 # keep every offset word-aligned
    a.text(name, s + "\0" * pad)
    ui_size += len(s) + 1 + pad
a.const("UI_SIZE", ui_size)
a.const("T_TITLE_CHARS", len(TITLES[0]))
a.const("NOTEXT_CHARS", len(NOTEXT[0]))
a.const("KEYS_TITLE", TITLES.index(" KEYS "))

# The help (MENU): a key and its value on each of lines 0-4, 18 characters,
# the value at the right; 4 of them a key, picked by the setting's byte
# (HELP_OF in the app, the same order): the rate 0-2, the mode (DAPNET 0-2,
# ASTRID 4-6: held at 3), key 4, key 7, the view (0, CW_COMPACT: 3). Read a
# row at a time into the formatting buffer: not on draw()'s stack.
HELP = [("5 Rate",      ("2400", "1200", "512", "")),
        ("6 Dialect",   ("DAPNET", "DAPNET", "DAPNET", "ASTRID")),
        ("4 Tone-only", ("off", "on", "", "")),
        ("7 Filter",    ("VFO", "wide", "", "")),
        ("* View",      ("normal", "", "", "compact"))]
a.table("HELP", [k + v.rjust(18 - len(k)) if v else "" for k, vs in HELP for v in vs], stride=20)
a.const("HELP_ROWS", len(HELP))

# The status bar from x = 59 (SPK_X), in one asset_read, as APRS RX: the speaker
# icon (bit 0 of the index), 3 blank columns, then the scroll marks at x = 72,
# up (bit 1) in bits 0-2, down (bit 2) in bits 4-6. 8 variants of TAIL_W bytes.
SPK = [0x1c,0x1c,0x3e,0x7f,0x00,0x22,0x1c,0x41,0x22,0x1c]   # FoxHunt's
UP, DN = [0x04, 0x06, 0x07, 0x06, 0x04], [0x10, 0x30, 0x70, 0x30, 0x10]
tail = []
for i in range(8):
    tail += (SPK if i & 1 else [0] * len(SPK)) + [0] * 3
    tail += [(u if i & 2 else 0) | (d if i & 4 else 0) for u, d in zip(UP, DN)]
a.u8("BMP_TAIL", tail)
a.const("TAIL_W", len(tail) // 8)
# Key 4 on: an outlined bell (a tone-only pager only rings), read to x = 45-52
# (TONE_X): between the title capsule (x <= 26) and the speaker icon
# (x >= 59).
a.u8("BMP_TONE", [0x20, 0x3c, 0x22, 0x61, 0x61, 0x22, 0x3c, 0x20])
if __name__ == "__main__":
    a.main()
