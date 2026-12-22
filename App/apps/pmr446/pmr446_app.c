/* Copyright 2026 Johan Denoyer (F4WAT) - https://github.com/jdenoy
 * Written for the overlay-app framework of Armel F4HWN's firmware.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 *     Unless required by applicable law or agreed to in writing, software
 *     distributed under the License is distributed on an "AS IS" BASIS,
 *     WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *     See the License for the specific language governing permissions and
 *     limitations under the License.
 */
/*
 * PMR446: the 16 analogue channels (446.00625 to 446.19375 MHz, narrow FM):
 * scan, listen, talk, CTCSS/DCS per channel, decoding of the received code,
 * and an emergency key for channel 7 code 7. Keys and limits: README.md.
 *
 * beam_prepare gives a temporary 70 cm VFO (434.5 MHz, narrow FM): its squelch
 * and PA settings serve here, and the user's VFO comes back when the app
 * returns. The app then writes the channel's frequency and subtone registers
 * itself. tx_state would judge 434.5 MHz: txAllowed reads the radio's TX lock.
 *
 * The chip either checks one given code (the firmware's tone squelch) or
 * measures an unknown one (its CTCSS/DCS scanner), not both. With no RX code
 * the app measures. With one it checks, and turns to measuring when a carrier
 * stays WRONG_TICKS without that code, to show what is received.
 */
#include <stdint.h>
#include <stdbool.h>
#include "../app_api.h"
#include "pmr446_assets.h"
#include "pmr446_css.h"

#define REG_INT_FLAGS 0x02u
#define REG_STATUS    0x0Cu   /* bit 0 interrupt, 1 squelch open, 15:14 DCS   */
#define REG_SUBTONE   0x07u   /* tone or DCS rate                             */
#define REG_DCS_WORD  0x08u
#define REG_DTMF      0x24u
#define REG_LINK      0x30u
#define REG_PA        0x36u
#define REG_FREQ_LOW  0x38u
#define REG_FREQ_HIGH 0x39u
#define REG_INT_MASK  0x3Fu
#define REG_SUBAUDIO  0x51u
#define REG_CTCSS     0x68u   /* bit 15 set: nothing measured                 */
#define REG_DCS_HIGH  0x69u
#define REG_DCS_LOW   0x6Au
#define SUBAUDIO_SCAN 0x0300u /* as BK4819_SetScanFrequency                   */
#define SUBAUDIO_CTCSS 0x9040u /* as BK4819_SetCTCSSFrequency                 */
#define SUBAUDIO_DCS  0xA033u /* as BK4819_SetCDCSSCodeWord                   */
#define DCS_RATE      2775u
#define LINK_TX       0xC1FEu /* as BK4819_TxOn_Beep, microphone on           */
/* The firmware's CheckRadioInterrupts reads the "lost" bits as code present
 * and the "found" bits as code absent; so does this app. */
#define INT_CTCSS_ON  (1u << 6)
#define INT_CTCSS_OFF (1u << 7)
#define INT_DCS_ON    (1u << 8)
#define INT_DCS_OFF   (1u << 9)

#define CH_COUNT      16u
#define FREQ_CH1      44600625u        /* 10 Hz units */
#define FREQ_STEP     1250u
#define SOS_CH        6u               /* channel 7 */
#define SOS_CODE      7u               /* 85.4 Hz   */
#define F_LOCK_ADDR   0x00A150u        /* App/settings.c: gSetting_F_LOCK */
/* The TX locks of the Fusion preset that allow 446.0 to 446.2 MHz: default,
 * FCC, CA, PMR 446, none (test/sim_app.py checks them in the firmware). */
#define F_LOCK_OK     ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 7) | (1u << 10))
#define F_LOCK_PMR    7u
#define POWER_MAX     4u               /* LOW4, about 500 mW: the PMR446 limit */
#define POWER_SOS     7u               /* HIGH, about 5 W: emergency, Konami code */
#define TX_MAX_MS     180000u          /* the PMR446 time-out */

/* 10 ms ticks */
#define SETTLE_TICKS  6u      /* squelch not read after a retune              */
#define DWELL_TICKS   4u      /* then this long on a closed channel           */
#define CLOSE_TICKS   5u      /* squelch closed this long: end of reception   */
#define DECODE_TICKS  21u     /* the firmware scanner's period                */
#define WRONG_TICKS   80u
#define SKIP_TICKS    200u    /* scan: leave a carrier without the RX code    */
#define HOLD_TICKS    300u    /* scan: stay after a reception                 */
#define REPEAT_FIRST  45u
#define REPEAT_NEXT   8u
#define NOT_MEASURED  (-128)
#define CFG_MAGIC     0xA7u

enum { F_CH, F_RX, F_TX, F_POWER, F_COUNT };

typedef struct {
    uint8_t magic, ch, power, reserved;
    uint8_t code[2][CH_COUNT];         /* RX then TX, PMR446 codes, 0 = none */
} cfg_t;

static struct {
    const app_api_t *A;
    uint8_t field, held, repeat, digit, digitAge;
    uint8_t limit;                     /* highest power step offered */
    uint8_t konami;                    /* keys of the code entered so far */
    uint8_t settle, dwell, closed, denied;
    uint8_t hit;                       /* CTCSS index measured once, + 1 */
    uint8_t rxCode, txCode;            /* those in use */
    uint8_t seen;                      /* PMR446 code measured, 0 = not one */
    bool running, dirty, sos, scan, monitor, tx;
    bool open, match, measure, decoded, audio;
    uint16_t openTicks, hold, active;
    char seenText[10];                 /* "" = nothing measured */
    int8_t level[CH_COUNT];            /* dBm, or NOT_MEASURED */
    int8_t floor;                      /* the noise: level with the squelch closed */
    cfg_t cfg;
} g;
#define A (g.A)

/* ---- codes ---- */
/* Entries of the firmware's tables, by firmware index. */
static uint16_t ctcssHz10(uint8_t code)
{
    uint16_t v;
    A->asset_read((uint16_t)(CTCSS + code * 2u), &v, 2u);
    return v;
}

static uint32_t dcsCode(uint8_t code)
{
    uint8_t low;
    A->asset_read((uint16_t)(DCS_LOW + code), &low, 1u);
    return low | (code >= 64u ? 0x100u : 0u);
}

static void resolve(uint8_t n, uint8_t *type, uint8_t *code)
{
    uint8_t t = 0u;
    *code = 0u;
    if (n) {
        t = 1u;
        if (n >= CODE_DCS_I)      { t = 3u; n = (uint8_t)(n - DCS_PMR); }
        else if (n >= CODE_DCS_N) t = 2u;
        A->asset_read((uint16_t)(PMR_CODES + n - 1u), code, 1u);
    }
    *type = t;
}

/* "07 85.4", "D023N" or "OFF" for a firmware code type and index; n: its
 * PMR446 number, shown for a tone, 0 when it has none. */
static void putCode(char *o, uint8_t n, uint8_t type, uint8_t code)
{
    if (type == 0u) { *o++ = 'O'; *o++ = 'F'; *o++ = 'F'; }
    else if (type == 1u) {
        if (n) {
            if (n < 10u) *o++ = '0';
            o = A->append_u32(o, n);
            *o++ = ' ';
        }
        o = A->append_u32(o, ctcssHz10(code));
        o[0] = o[-1]; o[-1] = '.'; o++;
    } else {
        const uint32_t v = dcsCode(code);
        *o++ = 'D';
        *o++ = (char)('0' + (v >> 6)); *o++ = (char)('0' + ((v >> 3) & 7u));
        *o++ = (char)('0' + (v & 7u)); *o++ = type == 2u ? 'N' : 'I';
    }
    *o = '\0';
}

/* PMR446 code of a measured one (always a normal DCS), 0 when not in the list. */
static uint8_t pmrNumber(uint8_t type, uint8_t code)
{
    uint8_t map[CT_PMR + DCS_PMR];
    A->asset_read(PMR_CODES, map, sizeof map);
    const unsigned first = type == 1u ? 0u : CT_PMR;
    const unsigned last  = type == 1u ? CT_PMR : CT_PMR + DCS_PMR;
    for (unsigned i = first; i < last; i++)
        if (map[i] == code) return (uint8_t)(i + 1u);
    return 0u;
}

/* ---- receiver ---- */
static void setAudio(bool on)
{
    if (on != g.audio) { g.audio = on; A->audio_path(on); }
}

/* Start a new measurement: the chip keeps the previous result otherwise. */
static void restartMeasure(void)
{
    A->bk_write(REG_SUBAUDIO, SUBAUDIO_SCAN);
    A->tones_off_rx();
    A->set_af(APP_AF_FM);
    g.settle = SETTLE_TICKS;
}

static void setFrequency(void)
{
    const uint32_t f = FREQ_CH1 + g.cfg.ch * FREQ_STEP;
    A->bk_write(REG_FREQ_LOW, (uint16_t)f);
    A->bk_write(REG_FREQ_HIGH, (uint16_t)(f >> 16));
}

/* The subtone registers for PMR446 code n: what the chip sends in TX and
 * checks in RX. */
static void setSubtone(uint8_t n)
{
    uint8_t type, code;
    resolve(n, &type, &code);
    if (type == 0u) {
        A->bk_write(REG_SUBAUDIO, 0u);
    } else if (type == 1u) {
        A->bk_write(REG_SUBAUDIO, SUBAUDIO_CTCSS);
        A->bk_write(REG_SUBTONE, ctcssWord(ctcssHz10(code)));
    } else {
        uint32_t w = dcsWord(dcsCode(code));
        if (type == 3u) w ^= 0x7FFFFFu;
        A->bk_write(REG_SUBAUDIO, SUBAUDIO_DCS);
        A->bk_write(REG_SUBTONE, DCS_RATE);
        A->bk_write(REG_DCS_WORD, (uint16_t)(w & 0xFFFu));
        A->bk_write(REG_DCS_WORD, (uint16_t)(0x8000u | (w >> 12)));
    }
}

/* Tune to g.cfg.ch with its codes, or to measure the received code. */
static void tune(bool measure)
{
    const uint8_t ch = g.cfg.ch;
    g.rxCode = g.sos ? 0u : g.cfg.code[0][ch];
    g.txCode = g.sos ? SOS_CODE : g.cfg.code[1][ch];
    g.measure = measure || !g.rxCode;
    g.audio = true;
    setAudio(false);                   /* the link restart below clicks */
    setFrequency();
    if (!g.measure) {
        setSubtone(g.rxCode);
        A->bk_write(REG_INT_MASK, INT_CTCSS_ON | INT_CTCSS_OFF | INT_DCS_ON | INT_DCS_OFF);
        A->tones_off_rx();
    } else {
        restartMeasure();
    }
    A->set_af(APP_AF_FM);
    g.settle = SETTLE_TICKS;
    g.match = false;
    g.hit = 0u;
    g.dirty = true;
}

static void select(void)
{
    g.open = g.decoded = false;
    g.seenText[0] = '\0';
    g.closed = 0u;
    g.dwell = DWELL_TICKS;
    A->led(false);
    tune(false);
}

static void measureCode(void)
{
    uint8_t type = 0u, code = CSS_NONE;
    const uint16_t high = A->bk_read(REG_DCS_HIGH);
    if (!(high & 0x8000u)) {
        uint8_t low[DCS_FW];
        A->asset_read(DCS_LOW, low, sizeof low);
        code = dcsFind(((uint32_t)(high & 0xFFFu) << 12) |
                       (A->bk_read(REG_DCS_LOW) & 0xFFFu), low);
        type = 2u;
    } else {
        const uint16_t raw = A->bk_read(REG_CTCSS);
        if (raw & 0x8000u) return;     /* nothing yet: keep measuring */
        uint16_t hz[CT_FW];
        A->asset_read(CTCSS, hz, sizeof hz);
        code = ctcssFind(raw & 0x1FFFu, hz);
        /* a tone counts when two measurements agree, as in the firmware */
        if (code != CSS_NONE && g.hit != code + 1u) {
            g.hit = (uint8_t)(code + 1u);
            code = CSS_NONE;
        }
        type = 1u;
    }
    if (code == CSS_NONE) { restartMeasure(); return; }
    g.decoded = true;
    g.seen = pmrNumber(type, code);
    putCode(g.seenText, g.seen, type, code);
    if (g.seen && g.seen == g.rxCode) g.match = true;
    g.dirty = true;
}

static void checkCode(void)
{
    for (unsigned n = 0; n < 4u && (A->bk_read(REG_STATUS) & 1u); n++) {
        A->bk_write(REG_INT_FLAGS, 0u);
        const uint16_t f = A->bk_read(REG_INT_FLAGS);
        const bool was = g.match;
        if (f & (INT_CTCSS_OFF | INT_DCS_OFF)) g.match = false;
        if ((f & INT_CTCSS_ON) ||
            ((f & INT_DCS_ON) && (A->bk_read(REG_STATUS) >> 14) == 1u)) g.match = true;
        if (g.match != was) g.dirty = true;
    }
}

static void sampleLevel(void)
{
    const int16_t dbm = A->rssi_dbm();
    const int8_t v = (int8_t)(dbm < -127 ? -127 : dbm > 0 ? 0 : dbm);
    g.level[g.cfg.ch] = v;
    if (!g.open)
        g.floor = g.floor == NOT_MEASURED ? v : (int8_t)(g.floor + (v - g.floor) / 4);
}

static void receive(void)
{
    if (g.settle) { g.settle--; }
    else {
        if (!g.measure) checkCode();
        if (A->bk_read(REG_STATUS) & 2u) {
            g.closed = 0u;
            if (!g.open) {
                g.open = true;
                sampleLevel();
                g.openTicks = 0u;
                g.decoded = false;
                g.hit = 0u;
                g.seenText[0] = '\0';
                g.active |= (uint16_t)(1u << g.cfg.ch);
                A->led(true);
                if (g.measure) restartMeasure();
                g.dirty = true;
            }
        } else if (g.open && ++g.closed >= CLOSE_TICKS) {
            const bool was = g.audio;
            g.open = false;
            A->led(false);
            if (g.scan && was) g.hold = HOLD_TICKS;
            if (g.rxCode && g.measure) tune(false);   /* back to checking */
            g.match = false;
            g.dirty = true;
        }
    }
    if (g.open) {
        if (g.openTicks < 0xFFFFu) g.openTicks++;
        if (g.rxCode && !g.match && !g.measure && g.openTicks == WRONG_TICKS)
            tune(true);
        else if (g.measure && !g.decoded && g.openTicks % DECODE_TICKS == 0u)
            measureCode();
    }
    setAudio(g.monitor || (g.open && (!g.rxCode || g.match)));
}

static void scanStep(void)
{
    if (g.settle) return;
    if (g.open) {
        if (g.audio) g.hold = HOLD_TICKS;
        else if (g.openTicks >= SKIP_TICKS) goto next;
        return;
    }
    if (g.hold) { g.hold--; return; }
    if (g.dwell) { g.dwell--; return; }
next:
    sampleLevel();
    g.hold = 0u;
    g.cfg.ch = (uint8_t)((g.cfg.ch + 1u) & (CH_COUNT - 1u));
    select();
}

/* ---- display ---- */
static void invert(uint8_t line, uint8_t from, uint8_t to)
{
    for (unsigned x = from; x <= to; x++) A->fb[line][x] ^= 0xFFu;
}

static void codeRow(uint8_t line, char side, uint8_t n)
{
    char s[14], *o = s;
    uint8_t type, code;
    *o++ = side; *o++ = 'X'; *o++ = ' ';
    resolve(n, &type, &code);
    putCode(o, n, type, code);
    A->print_normal(s, 2u, 0u, line);
}

static void draw(void)
{
    char s[14], *o;
    const uint8_t ch = g.cfg.ch, n = (uint8_t)(ch + 1u);

    A->display_clear();
    A->status_clear();
    A->print_inverse("PMR446", 2u, 0u, true, true, 26u);
    A->print_tiny(APP_VERSION, 30u, 1u, true, true);
    if (g.sos)          A->print_inverse("SOS", 48u, 0u, true, true, 60u);
    else if (g.scan)    A->print_tiny("SCAN", 48u, 1u, true, true);
    if (g.monitor)      A->print_tiny("MON", 68u, 1u, true, true);
    A->draw_battery();

    s[0] = (char)(n >= 10u ? '1' : '0');
    s[1] = (char)('0' + (n >= 10u ? n - 10u : n));
    s[2] = '\0';
    A->print_string(s, 4u, 0u, 0u, 10u);
    A->draw_frequency(FREQ_CH1 + ch * FREQ_STEP, 33u, 0u);

    codeRow(2u, 'R', g.sos ? 0u : g.cfg.code[0][ch]);
    codeRow(3u, 'T', g.sos ? SOS_CODE : g.cfg.code[1][ch]);
    o = A->append_i32(s, g.level[ch]); *o = '\0';
    A->print_normal(s, 92u, 0u, 2u);
    A->asset_read((uint16_t)(POWER_NAMES + ((g.sos ? POWER_SOS : g.cfg.power) - 1u) * 6u), s, 6u);
    A->print_normal(s, 90u, 0u, 3u);
    if (g.field == F_RX)         invert(2u, 0u, 84u);
    else if (g.field == F_TX)    invert(3u, 0u, 84u);
    else if (g.field == F_POWER) invert(3u, 88u, 127u);

    A->print_bold(g.tx ? "TX" : g.denied ? "TX OFF" : g.audio && g.open ? "RX" :
                  g.open ? "CODE?" : g.scan ? "..." : "-", 2u, 0u, 4u);
    if (g.seenText[0]) A->print_normal(g.seenText, 58u, 0u, 4u);   /* last code received */

    /* one 8 px column per channel: a dot until measured, then the level above
     * the noise (4 dB per pixel), solid where a carrier was heard */
    for (unsigned c = 0; c < CH_COUNT; c++) {
        const bool measured = g.level[c] != NOT_MEASURED;
        int32_t h = measured ? (g.level[c] - g.floor) >> 2 : 0;
        if (h < 0) h = 0;
        if (h > 13) h = 13;
        const uint32_t bar = (0x3FFFu << (13 - h)) & 0x3FFFu;
        for (unsigned x = 0; x < 6u; x++) {
            uint32_t bits = (g.active >> c & 1u) || x == 0u || x == 5u ? bar
                                                                     : bar & (0u - bar);
            if (!measured && x != 2u) bits = 0u;
            if (c == ch) bits |= 0x8000u;
            A->fb[5][c * 8u + 1u + x] = (uint8_t)bits;
            A->fb[6][c * 8u + 1u + x] = (uint8_t)(bits >> 8);
        }
    }
    A->blit_status();
    A->blit_full();
}

/* ---- transmitter ---- */
/* The radio's TX lock at 446 MHz, then its battery limits. Locked to PMR 446,
 * tx_state stops at 434.5 MHz before it looks at the battery: do it here. */
static bool txAllowed(void)
{
    uint8_t lock;
    A->sys_storage_read(F_LOCK_ADDR, &lock, 1u);
    if (lock > 10u) lock = 0u;         /* as the firmware */
    if (!((F_LOCK_OK >> lock) & 1u)) return false;
    if (lock != F_LOCK_PMR) return A->tx_state() == 0u;
    const uint16_t v = *A->sys_battery_voltage;
    return v >= 630u && v <= 890u;     /* helper/battery.c, UV-K1 and UV-K5 V3 */
}

static void transmit(void)
{
    g.scan = false;
    if (g.measure || g.open) select();
    if (!txAllowed()) { g.denied = 150u; g.dirty = true; return; }
    setAudio(false);
    g.tx = true;
    draw();
    A->bk_write(REG_DTMF, 0u);         /* its decoder alters the TX audio */
    /* The transmitter set up at 434.5 MHz with PA_ENABLE off, then moved to
     * the channel with the PA bias at 0, as CW Keyer does. */
    A->tx_power(g.sos ? POWER_SOS : g.cfg.power);
    A->tx_prepare();
    const uint16_t bias = A->bk_read(REG_PA);
    A->bk_write(REG_PA, 0u);
    A->bk_write(REG_LINK, 0u);
    setFrequency();
    setSubtone(g.txCode);
    A->bk_write(REG_LINK, LINK_TX);
    A->delay_ms(10u);
    A->tx_carrier(true);
    A->delay_ms(5u);
    A->bk_write(REG_PA, bias);
    const uint32_t start = A->ticks_ms();
    unsigned released = 0u;
    while (released < 3u && A->ticks_ms() - start < TX_MAX_MS) {
        A->delay_ms(10u);
        released = A->get_key() == APP_KEY_PTT ? 0u : released + 1u;
    }
    A->bk_write(REG_PA, 0u);
    A->tx_end();
    g.tx = false;
    select();
}

/* ---- keys ---- */
static void setSos(bool on)
{
    static uint8_t back;
    if (on == g.sos) return;
    if (on) back = g.cfg.ch;
    g.sos = on;
    g.scan = false;
    g.field = F_CH;
    g.cfg.ch = on ? SOS_CH : back;
    select();
}

static void setChannel(uint8_t ch)
{
    g.sos = g.scan = false;
    g.cfg.ch = ch;
    select();
}

static void startScan(void)
{
    setSos(false);
    g.scan = true;
    g.hold = 0u;
    g.active = 0u;
    select();
}

/* Channels 1 to 16, then SCAN, in a ring. */
static void step(int8_t d)
{
    if (g.field == F_CH) {
        const uint8_t next = g.scan ? (d > 0 ? 0u : CH_COUNT - 1u)
                                    : (uint8_t)(g.cfg.ch + d);
        if (next < CH_COUNT) setChannel(next);
        else startScan();
    } else if (g.field == F_POWER) {
        const uint8_t p = (uint8_t)(g.cfg.power + d);
        if (p >= 1u && p <= g.limit) g.cfg.power = p;
        select();
    } else {
        uint8_t *const c = &g.cfg.code[g.field - F_RX][g.cfg.ch];
        int32_t n = *c + d;
        if (n < 0) n = CODE_COUNT - 1u;
        else if (n >= (int32_t)CODE_COUNT) n = 0;
        *c = (uint8_t)n;
        select();
    }
}

static void digitKey(uint8_t d)
{
    if (g.digitAge && g.digit == 1u && d <= 6u) d = (uint8_t)(d + 10u);
    g.digit = d;
    g.digitAge = 100u;
    if (d && g.field == F_CH) setChannel((uint8_t)(d - 1u));
}

static void onKey(uint8_t key, bool repeated)
{
    /* The Konami code, 2 / 8 / 4 / 6 for up / down / left / right and SIDE1
     * (A/B on the UV-K10 Pro) for B A: every power step until the app is left
     * (loadConfig refuses those above POWER_MAX). */
    static const uint8_t konami[] = {
        APP_KEY_2, APP_KEY_2, APP_KEY_8, APP_KEY_8,
        APP_KEY_4, APP_KEY_6, APP_KEY_4, APP_KEY_6, APP_KEY_SIDE1 };
    if (!repeated) {
        g.konami = key == konami[g.konami] ? (uint8_t)(g.konami + 1u) : key == APP_KEY_2;
        if (g.konami == sizeof konami) {
            g.konami = 0u;
            g.limit = g.cfg.power = POWER_SOS;
            return;                    /* this SIDE1 is not the monitor key */
        }
    }
    const int8_t d = A->nav_dir(key);
    if (d) { step(d); return; }
    if (repeated) return;
    if (key <= APP_KEY_9) { digitKey(key); return; }
    switch (key) {
        case APP_KEY_PTT:       transmit(); break;
        case APP_KEY_SIDE2:     setSos(!g.sos); break;
        case APP_KEY_SIDE1:     g.monitor = !g.monitor; break;
        case APP_KEY_MENU:
            g.scan = false;
            if (!g.sos) g.field = (uint8_t)((g.field + 1u) % F_COUNT);
            break;
        case APP_KEY_STAR:
            if (g.field == F_RX || g.field == F_TX) {   /* OFF, CTCSS, DCS N, DCS I */
                uint8_t *const c = &g.cfg.code[g.field - F_RX][g.cfg.ch];
                *c = *c == 0u ? 1u : *c < CODE_DCS_N ? CODE_DCS_N :
                     *c < CODE_DCS_I ? CODE_DCS_I : 0u;
                select();
            } else {
                if (g.scan) { g.scan = false; select(); }
                else startScan();
            }
            break;
        case APP_KEY_F: {              /* #: the code received, else the RX code, on RX and TX */
            const uint8_t code = g.seenText[0] ? g.seen : g.rxCode;
            if (code && !g.sos) {
                g.cfg.code[0][g.cfg.ch] = g.cfg.code[1][g.cfg.ch] = code;
                g.scan = false;
                select();
            }
            break;
        }
        case APP_KEY_EXIT:
            if (g.scan)       { g.scan = false; select(); }
            else if (g.sos)   setSos(false);
            else if (g.field) g.field = F_CH;
            else              g.running = false;
            break;
        default: break;
    }
}

static void pollKeys(void)
{
    const uint8_t key = A->get_key();
    if (g.digitAge) g.digitAge--;
    if (key == APP_KEY_SAVER || key == APP_KEY_WAKE) return;
    bool repeated = false;
    if (key == g.held) {
        if (key == APP_KEY_INVALID || --g.repeat) return;
        g.repeat = REPEAT_NEXT;
        repeated = true;
    } else {
        g.held = key;
        g.repeat = REPEAT_FIRST;
        if (key == APP_KEY_INVALID) return;
    }
    A->backlight_on();
    onKey(key, repeated);
    g.dirty = true;
    /* the emergency channel is not a setting */
    if (!g.sos) A->cfg_save((const uint8_t *)&g.cfg, sizeof g.cfg);
}

static void loadConfig(void)
{
    cfg_t *const c = &g.cfg;
    A->cfg_load((uint8_t *)c, sizeof *c);
    const bool ok = c->magic == CFG_MAGIC;
    c->magic = CFG_MAGIC;
    c->reserved = 0u;
    if (!ok || c->ch >= CH_COUNT) c->ch = 0u;
    if (!ok || c->power < 1u || c->power > POWER_MAX) c->power = POWER_MAX;
    for (unsigned i = 0; i < CH_COUNT; i++) {
        if (!ok || c->code[0][i] >= CODE_COUNT) c->code[0][i] = 0u;
        if (!ok || c->code[1][i] >= CODE_COUNT) c->code[1][i] = 0u;
        g.level[i] = NOT_MEASURED;
    }
    g.floor = NOT_MEASURED;
    g.limit = POWER_MAX;
}

__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *api)
{
    A = api;
    g.held = APP_KEY_INVALID;
    g.running = true;
    loadConfig();
    api->beam_prepare();
    select();
    unsigned tick = 0u;
    while (g.running) {
        pollKeys();
        if (!g.running) break;
        receive();
        if (g.scan) scanStep();
        if (g.denied && !--g.denied) g.dirty = true;
        /* a blit is heard as a flutter: refresh the level less often with audio */
        if (++tick >= (g.audio ? 100u : 25u)) {
            tick = 0u;
            if (!g.settle) { sampleLevel(); g.dirty = true; }
            api->battery_sample();
        }
        if (g.dirty) { g.dirty = false; draw(); }
        api->delay_ms(10u);
        api->backlight_update();
    }
    setAudio(false);
    api->led(false);
    api->set_af(APP_AF_MUTE);
}
