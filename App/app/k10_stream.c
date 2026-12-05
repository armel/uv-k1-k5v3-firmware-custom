/* Receive audio to the phone: the 13.2 kHz / 12 bit samples the APRS decoder
 * gets anyway (app/k10_aprs_af.c), resampled to 8 kHz and sent uncompressed.
 *
 * Frame = one FFF3 notification of 182 B = 15 ms:
 *   byte 0   0xC0 | frame number bits 13..8      (never 0xAB, so it cannot be taken
 *   byte 1   frame number bits 7..0               for a protocol frame AB CD ..)
 *   180 B    60 x 2 samples, 12 bit unsigned, little endian: a | b << 12 in 3 bytes
 * The number counts 15 ms slots of real time, also while squelch is closed and
 * nothing is sent: the phone fills the missing ones with silence.
 * Sample rate 48 MHz / 3636 * 20 / 33 = 8000.80 Hz.
 *
 * Frames wait in the flash driver's 4 KiB sector cache (no other RAM is left):
 * 21 frames = 315 ms. A flash write takes it back for a moment, the frames in it
 * are lost. */

#include <string.h>
#include "app/k10_stream.h"
#include "app/k10_aprs_af.h"
#include "driver/bk4819.h"
#include "driver/k10_ble.h"
#include "driver/py25q16.h"
#include "misc.h"
#include "radio.h"
#include "scheduler.h"
#include "settings.h"

#define SLOTS  (4096u / STREAM_SLOT)        /* 21 */
#define L_UP   20u
#define M_DOWN 33u
#define TAPS   12u

/* 240 tap low pass at 264 kHz (Kaiser 3.8, 4.2 kHz), first half, 14 bit: flat
 * within 0.3 dB from 300 to 3000 Hz, images -57 dB */
static const int16_t kFir[L_UP * TAPS / 2u] = {
    -54, -65, -77, -89, -102, -114, -126, -138, -148, -158, -167, -174,
    -180, -183, -184, -183, -179, -173, -163, -150, -135, -115, -93, -67,
    -39, -7, 28, 65, 104, 146, 189, 233, 277, 322, 367, 410,
    452, 491, 527, 560, 589, 612, 630, 642, 647, 645, 635, 617,
    590, 555, 511, 458, 396, 326, 246, 159, 64, -38, -146, -260,
    -378, -500, -625, -750, -875, -999, -1119, -1234, -1344, -1445, -1537, -1617,
    -1685, -1739, -1776, -1797, -1798, -1779, -1739, -1677, -1592, -1482, -1349, -1190,
    -1006, -796, -562, -303, -20, 286, 615, 964, 1333, 1721, 2124, 2542,
    2972, 3412, 3859, 4312, 4767, 5221, 5673, 6118, 6556, 6982, 7394, 7789,
    8165, 8520, 8850, 9154, 9430, 9675, 9889, 10069, 10215, 10325, 10399, 10437
};

static volatile bool    sOn, sPaused;
static volatile uint8_t sHead, sTail;       /* slots written / acknowledged, free running mod SLOTS * 2 */
static uint8_t  sPhase;                     /* position of the next output, 0..19 of 20 */
static uint8_t  sSkip;                      /* inputs to take before the next output */
static uint8_t  sFill;                      /* samples in the frame being built */
static uint16_t sLow;                       /* first sample of a pair */
static uint32_t sNo;                        /* frame number, 14 bits go out */
static uint32_t sT0;
static uint16_t sDropped;
static bool     sFull;

static uint8_t *slot(uint8_t i)
{
    return PY25Q16_OverlayBuffer() + (uint32_t)(i % SLOTS) * STREAM_SLOT;
}

static uint8_t used(void)
{
    return (uint8_t)((sHead + 2u * SLOTS - sTail) % (2u * SLOTS));
}

bool K10_STREAM_On(void)
{
    return sOn;
}

static void restart(void)
{
    sHead = sTail = 0;
    sFill = sPhase = sSkip = 0;
}

uint8_t K10_STREAM_Set(bool on)
{
    if (on && !K10_BLE_Fast())
        return 1;
    if (on && !K10_BLE_Linked())
        return 2;
    if (on == sOn)
        return 0;
    if (on) {
        PY25Q16_InvalidateCache();
        restart();
        sNo = sDropped = 0;
        sT0 = SCHEDULER_GetTick10ms();
        sPaused = false;
        sOn = true;
    } else {
        sOn = false;
        K10_BLE_ForgetAudio();
        PY25Q16_InvalidateCache();
    }
    return 0;
}

void K10_STREAM_Pause(void)
{
    if (!sOn)
        return;
    sPaused = true;
    K10_BLE_ForgetAudio();                  /* waits for a frame on its way to the module */
    PY25Q16_InvalidateCache();
}

void K10_STREAM_Resume(void)
{
    if (!sOn)
        return;
    PY25Q16_InvalidateCache();
    restart();
    K10_STREAM_Gap();
    sPaused = false;
}

void K10_STREAM_Gap(void)
{
    sFill = sPhase = sSkip = 0;
    const uint32_t now = (SCHEDULER_GetTick10ms() - sT0) * 2u / 3u;
    if ((int32_t)(now - sNo) > 1)
        sNo = now;
}

static void sample(uint16_t v)
{
    uint8_t *p = slot(sHead) + 4;
    if (sFill == 0) {
        sFull = used() >= SLOTS;            /* the phone is behind: leave this one out */
        if (!sFull) {
            p[0] = (uint8_t)(0xC0u | ((sNo >> 8) & 0x3Fu));
            p[1] = (uint8_t)sNo;
        }
    }
    if (!(sFill & 1u)) {
        sLow = v;
    } else if (!sFull) {
        p += 2u + (sFill >> 1) * 3u;
        p[0] = (uint8_t)sLow;
        p[1] = (uint8_t)((sLow >> 8) | (v << 4));
        p[2] = (uint8_t)(v >> 4);
    }
    if (++sFill < STREAM_SAMPLES)
        return;
    sFill = 0;
    sNo++;
    if (sFull)
        sDropped++;
    else
        sHead = (uint8_t)((sHead + 1u) % (2u * SLOTS));
}

void K10_STREAM_Block(const uint16_t *ring, uint8_t pos)
{
    if (!sOn || sPaused)
        return;
    uint8_t i = 0;
    for (;;) {
        if (sSkip > 64u - i) {
            sSkip = (uint8_t)(sSkip - (64u - i));
            return;
        }
        i = (uint8_t)(i + sSkip);           /* newest input for this output is pos + i - 1 */
        int32_t acc = 1 << 13;
        uint8_t k = sPhase;
        for (uint8_t t = 0; t < TAPS; t++, k = (uint8_t)(k + L_UP))
            acc += (int32_t)kFir[k < L_UP * TAPS / 2u ? k : L_UP * TAPS - 1u - k] * ring[(uint8_t)(pos + i - 1u - t) & 127u];
        acc >>= 14;
        sample(acc < 0 ? 0 : acc > 4095 ? 4095u : (uint16_t)acc);
        sPhase = (uint8_t)(sPhase + M_DOWN);
        sSkip = (uint8_t)(sPhase / L_UP);
        sPhase = (uint8_t)(sPhase % L_UP);
    }
}

uint8_t *K10_STREAM_Frame(uint8_t i)
{
    return (sOn && !sPaused && i < used()) ? slot((uint8_t)(sTail + i)) : NULL;
}

void K10_STREAM_Done(void)
{
    if (used())
        sTail = (uint8_t)((sTail + 1u) % (2u * SLOTS));
}

/* 0x07E2, on squelch open / close and once a second: flags (bit 0 audio
 * running), modulation, RSSI dBm, frequency 10 Hz, next frame number, dropped */
void K10_STREAM_Service10ms(void)
{
    static uint8_t  tick, last;
    if (!sOn)
        return;
    if (!K10_BLE_Linked()) {
        K10_STREAM_Set(false);
        return;
    }
    const uint8_t  on = K10_AF_IsOn();
    if (++tick < 100u && on == last)
        return;
    tick = 0;
    last = on;
    struct __attribute__((packed)) {
        uint16_t id, size;
        uint8_t  flags, mod;
        int16_t  dbm;
        uint32_t freq;
        uint16_t no, dropped;
    } m = { 0x07E2, 12, on, gRxVfo->Modulation, (int16_t)(BK4819_GetRSSI_dBm() + dBmCorrTable[gRxVfo->Band]), gRxVfo->pRX->Frequency, (uint16_t)sNo, sDropped };
    K10_BLE_SendFrame(&m, sizeof(m));
}
