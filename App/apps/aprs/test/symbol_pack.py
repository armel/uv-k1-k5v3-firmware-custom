#!/usr/bin/env python3
"""Host model for the root's fixed-size APRS symbol unpacker."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
sys.path.insert(0, os.path.join(HERE, "..", ".."))

from gen_assets import (AX25_PATHS_DATA, MSG_BOTTOM_LABELS, OVERLAY_BADGE,
                        PACKED_BITMAPS, PACKED_BYTES_PER_ICON, PATHS, PATH_ROWS,
                        SYMBOL_HEIGHT, addr, edit, edit_ui, msg, msg_ui)
from aprs_symbols_20 import BITMAPS, BYTES_PER_ICON, CODES, WIDTH


def unpack(index, shift):
    source = PACKED_BITMAPS[index * PACKED_BYTES_PER_ICON:
                            (index + 1) * PACKED_BYTES_PER_ICON]
    pages = bytearray(BYTES_PER_ICON)
    at = valid = bits = 0
    for column in range(WIDTH):
        while valid < SYMBOL_HEIGHT:
            bits |= source[at] << valid
            at += 1
            valid += 8
        pixels = (bits & ((1 << SYMBOL_HEIGHT) - 1)) << shift
        bits >>= SYMBOL_HEIGHT
        valid -= SYMBOL_HEIGHT
        for page in range(3):
            pages[page * WIDTH + column] = pixels & 0xFF
            pixels >>= 8
    assert at == len(source) and not valid and not bits
    return bytes(pages)


def badge(pages, glyph):
    """Host equivalent of RX's asset frame plus print_tiny(), at icon x=0."""
    out = bytearray(pages)
    for column, top in enumerate(OVERLAY_BADGE):
        out[column] = top
        out[WIDTH + column] = ((out[WIDTH + column] & 0xF8) |
                               ((top | top >> 7) & 3))
    for column, pixels in enumerate(glyph):
        out[2 + column] |= pixels << 3
    return bytes(out)


def resolve(table, code):
    """Host equivalent of RX's exact-pair-then-alternate fallback."""
    pair = table + code
    if pair in CODES:
        return CODES.index(pair), None
    if table < '0' or table == '\\' or '\\' + code not in CODES:
        return None, None
    return CODES.index('\\' + code), table


assert PACKED_BYTES_PER_ICON == 50
assert len(PACKED_BITMAPS) == len(CODES) * PACKED_BYTES_PER_ICON
for symbol in range(len(CODES)):
    native = BITMAPS[symbol * BYTES_PER_ICON:(symbol + 1) * BYTES_PER_ICON]
    assert unpack(symbol, 1) == native

    # Edit formerly loaded the native pages and shifted the 24-bit columns by
    # three more pixels. Packing removes the original one-pixel shift, so its
    # direct expansion uses four.
    edit_pages = unpack(symbol, 4)
    for column in range(WIDTH):
        before = sum(native[page * WIDTH + column] << (8 * page)
                     for page in range(3))
        after = sum(edit_pages[page * WIDTH + column] << (8 * page)
                    for page in range(3))
        assert after == (before << 3) & 0xFFFFFF

# The asset-backed frame plus the firmware's 3x5 D must produce the intended
# 7x9 badge and blank right/bottom gutter, without touching the rest.
assert OVERLAY_BADGE == bytes((0xFE, 0x02, 0x02, 0x02, 0x02, 0x02, 0xFE, 0x00))
native = unpack(CODES.index("\\&"), 1)
glyph = bytes((0x1F, 0x11, 0x0E))             # firmware gFont3x5['D']
overlaid = badge(native, glyph)
for column in range(WIDTH):
    before = sum(native[page * WIDTH + column] << (8 * page)
                 for page in range(3))
    after = sum(overlaid[page * WIDTH + column] << (8 * page)
                for page in range(3))
    if column >= 8:
        assert after == before
        continue
    assert after & ~((0x3FF) << 1) == before & ~((0x3FF) << 1)
    value = (after >> 1) & 0x3FF
    if column == 7:
        assert value == 0                     # right and bottom gutter
        continue
    expected = 0x1FF if column in (0, 6) else 0x101
    if 2 <= column <= 4:
        expected |= glyph[column - 2] << 2
    assert value == expected                  # 7x9 frame; row 9 stays white

# Dedicated combinations never receive a generic badge; overlays without one
# fall back to the alternate base, including the new Civil Defense triangle.
assert resolve('E', '0') == (CODES.index('E0'), None)
assert resolve('Y', 'Y') == (CODES.index('YY'), None)
assert resolve('\\', 'c') == (CODES.index('\\c'), None)
assert resolve('D', '&') == (CODES.index('\\&'), 'D')
assert resolve('R', 'c') == (CODES.index('\\c'), 'R')
assert resolve('/', 'c') == (None, None)

# Edit reuses RX's compositor at y=17, so the small tag straddles the upper
# left corner of the icon that begins at y=20.
edited = unpack(CODES.index("\\&"), 4)
tagged = badge(edited, glyph)
for column in range(WIDTH):
    before = sum(edited[page * WIDTH + column] << (8 * page)
                 for page in range(3))
    after = sum(tagged[page * WIDTH + column] << (8 * page)
                for page in range(3))
    if column >= 8:
        assert after == before
    else:
        assert after & ~(0x3FF << 1) == before & ~(0x3FF << 1)

# The profile packs the optional overlay above the two hemisphere bits. The
# editor cycles none, 0..9, A..Z; a live GPS fix changes only N/S and E/W.
HEMI_MASK = 0x03
OVERLAY_SHIFT = 2
OVERLAY_MAX = 36


def overlay_char(value):
    assert 1 <= value <= OVERLAY_MAX
    return chr(ord('0') + value - 1) if value <= 10 else chr(ord('A') + value - 11)


def beacon_pair(pair, hemi):
    overlay = hemi >> OVERLAY_SHIFT
    return (overlay_char(overlay) + pair[1]
            if pair[0] == '\\' and overlay else pair)


assert [overlay_char(value) for value in range(1, OVERLAY_MAX + 1)] == \
       list("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ")
cycle = 0
seen = []
for _ in range(OVERLAY_MAX + 1):
    cycle = cycle + 1 if cycle < OVERLAY_MAX else 0
    seen.append(None if not cycle else overlay_char(cycle))
assert seen == list("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ") + [None]
for hemisphere in range(4):
    for overlay in range(OVERLAY_MAX + 1):
        packed = hemisphere | overlay << OVERLAY_SHIFT
        assert packed & HEMI_MASK == hemisphere
        assert packed >> OVERLAY_SHIFT == overlay
        gps = packed & ~HEMI_MASK | 3
        assert gps >> OVERLAY_SHIFT == overlay
        cycled = packed + (1 << OVERLAY_SHIFT)
        if cycled > (OVERLAY_MAX << OVERLAY_SHIFT | HEMI_MASK):
            cycled &= HEMI_MASK
        assert cycled & HEMI_MASK == hemisphere
        assert cycled >> OVERLAY_SHIFT == (overlay + 1 if overlay < OVERLAY_MAX else 0)
assert (OVERLAY_MAX << OVERLAY_SHIFT | HEMI_MASK) >> OVERLAY_SHIFT == OVERLAY_MAX
assert ((OVERLAY_MAX + 1) << OVERLAY_SHIFT) >> OVERLAY_SHIFT > OVERLAY_MAX
assert beacon_pair("\\&", 0) == "\\&"
assert beacon_pair("\\&", 14 << OVERLAY_SHIFT) == "D&"
assert beacon_pair("/u", 14 << OVERLAY_SHIFT) == "/u"

# Existing path indices keep their meaning; the two new rural presets occupy
# 4 and 5. The codec's compact offset formula must recover each exact path.
assert PATHS == ((), ("WIDE1-1",), ("WIDE1-1", "WIDE2-1"), ("ARISS",),
                 ("WIDE2-2",), ("WIDE1-1", "WIDE2-2"))
for path, calls in enumerate(PATHS):
    hops, offset = path, 0
    if hops >= 3:
        offset = (hops - 1) * 7
        hops = 1 + (hops == 5)
    assert AX25_PATHS_DATA[offset:offset + hops * 7] == \
        b"".join(addr(call) for call in calls)
rows = edit_ui[edit["PATHS"]:]
assert rows == b"".join(first.encode().ljust(8, b"\0") +
                        second.encode().ljust(8, b"\0")
                        for first, second in PATH_ROWS)
for index, label in enumerate(MSG_BOTTOM_LABELS):
    pair = msg["BOTTOM"] + index * 2
    offset, length = msg_ui[pair:pair + 2]
    assert length == len(label)
    assert msg_ui[offset:offset + length + 1] == label.encode() + b"\0"

print(f"APRS symbols: {len(BITMAPS)} -> {len(PACKED_BITMAPS)} bytes; "
      "RX/TX/Edit expansion exact; overlay badge, paths and message states exact")
