/* Copyright 2026 — Apache-2.0
 * Sonde: the M10, M20, MRZ and RS41 radiosonde decoders in one paged app.
 *
 * Shared by the root and the leaves. A decoder leaf also includes its
 * decoder from the former app's folder (../sondem10/decm10.c and its
 * sonde_info.h, unchanged), so nothing here is named sonde_info_t or
 * SONDE_HAS_*: sonde_fix_t is the frame shown, SF_* its flags.
 */
#ifndef SONDE_APP_H
#define SONDE_APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../app_api.h"
#include "../geonav_handoff.h"

/* The decoders, in leaf order, then the automatic search (a mode only). */
enum { SONDE_M10, SONDE_M20, SONDE_MRZ, SONDE_RS41, SONDE_TYPES };
#define SONDE_AUTO SONDE_TYPES

/* Leaf 0 takes the keys and draws the screen; decoder t is leaf 1 + t. */
#define LEAF_UI  0u
#define LEAF_DEC 1u

#define STEP_10HZ 500           /* key 2: 5 kHz in 10 Hz units */
#define OFF_MAX   10            /* +/- 50 kHz */

/* The fields shown, as GeoNav's 32-byte message (geonav_handoff.h), which
 * GeoNav hands back on EXIT. M10's and MRZ's sonde_info_t start with this
 * exact layout and these flag values; the M20 and RS41 leaves convert. */
typedef struct {
    char     id[12];
    int32_t  latS, lonS;        /* centi-arcseconds, + north / east */
    int32_t  alt_m;
    int16_t  vs_dm;             /* vertical speed, dm/s (SF_VEL) */
    union {
        int16_t temp_c10;       /* SF_TEMP: 0.1 C */
        int16_t batt_dv;        /* SF_BAT: battery, 0.1 V (RS41) */
    };
    uint8_t  hs_ms;             /* horizontal speed, whole m/s, 255 at most (SF_VEL) */
    uint8_t  hdg;               /* heading from north, bits 0..7 (bit 8: SF_HDG256) */
    uint8_t  flags;
    uint8_t  rh;                /* whole %RH (SF_RH), shown up to 100 */
} sonde_fix_t;

#define SF_POS    1u
#define SF_ALT    2u
#define SF_ID     4u
#define SF_TEMP   8u
#define SF_VEL    16u
#define SF_RH     32u
#define SF_HDG256 64u           /* heading bit 8, so hdg fits a byte */
#define SF_BAT    128u

_Static_assert(sizeof(sonde_fix_t) == APP_HANDOFF_MAX &&
               offsetof(sonde_fix_t, id) == offsetof(geonav_handoff_t, label) &&
               sizeof(((sonde_fix_t *)0)->id) == sizeof(((geonav_handoff_t *)0)->label) &&
               offsetof(sonde_fix_t, latS) == offsetof(geonav_handoff_t, lat_cas) &&
               offsetof(sonde_fix_t, lonS) == offsetof(geonav_handoff_t, lon_cas) &&
               offsetof(sonde_fix_t, alt_m) == offsetof(geonav_handoff_t, alt_m) &&
               offsetof(sonde_fix_t, flags) == offsetof(geonav_handoff_t, flags) &&
               SF_POS == (unsigned)GEONAV_HAS_POS && SF_ALT == (unsigned)GEONAV_HAS_ALT,
               "sonde_fix_t must be GeoNav's message");

/* What a decoder's parse fills: its own sonde_info_t, whose raw sensor
 * inputs (M10, M20) follow the fields shown; the root takes .fix. */
typedef union {
    sonde_fix_t fix;
    uint32_t    w[10];
} sonde_frame_t;

/* A decoder's sonde_info_t the root can take as is: the fields shown at the
 * same offsets and sizes, its raw inputs after them within sonde_frame_t. */
#define SONDE_ASSERT_FIX_LAYOUT(type) \
    _Static_assert(offsetof(type, id) == offsetof(sonde_fix_t, id) && \
                   offsetof(type, latS) == offsetof(sonde_fix_t, latS) && \
                   offsetof(type, lonS) == offsetof(sonde_fix_t, lonS) && \
                   offsetof(type, alt_m) == offsetof(sonde_fix_t, alt_m) && \
                   offsetof(type, vs_dm) == offsetof(sonde_fix_t, vs_dm) && \
                   offsetof(type, temp_c10) == offsetof(sonde_fix_t, temp_c10) && \
                   offsetof(type, hs_ms) == offsetof(sonde_fix_t, hs_ms) && \
                   offsetof(type, hdg) == offsetof(sonde_fix_t, hdg) && \
                   offsetof(type, flags) == offsetof(sonde_fix_t, flags) && \
                   offsetof(type, rh) == offsetof(sonde_fix_t, rh) && \
                   sizeof(((type *)0)->hs_ms) == 1u && sizeof(((type *)0)->hdg) == 1u && \
                   sizeof(type) <= sizeof(sonde_frame_t), \
                   #type " must start with sonde_fix_t's layout")

/* The loaded decoder's state, on the sample loop's stack: decrs41_t, the
 * largest (two slicers with a 320-byte frame each), is 860 B. */
#define SONDE_DEC_SIZE 860u

/* What a decoder's state lets the sample loop do: */
enum {
    SONDE_IDLE,     /* searching: key polls, redraws, the LED */
    SONDE_HOLD,     /* reading a frame where a held sample is harmless: a key poll */
    SONDE_BUSY      /* reading a frame: samples only */
};

/* A decoder leaf's interface. It opens the leaf (app.ld puts .sonde_ops
 * first), so the root reads whichever decoder is loaded at the window. */
typedef struct {
    void    (*init)(void *dec);                     /* a clean state, its tables loaded */
    void    (*rearm)(void *dec);                    /* back to the search, the DC level kept */
    bool    (*push)(void *dec, uint16_t x);         /* one sample; true: call parse */
    uint8_t (*state)(const void *dec);              /* SONDE_IDLE, _HOLD or _BUSY */
    bool    (*parse)(void *dec, sonde_frame_t *out);/* a new valid frame; rearms what it read */
} sonde_ops_t;
#define SONDE_OPS __attribute__((section(".sonde_ops"), used))

/* The loaded decoder's interface (app.ld: the window's address). Not const:
 * another leaf replaces it, so the root reads it again after each load. */
extern sonde_ops_t sonde_ops;

/* As saved, after each key: offSteps is a word, as in the former apps
 * (Thumb-1 has no ldrsb with an immediate offset). */
typedef struct {
    uint8_t magic, spk, beep, att;
    int32_t offSteps;
    uint8_t mode;               /* SONDE_M10 .. SONDE_RS41, or SONDE_AUTO */
    uint8_t type;               /* the decoder in use: AUTO's latest try, kept once it decodes */
    uint8_t pad[2];
} sonde_cfg_t;

/* Words, then bytes, then halfwords: every byte field within ldrb's 0..31
 * immediate offsets. Zeroed at launch (the root's .bss). */
typedef struct {
    const app_api_t *A;
    uint32_t vfoFreq;
    uint32_t tFrame;            /* cycles_48mhz at the last frame or decoder change */
    sonde_cfg_t cfg;
    uint8_t prevKey, pendKey, led;
    bool fArm;
    bool track;                 /* a frame in the last 2 s */
    bool locked;                /* the decoder in use has decoded (AUTO stays longer) */
    uint16_t nOk, ledCnt;
    sonde_fix_t info;           /* the last frame shown */
} sonde_state_t;

extern sonde_state_t g;

/* Root services for the leaves. */
void *memcpy(void *d, const void *s, size_t n);
void rxAudio(void);             /* the AF bypass and the speaker as configured */
void tune(void);                /* the VFO plus the offset, relocked */
void applyAtt(void);            /* REG_13 gain of g.cfg.att, AGC off */

/* Leaf 0's return: */
enum {
    SONDE_UI_KEEP,              /* sample on with the decoder in use */
    SONDE_UI_TYPE,              /* another decoder: a clean state */
    SONDE_UI_EXIT               /* a hand-off is staged: leave */
};
/* Leaf 0: the key (APP_KEY_INVALID: none), then the whole screen. */
uint8_t sonde_ui(uint8_t key);

#endif
