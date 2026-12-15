/* Copyright 2026 Armel F4HWN
 * https://github.com/armel
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 *     Unless required by applicable law or agreed to in writing, software
 *     distributed under the License is distributed on an "AS IS" BASIS,
 *     WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *     See the License for the specific language governing permissions and
 *     limitations under the License.
 */

#include "apps/app_overlay.h"

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS

#include <string.h>
#include "apps/app_menu.h"
#include "app/app.h"
#include "app/uart.h"
#include "driver/backlight.h"
#include "driver/st7565.h"
#include "driver/keyboard.h"
#include "driver/system.h"
#include "scheduler.h"
#include "ui/helper.h"
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
#include "k5viewer.h"
#endif

/* "F4HWN APPS" banner and the same thin separator used by the multiboot
 * selector.  Bit 3 leaves room for the selected-row capsule's top edge. */
static void app_status_bar(void)
{
    char text[UI_TEXT_SIZE];

    UI_StatusClear();
    UI_LoadText(text, sizeof(text), UI_TEXT_APP_TITLE);
    GUI_DisplaySmallestInverse(text, 44, 0, true, true, 84);

    for (uint8_t x = 2u; x < LCD_WIDTH - 2u; x++)
        gFrameBuffer[0][x] |= 0x08u;
}

/* Fixed selection capsule around the primary information (the app name).
 * The logical 001..080 index stays in the normal font; size is 3x5 metadata. */
#define APP_NAME_BOX_START 24u
#define APP_NAME_BOX_END   105u
#define APP_NAME_TEXT_X    26u
#define APP_NAME_TEXT_MAX  ((APP_NAME_BOX_END - APP_NAME_TEXT_X) / 7u)

static void app_invert_name(uint8_t line)
{
    gFrameBuffer[line][APP_NAME_BOX_START] ^= 0x7Fu;
    for (uint8_t x = APP_NAME_BOX_START + 1u; x < APP_NAME_BOX_END; x++)
    {
        gFrameBuffer[line][x]      ^= 0xFFu;
        gFrameBuffer[line - 1u][x] ^= 0x80u;
    }
    gFrameBuffer[line][APP_NAME_BOX_END] ^= 0x7Fu;
}

/* UP / DOWN repeat while held: 10 ms units before the first repeat and between
 * the next ones (the debounce and the redraw add ~45 ms to each). */
#define APP_KEY_REPEAT_FIRST 40u
#define APP_KEY_REPEAT_NEXT  5u

/* Debounced blocking key read, then wait for release (mirrors mb_get_key).
 * UP and DOWN held past the repeat delay are returned without waiting for the
 * release, again and again: a held key scrolls the list. The release that ends
 * such a hold returns nothing. */
static KEY_Code_t app_get_key(uint32_t *pressed_at)
{
    static bool held;   /* the last key was returned by the repeat delay */
#if defined(ENABLE_UART) || defined(ENABLE_USB)
    const uint8_t slot_revision = APP_SlotRevision();
#endif

    for (;;)
    {
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
        /* APP_MenuOpen() is modal and does not return to APP_Update(). Keep
         * serial key injection and the viewer connection alive while waiting. */
        K5VIEWER_ParseInput();
#endif
#if defined(ENABLE_UART) || defined(ENABLE_USB)
        UART_ServiceCommands();
        if (APP_SlotRevision() != slot_revision)
            return KEY_INVALID;
#endif
        APP_ModalBacklightTick(true);

        if (APP_IsScreenSaverDisplayed())
        {
            if (KEYBOARD_GetKey() != KEY_INVALID)
            {
                APP_ModalScreenSaverExit();
                BACKLIGHT_TurnOn();
                APP_WaitKeyRelease();
                return KEY_INVALID;
            }

            SYSTEM_DelayMs(10);
            continue;
        }

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
        K5VIEWER_Update(false);
#endif
        KEY_Code_t key = KEYBOARD_Poll();
        if (key != KEY_INVALID)
        {
            SYSTEM_DelayMs(30);
            if (KEYBOARD_Poll() == key)
            {
                BACKLIGHT_TurnOn();
                /* Date the accepted press, not its eventual release. */
                if (pressed_at)
                    *pressed_at = SCHEDULER_GetTick10ms();
                uint8_t wait = 0u;       /* 0: no repeat, wait for the release */
                if (key == KEY_UP || key == KEY_DOWN)
                    wait = held ? APP_KEY_REPEAT_NEXT : APP_KEY_REPEAT_FIRST;
                while (KEYBOARD_Poll() != KEY_INVALID)
                {
                    SYSTEM_DelayMs(10);
                    APP_ModalBacklightTick(false);
                    if (wait && --wait == 0u)
                    {
                        held = true;
                        return key;
                    }
                }
                if (held)
                    continue;            /* end of a hold: reset by the idle poll below */
                return key;
            }
        }
        else
            held = false;
        SYSTEM_DelayMs(10);
    }
}

static void app_copy(char *dst, uint8_t cap, const char *src, uint8_t src_cap)
{
    uint8_t n = 0;
    while (n + 1u < cap && n < src_cap && src[n])
    {
        dst[n] = src[n];
        n++;
    }
    dst[n] = '\0';
}

/* Display the code payload rounded up to 0.1 KiB, so the compact value never
 * understates the space occupied by the app.  The tiny secondary value uses
 * only "K"; a paged app of 10 KiB or more is shown as whole KiB ("12K"), up
 * to 99 KiB. */
static void app_format_size(char out[6], uint32_t bytes)
{
    if (bytes > 99u * 1024u)
    {
        memcpy(out, "--K", 4u);
        return;
    }

    const uint16_t tenths = (uint16_t)((bytes * 10u + 1023u) / 1024u);
    if (tenths >= 100u)
    {
        const uint8_t kib = (uint8_t)((tenths + 9u) / 10u);
        out[0] = (char)('0' + kib / 10u);
        out[1] = (char)('0' + kib % 10u);
        memcpy(out + 2, "K", 2u);
        return;
    }
    out[0] = (char)('0' + tenths / 10u);
    out[1] = '.';
    out[2] = (char)('0' + tenths % 10u);
    out[3] = 'K';
    out[4] = '\0';
}

/* Human-readable action for an APP_LaunchOverlay / APP_ValidateSlot failure. */
static UI_Text_t app_err_text(const app_header_t *header, uint8_t rc)
{
    switch (rc)
    {
        case APP_ERR_SLOT:          return UI_TEXT_BAD_SLOT;
        case APP_ERR_MAGIC:         return UI_TEXT_NO_APP;
        case APP_ERR_ABI:
            /* api_min == 0 also identifies pre-reset development blobs whose
             * former uint16_t ABI value occupies these two bytes. */
            if (header->api_min == 0u || header->abi_major < APP_ABI_MAJOR)
                return UI_TEXT_UPDATE_APP;
            return UI_TEXT_UPDATE_FIRMWARE;
        case APP_ERR_NOT_COMMITTED: return UI_TEXT_REINSTALL_APP;
        case APP_ERR_SIZE:          return UI_TEXT_UPDATE_APP;
        case APP_ERR_CRC:           return UI_TEXT_REINSTALL_APP;
        case APP_ERR_VMA:           return UI_TEXT_UPDATE_APP;
        case APP_ERR_AUTH:          return UI_TEXT_AUTH;
        case APP_ERR_CAP:           return UI_TEXT_NOT_SUPPORTED;
        default:                    return UI_TEXT_ERROR;
    }
}

/* A launch failed: name the app and the action to take, then wait for a key. Without this
 * an incompatible app would silently "do nothing" when selected. */
static void app_show_error(const app_header_t *header, uint8_t rc)
{
    char nm[19];
    char text[UI_TEXT_SIZE];
    app_copy(nm, sizeof(nm), header->name, APP_NAME_LEN);

    UI_DisplayClear();
    UI_StatusClear();
    UI_LoadText(text, sizeof(text), UI_TEXT_APP_ERROR);
    GUI_DisplaySmallestInverse(text, 46, 0, true, true, 82);
    UI_PrintStringSmallNormal(nm, 2, 0, 2);                 /* which app */
    UI_LoadText(text, sizeof(text), app_err_text(header, rc));
    UI_PrintStringSmallNormal(text, 2, 0, 4);               /* action */
    UI_LoadText(text, sizeof(text), UI_TEXT_PRESS_ANY_KEY);
    UI_PrintStringSmallNormal(text, 2, 0, 6);
    ST7565_BlitStatusLine();
    ST7565_BlitFullScreen();

    app_get_key(NULL);   /* blocking: dismiss on any key */
}

/* Five visible apps; line 0 holds the separator and line 6 the key hints. */
#define APP_MENU_ROWS 5u
#define APP_MENU_SLOT_COUNT APP_SLOT_COUNT
#define APP_MENU_DIGIT_TIMEOUT 100u  /* 10 ms ticks: one second */

_Static_assert(APP_MENU_SLOT_COUNT <= APP_SLOT_COUNT,
               "APP_MENU_SLOT_COUNT exceeds the physical app slot count");
_Static_assert(APP_MENU_SLOT_COUNT <= UINT8_MAX,
               "app menu slot indexes exceed uint8_t");

static uint8_t app_find_slot(const uint8_t slots[APP_MENU_SLOT_COUNT],
                             uint8_t count, uint8_t slot);

static uint8_t app_scan_slots(uint8_t slots[APP_MENU_SLOT_COUNT])
{
    memset(slots, APP_ORDER_NONE, APP_MENU_SLOT_COUNT);

    /* First place every valid persistent order. A duplicate keeps the lower
     * physical slot; the second pass appends the other app deterministically. */
    for (uint8_t slot = 0; slot < APP_MENU_SLOT_COUNT; slot++)
    {
        app_header_t hdr;
        if (APP_SlotInfo(slot, &hdr) == APP_OK &&
            (hdr.flags & APP_FLAG_COMMITTED))
        {
            const uint8_t order = APP_SlotOrder(slot);
            if (order < APP_MENU_SLOT_COUNT && slots[order] == APP_ORDER_NONE)
                slots[order] = slot;
        }
    }

    for (uint8_t slot = 0; slot < APP_MENU_SLOT_COUNT; slot++)
    {
        app_header_t hdr;
        if (APP_SlotInfo(slot, &hdr) != APP_OK ||
            !(hdr.flags & APP_FLAG_COMMITTED) ||
            app_find_slot(slots, APP_MENU_SLOT_COUNT, slot) < APP_MENU_SLOT_COUNT)
            continue;
        uint8_t free_order = 0u;
        while (free_order < APP_MENU_SLOT_COUNT && slots[free_order] != APP_ORDER_NONE)
            free_order++;
        if (free_order < APP_MENU_SLOT_COUNT)
            slots[free_order] = slot;
    }

    uint8_t count = 0u;
    for (uint8_t order = 0u; order < APP_MENU_SLOT_COUNT; order++)
        if (slots[order] != APP_ORDER_NONE)
            slots[count++] = slots[order];
    return count;
}

static uint8_t app_find_slot(const uint8_t slots[APP_MENU_SLOT_COUNT],
                             uint8_t count, uint8_t slot)
{
    for (uint8_t index = 0; index < count; index++)
    {
        if (slots[index] == slot)
            return index;
    }
    return count;
}

void APP_MenuOpen(uint8_t run_slot)
{
    APP_ModalScreenSaverExit();
    BACKLIGHT_TurnOn();

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    /* Detach the modal selector from the key state that triggered F+7. The
     * normal K5Viewer updater suppresses frames while a key is held; without
     * clearing this stale state, the selector could never publish its first
     * frame to the viewer. */
    gKeyReading0 = KEY_INVALID;
    gKeyReading1 = KEY_INVALID;
#endif

    /* Slots are header pages of the app pool; the launcher exposes only the
     * persistent logical order, whatever pages each app takes. */
    uint8_t installed_slots[APP_MENU_SLOT_COUNT];
    uint8_t slot_revision = APP_SlotRevision();
    uint8_t installed_count = app_scan_slots(installed_slots);

    /* Remember the physical slot across menu openings, even when gaps exist. */
    static uint8_t selected_slot = 0u;
    if (run_slot < APP_SLOT_COUNT)
        selected_slot = run_slot;
    uint8_t sel = app_find_slot(installed_slots, installed_count, selected_slot);
    bool run = sel < installed_count && selected_slot == run_slot;
    if (sel >= installed_count)
        sel = 0u;
    uint8_t top = sel >= APP_MENU_ROWS ? (uint8_t)(sel - APP_MENU_ROWS + 1u) : 0u;
    if (installed_count > 0u)
        selected_slot = installed_slots[sel];
    /* Right column: the code size, or the version after KEY_STAR. Kept across
     * menu openings, back to the size at power-on. */
    static bool show_version = false;
    uint16_t digit_value = 0u;
    uint8_t digit_count = 0u;
    uint32_t digit_tick = 0u;
    APP_WaitKeyRelease();

    for (;;)
    {
        const uint8_t current_revision = APP_SlotRevision();
        if (current_revision != slot_revision)
        {
            digit_count = 0u;
            const uint8_t previous_index = sel;
            const uint8_t previous_slot = installed_count > 0u
                ? installed_slots[sel]
                : selected_slot;
            installed_count = app_scan_slots(installed_slots);
            sel = app_find_slot(installed_slots, installed_count, previous_slot);
            if (sel >= installed_count)
                sel = installed_count == 0u
                    ? 0u
                    : (previous_index < installed_count ? previous_index
                                                        : (uint8_t)(installed_count - 1u));
            if (installed_count == 0u)
                top = 0u;
            else
            {
                selected_slot = installed_slots[sel];
                top = sel >= APP_MENU_ROWS
                    ? (uint8_t)(sel - APP_MENU_ROWS + 1u)
                    : 0u;
            }
            slot_revision = current_revision;
        }

        uint32_t key_tick = 0u;
        KEY_Code_t key = KEY_MENU;
        /* Power-on resume: straight into the app, as MENU would; the menu is
         * only drawn once the app has returned. */
        if (run)
            goto run_app;

        UI_DisplayClear();
        app_status_bar();   /* also wipes the VFO status line (DW, battery, ...) */

        if (installed_count == 0u)
        {
            char text[UI_TEXT_SIZE];
            UI_LoadText(text, sizeof(text), UI_TEXT_NO_APPS);
            UI_PrintStringSmallNormal(text, 0, LCD_WIDTH - 1u, 3);
        }
        else
        {
            /* Slide [top, top+APP_MENU_ROWS) so it contains the selected app. */
            if (sel < top)
                top = sel;
            else if (sel >= (uint8_t)(top + APP_MENU_ROWS))
                top = (uint8_t)(sel - APP_MENU_ROWS + 1u);

            for (uint8_t index = top;
                 index < installed_count && (uint8_t)(index - top) < APP_MENU_ROWS;
                 index++)
            {
                const uint8_t slot = installed_slots[index];
                const uint8_t visible_number = (uint8_t)(index + 1u);
                const uint8_t fbLine = (uint8_t)(index - top + 1u);
                char number[4];
                /* Keep the final 7-pixel cell entirely before the capsule's
                 * right edge; UI_PrintStringSmallNormal() does not clip. */
                char name[APP_NAME_TEXT_MAX + 1u];
                char size[6];

                /* This is the logical list position, never the physical slot. */
                number[0] = (char)('0' + visible_number / 100u);
                number[1] = (char)('0' + visible_number / 10u % 10u);
                number[2] = (char)('0' + visible_number % 10u);
                number[3] = '\0';

                UI_PrintStringSmallNormal(number, 2u, 0, fbLine);
                app_header_t hdr;
                APP_SlotInfo(slot, &hdr);
                app_copy(name, sizeof(name), hdr.name, APP_NAME_LEN);
                if (show_version)
                {   /* "v1.5": as wide as a size, so a long version is cut */
                    size[0] = 'v';
                    app_copy(size + 1, sizeof(size) - 1u, hdr.version, APP_VERSION_LEN);
                }
                else
                    app_format_size(size, hdr.code_size);
                UI_PrintStringSmallNormal(name, APP_NAME_TEXT_X, 0, fbLine);
                GUI_DisplaySmallest(size,
                                    (uint8_t)(LCD_WIDTH - 2u - strlen(size) * 4u),
                                    (uint8_t)(fbLine * 8u + 2u), false, true);

                if (index == sel)
                    app_invert_name(fbLine);
            }
        }

        UI_DrawMenuKeyHints(installed_count > 0u ? "RUN" : "", "QUIT");

        ST7565_BlitStatusLine();
        ST7565_BlitFullScreen();
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
        K5VIEWER_Update(false);
#endif

        key = app_get_key(&key_tick);
run_app:
        run = false;
        if (key > KEY_9)
            digit_count = 0u;
        if (key == KEY_EXIT)
            return;

        switch (key)
        {
            case KEY_0 ... KEY_9:
            {
                const uint32_t now = key_tick;
                const bool append = digit_count > 0u && digit_count < 3u &&
                    (uint32_t)(now - digit_tick) < APP_MENU_DIGIT_TIMEOUT;
                uint16_t number = append
                    ? (uint16_t)(digit_value * 10u + (uint8_t)key)
                    : (uint8_t)key;
                uint8_t count = append ? (uint8_t)(digit_count + 1u) : 1u;
                if (number > APP_MENU_SLOT_COUNT)
                {
                    number = (uint8_t)key;
                    count = 1u;
                }
                digit_value = number;
                digit_count = count;
                digit_tick = now;
                if (number > 0u && number <= installed_count)
                    sel = (uint8_t)(number - 1u);
                if (digit_count >= 3u || number * 10u > installed_count)
                    digit_count = 0u;
                break;
            }
            case KEY_UP:
                if (installed_count > 0u)
                    sel = sel == 0u ? (uint8_t)(installed_count - 1u)
                                   : (uint8_t)(sel - 1u);
                break;
            case KEY_DOWN:
                if (installed_count > 0u)
                    sel = (uint8_t)((sel + 1u) % installed_count);
                break;
            case KEY_STAR:
                show_version = !show_version;
                break;
            case KEY_MENU:
            {
                if (installed_count == 0u)
                    break;

                const uint8_t rc = APP_LaunchOverlay(installed_slots[sel]);  /* runs until the app exits */
                /* The last app of a hand-off chain, not always the selected one:
                 * a target that failed is named, and the app that ended the
                 * chain picks the screen to return to. */
                app_header_t hdr;
                APP_SlotInfo(gAppLastSlot, &hdr);
                if (rc != APP_OK && rc != APP_CHAIN_ABORTED)
                    app_show_error(&hdr, rc);               /* no longer silent */
                APP_WaitKeyRelease();
                /* Radio apps (BEAM, ...) hand back straight to the radio screen. */
                if (rc == APP_OK && ((hdr.flags & APP_FLAG_EXIT_TO_MAIN) | gAppVfoExit)) {
                    gAppVfoExit = false;
                    return;
                }
                break;
            }
            default:
                break;
        }

        if (installed_count > 0u)
            selected_slot = installed_slots[sel];
    }
}

#endif /* ENABLE_FEAT_F4HWN_OVERLAY_APPS */
