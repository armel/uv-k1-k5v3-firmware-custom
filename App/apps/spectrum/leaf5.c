/* LIFE leaf: start-up (defaults, settings, radio set-up), settings save and
 * radio register save/restore. */
#include "spectrum_app.h"

#define CFG_MAGIC 0x5053u
typedef struct {
    uint16_t magic;
    uint8_t packed;
    uint8_t flags;
    uint8_t db_code;
    uint8_t trigger;
    uint16_t reserved;
} config_t;

static void save(spectrum_state_t *s)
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
}

static const uint8_t reg_id[SP_REGISTER_COUNT] = {
    0x30u, 0x37u, 0x3Du, 0x43u, 0x47u, 0x48u, 0x7Eu,
};

static void apply_old(spectrum_state_t *s, const uint8_t old[8])
{
    uint8_t step = (uint8_t)((old[0] >> 4) & 0x0Fu);
    uint8_t count = (uint8_t)((old[0] >> 2) & 3u);
    uint8_t bw = (uint8_t)(old[0] & 3u);
    uint8_t sensitivity = (uint8_t)((old[1] >> 1) & 3u);
    if (step < 15u) s->settings.step_index = step;
    if (count < 4u) s->settings.step_count = count;
    if (bw < 3u) s->settings.listen_bw = bw;
    s->settings.manual = old[1] & 1u;
    if (sensitivity < SP_AUTO_COUNT) s->settings.sensitivity = sensitivity;
    if (old[2] <= 28u) s->settings.db_max = (int16_t)((int16_t)old[2] * 5 - 130);
    s->settings.trigger = old[3] == 0xFFu ? SP_RSSI_INVALID : old[3];
}

bool sp_life(spectrum_state_t *s, bool entering)
{
    const app_api_t *const a = s->A;
    if (!entering) {
        save(s);
        for (uint8_t i = 0; i < SP_REGISTER_COUNT; i++)
            a->bk_write(reg_id[i], s->saved_regs[i]);
        return true;
    }

    if (a->radio_ctl(APP_RADIO_INFO, 0u, &s->radio) != 0) return false;

    /* The resident analyser's defaults; state is zeroed by app_main. */
    s->settings.step_index = 12u;                 /* 25 kHz     */
    s->settings.step_count = 1u;                  /* 64 samples */
    s->settings.modulation = s->radio.modulation;
    s->settings.trigger = SP_RSSI_INVALID;
    s->settings.sensitivity = SP_AUTO_NORMAL;
    s->settings.backlight = s->radio.backlight_time != 0u;
    s->settings.move_step = 80000u;
    s->scan_from_left = true; s->key_prev = APP_KEY_INVALID;
    s->listen_prev = SP_RSSI_INVALID; s->auto_floor = SP_RSSI_INVALID;

    for (uint8_t i = 0; i < SP_REGISTER_COUNT; i++)
        s->saved_regs[i] = a->bk_read(reg_id[i]);

    config_t c;
    a->cfg_load((uint8_t *)&c, sizeof(c));
    if (c.magic == CFG_MAGIC) {
        const uint8_t step = (uint8_t)(c.packed >> 4);
        const uint8_t count = (uint8_t)((c.packed >> 2) & 3u);
        const uint8_t bw = c.packed & 3u;
        const uint8_t sensitivity = (uint8_t)((c.flags >> 1) & 3u);
        if (step < 15u) s->settings.step_index = step;
        if (count < 4u) s->settings.step_count = count;
        if (bw < 3u) s->settings.listen_bw = bw;
        s->settings.manual = c.flags & 1u;
        if (sensitivity < SP_AUTO_COUNT) s->settings.sensitivity = sensitivity;
        if (c.db_code <= 28u) s->settings.db_max = (int16_t)((int16_t)c.db_code * 5 - 130);
        s->settings.trigger = c.trigger == 0xFFu ? SP_RSSI_INVALID : c.trigger;
    } else {
        uint8_t old[8];
        sp_memset(old, 0xFFu, sizeof(old));
        if (a->sys_storage_read)
            a->sys_storage_read(0x00A148u, old, sizeof(old));
        if (!(old[0] == 0xFFu && old[1] == 0xFFu &&
              old[2] == 0xFFu && old[3] == 0xFFu))
            apply_old(s, old);
        save(s);
    }

    /* APP_RunSpectrum: the dB window restarts at RearmRuntimeState's (the
     * saved dbMax is not used, as in the resident analyser); the sweep is
     * centred on the VFO, or starts the scan range. */
    s->settings.db_min = -128; s->settings.db_max = -97;
    const uint32_t rx = a->rx_freq();
    s->initial_f = rx;
    s->current_f = s->radio.scan_start ? s->radio.scan_start
                 : rx - (uint32_t)(sp_steps() / 2u) * sp_step();

    /* Same order as APP_RunSpectrum: RX off first (from on), then the VFO's
     * modulation and the listening filter. The filter's REG_43 then stays for
     * the first sweep, and an AM profile set by the modulation is kept. */
    s->listening = true; sp_toggle_rx(false);
    (void)a->radio_ctl(APP_RADIO_MODULATION, s->settings.modulation, NULL);
    (void)a->radio_ctl(APP_RADIO_FILTER, s->settings.listen_bw, NULL);

    sp_memset(s->peak_y, SP_PEAK_NONE, sizeof(s->peak_y));
    s->running = true; s->new_scan = s->rearm_scan = true;
    sp_text_changed();
    a->backlight_on();
    return true;
}
