#!/usr/bin/env python3
"""Shared APRS assets for the paged UI.

One packed copy of the 49 useful 20x20 symbols is shared by RX, TX and Edit.
The source page format spends 24 bits on each 20-pixel column; pack them as one
continuous 400-bit stream per icon instead.  The root expands a selected icon
straight into the framebuffer, with no persistent RAM and no per-icon index.
The paged app owns both its mutable station profile and its TX settings; the
proxy at offset zero points back into this same asset block.
"""
import os, struct, sys

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
from app_assets import Assets, cdefine
from aprs_symbols_20 import BITMAPS, BYTES_PER_ICON, CODES, WIDTH

PROXY_MAGIC = cdefine("app_config_proxy.h", "APP_CONFIG_PROXY_MAGIC")
PROFILE_MAGIC = cdefine("aprs_profile.h", "APRS_PROFILE_MAGIC")
PROFILE_LEN = cdefine("aprs_profile.h", "APRS_PROFILE_LEN")
COMMENT_MAX = cdefine("aprs_profile.h", "APRS_COMMENT_MAX")
STORE_OFFSET = cdefine("aprs_profile.h", "APRS_STORE_ASSET_OFFSET")
STORE_LEN = cdefine("aprs_profile.h", "APRS_STORE_LEN")
CFG_MAGIC = cdefine("aprs_profile.h", "APRS_TX_CFG_MAGIC")
PATH_MAX = cdefine("aprs_profile.h", "APRS_PATH_MAX")

# Station defaults. The callsign is the radio's MyCall setting.
SSID = 7
PATH = 1
LAT, LON = "4850.90N", "00216.25E"
SYMBOL = "/["
COMMENT = "Portable, UV-K5/K1 F4HWN firmware (github.com/armel)"
SYMBOL_HEIGHT = 20

# Profile order is append-only. Each editor label is stored as two independent
# eight-byte display rows; the second is blank for one-address paths.
PATHS = (
    (),
    ("WIDE1-1",),
    ("WIDE1-1", "WIDE2-1"),
    ("ARISS",),
    ("WIDE2-2",),
    ("WIDE1-1", "WIDE2-2"),
)
PATH_ROWS = (
    ("DIRECT", ""),
    ("WIDE1-1", ""),
    ("WIDE1-1", "WIDE2-1"),
    ("ARISS", ""),
    ("WIDE2-2", ""),
    ("WIDE1-1", "WIDE2-2"),
)
if len(PATHS) != PATH_MAX + 1 or len(PATH_ROWS) != len(PATHS):
    raise ValueError("APRS path assets do not match the profile indices")


def pack_symbols(bitmaps):
    """Strip the four unused page bits and pack each icon column-first."""
    if WIDTH != 20 or BYTES_PER_ICON != WIDTH * 3:
        raise ValueError("unexpected APRS symbol layout")
    packed = bytearray()
    for base in range(0, len(bitmaps), BYTES_PER_ICON):
        accumulator = 0
        valid = 0
        start = len(packed)
        for column in range(WIDTH):
            native = sum(bitmaps[base + page * WIDTH + column] << (8 * page)
                         for page in range(3))
            # aprs_symbols_20 lowers every source mask by one pixel.  The root
            # supplies that display shift (or four pixels for the editor).
            if native & 1 or native >> (SYMBOL_HEIGHT + 1):
                raise ValueError("APRS symbol uses a reserved page bit")
            accumulator |= (native >> 1) << valid
            valid += SYMBOL_HEIGHT
            while valid >= 8:
                packed.append(accumulator & 0xFF)
                accumulator >>= 8
                valid -= 8
        if valid or len(packed) - start != WIDTH * SYMBOL_HEIGHT // 8:
            raise ValueError("APRS symbol did not pack to 400 bits")
    return bytes(packed)


PACKED_BITMAPS = pack_symbols(BITMAPS)
PACKED_BYTES_PER_ICON = WIDTH * SYMBOL_HEIGHT // 8

# Page-4 columns of the 7x9 framed overlay badge at y=33. The RX leaf derives
# page 5 from these bits, preserving the base glyph below the white gutter, and
# draws the character with the firmware's asset-backed 3x5 print service.
OVERLAY_BADGE = bytes((0xFE, 0x02, 0x02, 0x02, 0x02, 0x02, 0xFE, 0x00))


def block(items):
    """NUL-terminated, individually word-padded strings and their offsets."""
    out = bytearray()
    offsets = {}
    for name, value in items:
        offsets[name] = len(out)
        raw = value.encode("ascii") + b"\0"
        out += raw + b"\0" * (-len(raw) % 4)
    return bytes(out), offsets


def addr(call):
    call, _, ssid = call.upper().partition("-")
    if not 1 <= len(call) <= 6 or not call.isalnum():
        raise ValueError(f"bad AX.25 address {call!r}")
    return bytes(ord(c) << 1 for c in call.ljust(6)) + bytes((0x60 | int(ssid or 0) << 1,))


position = bytes(int(c) for c in LAT + LON if c.isdigit())
hemisphere = int(LAT[-1] == "S") | int(LON[-1] == "W") << 1
comment = COMMENT.encode("ascii")
profile = (struct.pack("<IBBBB", PROFILE_MAGIC, len(comment), PATH << 4 | SSID,
                       CODES.index(SYMBOL), hemisphere) + position +
           comment.ljust(COMMENT_MAX, b" "))
config = bytes((CFG_MAGIC, 66, 0, 0, 0))
store = profile + config
if len(profile) != PROFILE_LEN or len(store) != STORE_LEN:
    raise ValueError("APRS store layout changed")

proxy = struct.pack("<I16sHBBI", PROXY_MAGIC, b"APRS".ljust(16, b"\0"),
                    STORE_OFFSET, STORE_LEN, 0, PROFILE_MAGIC)
if len(proxy) != STORE_OFFSET:
    raise ValueError("APRS store offset no longer follows its proxy")
# RX: the former one-read UI block, except the four-byte dBm suffix in code.
rx_ui, rx = block([
    ("TITLE", "APRS RX"), ("WAIT", "WAIT"),
    ("KMH", "km/h "), ("CUSTOM", "Custom-"), ("DBM", "dBm"),
])
messages = ["Emergency", "Priority", "Special", "Committed",
            "Returning", "In Service", "En Route", "Off Duty"]
rx["MSG"] = len(rx_ui)
rx_ui += b"".join(s.encode("ascii").ljust(11, b"\0") for s in messages)
rx["MIC"] = len(rx_ui)

def mic_code(c):
    digit = 15
    for base in (ord("0"), ord("A"), ord("P")):
        if base <= c < base + 10:
            digit = c - base
    custom = ord("A") <= c <= ord("K")
    bit = c >= ord("P") or custom
    return digit | (int(bit) << 4) | (int(custom) << 7)

rx_ui += bytes(mic_code(c) for c in range(128))
assert len(rx_ui) == 252

tx_ui, tx = block([
    ("TITLE", "APRS TX"), ("TX", "TRANSMIT"), ("DENIED", "TX denied"),
    ("NOCALL", "Set MyCall"),     # MyCall empty or not AX.25, as everywhere
    ("LVL", "lvl "), ("TW", "  tw "), ("SENT", "  sent "),
])
assert len(tx_ui) == 68

edit_ui, edit = block([
    ("TITLE", "APRS EDIT"), ("MODE_UP", "ABC"), ("MODE_LO", "abc"),
    ("MODE_NUM", "123"), ("NOCALL", "Set MyCall"), ("INVALID", "Invalid value"),
    ("MISSING1", "TX/FW MISMATCH"), ("MISSING2", "UPDATE REQUIRED"),
])
edit["MENU"] = len(edit_ui)
edit_ui += b"".join(s.encode("ascii").ljust(12, b"\0")
                    for s in ("Call", "SSID", "Lat", "Lon", "Path", "Symbol", "Comm."))
edit["PATHS"] = len(edit_ui)
edit_ui += b"".join(first.encode("ascii").ljust(8, b"\0") +
                    second.encode("ascii").ljust(8, b"\0")
                    for first, second in PATH_ROWS)
assert len(edit_ui) == 264

msg_ui, msg = block([
    ("TITLE", "APRS MSG"), ("COUNT", "0/3"), ("ID", "ID 00"), ("TRY", "TRY 0/3"),   # digits set by the leaf
    ("NO_TO", "Set To"), ("NO_TEXT", "Set Text"), ("INVALID", "Invalid value"),
])
msg["MENU"] = len(msg_ui)
msg_ui += b"".join(s.encode("ascii").ljust(8, b"\0")
                   for s in ("Send", "To", "Text", "Send", "To"))   # the index wraps
# The length capsule of To, then of Text, with the same stride; the limits are
# the leaf's DEST_MAX and TEXT_MAX_LEN.
msg["RATIO"] = len(msg_ui)
msg_ui += b"".join(s.encode("ascii").ljust(8, b"\0") for s in ("00/09", "00/67"))

# The state capsule, one label per MSG_* state of the leaf from MSG_TX on.
# (offset, length) byte pairs come first, so that the leaf selects and sizes it
# with one indexed lookup.
MSG_STATES = ("TRANSMIT", "WAIT ACK", "ACK", "NO ACK", "NOT SENT", "Set MyCall")
msg["STATES"] = len(msg_ui)
state_info = bytearray()
state_text = bytearray()
state_text_at = len(msg_ui) + len(MSG_STATES) * 2
for value in MSG_STATES:
    raw = value.encode("ascii")
    state_info += bytes((state_text_at + len(state_text), len(raw)))
    state_text += raw + b"\0"
msg_ui += state_info + state_text
if len(msg_ui) >= 256:
    raise ValueError("APRS message UI no longer fits byte offsets")

# The digipeater page: its states, then its counters' labels (the label sets
# where the bold count starts, as in the former APRS DIGI app).
digi_ui, digi = block([
    ("TITLE", "APRS DIGI"), ("WAIT", "WAIT"), ("HOLD", "HOLD"), ("TX", "TX"),
    ("DENIED", "DENIED"), ("NOCALL", "Set MyCall"),
    ("RX", "RX  "), ("DIGI", "DIGI "), ("DUPE", "DUP "), ("DROP", "DROP "),
    ("DBM", "dBm"),
])
if len(digi_ui) >= 256:
    raise ValueError("APRS digipeater UI no longer fits byte offsets")

a = Assets("APRS")
a.prefix("CFG_PROXY", proxy)
a.prefix("STORE", store)
a.raw("RX_UI", rx_ui)
a.raw("TX_UI", tx_ui)
a.raw("EDIT_UI", edit_ui)
a.raw("SYM_CODES", "".join(CODES).encode("ascii"))
a.raw("RX_OVERLAY_BADGE", OVERLAY_BADGE)
a.raw("EDIT_KEYMAP", b"".join(s.encode("ascii").ljust(6, b"\0")
                               for s in (" ()/:", ".,?!-", "ABC", "DEF", "GHI",
                                         "JKL", "MNO", "PQRS", "TUV", "WXYZ")))
a.raw("MSG_UI", msg_ui)
a.raw("DIGI_UI", digi_ui)
a.raw("RX_ICONS", bytes((
    0x1C, 0x1C, 0x3E, 0x7F, 0x00, 0x22, 0x1C, 0x41, 0x22, 0x1C,   # the speaker
    0x00, 0x00, 0x00, 0x00, 0x00,       # the scroll marks: none, up, down, both
    0x04, 0x06, 0x07, 0x06, 0x04,
    0x10, 0x30, 0x70, 0x30, 0x10,
    0x14, 0x36, 0x77, 0x36, 0x14,
)))
a.raw("TX_ICONS", bytes((
    0x3E, 0x7F, 0x41, 0x75, 0x75, 0x75, 0x7D, 0x7F, 0x3E,
    0x04, 0x06, 0x07, 0x06, 0x04,
    0x10, 0x30, 0x70, 0x30, 0x10,
    0x14, 0x36, 0x77, 0x36, 0x14,
)))
a.raw("AX25_DESTINATION", bytes((0x82, 0xA0, 0xB4, 0x96, 0x6A, 0x40, 0x60)))
# Paths 1 and 2 share their leading WIDE entries. Paths 3 onward are complete,
# consecutive presets so the codec needs only one flash read for every path.
path_calls = PATHS[1] + PATHS[2][1:] + sum(PATHS[3:], ())
AX25_PATHS_DATA = b"".join(addr(call) for call in path_calls)
a.raw("AX25_PATHS", AX25_PATHS_DATA)
a.raw("SYM_BITMAPS", PACKED_BITMAPS)

for name, value in rx.items(): a.const("RX_T_" + name, value)
for name, value in tx.items(): a.const("TX_T_" + name, value)
for name, value in edit.items(): a.const("EDIT_T_" + name, value)
for name, value in msg.items(): a.const("MSG_T_" + name, value)
for name, value in digi.items(): a.const("DIGI_T_" + name, value)
a.const("RX_T_MSG_STRIDE", 11)
a.const("EDIT_T_MENU_STRIDE", 12)
a.const("MSG_T_MENU_STRIDE", 8)
a.const("EDIT_T_PATHS_STRIDE", 16)
a.const("EDIT_KEYMAP_STRIDE", 6)
a.const("SYM_COUNT", len(CODES))
a.const("SYM_W", WIDTH)
a.const("SYM_BITS_PER_COL", SYMBOL_HEIGHT)
a.const("SYM_PACKED_BYTES", PACKED_BYTES_PER_ICON)
a.const("COMMENT_MAX", COMMENT_MAX)
a.const("COMMENT_LIMIT", 64)
a.const("PROFILE_LEN", PROFILE_LEN)

if __name__ == "__main__":
    a.main()
