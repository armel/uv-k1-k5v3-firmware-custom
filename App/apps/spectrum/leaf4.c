/* AUX leaf: STILL/input keys and the frequency-entry renderer. */
#include "spectrum_app.h"

#define CFG_MAGIC 0x5053u
typedef struct {
    uint16_t magic; uint8_t packed; uint8_t flags;
    uint8_t db_code; uint8_t trigger; uint16_t reserved;
} config_t;

static void save(spectrum_state_t *s)
{
    config_t c = {
        CFG_MAGIC,
        (uint8_t)((s->settings.step_index << 4) | (s->settings.step_count << 2) | s->settings.listen_bw),
        (uint8_t)(s->settings.manual | (s->settings.sensitivity << 1)),
        (uint8_t)((s->settings.db_max + 130) / 5),
        s->settings.trigger == SP_RSSI_INVALID ? 0xFFu : (uint8_t)s->settings.trigger,
        0u,
    };
    s->A->cfg_save((const uint8_t *)&c, sizeof(c)); sp_text_changed();
}

static uint16_t dbm_rssi(spectrum_state_t *s, int32_t dbm)
{
    return (uint16_t)((dbm + 160 - s->radio.dbm_corr) * 2);
}

/* UpdateDbMax: the window top moves by 5 dB, the trigger stays inside it and
 * the automatic top waits two sweeps. */
static void change_db_max(spectrum_state_t *s, bool up)
{
    s->settings.db_max = (int16_t)sp_clamp(s->settings.db_max + (up ? 5 : -5),
                                           s->settings.db_min + 10, 10);
    s->settings.trigger = (uint16_t)sp_clamp(s->settings.trigger,
        dbm_rssi(s, s->settings.db_min), dbm_rssi(s, s->settings.db_max));
    s->manual_db_sweeps = 2u;
}

static void change_trigger(spectrum_state_t *s, bool up)
{
    s->settings.trigger = (uint16_t)(s->settings.trigger + (up ? 2 : -2));
    if (s->settings.trigger > dbm_rssi(s, s->settings.db_max))
        change_db_max(s, true);
    else
        s->settings.trigger = (uint16_t)sp_clamp(s->settings.trigger,
            dbm_rssi(s, s->settings.db_min), dbm_rssi(s, s->settings.db_max));
}

static void enter(spectrum_state_t *s, uint8_t view)
{
    s->view = view; s->menu = 0u; sp_text_changed();
}

static bool common(spectrum_state_t *s, uint8_t key)
{
    if (key == APP_KEY_3 || key == APP_KEY_9) {
        const bool up = key == APP_KEY_3;
        if (s->settings.manual)
            change_db_max(s, up);
        else {
            if (up && s->settings.sensitivity < SP_AUTO_STRONG) s->settings.sensitivity++;
            if (!up && s->settings.sensitivity > SP_AUTO_WEAK) s->settings.sensitivity--;
            s->settings.trigger = SP_RSSI_INVALID; s->auto_floor = SP_RSSI_INVALID;
        }
    } else if (key == APP_KEY_STAR || key == APP_KEY_F) {
        change_trigger(s, key == APP_KEY_STAR);
    } else if (key == APP_KEY_0) {
        sp_toggle_rx(false);
        if (++s->settings.modulation >= s->radio.modulation_count) s->settings.modulation = 0u;
        (void)s->A->radio_ctl(APP_RADIO_MODULATION, s->settings.modulation, NULL);
        if (!s->settings.manual) {
            s->settings.trigger = SP_RSSI_INVALID; s->auto_floor = SP_RSSI_INVALID;
        }
        s->settings.db_min = -128; s->settings.db_max = -97;
        s->rssi_smooth = 0u; s->manual_db_sweeps = 0u;
        sp_memzero(s->rssi_history, sizeof(s->rssi_history));
        sp_memzero(s->blacklist, sizeof(s->blacklist)); s->blacklist_pos = 0u;
        sp_relaunch();
    } else if (key == APP_KEY_6) {
        if (++s->settings.listen_bw > 2u) s->settings.listen_bw = 0u;
    } else if (key == APP_KEY_SIDE2) {
        s->settings.backlight = !s->settings.backlight;
        (void)s->A->radio_ctl(APP_RADIO_BRIGHTNESS, s->settings.backlight, NULL);
    } else return false;
    save(s); return true;
}

static void reset_input(spectrum_state_t *s)
{
    s->temp_f = 0u;
    for (uint8_t i = 0; i < 10u; i++) s->input_text[i] = '-';
    s->input_text[10] = '\0';
}

static void reset_blacklist(spectrum_state_t *s)
{
    for (uint16_t i = 0; i < SP_WIDTH; i++)
        if (s->rssi_history[i] == SP_RSSI_INVALID) s->rssi_history[i] = 0u;
    sp_memzero(s->blacklist, sizeof(s->blacklist)); s->blacklist_pos = 0u;
}

static void update_input(spectrum_state_t *s, uint8_t key)
{
    if (key == APP_KEY_EXIT) {
        if (!s->input_len) { enter(s, s->previous_view); return; }
        s->input_len--; if (s->input_dot == s->input_len) s->input_dot = 0u;
    } else if (key == APP_KEY_STAR) {
        if (!s->input_len || s->input_dot || s->input_len >= 10u) return;
        s->input_dot = s->input_len; s->input_digits[s->input_len++] = APP_KEY_STAR;
    } else if (key <= APP_KEY_9 && s->input_len < 10u) s->input_digits[s->input_len++] = key;
    else return;

    reset_input(s);
    const uint8_t dot = s->input_dot ? s->input_dot : s->input_len;
    for (uint8_t i = 0; i < s->input_len; i++)
        s->input_text[i] = s->input_digits[i] == APP_KEY_STAR ? '.' : (char)('0' + s->input_digits[i]);
    uint32_t base = 100000u;
    for (int8_t i = (int8_t)dot - 1; i >= 0; i--) {
        if (s->input_digits[i] != APP_KEY_STAR) s->temp_f += s->input_digits[i] * base;
        base *= 10u;
    }
    base = 10000u;
    for (uint8_t i = (uint8_t)(dot + 1u); i < s->input_len; i++) {
        s->temp_f += s->input_digits[i] * base; base /= 10u;
    }
    s->redraw = true;
}

static void gain_change(spectrum_state_t *s, int8_t dir)
{
    const uint8_t shift = s->menu == 1u ? 8u : s->menu == 2u ? 5u : 0u;
    const uint8_t mask = s->menu == 1u ? 3u : 7u;
    /* LockAGC first, as SetRegMenuValue: an AGC set-up rewrites REG_13. */
    (void)s->A->radio_ctl(APP_RADIO_AGC, 0u, NULL);
    uint16_t r = s->A->bk_read(0x13u); uint8_t v = (uint8_t)((r >> shift) & mask);
    if (dir > 0 && v < mask) v++;
    if (dir < 0 && v) v--;
    r = (uint16_t)((r & ~(mask << shift)) | ((uint16_t)v << shift));
    s->A->bk_write(0x13u, r);
    s->lock_agc = false; s->redraw = true;
}

static void still_key(spectrum_state_t *s, uint8_t key)
{
    if (key == APP_KEY_EXIT) {
        if (s->menu) { s->menu = 0u; s->redraw = true; return; }
        s->monitor = false; s->lock_agc = false; enter(s, SP_VIEW_SPECTRUM); sp_relaunch(); return;
    }
    if (key == APP_KEY_MENU) { s->menu = s->menu >= 3u ? 1u : s->menu + 1u; s->redraw = true; return; }
    if (key == APP_KEY_SIDE1) { s->monitor = !s->monitor; s->redraw = true; return; }
    if (key == APP_KEY_5) {
        s->previous_view = s->view; s->input_len = s->input_dot = 0u;
        reset_input(s); enter(s, SP_VIEW_INPUT); return;
    }
    if (key == APP_KEY_UP || key == APP_KEY_DOWN) {
        const int8_t dir = s->A->nav_dir(key);   /* honours the SetNav setting */
        if (s->menu) { gain_change(s, dir); return; }
        static const uint8_t tune[] = { 100u, 50u, 10u, 10u, 10u };
        const uint32_t d = tune[s->settings.modulation < 5u ? s->settings.modulation : 0u];
        uint32_t f = s->measured_f;
        if (dir > 0 && f < s->radio.f_max) f += d;
        if (dir < 0 && f > s->radio.f_min) f -= d;
        sp_set_freq(f); s->redraw = true; s->redraw_status = true;
    }
}

void sp_aux_key_handle(spectrum_state_t *s, uint8_t key, bool held)
{
    (void)held;
    if (s->view == SP_VIEW_INPUT) {
        if (key == APP_KEY_MENU && s->temp_f >= s->radio.f_min && s->temp_f <= s->radio.f_max) {
            s->current_f = s->temp_f; enter(s, s->previous_view);
            if (s->view == SP_VIEW_SPECTRUM) { reset_blacklist(s); sp_relaunch(); }
            else sp_set_freq(s->current_f);
        } else if (key != APP_KEY_MENU) update_input(s, key);
        return;
    }
    if (common(s, key)) return;
    still_key(s, key);
}

void sp_input_render(spectrum_state_t *s)
{
    s->A->display_clear(); s->A->print_string(s->input_text, 2u, 127u, 0u, 8u);
}
