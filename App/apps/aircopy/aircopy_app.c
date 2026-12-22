/* Copyright 2026 Armel F4HWN
 * Licensed under the Apache License, Version 2.0.
 *
 * AirCopy overlay root: setup, leaf switching and persistent transfer state.
 * The ready UI and transfer phases live in separate leaves; a full-Flash
 * receiver may overwrite the app pool after its self-contained leaf is loaded.
 */

#include <stddef.h>
#include "aircopy.h"
#include "aircopy_assets.h"

#define AC_LEAF_UI         0u
#define AC_LEAF_AIR_RX_HASH   1u
#define AC_LEAF_AIR_RX_DATA   2u
#define AC_LEAF_AIR_TX        3u
#define AC_LEAF_CABLE_RX_HASH 4u
#define AC_LEAF_CABLE_RX_DATA 5u
#define AC_LEAF_CABLE_TX      6u
#define AC_LEAF_FLASH_RX      7u
#define AC_LEAF_FLASH_TX      8u

aircopy_ctx_t g_aircopy;
#define A (g_aircopy.api)
#define TXT(offset) (g_aircopy.ui + (offset))

static uint32_t aircopy_total(uint8_t selection)
{
    if (selection < AC_BANKS) return AC_BANK_BLOCKS;
    if (selection == AC_BANKS) return AC_SETTINGS_BLOCKS;
    if (selection < AC_FLASH_SELECTION) return AC_ALL_BLOCKS;
    return AC_FLASH_SECTORS(&g_aircopy);
}

void aircopy_draw(void)
{
    if (!g_aircopy.ui_suspended && g_aircopy.draw != NULL)
        g_aircopy.draw();
}

static char *transfer_put_u32(char *out, uint32_t value)
{
    out = A->append_u32(out, value);
    *out = '\0';
    return out;
}

static void transfer_selection(const char *range)
{
    const char *const role = TXT(T_ROLE + g_aircopy.role * T_ROLE_STRIDE);
    const char *const link = TXT(T_LINK + g_aircopy.link * T_LINK_STRIDE);
    A->print_inverse(role, 2u, 5u, false, true, 10u);
    A->print_inverse(link, 15u, 5u, false, true,
                     g_aircopy.link == AC_LINK_AIR ? 27u : 31u);
    A->print_normal(TXT(g_aircopy.link == AC_LINK_AIR ? T_AIR_FREQ : T_UART),
                    g_aircopy.link == AC_LINK_AIR ? 63u : 49u, 0u, 6u);
    A->print_inverse(range, 2u, 6u, false, true,
                     (uint8_t)(2u + (uint8_t)g_aircopy.ui[
                         RANGE_WIDTH + g_aircopy.selection]));
}

static void transfer_progress_text(char *text)
{
    char *p = text;
    uint32_t done = g_aircopy.done;
    if (done > g_aircopy.total) done = g_aircopy.total;
    const uint32_t percent = g_aircopy.total == 0u ? 0u :
        (uint32_t)(A->uidivmod(done * 10000u, g_aircopy.total) & 0xFFFFFFFFu);
    const uint64_t qr = A->uidivmod(percent, 100u);
    if ((uint32_t)qr < 10u) *p++ = '0';
    p = transfer_put_u32(p, (uint32_t)qr);
    *p++ = '.';
    if ((uint32_t)(qr >> 32) < 10u) *p++ = '0';
    p = transfer_put_u32(p, (uint32_t)(qr >> 32));
    *p++ = '%';
    *p = '\0';
}

/* The transfer screen is resident once, rather than duplicated in every
 * protocol leaf.  Besides saving code pages, this leaves each paged worker's
 * window for the radio/serial and Flash state machines. */
void aircopy_transfer_draw(void)
{
    char text[24];
    const char *const range = TXT(T_RANGE +
                                  g_aircopy.selection * T_RANGE_STRIDE);
    const char *message = TXT(T_STATUS +
                              g_aircopy.status * T_STATUS_STRIDE);
    if (g_aircopy.reboot_required)
        message = TXT(g_aircopy.status == AC_TRANSFER ? T_NO_POWER
                      : g_aircopy.status != AC_REBOOT ? T_INCOMPLETE
                      : g_aircopy.selection == AC_FLASH_SELECTION
                          ? T_FLASH_REPLACED : T_SETTINGS_UPDATED);

    A->display_clear();
    A->status_clear();
    A->print_inverse(TXT(T_TITLE), 2u, 0u, true, true, 30u);
    A->draw_battery();

    uint8_t message_len = 0u;
    while (message[message_len] != '\0') message_len++;
    const uint8_t message_x = (uint8_t)((128u - message_len * 4u) / 2u);
    A->print_inverse(message, message_x, 0u, false, true,
                     (uint8_t)(message_x + message_len * 4u));

    transfer_progress_text(text);
    A->print_string(text, 0u, 127u, 1u, 10u);
    if (g_aircopy.errors != 0u) {
        char *p = text;
        *p++ = g_aircopy.role == AC_ROLE_RX ? 'E' : 'R';
        *p++ = g_aircopy.role == AC_ROLE_RX ? 'R' : 'T';
        *p++ = ' ';
        p = transfer_put_u32(p, g_aircopy.errors);
        const uint8_t width = (uint8_t)(p - text) * 4u;
        A->print_inverse(text, (uint8_t)(126u - width), 2u,
                         false, true, 126u);
    }

    uint32_t done = g_aircopy.done;
    if (done > g_aircopy.total) done = g_aircopy.total;
    uint32_t filled = 0u;
    if (g_aircopy.total != 0u)
        filled = (uint32_t)(A->uidivmod(
            done * AC_BAR_WIDTH + g_aircopy.total - 1u,
            g_aircopy.total) & 0xFFFFFFFFu);
    A->fb[3][1] = 0x3Cu;
    A->fb[3][2] = 0x42u;
    A->fb[3][3] = 0x81u;
    static const uint8_t hatch[3] = { 0xA5u, 0x89u, 0x91u };
    uint8_t hatch_index = 0u;
    for (uint8_t col = 0u; col < AC_BAR_WIDTH; col++) {
        A->fb[3][col + 4u] = col >= filled ? 0x81u
            : (g_aircopy.copied_pixels[col / 8u] & (1u << (col % 8u)))
                ? 0xBDu : hatch[hatch_index];
        if (++hatch_index == 3u) hatch_index = 0u;
    }
    for (uint8_t col = 0u; col < filled; col++) {
        if (A->fb[3][col + 4u] != 0xBDu) continue;
        if (col > 0u && A->fb[3][col + 3u] != 0xBDu)
            A->fb[3][col + 3u] = 0x81u;
        if (col + 1u < filled && A->fb[3][col + 5u] != 0xBDu)
            A->fb[3][col + 5u] = 0x81u;
    }
    A->fb[3][124] = 0x81u;
    A->fb[3][125] = 0x42u;
    A->fb[3][126] = 0x3Cu;

    transfer_selection(range);
    A->blit_status();
    A->blit_full();
}

/* A transfer leaf cannot jump into the setup leaf which will replace it.
 * Return to the root first, then either restart after a successful full clone
 * or load the UI and make the next EXIT leave through the ready-screen map. */
static void show_setup(void)
{
    /* A successful full clone has deliberately replaced persistent external
     * state. EXIT applies it immediately instead of returning to options that
     * still reflect the pre-clone resident state. If an older local firmware
     * rejects the operation, retain the normal setup fallback. */
    if (g_aircopy.selection == AC_FLASH_SELECTION &&
        g_aircopy.status == AC_REBOOT)
        (void)A->flash_ctl(APP_FLASH_RESTART, 0u, NULL, 0u);
    if (!A->leaf_load(AC_LEAF_UI)) {
        g_aircopy.status = AC_FAILED;
        g_aircopy.dirty = true;
        return;
    }
    g_aircopy.ui_suspended = false;
    g_aircopy.draw = aircopy_ui_draw;
    g_aircopy.status = AC_READY;
    g_aircopy.dirty = true;
}

static bool receive_normal(void)
{
    aircopy_normal_rx_t state;
    state.pending = 0u;
    state.last_mask = 0u;
    state.next_group = 0u;
    state.group_start = 0u;
    state.last_data = 0xFFFFu;
    state.count = 0u;
    state.last_data_count = 0u;
    state.group_seen = false;
    state.finished = false;
    const uint8_t hash = g_aircopy.link == AC_LINK_AIR
                       ? AC_LEAF_AIR_RX_HASH : AC_LEAF_CABLE_RX_HASH;
    const uint8_t data = hash + 1u;
    while (!state.finished) {
        g_aircopy.draw = NULL;
        if (!A->leaf_load(hash) ||
            !(g_aircopy.link == AC_LINK_AIR
              ? aircopy_transfer_air_rx_hash(&g_aircopy, &state)
              : aircopy_transfer_cable_rx_hash(&g_aircopy, &state)))
            return false;
        if (state.pending != 0u) {
            g_aircopy.draw = NULL;
            if (!A->leaf_load(data) ||
                !(g_aircopy.link == AC_LINK_AIR
                  ? aircopy_transfer_air_rx_data(&g_aircopy, &state)
                  : aircopy_transfer_cable_rx_data(&g_aircopy, &state)))
                return false;
        }
    }
    return true;
}

static void start_transfer(void)
{
    g_aircopy.setup_requested = false;
    /* A previous completed/failed job may have requested a reboot.  It remains
     * visible on that result screen, but selecting a new job starts a fresh
     * transfer state. */
    g_aircopy.reboot_required = false;
    g_aircopy.ui_suspended = false;
    g_aircopy.status = AC_TRANSFER;
    g_aircopy.done = 0u;
    g_aircopy.total = aircopy_total(g_aircopy.selection);
    g_aircopy.errors = 0u;
    for (uint8_t i = 0u; i < AC_BAR_BYTES; i++)
        g_aircopy.copied_pixels[i] = 0u;
    g_aircopy.dirty = true;
    bool ok;
    if (g_aircopy.role == AC_ROLE_RX &&
        g_aircopy.selection != AC_FLASH_SELECTION) {
        ok = receive_normal();
    } else {
        const uint8_t leaf = g_aircopy.selection == AC_FLASH_SELECTION
                           ? AC_LEAF_FLASH_RX + g_aircopy.role
                           : g_aircopy.link == AC_LINK_AIR
                               ? AC_LEAF_AIR_TX : AC_LEAF_CABLE_TX;
        g_aircopy.draw = NULL;
        if (!A->leaf_load(leaf)) {
            ok = false;
        } else {
            ok = leaf == AC_LEAF_AIR_TX
               ? aircopy_transfer_air_tx(&g_aircopy)
               : leaf == AC_LEAF_CABLE_TX
                   ? aircopy_transfer_cable_tx(&g_aircopy)
                   : leaf == AC_LEAF_FLASH_RX
                       ? aircopy_transfer_flash_rx(&g_aircopy)
                       : aircopy_transfer_flash_tx(&g_aircopy);
        }
    }
    if (g_aircopy.reboot_required)
        g_aircopy.status = ok ? AC_REBOOT : AC_FAILED;
    else if (ok)
        g_aircopy.status = AC_COMPLETE;
    else if (g_aircopy.status != AC_CANCELLED)
        g_aircopy.status = AC_FAILED;
    g_aircopy.dirty = true;
    if (g_aircopy.setup_requested) {
        g_aircopy.setup_requested = false;
        show_setup();
    }
}

__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *api)
{
    char ui[UI_SIZE] __attribute__((aligned(4)));
    uint16_t frame[AC_FRAME_WORDS];
    g_aircopy.api = api;
    g_aircopy.frame = frame;
    g_aircopy.ui = ui;
    if (api->asset_read(0u, ui, sizeof(ui)) != sizeof(ui))
        return;
    g_aircopy.running = true;
    g_aircopy.dirty = true;
    g_aircopy.status = AC_READY;
    /* The loader clears the complete 4 KiB overlay before copying the root:
     * RX/AIR/range 1 and every false/NULL runtime flag are already zero. */
    if (api->beam_prepare == NULL || api->flash_ctl == NULL ||
        api->serial_ctl == NULL ||
        api->flash_ctl(APP_FLASH_INFO, 0u, &g_aircopy.flash,
                       sizeof(g_aircopy.flash)) != APP_FLASH_OK) {
        g_aircopy.status = AC_FAILED;
    } else {
        /* Reuse the resident BEAM bridge's temporary VFO: it is the former
         * Service AirCopy setup (434.50000 MHz, narrow, LOW1), and the loader
         * restores the user's VFO after the overlay returns. */
        api->beam_prepare();
    }
    if (!api->leaf_load(AC_LEAF_UI))
        return;
    g_aircopy.draw = aircopy_ui_draw;
    A->backlight_on();

    uint8_t previous = APP_KEY_INVALID;
    uint8_t battery = 0u;
    while (g_aircopy.running) {
        uint8_t key = A->get_key();
        if (key == APP_KEY_SAVER || key == APP_KEY_WAKE) {
            previous = APP_KEY_INVALID;
            if (key == APP_KEY_WAKE) g_aircopy.dirty = true;
        } else {
            if (key != previous && key != APP_KEY_INVALID) {
                A->backlight_on();
                if (g_aircopy.status == AC_READY ||
                    g_aircopy.status == AC_CONFIRM) {
                    if (aircopy_ui_key(key)) {
                        start_transfer();
                        /* RX may have consumed EXIT in its final ACK linger. */
                        key = A->get_key();
                    }
                } else if (key == APP_KEY_EXIT)
                    show_setup();
            }
            previous = key;
        }
        if (g_aircopy.dirty) { aircopy_draw(); g_aircopy.dirty = false; }
        A->delay_ms(10u);
        A->backlight_update();
        if (++battery >= 50u) {
            battery = 0u;
            A->battery_sample();
            g_aircopy.dirty = true;
        }
    }
}
