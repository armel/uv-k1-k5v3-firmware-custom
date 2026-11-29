/*
 * SW Radio - overlay app for the UV-K10 Pro's Si4732 (AM / shortwave / SSB,
 * plus FM). Needs the K10 port's API extension (si_io / si_patch / si_refclk,
 * app_api.h). Power-up, tuning and RSQ follow stock 8.02.16 (0x8019cac,
 * 0x801a060, 0x8019e5c, 0x8019bdc); the SSB patch is stock's, in external
 * flash at 0xA0000.
 *
 * Keys: UP/DOWN tune (hold = repeat) · MENU or V/M: mode FM/AM/LSB/USB ·
 *   * step · 2 or A/B: bandwidth · 0 or BAND: next broadcast band ·
 *   F + 0/4-9 (or F F, then any digits) = frequency in kHz, F/MENU to set
 *   it, EXIT to cancel · EXIT quits.
 * SSB below 1 kHz is the BFO (property 0x0100), the display shows the sum.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "../app_api.h"

enum { M_FM, M_AM, M_LSB, M_USB, M_N };

typedef struct {
    uint8_t  mode, step[3], bw[2];   /* step: FM, AM, SSB · bw: AM, SSB */
    uint32_t hz[M_N];
} cfg_t;

typedef struct __attribute__((packed)) {   /* saved: within the 16-byte local config */
    uint16_t fm10k, amk;
    uint32_t lsb, usb;
    uint8_t  mode, st, bwv;
} saved_t;

struct globals {
    uint8_t  inLen, rssi, snr, powered;
    bool     running, entry, ok, fArm;
    char     in[6];
    cfg_t    c;
    const app_api_t *A;
};
static struct globals g;
#define A (g.A)

uint64_t __aeabi_uidivmod(uint32_t n, uint32_t d){ return A->uidivmod(n, d); }
uint64_t __aeabi_uidiv(uint32_t n, uint32_t d) __attribute__((alias("__aeabi_uidivmod")));
uint64_t __aeabi_idivmod(int32_t n, int32_t d){ return A->idivmod(n, d); }
uint64_t __aeabi_idiv(int32_t n, int32_t d) __attribute__((alias("__aeabi_idivmod")));

static const char     kMode[M_N][4] = { "FM", "AM", "LSB", "USB" };
static const uint32_t kLo[M_N] = { 64000000u, 150000u, 150000u, 150000u };
static const uint32_t kHi[M_N] = { 108000000u, 30000000u, 30000000u, 30000000u };
/* steps in Hz: FM 10k/50k/100k/1M; AM 1k/5k/9k/10k/100k; SSB 10/50/100/500/1k/5k */
static const uint32_t kStep[3][6] = {
    { 10000u, 50000u, 100000u, 1000000u, 0, 0 },
    { 1000u, 5000u, 9000u, 10000u, 100000u, 0 },
    { 10u, 50u, 100u, 500u, 1000u, 5000u },
};
/* AM_CHANNEL_FILTER codes 0..6 = 6/4/3/2/1/1.8/2.5 kHz; SSB AUDIOBW 0..5 = 1.2/2.2/3/4/0.5/1 kHz */
static const char kBwAm[7][4]  = { "6k", "4k", "3k", "2k", "1k", "1.8", "2.5" };
static const char kBwSsb[6][4] = { "1.2", "2.2", "3k", "4k", ".5k", "1k" };
/* broadcast bands, kHz */
static const uint16_t kBand[] = { 531, 3200, 3900, 4750, 5900, 7200, 9400, 11600, 13570,
                                  15100, 17480, 18900, 21450, 25670 };

static void clearLine(uint8_t l) { for (uint8_t x = 0; x < 128; x++) A->fb[l][x] = 0; }

/* ---------------------------------------------------------------- Si4732 */
static bool io(const uint8_t *c, uint8_t n, uint8_t *r, uint8_t rn, uint16_t ms)
{
    return A->si_io(c, n, r, rn, ms);
}
static void prop(uint16_t p, uint16_t v)
{
    const uint8_t c[6] = { 0x12, 0, (uint8_t)(p >> 8), (uint8_t)p, (uint8_t)(v >> 8), (uint8_t)v };
    io(c, 6, 0, 0, 20);
}
static void powerDown(void)
{
    static const uint8_t c[1] = { 0x11 };
    if (g.powered) io(c, 1, 0, 0, 20);
    g.powered = 0;
}
static bool isSsb(void) { return g.c.mode >= M_LSB; }
static uint8_t si(void) { return isSsb() ? 2 : g.c.mode; }   /* step index */

static void bw(void)
{
    if (g.c.mode == M_AM)
        prop(0x3102, (uint16_t)(0x0100u | g.c.bw[0]));          /* + line-noise filter */
    else if (isSsb())                                              /* AVCEN, AFC off, cut filter */
        prop(0x0101, (uint16_t)(0x9010u | g.c.bw[1]));
}

static void tune(void)
{
    const uint32_t hz = g.c.hz[g.c.mode];
    uint8_t c[6];
    uint8_t n = 5;
    c[0] = 0x40; c[1] = 0x01; c[4] = 0; c[5] = 0;
    uint16_t v;
    if (g.c.mode == M_FM) {
        v = (uint16_t)(hz / 10000u); c[0] = 0x20; n = 4;
    } else if (isSsb()) {
        const uint32_t k = (hz + 500u) / 1000u;
        v = (uint16_t)k;
        c[1] = g.c.mode == M_USB ? 0x80 : 0x40;
        c[5] = k >= 1800u;
        n = 6;
        prop(0x0100, (uint16_t)(int16_t)((int32_t)hz - (int32_t)(k * 1000u)));   /* SSB_BFO */
    } else {
        v = (uint16_t)(hz / 1000u);
    }
    c[2] = (uint8_t)(v >> 8); c[3] = (uint8_t)v;
    io(c, n, 0, 0, 100);
}

static void powerUp(void)
{
    powerDown();
    const uint8_t m = g.c.mode;
    const uint8_t c[3] = { 0x01, m == M_FM ? 0x10 : isSsb() ? 0x31 : 0x11, 0x05 };
    g.ok = io(c, 3, 0, 0, 800);
    if (g.ok && isSsb()) {
        for (uint8_t l = 3; l < 7; l++) clearLine(l);
        A->print_normal("Loading SSB patch...", 0, 127, 4);
        A->blit_full();
        g.ok = A->si_patch();
    }
    if (!g.ok) return;
    g.powered = 1;
    prop(0x4000, 63);                                  /* RX_VOLUME */
    {   /* GPO2 = AM/SW antenna path (stock 0x8019ee0): high for AM/SSB, low for FM */
        static const uint8_t ctl[2] = { 0x80, 0x04 };
        const uint8_t set[2] = { 0x81, m == M_FM ? 0x00 : 0x04 };
        io(ctl, 2, 0, 0, 20);
        io(set, 2, 0, 0, 20);
    }
    if (m != M_FM) {
        prop(0x3302, 0);                               /* soft mute off */
        prop(0x3103, 0x7800);
    }
    prop(0x0201, A->si_refclk());                      /* REFCLK_FREQ calibration */
    bw();
    tune();
}

static void rsq(void)
{
    const uint8_t c[2] = { g.c.mode == M_FM ? 0x23 : 0x43, 0x01 };
    uint8_t r[8];
    if (g.powered && io(c, 2, r, g.c.mode == M_FM ? 8 : 6, 20)) { g.rssi = r[4]; g.snr = r[5]; }
}

/* ------------------------------------------------------------------- UI */
static char *put(char *o, const char *s) { while (*s) *o++ = *s++; return o; }
__attribute__((noinline)) static char *putu(char *o, uint32_t v) { return A->append_u32(o, v); }

static void stepText(char *o, uint32_t s)
{
    if (s >= 1000u) { o = putu(o, s / 1000u); *o++ = 'k'; }
    else o = putu(o, s);
    *o = 0;
}

/* lines 5-6: RSSI / SNR text and bar, pushed alone (pages 6, 7) every 0.5 s;
 * a whole-screen blit is heard as a flutter while the speaker is on */
static void drawRsq(bool blit)
{
    char b[24], *o;
    clearLine(5); clearLine(6);
    if (!g.ok) return;
    o = put(b, "RSSI "); o = putu(o, g.rssi); o = put(o, "dBuV SNR "); o = putu(o, g.snr); *o = 0;
    A->print_normal(b, 0, 127, 5);
    const uint8_t w = g.rssi >= 80 ? 127 : (uint8_t)(g.rssi * 127u / 80u);   /* 0..80 dBuV */
    for (uint8_t x = 0; x < w; x++) A->fb[6][x] = 0x3C;
    if (blit) { A->blit_page(6); A->blit_page(7); }
}

static void drawStatus(void)
{
    A->status_clear();
    A->draw_battery();
    A->print_tiny("SI4732", 2, 1, true, true);
    if (g.fArm) A->print_tiny("F", 30, 1, true, true);
    A->blit_status();
}

/* lines 1-2: the frequency alone (pages 2, 3), for tuning steps */
static void drawFreq(void)
{
    clearLine(1); clearLine(2);
    A->draw_frequency(g.c.hz[g.c.mode] / 10u, 16, 1);
    A->blit_page(2); A->blit_page(3);
}

static void draw(void)
{
    char b[24], *o;
    A->display_clear();
    drawStatus();
    if (!g.ok) {
        A->print_normal("Si4732 not ready", 0, 127, 3);
        A->blit_full();
        return;
    }
    if (g.entry) {
        o = put(b, "> "); for (uint8_t i = 0; i < g.inLen; i++) *o++ = g.in[i];
        o = put(o, " kHz"); *o = 0;
        A->print_string(b, 0, 127, 1, 8);
    } else {
        A->draw_frequency(g.c.hz[g.c.mode] / 10u, 16, 1);
    }
    o = put(b, kMode[g.c.mode]);
    o = put(o, "  BW ");
    o = put(o, g.c.mode == M_AM ? kBwAm[g.c.bw[0]] : isSsb() ? kBwSsb[g.c.bw[1]] : "-");
    o = put(o, "  ST ");
    stepText(o, kStep[si()][g.c.step[si()]]);
    A->print_normal(b, 0, 127, 4);
    drawRsq(false);
    A->blit_full();
}

/* ------------------------------------------------------------------ keys */
static void clampHz(void)
{
    uint32_t *h = &g.c.hz[g.c.mode];
    if (*h < kLo[g.c.mode]) *h = kHi[g.c.mode];
    else if (*h > kHi[g.c.mode]) *h = kLo[g.c.mode];
}

static void stepTune(int8_t d)
{
    const uint32_t s = kStep[si()][g.c.step[si()]];
    uint32_t *h = &g.c.hz[g.c.mode];
    if (d > 0) *h = (*h / s + 1u) * s;                 /* snap to the step grid */
    else if (d < 0) *h = (*h % s) ? (*h / s) * s : *h - s;
    clampHz();
    tune();
}

static void nextBand(void)
{
    uint32_t *h = &g.c.hz[g.c.mode];
    if (g.c.mode == M_FM) { *h = *h < 87500000u ? 87500000u : 64000000u; tune(); return; }
    const uint32_t k = *h / 1000u;
    uint8_t i = 0;
    while (i < sizeof(kBand) / sizeof(kBand[0]) && kBand[i] <= k) i++;
    if (i == sizeof(kBand) / sizeof(kBand[0])) i = 0;
    *h = kBand[i] * 1000u;
    tune();
}

static void onKey(uint8_t k)
{
    if (g.entry) {
        if (k <= APP_KEY_9 && g.inLen < sizeof(g.in)) g.in[g.inLen++] = (char)('0' + k);
        else if (k == APP_KEY_EXIT) { if (g.inLen) g.inLen--; else g.entry = false; }
        else if (k == APP_KEY_F || k == APP_KEY_MENU) {
            uint32_t v = 0;
            for (uint8_t i = 0; i < g.inLen; i++) v = v * 10u + (uint32_t)(g.in[i] - '0');
            v *= 1000u;
            if (v >= kLo[g.c.mode] && v <= kHi[g.c.mode]) { g.c.hz[g.c.mode] = v; tune(); }
            g.entry = false;
        }
        return;
    }
    if (g.fArm) {                     /* F + key; K10 BAND / V/M / A/B arrive as F+1 / F+3 / F+2 */
        g.fArm = false;
        if (k == APP_KEY_1) { nextBand(); return; }
        if (k == APP_KEY_3) { k = APP_KEY_MENU; }            /* mode */
        else if (k == APP_KEY_2) { /* bandwidth, below */ }
        else if (k == APP_KEY_F) { g.entry = true; g.inLen = 0; return; }
        else if (k <= APP_KEY_9) { g.entry = true; g.inLen = 1; g.in[0] = (char)('0' + k); return; }
    }
    switch (k) {
    case APP_KEY_UP:
    case APP_KEY_DOWN: stepTune(A->nav_dir(k)); break;
    case APP_KEY_MENU: g.c.mode = (uint8_t)((g.c.mode + 1u) % M_N); powerUp(); break;
    case APP_KEY_STAR: {
        uint8_t *s = &g.c.step[si()];
        *s = (uint8_t)(*s + 1u);
        if (*s >= 6 || kStep[si()][*s] == 0) *s = 0;
        break;
    }
    case APP_KEY_2:
        if (g.c.mode == M_AM) g.c.bw[0] = (uint8_t)((g.c.bw[0] + 1u) % 7u);
        else if (isSsb()) g.c.bw[1] = (uint8_t)((g.c.bw[1] + 1u) % 6u);
        bw();
        break;
    case APP_KEY_0: nextBand(); break;
    case APP_KEY_F: g.fArm = true; break;
    case APP_KEY_EXIT: g.running = false; break;
    default: break;
    }
}

static void defaults(void)
{
    g.c.mode = M_AM;
    g.c.hz[M_FM] = 98000000u; g.c.hz[M_AM] = 9650000u;
    g.c.hz[M_LSB] = 7100000u; g.c.hz[M_USB] = 14200000u;
    g.c.step[0] = 2; g.c.step[1] = 1; g.c.step[2] = 2;
    g.c.bw[0] = 0; g.c.bw[1] = 2;
}

static void load(void)
{
    saved_t v;
    A->cfg_load((uint8_t *)&v, sizeof(v));
    defaults();
    if (v.mode >= M_N) return;
    g.c.mode = v.mode;
    g.c.hz[M_FM] = v.fm10k * 10000u; g.c.hz[M_AM] = v.amk * 1000u;
    g.c.hz[M_LSB] = v.lsb; g.c.hz[M_USB] = v.usb;
    g.c.step[0] = v.st & 3u; g.c.step[1] = (v.st >> 2) & 7u; g.c.step[2] = (uint8_t)(v.st >> 5);
    g.c.bw[0] = v.bwv & 7u; g.c.bw[1] = (v.bwv >> 4) & 7u;
    for (uint8_t m = 0; m < M_N; m++)
        if (g.c.hz[m] < kLo[m] || g.c.hz[m] > kHi[m]) { defaults(); return; }
    if (g.c.step[1] > 4 || g.c.step[2] > 5 || g.c.bw[0] > 6 || g.c.bw[1] > 5) defaults();
}

static void save(void)
{
    saved_t v;
    v.fm10k = (uint16_t)(g.c.hz[M_FM] / 10000u); v.amk = (uint16_t)(g.c.hz[M_AM] / 1000u);
    v.lsb = g.c.hz[M_LSB]; v.usb = g.c.hz[M_USB];
    v.mode = g.c.mode;
    v.st = (uint8_t)(g.c.step[0] | (g.c.step[1] << 2) | (g.c.step[2] << 5));
    v.bwv = (uint8_t)(g.c.bw[0] | (g.c.bw[1] << 4));
    A->cfg_save((const uint8_t *)&v, sizeof(v));
}

__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *api)
{
    A = api;
    A->backlight_on();
    if (A->api_size < APP_API_SIZE_K10 || !A->si_detect || !A->si_detect()) {
        A->display_clear();
        A->print_normal("No Si4732 / K10 FW", 0, 127, 3);
        A->blit_full();
        A->delay_ms(1500);
        return;
    }
    load();

    A->set_af(APP_AF_MUTE);                 /* BK4829 quiet, Si4732 owns the speaker */
    A->audio_path(true);
    powerUp();

    g.running = true;
    uint8_t held = APP_KEY_INVALID, t = 0;
    uint16_t heldMs = 0;
    bool ignore = true, dirty = true;
    while (g.running) {
        const uint8_t key = A->get_key();
        if (ignore) {
            if (key == APP_KEY_INVALID) ignore = false;
        } else if (key == APP_KEY_SAVER) {
            held = APP_KEY_INVALID;
        } else if (key == APP_KEY_INVALID || key == APP_KEY_WAKE || key == APP_KEY_PTT) {
            held = APP_KEY_INVALID; heldMs = 0;
            if (key == APP_KEY_WAKE) dirty = true;
        } else if (key != held) {
            A->backlight_on();
            held = key; heldMs = 0;
            const bool tuneOnly = (key == APP_KEY_UP || key == APP_KEY_DOWN) && !g.entry && !g.fArm;
            onKey(key);
            if (tuneOnly) drawFreq(); else dirty = true;
        } else if (key == APP_KEY_UP || key == APP_KEY_DOWN) {
            heldMs = (uint16_t)(heldMs + 50u);
            if (heldMs >= 400u) { onKey(key); drawFreq(); }   /* repeat: frequency lines only */
        }
        const bool saver = key == APP_KEY_SAVER;
        if (dirty && !saver) { draw(); dirty = false; t = 0; }
        else if (++t >= 10) {                     /* RSQ every 0.5 s, lines 5-6 only */
            t = 0; rsq();
            if (!saver) drawRsq(true);
        }
        for (uint8_t i = 0; i < 5; i++) { A->delay_ms(10); A->backlight_update(); }
    }

    while (A->get_key() != APP_KEY_INVALID) A->delay_ms(10);
    powerDown();
    A->audio_path(false);
    save();
}
