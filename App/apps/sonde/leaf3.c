/* Copyright 2026 — Apache-2.0
 * Leaf 3: the MRZ-N1 / MP3-H1 decoder, the former app's
 * (../sondemrz/decmrz.c, as is). Its frame carries temperature and humidity
 * already converted; its CORDIC table comes from the assets.
 */
#include "../sondemrz/decmrz.c"
#include "sonde_app.h"
#include "sonde_assets.h"

SONDE_ASSERT_FIX_LAYOUT(sonde_info_t);
_Static_assert((unsigned)SONDE_HAS_POS == SF_POS && (unsigned)SONDE_HAS_ALT == SF_ALT &&
               (unsigned)SONDE_HAS_ID == SF_ID && (unsigned)SONDE_HAS_TEMP == SF_TEMP &&
               (unsigned)SONDE_HAS_VEL == SF_VEL && (unsigned)SONDE_HAS_RH == SF_RH &&
               (unsigned)SONDE_HDG_256 == SF_HDG256, "MRZ's flags must be the app's");
_Static_assert(sizeof(decmrz_t) <= SONDE_DEC_SIZE, "decmrz_t must fit the decoder state");
_Static_assert(sizeof(((decmrz_t *)0)->arc) == ARC_SIZE, "the arc table is ARC_MASK's start");

/* decmrz_init leaves arc[] to its caller. */
static void opInit(void *p)
{
    decmrz_t *d = p;
    decmrz_init(d);
    g.A->asset_read(ARC_MASK, d->arc, sizeof d->arc);
}
static void opRearm(void *d) { decmrz_rearm(d); }
static bool opPush(void *d, uint16_t x) { return decmrz_push(d, x); }
static uint8_t opState(const void *d) { return decmrz_busy(d) ? SONDE_BUSY : SONDE_IDLE; }
/* frameOk clears the flags; parse rearms the slicers it read, and a frame
 * the other slicer already gave (the same second) is not new. */
static bool opParse(void *d, sonde_frame_t *out) { return decmrz_parse(d, (sonde_info_t *)out); }

const sonde_ops_t sonde_mrz SONDE_OPS = { opInit, opRearm, opPush, opState, opParse };
