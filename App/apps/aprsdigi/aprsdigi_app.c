/* Copyright 2026 Armel F4HWN
 * Licensed under the Apache License, Version 2.0.
 */

/* APRS DIGI - WIDE1-1 / WIDE2-1 digipeater.
 *
 * Bell-202/HDLC reception is the firmware's resident APRS service.  This app
 * keeps only digipeater policy, duplicate suppression, the screen and one
 * small blocking AFSK transmitter.  A valid AX.25 UI frame is eligible when
 * WIDE1-1 is its first unused path address, or WIDE2-1 in extended mode.  The
 * hop is replaced by the radio's MyCall callsign with SSID 3 and the H bit.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "../app_api.h"
#include "../aprs_profile.h"
#include "aprsdigi_assets.h"

#define LOOP_MS        50u
#define BUSY_MAX       60u
#define REFRESH_SLOTS  20u

#define FRAME_MIN      18u
#define OWN_SSID       3u
#define DUPE_SLOTS     8u
#define DUPE_MS        30000u
#define HOLD_FREE_MIN  100u
#define HOLD_MAX_MS    3000u

#define CYC_PER_BIT    (48000000u / 1200u)
#define REG_51         0x51u
#define REG_70         0x70u
#define REG_71         0x71u
#define REG_0C         0x0Cu
#define F_MARK         12389u
#define F_SPACE        22714u
#define TONE_LEVEL     66u
#define TXDELAY_FLAGS  40u
#define TAIL_FLAGS     3u

enum { ST_WAIT = 0u, ST_HOLD, ST_TX, ST_DENIED, ST_NOCALL };

typedef struct {
    uint32_t hash, at;
} dupe_t;

/* Bytes, then halfwords, pointers and words keep Thumb offsets short. */
static struct {
    uint8_t own[7];
    char call[9];
    uint8_t prevKey, state, refresh, dupeNext;
    uint8_t mode, space, ones, busyFor;
    bool running;
    int16_t rssi;
    uint16_t pendingLen, holdMs, rx, digi, dupes, drops, seen;
    const app_api_t *A;
    uint8_t *pendingBuf;
    uint32_t pendingAt, freeAt, next, slot;
    dupe_t history[DUPE_SLOTS];
} g;

void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst; const uint8_t *s = src;
    while (n--) *d++ = *s++;
    return dst;
}

static void inc(uint16_t *value)
{
    if (*value < 9999u) (*value)++;
}

__attribute__((noinline))
static uint16_t crcByte(uint16_t crc, uint8_t value)
{
    crc ^= value;
    for (uint8_t i = 0u; i < 8u; i++)
        crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0x8408u)
                         : (uint16_t)(crc >> 1);
    return crc;
}

static bool callChar(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ';
}

/* End byte of the AX.25 address field; resident RX already checked FCS/UI. */
static uint16_t uiEnd(const uint8_t *frame, uint16_t length)
{
    if (length < FRAME_MIN) return 0u;
    const uint16_t end = (uint16_t)(length - 2u);
    uint16_t e = 13u;
    while (!(frame[e] & 1u) && e + 7u < end) e = (uint16_t)(e + 7u);
    if (!(frame[e] & 1u) || e + 2u >= end ||
        frame[e + 1u] != 0x03u || frame[e + 2u] != 0xF0u)
        return 0u;
    return e;
}

static bool sameCall(const uint8_t *a, const uint8_t *b)
{
    for (uint8_t i = 0u; i < 6u; i++)
        if (a[i] != b[i]) return false;
    return (a[6] & 0x1Eu) == (b[6] & 0x1Eu);
}

static bool isWide(const uint8_t *address)
{
    static const uint8_t wide[4] = {'W' << 1, 'I' << 1, 'D' << 1, 'E' << 1};
    for (uint8_t i = 0u; i < sizeof wide; i++)
        if (address[i] != wide[i]) return false;
    const uint8_t n = (uint8_t)(address[4] >> 1);
    return address[5] == (' ' << 1) && n >= '1' && n <= (uint8_t)('1' + g.mode) &&
           ((address[6] >> 1) & 15u) == 1u;
}

/* Destination, source, control/PID and info: path and FCS are ignored. */
static uint32_t logicalHash(const uint8_t *frame, uint16_t length, uint16_t e)
{
    uint32_t hash = 2166136261u;
    for (uint16_t i = 0u; i < 14u; i++) {
        hash ^= frame[i]; hash *= 16777619u;
    }
    for (uint16_t i = (uint16_t)(e + 1u); i < length - 2u; i++) {
        hash ^= frame[i]; hash *= 16777619u;
    }
    return hash ? hash : 1u;
}

static dupe_t *duplicate(uint32_t hash, uint32_t now)
{
    for (uint8_t i = 0u; i < DUPE_SLOTS; i++)
        if (g.history[i].hash == hash && now - g.history[i].at < DUPE_MS)
            return &g.history[i];
    return NULL;
}

static void remember(uint32_t hash, uint32_t now)
{
    g.history[g.dupeNext].hash = hash;
    g.history[g.dupeNext].at = now;
    if (++g.dupeNext >= DUPE_SLOTS) g.dupeNext = 0u;
}

/* Queue an eligible resident frame after replacing its first unused WIDE hop. */
static void accept(const app_aprs_frame_t *record)
{
    const uint8_t *frame = record->buf;
    const uint16_t length = record->len;
    if (length < FRAME_MIN || length > APP_APRS_FRAME_MAX) return;
    const uint16_t e = uiEnd(frame, length);
    if (!e) return;

    const uint32_t now = g.A->ticks_ms();
    const uint32_t hash = logicalHash(frame, length, e);
    inc(&g.rx);
    g.rssi = record->rssi;

    uint16_t target = 0u;
    bool ownUsed = false;
    for (uint16_t p = 20u; p <= e; p = (uint16_t)(p + 7u)) {
        const uint8_t *address = frame + p - 6u;
        if ((address[6] & 0x80u) && sameCall(address, g.own)) ownUsed = true;
        if (!(address[6] & 0x80u) && !target) target = (uint16_t)(p - 6u);
    }
    const bool eligible = target && isWide(frame + target) && !ownUsed;
    dupe_t *const previous = duplicate(hash, now);
    if (previous) {
        /* A path-changing repeat of our queued packet proves that another
         * digipeater sent it.  Another original WIDE packet does not. */
        if (g.state == ST_HOLD && previous->at == g.pendingAt && !eligible) {
            g.freeAt = 0u;
            g.state = ST_WAIT;
        }
        inc(&g.dupes);
        g.refresh = REFRESH_SLOTS;
        return;
    }
    if (!eligible) {
        inc(&g.drops);
        g.refresh = REFRESH_SLOTS;
        return;
    }
    if (g.state == ST_HOLD) {
        inc(&g.drops);
        g.refresh = REFRESH_SLOTS;
        return;
    }

    remember(hash, now);
    memcpy(g.pendingBuf, frame, length);
    memcpy(g.pendingBuf + target, g.own, 6u);
    g.pendingBuf[target + 6u] =
        (uint8_t)((frame[target + 6u] & 1u) | 0xE0u | (OWN_SSID << 1));
    uint16_t crc = 0xFFFFu;
    for (uint16_t i = 0u; i < length - 2u; i++)
        crc = crcByte(crc, g.pendingBuf[i]);
    crc ^= 0xFFFFu;
    g.pendingBuf[length - 2u] = (uint8_t)crc;
    g.pendingBuf[length - 1u] = (uint8_t)(crc >> 8);
    g.pendingLen = length;
    g.pendingAt = now;
    g.holdMs = (uint16_t)(HOLD_FREE_MIN + (g.A->rand32() & 127u));
    g.freeAt = 0u;
    g.state = ST_HOLD;
    g.refresh = REFRESH_SLOTS;
}

/* Process every frame completed since the previous idle slot, oldest first. */
static void receive(app_aprs_frame_t *frame, uint16_t latest)
{
    const int32_t logged = g.A->aprs_ctl(APP_APRS_COUNT, 0u, NULL);
    if (logged <= 0) { g.seen = latest; return; }
    const uint16_t count = (uint16_t)logged;
    uint16_t pending = (uint16_t)(latest - g.seen);
    if (pending > count) {
        uint16_t lost = (uint16_t)(pending - count);
        while (lost--) inc(&g.drops);
        pending = count;
    }
    while (pending) {
        const uint16_t back = (uint16_t)(pending - 1u);
        if (g.A->aprs_ctl(APP_APRS_READ, back, frame) >= (int32_t)FRAME_MIN)
            accept(frame);
        pending--;
    }
    g.seen = latest;
}

static uint32_t clockCycles(void)
{
    return g.A->cycles_48mhz();
}

static void setTone(void)
{
    g.A->bk_write(REG_71, (uint16_t)(g.space ? F_SPACE : F_MARK));
    g.A->bk_write(REG_70, (uint16_t)(0x8000u | (TONE_LEVEL << 8)));
}

static void sendBit(uint8_t bit)
{
    while ((int32_t)(clockCycles() - g.next) < 0) {}
    if (!bit) { g.space ^= 1u; setTone(); }
    g.next += CYC_PER_BIT;
}

__attribute__((noinline))
static void sendByte(uint8_t value, bool stuff)
{
    for (uint8_t i = 0u; i < 8u; i++) {
        const uint8_t bit = value & 1u;
        value >>= 1;
        sendBit(bit);
        if (stuff) {
            if (!bit) g.ones = 0u;
            else if (++g.ones == 5u) { sendBit(0u); g.ones = 0u; }
        }
    }
}

static void send(void)
{
    const app_api_t *const A = g.A;
    if (A->tx_state() || A->aprs_ctl(APP_APRS_RX_STOP, 0u, NULL) < 0) {
        g.state = ST_DENIED;
        inc(&g.drops);
        g.refresh = REFRESH_SLOTS;
        return;
    }

    g.state = ST_TX;
    A->tx_set_params();
    A->bk_write(REG_51, 0u);
    A->tx_tone(1200u);
    g.space = 0u; g.ones = 0u; setTone();
    g.next = clockCycles() + CYC_PER_BIT;
    for (uint8_t i = 0u; i < TXDELAY_FLAGS; i++) sendByte(0x7Eu, false);
    for (uint16_t i = 0u; i < g.pendingLen; i++) sendByte(g.pendingBuf[i], true);
    for (uint8_t i = 0u; i < TAIL_FLAGS; i++) sendByte(0x7Eu, false);
    while ((int32_t)(clockCycles() - g.next) < 0) {}
    A->tx_mute(true);
    A->tx_end();

    /* Restore the discriminator, then restart a clean resident decoder. */
    A->set_af(APP_AF_FM);
    A->delay_ms(50u);
    const int32_t latest = A->aprs_ctl(APP_APRS_POLL,
                                       APP_APRS_POLL_RESET_RX |
                                       APP_APRS_POLL_PRESERVE_UNREAD, NULL);
    if (latest >= 0) g.seen = (uint16_t)latest;
    g.freeAt = 0u;
    g.state = ST_WAIT;
    g.refresh = REFRESH_SLOTS;
    inc(&g.digi);
}

__attribute__((noinline))
static char *puti(char *out, int32_t value)
{
    return g.A->append_i32(out, value);
}

static char *text(uint16_t offset, char *out)
{
    g.A->asset_read(offset, out, TEXT_MAX);
    return out;
}

static void field(uint8_t x, uint8_t line, uint16_t label,
                  uint16_t value, char *out)
{
    char *end = text(label, out);
    while (*end) end++;
    char *const number = end;
    end = puti(end, value); *end = '\0';
    g.A->print_normal(out, x, 0u, line);
    g.A->print_bold(number, (uint8_t)(x + (uint8_t)(number - out) * 7u),
                    0u, line);
}

static void draw(void)
{
    const app_api_t *const A = g.A;
    char out[TEXT_MAX + 5u];
    static const uint8_t states[] = {T_WAIT, T_HOLD, T_TX, T_DENIED, T_NOCALL};
    A->display_clear(); A->status_clear();
    A->print_inverse(text(T_TITLE, out), 2u, 0u, true, true,
                     (uint8_t)(2u + T_TITLE_CHARS * 4u));
    text(states[g.state], out);
    uint8_t n = 0u; while (out[n]) n++;
    A->print_inverse(out, 43u, 0u, true, true, (uint8_t)(43u + n * 4u));
    if (g.state != ST_NOCALL) {
        out[0] = 'W'; out[1] = '1'; n = 2u;
        if (g.mode) out[n++] = '2';
        out[n] = '\0';
        A->print_inverse(out, 70u, 0u, true, true, (uint8_t)(70u + n * 4u));
    }
    A->draw_battery();
    A->print_bold(g.call, 0u, 0u, 0u);
    field(0u, 1u, T_RX, g.rx, out);
    field(65u, 1u, T_DIGI, g.digi, out);
    field(0u, 2u, T_DUPE, g.dupes, out);
    field(65u, 2u, T_DROP, g.drops, out);
    uint8_t *const buffer = A->fb[0];
    for (uint8_t x = 0u; x < 128u; x = (uint8_t)(x + 2u)) {
        buffer[384u + x] |= 0x80u;
        buffer[385u + x] &= 0x7Fu;
    }
    A->draw_frequency(A->rx_freq(), 0u, 4u);
    if (g.rx) {
        char *end = puti(out, g.rssi);
        A->asset_read(T_DBM, end, T_DBM_LEN);
        A->print_tiny(out, 0u, 49u, false, true);
    }
    A->blit_status(); A->blit_full();
}

static void house(void)
{
    const app_api_t *const A = g.A;
    const uint8_t key = A->get_key();
    if (key != APP_KEY_INVALID && key != g.prevKey) {
        A->backlight_on();
        if (key == APP_KEY_EXIT) g.running = false;
        else if (key == APP_KEY_1) {
            g.mode ^= 1u;
            g.refresh = REFRESH_SLOTS;
        }
    }
    g.prevKey = key;
    if (!g.running) return;

    const uint32_t now = A->ticks_ms();
    if (g.state == ST_HOLD) {
        if (now - g.pendingAt >= HOLD_MAX_MS) {
            g.freeAt = 0u; g.state = ST_WAIT; inc(&g.drops);
            g.refresh = REFRESH_SLOTS;
        } else if (!(A->bk_read(REG_0C) & 2u)) {
            if (!g.freeAt) g.freeAt = now;
            else if (now - g.freeAt >= g.holdMs) send();
        } else g.freeAt = 0u;
    }

    A->battery_sample();
    if (++g.refresh >= REFRESH_SLOTS) { g.refresh = 0u; draw(); }
    A->backlight_update();
}

static void listen(app_aprs_frame_t *frame)
{
    const app_api_t *const A = g.A;
    g.slot = A->ticks_ms();
    while (g.running) {
        const int32_t polled = A->aprs_ctl(APP_APRS_POLL,
                                           APP_APRS_POLL_PRESERVE_UNREAD, NULL);
        const bool busy = A->aprs_ctl(APP_APRS_BUSY, 0u, NULL) > 0;
        if (polled >= 0 && !busy && (uint16_t)polled != g.seen)
            receive(frame, (uint16_t)polled);

        if (A->ticks_ms() - g.slot >= LOOP_MS) {
            g.slot = A->ticks_ms();
            if (busy && ++g.busyFor < BUSY_MAX) {
                A->backlight_update();
            } else {
                g.busyFor = 0u;
                house();
            }
        }
        A->delay_ms(10u);
    }
}

/* The radio's MyCall callsign, as the APRS app's digipeater uses it. */
static bool makeOwn(const app_api_t *A)
{
    char raw[APP_MY_CALL_MAX + 1u];
    uint8_t n = 0u;
    A->my_call(raw, sizeof raw);
    while (raw[n]) {
        if (n >= APRS_CALL_MAX || !callChar((uint8_t)raw[n]) || raw[n] == ' ') return false;
        g.call[n] = raw[n]; g.own[n] = (uint8_t)(raw[n] << 1); n++;
    }
    if (!n) return false;
    const uint8_t length = n;
    while (n < 6u) g.own[n++] = (uint8_t)(' ' << 1);
    g.own[6] = (uint8_t)(0x60u | (OWN_SSID << 1));
    g.call[length] = '-'; g.call[length + 1u] = '3'; g.call[length + 2u] = '\0';
    return true;
}

__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *api)
{
    if (api->api_size < offsetof(app_api_t, aprs_ctl) + sizeof api->aprs_ctl ||
        !api->aprs_ctl)
        return;

    app_aprs_frame_t frame;
    uint8_t pending[APP_APRS_FRAME_MAX];
    g.A = api;
    g.pendingBuf = pending;
    g.prevKey = APP_KEY_INVALID;
    api->backlight_on();
    g.running = true;
    if (!makeOwn(api)) {
        g.state = ST_NOCALL; draw();
        while (g.running) {
            const uint8_t key = api->get_key();
            if (key == APP_KEY_EXIT && key != g.prevKey) g.running = false;
            g.prevKey = key;
            api->delay_ms(50u);
            api->backlight_update();
        }
        return;
    }

    api->set_af(APP_AF_FM);
    api->delay_ms(50u);
    const int32_t baseline = api->aprs_ctl(APP_APRS_POLL,
                                           APP_APRS_POLL_PRESERVE_UNREAD, NULL);
    if (baseline < 0) return;
    g.seen = (uint16_t)baseline;       /* repeat only frames heard after launch */
    g.state = ST_WAIT;
    draw();
    listen(&frame);
    api->set_af(APP_AF_MUTE);
    api->audio_path(false);
}
