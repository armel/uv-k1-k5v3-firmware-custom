/* Copyright 2026 — Apache-2.0
 * Sonde: decode Meteomodem M10 and M20, MRZ-N1 / MP3-H1 and Vaisala RS41
 * radiosondes on PA4 at 19.2 kHz: the four former Sonde apps in one paged
 * app (API level 5, in the app pool).
 *
 * The root keeps the radio set-up and the sample loop. While it samples, the
 * window holds one decoder leaf (1 to 4). A redraw (a frame, a key, or every
 * 240 ms without frames) loads leaf 0, which takes the key and draws the
 * screen, then the decoder again: the former apps stopped sampling for their
 * redraws as well, and rearmed their decoder after it.
 */
#include "sonde_app.h"
#include "sonde_assets.h"

sonde_state_t g;

void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *D = d; const uint8_t *S = s;
    while (n--) *D++ = *S++;
    return d;
}

uint64_t __aeabi_uidivmod(uint32_t n, uint32_t d){ return g.A->uidivmod(n, d); }
uint64_t __aeabi_uidiv(uint32_t n, uint32_t d) __attribute__((alias("__aeabi_uidivmod")));
uint64_t __aeabi_idivmod(int32_t n, int32_t d){ return g.A->idivmod(n, d); }
uint64_t __aeabi_idiv(int32_t n, int32_t d) __attribute__((alias("__aeabi_idivmod")));

/* PA4 audio capture and the cycle clock are resident (API level 3). */
#define FS 19200u
#define CYC_PER_SAMPLE (48000000u / FS)
#define CYC_PER_MS 48000u
#define REG_13 0x13
#define REG_2B 0x2B
#define REG_38 0x38
#define REG_39 0x39
#define REG_43 0x43
#define REG_43_SONDE 0x7E2Cu    /* the widest IF filter, as all four had it (restored on exit) */
#define REG_47 0x47
#define REG_47_SONDE 0x6942u    /* AF select 9: the speech filter, too narrow, bypassed */
#define REG_73 0x73
#define TRACK_CYC (2000u * CYC_PER_MS)
#define DWELL_CYC (2500u * CYC_PER_MS)   /* AUTO: a decoder that never decoded */
#define HOLD_CYC (10000u * CYC_PER_MS)   /* AUTO: one that has, after its last frame */
#define LED_STEP (FS / 10u)
#define CFG_MAGIC 0x5Du
#define BEEP_HZ 1536u
#define BEEP_MS 80u

/* Each decoder's sample-loop timing, as its former app had it: a key poll
 * every keyEvery samples (40 ms, RS41 20 ms), a redraw every `refresh`
 * polls while no frame came for 2 s (240 ms; MRZ 2 s), and, while frames
 * come once a second, no poll from guardLo to guardLo + guardW ms after the
 * last one (M10, M20: a held sample may flip a bit of the next header). */
static const struct {
    uint16_t keyEvery, guardLo;
    uint8_t refresh, guardW;
} timing[SONDE_TYPES] = {
    { 768u, 780u,  6u, 80u },   /* M10 */
    { 768u, 850u,  6u, 70u },   /* M20 */
    { 768u,   0u, 50u,  0u },   /* MRZ */
    { 384u,   0u, 12u,  0u },   /* RS41 */
};

/* RX audio: the wide AF select and the speaker as configured. Shared by the
 * start-up, key 1, tune() and the decode beep (tones_off_rx mutes the AF). */
__attribute__((noinline))
void rxAudio(void)
{
    g.A->bk_write(REG_47, REG_47_SONDE);
    g.A->audio_path(g.cfg.spk);
}

__attribute__((noinline))
void tune(void)
{
    uint32_t f = (uint32_t)((int32_t)g.vfoFreq + g.cfg.offSteps * STEP_10HZ);
    g.A->bk_write(REG_38, (uint16_t)(f & 0xFFFFu));
    g.A->bk_write(REG_39, (uint16_t)(f >> 16));
    g.A->tones_off_rx();         /* REG_30 to 0 then RX: VCO recalibration, relock */
    rxAudio();
}

__attribute__((noinline))
void applyAtt(void)
{
    uint16_t reg = g.A->bk_read(REG_13), gain;
    g.A->asset_read((uint16_t)(ATT_REG13 + g.cfg.att * 2u), &gain, sizeof gain);
    g.A->bk_write(REG_13, (uint16_t)((reg & ~0x03FFu) | gain));
    g.A->set_agc(false);
}

static void decodeBeep(void)
{
    g.A->play_tone(BEEP_HZ, BEEP_MS);
    g.A->tones_off_rx();
    rxAudio();
}

/* Decoder g.cfg.type into the window: a clean state (init) or its search
 * again, the DC level kept. False: a CRC error. */
static bool decoder(void *dec, bool init)
{
    if (!g.A->leaf_load((uint8_t)(LEAF_DEC + g.cfg.type))) return false;
    if (init) sonde_ops.init(dec);
    else sonde_ops.rearm(dec);
    return true;
}

/* Returns on EXIT, a hand-off or a leaf CRC error. */
__attribute__((noinline))
static void listen(void)
{
    uint32_t dec[SONDE_DEC_SIZE / 4u];   /* the loaded decoder's state */
    sonde_frame_t fr;
    /* The two per-sample services, held in registers: their table slots lie
     * past the ldr immediate range. */
    uint32_t (*const clk)(void) = g.A->cycles_48mhz;
    uint16_t (*const sample)(void) = g.A->af_capture_sample;
    uint8_t key = APP_KEY_INVALID;
    bool frame = false, init = true;
    g.tFrame = clk();
    for (;;) {
        /* AUTO: the next decoder once this one has heard nothing for 2.5 s,
         * or for 10 s since its last frame. */
        if (g.cfg.mode == SONDE_AUTO && !g.track &&
            (uint32_t)(clk() - g.tFrame) > (g.locked ? HOLD_CYC : DWELL_CYC)) {
            if (++g.cfg.type >= SONDE_TYPES) g.cfg.type = SONDE_M10;
            g.tFrame = clk(); g.locked = false; init = true;
        }
        /* The redraw: leaf 0 takes the key, reads the RSSI and draws. */
        if (!g.A->leaf_load(LEAF_UI)) return;
        const uint8_t ui = sonde_ui(key);
        if (ui == SONDE_UI_EXIT) return;
        if (ui == SONDE_UI_TYPE) init = true;
        g.A->blit_status();
        g.A->blit_full();
        g.A->backlight_on();
        if (frame) {
            /* The beep blocks and relocks the RX: here, between frames, after
             * the redraw. Saved: AUTO keeps the decoder that heard the sonde
             * (identical bytes cost nothing). */
            if (g.cfg.beep) decodeBeep();
            g.A->cfg_save(&g.cfg.magic, sizeof g.cfg);
        }
        if (!decoder(dec, init)) return;
        key = APP_KEY_INVALID; frame = false; init = false;

        const unsigned type = g.cfg.type;
        const unsigned keyEvery = timing[type].keyEvery, refreshes = timing[type].refresh;
        const uint32_t guardLo = timing[type].guardLo * CYC_PER_MS;
        const uint32_t guardW = timing[type].guardW * CYC_PER_MS;
        bool (*const push)(void *, uint16_t) = sonde_ops.push;
        uint8_t (*const state)(const void *) = sonde_ops.state;
        bool (*const parse)(void *, sonde_frame_t *) = sonde_ops.parse;
        unsigned cnt = 0, refresh = 0;
        /* Key scans and UI work span sample periods; resume from now. */
        uint32_t next = clk() + CYC_PER_SAMPLE;
        for (;;) {
            while ((int32_t)(clk() - next) < 0) {}
            next += CYC_PER_SAMPLE;
            const uint16_t x = sample();
            if (push(dec, x) && parse(dec, &fr)) {
                g.info = fr.fix;
                g.nOk++;
                g.led = 3u; g.ledCnt = 0; g.A->led(true);
                g.tFrame = clk(); g.track = g.locked = true;
                frame = true;
            }
            const uint8_t st = state(dec);
            /* No poll in a frame but where a held sample is harmless: get_key
             * alone exceeds one sample period. */
            if (st == SONDE_BUSY) continue;
            if (st == SONDE_IDLE && g.led && ++g.ledCnt >= LED_STEP) {
                g.ledCnt = 0; g.led--; g.A->led(g.led & 1u);
            }
            if (st != SONDE_IDLE || !frame) {
                if (++cnt < keyEvery) continue;
                if (g.track && (uint32_t)(clk() - g.tFrame - guardLo) < guardW) continue;
            }
            cnt = 0;
            const uint8_t k = g.A->get_key();
            if (k != g.prevKey && k != APP_KEY_INVALID) g.pendKey = k;
            g.prevKey = k;
            if (g.pendKey == APP_KEY_EXIT) return;
            if ((uint32_t)(clk() - g.tFrame) > TRACK_CYC) g.track = false;
            /* Inside a frame, a press waits for its end (EXIT acts at once). */
            if (st == SONDE_IDLE &&
                (frame || g.pendKey != APP_KEY_INVALID || (!g.track && ++refresh >= refreshes))) {
                key = g.pendKey; g.pendKey = APP_KEY_INVALID;
                break;
            }
            /* A poll alone: the sample clock kept, the last sample held over it. */
            while ((int32_t)(clk() - next) >= 0) { push(dec, x); next += CYC_PER_SAMPLE; }
        }
    }
}

__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *api)
{
    g.A = api; g.prevKey = g.pendKey = APP_KEY_INVALID; api->led(false);
    api->af_capture_open();
    api->backlight_on();
    g.vfoFreq = api->rx_freq();
    api->bk_write(REG_2B, (uint16_t)((api->bk_read(REG_2B) | 0x0700u) & ~0x0007u));
    api->bk_write(REG_73, (uint16_t)(api->bk_read(REG_73) | 0x0010u));
    const uint16_t r13 = api->bk_read(REG_13);
    const uint16_t r43 = api->bk_read(REG_43);
    api->bk_write(REG_43, REG_43_SONDE);
    api->cfg_load(&g.cfg.magic, sizeof g.cfg);   /* straight into g, as saved */
    if (g.cfg.magic != CFG_MAGIC || g.cfg.att >= ATT_COUNT ||   /* erased or junk */
        g.cfg.mode > SONDE_AUTO || g.cfg.type >= SONDE_TYPES ||
        (uint32_t)(g.cfg.offSteps + OFF_MAX) > 2u * OFF_MAX) {
        g.cfg.magic = CFG_MAGIC;
        g.cfg.spk = g.cfg.beep = 0;
        g.cfg.att = 3u;
        g.cfg.offSteps = 0;
        g.cfg.mode = SONDE_AUTO;
        g.cfg.type = SONDE_M10;
    }
    applyAtt();
    tune();                      /* on the saved offset; sets the audio path too */
    api->delay_ms(50);
    /* Back from GeoNav: show the last frame again, and AUTO stays on its
     * decoder (the saved type) as after a frame. */
    if (api->handoff_read(&g.info, APP_HANDOFF_MAX, NULL) == (int16_t)APP_HANDOFF_MAX) {
        g.nOk = 1u;
        g.locked = true;
    }
    listen();
    if (g.cfg.offSteps) { g.cfg.offSteps = 0; tune(); }
    api->bk_write(REG_13, r13);
    api->set_agc(true);
    api->bk_write(REG_43, r43);
    api->af_capture_close();
    api->set_af(APP_AF_MUTE);
    api->audio_path(false);
    api->led(false);
}
