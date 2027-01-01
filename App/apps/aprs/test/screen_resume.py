#!/usr/bin/env python3
"""Host model of DIGI resume, W12 and the shared TX preview byte."""
from itertools import product
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from gen_assets import config, profile, store
from app_assets import cdefine


def setting(name):
    return cdefine("aprs_profile.h", "APRS_" + name)


MAGIC = setting("TX_CFG_MAGIC")
COMPACT = setting("TX_VIEW_COMPACT")
W12 = setting("CFG_DIGI_W12")
ACTIVE = setting("CFG_DIGI_ACTIVE")


def restore(value, magic=MAGIC):
    preview = value & ~(ACTIVE | W12)
    if magic != MAGIC or preview not in (0, COMPACT):
        return "RX", 0, False
    screen = "DIGI" if value & ACTIVE else "RX"
    return screen, preview, bool(value & W12)


assert len(store) == 115 and len(profile) == 110
assert setting("STORE_CONFIG") + setting("TX_CFG_VIEW") == 113
assert config == bytes((0xAA, 66, 0, 0, 0))
assert (COMPACT, W12, ACTIVE) == (14, 0x40, 0x80)

# Leaving DIGI clears only the resume flag. Changing the TX preview keeps W12.
for preview, wide in product((0, COMPACT), (0, W12)):
    running = preview | wide | ACTIVE
    assert restore(running) == ("DIGI", preview, bool(wide))
    stopped = running & ~ACTIVE
    assert restore(stopped) == ("RX", preview, bool(wide))
    changed = (stopped & W12) | (preview ^ COMPACT)
    assert restore(changed) == ("RX", preview ^ COMPACT, bool(wide))

for value in range(256):
    expected = "DIGI" if value in (0x80, 0x8E, 0xC0, 0xCE) else "RX"
    assert restore(value)[0] == expected
    assert restore(value, 0xFF) == ("RX", 0, False)
print("APRS resume: DIGI only, W12, TX preview and RX fallback OK")
