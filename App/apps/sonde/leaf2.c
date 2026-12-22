/* Copyright 2026 — Apache-2.0
 * Leaf 2: the M20 decoder, the former app's (../sondem20/decm20.c, as is),
 * and its sensors as sondem20_app.c converts them: the main thermistor
 * through TEMP_TAB rows 0 to 2, the humidity with the RH sensor's own NTC
 * (row 3). M20's flag values differ from the app's: converted last.
 */
#include "../sondem20/decm20.c"
#include "sonde_app.h"
#include "sonde_assets.h"

SONDE_ASSERT_FIX_LAYOUT(sonde_info_t);
_Static_assert((unsigned)SONDE_HAS_POS == SF_POS && (unsigned)SONDE_HAS_ALT == SF_ALT &&
               (unsigned)SONDE_HAS_VEL == SF_VEL && (unsigned)SONDE_HDG_256 == SF_HDG256,
               "M20's position, altitude, speed and heading bits must be the app's");
_Static_assert(sizeof(decm20_t) <= SONDE_DEC_SIZE, "decm20_t must fit the decoder state");

/* ADC to C x10 through one TEMP_TAB row (the ADC every 5 C, decreasing):
 * rows 0..2 the main NTC ranges, row 3 the RH sensor NTC; NO_T off the table. */
#define NO_T (-32768)
__attribute__((noinline))
static int32_t ntc(unsigned a, unsigned row)
{
    uint16_t tab[T_N];
    g.A->asset_read((uint16_t)(TEMP_TAB + row * (T_N * 2u)), tab, sizeof tab);
    for (unsigned i = 0; i + 1u < T_N; i++)
        if (a <= tab[i] && a > tab[i + 1u])
            return (int32_t)(i * 50u) - (int32_t)T_OFS10 +
                   50 * (int32_t)(tab[i] - a) / (int32_t)(tab[i] - tab[i + 1u]);
    return NO_T;
}
/* Main NTC (auto_rx get_Temp): range in bits 12..13. */
static void m20Temp(sonde_info_t *in)
{
    unsigned a = in->tRaw, sc = 0;
    if (a > 8191u) { sc = 2; a -= 8192u; }
    else if (a > 4095u) { sc = 1; a -= 4096u; }
    int32_t t = ntc(a, sc);
    if (t != NO_T) { in->temp_c10 = (int16_t)t; in->flags |= SONDE_HAS_TEMP; }
}
/* The m20mod cubic 10.087 x^3 - 211.62 x^2 + 1388.2 x - 2797 rewritten
 * around x = 6.5 (u = x - 6.5, Q11), coefficients in 0.1 %RH x 16. */
#define RH_X0 13312          /* 6.5 << 11 */
#define RH_K3 1614           /*  10.087 x 160 */
#define RH_K2 (-2388)        /* -14.924 x 160 */
#define RH_K1 (-13493)       /* -84.333 x 160 */
#define RH_K0 8880           /*  55.49 x 160 */
/* Whole %RH (m20mod get_RH): x = ratio / k, k = 1 - 5.8e-4 (TU - 25), TU the
 * RH sensor NTC (off its table, m20mod reads -273 C: the main temperature
 * here, or 25 C); the cubic must give -20..120, then clamped to 0..100.
 * -1: no reading. Within 0.71 %RH of m20mod over the sensor's range. */
static int32_t m20Rh(const sonde_info_t *in)
{
    int32_t tu = ntc(in->tuRaw, 3);
    if (tu == NO_T) tu = (in->flags & SONDE_HAS_TEMP) ? in->temp_c10 : 250;
    uint32_t k16 = (uint32_t)(65536 - (((tu - 250) * 15569) >> 12));   /* Q16 */
    int32_t u = (int32_t)(((uint32_t)in->rhQ11 << 16) / k16) - RH_X0;
    int32_t r = ((RH_K3 * u) >> 11) + RH_K2;
    r = ((r * u) >> 11) + RH_K1;
    r = (((r * u) >> 11) + RH_K0) >> 4;
    if (r <= -200 || r >= 1200) return -1;
    if (r < 0) r = 0;
    if (r > 1000) r = 1000;
    return (r + 5) / 10;
}

/* M20's flag bits to the app's: TEMP 4 -> 8, RH 8 -> 32, ID 32 -> 4. */
static uint8_t appFlags(unsigned f)
{
    return (uint8_t)((f & (SONDE_HAS_POS | SONDE_HAS_ALT | SONDE_HAS_VEL | SONDE_HDG_256)) |
                     ((f & SONDE_HAS_TEMP) ? SF_TEMP : 0u) |
                     ((f & SONDE_HAS_RH) ? SF_RH : 0u) |
                     ((f & SONDE_HAS_ID) ? SF_ID : 0u));
}

static void opInit(void *d) { decm20_init(d); }
static void opRearm(void *d) { decm20_rearm(d); }
static bool opPush(void *d, uint16_t x) { return decm20_push(d, x); }
static uint8_t opState(const void *d) { return decm20_busy(d) ? SONDE_BUSY : SONDE_IDLE; }
/* As the former loop: the sensors of a valid frame, the search again after
 * any frame. */
static bool opParse(void *d, sonde_frame_t *out)
{
    sonde_info_t *in = (sonde_info_t *)out;
    in->flags = 0;
    const bool ok = decm20_parse(d, in);
    if (ok) {
        m20Temp(in);
        if (in->flags & SONDE_HAS_RH)      /* rhQ11 and tuRaw are set only then */
            in->rh = (uint8_t)m20Rh(in);   /* -1: 255, no reading */
        in->flags = appFlags(in->flags);
    }
    decm20_rearm(d);
    return ok;
}

const sonde_ops_t sonde_m20 SONDE_OPS = { opInit, opRearm, opPush, opState, opParse };
