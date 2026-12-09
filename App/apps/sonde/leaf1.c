/* Copyright 2026 — Apache-2.0
 * Leaf 1: the M10 decoder, the former app's (../sondem10/decm10.c, as is),
 * and its sensors as sondem10_app.c converts them: the thermistor through
 * TEMP_TAB rows 0 to 2, the humidity with its temperature terms.
 */
#include "../sondem10/decm10.c"
#include "sonde_app.h"
#include "sonde_assets.h"

SONDE_ASSERT_FIX_LAYOUT(sonde_info_t);
_Static_assert((unsigned)SONDE_HAS_POS == SF_POS && (unsigned)SONDE_HAS_ALT == SF_ALT &&
               (unsigned)SONDE_HAS_ID == SF_ID && (unsigned)SONDE_HAS_TEMP == SF_TEMP &&
               (unsigned)SONDE_HAS_VEL == SF_VEL && (unsigned)SONDE_HAS_RH == SF_RH &&
               (unsigned)SONDE_HDG_256 == SF_HDG256, "M10's flags must be the app's");
_Static_assert(sizeof(decm10_t) <= SONDE_DEC_SIZE, "decm10_t must fit the decoder state");

/* Whole %RH: the decoder's linear value plus m10mod's terms below 0 C
 * (+ -T / 5.5) and below -30 C (x (1 + (-30 - T) / 75)), clamped to 0..100;
 * the linear value alone without a temperature. */
static int32_t m10Rh(const sonde_info_t *in)
{
    int32_t rh = in->rh10, t = in->temp_c10;
    if (in->flags & SONDE_HAS_TEMP) {
        if (t < 0) rh += -t * 2 / 11;
        if (t < -300) rh += rh * (-300 - t) / 750;
    }
    if (rh < 0) rh = 0;
    if (rh > 1000) rh = 1000;
    return (rh + 5) / 10;
}
static void m10Temp(sonde_info_t *in)
{
    uint16_t tab[T_N], a = in->tRaw;
    uint8_t sc = (uint8_t)(a >> 12);
    a &= 0x0FFFu;
    if (!a || sc >= 3u) return;
    g.A->asset_read((uint16_t)(TEMP_TAB + sc * (T_N * 2u)), tab, sizeof tab);
    for (unsigned i = 0; i + 1u < T_N; i++) {
        if (a <= tab[i] && a > tab[i + 1u]) {
            in->temp_c10 = (int16_t)(i * 50 - (int)T_OFS10 +
                                     50 * (tab[i] - a) / (tab[i] - tab[i + 1u]));
            in->flags |= SONDE_HAS_TEMP;
            return;
        }
    }
}

static void opInit(void *d) { decm10_init(d); }
static void opRearm(void *d) { decm10_rearm(d); }
static bool opPush(void *d, uint16_t x) { return decm10_push(d, x); }
static uint8_t opState(const void *d) { return decm10_busy(d) ? SONDE_BUSY : SONDE_IDLE; }
/* As the former loop: the sensors of a valid frame, the search again after
 * any frame. */
static bool opParse(void *d, sonde_frame_t *out)
{
    sonde_info_t *in = (sonde_info_t *)out;
    in->flags = 0;
    const bool ok = decm10_parse(d, in);
    if (ok) {
        m10Temp(in);
        if (in->flags & SONDE_HAS_RH)      /* rh10 is set only then */
            in->rh = (uint8_t)m10Rh(in);
    }
    decm10_rearm(d);
    return ok;
}

const sonde_ops_t sonde_m10 SONDE_OPS = { opInit, opRearm, opPush, opState, opParse };
