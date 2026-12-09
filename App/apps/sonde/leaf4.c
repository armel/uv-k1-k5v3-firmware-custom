/* Copyright 2026 — Apache-2.0
 * Leaf 4: the RS41 decoder, the former app's (../sonders41/decrs41.c, as
 * is). Its sonde_info_t has 16-bit speed and heading and the battery last:
 * the leaf converts it. Its CORDIC table and whitening mask come from the
 * assets, in one read.
 */
#include "../sonders41/decrs41.c"
#include "sonde_app.h"
#include "sonde_assets.h"

_Static_assert(offsetof(sonde_info_t, id) == offsetof(sonde_fix_t, id) &&
               offsetof(sonde_info_t, latS) == offsetof(sonde_fix_t, latS) &&
               offsetof(sonde_info_t, lonS) == offsetof(sonde_fix_t, lonS) &&
               offsetof(sonde_info_t, alt_m) == offsetof(sonde_fix_t, alt_m) &&
               offsetof(sonde_info_t, vs_dm) == offsetof(sonde_fix_t, vs_dm) &&
               offsetof(sonde_info_t, hs_ms) == offsetof(sonde_fix_t, temp_c10),
               "RS41's id .. vs_dm must be the app's");
_Static_assert(sizeof(decrs41_t) <= SONDE_DEC_SIZE, "decrs41_t must fit the decoder state");
_Static_assert(offsetof(decrs41_t, mask) == offsetof(decrs41_t, arc) + ARC_SIZE &&
               sizeof(((decrs41_t *)0)->arc) + sizeof(((decrs41_t *)0)->mask) == ARC_MASK_LEN,
               "arc then mask must be ARC_MASK, in one read");

/* decrs41_init leaves arc[] and mask[] to its caller. */
static void opInit(void *p)
{
    decrs41_t *d = p;
    decrs41_init(d);
    g.A->asset_read(ARC_MASK, d->arc, ARC_MASK_LEN);
}
static void opRearm(void *d) { decrs41_rearm(d); }
static bool opPush(void *d, uint16_t x) { return decrs41_push(d, x); }
/* Inside a frame, a key poll where the parser ignores the bytes. */
static uint8_t opState(const void *d)
{
    if (!decrs41_busy(d)) return SONDE_IDLE;
    return decrs41_holdOk(d) ? SONDE_HOLD : SONDE_BUSY;
}
/* parse drops the slicers it read (all of them on success: the other one
 * reads the same burst). The frame in the app's layout: the speed saturated
 * to a byte, heading bit 8 in SF_HDG256, the battery in batt_dv; with a GPS
 * block, its position, altitude and speeds. */
static bool opParse(void *d, sonde_frame_t *out)
{
    sonde_info_t r;
    r.flags = 0;
    if (!decrs41_parse(d, &r)) return false;
    sonde_fix_t *f = &out->fix;
    memcpy(f, &r, offsetof(sonde_info_t, hs_ms));      /* id .. vs_dm */
    f->batt_dv = r.batt_dv;
    f->hs_ms = 0;
    f->hdg = 0;
    f->rh = 0;
    uint8_t flags = SF_ID | SF_BAT;
    if (r.flags & SONDE_HAS_POS) {                       /* with SONDE_HAS_ALT */
        f->hs_ms = (uint8_t)(r.hs_ms > 255u ? 255u : r.hs_ms);
        f->hdg = (uint8_t)r.hdg;
        flags |= (uint8_t)(SF_POS | SF_ALT | SF_VEL | (r.hdg >> 8) * SF_HDG256);
    }
    f->flags = flags;
    return true;
}

const sonde_ops_t sonde_rs41 SONDE_OPS = { opInit, opRearm, opPush, opState, opParse };
