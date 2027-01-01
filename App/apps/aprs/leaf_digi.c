/* APRS DIGI page: a WIDE1-1 fill-in digipeater (W1), or WIDE1-1 and WIDE2-1
 * (W12), on the firmware's resident receiver. A valid AX.25 UI frame is
 * eligible when the mode's WIDE hop is its first unused path address; that
 * hop becomes the radio's MyCall callsign with SSID 3 and the H bit (no
 * MyCall usable in AX.25: Set MyCall, and nothing is relayed). One frame waits
 * at a time, in digi.frame: the page asks the root to send it
 * (APRS_ACT_DIGI_SEND), which leaves the page, sends it with the transport
 * bank's modem and resumes the page. */
#include "aprs_app.h"
#include "aprs_assets.h"

#define LOOP_MS        50u
#define BUSY_MAX       60u
#define REFRESH_SLOTS  20u
#define FRAME_MIN      18u
#define OWN_SSID       3u
#define DUPE_MS        30000u
#define HOLD_FREE_MIN  100u
#define HOLD_MAX_MS    3000u
#define REG_0C         0x0Cu       /* BK4819: bit 1 set while squelch is open */
#define TITLE_END      (2u + 9u * 4u)  /* "APRS DIGI" */

enum { ST_WAIT = 0u, ST_HOLD, ST_TX, ST_DENIED, ST_NOCALL };

#define DIGI (&aprs.w->page.digi)

static void add(uint16_t *value, uint16_t count)
{
    const uint32_t sum = (uint32_t)*value + count;
    *value = sum > 9999u ? 9999u : (uint16_t)sum;
}

static void inc(uint16_t *value)
{
    add(value, 1u);
}

__attribute__((noinline))
static uint16_t crc_byte(uint16_t crc, uint8_t value)
{
    crc ^= value;
    for (uint8_t i = 0u; i < 8u; i++)
        crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0x8408u)
                         : (uint16_t)(crc >> 1);
    return crc;
}

/* End byte of the AX.25 address field; resident RX already checked FCS/UI. */
static uint16_t ui_end(const uint8_t *frame, uint16_t length)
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

static bool same_call(const uint8_t *a, const uint8_t *b)
{
    for (uint8_t i = 0u; i < 6u; i++)
        if (a[i] != b[i]) return false;
    return (a[6] & 0x1Eu) == (b[6] & 0x1Eu);
}

static bool is_wide(const uint8_t *address, uint8_t mode)
{
    static const uint8_t wide[4] = {'W' << 1, 'I' << 1, 'D' << 1, 'E' << 1};
    for (uint8_t i = 0u; i < sizeof wide; i++)
        if (address[i] != wide[i]) return false;
    const uint8_t n = (uint8_t)(address[4] >> 1);
    return address[5] == (' ' << 1) && n >= '1' && n <= (uint8_t)('1' + mode) &&
           ((address[6] >> 1) & 15u) == 1u;
}

/* Destination, source, control/PID and info: path and FCS are ignored. */
static uint32_t logical_hash(const uint8_t *frame, uint16_t length, uint16_t e)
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

/* Index of the same logical packet heard less than DUPE_MS ago, or DUPES. */
static uint8_t duplicate(const aprs_digi_t *d, uint32_t hash, uint32_t now)
{
    uint8_t i = 0u;
    while (i < APRS_DIGI_DUPES &&
           (d->hash[i] != hash || now - d->heard[i] >= DUPE_MS))
        i++;
    return i;
}

/* Queue an eligible resident frame after replacing its first unused WIDE hop. */
static void accept(aprs_digi_t *d, const app_aprs_frame_t *record)
{
    const uint8_t *frame = record->buf;
    const uint16_t length = record->len;
    if (length > APP_APRS_FRAME_MAX) return;
    const uint16_t e = ui_end(frame, length);
    if (!e) return;

    const uint32_t now = aprs.A->ticks_ms();
    const uint32_t hash = logical_hash(frame, length, e);
    inc(&d->rx);
    d->rssi = record->rssi;
    d->refresh = REFRESH_SLOTS;

    uint16_t target = 0u;
    bool own_used = false;
    for (uint16_t p = 20u; p <= e; p = (uint16_t)(p + 7u)) {
        const uint8_t *address = frame + p - 6u;
        if ((address[6] & 0x80u) && same_call(address, d->own)) own_used = true;
        if (!(address[6] & 0x80u) && !target) target = (uint16_t)(p - 6u);
    }
    const bool eligible = target && is_wide(frame + target, d->mode) && !own_used;
    const uint8_t previous = duplicate(d, hash, now);
    if (previous < APRS_DIGI_DUPES) {
        /* A path-changing repeat of our queued packet proves that another
         * digipeater sent it.  Another original WIDE packet does not. */
        if (d->state == ST_HOLD && d->heard[previous] == d->pending_at && !eligible) {
            d->free_at = 0u;
            d->state = ST_WAIT;
        }
        inc(&d->dupes);
        return;
    }
    /* One frame waits at a time; a longer one than digi.frame is dropped. */
    if (!eligible || d->state == ST_HOLD || length > APRS_DIGI_FRAME_MAX) {
        inc(&d->drops);
        return;
    }

    d->hash[d->dupe_next] = hash;
    d->heard[d->dupe_next] = now;
    d->dupe_next = (uint8_t)((d->dupe_next + 1u) & (APRS_DIGI_DUPES - 1u));
    memcpy(d->frame, frame, length);
    memcpy(d->frame + target, d->own, 6u);
    d->frame[target + 6u] =
        (uint8_t)((frame[target + 6u] & 1u) | 0xE0u | (OWN_SSID << 1));
    uint16_t crc = 0xFFFFu;
    for (uint16_t i = 0u; i < length - 2u; i++)
        crc = crc_byte(crc, d->frame[i]);
    crc ^= 0xFFFFu;
    d->frame[length - 2u] = (uint8_t)crc;
    d->frame[length - 1u] = (uint8_t)(crc >> 8);
    aprs.tx_len = (uint8_t)length;
    d->pending_at = now;
    d->hold_ms = (uint16_t)(HOLD_FREE_MIN + (aprs.A->rand32() & 127u));
    d->free_at = 0u;
    d->state = ST_HOLD;
}

/* Every frame completed since the last call, oldest first. The frame buffer
 * takes stack only here, never under the resident demodulator's poll. */
__attribute__((noinline))
static void receive(aprs_digi_t *d, uint16_t latest)
{
    app_aprs_frame_t frame;
    const int32_t logged = aprs.A->aprs_ctl(APP_APRS_COUNT, 0u, NULL);
    uint16_t pending = (uint16_t)(latest - d->seen);
    d->seen = latest;
    if (logged <= 0) return;
    if (pending > (uint16_t)logged) {
        add(&d->drops, (uint16_t)(pending - (uint16_t)logged));
        pending = (uint16_t)logged;
    }
    while (pending--)
        if (aprs.A->aprs_ctl(APP_APRS_READ, pending, &frame) >= (int32_t)FRAME_MIN)
            accept(d, &frame);
}

static void field(uint8_t x, uint8_t line, const char *label, uint16_t value)
{
    const app_api_t *const A = aprs.A;
    char *const number = aprs_put(aprs.text, label);
    *aprs_puti(number, value) = '\0';
    A->print_normal(aprs.text, x, 0u, line);
    A->print_bold(number, (uint8_t)(x + (uint8_t)(number - aprs.text) * 7u),
                  0u, line);
}

static void draw(const aprs_digi_t *d)
{
    static const uint8_t states[] = {
        DIGI_T_WAIT, DIGI_T_HOLD, DIGI_T_TX, DIGI_T_DENIED, DIGI_T_NOCALL
    };
    char ui[DIGI_UI_LEN] __attribute__((aligned(4)));
    const app_api_t *const A = aprs.A;
    aprs_page_begin(ui, DIGI_UI, sizeof ui, TITLE_END);

    const char *state = ui + states[d->state];
    uint8_t n = 0u;
    while (state[n]) n++;
    A->print_inverse(state, 43u, 0u, true, true, (uint8_t)(43u + n * 4u));
    if (d->state != ST_NOCALL) {
        char *out = aprs.text;
        *out++ = 'W'; *out++ = '1';
        if (d->mode) *out++ = '2';
        *out = '\0';
        A->print_inverse(aprs.text, 70u, 0u, true, true,
                         (uint8_t)(70u + (uint8_t)(out - aprs.text) * 4u));
    }
    A->print_bold(d->call, 0u, 0u, 0u);
    field(0u, 1u, ui + DIGI_T_RX, d->rx);
    field(65u, 1u, ui + DIGI_T_DIGI, d->digi);
    field(0u, 2u, ui + DIGI_T_DUPE, d->dupes);
    field(65u, 2u, ui + DIGI_T_DROP, d->drops);
    for (uint8_t x = 0u; x < 128u; x++)
        A->fb[3][x] = (uint8_t)((A->fb[3][x] & 0x7Fu) | ((~x & 1u) << 7));
    A->draw_frequency(A->rx_freq(), 0u, 4u);
    if (d->rx) {
        char *out = aprs_puti(aprs.text, d->rssi);
        out = aprs_put(out, ui + DIGI_T_DBM);
        *out = '\0';
        A->print_tiny(aprs.text, 0u, 49u, false, true);
    }
    A->blit_status(); A->blit_full();
}

/* The radio's MyCall callsign. The profile SSID is ignored: the digipeater
 * is always -3. */
static bool make_own(aprs_digi_t *d)
{
    char raw[APP_MY_CALL_MAX + 1u];
    uint8_t n = 0u;
    aprs.A->my_call(raw, sizeof raw);
    while (raw[n]) {
        const char c = raw[n];
        if (n >= APRS_CALL_MAX || !((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            return false;
        d->call[n] = c;
        d->own[n] = (uint8_t)(c << 1);
        n++;
    }
    if (!n) return false;
    d->call[n] = '-'; d->call[n + 1u] = '3'; d->call[n + 2u] = '\0';
    while (n < 6u) d->own[n++] = (uint8_t)(' ' << 1);
    d->own[6] = (uint8_t)(0x60u | (OWN_SSID << 1));
    return true;
}

/* Stage transitions while the radio is still on. A restored session already
 * has the right bits and needs no new journal entry. */
static void save_mode(bool active)
{
    aprs_store_t *const store = &aprs.w->store;
    const uint8_t view = aprs.tx_view | (active ? APRS_CFG_DIGI_ACTIVE : 0u) |
                         (DIGI->mode ? APRS_CFG_DIGI_W12 : 0u);
    if (store->config[0] != APRS_TX_CFG_MAGIC || store->config[APRS_TX_CFG_VIEW] == view)
        return;
    store->config[APRS_TX_CFG_VIEW] = view;
    aprs.A->cfg_save((uint8_t *)store, sizeof *store);
}

static void leave(void)
{
    aprs_rx_leave();
    /* A repeat temporarily swaps this page out for the modem. */
    if (DIGI->state != ST_TX) save_mode(false);
}

static void enter(uint8_t held, bool resume)
{
    aprs_digi_t *const d = DIGI;
    const app_api_t *const A = aprs.A;
    uint8_t flags = APP_APRS_POLL_PRESERVE_UNREAD;
    if (resume) {
        /* Back from transmit(), whose leave() stopped RX. The modem counted
         * the frame as a beacon of APRS TX: it is a repeat. */
        if (aprs.tx_result == APRS_TX_RESULT_SENT) {
            inc(&d->digi);
            aprs.tx_sent--;
            d->state = ST_WAIT;
        } else {
            inc(&d->drops);
            d->state = ST_DENIED;
        }
        aprs.tx_result = APRS_TX_RESULT_NONE;
        flags |= APP_APRS_POLL_RESET_RX;
    } else {
        memset(d, 0, sizeof *d);
        d->mode = (aprs.w->store.config[APRS_TX_CFG_VIEW] & APRS_CFG_DIGI_W12) != 0u;
        d->state = make_own(d) ? ST_WAIT : ST_NOCALL;
        save_mode(true);
    }
    d->previous = held;
    d->free_at = 0u;
    d->refresh = REFRESH_SLOTS;
    A->backlight_on();
    if (d->state == ST_NOCALL) return;

    /* A clean decoder once the discriminator has settled; only frames heard
     * from now on are repeated. Unread frames stay unread for APRS RX. */
    A->set_af(APP_AF_FM);
    A->delay_ms(50u);
    const int32_t latest = A->aprs_ctl(APP_APRS_POLL, flags, NULL);
    if (latest >= 0) d->seen = (uint16_t)latest;
}

static uint8_t step(uint8_t key)
{
    aprs_digi_t *const d = DIGI;
    const app_api_t *const A = aprs.A;
    bool busy = false;
    if (d->state != ST_NOCALL) {
        const int32_t polled = A->aprs_ctl(APP_APRS_POLL,
                                           APP_APRS_POLL_PRESERVE_UNREAD, NULL);
        busy = A->aprs_ctl(APP_APRS_BUSY, 0u, NULL) > 0;
        if (polled >= 0 && !busy && (uint16_t)polled != d->seen)
            receive(d, (uint16_t)polled);
    }
    if (A->ticks_ms() - d->slot < LOOP_MS) return APRS_ACT_NONE;
    d->slot = A->ticks_ms();
    /* Keep a frame's sample-ring margin for the demodulator, as APRS RX. */
    if (busy && ++d->busy_for < BUSY_MAX) {
        A->backlight_update();
        return APRS_ACT_NONE;
    }
    d->busy_for = 0u;

    /* V/M and EXIT back to the opening screen are the root's. */
    if (key != APP_KEY_INVALID && key != d->previous) {
        A->backlight_on();
        if (key == APP_KEY_EXIT) return APRS_ACT_EXIT;
        if (key == APP_KEY_1 && d->state != ST_NOCALL) {
            d->mode ^= 1u;
            save_mode(true);
            d->refresh = REFRESH_SLOTS;
        }
    }
    d->previous = key;

    const uint32_t now = A->ticks_ms();
    if (d->state == ST_HOLD) {
        if (now - d->pending_at >= HOLD_MAX_MS) {
            d->free_at = 0u;
            d->state = ST_WAIT;
            inc(&d->drops);
            d->refresh = REFRESH_SLOTS;
        } else if (!(A->bk_read(REG_0C) & 2u)) {
            if (!d->free_at) d->free_at = now;
            else if (now - d->free_at >= d->hold_ms) {
                d->state = ST_TX;
                draw(d);
                return APRS_ACT_DIGI_SEND;
            }
        } else {
            d->free_at = 0u;
        }
    }

    A->battery_sample();
    if (++d->refresh >= REFRESH_SLOTS) { d->refresh = 0u; draw(d); }
    A->backlight_update();
    return APRS_ACT_NONE;
}

const aprs_leaf_ops_t aprs_digi_ops APRS_LEAF_OPS = {
    .enter = enter, .step = step, .leave = leave, .service = NULL
};
