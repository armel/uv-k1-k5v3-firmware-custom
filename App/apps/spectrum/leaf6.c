/* RUNTIME leaf: transition paths outside the per-measurement hot loop. */
#include "spectrum_app.h"

#define REG_02 0x02u
#define REG_0C 0x0Cu
#define REG_30 0x30u
#define REG_3F 0x3Fu
#define REG_43 0x43u
#define CSS_TAIL (1u << 10)
#define AF_DAC_ENABLE (1u << 9)
#define LISTEN_OPEN_HYST 4u
#define LISTEN_CLOSE_HYST 4u
#define LISTEN_DROP 20u
#define LISTEN_LOW_COUNT 4u

static const uint8_t auto_margin[] = { 24u, 16u, 10u };
/* REG_43 while measuring, per scan step: the low byte of the resident
 * analyser's scanStepBWRegValues[], which its uint8_t GetBWRegValueForScan()
 * keeps; the same table is in app_radio_ctl (APP_RADIO_SPECTRUM_RX). */
static const uint8_t scan_bw[] = {
    0x58u, 0x58u, 0x58u, 0x58u, 0x58u,
    0x58u, 0x58u, 0x48u, 0x48u, 0x08u,
    0x28u, 0x28u, 0x28u, 0x28u, 0x28u,
};
static const uint16_t listen_bw[] = { 0x3628u, 0x7F08u, 0x4858u };

static void reset_peak(spectrum_state_t *s)
{
    s->peak.age = 0u; s->peak.rssi = 0u; s->peak.f = 0u; s->peak.i = 0u;
}

static void reset_scan(spectrum_state_t *s)
{
    s->scan.rssi = 0u; s->scan.rssi_max = 0u; s->scan.rssi_min = SP_RSSI_INVALID;
    s->scan.i_peak = 0u; s->scan.f_peak = 0u;
}

void sp_runtime_restart(spectrum_state_t *s)
{
    reset_scan(s);
    s->scan.step = sp_step(); s->scan.count = sp_steps();
    bool left = s->scan_from_left;
    s->interlace_phase = 0u; s->interlace_stride = 1u;
    if (s->scan.count > SP_WIDTH) {
        left = true;
        s->interlace_stride = (uint16_t)((s->scan.count + SP_WIDTH - 1u) / SP_WIDTH);
    }
    if (!left && s->scan.count > 1u) {
        s->scan.i = (uint16_t)(s->scan.count - 1u); s->scan.f = sp_end();
        s->scan_forward = false;
    } else {
        s->scan.i = 0u; s->scan.f = sp_start(); s->scan_forward = true;
    }
    s->scan_return = s->scan.count > 1u;
    if (s->rearm_scan) {
        (void)s->A->radio_ctl(APP_RADIO_RX_PATH, s->scan.f, NULL);
        s->scan_reg30 = s->A->bk_read(REG_30) & (uint16_t)~AF_DAC_ENABLE;
        reset_peak(s); sp_toggle_rx(false); s->prevent_key = true;
        sp_memset(s->peak_y, SP_PEAK_NONE, sizeof(s->peak_y));
        sp_memzero(s->peak_age, sizeof(s->peak_age));
        s->rearm_scan = false; sp_text_changed();
    }
    s->new_scan = false;
}

void sp_runtime_resume(spectrum_state_t *s)
{
    const bool forward = s->resume_dir > 0;
    s->resume_dir = 0;
    sp_toggle_rx(false); reset_scan(s); reset_peak(s);
    s->scan.step = sp_step(); s->scan.count = sp_steps();
    s->interlace_phase = 0u; s->interlace_stride = 1u;
    if (s->scan.count > SP_WIDTH)
        s->interlace_stride = (uint16_t)((s->scan.count + SP_WIDTH - 1u) / SP_WIDTH);
    if (forward || s->scan.count <= 1u) {
        s->scan_forward = true; s->scan.i = 0u; s->scan.f = sp_start();
    } else {
        s->scan_forward = false; s->scan.i = (uint16_t)(s->scan.count - 1u); s->scan.f = sp_end();
    }
    s->scan_return = s->scan.count > 1u;
    s->new_scan = false; s->prevent_key = false;
    s->redraw = true; s->redraw_status = true;
}

static void auto_trigger(spectrum_state_t *s)
{
    if (s->settings.manual || s->scan.rssi_min == SP_RSSI_INVALID) return;
    if (s->auto_floor == SP_RSSI_INVALID || s->settings.trigger == SP_RSSI_INVALID)
        s->auto_floor = s->scan.rssi_min;
    else
        s->auto_floor = (uint16_t)((3u * s->auto_floor + s->scan.rssi_min + 2u) >> 2);
    const uint16_t target = (uint16_t)(s->auto_floor + auto_margin[s->settings.sensitivity]);
    if (s->settings.trigger == SP_RSSI_INVALID) s->settings.trigger = target;
    else {
        const int32_t diff = (int32_t)target - s->settings.trigger;
        const uint16_t ad = (uint16_t)(diff < 0 ? -diff : diff);
        if (ad > 4u) s->settings.trigger = (uint16_t)(s->settings.trigger +
            (diff < 0 ? -(ad > 12u ? 4 : ad > 6u ? 2 : 1) :
                         (ad > 12u ? 4 : ad > 6u ? 2 : 1)));
    }
}

static bool opens(spectrum_state_t *s)
{
    uint16_t level = s->settings.trigger;
    if (level <= SP_RSSI_INVALID - LISTEN_OPEN_HYST) level += LISTEN_OPEN_HYST;
    return s->peak.rssi >= level;
}

bool sp_runtime_peak(spectrum_state_t *s)
{
    if (!s->peak.f || s->peak.age >= 1024u || s->peak.rssi < s->scan.rssi_max) {
        s->peak.age = 0u; s->peak.rssi = s->scan.rssi_max;
        s->peak.f = s->scan.f_peak; s->peak.i = s->scan.i_peak;
        auto_trigger(s); sp_text_changed();
    }
    if (!opens(s)) return false;
    sp_toggle_rx(true);
    s->scan.i = s->peak.i; s->scan.f = s->peak.f; s->scan.rssi = s->peak.rssi;
    sp_set_freq(s->peak.f);
    return true;
}

void sp_runtime_finish(spectrum_state_t *s)
{
    if (s->scan.count < SP_WIDTH)
        sp_memzero(&s->rssi_history[s->scan.count],
                   (SP_WIDTH - s->scan.count) * sizeof(s->rssi_history[0]));
    if (s->manual_db_sweeps) {
        if (!--s->manual_db_sweeps) s->redraw_status = true;
    }
    else if (!s->settings.manual)
        s->settings.db_max = (int16_t)sp_clamp(sp_rssi_dbm(s->scan.rssi_max) + 5,
                                               s->settings.db_min + 10, 10);
    s->scan_from_left = !s->scan_from_left; s->new_scan = true;
}

static bool css_tail(spectrum_state_t *s)
{
    if (!(s->A->bk_read(REG_0C) & 1u)) return false;
    s->A->bk_write(REG_02, 0u);
    const bool found = (s->A->bk_read(REG_02) & CSS_TAIL) != 0u;
    if (found) { s->A->bk_write(REG_3F, 0u); s->A->bk_write(REG_02, 0u); }
    return found;
}

static void stop(spectrum_state_t *s)
{
    sp_toggle_rx(false); reset_scan(s); reset_peak(s);
    if (!s->settings.manual) {
        s->settings.trigger = SP_RSSI_INVALID; s->auto_floor = SP_RSSI_INVALID;
    }
    s->new_scan = true; sp_text_changed();
}

/* One listening measurement, once the root's 1 ms countdown has run out. */
void sp_runtime_listen(spectrum_state_t *s)
{
    if (css_tail(s)) { stop(s); return; }
    if (s->view == SP_VIEW_SPECTRUM) {
        s->A->bk_write(REG_43, scan_bw[s->settings.step_index]);
        sp_measure();
        s->A->bk_write(REG_43, listen_bw[s->settings.listen_bw]);
    } else sp_measure();
    s->peak.rssi = s->scan.rssi;
    s->rssi_smooth = s->rssi_smooth
        ? (uint16_t)((s->rssi_smooth * 3u + s->scan.rssi) >> 2) : s->scan.rssi;
    s->redraw = true; s->redraw_status = true;   /* the labels did not change */
    const bool abrupt = !s->monitor && s->listen_prev != SP_RSSI_INVALID &&
                        s->listen_prev > LISTEN_DROP &&
                        s->scan.rssi + LISTEN_DROP <= s->listen_prev;
    s->listen_prev = s->scan.rssi;
    bool keep = s->monitor;
    const uint16_t close = s->settings.trigger > LISTEN_CLOSE_HYST
        ? (uint16_t)(s->settings.trigger - LISTEN_CLOSE_HYST) : 0u;
    if (!keep && !abrupt) {
        if (s->scan.rssi >= close) { s->listen_low = 0u; keep = true; }
        else if (++s->listen_low < LISTEN_LOW_COUNT) keep = true;
    }
    if (keep) { s->listen_timer = 320u; return; }
    stop(s);
}
