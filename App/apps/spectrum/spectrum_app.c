/* Paged Spectrum overlay: resident scan engine and leaf orchestrator. */
#include "spectrum_app.h"

#define REG_30 0x30u
#define REG_38 0x38u
#define REG_39 0x39u

static const uint16_t scan_steps[] = {
    1u, 10u, 50u, 100u, 250u, 500u, 625u, 833u, 1000u, 1250u,
    1500u, 2000u, 2500u, 5000u, 10000u,
};
spectrum_state_t *SP;

#define ROOT_NOINLINE __attribute__((noinline))

uint64_t __aeabi_idivmod(int32_t n, int32_t d) { return SP->A->idivmod(n, d); }
uint64_t __aeabi_idiv(int32_t n, int32_t d) __attribute__((alias("__aeabi_idivmod")));
uint64_t __aeabi_uidivmod(uint32_t n, uint32_t d) { return SP->A->uidivmod(n, d); }
uint64_t __aeabi_uidiv(uint32_t n, uint32_t d) __attribute__((alias("__aeabi_uidivmod")));

ROOT_NOINLINE void sp_memset(void *dst, uint8_t value, uint32_t len)
{
    uint8_t *d = (uint8_t *)dst;
    while (len--) *d++ = value;
}
ROOT_NOINLINE void sp_memcpy(void *dst, const void *src, uint32_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (len--) *d++ = *s++;
}
ROOT_NOINLINE int32_t sp_clamp(int32_t value, int32_t lo, int32_t hi)
{
    return value < lo ? lo : value > hi ? hi : value;
}

ROOT_NOINLINE uint16_t sp_step(void) { return scan_steps[SP->settings.step_index]; }
ROOT_NOINLINE bool sp_center_mode(void) { return SP->settings.step_index < 4u; }
ROOT_NOINLINE uint16_t sp_steps(void)
{
    if (SP->radio.scan_start) {
        const uint32_t range = SP->radio.scan_stop - SP->radio.scan_start;
        return (uint16_t)(range / sp_step() + 1u);
    }
    return (uint16_t)(128u >> SP->settings.step_count);
}
ROOT_NOINLINE uint32_t sp_start(void)
{
    if (SP->radio.scan_start) return SP->radio.scan_start;
    const uint32_t span = (uint32_t)sp_steps() * sp_step();
    if (sp_center_mode()) return SP->current_f - span / 2u;
    return SP->current_f;
}
ROOT_NOINLINE uint32_t sp_end(void)
{
    if (SP->radio.scan_start) return SP->radio.scan_stop;
    return SP->current_f + (uint32_t)sp_steps() * sp_step();
}
ROOT_NOINLINE int32_t sp_rssi_dbm(uint16_t rssi)
{
    return (int32_t)(rssi / 2u) - 160 + SP->radio.dbm_corr;
}

/* FREQUENCY_RoundToStep(f, 833), the only step the resident analyser rounds
 * to: the three aviation 8.33 kHz channels of each 25 kHz block, as typed. */
static uint32_t normalize(uint32_t f)
{
    if (sp_step() == 833u) {
        const uint32_t rem = f % 2500u;
        const uint32_t ch = rem / 700u;
        f = f - rem + ch * 833u + (ch == 3u);
    }
    return f;
}

ROOT_NOINLINE void sp_set_freq(uint32_t f)
{
    f = normalize(f);
    SP->measured_f = f;
    SP->A->bk_write(REG_38, (uint16_t)f);
    SP->A->bk_write(REG_39, (uint16_t)(f >> 16));
    (void)SP->A->radio_ctl(APP_RADIO_RX_PATH, f, NULL);
    const uint16_t reg30 = SP->A->bk_read(REG_30);
    SP->A->bk_write(REG_30, 0u);
    SP->A->bk_write(REG_30, reg30);
}

static void set_scan_freq(uint32_t f)
{
    f = normalize(f);
    if ((f < 28000000u) != (SP->measured_f < 28000000u))
        (void)SP->A->radio_ctl(APP_RADIO_RX_PATH, f, NULL);
    SP->measured_f = f;
    SP->A->bk_write(REG_38, (uint16_t)f);
    SP->A->bk_write(REG_39, (uint16_t)(f >> 16));
    SP->A->bk_write(REG_30, 0u);
    SP->A->bk_write(REG_30, SP->scan_reg30);
}

ROOT_NOINLINE void sp_toggle_rx(bool on)
{
    if (SP->listening == on) return;
    SP->listening = on;
    uint32_t mode = ((uint32_t)SP->settings.step_index << APP_RADIO_SPECTRUM_STEP_SHIFT) |
                    ((uint32_t)SP->settings.listen_bw << APP_RADIO_SPECTRUM_BW_SHIFT);
    if (on) mode |= APP_RADIO_SPECTRUM_ON;
    if (SP->lock_agc) mode |= APP_RADIO_SPECTRUM_AGC_DISABLE;
    (void)SP->A->radio_ctl(APP_RADIO_SPECTRUM_RX, mode, NULL);
    if (on) {
        SP->listen_low = 0u;
        SP->listen_prev = SP->peak.rssi;
        SP->listen_timer = 25u;
    } else {
        SP->listen_low = 0u;
        SP->listen_prev = SP_RSSI_INVALID;
    }
    sp_text_changed();
}

ROOT_NOINLINE void sp_text_changed(void)
{
    SP->text_dirty = true;
    SP->redraw = true;
    SP->redraw_status = true;
}

ROOT_NOINLINE bool sp_leaf(uint8_t id)
{
    if (SP->loaded_leaf == id) return true;
    if (SP->A->leaf_load(id)) {
        SP->loaded_leaf = id;
        return true;
    }
    SP->loaded_leaf = 0xFFu;
    SP->running = false;
    return false;
}

/* i < count, so a large range's slot is always below SP_WIDTH. */
static uint8_t history_slot(uint16_t i)
{
    if (SP->scan.count > SP_WIDTH)
        return (uint8_t)((uint32_t)i * SP_WIDTH / SP->scan.count);
    return (uint8_t)i;
}

static bool blacklisted(uint16_t i)
{
    for (uint8_t n = 0; n < SP_BLACKLIST_LEN; n++)
        if (SP->blacklist[n] == (uint16_t)(i + 1u)) return true;
    return false;
}

static void history_set(uint16_t i, uint16_t rssi)
{
    const uint8_t slot = history_slot(i);
    if (rssi == SP_RSSI_INVALID) { SP->rssi_history[slot] = rssi; return; }
    const uint16_t prev = SP->rssi_history[slot];
    if (SP->scan.count > SP_WIDTH && prev == SP_RSSI_INVALID) return;
    if (rssi >= prev) SP->rssi_history[slot] = rssi;
    else if (SP->scan.count > SP_WIDTH)
        SP->rssi_history[slot] = (uint16_t)((3u * prev + rssi) >> 2);
    else
        SP->rssi_history[slot] = (uint16_t)((prev + rssi) >> 1);
}

ROOT_NOINLINE void sp_measure(void)
{
    uint16_t rssi = 0u;
    (void)SP->A->radio_ctl(APP_RADIO_RSSI_SAMPLE, 0u, &rssi);
    SP->scan.rssi = rssi & 0x01FFu;
    history_set(SP->scan.i, SP->scan.rssi);
}

static void update_scan_info(void)
{
    if (SP->scan.rssi > SP->scan.rssi_max) {
        SP->scan.rssi_max = SP->scan.rssi;
        SP->scan.f_peak = normalize(SP->scan.f);
        SP->scan.i_peak = SP->scan.i;
    }
    if (SP->scan.rssi < SP->scan.rssi_min) {
        SP->scan.rssi_min = SP->scan.rssi;
        SP->settings.db_min = (int16_t)sp_rssi_dbm(SP->scan.rssi_min);
        if (SP->settings.db_min > SP->settings.db_max - 10)
            SP->settings.db_min = (int16_t)(SP->settings.db_max - 10);
        SP->redraw_status = true;
    }
}

static bool next_interlaced(void)
{
    const uint16_t next = (uint16_t)(SP->scan.i + SP->interlace_stride);
    if (next < SP->scan.count) {
        SP->scan.i = next;
        SP->scan.f += (uint32_t)SP->interlace_stride * SP->scan.step;
        return false;
    }
    for (uint16_t phase = (uint16_t)(SP->interlace_phase + 1u);
         phase < SP->interlace_stride; phase++) {
        if (phase < SP->scan.count) {
            SP->interlace_phase = phase; SP->scan.i = phase;
            SP->scan.f = sp_start() + (uint32_t)phase * SP->scan.step;
            return false;
        }
    }
    SP->interlace_phase = 0u;
    return true;
}

static ROOT_NOINLINE void next_step(void)
{
    SP->peak.age++;
    if (SP->scan_forward) { SP->scan.i++; SP->scan.f += SP->scan.step; }
    else { SP->scan.i--; SP->scan.f -= SP->scan.step; }
}

/* End of a half sweep, or of an interlaced pass: keys unlocked, then the peak
 * decision in the RUNTIME leaf. True when the sweep stops here: the receiver
 * opened on the peak, or the leaf could not be loaded (the app then quits). */
static bool sweep_end(void)
{
    SP->prevent_key = false;
    return !sp_leaf(SP_LEAF_RUNTIME) || sp_runtime_peak(SP);
}

static void scan_tick(void)
{
    if (!blacklisted(SP->scan.i) &&
        SP->rssi_history[history_slot(SP->scan.i)] != SP_RSSI_INVALID) {
        set_scan_freq(SP->scan.f); sp_measure(); update_scan_info();
    }

    /* A stride above 1 only for more than SP_WIDTH steps (sp_runtime_restart). */
    if (SP->interlace_stride > 1u) {
        if (SP->scan.i + SP->interlace_stride < SP->scan.count) {
            SP->peak.age++; (void)next_interlaced(); return;
        }
        if (sweep_end()) return;
        SP->peak.age++;
        if (next_interlaced()) sp_runtime_finish(SP);
        return;
    }

    if (SP->scan_forward ? SP->scan.i < SP->scan.count - 1u : SP->scan.i > 1u) {
        next_step(); return;
    }
    if (sweep_end()) return;
    if (SP->scan_return) {
        SP->scan_return = false; SP->scan_forward = !SP->scan_forward;
        next_step(); return;
    }
    sp_runtime_finish(SP);
}

/* Labels and status line first (TEXT leaf, only when they changed), then the
 * view. The status waits for the next render, at most 20 ticks: during a
 * sweep it changes several times, and each change would otherwise evict the
 * CURVE leaf on its own. */
static void render(void)
{
    const uint8_t view = SP->view;
    if ((SP->redraw_status || (SP->text_dirty && view == SP_VIEW_SPECTRUM)) &&
        sp_leaf(SP_LEAF_TEXT))
        sp_text_update(SP);
    if (view == SP_VIEW_SPECTRUM) {
        if (sp_leaf(SP_LEAF_CURVE)) sp_curve_render(SP);
    } else if (view == SP_VIEW_STILL) {
        if (sp_leaf(SP_LEAF_STILL)) sp_still_render(SP);
    } else if (sp_leaf(SP_LEAF_INPUT)) sp_input_render(SP);
    SP->A->viewer_update();
    SP->redraw = false;
}

static void handle_key(uint8_t key, bool held)
{
    if (SP->view == SP_VIEW_SPECTRUM) {
        if (sp_leaf(SP_LEAF_KEYS)) sp_key_handle(SP, key, held);
    } else if (sp_leaf(SP_LEAF_INPUT)) {
        sp_aux_key_handle(SP, key, held);
    }
}

static void input_tick(void)
{
    const uint8_t key = SP->A->get_key();
    const uint8_t prev = SP->key_prev;

    /* MENU in the spectrum view: short press acts on release, long press once
     * at count 16. Leaving MENU for any other key forgets the press. */
    if (prev == APP_KEY_MENU && key != APP_KEY_MENU) {
        if (key == APP_KEY_INVALID && SP->view == SP_VIEW_SPECTRUM &&
            SP->menu_short && !SP->menu_long)
            handle_key(APP_KEY_MENU, false);
        SP->menu_short = false; SP->menu_long = false;
    }
    /* SIDE2 on release: get_key turns the backlight full on while a key is held. */
    if (key == APP_KEY_INVALID && prev == APP_KEY_SIDE2)
        handle_key(APP_KEY_SIDE2, false);
    if (key != APP_KEY_INVALID && key == prev) {
        if (SP->key_count < 16u) SP->key_count++;
        else SP->key_count = (uint8_t)(SP->key_count - 3u);
        SP->A->delay_ms(20u);
    } else SP->key_count = 0u;

    if (SP->key_count == 3u || SP->key_count == 16u) {
        if (SP->view == SP_VIEW_SPECTRUM && key == APP_KEY_MENU) {
            if (SP->key_count == 3u) { SP->menu_short = true; SP->menu_long = false; }
            else if (!SP->menu_long) {
                SP->menu_short = false; SP->menu_long = true;
                handle_key(key, true);
            }
        } else if (key != APP_KEY_SIDE2)
            handle_key(key, SP->key_count == 16u);
    }
    SP->key_prev = key;
}

static void tick(void)
{
    if (!SP->prevent_key || SP->view != SP_VIEW_SPECTRUM) input_tick();
    if (!SP->running) return;
    if (SP->resume_dir && sp_leaf(SP_LEAF_RUNTIME)) sp_runtime_resume(SP);
    if (SP->new_scan && sp_leaf(SP_LEAF_RUNTIME)) sp_runtime_restart(SP);
    if (SP->listening && SP->view != SP_VIEW_INPUT) {
        /* UpdateListening: the countdown is the only tick with a delay, and it
         * stays in the root, so listening loads the RUNTIME leaf only for its
         * measurement, every 320 ms, not between every two renders. */
        SP->prevent_key = false;
        if (SP->listen_timer) { SP->listen_timer--; SP->A->delay_ms(1u); }
        else if (sp_leaf(SP_LEAF_RUNTIME)) sp_runtime_listen(SP);
    }
    else if (SP->view == SP_VIEW_SPECTRUM) scan_tick();
    else if (SP->view == SP_VIEW_STILL && sp_leaf(SP_LEAF_STILL)) sp_still_tick(SP);

    if (++SP->status_timer > 4096u) SP->redraw_status = true;
    if (SP->redraw || ++SP->render_timer >= 20u) {
        render(); SP->render_timer = 0u;
    }
    SP->A->blit_page((uint8_t)(SP->render_page + 1u));
    if (++SP->render_page >= 7u) SP->render_page = 0u;
    SP->A->backlight_update();
}

/* SP is an app-wide convenience pointer, but its target deliberately remains
 * app_main's stack object: app_main does not return until the app has stopped,
 * and no callback or leaf can run afterwards. GCC cannot prove that lifetime.
 * The loader refuses this app below API level 5 (APP_API_MIN in build.sh), so
 * leaf_load and radio_ctl are both there. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *api)
{
    spectrum_state_t state;
    sp_memzero(&state, sizeof(state));
    SP = &state; state.A = api; state.loaded_leaf = 0xFFu;
    if (!sp_leaf(SP_LEAF_LIFE) || !sp_life(&state, true)) return;

    while (state.running) tick();

    sp_toggle_rx(false);
    sp_set_freq(state.initial_f);
    if (sp_leaf(SP_LEAF_LIFE)) (void)sp_life(&state, false);
    api->backlight_on();
}
#pragma GCC diagnostic pop
