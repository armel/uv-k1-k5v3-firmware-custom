/* TEXT leaf: infrequent labels rendered into three cached framebuffer pages. */
#include "spectrum_app.h"

static char *append_freq(spectrum_state_t *s, char *out, uint32_t f)
{
    char *p = s->A->append_u32(out, f / 100000u);
    *p++ = '.';
    uint32_t rest = f % 100000u;
    for (uint32_t div = 10000u; div; div /= 10u) {
        *p++ = (char)('0' + rest / div); rest %= div;
    }
    *p = '\0';
    return p;
}

static char *append_fixed2(spectrum_state_t *s, char *p, uint32_t v)
{
    p = s->A->append_u32(p, v / 100u); *p++ = '.';
    *p++ = (char)('0' + (v / 10u) % 10u); *p++ = (char)('0' + v % 10u);
    return p;
}

static void tiny_freq(spectrum_state_t *s, uint32_t f, uint8_t x, uint8_t y)
{
    char b[16]; append_freq(s, b, f); s->A->print_tiny(b, x, y, false, true);
}

/* ShowChannelName: looked up only while listening, and only for a frequency
 * other than the last one looked up (whose name is kept when RX closes). */
static void update_channel(spectrum_state_t *s)
{
    const uint32_t f = s->measured_f;
    if (!s->listening || f == s->channel_f) return;
    s->channel_f = f; s->channel_name[0] = '\0';
    app_mr_channel_t ch;
    for (uint16_t i = 0; i < APP_MR_COUNT; i++) {
        if (s->A->mr(APP_MR_READ, i, &ch) >= 0 && ch.rx_frequency == f) {
            sp_memcpy(s->channel_name, ch.name, sizeof(s->channel_name));
            s->channel_name[sizeof(s->channel_name) - 1u] = '\0';
            return;
        }
    }
}

static void text_render(spectrum_state_t *s)
{
    s->A->display_clear();
    char b[24];
    append_freq(s, b, s->peak.f ? s->peak.f : s->initial_f);
    s->A->print_normal(b, 43u, 43u, 0u);
    sp_mode_labels(s, b);

    uint16_t shown = sp_steps();
    if (s->radio.scan_start && shown) shown--;
    char *p = s->A->append_u32(b, shown);
    *p++ = 'x'; *p = '\0'; s->A->print_tiny(b, 0u, 1u, false, true);
    p = append_fixed2(s, b, sp_step()); *p++ = 'k'; *p = '\0';
    s->A->print_tiny(b, 0u, 7u, false, true);

    if (sp_center_mode()) {
        p = append_freq(s, b, s->current_f); *p++ = ' '; *p++ = 0x7F;
        p = append_fixed2(s, p, s->settings.move_step);
        *p++ = 'k'; *p = '\0'; s->A->print_tiny(b, 36u, 49u, false, true);
    } else {
        tiny_freq(s, sp_start(), 0u, 49u); tiny_freq(s, sp_end(), 93u, 49u);
        p = b;
        if (!s->radio.scan_start) *p++ = 0x7F;
        p = append_fixed2(s, p, s->radio.scan_start
            ? s->radio.scan_stop - s->radio.scan_start : s->settings.move_step);
        *p++ = 'k'; *p = '\0'; s->A->print_tiny(b, 48u, 49u, false, true);
    }

    sp_memcpy(s->text_cache[0], s->A->fb[0], SP_WIDTH);
    sp_memcpy(s->text_cache[1], s->A->fb[1], SP_WIDTH);
    sp_memcpy(s->text_cache[2], s->A->fb[6], SP_WIDTH);
    s->A->display_clear();
}

static void status_render(spectrum_state_t *s)
{
    update_channel(s);
    s->A->status_clear();
    char buf[28]; char *p = buf;
    if (s->settings.manual) {
        *p++ = 'M'; *p++ = ' ';
        if (!s->scan.rssi) { *p++ = '-'; *p++ = '-'; }
        else p = s->A->append_i32(p, sp_rssi_dbm(s->scan.rssi));
        *p++ = '/';
        if (s->monitor || s->settings.trigger == SP_RSSI_INVALID) { *p++ = '-'; *p++ = '-'; }
        else p = s->A->append_i32(p, sp_rssi_dbm(s->settings.trigger));
    } else {
        s->A->asset_read((uint16_t)(T_AUTO + s->settings.sensitivity * T_AUTO_STRIDE),
                         p, T_AUTO_STRIDE);
        p += T_AUTO_CHARS;
        *p++ = ' '; *p++ = s->scan_forward ? '>' : '<';
    }
    *p = '\0';
    s->A->print_tiny(buf, 0u, 1u, true, true);
    if (s->listening && s->channel_name[0]) {
        uint8_t saved[73];
        sp_memcpy(saved, s->A->fb[0], sizeof(saved));
        sp_memzero(s->A->fb[0], sizeof(saved));
        s->A->print_normal(s->channel_name, 0u, 0u, 0u);
        sp_memcpy(&s->A->status_line[43], s->A->fb[0], sizeof(saved));
        sp_memcpy(s->A->fb[0], saved, sizeof(saved));
    }
    s->A->battery_sample();
    unsigned percent = 0u;
    if (s->A->sys_battery_voltage && s->A->sys_battery_percent)
        percent = s->A->sys_battery_percent(*s->A->sys_battery_voltage);
    s->A->status_line[116] = 0x1Cu; s->A->status_line[117] = 0x3Eu;
    for (uint8_t x = 118u; x <= 126u; x++) s->A->status_line[x] = 0x22u;
    for (int16_t x = 127; x >= 118; x--)
        if ((unsigned)(127 - x) <= (percent + 5u) * 9u / 100u)
            s->A->status_line[x] = 0x3Eu;
    s->A->blit_page(0u);
    s->redraw_status = false;
    s->status_timer = 0u;
}

void sp_text_update(spectrum_state_t *s)
{
    if (s->text_dirty && s->view == SP_VIEW_SPECTRUM) {
        text_render(s);
        s->text_dirty = false;
    }
    if (s->redraw_status) status_render(s);
}
