#!/usr/bin/env python3
# Assets of the paged Sonde app: the texts, icons and attenuation steps the
# four former Sonde apps each carried, the thermistor table (M10 reads rows
# 0-2, M20 all four), and the CORDIC arctangents (MRZ) followed by the
# whitening mask (RS41 reads both in one asset_read).
import math
import os
import struct
import sys

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
from app_assets import Assets

# Read at once by leaf 0 (offset 0, UI_SIZE bytes).
UI = [
    ("T_SONDE", "Sonde "),
    ("T_AUTO", "Auto "),
    ("T_NOPOS", "no position"),
    ("T_ALT", "ALT "),
    ("T_M", "m"),
    ("T_TEMP", "T "),
    ("T_C", "C "),
    ("T_RH", "RH "),
    ("T_BAT", "BAT "),
    ("T_V", "V"),
    ("T_FRAME", "FRAME "),
    ("T_VS", " VS"),
    ("T_HS", "HS "),
    ("T_HDG", "m/s HDG "),
    ("T_DBM", "dBm"),
    ("T_KHZ", "kHz"),
]
TYPES = ["M10", "M20", "MRZ", "RS41"]   # SONDE_M10 .. SONDE_RS41, after "Sonde " or "Auto "
TYPE_STRIDE = 8

a = Assets("SONDE")
ui_size = 0
for name, value in UI:
    pad = -(len(value) + 1) % 4
    a.text(name, value + "\0" * pad)
    ui_size += len(value) + 1 + pad
a.table("T_TYPES", TYPES, stride=TYPE_STRIDE)
ui_size += TYPE_STRIDE * len(TYPES)
a.const("UI_SIZE", ui_size)

a.u8("BMP_SIGNAL", [0x08, 0x1C, 0x1C, 0x08, 0x00, 0x22, 0x1C, 0x41, 0x22, 0x1C])
a.u8("BMP_SPK", [0x1C, 0x1C, 0x3E, 0x7F, 0x00, 0x22, 0x1C, 0x41, 0x22, 0x1C])
a.u8("BMP_F", [0x3E, 0x7F, 0x41, 0x75, 0x75, 0x75, 0x7D, 0x7F, 0x3E, 0x00])
a.const("ICON_W", 10)        # every status icon: F and speaker share one read
a.u16("ATT_REG13", [0x03DF, 0x03DD, 0x03DB, 0x03D9, 0x0379, 0x0139])
a.const("ATT_COUNT", 6)
# Footer labels, one NUL-padded record per attenuation step (ATT_REG13 order).
# Each record: the x that right-aligns the label (3x5 font, 4 px a char),
# then the NUL-padded text.
ATT_REC = 16
ATT_LBL = ["ATT 0dB", "ATT 6dB", "ATT 15dB", "ATT 27dB", "ATT BYP", "ATT BYP+"]
a.raw("ATT_LBL", b"".join((bytes([128 - 4 * len(s)]) + s.encode()).ljust(ATT_REC, b"\0")
                          for s in ATT_LBL))
a.const("ATT_REC", ATT_REC)

# Meteomodem thermistors (auto_rx m10mod / m20mod get_Temp): ADC12 of a
# divider per range, Steinhart-Hart in ln(R), the same parts in M10 and M20.
# ADC(T) every 5 C, decreasing with T, so the leaves only interpolate.
SH = (1.07303516e-03, 2.41296733e-04, 2.26744154e-06, 6.52855181e-08)
RS = (12.1e3, 36.5e3, 475.0e3)
RP = (1e20, 330.0e3, 2000.0e3)
T_MIN, T_STEP, T_N = -120, 5, 37


def t_of_r(r):
    l = math.log(r)
    return 1.0 / (SH[0] + SH[1] * l + SH[2] * l * l + SH[3] * l ** 3) - 273.15


def r_of_t(t):
    lo, hi = 1.0, 1e12
    for _ in range(200):
        mid = math.sqrt(lo * hi)
        if t_of_r(mid) > t:
            lo = mid
        else:
            hi = mid
    return lo


tab = []
for sc in range(3):
    for k in range(T_N):
        r = r_of_t(T_MIN + T_STEP * k)
        x = RS[sc] / r + RS[sc] / RP[sc]
        tab.append(max(0, min(4095, int(round(4095.0 / (x + 1.0))))))
# Row 3: the M20 RH sensor NTC (m20mod get_Tntc2): beta 3650, 2.2 k at 25 C,
# read through 22.1 k: ADC = 4095 R / (R + 22.1 k).
for k in range(T_N):
    r = 2.2e3 * math.exp(3650.0 * (1.0 / (T_MIN + T_STEP * k + 273.15) - 1.0 / 298.15))
    tab.append(max(0, min(4095, int(round(4095.0 * r / (r + 22.1e3))))))
a.u16("TEMP_TAB", tab)
a.const("T_N", T_N)
a.const("T_OFS10", -T_MIN * 10)

# Decoder tables: CORDIC atan(2^-i) in centi-arcseconds (24 steps, MRZ_ARC_N
# and RS41_ARC_N), read into decmrz_t.arc alone or, with the RS41 64-byte
# whitening mask after it, into decrs41_t.arc and .mask (contiguous).
ARC = [round(math.degrees(math.atan(2.0 ** -i)) * 360000) for i in range(24)]
MASK = bytes.fromhex(
    "96 83 3E 51 B1 49 08 98 32 05 59 0E F9 44 C6 26 "
    "21 60 C2 EA 79 5D 6D A1 54 69 47 0C DC E8 5C F1 "
    "F7 76 82 7F 07 99 A2 2C 93 7C 30 63 F5 10 2E 61 "
    "D0 BC B4 B6 06 AA F4 23 78 6E 3B AE BF 7B 4C C1")
a.raw("ARC_MASK", struct.pack(f"<{len(ARC)}I", *ARC) + MASK)
a.const("ARC_SIZE", 4 * len(ARC))
a.main()
