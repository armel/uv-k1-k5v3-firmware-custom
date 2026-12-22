/* Copyright 2026 Johan Denoyer (F4WAT) - https://github.com/jdenoy
 *
 * Licensed under the Apache License, Version 2.0.
 *
 * PMR446: subtone helpers without any radio access, also built by
 * test/test_css.c on the host. The DCS code word is computed as in App/dcs.c
 * (DualTachyon's uv-k5-firmware, Apache-2.0).
 */
#ifndef PMR446_CSS_H
#define PMR446_CSS_H

#include <stdint.h>

#define CT_FW       50u    /* CTCSS tones of the firmware's table             */
#define DCS_FW      104u   /* DCS codes of the firmware's table               */
#define CT_PMR      38u    /* PMR446 codes: 1..38 CTCSS,                      */
#define DCS_PMR     83u    /* then 83 DCS normal and the same 83 inverted     */
#define CODE_DCS_N  (1u + CT_PMR)
#define CODE_DCS_I  (CODE_DCS_N + DCS_PMR)
#define CODE_COUNT  (CODE_DCS_I + DCS_PMR)
#define CSS_NONE    0xFFu

static uint32_t dcsWord(uint32_t code)
{
    code += 0x800u;
    uint32_t w = code;
    for (unsigned i = 0; i < 12u; i++) {
        w <<= 1;
        if (w & 0x1000u) w ^= 0x08EAu;
    }
    return code | ((w & 0x0FFEu) << 11);
}

/* REG_07 for a CTCSS tone, Hz x 10: x 2.06488 (135324 / 65536), rounded. */
static uint16_t ctcssWord(uint32_t hz10)
{
    return (uint16_t)((hz10 * 135324u + 32768u) >> 16);
}

/* Firmware index of a received 23-bit word, at any rotation, or CSS_NONE. */
static uint8_t dcsFind(uint32_t w, const uint8_t *low)
{
    for (unsigned r = 0; r < 23u; r++) {
        const uint32_t code = w & 0x1FFu;
        if (((w >> 9) & 7u) == 4u && dcsWord(code) == w)
            for (unsigned i = 0; i < DCS_FW; i++)
                if ((low[i] | (i >= 64u ? 0x100u : 0u)) == code) return (uint8_t)i;
        w = (w >> 1) | ((w & 1u) << 22);
    }
    return CSS_NONE;
}

/* Firmware index of the nearest tone, at most 1.5 Hz away, or CSS_NONE.
 * raw: the 13-bit count of REG_68, 0.4843 per 0.1 Hz (31739 / 65536). */
static uint8_t ctcssFind(uint32_t raw, const uint16_t *hz10)
{
    const int32_t f = (int32_t)((raw * 31739u + 32768u) >> 16);
    uint8_t best = CSS_NONE;
    int32_t limit = 16;
    for (unsigned i = 0; i < CT_FW; i++) {
        int32_t d = f - hz10[i];
        if (d < 0) d = -d;
        if (d < limit) { limit = d; best = (uint8_t)i; }
    }
    return best;
}

#endif
