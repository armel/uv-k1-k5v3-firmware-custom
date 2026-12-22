/* Copyright 2026 Johan Denoyer (F4WAT) - https://github.com/jdenoy
 * Host test: pmr446_css.h against the firmware's own App/dcs.c.
 *   cc -I. -o /tmp/t test/test_css.c ../../dcs.c && /tmp/t    (from the app) */
#include <assert.h>
#include <stdio.h>
#include "../../../dcs.h"
#include "../pmr446_css.h"

int main(void)
{
    uint8_t low[DCS_FW];
    unsigned known = 0;
    for (unsigned i = 0; i < DCS_FW; i++) low[i] = (uint8_t)DCS_GetOption((uint8_t)i);
    for (unsigned i = 0; i < DCS_FW; i++) {
        uint32_t w = DCS_GetGolayCodeWord(CODE_TYPE_DIGITAL, (uint8_t)i);
        assert(dcsWord(DCS_GetOption((uint8_t)i)) == w);
        for (unsigned r = 0; r < 23u; r++) {
            assert(dcsFind(w, low) == DCS_GetCdcssCode(w));
            assert(dcsFind(w ^ 0x7FFFFFu, low) == DCS_GetCdcssCode(w ^ 0x7FFFFFu));
            w = (w >> 1) | ((w & 1u) << 22);
        }
        known += dcsFind(w ^ 0x7FFFFFu, low) != CSS_NONE;
        assert(dcsFind(w ^ 0x10u, low) == DCS_GetCdcssCode(w ^ 0x10u));
    }
    for (unsigned i = 0; i < CT_FW; i++)          /* each tone, +/- 0.5 Hz */
        for (int d = -5; d <= 5; d++)
            assert(ctcssFind((uint32_t)((CTCSS_Options[i] + d) * 10000 / 4843), CTCSS_Options) == i);
    for (unsigned i = 0; i < CT_FW; i++)          /* as BK4819_SetCTCSSFrequency */
        assert(ctcssWord(CTCSS_Options[i]) == (CTCSS_Options[i] * 206488u + 50000u) / 100000u);
    assert(ctcssFind(500u * 10000u / 4843u, CTCSS_Options) == CSS_NONE);
    assert(ctcssFind(8191u, CTCSS_Options) == CSS_NONE);
    printf("css: ok (%u of 104 inverted codes read as a normal code)\n", known);
    return 0;
}
