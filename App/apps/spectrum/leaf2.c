/* KEYS leaf: common and spectrum-view controls. */
#include "spectrum_app.h"

#define CFG_MAGIC 0x5053u
typedef struct {
    uint16_t magic; uint8_t packed; uint8_t flags;
    uint8_t db_code; uint8_t trigger; uint16_t reserved;
} config_t;

static void persistent(spectrum_state_t *s)
{
    config_t c;
    c.magic = CFG_MAGIC;
    c.packed = (uint8_t)((s->settings.step_index << 4) |
                         (s->settings.step_count << 2) | s->settings.listen_bw);
    c.flags = (uint8_t)(s->settings.manual | (s->settings.sensitivity << 1));
    c.db_code = (uint8_t)((s->settings.db_max + 130) / 5);
    c.trigger = s->settings.trigger == SP_RSSI_INVALID ? 0xFFu : (uint8_t)s->settings.trigger;
    c.reserved = 0u;
    s->A->cfg_save((const uint8_t *)&c, sizeof(c));
    sp_text_changed();
}

static uint16_t dbm_rssi(spectrum_state_t *s, int32_t dbm)
{
    return (uint16_t)((dbm + 160 - s->radio.dbm_corr) * 2);
}

static void clamp_trigger(spectrum_state_t *s)
{
    s->settings.trigger = (uint16_t)sp_clamp(s->settings.trigger,
        dbm_rssi(s, s->settings.db_min), dbm_rssi(s, s->settings.db_max));
}

static void change_trigger(spectrum_state_t *s, bool up)
{
    s->settings.trigger = (uint16_t)(s->settings.trigger + (up ? 2 : -2));
    if (s->settings.trigger > dbm_rssi(s, s->settings.db_max)) {
        s->settings.db_max = (int16_t)sp_clamp(s->settings.db_max + 5,
                                               s->settings.db_min + 10, 10);
        s->manual_db_sweeps = 2u;
    }
    clamp_trigger(s);
}

static void reset_blacklist(spectrum_state_t *s)
{
    for (uint16_t i = 0; i < SP_WIDTH; i++)
        if (s->rssi_history[i] == SP_RSSI_INVALID) s->rssi_history[i] = 0u;
    sp_memzero(s->blacklist, sizeof(s->blacklist)); s->blacklist_pos = 0u;
}

static void enter(spectrum_state_t *s, uint8_t view)
{
    s->view = view; s->menu = 0u; sp_text_changed();
}

static void request_scan(spectrum_state_t *s)
{
    reset_blacklist(s); sp_relaunch();
}

static void reset_defaults(spectrum_state_t *s)
{
    s->settings.step_index = 12u; s->settings.step_count = 1u;
    s->settings.listen_bw = 0u; s->settings.modulation = s->radio.modulation;
    s->settings.manual = 0u; s->settings.sensitivity = SP_AUTO_NORMAL;
    s->settings.trigger = SP_RSSI_INVALID; s->settings.db_min = -128;
    s->settings.db_max = -97; s->monitor = false; s->lock_agc = false;
    s->auto_floor = SP_RSSI_INVALID; s->scan_from_left = true;
    s->rssi_smooth = 0u; s->manual_db_sweeps = 0u;
    s->listen_low = 0u; s->listen_prev = SP_RSSI_INVALID;
    s->settings.move_step = (uint32_t)sp_steps() * sp_step() / 2u;
    (void)s->A->radio_ctl(APP_RADIO_MODULATION, s->settings.modulation, NULL);
    (void)s->A->radio_ctl(APP_RADIO_FILTER, s->settings.listen_bw, NULL);
    sp_memzero(s->rssi_history, sizeof(s->rssi_history));
    request_scan(s); persistent(s);
}

static bool common(spectrum_state_t *s, uint8_t key)
{
    if (key == APP_KEY_3 || key == APP_KEY_9) {
        const bool up = key == APP_KEY_3;
        if (s->settings.manual) {
            s->settings.db_max = (int16_t)sp_clamp(s->settings.db_max + (up ? 5 : -5),
                                                   s->settings.db_min + 10, 10);
            clamp_trigger(s); s->manual_db_sweeps = 2u;
        } else {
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
        sp_memzero(s->rssi_history, sizeof(s->rssi_history)); reset_blacklist(s); sp_relaunch();
    } else if (key == APP_KEY_6) {
        if (++s->settings.listen_bw > 2u) s->settings.listen_bw = 0u;
    } else if (key == APP_KEY_SIDE2) {
        s->settings.backlight = !s->settings.backlight;
        (void)s->A->radio_ctl(APP_RADIO_BRIGHTNESS, s->settings.backlight, NULL);
    } else return false;
    persistent(s); return true;
}

static void start_input(spectrum_state_t *s)
{
    s->previous_view = s->view; s->input_len = 0u; s->input_dot = 0u; s->temp_f = 0u;
    for (uint8_t i = 0; i < 10u; i++) s->input_text[i] = '-';
    s->input_text[10] = '\0'; enter(s, SP_VIEW_INPUT);
}

void sp_key_handle(spectrum_state_t *s, uint8_t key, bool held)
{
    if (key == APP_KEY_MENU && held) { reset_defaults(s); return; }
    if (key == APP_KEY_MENU) {
        s->settings.manual = !s->settings.manual;
        if (!s->settings.manual) s->settings.trigger = SP_RSSI_INVALID;
        persistent(s); return;
    }
    if (common(s, key)) return;
    if (key == APP_KEY_EXIT) { s->running = false; return; }
    if (key == APP_KEY_1 || key == APP_KEY_7) {
        if (key == APP_KEY_1) s->settings.step_index = s->settings.step_index < 14u ? s->settings.step_index + 1u : 0u;
        else s->settings.step_index = s->settings.step_index ? s->settings.step_index - 1u : 14u;
        s->settings.move_step = (uint32_t)sp_steps() * sp_step() / 2u;
        request_scan(s); persistent(s); return;
    }
    if (key == APP_KEY_2 || key == APP_KEY_8) {
        const uint32_t d = (uint32_t)sp_step() * 4u;
        if (key == APP_KEY_2 && s->settings.move_step < 200000u) s->settings.move_step += d;
        if (key == APP_KEY_8 && s->settings.move_step > 10000u) s->settings.move_step -= d;
        s->A->delay_ms(100u);
        persistent(s); return;
    }
    if (key == APP_KEY_UP || key == APP_KEY_DOWN) {
        const int8_t dir = s->A->nav_dir(key);   /* honours the SetNav setting */
        if (s->listening) { s->resume_dir = dir; return; }
        if (s->radio.scan_start) return;
        const uint32_t f = s->current_f;
        if (dir > 0 && f < s->radio.f_max) s->current_f = f + s->settings.move_step;
        else if (dir < 0 && f > s->radio.f_min) s->current_f = f - s->settings.move_step;
        else return;                      /* at a band edge: the sweep goes on */
        request_scan(s);
        return;
    }
    if (key == APP_KEY_SIDE1) {
        const uint8_t slot = s->scan.count > SP_WIDTH
            ? (uint8_t)((uint32_t)s->peak.i * SP_WIDTH / s->scan.count) : (uint8_t)s->peak.i;
        s->blacklist[s->blacklist_pos++ % SP_BLACKLIST_LEN] = (uint16_t)(s->peak.i + 1u);
        s->rssi_history[slot < SP_WIDTH ? slot : SP_WIDTH - 1u] = SP_RSSI_INVALID;
        s->peak.age = s->peak.rssi = s->peak.i = 0u; s->peak.f = 0u;
        sp_toggle_rx(false);
        s->scan.rssi = s->scan.rssi_max = 0u; s->scan.rssi_min = SP_RSSI_INVALID;
        s->scan.i_peak = 0u; s->scan.f_peak = 0u;
        return;
    }
    if (key == APP_KEY_5 && !s->radio.scan_start) { start_input(s); return; }
    if (key == APP_KEY_4 && !s->radio.scan_start) {
        s->settings.step_count = s->settings.step_count ? s->settings.step_count - 1u : 3u;
        s->settings.move_step = (uint32_t)sp_steps() * sp_step() / 2u;
        request_scan(s); persistent(s); return;
    }
    if (key == APP_KEY_PTT) {
        s->scan.i = s->peak.i; s->scan.f = s->peak.f; s->scan.rssi = s->peak.rssi;
        enter(s, SP_VIEW_STILL); sp_set_freq(s->peak.f);
    }
}
