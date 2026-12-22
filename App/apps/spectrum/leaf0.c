/* CURVE leaf: steady-state spectrum renderer. */
#include "spectrum_app.h"

#define SKIP 0xFFu
#define PEAK_DELAY 15u

static void pixel(spectrum_state_t *s, uint8_t x, uint8_t y)
{
    uint8_t *const p = &s->A->fb[y >> 3][x];
    *p |= (uint8_t)(1u << (y & 7u));
}

static uint8_t isqrt16(uint16_t n)
{
    if (!n) return 0u;
    uint16_t x = n, y = (uint16_t)((x + 1u) >> 1);
    while (y < x) { x = y; y = (uint16_t)((x + n / x) >> 1); }
    return (uint8_t)x;
}

static uint8_t rssi_y(spectrum_state_t *s, uint16_t rssi)
{
    const int32_t lo = s->settings.db_min * 2;
    const int32_t hi = s->settings.db_max * 2;
    const int32_t range = hi - lo;
    const int32_t db = sp_clamp(sp_rssi_dbm(rssi) * 2, lo, hi);
    if (range <= 0) return SP_DRAW_BOTTOM;
    const uint8_t linear = (uint8_t)(((db - lo) * (SP_DRAW_BOTTOM - SP_DRAW_TOP) + range / 2) / range);
    const uint8_t compressed = isqrt16((uint16_t)linear * (SP_DRAW_BOTTOM - SP_DRAW_TOP));
    return (uint8_t)(SP_DRAW_BOTTOM - ((uint16_t)linear + compressed) / 2u);
}

static uint16_t sample(spectrum_state_t *s, uint8_t bars, uint16_t pos)
{
    uint8_t i = (uint8_t)(pos >> 8), frac = (uint8_t)pos;
    if (i >= bars - 1u) { i = (uint8_t)(bars - 1u); frac = 0u; }
    const uint16_t a = s->rssi_history[i];
    const uint16_t b = s->rssi_history[i + 1u < bars ? i + 1u : i];
    const bool bad_a = !a || a == SP_RSSI_INVALID;
    const bool bad_b = !b || b == SP_RSSI_INVALID;
    if (bad_a && bad_b) return SP_RSSI_INVALID;
    if (bad_a) return b;
    if (bad_b) return a;
    return (uint16_t)(((uint32_t)a * (256u - frac) + (uint32_t)b * frac) >> 8);
}

static void build_top(spectrum_state_t *s, uint8_t top[SP_WIDTH])
{
    uint16_t count = sp_steps();
    const uint8_t bars = count > SP_WIDTH ? SP_WIDTH : (uint8_t)count;
    if (!bars) { sp_memset(top, SKIP, SP_WIDTH); return; }
    if (bars == 1u) {
        const uint8_t y = (!s->rssi_history[0] || s->rssi_history[0] == SP_RSSI_INVALID)
            ? SKIP : rssi_y(s, s->rssi_history[0]);
        sp_memset(top, y, SP_WIDTH); return;
    }
    const uint16_t step = (uint16_t)(((uint16_t)(bars - 1u) << 8) / 127u);
    for (uint8_t x = 0; x < SP_WIDTH; x++) {
        const uint16_t r = sample(s, bars, (uint16_t)x * step);
        top[x] = r == SP_RSSI_INVALID ? SKIP : rssi_y(s, r);
    }
    if (!s->settings.manual) {
        uint8_t prev = top[0];
        for (uint8_t x = 1u; x < 127u; x++) {
            const uint8_t cur = top[x], next = top[x + 1u];
            if (cur == SKIP) { prev = cur; continue; }
            uint16_t sum = cur; uint8_t n = 1u;
            if (prev != SKIP) { sum += prev; n++; }
            if (next != SKIP) { sum += next; n++; }
            prev = cur; top[x] = (uint8_t)((sum + n / 2u) / n);
        }
    }
}

static void crest(const uint8_t *a, uint8_t x, uint8_t *top, uint8_t *bottom)
{
    const uint8_t y = a[x]; *top = y; *bottom = y;
    if (x && a[x - 1u] != SKIP) {
        const uint8_t m = (uint8_t)((y + a[x - 1u] + 1u) >> 1);
        if (m < *top) *top = m;
        if (m > *bottom) *bottom = m;
    }
    if (x < 127u && a[x + 1u] != SKIP) {
        const uint8_t m = (uint8_t)((y + a[x + 1u] + 1u) >> 1);
        if (m < *top) *top = m;
        if (m > *bottom) *bottom = m;
    }
}

static void curve(spectrum_state_t *s, const uint8_t top[SP_WIDTH])
{
    for (uint8_t x = 0; x < SP_WIDTH; x++) {
        const uint8_t y = top[x];
        if (y == SKIP) { s->peak_y[x] = SP_PEAK_NONE; continue; }
        if (s->peak_y[x] == SP_PEAK_NONE || y <= s->peak_y[x]) {
            s->peak_y[x] = y; s->peak_age[x >> 1] = 0u;
        } else if (s->peak_age[x >> 1] < PEAK_DELAY) {
            if (!(x & 1u)) s->peak_age[x >> 1]++;
        } else {
            const uint8_t p = (uint8_t)(s->peak_y[x] + 2u);
            s->peak_y[x] = p <= SP_DRAW_BOTTOM ? p : SP_PEAK_NONE;
        }
    }
    for (uint8_t x = 0; x < SP_WIDTH; x++) {
        if (top[x] != SKIP) {
            uint8_t a, b; crest(top, x, &a, &b);
            for (uint8_t y = a; y <= b; y++) pixel(s, x, y);
            for (uint8_t y = (uint8_t)(b + 1u); y <= SP_DRAW_BOTTOM; y++)
                if (!((x + y) & 1u)) pixel(s, x, y);
        }
        if (s->peak_y[x] != SP_PEAK_NONE) {
            uint8_t a, b; crest(s->peak_y, x, &a, &b);
            for (uint8_t y = a; y <= b; y++)
                if (!((x + y) & 1u)) pixel(s, x, y);
        }
    }
}

static void ticks(spectrum_state_t *s)
{
    const uint32_t start = sp_start(), span = sp_end() - start;
    const uint32_t near = span / SP_WIDTH;
    const uint8_t stride = (uint8_t)(1u << s->settings.step_count);
    for (uint8_t x = 0; x < SP_WIDTH; x = (uint8_t)(x + stride)) {
        const uint32_t f = start + span * x / SP_WIDTH;
        uint8_t v = 1u;
        if (f % 10000u < near) v |= 2u;
        if (f % 50000u < near) v |= 4u;
        if (f % 100000u < near) v |= 0x18u;
        s->A->fb[5][x] |= v;
    }
    if (sp_center_mode()) {
        for (uint8_t x = 62u; x <= 66u; x++) s->A->fb[5][x] = 0x80u;
        s->A->fb[5][64] = 0xFFu;
    } else {
        for (uint8_t x = 1u; x <= 3u; x++) s->A->fb[5][x] = 0x80u;
        for (uint8_t x = 124u; x <= 126u; x++) s->A->fb[5][x] = 0x80u;
        s->A->fb[5][0] = s->A->fb[5][127] = 0xFFu;
    }
}

static bool occupied(spectrum_state_t *s, const uint8_t top[SP_WIDTH],
                     uint8_t x, uint8_t y)
{
    const uint8_t first = x ? (uint8_t)(x - 1u) : x;
    const uint8_t last = x < 127u ? (uint8_t)(x + 1u) : x;
    for (uint8_t n = first; n <= last; n++) {
        if (top[n] != SKIP && top[n] <= y + 1u) return true;
        if (s->peak_y[n] != SP_PEAK_NONE && s->peak_y[n] <= y + 1u) return true;
    }
    return false;
}

static void trigger(spectrum_state_t *s, const uint8_t top[SP_WIDTH])
{
    if (s->settings.trigger == SP_RSSI_INVALID || s->monitor) return;
    const uint8_t y = rssi_y(s, s->settings.trigger);
    const uint16_t major = sp_step() / 100u;
    const uint8_t step_w = (uint8_t)((major >= 100u ? 7u : major >= 10u ? 6u : 5u) * 4u);
    const uint8_t bw_w = s->settings.listen_bw ? 20u : 12u;
    for (uint8_t x = 0; x < SP_WIDTH; x += 2u) {
        if (occupied(s, top, x, y)) continue;
        if (y <= 12u && (x < step_w + 2u || x >= 126u - bw_w)) continue;
        if (s->A->fb[y >> 3][x] & (uint8_t)(1u << (y & 7u))) continue;
        pixel(s, x, y);
    }
}

void sp_curve_render(spectrum_state_t *s)
{
    uint8_t top[SP_WIDTH];
    s->A->display_clear();
    build_top(s, top); ticks(s);
    const uint16_t count = sp_steps();
    const uint8_t x = count > 1u ? (uint8_t)((uint32_t)128u * s->peak.i / (count - 1u)) : 0u;
    for (int8_t d = -2; d <= 2; d++) {
        const int16_t q = (int16_t)x + d;
        if (q >= 0 && q < 128) {
            const uint8_t shift = (uint8_t)(d < 0 ? -d : d);
            s->A->fb[5][q] |= (uint8_t)((0x78u << shift) & 0x78u);
        }
    }
    curve(s, top);
    for (uint8_t q = 0u; q < SP_WIDTH; q++) {
        s->A->fb[0][q] |= s->text_cache[0][q];
        s->A->fb[1][q] |= s->text_cache[1][q];
        s->A->fb[6][q] |= s->text_cache[2][q];
    }
    trigger(s, top);
}
