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
#include "apps/app_config_proxy.h"

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS

#include <string.h>
#include <stddef.h>   /* offsetof */
#include "py32f0xx.h"

#include "driver/bk4819.h"
#include "driver/bk4819-regs.h"
#ifdef ENABLE_FMRADIO
#include "driver/bk1080.h"
#include "app/fm.h"
#endif
#include "driver/gpio.h"
#include "driver/keyboard.h"
#include "driver/mb_flash.h"
#include "driver/py25q16.h"
#include "driver/st7565.h"
#include "driver/system.h"
#include "driver/systick.h"
#include "driver/backlight.h"
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
#include "k5viewer.h"
#endif
#include "app/app.h"
#ifdef ENABLE_SCAN_RANGES
#include "app/chFrScanner.h"
#endif
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG
#include "app/rxtx_log.h"
#endif
#ifdef ENABLE_FEAT_F4HWN_APRS
#include "app/aprs.h"
#include "apps/aprs_profile.h"
#endif
#include "ui/helper.h"
#include "ui/main.h"
#include "ui/status.h"
#include "board.h"
#include "audio.h"
#include "dcs.h"
#include "functions.h"
#include "frequencies.h"
#include "radio.h"
#include "scheduler.h"
#include "helper/battery.h"
#include "settings.h"
#include "misc.h"   /* dBmCorrTable */
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_INFO
#include "version.h"
#include "stack_usage.h"
#endif
#if defined(ENABLE_USB) || defined(ENABLE_UART)
#define APP_SERIAL 1
#include "app/uart.h"
#endif
#ifdef ENABLE_USB
#include "driver/vcp.h"
#endif
#ifdef ENABLE_UART
#include "driver/uart.h"
#endif

_Static_assert(sizeof(app_header_t) == 64u && _Alignof(app_header_t) == 4u,
               "app_header_t must stay 64 bytes with word alignment");
_Static_assert(offsetof(app_header_t, magic) == 0u &&
               offsetof(app_header_t, hdr_version) == 4u &&
               offsetof(app_header_t, abi_major) == 6u &&
               offsetof(app_header_t, api_min) == 7u &&
               offsetof(app_header_t, code_size) == 8u &&
               offsetof(app_header_t, code_crc32) == 12u &&
               offsetof(app_header_t, entry_off) == 16u &&
               offsetof(app_header_t, flags) == 18u &&
               offsetof(app_header_t, name) == 20u &&
               offsetof(app_header_t, version) == 36u &&
               offsetof(app_header_t, link_vma) == 52u &&
               offsetof(app_header_t, required_caps) == 56u &&
               offsetof(app_header_t, asset_size) == 60u &&
               offsetof(app_header_t, asset_crc) == 62u,
               "FAP1 field offsets must match existing apps and host tools");
_Static_assert(sizeof(app_api_t) <= UINT16_MAX, "app_api_t size field overflow");
_Static_assert(APP_ASSET_OFFSET + APP_ASSET_MAX == APP_CODE_OFFSET,
               "assets must end where the code sector starts");
_Static_assert(APP_ASSET_MAX <= APP_OVERLAY_MAX,
               "assets are CRC-checked through the overlay buffer");
_Static_assert(APP_SCREEN_SAVE_LEN == sizeof(gStatusLine) + sizeof(gFrameBuffer),
               "the saved screen is the status line plus the frame buffer");
/* The pool: its low region (the former classic slots), then the free gap and
 * the APRS RX log, then its high region (the former big slots) up to the
 * firmware assets; the Sonic 4K reserve follows those. Every slot's header
 * page is in the low region. */
_Static_assert(APP_POOL_LOW_BASE + APP_POOL_LOW_PAGES * APP_SECTOR_SIZE + APP_APRS_LOG_SIZE <=
               APP_POOL_HIGH_BASE,
               "the pool's low region overlaps the APRS RX log or its high region");
_Static_assert(APP_POOL_HIGH_TOP <= 0x001DE000u,
               "the app pool overlaps the Sonic 4K reserve");
#ifdef ENABLE_FEAT_F4HWN_FW_ASSETS
_Static_assert(APP_POOL_HIGH_TOP == MB_ASSET_REGION_BASE,
               "the app pool ends where the firmware assets start");
#endif
_Static_assert(APP_POOL_PAGES == APP_POOL_LOW_PAGES + APP_POOL_HIGH_PAGES &&
               APP_SLOT_COUNT <= APP_POOL_LOW_PAGES,
               "slots are header pages of the low region");
_Static_assert(APP_CODE_OFFSET == APP_SECTOR_SIZE && APP_OVERLAY_MAX == APP_SECTOR_SIZE,
               "the code starts at logical sector 1; plain code fills one sector");
_Static_assert(sizeof(app_map_t) == 4u + 2u * APP_MAP_MAX &&
               offsetof(app_map_t, count) == 2u && offsetof(app_map_t, page) == 4u &&
               APP_ORDER_OFFSET + 1u <= APP_MAP_OFFSET &&
               APP_MAP_OFFSET + sizeof(app_map_t) <= APP_ASSET_OFFSET &&
               (APP_MAP_OFFSET & 3u) == 0u,
               "the page map lies between the order byte and the assets");
_Static_assert(APP_MAP_MAX <= 0xFFu && APP_POOL_PAGES <= 0xFFFFu &&
               APP_LOG_SECTORS_MAX == APP_FLAG_LOG_MASK >> APP_FLAG_LOG_SHIFT,
               "map counts are bytes, pages 16-bit, the log field holds the maximum");
_Static_assert(sizeof(app_leaf_dir_t) == 20u && sizeof(app_leaf_t) == 12u &&
               offsetof(app_leaf_dir_t, root_off) == 8u &&
               offsetof(app_leaf_dir_t, win_off) == 12u &&
               offsetof(app_leaf_dir_t, count) == 16u &&
               offsetof(app_leaf_t, crc32) == 8u && APP_LEAF_MAX < APP_LEAF_NONE,
               "FLV2 layout must match pack_app.py");

enum {
    APP_AVAILABLE_CAPS = APP_CAP_CFG_PROXY
#ifdef ENABLE_FMRADIO
                       | APP_CAP_FM
#endif
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
                       | APP_CAP_BEAM2
#endif
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_INFO
                       | APP_CAP_SYSINFO
#endif
#ifdef APP_SERIAL
                       | APP_CAP_SERIAL
#endif
#ifdef ENABLE_FEAT_F4HWN_EXT_FLASH_RW
                       | APP_CAP_FLASH_RW
#endif
};

/* Keep the small zero-initialized state together so callbacks can address it
 * from one base. The nonzero RNG seed stays separate to keep this in .bss. */
#define APP_SHORTCUT_COUNT 8u   /* positions used by app_shortcut_index() */
#ifdef ENABLE_FEAT_F4HWN_EXT_FLASH_RW
#define APP_FLASH_OWN_WORDS ((APP_POOL_PAGES + 31u) / 32u)
#endif

static struct {
    uint16_t asset_size;
    uint16_t cfg_target_offset;
    uint32_t cfg_target_magic;
    uint16_t pending_channel;
    uint8_t run_slot;
    uint8_t cfg_len;       /* staged length; 0 = nothing to commit */
    uint8_t cfg_target_slot;
    uint8_t cfg_proxy_len;
    bool cfg_proxy;
    bool allow_screen_saver;
    bool screen_saver_wake;
    bool app_running;      /* overlay workspace currently executes app code */
    bool silent_service;   /* one-shot worker: no UI/backlight/resume journal */
#ifdef ENABLE_FMRADIO
    bool fm_dirty;
#endif
    uint8_t pending_kind;  /* 0 = none, 1 = BEAM/VFO, 2 = memory */
    bool shortcuts_cached;
    uint8_t shortcut_slots[APP_SHORTCUT_COUNT];   /* per position, 0xFF = none */
    /* Hand-off mailbox (RAM only): the slot to launch next, plus one (0 =
     * none); the message, its length and the sender's slot; whether the
     * running app was launched by a hand-off it has not read yet. */
    uint8_t handoff_next;
    uint8_t handoff_len;   /* never above APP_HANDOFF_MAX */
    bool    handoff_unread;
    /* Resume journal: read at power-on (off until then, or for good when its
     * register is locked); a staged config not logged yet. Kept below offset
     * 32, where a byte field costs one load. */
    bool    journal_ready;
    bool    journal_pending;
    uint8_t slot_revision; /* past them: the 7th shortcut position took a byte */
#ifdef APP_SERIAL
    /* Exclusive modal serial ownership: USB counters or the K-plug DMA cursor. */
    uint32_t serial_read_total;
    uint32_t serial_baud;
    uint8_t  serial_evt;
    uint8_t  serial_enum;
    uint8_t  serial_port;
    uint8_t  serial_uart_read;
    bool     serial_used;
#endif
    uint16_t journal_off;  /* next free byte of the journal */
    uint32_t journal_tick; /* when the last config was logged */
    uint8_t handoff_resume; /* slot + 1 whose next launch gets the message back */
    uint8_t cfg_buf[APP_CONFIG_PROXY_MAX];
    /* The sender then the message: one block for the resume journal. */
    uint8_t handoff_from;
    uint8_t handoff_buf[APP_HANDOFF_MAX];
    /* Paged app (API level 5): the leaf in the window (APP_LEAF_NONE: none
     * usable), the leaf count (0: the running app is not paged), the window,
     * and the code area size the leaf table is bounded by. */
    uint8_t  leaf_cur;
    uint8_t  leaf_count;
    uint16_t leaf_win_off;
    uint16_t leaf_win_size;
    /* The running app's storage: the logical sector of its first asset
     * sector (past its code), and its log sectors (APP_FLAG_LOG). */
    uint8_t  asset_sector;
    uint8_t  log_sectors;
    uint32_t leaf_code_size;
    /* MyCall staged by my_call_set, already filtered, committed after the app
     * returns like cfg_save: the app runs from the sector cache that a flash
     * write would reuse. */
    bool     my_call_pending;
    char     my_call_buf[SETTINGS_MY_CALL_LEN + 1];
#ifdef ENABLE_FEAT_F4HWN_EXT_FLASH_RW
    /* Capture the running app's physical pool pages before it may clone Flash. */
    uint32_t flash_owned[APP_FLASH_OWN_WORDS];
#endif
} app_state;
_Static_assert(offsetof(__typeof__(app_state), handoff_buf) ==
               offsetof(__typeof__(app_state), handoff_from) + 1u,
               "the journal logs the hand-off sender and message as one block");

/* A staged VFO or memory makes the Apps menu return to main (app_menu.c). */
bool gAppVfoExit;

/* ---- ABI wrappers: the few resident calls that are not a direct signature match ---- */

static void app_backlight_on(void)
{
    APP_ModalScreenSaverExit();
    BACKLIGHT_TurnOn();
}

static void app_backlight_update(void)
{
    APP_ModalBacklightTick(app_state.allow_screen_saver);
}

static void app_journal_config(void);
#ifdef ENABLE_FEAT_F4HWN_EXT_FLASH_RW
static int32_t app_journal_disarm(void);
#endif

static uint8_t app_get_key(void)
{
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    /* Overlay apps run synchronously outside APP_Update(). Keep serial key
     * injection alive while an app owns the foreground loop. */
    K5VIEWER_ParseInput();
#endif
    /* Every app polls keys: log a config cfg_save held back (see below). */
    app_journal_config();
    const KEY_Code_t key = KEYBOARD_GetKey();

    if (app_state.screen_saver_wake) {
        if (key == KEY_INVALID)
            app_state.screen_saver_wake = false;
        return APP_KEY_INVALID;
    }

    if (!APP_IsScreenSaverDisplayed()) {
        if (key != KEY_INVALID)
            BACKLIGHT_TurnOn();   /* re-arm BLTime on activity, mirrors ProcessKey():
                                     overlay apps bypass the resident key handler, so
                                     the saver would otherwise fire mid-use. */
        return (uint8_t)key;
    }

    if (key == KEY_INVALID)
        return APP_KEY_SAVER;

    app_backlight_on();
    if (key == KEY_PTT)
        return APP_KEY_PTT;

    app_state.screen_saver_wake = true;
    return APP_KEY_WAKE;
}

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
static void app_blit_full(void)
{
    ST7565_BlitFullScreen();
    /* The normal loop mirrors completed frames after drawing. Overlay apps
     * bypass that loop, so publish the frame from this ABI wrapper. */
    K5VIEWER_Update(false);
}
#endif

/* API level 3: a K5Viewer frame without the LCD blit (lcd_feed's apps). */
static void app_viewer_update(void)
{
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    K5VIEWER_Update(false);
#endif
}

#ifdef APP_SERIAL
/* ---- API level 3: serial ports ----
 * USB keeps its existing CDC ownership. APP_SERIAL_KPLUG borrows the normal
 * USART1/PA9-PA10 DMA ring while the modal app owns the foreground, restores
 * 38400 baud on return and discards any incomplete application frame. */
#ifdef ENABLE_USB
#define APP_SERIAL_WRITE_CYC (48000000u / 20u)
_Static_assert(sizeof(VCP_RxBuf) == 256u, "the ring indexes wrap as uint8_t");
static uint32_t app_cycles_raw(void);

static void app_serial_usb_flush(void)
{
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    VCP_ReadIndex = (uint8_t)VCP_RxBufPointer;
    app_state.serial_read_total = cdc_acm_rx_total;
    __set_PRIMASK(primask);
}
#endif

static bool app_serial_claim(uint8_t port, uint32_t baud)
{
    if (app_state.serial_used) {
        if (app_state.serial_port != port)
            return false;
#ifdef ENABLE_UART
        if (port == APP_SERIAL_KPLUG && baud != 0u &&
            baud != app_state.serial_baud) {
            if (!UART_SetBaudRate(baud))
                return false;
            app_state.serial_baud = baud;
        }
#endif
        return true;
    }

    if (port == APP_SERIAL_USB) {
#ifdef ENABLE_USB
        app_serial_usb_flush();
        app_state.serial_enum = cdc_acm_config_count;
#else
        return false;
#endif
    } else if (port == APP_SERIAL_KPLUG) {
#ifdef ENABLE_UART
        app_state.serial_uart_read = UART_RxWriteIndex();
        app_state.serial_baud = baud != 0u ? baud : 38400u;
        if (!UART_SetBaudRate(app_state.serial_baud))
            return false;
#else
        return false;
#endif
    } else {
        return false;
    }

    app_state.serial_port = port;
    app_state.serial_used = true;
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    gUART_LockK5Viewer = K5VIEWER_LOCK_HELD;
#endif
    return true;
}

static uint16_t app_serial_read(uint8_t port, void *buf, uint16_t len)
{
    if (!app_serial_claim(port, 0u))
        return 0u;
#ifdef ENABLE_UART
    if (port == APP_SERIAL_KPLUG) {
        const uint8_t w = UART_RxWriteIndex();
        __COMPILER_BARRIER();
        uint8_t r = app_state.serial_uart_read;
        uint8_t *p = buf;
        uint16_t n = 0u;
        while (n < len && r != w)
            p[n++] = UART_DMA_Buffer[r++];
        app_state.serial_uart_read = r;
        return n;
    }
#endif
#ifdef ENABLE_USB
    const uint32_t total = cdc_acm_rx_total;
    if (total - app_state.serial_read_total >= sizeof(VCP_RxBuf)) {
        app_serial_usb_flush();
        app_state.serial_evt |= APP_SERIAL_LOST;
    }
    const uint8_t w = (uint8_t)VCP_RxBufPointer;
    __COMPILER_BARRIER();
    uint8_t r = (uint8_t)VCP_ReadIndex;
    uint8_t *p = buf;
    uint16_t n = 0u;
    while (n < len && r != w)
        p[n++] = VCP_RxBuf[r++];
    VCP_ReadIndex = r;
    app_state.serial_read_total += n;
    return n;
#else
    return 0u;
#endif
}

static bool app_serial_write(uint8_t port, const void *buf, uint16_t len)
{
    if (!app_serial_claim(port, 0u))
        return false;
#ifdef ENABLE_UART
    if (port == APP_SERIAL_KPLUG)
        return UART_SendChecked(buf, len);
#endif
#ifdef ENABLE_USB
    if (!dtr_enable)
        return false;
    if (!len)
        return true;
    if (cdc_acm_start_send(buf, len)) {
        const uint32_t t0 = app_cycles_raw();
        while (ep_tx_busy_flag)
            if (app_cycles_raw() - t0 >= APP_SERIAL_WRITE_CYC)
                goto timeout;
        return true;
    }
timeout:
    cdc_acm_cancel_send();
    app_state.serial_evt |= APP_SERIAL_TIMEOUT;
#endif
    return false;
}

static uint8_t app_serial_ctl(uint8_t port, uint32_t baud)
{
    if (!app_serial_claim(port, baud))
        return 0u;
    uint8_t st = APP_SERIAL_OK | app_state.serial_evt;
    app_state.serial_evt = 0u;
#ifdef ENABLE_UART
    if (port == APP_SERIAL_KPLUG)
        return st;
#endif
#ifdef ENABLE_USB
    if (dtr_enable)
        st |= APP_SERIAL_HOST;
    const uint8_t c = cdc_acm_config_count;
    if (c != app_state.serial_enum) {
        app_state.serial_enum = c;
        st |= APP_SERIAL_ENUM;
    }
#endif
    return st;
}

/* After the app: its half-read frames must not reach the command parser or
 * K5Viewer once the main loop resumes. */
static void app_serial_release(void)
{
    if (!app_state.serial_used)
        return;
    const uint8_t port = app_state.serial_port;
    app_state.serial_used = false;
    app_state.serial_evt = 0u;
    app_state.serial_baud = 0u;
#ifdef ENABLE_UART
    if (port == APP_SERIAL_KPLUG) {
        (void)UART_SetBaudRate(38400u);
        UART_DiscardInput();
    }
#endif
#ifdef ENABLE_USB
    if (port == APP_SERIAL_USB)
        app_serial_usb_flush();
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    if (port == APP_SERIAL_USB)
        VCP_K5ViewerSync();
#endif
#endif
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
#ifdef ENABLE_UART
    if (port == APP_SERIAL_KPLUG)
        UART_K5ViewerDiscardInput();
#endif
    gUART_LockK5Viewer = 0;
#endif
}
#endif

#ifdef ENABLE_FEAT_F4HWN_EXT_FLASH_RW
/* One free K1 sector immediately before the RX/TX log. The active service app
 * may use it as erase/program staging, while a full clone preserves it. */
#define APP_FLASH_SCRATCH_BASE MB_APP_PATCH_SCRATCH_BASE
_Static_assert(PY25Q16_TOTAL_SIZE <= APP_FLASH_MAX_SIZE &&
               APP_FLASH_SECTOR_SIZE == PY25Q16_SECTOR_SIZE &&
               APP_FLASH_CHUNK_MAX >= PY25Q16_RAW_CHUNK_SIZE,
               "overlay Flash ABI must match the K1 physical device");
_Static_assert(APP_FLASH_SCRATCH_BASE + APP_FLASH_SECTOR_SIZE == 0x00018000u &&
               APP_FLASH_SCRATCH_BASE > PY25Q16_CALIBRATION_SECTOR_BASE,
               "AirCopy scratch sector overlaps a K1 reserved area");

static bool app_flash_range_ok(uint32_t address, uint32_t size)
{
    return address <= PY25Q16_TOTAL_SIZE &&
           size <= PY25Q16_TOTAL_SIZE - address;
}

static bool app_flash_owned_sector(uint32_t address)
{
    if ((address & (APP_FLASH_SECTOR_SIZE - 1u)) != 0u)
        return false;
    uint32_t page;
    if (address >= APP_POOL_LOW_BASE &&
        address < APP_POOL_LOW_BASE + APP_POOL_LOW_PAGES * APP_FLASH_SECTOR_SIZE) {
        page = (address - APP_POOL_LOW_BASE) / APP_FLASH_SECTOR_SIZE;
    } else if (address >= APP_POOL_HIGH_BASE && address < APP_POOL_HIGH_TOP) {
        page = APP_POOL_LOW_PAGES - 1u +
               (APP_POOL_HIGH_TOP - address) / APP_FLASH_SECTOR_SIZE;
    } else {
        return false;
    }
    return (app_state.flash_owned[page / 32u] & (1u << (page % 32u))) != 0u;
}

static void app_flash_remember_app(uint8_t slot, const app_map_t *map)
{
    memset(app_state.flash_owned, 0, sizeof(app_state.flash_owned));
    app_state.flash_owned[slot / 32u] |= 1u << (slot % 32u);
    for (uint8_t i = 0u; i < map->count; i++)
        app_state.flash_owned[map->page[i] / 32u] |=
            1u << (map->page[i] % 32u);
}

static int32_t app_flash_sector_flags(uint32_t address)
{
    int32_t flags = APP_FLASH_OK;
    if (address == PY25Q16_CALIBRATION_SECTOR_BASE ||
        address == APP_FLASH_SCRATCH_BASE)
        flags |= APP_FLASH_SECTOR_PRESERVE;
    if (app_flash_owned_sector(address))
        flags |= APP_FLASH_SECTOR_APP;
#ifdef ENABLE_FEAT_F4HWN_FW_ASSETS
    if (address >= MB_ASSET_REGION_BASE)
        flags |= APP_FLASH_SECTOR_UI_ASSET;
#endif
    return flags;
}

static bool app_flash_protected_touched(uint32_t address, uint32_t size)
{
    const uint32_t end = address + size;
    const bool calibration =
        address < PY25Q16_CALIBRATION_SECTOR_BASE + APP_FLASH_SECTOR_SIZE &&
        end > PY25Q16_CALIBRATION_SECTOR_BASE;
    const uint32_t first = address & ~(APP_FLASH_SECTOR_SIZE - 1u);
    const uint32_t last = (end - 1u) & ~(APP_FLASH_SECTOR_SIZE - 1u);
    const bool running_app = app_state.app_running &&
        (app_flash_owned_sector(first) || app_flash_owned_sector(last));
    return calibration || running_app;
}

static int32_t app_flash_ctl(uint8_t op, uint32_t address, void *buffer,
                             uint16_t size)
{
    if (op == APP_FLASH_INFO) {
        if (buffer == NULL || size < sizeof(app_flash_info_t))
            return APP_FLASH_ERROR;
        app_flash_info_t *info = buffer;
        info->size = PY25Q16_TOTAL_SIZE;
        info->bank_base = PY25Q16_MapAddress(0u);
        info->scratch_base = APP_FLASH_SCRATCH_BASE;
        info->sector_size = APP_FLASH_SECTOR_SIZE;
        info->chunk_max = APP_FLASH_CHUNK_MAX;
        return APP_FLASH_OK;
    }
    if (op == APP_FLASH_DISARM_RESUME) {
        if (address != 0u || buffer != NULL || size != 0u)
            return APP_FLASH_ERROR;
        return app_journal_disarm();
    }
    if (op == APP_FLASH_SECTOR_FLAGS) {
        if (buffer != NULL || size != 0u ||
            !app_flash_range_ok(address, APP_FLASH_SECTOR_SIZE) ||
            (address & (APP_FLASH_SECTOR_SIZE - 1u)) != 0u)
            return APP_FLASH_ERROR;
        return app_flash_sector_flags(address);
    }
    if (op == APP_FLASH_RESTART) {
        if (address != 0u || buffer != NULL || size != 0u)
            return APP_FLASH_ERROR;
        NVIC_SystemReset();
    }
    if (op == APP_FLASH_ERASE) {
        if (size != 0u || (address & (APP_FLASH_SECTOR_SIZE - 1u)) != 0u ||
            !app_flash_range_ok(address, APP_FLASH_SECTOR_SIZE) ||
            app_flash_protected_touched(address, APP_FLASH_SECTOR_SIZE))
            return APP_FLASH_ERROR;
        PY25Q16_SectorErasePhysical(address);
        return APP_FLASH_OK;
    }
    if (buffer == NULL || size == 0u || size > APP_FLASH_CHUNK_MAX ||
        !app_flash_range_ok(address, size))
        return APP_FLASH_ERROR;
    if (op == APP_FLASH_READ) {
        PY25Q16_ReadBufferPhysical(address, buffer, size);
        return APP_FLASH_OK;
    }
    if (op == APP_FLASH_PROGRAM && !app_flash_protected_touched(address, size)) {
        PY25Q16_WriteBufferPhysical(address, buffer, size);
        return APP_FLASH_OK;
    }
    return APP_FLASH_ERROR;
}
#endif

static int8_t  app_nav_dir(uint8_t key)
{
    int8_t direction;

    if (key == KEY_UP)
        direction = 1;
    else if (key == KEY_DOWN)
        direction = -1;
    else
        return 0;

    return gEeprom.SET_NAV ? direction : -direction;
}

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_INFO
extern uint8_t _eflash_used;
extern uint8_t _ebss;
#endif
static void    app_led(bool on)        { BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, on); }

static void app_play_tone(uint16_t tone, uint16_t ms)
{
    BK4819_PrepareToPlayTone(true);
    AUDIO_AudioPathOn();
    BK4819_PlayToneRaw(tone, ms);
    AUDIO_AudioPathOff();
}

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
/* ---- optional BEAM radio/channel bridge -----------------------------------
 * The modal app owns the packet format, CRC, UI, state machine and the FSK
 * modem (plain BK4819 register sequences through bk_read/bk_write).  Resident
 * code only tunes the fixed channel and translates the stable ABI channel
 * structure, the parts which depend on VFO_Info_t. */
static VFO_Info_t app_beam_vfo;
static app_beam_channel_t app_beam_pending;

static void app_beam_prepare(void)
{
    const uint16_t channel = FREQ_CHANNEL_FIRST + BAND6_400MHz;
    RADIO_InitInfo(&app_beam_vfo, channel, DEFAULT_FREQ);
    app_beam_vfo.CHANNEL_BANDWIDTH = BANDWIDTH_NARROW;
    app_beam_vfo.OUTPUT_POWER = OUTPUT_POWER_LOW1;
    RADIO_ConfigureSquelchAndOutputPower(&app_beam_vfo);

    gRxVfo = &app_beam_vfo;
    gTxVfo = &app_beam_vfo;
    gCurrentVfo = &app_beam_vfo;
    RADIO_SetupRegisters(true);
}

/* Wire<->VFO fields that are a plain one-byte copy in BOTH directions.  Fields
 * that differ in width (frequency, offset, band) or are enum-typed on the VFO
 * side (modulation, code types, PTT-id) are excluded: enums are int-sized here
 * (no -fshort-enums), so a byte copy would truncate them.  Those stay as the
 * explicit width-converting assignments below.  Driving the byte fields from one
 * table collapses two near-identical copy blocks into a single shared loop. */
#ifdef ENABLE_DTMF_CALLING
#define APP_BEAM_BYTE_FIELDS_DTMF(F) F(dtmf_decoding_enable, DTMF_DECODING_ENABLE)
#else
#define APP_BEAM_BYTE_FIELDS_DTMF(F)
#endif
#define APP_BEAM_BYTE_FIELDS(F)                                 \
    F(rx_code,             freq_config_RX.Code)                 \
    F(tx_code,             freq_config_TX.Code)                 \
    F(tx_offset_direction, TX_OFFSET_FREQUENCY_DIRECTION)       \
    F(tx_lock,             TX_LOCK)                             \
    F(busy_channel_lock,   BUSY_CHANNEL_LOCK)                   \
    F(output_power,        OUTPUT_POWER)                        \
    F(channel_bandwidth,   CHANNEL_BANDWIDTH)                   \
    F(scanlist,            SCANLIST_PARTICIPATION)              \
    F(compander,           Compander)                          \
    APP_BEAM_BYTE_FIELDS_DTMF(F)

typedef struct { uint8_t wire_off, vfo_off; } app_beam_byte_map_t;

#define APP_BEAM_MAP_ROW(w, v) { offsetof(app_beam_channel_t, w), offsetof(VFO_Info_t, v) },
static const app_beam_byte_map_t app_beam_byte_map[] = {
    APP_BEAM_BYTE_FIELDS(APP_BEAM_MAP_ROW)
};
#undef APP_BEAM_MAP_ROW

/* Widening either side of a mapped field must fail to compile here rather than
 * silently truncate through the byte copy. */
#define APP_BEAM_MAP_CHECK(w, v)                                    \
    _Static_assert(sizeof(((app_beam_channel_t *)0)->w) == 1u, #w); \
    _Static_assert(sizeof(((VFO_Info_t *)0)->v) == 1u, #v);
APP_BEAM_BYTE_FIELDS(APP_BEAM_MAP_CHECK)
#undef APP_BEAM_MAP_CHECK

_Static_assert(sizeof(VFO_Info_t) <= 256u && sizeof(app_beam_channel_t) <= 256u,
               "app_beam_byte_map offsets must fit in uint8_t");

/* Copy every mapped byte field in one direction (to_vfo = save, else export). */
static void app_beam_copy_bytes(app_beam_channel_t *wire, VFO_Info_t *vfo, bool to_vfo)
{
    for (unsigned i = 0; i < sizeof(app_beam_byte_map) / sizeof(app_beam_byte_map[0]); i++) {
        uint8_t *w = (uint8_t *)wire + app_beam_byte_map[i].wire_off;
        uint8_t *v = (uint8_t *)vfo  + app_beam_byte_map[i].vfo_off;
        if (to_vfo) *v = *w;
        else        *w = *v;
    }
}

static void app_beam_get(app_beam_channel_t *out)
{
    if (out == NULL)
        return;
    memset(out, 0, sizeof(*out));
    VFO_Info_t *vfo = &gEeprom.VfoInfo[gEeprom.TX_VFO];
    app_beam_copy_bytes(out, vfo, false);              /* plain one-byte fields */
    out->rx_frequency        = vfo->freq_config_RX.Frequency;
    out->tx_offset_frequency = vfo->TX_OFFSET_FREQUENCY;
    out->rx_codetype         = vfo->freq_config_RX.CodeType;
    out->tx_codetype         = vfo->freq_config_TX.CodeType;
    out->modulation          = vfo->Modulation;
    out->frequency_reverse   = vfo->FrequencyReverse;
    out->dtmf_ptt_id_mode    = vfo->DTMF_PTT_ID_TX_MODE;
    out->step_setting        = vfo->STEP_SETTING;
    out->band                = vfo->Band;
    if (IS_MR_CHANNEL(vfo->CHANNEL_SAVE))
        SETTINGS_FetchChannelName(out->name, vfo->CHANNEL_SAVE);
    else
        memcpy(out->name, vfo->Name, sizeof(out->name));
}

static uint16_t app_beam_save(const app_beam_channel_t *in)
{
    if (in == NULL)
        return 0xFFFFu;

    /* Only one external-flash write can be deferred per app run.  Preserve the
       first successfully received channel if an older app tries to queue more. */
    if (app_state.pending_kind)
        return 0xFFFFu;

    uint16_t channel = MR_CHANNEL_FIRST;
    while (IS_MR_CHANNEL(channel) && RADIO_CheckValidChannel(channel, false, 0))
        channel++;
    if (!IS_MR_CHANNEL(channel))
        return 0xFFFFu;

    /* External flash cannot be written while the overlay executes from its
       sector-cache RAM.  Keep the pointer-free payload separate from the radio
       VFO: app_beam_prepare() may reuse that VFO before the app returns. */
    memcpy(&app_beam_pending, in, sizeof(app_beam_pending));
    app_state.pending_channel = channel;
    app_state.pending_kind = 1u;
    return channel;
}

/* vfo_stage: the same staging as beam_save, aimed at the current VFO (its
 * frequency channel) instead of the first free memory. */
static bool app_vfo_stage(const app_beam_channel_t *in)
{
    if (in == NULL || app_state.pending_kind)
        return false;
    if (RX_freq_check(in->rx_frequency))       /* the radio's RX range, as the keypad */
        return false;
    memcpy(&app_beam_pending, in, sizeof(app_beam_pending));
    app_state.pending_channel = FREQ_CHANNEL_FIRST + FREQUENCY_GetBand(in->rx_frequency);
    app_state.pending_kind = 1u;
    gAppVfoExit = true;
    return true;
}

/* Called only after the overlay has returned and its code no longer executes
 * from the PY25Q16 sector cache. */
static void app_beam_commit(void)
{
    if (app_state.pending_kind != 1u)
        return;
    app_state.pending_kind = 0u;

    const uint16_t channel = app_state.pending_channel;

    /* The overlay has returned, so the temporary radio VFO is now free to
       become the channel-save staging object. */
    RADIO_InitInfo(&app_beam_vfo, channel, app_beam_pending.rx_frequency);
    app_beam_copy_bytes(&app_beam_pending, &app_beam_vfo, true);
    app_beam_vfo.TX_OFFSET_FREQUENCY     = app_beam_pending.tx_offset_frequency;
    app_beam_vfo.freq_config_RX.CodeType = app_beam_pending.rx_codetype;
    app_beam_vfo.freq_config_TX.CodeType = app_beam_pending.tx_codetype;
    app_beam_vfo.Modulation              = app_beam_pending.modulation;
    app_beam_vfo.FrequencyReverse        = app_beam_pending.frequency_reverse;
    app_beam_vfo.DTMF_PTT_ID_TX_MODE     = app_beam_pending.dtmf_ptt_id_mode;
    app_beam_vfo.STEP_SETTING = app_beam_pending.step_setting < STEP_N_ELEM
                              ? app_beam_pending.step_setting : STEP_12_5kHz;
    app_beam_vfo.StepFrequency = gStepFrequencyTable[app_beam_vfo.STEP_SETTING];
    memcpy(app_beam_vfo.Name, app_beam_pending.name, sizeof(app_beam_vfo.Name));
    app_beam_vfo.Name[sizeof(app_beam_vfo.Name) - 1u] = '\0';

    SETTINGS_SaveChannel(channel, gEeprom.TX_VFO, &app_beam_vfo, 3);
    if (IS_MR_CHANNEL(channel)) {
#ifndef ENABLE_KEEP_MEM_NAME
        SETTINGS_SaveChannelName(channel, app_beam_vfo.Name);
#endif
        gEeprom.MrChannel[gEeprom.TX_VFO] = channel;
    } else {                              /* vfo_stage: the VFO, as a keypad entry */
        gEeprom.FreqChannel[gEeprom.TX_VFO] = channel;
        SETTINGS_SaveVfoIndices();
    }
    gEeprom.ScreenChannel[gEeprom.TX_VFO] = channel;
    RADIO_ConfigureChannel(gEeprom.TX_VFO, VFO_CONFIGURE_RELOAD);
    RADIO_SelectVfos();
    RADIO_SetupRegisters(true);
    PY25Q16_InvalidateCache();
}

static void app_beam_draw(const char *status)
{
    UI_DisplayStatus();
    UI_DisplayMain();
#ifdef ENABLE_FEAT_F4HWN
    const uint8_t line = (gEeprom.DUAL_WATCH == DUAL_WATCH_OFF &&
                          gEeprom.CROSS_BAND_RX_TX == CROSS_BAND_OFF) ? 5u : 3u;
#else
    const uint8_t line = 3u;
#endif
    memset(gFrameBuffer[line], 0, LCD_WIDTH);
    UI_PrintStringSmallBold(status, 2, LCD_WIDTH - 1u, line);
}
#endif

/* ---- API level 4: memory channels and scan lists ----
 * One operation-based service is sufficient for enumeration, compact reads,
 * list names and deferred selection. External-flash writes remain deferred
 * until the overlay code no longer occupies the PY25Q16 sector cache. */

_Static_assert(APP_MR_COUNT == MR_CHANNELS_MAX &&
               APP_MR_LISTS == MR_CHANNELS_LIST &&
               APP_MR_EVERY == SCAN_LIST_MODE_ALL,
               "overlay memory API must match the resident scan-list layout");

static int app_mr_read(uint16_t ch, app_mr_channel_t *out)
{
    if (!IS_MR_CHANNEL(ch))
        return APP_MR_INVALID;

    const ChannelAttributes_t *const att = MR_GetChannelAttributes(ch);
    if (att == NULL || att->band > BAND7_470MHz)
        return APP_MR_INVALID;

    const uint32_t frequency = SETTINGS_FetchChannelFrequency(ch);
    if (frequency == 0u || frequency == UINT32_MAX)
        return APP_MR_INVALID;

    if (out != NULL) {
        out->rx_frequency = frequency;
        SETTINGS_FetchChannelName(out->name, ch);
    }

    const uint8_t list = att->scanlist;
    return list <= APP_MR_EVERY ? list : 0;
}

static int app_mr_read_full(uint16_t ch, app_beam_channel_t *out)
{
    if (!IS_MR_CHANNEL(ch))
        return APP_MR_INVALID;

    const ChannelAttributes_t *const att = MR_GetChannelAttributes(ch);
    if (att == NULL || att->band > BAND7_470MHz)
        return APP_MR_INVALID;

    ChannelScanDisplayInfo_t info;
    if (!SETTINGS_FetchChannelScanDisplayInfo(ch, &info))
        return APP_MR_INVALID;

    const uint8_t list = att->scanlist <= APP_MR_EVERY ? att->scanlist : 0u;
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->rx_frequency           = info.rx.Frequency;
        out->tx_offset_frequency    = info.offset;
        out->rx_code                = info.rx.Code;
        out->tx_code                = info.tx.Code;
        out->rx_codetype            = (uint8_t)info.rx.CodeType;
        out->tx_codetype            = (uint8_t)info.tx.CodeType;
        out->modulation             = (uint8_t)info.modulation;
        out->tx_offset_direction    = info.txOffsetFrequencyDirection;
        out->tx_lock                = info.txLock;
        out->busy_channel_lock      = info.busyChannelLock;
        out->output_power           = info.outputPower;
        out->channel_bandwidth      = info.channelBandwidth;
        out->frequency_reverse      = info.frequencyReverse;
        out->dtmf_ptt_id_mode       = (uint8_t)info.dtmfPttIdTxMode;
#ifdef ENABLE_DTMF_CALLING
        out->dtmf_decoding_enable   = info.dtmfDecodingEnable;
#endif
        out->step_setting           = (uint8_t)info.stepSetting;
        out->band                   = att->band;
        out->scanlist               = list;
        out->compander              = att->compander;
        SETTINGS_FetchChannelName(out->name, ch);
    }

    return list;
}

static int app_mr(uint8_t op, uint16_t index, void *out)
{
    if (op == APP_MR_READ) {
        return app_mr_read(index, out);
    }

    if (op == APP_MR_READ_FULL) {
        return app_mr_read_full(index, out);
    }

    if (op == APP_MR_LIST_NAME) {
        if (index < 1u || index > APP_MR_LISTS)
            return APP_MR_INVALID;

        const char *const name = gListName[index - 1u];
        uint8_t n = 0;
        while (n < sizeof(gListName[0]) && name[n] >= 32 && name[n] < 127)
            n++;
        while (n && name[n - 1u] == ' ')
            n--;
        if (out != NULL) {
            memcpy(out, name, n);
            ((char *)out)[n] = '\0';
        }
        return n;
    }

    if (op == APP_MR_STAGE) {
        if (app_state.pending_kind)
            return APP_MR_INVALID;
        const int status = app_mr_read(index, NULL);
        if (status < 0)
            return status;
        app_state.pending_channel = index;
        app_state.pending_kind = 2u;
        gAppVfoExit = true;
        return 0;
    }

    return APP_MR_INVALID;
}

/* Apply APP_MR_STAGE as channelMove() does for a channel number typed on the
 * keypad, after the overlay has returned. */
static void app_mr_commit(void)
{
    if (app_state.pending_kind != 2u)
        return;

    const uint16_t ch = app_state.pending_channel;
    const uint8_t vfo = gEeprom.TX_VFO;
    app_state.pending_kind = 0u;
    gEeprom.MrChannel[vfo] = ch;
    gEeprom.ScreenChannel[vfo] = ch;
#ifdef ENABLE_FEAT_F4HWN_RESCUE_OPS
    gRemoveOffset = false;
    gPowerHigh = false;
#endif
    RADIO_ConfigureChannel(vfo, VFO_CONFIGURE_RELOAD);
    SETTINGS_SaveVfoIndices();
    /* RADIO_ConfigureChannel() reloads the VFO state but does not apply it to
     * the BK4829, so request the normal main-loop hardware reconfiguration. */
    gFlagReconfigureVfos = true;
}

/* ---- radio wrappers ---- */
static int16_t  app_rssi_dbm(void)     { return BK4819_GetRSSI_dBm() + dBmCorrTable[gRxVfo->Band]; }
static uint16_t app_bk_read(uint8_t r) { return BK4819_ReadRegister((BK4819_REGISTER_t)r); }
static void     app_bk_write(uint8_t r, uint16_t v) { BK4819_WriteRegister((BK4819_REGISTER_t)r, v); }
static void     app_set_af(uint8_t m)  { BK4819_SetAF((BK4819_AF_Type_t)m); }
static void     app_audio_path(bool on){ if (on) AUDIO_AudioPathOn(); else AUDIO_AudioPathOff(); }
static void     app_prepare_tone(void) { BK4819_PrepareToPlayTone(true); }
static void     app_play_tone_raw(uint16_t hz, uint16_t ms) { BK4819_PlayToneRaw(hz, ms); }
static uint32_t app_rx_freq(void)      { return gRxVfo->pRX->Frequency; }

/* API level 5: the few radio operations whose implementation differs
 * by radio model or owns resident cached state. Generic register access
 * remains available through bk_read/bk_write. */
static int32_t app_radio_ctl(uint8_t op, uint32_t arg, void *out)
{
    /* Spectrum's scanStepBWRegValues read through its uint8_t
     * GetBWRegValueForScan(): REG_43 gets the low byte only. */
    static const uint8_t spectrum_scan_bw[] = {
        0x58u, 0x58u, 0x58u, 0x58u, 0x58u, 0x58u, 0x58u, 0x48u,
        0x48u, 0x08u, 0x28u, 0x28u, 0x28u, 0x28u, 0x28u,
    };
    static const uint16_t spectrum_listen_bw[] = { 0x3628u, 0x7F08u, 0x4858u };

    switch (op) {
        case APP_RADIO_INFO: {
            if (out == NULL)
                return APP_RADIO_ERROR;
            app_radio_info_t *const info = (app_radio_info_t *)out;
#ifdef ENABLE_SCAN_RANGES
            info->scan_start = gScanRangeStart;
            info->scan_stop  = gScanRangeStop;
#else
            info->scan_start = 0u;
            info->scan_stop  = 0u;
#endif
            info->f_min            = frequencyBandTable[0].lower;
            info->f_max            = frequencyBandTable[BAND_N_ELEM - 1].upper;
            info->dbm_corr         = dBmCorrTable[gRxVfo->Band];
            info->modulation       = (uint8_t)gTxVfo->Modulation;
            info->modulation_count = (uint8_t)MODULATION_UKNOWN;
            info->backlight_time   = gEeprom.BACKLIGHT_TIME;
            return 0;
        }
        case APP_RADIO_RX_PATH:
            BK4819_PickRXFilterPathBasedOnFrequency(arg);
            return 0;
        case APP_RADIO_MODULATION:
            if (arg >= (uint32_t)MODULATION_UKNOWN)
                return APP_RADIO_ERROR;
            RADIO_SetModulation((ModulationMode_t)arg);
            return 0;
        case APP_RADIO_AGC:
            if (arg & ~(APP_RADIO_AGC_LISTEN_AM | APP_RADIO_AGC_DISABLE))
                return APP_RADIO_ERROR;
            RADIO_SetupAGC((arg & APP_RADIO_AGC_LISTEN_AM) != 0u,
                           (arg & APP_RADIO_AGC_DISABLE) != 0u);
            return 0;
        case APP_RADIO_FILTER: {
            const uint32_t bw = arg & APP_RADIO_FILTER_BW_MASK;
            if (bw > (uint32_t)BK4819_FILTER_BW_NARROWER ||
                (arg & ~(APP_RADIO_FILTER_BW_MASK | APP_RADIO_FILTER_WEAK)))
                return APP_RADIO_ERROR;
            BK4819_SetFilterBandwidth((BK4819_FilterBandwidth_t)bw,
                                      (arg & APP_RADIO_FILTER_WEAK) != 0u);
            return 0;
        }
        case APP_RADIO_BRIGHTNESS:
            BACKLIGHT_SetBrightness(arg ? gEeprom.BACKLIGHT_MAX : gEeprom.BACKLIGHT_MIN);
            return 0;
        case APP_RADIO_SPECTRUM_RX: {
            const uint8_t step = (uint8_t)(arg >> APP_RADIO_SPECTRUM_STEP_SHIFT);
            const uint8_t bw = (uint8_t)(arg >> APP_RADIO_SPECTRUM_BW_SHIFT);
            if (step >= ARRAY_SIZE(spectrum_scan_bw) || bw >= ARRAY_SIZE(spectrum_listen_bw) ||
                (arg & ~(APP_RADIO_SPECTRUM_ON | APP_RADIO_SPECTRUM_AGC_DISABLE |
                         (0x0Fu << APP_RADIO_SPECTRUM_STEP_SHIFT) |
                         (0x03u << APP_RADIO_SPECTRUM_BW_SHIFT))))
                return APP_RADIO_ERROR;
            /* Spectrum's ToggleRX, in its order: AGC, GPIO6, audio path,
             * AF DAC (REG_30 bit 9), AF output (REG_47 bit 8), REG_43, tail. */
            const bool on = (arg & APP_RADIO_SPECTRUM_ON) != 0u;
            RADIO_SetupAGC(false, (arg & APP_RADIO_SPECTRUM_AGC_DISABLE) != 0u);
            BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, on);
            if (on) AUDIO_AudioPathOn(); else AUDIO_AudioPathOff();
            uint16_t reg = BK4819_ReadRegister(BK4819_REG_30);
            reg = (uint16_t)((reg & ~(1u << 9)) | (on ? 1u << 9 : 0u));
            BK4819_WriteRegister(BK4819_REG_30, reg);
            reg = BK4819_ReadRegister(BK4819_REG_47);
            reg = (uint16_t)((reg & ~(1u << 8)) | (on ? 1u << 8 : 0u));
            BK4819_WriteRegister(BK4819_REG_47, reg);
            BK4819_WriteRegister(BK4819_REG_43,
                on ? spectrum_listen_bw[bw] : spectrum_scan_bw[step]);
            if (on) BK4819_WriteRegister(BK4819_REG_3F, BK4819_REG_3F_CxCSS_TAIL);
            return 0;
        }
        case APP_RADIO_RSSI_SAMPLE: {
            if (out == NULL) return APP_RADIO_ERROR;
            uint8_t guard = 50u;
            while (guard-- && (BK4819_ReadRegister(BK4819_REG_63) & 0xFFu) >= 200u)
                SYSTICK_DelayUs(1u);
            (void)BK4819_GetRSSI();
            *(uint16_t *)out = BK4819_GetRSSI();
            return 0;
        }
        default:
            return APP_RADIO_ERROR;
    }
}

/* ---- the app pool: pages, page maps, logical offsets (app_overlay.h) ----
 * Every access to an app's storage past its header page goes through its map,
 * read from the flash a sector at a time: no RAM holds it, and the reads
 * bypass the sector cache, so they are allowed while the app runs from it. */

/* Physical address of logical sector `sector` of the app in slot, 0 when its
 * map lists no such sector. Bounds only: app_map_read() checks the map whole
 * at launch and before an erase. */
static uint32_t app_sector_addr(uint8_t slot, uint32_t sector)
{
    const uint32_t base = APP_SLOT_BASE(slot);
    if (!sector)
        return base;
    uint8_t count;
    uint16_t page;
    PY25Q16_ReadBuffer(base + APP_MAP_OFFSET + offsetof(app_map_t, count),
                       &count, sizeof(count));
    if (count > APP_MAP_MAX || sector > count)
        return 0u;
    PY25Q16_ReadBuffer(base + APP_MAP_OFFSET + offsetof(app_map_t, page) +
                       (sector - 1u) * sizeof(page), &page, sizeof(page));
    if (page >= APP_POOL_PAGES || page == slot)
        return 0u;
    return APP_PAGE_BASE(page);
}

enum { APP_SPAN_READ, APP_SPAN_WRITE, APP_SPAN_CRC };

/* Read, write (host only: through the sector cache) or CRC len bytes of the
 * app's logical span from off, one sector at a time. For APP_SPAN_CRC, buf is
 * the uint32_t CRC to continue (MB_ExternalFlashCrc32Continue). False when a
 * sector is missing from the map (or the flash does not answer). */
static bool app_span(uint8_t slot, uint32_t off, void *buf, uint32_t len, uint8_t op)
{
    uint8_t *p = buf;
    while (len) {
        const uint32_t in = off & (APP_SECTOR_SIZE - 1u);
        uint32_t n = APP_SECTOR_SIZE - in;
        if (n > len)
            n = len;
        const uint32_t sector = app_sector_addr(slot, off / APP_SECTOR_SIZE);
        if (!sector)
            return false;
        if (op == APP_SPAN_CRC) {
            if (MB_ExternalFlashCrc32Continue(sector + in, n, (uint32_t *)buf) != MB_OK)
                return false;
        } else {
            if (op == APP_SPAN_WRITE)
                PY25Q16_WriteBuffer(sector + in, p, n, false);
            else
                PY25Q16_ReadBuffer(sector + in, p, n);
            p += n;
        }
        off += n;
        len -= n;
    }
    return true;
}

/* Sectors of code, and of assets past the header page, that a header needs. */
static uint32_t app_code_sectors(const app_header_t *h)
{
    return (h->code_size + APP_SECTOR_SIZE - 1u) / APP_SECTOR_SIZE;
}

static uint32_t app_asset_sectors(uint16_t asset_size)
{
    return asset_size > APP_ASSET_MAX
        ? (asset_size - APP_ASSET_MAX + APP_SECTOR_SIZE - 1u) / APP_SECTOR_SIZE : 0u;
}

#define APP_LOG_SECTORS(flags) (((flags) & APP_FLAG_LOG_MASK) >> APP_FLAG_LOG_SHIFT)

/* Read the page map of the app in slot into *m and check it whole: its CRC,
 * its count, and pages in the pool, never the slot's own header page. A page
 * listed twice (a host bug) only breaks that app: its CRCs refuse it. */
static bool app_map_read(uint8_t slot, app_map_t *m)
{
    PY25Q16_ReadBuffer(APP_SLOT_BASE(slot) + APP_MAP_OFFSET, m, sizeof(*m));
    if (m->count > APP_MAP_MAX ||
        (uint16_t)MB_Crc32Bytes(&m->count, 2u + 2u * (uint32_t)m->count) != m->crc)
        return false;
    for (uint8_t i = 0; i < m->count; i++) {
        if (m->page[i] >= APP_POOL_PAGES || m->page[i] == slot)
            return false;
    }
    return true;
}

/* ---- v2 config (deferred, flash-backed) ----
 * Stored per app slot in the header sector, just after the 64-byte header. cfg_load
 * reads flash at launch (ReadBuffer bypasses the overlay cache). cfg_save only stages
 * into RAM - the app runs from the sector cache, so it cannot write flash itself; the
 * loader commits the staged bytes to flash after the app returns (RMW preserves the
 * slot header), tagged with the app's name. A change is also logged in the resume
 * journal (below), which survives the radio being switched off in the app.
 * Updating an app erases its slot: the tagged config is kept across that erase and
 * handed back to the app of that name only, so an update keeps the app's settings
 * while another app installed in the slot starts from its own defaults. */
#define APP_CFG_OFFSET  0x40u    /* config area within the header sector */
#define APP_CFG_OWNER   0x50u    /* name of the app the config belongs to */

static void app_cfg_load(uint8_t *buf, uint8_t len)
{
    if (app_state.cfg_proxy) {
        const uint8_t requested = len;
        if (app_state.cfg_target_slot < APP_SLOT_COUNT &&
            len <= app_state.cfg_proxy_len) {
            PY25Q16_ReadBuffer(APP_SLOT_BASE(app_state.cfg_target_slot) +
                               APP_ASSET_OFFSET + app_state.cfg_target_offset,
                               buf, len);
        } else {
            memset(buf, 0xFF, requested);
        }
        return;
    }

    if (len > APP_CONFIG_LOCAL_MAX) len = APP_CONFIG_LOCAL_MAX;
    const uint32_t base = APP_SLOT_BASE(app_state.run_slot);
    char name[APP_NAME_LEN], owner[APP_NAME_LEN];
    PY25Q16_ReadBuffer(base + offsetof(app_header_t, name), name, sizeof(name));
    PY25Q16_ReadBuffer(base + APP_CFG_OWNER, owner, sizeof(owner));
    /* This app's config, or an untagged one saved before the tag existed.
     * Another app's reads as erased flash, i.e. the app's defaults. */
    if ((uint8_t)owner[0] == 0xFFu || !memcmp(owner, name, sizeof(name)))
        PY25Q16_ReadBuffer(base + APP_CFG_OFFSET, buf, len);
    else
        memset(buf, 0xFF, len);
}
static void app_cfg_save(const uint8_t *buf, uint8_t len)
{
    if (app_state.cfg_proxy) {
        uint32_t magic;
        if (app_state.cfg_target_slot >= APP_SLOT_COUNT ||
            len != app_state.cfg_proxy_len || len < sizeof(magic))
            return;
        memcpy(&magic, buf, sizeof(magic));
        if (magic != app_state.cfg_target_magic)
            return;
    } else if (len > APP_CONFIG_LOCAL_MAX) {
        len = APP_CONFIG_LOCAL_MAX;
    }
    if (len == app_state.cfg_len && !memcmp(app_state.cfg_buf, buf, len))
        return;                /* already staged as is */
    memcpy(app_state.cfg_buf, buf, len);
    app_state.cfg_len = len;   /* mark dirty; the loader commits after the app returns */
    app_state.journal_pending = true;
    app_journal_config();
}

_Static_assert(APP_CFG_OFFSET + APP_CONFIG_LOCAL_MAX <= APP_CFG_OWNER &&
               APP_CFG_OWNER + APP_NAME_LEN <= APP_ORDER_OFFSET &&
               APP_ORDER_OFFSET + 1u <= APP_ASSET_OFFSET,
               "config, owner, logical order and assets overlap");

/* ---- resume journal ----
 * Security register 1 of the PY25Q16 logs the state of the apps, so that a
 * radio switched off inside an app (the power switch cuts the supply) comes
 * back in it with its settings. Erasing and programming that register bypass
 * the sector cache, so they are allowed while the app runs from it.
 * The register starts with APP_JOURNAL_MAGIC; one that is neither blank nor
 * signed holds data that is not ours (the datasheet meant these registers for
 * security information) and is never erased or written.
 * A record is the state: slot of the running app (APP_JOURNAL_IDLE: none),
 * length and bytes of the config it staged (0: none yet), 16-bit CRC of all
 * that. One is written at a launch, after each config change, and once the
 * loader has committed after the app; APP_ResumeOverlay reads the last one.
 * A launch by a hand-off sets APP_JOURNAL_HANDOFF in the length byte and,
 * instead of a config, stores the sender's slot and message for a resume.
 * (Up to API level 4 the flag was 0x40 in the slot byte, slots 0..63 only: a
 * record left so by an older firmware reads as a config of slot 64..127,
 * which a resume only follows if that slot holds a valid app.)
 * The log only grows. It is never erased while an app runs: a power loss
 * during the erase (40-300 ms) or before the next record would lose the run's
 * state. A launch erases it first when less than APP_JOURNAL_RESERVE bytes
 * would be left; a run that fills it anyway logs no more configs (they are
 * still committed on exit). Configs are logged at least
 * APP_JOURNAL_GAP_10MS apart: a later change waits in RAM for app_get_key. */
#define APP_JOURNAL_BASE     PY25Q16_SECURITY_ADDR(1)
#define APP_JOURNAL_MAGIC    0x314A5352u   /* "RSJ1", little endian */
#define APP_JOURNAL_IDLE     0xFEu
#define APP_JOURNAL_HANDOFF  0x80u         /* high bit of the stored length */
#define APP_JOURNAL_LEN_MASK 0x7Fu
/* rec[0] is a whole byte (the hand-off flag is in the length byte): a slot
 * only has to stay below the idle marker and the blank 0xFF. */
_Static_assert(APP_SLOT_COUNT <= APP_JOURNAL_IDLE,
               "a slot must stay below the journal's idle and blank markers");
_Static_assert(APP_CONFIG_PROXY_MAX <= APP_JOURNAL_LEN_MASK,
               "journal length must leave one flag bit");
#define APP_JOURNAL_RESERVE  512u    /* 25 configs of 16 B, 4 of 117 B */
#define APP_JOURNAL_GAP_10MS 200u    /* 2 s */

/* Append a record with len bytes of data, erasing the register first when it
 * would leave less than reserve bytes, and signing a blank register. */
static void app_journal_write(uint8_t slot, const uint8_t *data, uint8_t len,
                              uint16_t reserve, bool handoff)
{
    if (!app_state.journal_ready)
        return;

    uint8_t rec[4u + APP_CONFIG_PROXY_MAX];
    const uint16_t size = 4u + len;
    if (app_state.journal_off + size + reserve > PY25Q16_SECURITY_SIZE) {
        PY25Q16_Security(PY25Q16_SEC_ERASE, APP_JOURNAL_BASE, NULL, 0u);
        app_state.journal_off = 0;
    }
    if (!app_state.journal_off) {
        uint32_t magic = APP_JOURNAL_MAGIC;
        PY25Q16_Security(PY25Q16_SEC_PROGRAM, APP_JOURNAL_BASE, &magic, sizeof(magic));
        app_state.journal_off = sizeof(magic);
    }

    rec[0] = slot;
    rec[1] = (uint8_t)(len | (handoff ? APP_JOURNAL_HANDOFF : 0u));
    memcpy(rec + 2u, data, len);
    const uint16_t crc = (uint16_t)MB_Crc32Bytes(rec, 2u + len);
    memcpy(rec + 2u + len, &crc, sizeof(crc));
    PY25Q16_Security(PY25Q16_SEC_PROGRAM, APP_JOURNAL_BASE + app_state.journal_off, rec, size);
    app_state.journal_off += size;
}

#ifdef ENABLE_FEAT_F4HWN_EXT_FLASH_RW
/* A full clone may replace the header page that names the running app. Do not
 * leave a resume record pointing at whatever the copied image puts there. */
static int32_t app_journal_disarm(void)
{
    app_state.journal_pending = false;
    if (app_state.journal_ready)
        app_journal_write(APP_JOURNAL_IDLE, app_state.cfg_buf, 0u, 0u, false);
    return APP_FLASH_OK;
}
#endif

/* Log the staged config unless the last one logged is too recent. Called by
 * every get_key: nothing else runs while no config waits. Never while the PA
 * is on: a program (1-2 ms) or an erase would stall a transmission that polls
 * keys (an SSTV picture, an APRS frame); it waits for the end. */
static void app_journal_config(void)
{
    if (!app_state.journal_pending || BK4819_IsGpioOutSet(BK4819_GPIO1_PIN29_PA_ENABLE))
        return;
    const uint32_t now = SCHEDULER_GetTick10ms();
    if (now - app_state.journal_tick < APP_JOURNAL_GAP_10MS)
        return;
    app_state.journal_pending = false;
    if (app_state.journal_off + 4u + app_state.cfg_len > PY25Q16_SECURITY_SIZE)
        return;   /* full: never erased under an app, the rest is kept on EXIT */
    app_state.journal_tick = now;
    app_journal_write(app_state.run_slot, app_state.cfg_buf, app_state.cfg_len, 0u, false);
}

/* ---- API level 2: time, randomness, read-only assets ---- */
static uint32_t app_rng_state = 0x2545F491u;

static uint32_t app_ticks_ms(void)
{
    return SCHEDULER_GetTick10ms() * 10u;
}

static uint32_t app_rand32(void)
{
    uint32_t x = app_rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    app_rng_state = x;
    return x;
}

/* Fold fresh entropy into the persistent state: RSSI noise LSBs, the SysTick
 * phase of the key press that launched the app, and the 10 ms counter. */
static void app_rng_mix(void)
{
    app_rng_state ^= ((uint32_t)BK4819_ReadRegister(BK4819_REG_67) << 16) ^
                     SysTick->VAL ^ SCHEDULER_GetTick10ms();
    if (app_rng_state == 0u)
        app_rng_state = 0x2545F491u;
    app_rand32();
}

static uint16_t app_asset_read(uint16_t offset, void *buf, uint16_t len)
{
    if (offset >= app_state.asset_size)
        return 0;
    if (len > app_state.asset_size - offset)
        len = app_state.asset_size - offset;
    /* The header page's part, then the asset sectors' from asset_sector on
     * (both checked at launch). */
    uint8_t *p = buf;
    uint32_t left = len;
    if (offset < APP_ASSET_MAX) {
        uint32_t n = APP_ASSET_MAX - offset;
        if (n > left)
            n = left;
        PY25Q16_ReadBuffer(APP_SLOT_BASE(app_state.run_slot) + APP_ASSET_OFFSET + offset, p, n);
        p += n;
        offset = (uint16_t)(offset + n);
        left -= n;
    }
    if (left && !app_span(app_state.run_slot,
                          (uint32_t)app_state.asset_sector * APP_SECTOR_SIZE +
                          offset - APP_ASSET_MAX, p, left, APP_SPAN_READ))
        return 0;
    return len;
}

/* ---- API level 5: paged apps ----
 * The window lies in the overlay, like the rest of the app: reading the code
 * area (through the app's page map) into it bypasses the sector cache, which
 * holds nothing while an app runs.
 * app_leaf_open() checked the directory at launch; each entry is bounded
 * again here, against the code area and the window. */
static bool app_leaf_load(uint8_t id)
{
    if (id >= app_state.leaf_count)
        return false;
    if (id == app_state.leaf_cur)
        return true;

    uint8_t *const win = PY25Q16_OverlayBuffer() + app_state.leaf_win_off;
    const uint16_t win_size = app_state.leaf_win_size;
    /* Called from the window: the copy would overwrite its caller. */
    const uint8_t *const ret = (const uint8_t *)__builtin_return_address(0);
    if (ret >= win && ret < win + win_size)
        return false;

    const uint8_t slot = app_state.run_slot;
    app_leaf_t leaf;
    if (!app_span(slot, APP_CODE_OFFSET + sizeof(app_leaf_dir_t) + (uint32_t)id * sizeof(leaf),
                  &leaf, sizeof(leaf), APP_SPAN_READ) ||
        leaf.size == 0u || leaf.size > win_size ||
        leaf.off > app_state.leaf_code_size ||
        leaf.size > app_state.leaf_code_size - leaf.off)
        return false;

    app_state.leaf_cur = APP_LEAF_NONE;   /* until the copy is verified */
    if (!app_span(slot, APP_CODE_OFFSET + leaf.off, win, leaf.size, APP_SPAN_READ) ||
        MB_Crc32Bytes(win, leaf.size) != leaf.crc32)
        return false;

    /* A branch past the leaf meets udf #0 (HardFault), not what the previous
     * leaf left there. win_off and win_size are even (app_leaf_open). */
    for (uint16_t *p = (uint16_t *)(win + ((leaf.size + 1u) & ~1u));
         p < (uint16_t *)(win + win_size); p++)
        *p = 0xDE00u;

    __DSB();
    __ISB();
    app_state.leaf_cur = id;
    return true;
}

/* ---- API level 2: integer division ----
 * The run-time helpers the firmware links anyway (App/compact_div.S over
 * libgcc's unsigned division), served as they are: their {quotient, remainder}
 * register pair is declared as one 64-bit return value (low word = r0). */
extern uint64_t __aeabi_idivmod(int32_t n, int32_t d);
extern uint64_t __aeabi_uidivmod(uint32_t n, uint32_t d);

/* ---- API level 3: number formatting ----
 * One resident copy of the decimal formatter nearly every app carried: the
 * digits come out least significant first, one __aeabi_uidivmod each (GCC
 * would call the divide twice for u % 10 and u / 10), then are copied back in
 * order. Not NUL-terminated, returns the end. The Apps menu uses it too
 * (app_menu.c). */
char *APP_AppendU32(char *dst, uint32_t u)
{
    char digits[10];
    char *p = digits + sizeof(digits);
    do {
        const uint64_t qr = __aeabi_uidivmod(u, 10u);
        *--p = (char)('0' + (uint32_t)(qr >> 32));
        u = (uint32_t)qr;
    } while (u);
    do
        *dst++ = *p++;
    while (p < digits + sizeof(digits));
    return dst;
}

static char *app_append_i32(char *dst, int32_t v)
{
    uint32_t u = (uint32_t)v;
    if (v < 0) {
        *dst++ = '-';
        u = 0u - u;
    }
    return APP_AppendU32(dst, u);
}

/* ---- API level 3: the frequency as the main screen draws it ----
 * ui/main.c with ENABLE_BIG_FREQ: below 1 GHz, "144.800" in the big digits,
 * then the last two digits ("00") in the small font on the lower line, right
 * after them (95 px in all); from 1 GHz, the whole string in the normal font
 * (80 px). The drawing routines do not clip, so x is held where both fit. */
#define APP_FREQ_X_MAX  (128u - 95u)

static void app_draw_frequency(uint32_t f_10hz, uint8_t x, uint8_t line)
{
    char s[16];
    const uint64_t mhz = __aeabi_uidivmod(f_10hz, 100000u);
    uint32_t rest = (uint32_t)(mhz >> 32);
    char *o = APP_AppendU32(s, (uint32_t)mhz);
    *o++ = '.';
    for (char *d = o + 5; d > o; ) {
        const uint64_t qr = __aeabi_uidivmod(rest, 10u);
        *--d = (char)('0' + (uint32_t)(qr >> 32));
        rest = (uint32_t)qr;
    }
    o[5] = '\0';
    if (x > APP_FREQ_X_MAX)
        x = APP_FREQ_X_MAX;
    if ((uint32_t)mhz >= 1000u) {
        UI_PrintString(s, x, 0, line, 8);
        return;
    }
    o += 3;                          /* the last two digits */
    UI_PrintStringSmallNormal(o, (uint8_t)(x + (o - s - 1) * 13 + 3), 0, (uint8_t)(line + 1u));
    *o = '\0';
    UI_DisplayFrequency(s, x, line, false);
}

/* ---- API level 3: RX audio capture on PA4 ----
 * The sequence the PA4 apps proved on the radio (EPIRB 406 first): PA4 has no
 * DC reference of its own, so the MCU DAC (channel 1, output buffer off,
 * software trigger) holds it at mid-scale for the whole capture; the ADC reads
 * channel 4 with the sample time the battery channel 8 was given. One app
 * runs at a time, so the snapshot lives here instead of in each overlay. */
#define APP_AFC_ADC_CH_PA4  4u
#define APP_AFC_SMP4_POS    12u
#define APP_AFC_SMP8_POS    24u
#define APP_AFC_DAC_BIAS    ((1u << 0) | (1u << 1) | (1u << 2) | (7u << 3))  /* EN1 BOFF1 TEN1 TSEL1=111 */
#define APP_AFC_BIAS_CODE   2048u

static struct {
    uint32_t moder, rcc, dac, dhr, sqr3, smpr3;
    bool     open;
} app_afc;

static void app_afc_select_pa4(void)
{
    ADC1->SMPR3 = (app_afc.smpr3 & ~(7u << APP_AFC_SMP4_POS)) |
                  (((app_afc.smpr3 >> APP_AFC_SMP8_POS) & 7u) << APP_AFC_SMP4_POS);
    ADC1->SQR3  = (app_afc.sqr3 & ~0x1Fu) | APP_AFC_ADC_CH_PA4;
}

static void app_afc_select_battery(void)
{
    ADC1->SQR3  = app_afc.sqr3;
    ADC1->SMPR3 = app_afc.smpr3;
}

static void app_af_capture_open(void)
{
    if (app_afc.open)
        return;
    app_afc.moder = GPIOA->MODER;
    app_afc.rcc   = RCC->APBENR1;
    app_afc.dac   = DAC1->CR;
    app_afc.dhr   = DAC1->DHR12R1;
    app_afc.sqr3  = ADC1->SQR3;
    app_afc.smpr3 = ADC1->SMPR3;
    app_afc.open  = true;
    GPIOA->MODER  = app_afc.moder | (3u << 8);      /* PA4 analog */
    RCC->APBENR1  = app_afc.rcc | RCC_APBENR1_DACEN;
    DAC1->CR      = APP_AFC_DAC_BIAS;
    DAC1->DHR12R1 = APP_AFC_BIAS_CODE;
    DAC1->SWTRIGR = 1u;                             /* DHR -> DOR */
    app_afc_select_pa4();
}

static uint16_t app_af_capture_sample(void)
{
    ADC1->CR2 |= ADC_CR2_SWSTART | ADC_CR2_EXTTRIG;
    for (uint16_t n = 0; !(ADC1->SR & ADC_SR_EOC) && n < 2000u; n++) {}
    return (uint16_t)(ADC1->DR & 0x0FFFu);
}

static void app_af_capture_close(void)
{
    if (!app_afc.open)
        return;
    app_afc.open = false;
    app_afc_select_battery();
    DAC1->CR      = app_afc.dac;
    DAC1->DHR12R1 = app_afc.dhr;
    RCC->APBENR1  = app_afc.rcc;
    GPIOA->MODER  = app_afc.moder;
}

/* ---- API level 3: 48 MHz cycle clock ----
 * Re-read the tick until it is stable around the SysTick read. A reload the
 * interrupt has not served yet leaves the tick one behind: then count it and
 * take a fresh, post-reload phase.
 * At every launch the count is set APP_CYC_DIAGNOSTIC_WRAP_S seconds before
 * its 32-bit wrap, as Linux starts jiffies before theirs: an app that compares
 * it without a signed difference fails a few seconds after it starts, every
 * run, instead of once in a while depending on radio uptime. */
#define APP_CYC_HZ                 48000000u
#define APP_CYC_DIAGNOSTIC_WRAP_S  10u
_Static_assert(APP_CYC_DIAGNOSTIC_WRAP_S > 0u &&
               APP_CYC_DIAGNOSTIC_WRAP_S <= INT32_MAX / APP_CYC_HZ,
               "the diagnostic wrap must fit the signed deadline window");
#define APP_CYC_DIAGNOSTIC_START \
    (0u - APP_CYC_HZ * APP_CYC_DIAGNOSTIC_WRAP_S)
static uint32_t app_cyc_base;

static uint32_t app_cycles_raw(void)
{
    uint32_t tick, val;
    do {
        tick = SCHEDULER_GetTick10ms();
        val  = SysTick->VAL;
    } while (tick != SCHEDULER_GetTick10ms());
    if (SCB->ICSR & SCB_ICSR_PENDSTSET_Msk) {
        val = SysTick->VAL;
        tick++;
    }
    return tick * (SysTick->LOAD + 1u) + (SysTick->LOAD - val);
}

static uint32_t app_cycles_48mhz(void)
{
    return app_cycles_raw() + app_cyc_base;
}

/* ---- v2 battery / backlight ---- */
static void app_draw_battery(void)
{
    char t[8];
    UI_DrawStatusBattery(gStatusLine, t);
}
static void app_battery_sample(void)
{
    BATTERY_Sample(false);   /* yields an open capture's ADC by itself */
}

/* BOARD_ADC_GetBatteryInfo() converts whatever channel the ADC is set to, so
 * with a capture open it would read the RX audio as the battery voltage. It
 * calls these two around every conversion: the battery channel 8 for the
 * read, then PA4 back. Any resident battery read is covered that way, not
 * only the battery_sample() service. */
bool APP_AfCaptureYieldAdc(void)
{
    if (!app_afc.open)
        return false;
    app_afc_select_battery();
    return true;
}

void APP_AfCaptureResumeAdc(void)
{
    app_afc_select_pa4();
}

/* ---- v2 TX (beacon) ---- */
static uint8_t app_tx_state(void)
{
    if (TX_freq_check(gTxVfo->pTX->Frequency) != 0 && gTxVfo->TX_LOCK) return 1; /* TX disable */
    if (gBatteryDisplayLevel == 0) return 2;  /* battery low */
    if (gBatteryDisplayLevel > 6)  return 3;  /* voltage high */
    if (gTxVfo->Modulation != MODULATION_FM) return 1;
    return 0;
}
static void     app_tx_tone(uint16_t hz) { BK4819_TransmitTone(false, hz); }
static void     app_tx_mute(bool on)     { if (on) BK4819_EnterTxMute(); else BK4819_ExitTxMute(); }
static void     app_tx_end(void)         { BK4819_ToggleGpioOut(BK4819_GPIO1_PIN29_PA_ENABLE, false); RADIO_SetupRegisters(true); }
static void     app_tx_carrier(bool on)  { BK4819_ToggleGpioOut(BK4819_GPIO1_PIN29_PA_ENABLE, on); }
static uint32_t app_tx_freq(void)        { return gTxVfo->pTX->Frequency; }
/* API level 4: the PA setting of the app's transmissions; the VFO keeps its
 * own power, from which the loader recomputes it when the app returns. */
static uint8_t app_tx_power(uint8_t level)
{
    VFO_Info_t *const vfo = gTxVfo;
    const uint8_t own = vfo->OUTPUT_POWER;
    if (level <= OUTPUT_POWER_HIGH) {
        vfo->OUTPUT_POWER = level;
        RADIO_ConfigureSquelchAndOutputPower(vfo);
        vfo->OUTPUT_POWER = own;
    }
    return own;
}

/* API level 4: RAM-only position supplied by the active K5Viewer link. */
static bool app_gps_position(app_gps_position_t *out)
{
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    if (out != NULL)
        return K5VIEWER_GetGps(&out->lat_cas, &out->lon_cas);
#else
    (void)out;
#endif
    return false;
}

_Static_assert(SETTINGS_MY_CALL_LEN == APP_MY_CALL_MAX,
              "apps size their MyCall buffers with APP_MY_CALL_MAX");

/* The MyCall station callsign, cut to len - 1 characters and NUL-padded to
 * len, so an editor can work in the buffer; empty when unset. A value that
 * my_call_set staged is returned before the loader commits it. */
void APP_MyCall(char *buf, uint8_t len)
{
    char call[SETTINGS_MY_CALL_LEN + 1];
    uint8_t n = 0;
    if (app_state.my_call_pending)
        memcpy(call, app_state.my_call_buf, sizeof(call));
    else
        SETTINGS_FetchMyCall(call);
    while (call[n] && (uint8_t)(n + 1u) < len) {
        buf[n] = call[n];
        n++;
    }
    while (n < len)
        buf[n++] = '\0';
}

/* my_call_set: call[0..len) as MyCall, filtered and staged only. Writing the
 * flash here would reload the sector cache, i.e. overwrite the running app:
 * app_my_call_commit() writes it once the app has returned. */
static void APP_SetMyCall(const char *call, uint8_t len)
{
    char *const buf = app_state.my_call_buf;
    for (uint8_t i = 0; i < SETTINGS_MY_CALL_LEN; i++)
        buf[i] = i < len ? call[i] : '\0';
    SETTINGS_CleanMyCall(buf);
    app_state.my_call_pending = true;
}

/* After the app: write the MyCall it staged, if any. */
static void app_my_call_commit(void)
{
    if (!app_state.my_call_pending)
        return;
    app_state.my_call_pending = false;
    SETTINGS_SaveMyCall(app_state.my_call_buf);
    PY25Q16_InvalidateCache();
}

#ifdef ENABLE_FMRADIO
/* ---- v2 broadcast FM (BK1080), sovereign (no BK4819 dual-watch) ---- */
static void app_fm_enter(uint16_t f, uint8_t b)
{
    BK1080_Init(f, b);
    BK4819_PickRXFilterPathBasedOnFrequency(10320000);   /* FM band antenna filter */
    AUDIO_AudioPathOn();
    gEnableSpeaker = true;
}
static void app_fm_exit(void)
{
    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    BK1080_Init0();
    BK4819_PickRXFilterPathBasedOnFrequency(gRxVfo->pRX->Frequency);   /* restore RX filter */
}
static int8_t   app_fm_valid(uint16_t f, uint16_t lo) { return (int8_t)FM_CheckFrequencyLock(f, lo); }

static void app_fm_state(app_fm_state_t *s, bool write)
{
    if (write) {
        gEeprom.FM_FrequencyPlaying  = s->freq_playing;
        gEeprom.FM_SelectedFrequency = s->sel_freq;
        gEeprom.FM_Band              = s->band & 3u;
        gEeprom.FM_IsMrMode          = s->is_mr ? true : false;
        gEeprom.FM_SelectedChannel   = s->sel_ch;
    } else {
        s->freq_playing = gEeprom.FM_FrequencyPlaying;
        s->sel_freq     = gEeprom.FM_SelectedFrequency;
        s->band         = gEeprom.FM_Band;
        s->is_mr        = gEeprom.FM_IsMrMode;
        s->sel_ch       = gEeprom.FM_SelectedChannel;
    }
}
static void app_fm_commit(void) { app_state.fm_dirty = true; }
#endif

/* Internal callers discard the header on failure, so read directly into their
 * aligned object without another 64-byte stack object and copy. */
static uint8_t app_read_validated_header(uint8_t slot, app_header_t *h)
{
    if (slot >= APP_SLOT_COUNT)
        return APP_ERR_SLOT;

    PY25Q16_ReadBuffer(APP_SLOT_BASE(slot), h, sizeof(*h));

    /* A paged app runs a root of at most APP_OVERLAY_MAX bytes; its code area
     * can take the whole map (checked further by app_leaf_open at launch).
     * The map itself is checked at launch (app_map_read): the scans that
     * list, resolve or shortcut apps only read the 64-byte header. */
    const bool paged = (h->flags & APP_FLAG_PAGED) != 0u;
    const uint32_t code_max = paged ? APP_MAP_MAX * APP_SECTOR_SIZE : APP_OVERLAY_MAX;

    if (h->magic != APP_MAGIC)               return APP_ERR_MAGIC;
    if (h->hdr_version != APP_HDR_VERSION)    return APP_ERR_MAGIC;
    if (h->abi_major != APP_ABI_MAJOR || h->api_min == 0u ||
        h->api_min > APP_API_LEVEL ||
        (paged && h->api_min < APP_API_LEAVES)) return APP_ERR_ABI;
    if (!(h->flags & APP_FLAG_COMMITTED))     return APP_ERR_NOT_COMMITTED;
    if (h->required_caps & ~APP_AVAILABLE_CAPS) return APP_ERR_CAP;
    if (h->code_size < 2u || h->code_size > code_max ||
        (uint32_t)h->entry_off > h->code_size - 2u ||   /* leave room for a 2-byte Thumb insn */
        (h->entry_off & 1u) != 0u ||                   /* entry must be Thumb-aligned (even) */
        app_code_sectors(h) + app_asset_sectors(h->asset_size) +
        APP_LOG_SECTORS(h->flags) > APP_MAP_MAX)
        return APP_ERR_SIZE;

    return APP_OK;
}

/* Resolve an optional configuration-proxy descriptor from the running app's
 * asset prefix.  The descriptor is declarative: resident code knows nothing
 * about APRS or any other editor/target pair. */
static void app_config_proxy_resolve(void)
{
#ifdef ENABLE_FEAT_F4HWN_APRS
    _Static_assert(APP_CONFIG_PROXY_MAX >= APRS_STORE_LEN &&
                   sizeof(app_config_proxy_t) == APRS_STORE_ASSET_OFFSET,
                   "APRS self-owned store exceeds the generic proxy contract");
#endif
    app_state.cfg_proxy        = false;
    app_state.cfg_target_slot  = 0xFFu;
    app_state.cfg_proxy_len    = 0u;
    app_state.cfg_target_offset = 0u;
    app_state.cfg_target_magic = 0u;

    if (app_state.asset_size < sizeof(app_config_proxy_t))
        return;

    app_config_proxy_t proxy;
    PY25Q16_ReadBuffer(APP_SLOT_BASE(app_state.run_slot) + APP_ASSET_OFFSET,
                       &proxy, sizeof(proxy));
    if (proxy.magic != APP_CONFIG_PROXY_MAGIC)
        return;

    /* Once the marker matches, never fall back to the editor's ordinary
     * config area: an invalid or missing target must remain a read-only error. */
    app_state.cfg_proxy = true;
    /* The block lies in the target's header page, which the commit rewrites
     * with one erase. */
    if (proxy.reserved != 0u || proxy.target_len == 0u ||
        proxy.target_len > APP_CONFIG_PROXY_MAX ||
        proxy.target_offset > APP_ASSET_MAX - proxy.target_len)
        return;

    for (uint8_t slot = 0; slot < APP_SLOT_COUNT; slot++) {
        app_header_t target;
        if (app_read_validated_header(slot, &target) != APP_OK ||
            memcmp(target.name, proxy.target_name, APP_NAME_LEN) != 0 ||
            proxy.target_offset > target.asset_size ||
            proxy.target_len > target.asset_size - proxy.target_offset)
            continue;

        uint32_t magic;
        PY25Q16_ReadBuffer(APP_SLOT_BASE(slot) + APP_ASSET_OFFSET +
                           proxy.target_offset, &magic, sizeof(magic));
        if (magic != proxy.target_magic)
            continue;

        app_state.cfg_target_slot   = slot;
        app_state.cfg_target_offset = proxy.target_offset;
        app_state.cfg_target_magic  = proxy.target_magic;
        app_state.cfg_proxy_len     = proxy.target_len;
        return;
    }
}

/* ---- hand-off (API level 3) ----
 * handoff() only resolves the target and stages the message; the launch happens
 * in APP_LaunchOverlay once the running app has returned and its config is
 * committed, so the overlay is never overwritten under the running code. */
_Static_assert(APP_HANDOFF_MAX >= 1u && APP_HANDOFF_MAX <= UINT8_MAX,
               "hand-off lengths are uint8_t: a larger mailbox would wrap the clamp");

/* A header's NUL-padded name against a C string, like strncmp over
 * APP_NAME_LEN: never reads name past its NUL, nor past APP_NAME_LEN bytes. */
static bool app_name_is(const char field[APP_NAME_LEN], const char *name)
{
    for (uint8_t i = 0; i < APP_NAME_LEN; i++) {
        if (field[i] != name[i])
            return false;
        if (name[i] == '\0')
            return true;
    }
    return true;
}

static bool app_handoff(const char *name, const void *msg, uint8_t len)
{
    /* The last call wins: start from an empty mailbox, which a failed call
     * leaves as is.  It also drops a message this app has not read. */
    app_state.handoff_next   = 0;
    app_state.handoff_len    = 0;
    app_state.handoff_unread = false;
    const uint32_t overlay_vma = (uint32_t)PY25Q16_OverlayBuffer();
    for (uint8_t slot = 0; slot < APP_SLOT_COUNT; slot++) {
        app_header_t h;
        if (app_read_validated_header(slot, &h) != APP_OK ||
            h.link_vma != overlay_vma || !app_name_is(h.name, name))
            continue;
        if (len > APP_HANDOFF_MAX)
            len = APP_HANDOFF_MAX;   /* bounds the copy into handoff_buf */
        if (len)
            memcpy(app_state.handoff_buf, msg, len);
        app_state.handoff_len  = len;
        app_state.handoff_from = app_state.run_slot;
        app_state.handoff_next = slot + 1u;
        return true;
    }
    return false;
}

static int16_t app_handoff_read(void *buf, uint8_t max, char *from)
{
    if (!app_state.handoff_unread)
        return -1;
    app_state.handoff_unread = false;   /* read once */
    const uint8_t len = app_state.handoff_len;
    const uint8_t n = len < max ? len : max;   /* bounds the copy into the app's buf */
    if (n)
        memcpy(buf, app_state.handoff_buf, n);
    if (from) {
        PY25Q16_ReadBuffer(APP_SLOT_BASE(app_state.handoff_from) +
                           offsetof(app_header_t, name), from, APP_NAME_LEN);
        from[APP_NAME_LEN] = '\0';
    }
    return len;
}

uint8_t APP_ValidateSlot(uint8_t slot, app_header_t *out_header)
{
    app_header_t h;
    const uint8_t rc = app_read_validated_header(slot, &h);
    /* Preserve the public API: a failed validation leaves out_header intact. */
    if (rc == APP_OK && out_header)
        *out_header = h;
    return rc;
}

uint8_t APP_SlotRevision(void)
{
    return app_state.slot_revision;
}

void APP_NotifySlotChanged(void)
{
    app_state.shortcuts_cached = false;
    app_state.slot_revision++;
#ifdef ENABLE_FEAT_F4HWN_APRS
    APRS_AppSlotsChanged();
#endif
}

/* Position of a shortcut ID in shortcut_slots[], -1 if unknown.  Every
 * position goes through SHORTCUT_POS, which refuses to compile one that is not
 * below APP_SHORTCUT_COUNT: a new shortcut takes the next position and raises
 * the count. */
#define SHORTCUT_POS(p) __extension__ ({                                      \
    _Static_assert((p) < APP_SHORTCUT_COUNT,                                  \
                   "shortcut position not below APP_SHORTCUT_COUNT");        \
    (int8_t)(p); })
static int8_t app_shortcut_index(uint8_t shortcut)
{
    if (shortcut == APP_SHORTCUT_FM)       return SHORTCUT_POS(0);
    if (shortcut == APP_SHORTCUT_FOXHUNT)  return SHORTCUT_POS(1);
    if (shortcut == APP_SHORTCUT_BEACON)   return SHORTCUT_POS(2);
    if (shortcut == APP_SHORTCUT_BEAM)     return SHORTCUT_POS(3);
    if (shortcut == APP_SHORTCUT_TONECALL) return SHORTCUT_POS(4);
    if (shortcut == APP_SHORTCUT_SPECTRUM) return SHORTCUT_POS(5);
    if (shortcut == APP_SHORTCUT_APRS)     return SHORTCUT_POS(6);
    if (shortcut == APP_SHORTCUT_RFLOG)    return SHORTCUT_POS(7);
    return -1;
}
_Static_assert(APP_SLOT_COUNT < 0xFFu, "0xFF marks a shortcut no app holds");

static void app_cache_shortcuts(void)
{
    if (app_state.shortcuts_cached)
        return;

    memset(app_state.shortcut_slots, 0xFF, sizeof(app_state.shortcut_slots));
    const uint32_t overlay_vma = (uint32_t)PY25Q16_OverlayBuffer();

    for (uint8_t slot = 0; slot < APP_SLOT_COUNT; slot++) {
        app_header_t h;
        if (app_read_validated_header(slot, &h) != APP_OK || h.link_vma != overlay_vma)
            continue;

        const uint8_t shortcut = (uint8_t)((h.flags & APP_FLAG_SHORTCUT_MASK) >>
                                           APP_FLAG_SHORTCUT_SHIFT);
        const int8_t index = app_shortcut_index(shortcut);
        if (index >= 0 && app_state.shortcut_slots[index] == 0xFFu)
            app_state.shortcut_slots[index] = slot;   /* the first app wins */
    }

    app_state.shortcuts_cached = true;
}

/* Slot of the app holding a shortcut ID, 0xFF if none. */
static uint8_t app_shortcut_slot(uint8_t shortcut)
{
    const int8_t index = app_shortcut_index(shortcut);
    if (index < 0)
        return 0xFFu;
    app_cache_shortcuts();
    return app_state.shortcut_slots[index];
}

bool APP_OverlayShortcutInstalled(uint8_t shortcut)
{
    return app_shortcut_slot(shortcut) != 0xFFu;
}

uint8_t APP_LaunchOverlayShortcut(uint8_t shortcut)
{
    const uint8_t slot = app_shortcut_slot(shortcut);
    return slot != 0xFFu ? APP_LaunchOverlay(slot) : APP_ERR_MAGIC;
}

uint8_t APP_SlotInfo(uint8_t slot, app_header_t *out_header)
{
    if (slot >= APP_SLOT_COUNT)
        return APP_ERR_SLOT;
    app_header_t local;
    app_header_t *h = out_header ? out_header : &local;
    /* Slot info returns the raw header even when its magic is invalid. A
     * header of another version (the fixed slots of version 1) is no app:
     * its pages are free. */
    PY25Q16_ReadBuffer(APP_SLOT_BASE(slot), h, sizeof(*h));
    return (h->magic == APP_MAGIC && h->hdr_version == APP_HDR_VERSION)
        ? APP_OK : APP_ERR_MAGIC;
}

uint8_t APP_SlotOrder(uint8_t slot)
{
    uint8_t order = APP_ORDER_NONE;
    if (slot < APP_SLOT_COUNT)
        PY25Q16_ReadBuffer(APP_SLOT_BASE(slot) + APP_ORDER_OFFSET,
                           &order, sizeof(order));
    return order < APP_SLOT_COUNT ? order : APP_ORDER_NONE;
}

/* Patch only the first sector. The app header, local config and assets stay in
 * the workspace while the sector is erased and programmed back. */
uint8_t APP_SlotSetOrder(uint8_t slot, uint8_t order)
{
    if (slot >= APP_SLOT_COUNT)
        return APP_ERR_SLOT;
    if (order >= APP_SLOT_COUNT)
        return APP_ERR_SIZE;

    app_header_t h;
    if (APP_SlotInfo(slot, &h) != APP_OK || !(h.flags & APP_FLAG_COMMITTED))
        return APP_ERR_MAGIC;
    if (APP_SlotOrder(slot) == order)
        return APP_OK;

    const uint32_t base = APP_SLOT_BASE(slot);
    uint8_t *const ws = PY25Q16_OverlayBuffer();
    PY25Q16_InvalidateCache();
    PY25Q16_ReadBuffer(base, ws, APP_SECTOR_SIZE);
    ws[APP_ORDER_OFFSET] = order;
    PY25Q16_OverlayWriteSector(base);
    return APP_OK;
}

/* A freshly installed image has erased metadata, and so has every app of a
 * radio updated from API level 4. Give it the position the launcher already
 * shows it at (app_scan_slots: the valid orders first, a duplicate keeping
 * the lower slot, then the other apps in the free positions by physical
 * slot), so that fixing it changes nothing on screen: the apps of an updated
 * radio keep their slot order, and a new app comes after them. UVStudio may
 * later rewrite all positions to reorder the list without touching any app's
 * pages. */
uint8_t APP_SlotEnsureOrder(uint8_t slot)
{
    if (slot >= APP_SLOT_COUNT)
        return APP_ERR_SLOT;
    app_header_t current;
    if (APP_SlotInfo(slot, &current) != APP_OK ||
        !(current.flags & APP_FLAG_COMMITTED))
        return APP_ERR_MAGIC;
    if (APP_SlotOrder(slot) != APP_ORDER_NONE)
        return APP_OK;

    /* The positions the other apps hold, and how many apps without one come
     * before this slot: this app takes the free position after theirs. */
    uint8_t used[(APP_SLOT_COUNT + 7u) / 8u];
    uint8_t before = 0u;
    memset(used, 0, sizeof(used));
    for (uint8_t candidate = 0u; candidate < APP_SLOT_COUNT; candidate++)
    {
        if (candidate == slot)
            continue;
        app_header_t h;
        if (APP_SlotInfo(candidate, &h) != APP_OK ||
            !(h.flags & APP_FLAG_COMMITTED))
            continue;
        const uint8_t order = APP_SlotOrder(candidate);
        const uint8_t bit = (uint8_t)(1u << (order & 7u));
        if (order < APP_SLOT_COUNT && !(used[order >> 3] & bit))
            used[order >> 3] |= bit;
        else if (candidate < slot)
            before++;
    }
    for (uint8_t order = 0u; order < APP_SLOT_COUNT; order++)
        if (!(used[order >> 3] & (uint8_t)(1u << (order & 7u))) && before-- == 0u)
            return APP_SlotSetOrder(slot, order);
    return APP_ERR_SIZE;
}

/* ---- API level 5: the record log ----
 * Two parts, shown as one list, newest first: the app's queue, records it
 * keeps in its own RAM (app_log_queue_t, newest first), then the log proper,
 * in the log sectors of the running app (APP_FLAG_LOG: the sectors past its
 * code and its assets, APP_LOG_SECTORS_MAX at most). FLUSH moves the queue to
 * the log, oldest first. Without a log sector the queue is all there is, and
 * FLUSH leaves it as it is.
 *
 * The log sectors make a ring, written in their order. A log sector starts
 * with its generation, programmed right after its erase: the sector with the
 * highest generation is the newest, the ones before it in the ring are older,
 * and full. Then come the records, one after the other, each in a place of
 * its own size: a start word (this power-on's tag in the upper 24 bits, the
 * bytes stored in the low byte), an end word, the bytes stored (rounded up to
 * 4). Those are the whole record, or with APP_LOG_LEN_AT, the record up to its
 * length byte and the bytes that byte counts. The start word is programmed
 * first, so the place after the last one started is always blank and the walk
 * from the first record finds every place; then the record; the end word (0)
 * last, so a record a switch-off cut short reads as lost. When the next record
 * does not fit in the newest sector, it erases the next one in the ring, which
 * becomes the newest: the records it held, the oldest, are dropped. Every
 * erase and program goes straight to the flash (the *Physical driver calls,
 * which only drop the cache), never through the sector cache the app runs
 * from. The pool lies above the config banks, where physical and mapped
 * addresses are the same. */
#define APP_LOG_TAG_SIZE  8u
#define APP_LOG_FREE      0xFFFFFFFFu   /* an erased word */

_Static_assert(APP_LOG_REC_MAX <= 0xFFu,
               "the bytes stored must fit the start word's low byte");

typedef struct {
    uint32_t start;    /* app_log_boot's upper 24 bits | the bytes stored */
    uint32_t done;     /* 0 once the record is complete                   */
} app_log_tag_t;

/* Zeroed at each launch and OPEN: nothing open (size 0), no queue, no log. */
static struct {
    void *const *queue;    /* the app's queue (OPEN), or NULL               */
    uint8_t *queued;       /* its count, kept by the app                    */
    uint32_t cur;          /* the newest sector's address; 0: none written  */
    uint32_t gen;          /* its generation                                */
    uint16_t used;         /* its bytes used: where its next record goes    */
    uint16_t held;         /* records in the log, every sector              */
    uint16_t count[APP_LOG_SECTORS_MAX];   /* records in each log sector    */
    uint8_t  size;         /* record bytes; 0: not open                     */
    uint8_t  len_at;       /* offset of the length byte + 1; 0: whole records */
    uint8_t  first;        /* logical sector of the first log sector        */
    uint8_t  sectors;      /* log sectors: 0 (no log) to APP_LOG_SECTORS_MAX */
    uint8_t  newest;       /* the newest log sector, 0-based                */
} app_log;

/* This power-on's tag, in the upper 24 bits: a record that carries it was
 * written since, so the ticks_ms values in it count from the same origin.
 * Drawn at the first OPEN, from the generator each launch mixes with RSSI
 * noise; never 0, and bit 31 clear: a start word is never an erased word. */
static uint32_t app_log_boot;

static uint32_t app_log_queued(void)
{
    return app_log.queued ? *app_log.queued : 0u;
}

/* Address of log sector i (0-based); 0 when the map lacks it, which the map
 * check at launch rules out. */
static uint32_t app_log_sector(uint32_t i)
{
    return app_sector_addr(app_state.run_slot, app_log.first + i);
}

/* Walks the records of a sector from its first one, n at most: returns how
 * many it passed, and in *off the offset of the place past them. A start
 * word that is no record's (left by an erase a switch-off cut short) ends the
 * walk with the sector taken as full. */
static uint32_t app_log_walk(uint32_t sector, uint32_t n, uint32_t *off)
{
    uint32_t i = 0u, o = 4u;
    while (i < n && o + APP_LOG_TAG_SIZE < APP_SECTOR_SIZE) {
        uint32_t w;
        PY25Q16_ReadBuffer(sector + o, &w, sizeof(w));
        if (w == APP_LOG_FREE)
            break;
        w &= 0xFFu;
        if (!w || w > app_log.size) {
            o = APP_SECTOR_SIZE;
            break;
        }
        o += APP_LOG_TAG_SIZE + ((w + 3u) & ~3u);
        i++;
    }
    *off = o;
    return i;
}

static int32_t app_log_open(uint32_t arg, const app_log_queue_t *q)
{
    const uint32_t size = arg & 0xFFFFu;
    memset(&app_log, 0, sizeof(app_log));
    if (!size || size > APP_LOG_REC_MAX || (arg >> 16) > size)
        return APP_LOG_BAD_ARG;
    app_log.size   = (uint8_t)size;
    app_log.len_at = (uint8_t)(arg >> 16);
    if (q) {
        app_log.queue  = q->rec;
        app_log.queued = q->count;
    }
    if (!app_log_boot)
        app_log_boot = (app_rand32() >> 1) | 0x100u;

    /* The log sectors follow the code and the assets (the header and the map
     * were checked at launch). */
    if (!app_state.log_sectors)
        return APP_LOG_NO_AREA;
    app_log.first   = (uint8_t)(app_state.asset_sector +
                                app_asset_sectors(app_state.asset_size));
    app_log.sectors = app_state.log_sectors;

    /* Count the records of every sector; the newest one, the highest
     * generation, also gives the place of the next record. */
    for (uint32_t i = 0u; i < app_log.sectors; i++) {
        const uint32_t sector = app_log_sector(i);
        uint32_t gen = APP_LOG_FREE;
        if (sector)
            PY25Q16_ReadBuffer(sector, &gen, sizeof(gen));
        if (gen == APP_LOG_FREE)
            continue;
        uint32_t off;
        app_log.count[i] = (uint16_t)app_log_walk(sector, APP_SECTOR_SIZE, &off);
        app_log.held = (uint16_t)(app_log.held + app_log.count[i]);
        if (!app_log.cur || gen > app_log.gen) {
            app_log.cur    = sector;
            app_log.gen    = gen;
            app_log.newest = (uint8_t)i;
            app_log.used   = (uint16_t)off;
        }
    }
    return 0;
}

static int32_t app_log_read(uint32_t back, void *rec)
{
    const uint32_t queued = app_log_queued();
    if (back < queued) {
        memcpy(rec, app_log.queue[back], app_log.size);
        return (int32_t)app_log.size + APP_LOG_THIS_BOOT;
    }
    back -= queued;
    int32_t rc = APP_LOG_BAD_ARG;
    uint32_t len = 0u;
    if (back < app_log.held) {
        /* The newest sector's records, then back along the ring. */
        uint32_t i = app_log.newest;
        while (back >= app_log.count[i]) {
            back -= app_log.count[i];
            i = (i ? i : app_log.sectors) - 1u;
        }
        const uint32_t sector = app_log_sector(i);
        uint32_t off;
        app_log_walk(sector, app_log.count[i] - 1u - back, &off);
        app_log_tag_t tag;
        PY25Q16_ReadBuffer(sector + off, &tag, sizeof(tag));
        const uint32_t n = tag.start & 0xFFu;
        rc = APP_LOG_LOST;
        if (tag.done == 0u && n <= app_log.size) {
            len = n;
            PY25Q16_ReadBuffer(sector + off + APP_LOG_TAG_SIZE, rec, len);
            rc = (int32_t)len +
                 (((tag.start ^ app_log_boot) & ~0xFFu) ? 0 : APP_LOG_THIS_BOOT);
        }
    }
    memset((uint8_t *)rec + len, 0, app_log.size - len);
    return rc;
}

/* The queue to the log, its oldest record first. When a record does not fit
 * in the newest sector (or none was written yet), it starts the next one in
 * the ring: erased (35 ms typically, 300 ms at worst), then given the next
 * generation. */
static void app_log_flush(void)
{
    if (!app_log.sectors)
        return;
    while (app_log_queued()) {
        const uint8_t *rec = app_log.queue[*app_log.queued - 1u];
        /* The bytes stored, rounded up to 4 within the record: an app may
         * keep a mark in the byte past an empty tail. */
        uint32_t len = app_log.len_at ? app_log.len_at + rec[app_log.len_at - 1u]
                                      : app_log.size;
        len = (len + 3u) & ~3u;
        if (len > app_log.size)
            len = app_log.size;
        const uint32_t place = APP_LOG_TAG_SIZE + ((len + 3u) & ~3u);
        if (!app_log.cur || app_log.used + place > APP_SECTOR_SIZE) {
            uint32_t i = 0u;
            if (app_log.cur && app_log.newest + 1u < app_log.sectors)
                i = app_log.newest + 1u;
            const uint32_t sector = app_log_sector(i);
            if (!sector)
                return;
            app_log.held = (uint16_t)(app_log.held - app_log.count[i]);
            app_log.count[i] = 0u;
            app_log.gen++;
            PY25Q16_SectorErasePhysical(sector);
            PY25Q16_WriteBufferPhysical(sector, &app_log.gen, sizeof(app_log.gen));
            app_log.cur    = sector;
            app_log.newest = (uint8_t)i;
            app_log.used   = 4u;
        }
        const uint32_t addr = app_log.cur + app_log.used;
        const app_log_tag_t tag = { (app_log_boot & ~0xFFu) | len, 0u };
        PY25Q16_WriteBufferPhysical(addr, &tag.start, sizeof(tag.start));
        PY25Q16_WriteBufferPhysical(addr + APP_LOG_TAG_SIZE, rec, len);
        PY25Q16_WriteBufferPhysical(addr + 4u, &tag.done, sizeof(tag.done));
        app_log.count[app_log.newest]++;
        app_log.held++;
        app_log.used = (uint16_t)(app_log.used + place);
        (*app_log.queued)--;
    }
}

static void app_log_clear(void)
{
    if (app_log.queued)
        *app_log.queued = 0u;
    for (uint32_t i = 0u; i < app_log.sectors; i++) {
        const uint32_t sector = app_log_sector(i);
        if (sector)
            PY25Q16_SectorErasePhysical(sector);
        app_log.count[i] = 0u;
    }
    app_log.cur  = 0u;
    app_log.held = 0u;
}

static int32_t app_rec_log(uint8_t op, uint32_t arg, void *rec)
{
    switch (op) {
    case APP_LOG_OPEN: {
        const int32_t rc = app_log_open(arg, rec);
        if (rc < 0)
            return rc;
        break;
    }
    case APP_LOG_COUNT:
        break;
    case APP_LOG_READ:
        return app_log_read(arg, rec);
    case APP_LOG_FLUSH:
        app_log_flush();
        break;
    case APP_LOG_CLEAR:
        app_log_clear();
        break;
    default:
        return APP_LOG_BAD_ARG;
    }
    return (int32_t)(app_log_queued() + app_log.held);
}

/* The CRC asset_crc keeps (its low 16 bits) of the assets of the app in
 * slot: the header page's part from head, in RAM, then the asset sectors'
 * from the flash. */
static bool app_assets_crc(uint8_t slot, const app_header_t *h, const uint8_t *head,
                           uint32_t *crc)
{
    const uint32_t n = h->asset_size < APP_ASSET_MAX ? h->asset_size : APP_ASSET_MAX;
    *crc = MB_Crc32Bytes(head, n);
    return h->asset_size <= APP_ASSET_MAX ||
           app_span(slot, (1u + app_code_sectors(h)) * APP_SECTOR_SIZE, crc,
                    h->asset_size - APP_ASSET_MAX, APP_SPAN_CRC);
}

/* Write back the header page of the app in slot, held in the workspace, its
 * assets patched there: their new CRC goes with them in the same erase. */
static void app_assets_write(uint8_t slot, uint8_t *ws)
{
    uint32_t crc;
    if (!app_assets_crc(slot, (const app_header_t *)ws, ws + APP_ASSET_OFFSET, &crc))
        return;
    const uint16_t crc16 = (uint16_t)crc;
    memcpy(ws + offsetof(app_header_t, asset_crc), &crc16, sizeof(crc16));
    PY25Q16_OverlayWriteSector(APP_SLOT_BASE(slot));
}

/* APP_FLAG_SAVE_SCREEN: the screen the app left in the display buffers replaces
 * the last APP_SCREEN_SAVE_LEN bytes of its assets. Nothing was staged: those
 * buffers are resident RAM, and the overlay the app just left is free again to
 * hold the header sector while it is patched (screen, asset CRC) and written
 * back with one erase. An unchanged screen costs no write. The block must lie
 * in the header page. */
static void app_screen_save(uint8_t slot, uint16_t asset_size, uint8_t *ws)
{
    if (asset_size < APP_SCREEN_SAVE_LEN || asset_size > APP_ASSET_MAX)
        return;
    uint8_t *const screen = ws + APP_ASSET_OFFSET + asset_size - APP_SCREEN_SAVE_LEN;
    PY25Q16_InvalidateCache();           /* the overlay held app code */
    PY25Q16_ReadBuffer(APP_SLOT_BASE(slot), ws, APP_SECTOR_SIZE);
    if (!memcmp(screen, gStatusLine, sizeof(gStatusLine)) &&
        !memcmp(screen + sizeof(gStatusLine), gFrameBuffer, sizeof(gFrameBuffer)))
        return;
    memcpy(screen, gStatusLine, sizeof(gStatusLine));
    memcpy(screen + sizeof(gStatusLine), gFrameBuffer, sizeof(gFrameBuffer));
    app_assets_write(slot, ws);
}

/* All services are immutable.  Keeping the table in flash avoids rebuilding a
 * roughly quarter-kilobyte automatic object on every launch and removes that
 * object from the launcher's stack frame.  Callbacks must also obey the ABI's
 * no-external-flash-write rule while entry() is running; the resume journal
 * and rec_log write without the sector cache, which is what that rule is for. */
/* RAM layout for sys_debug (Core/py32f071xb.ld), in every build. This
 * firmware has no stack probe (the UV-K10 Pro's ENABLE_STACK_PROBE): probe
 * stays NULL, which app_api.h allows. */
extern uint8_t __aprs_shared_start;
extern uint8_t _ebss;
extern uint8_t _estack;

static const app_debug_t app_debug = {
    .version    = APP_DEBUG_VERSION,
    .size       = sizeof(app_debug_t),
    .ram_start  = (const void *)0x20000000u,
    .static_end = &__aprs_shared_start,
    .shared_end = &_ebss,
    .stack_top  = &_estack,
};

static const app_api_t app_api = {
    .abi_major        = APP_ABI_MAJOR,
    .api_level        = APP_API_LEVEL,
    .api_size         = sizeof(app_api_t),
    .fb               = gFrameBuffer,
    .display_clear    = UI_DisplayClear,
    .status_clear     = UI_StatusClear,
    .draw_line        = UI_DrawLineBuffer,
    .draw_rect        = UI_DrawRectangleBuffer,
    .print_bold       = UI_PrintStringSmallBold,
    .print_tiny       = GUI_DisplaySmallest,
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    .blit_full        = app_blit_full,
#else
    .blit_full        = ST7565_BlitFullScreen,
#endif
    .blit_line        = ST7565_BlitLine,
    .blit_status      = ST7565_BlitStatusLine,
    .get_key          = app_get_key,
    .delay_ms         = SYSTEM_DelayMs,
    .play_tone        = app_play_tone,
    .led              = app_led,
    .print_normal     = UI_PrintStringSmallNormal,
    .print_inverse    = GUI_DisplaySmallestInverse,
    .display_freq     = UI_DisplayFrequency,
    .rssi_dbm         = app_rssi_dbm,
    .bk_read          = app_bk_read,
    .bk_write         = app_bk_write,
    .set_agc          = BK4819_SetAGC,
    .set_af           = app_set_af,
    .audio_path       = app_audio_path,
    .prepare_tone     = app_prepare_tone,
    .play_tone_raw    = app_play_tone_raw,
    .tones_off_rx     = BK4819_TurnsOffTones_TurnsOnRX,
    .rx_freq          = app_rx_freq,
    .cfg_load         = app_cfg_load,
    .cfg_save         = app_cfg_save,
    .draw_battery     = app_draw_battery,
    .battery_sample   = app_battery_sample,
    .backlight_on     = app_backlight_on,
    .backlight_update = app_backlight_update,
    .audio_scope      = UI_DisplayAudioScopeOverlay,
    .status_line      = gStatusLine,
    .tx_state         = app_tx_state,
    .tx_set_params    = RADIO_SetTxParameters,
    .tx_tone          = app_tx_tone,
    .tx_mute          = app_tx_mute,
    .tx_end           = app_tx_end,
    .tx_carrier       = app_tx_carrier,
    .tx_freq          = app_tx_freq,
    .my_call          = APP_MyCall,
    .print_string     = UI_PrintString,
#ifdef ENABLE_FMRADIO
    .fm_enter         = app_fm_enter,
    .fm_exit          = app_fm_exit,
    .fm_set_freq      = BK1080_SetFrequency,
    .fm_lo            = BK1080_GetFreqLoLimit,
    .fm_hi            = BK1080_GetFreqHiLimit,
    .fm_mute          = BK1080_Mute,
    .fm_valid         = app_fm_valid,
    .fm_channels      = gFM_Channels,
    .fm_state         = app_fm_state,
    .fm_commit        = app_fm_commit,
#endif
    .nav_dir          = app_nav_dir,
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
    .beam_prepare     = app_beam_prepare,
    /* APP_CAP_BEAM2: beam_leave, beam_send, beam_rx and beam_rx_poll stay
     * NULL, the app drives the FSK modem through bk_read/bk_write. */
    .beam_get         = app_beam_get,
    .beam_save        = app_beam_save,
    .beam_draw        = app_beam_draw,
#endif
    .ticks_ms         = app_ticks_ms,
    .rand32           = app_rand32,
    .asset_read       = app_asset_read,
    .idivmod          = __aeabi_idivmod,
    .uidivmod         = __aeabi_uidivmod,
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_INFO
    .sys_edition         = Edition,
    .sys_version         = DisplayVersion,
    .sys_build_date      = BuildDate,
    .sys_build_time      = BuildTime,
    .sys_build_commit    = BuildCommit,
    .sys_flash_end       = &_eflash_used,
    .sys_ram_end         = &_ebss,
    .sys_battery_voltage = &gBatteryVoltageAverage,
    .sys_battery_type    = &gEeprom.BATTERY_TYPE,
    .sys_battery_percent = BATTERY_VoltsToPercent,
    .sys_storage_read    = PY25Q16_ReadBuffer,
    .sys_stack_free_now  = STACK_FreeNow,
    .sys_stack_free_min  = STACK_FreeMinimum,
#endif
    .append_i32          = app_append_i32,
    .af_capture_open     = app_af_capture_open,
    .af_capture_sample   = app_af_capture_sample,
    .af_capture_close    = app_af_capture_close,
    .cycles_48mhz        = app_cycles_48mhz,
    .draw_frequency      = app_draw_frequency,
    .append_u32          = APP_AppendU32,
    /* Outside the block above: the hand-off is a loader service, available
     * wherever overlay apps are (this whole file), with or without the
     * system information; inside it, an app would call a NULL pointer. */
    .handoff             = app_handoff,
    .handoff_read        = app_handoff_read,
    .tx_prepare          = RADIO_PrepareTx,
#ifdef APP_SERIAL
    .serial_read         = app_serial_read,
    .serial_write        = app_serial_write,
    .serial_ctl          = app_serial_ctl,
#endif
    .blit_page           = ST7565_BlitScreen,
    .lcd_feed            = ST7565_Feed,
    .viewer_update       = app_viewer_update,
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
    .vfo_stage           = app_vfo_stage,
#endif
    .mr                  = app_mr,
    .tx_power            = app_tx_power,
    .gps_position        = app_gps_position,
    .leaf_load           = app_leaf_load,
    .radio_ctl           = app_radio_ctl,
    .rec_log             = app_rec_log,
#ifdef ENABLE_FEAT_F4HWN_APRS
    .aprs_ctl            = APRS_Ctl,
#endif
    .sys_debug           = &app_debug,
    .my_call_set         = APP_SetMyCall,
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG
    .rflog_ctl           = RXTX_LOG_AppCtl,
#endif
#ifdef ENABLE_FEAT_F4HWN_EXT_FLASH_RW
    .flash_ctl           = app_flash_ctl,
#endif
};

/* Hand-off guards: a chain of apps that hand off to each other for ever (a
 * bug, or two apps that each start the other) would otherwise only end with a
 * power cycle, and commit their config to flash on every hop.  A long EXIT
 * press between two apps ends it; so do APP_HANDOFF_FAST_HOPS hand-offs in a
 * row from apps that each ran less than APP_HANDOFF_FAST_10MS, faster than
 * a user reads a screen and presses a key. */
#define APP_HANDOFF_FAST_10MS 30u   /* 300 ms */
#define APP_HANDOFF_FAST_HOPS 8u

/* Commit the staged config of the app in slot, named name: to its own config
 * area, or to the bounded target asset selected by a validated proxy
 * descriptor. Never while an app runs: the sector cache is its code, and the
 * proxy path also uses it as a workspace, to patch the block and the asset CRC
 * of the same sector with one erase. An unchanged block costs no write. */
static void app_cfg_commit(uint8_t slot, const char *name)
{
    if (!app_state.cfg_len)
        return;

    if (app_state.cfg_proxy && app_state.cfg_target_slot < APP_SLOT_COUNT) {
        app_header_t target;
        uint8_t *const ws = PY25Q16_OverlayBuffer();
        const uint8_t target_slot = app_state.cfg_target_slot;
        /* The block lies in the header page (app_config_proxy_resolve); the
         * assets past it, in sectors of their own, keep their bytes and only
         * go into the new asset CRC. */
        if (app_read_validated_header(target_slot, &target) == APP_OK &&
            app_state.cfg_target_offset <= target.asset_size &&
            app_state.cfg_len <= target.asset_size - app_state.cfg_target_offset &&
            app_state.cfg_target_offset + app_state.cfg_len <= APP_ASSET_MAX) {
            uint8_t *const block = ws + APP_ASSET_OFFSET + app_state.cfg_target_offset;
            PY25Q16_ReadBuffer(APP_SLOT_BASE(target_slot), ws, APP_SECTOR_SIZE);
            if (!memcmp(block, &app_state.cfg_target_magic,
                        sizeof(app_state.cfg_target_magic)) &&
                memcmp(block, app_state.cfg_buf, app_state.cfg_len)) {
                memcpy(block, app_state.cfg_buf, app_state.cfg_len);
                app_assets_write(target_slot, ws);
            }
        }
    } else if (!app_state.cfg_proxy) {
        const uint32_t base = APP_SLOT_BASE(slot);
        PY25Q16_WriteBuffer(base + APP_CFG_OFFSET,
                           app_state.cfg_buf, app_state.cfg_len, false);
        PY25Q16_WriteBuffer(base + APP_CFG_OWNER, name, APP_NAME_LEN, false);
    }
    PY25Q16_InvalidateCache();
}

/* A paged app at launch: check its whole code area in the flash, sector by
 * sector through its map, then its directory against that area and the
 * overlay; on success fill *dir with the root to load and arm leaf_load(). */
static bool app_leaf_open(uint8_t slot, const app_header_t *h, app_leaf_dir_t *dir)
{
    app_leaf_dir_t d;
    uint32_t crc = 0u;
    if (!app_span(slot, APP_CODE_OFFSET, &d, sizeof(d), APP_SPAN_READ) ||
        !app_span(slot, APP_CODE_OFFSET, &crc, h->code_size, APP_SPAN_CRC) ||
        crc != h->code_crc32 || d.magic != APP_LEAF_MAGIC || d.count > APP_LEAF_MAX)
        return false;

    const uint32_t table_end = sizeof(d) + (uint32_t)d.count * sizeof(app_leaf_t);
    if (d.root_off < table_end || d.root_off > h->code_size ||
        d.root_size < 2u || d.root_size > h->code_size - d.root_off ||
        (uint32_t)h->entry_off > d.root_size - 2u ||
        d.win_off < d.root_size || d.win_off > APP_OVERLAY_MAX ||
        d.win_size > APP_OVERLAY_MAX - d.win_off ||
        ((d.win_off | d.win_size) & 3u) != 0u)
        return false;

    *dir = d;
    app_state.leaf_count     = d.count;
    app_state.leaf_win_off   = d.win_off;
    app_state.leaf_win_size  = d.win_size;
    app_state.leaf_code_size = h->code_size;
    return true;
}

static uint8_t app_launch(uint8_t slot)
{
    app_header_t h;
    uint8_t rc = app_read_validated_header(slot, &h);
    if (rc != APP_OK)
        return rc;
    if (app_state.silent_service && !(h.flags & APP_FLAG_SILENT_SERVICE))
        return APP_ERR_CAP;

    /* The app's absolute data references only resolve if it runs at the exact
     * VMA it was linked for. The overlay VMA varies with the firmware's RAM
     * layout (per preset/features), so the app records its link VMA and we
     * refuse a mismatch cleanly instead of jumping into misaddressed code. */
    uint8_t *ws = PY25Q16_OverlayBuffer();
    if (h.link_vma != (uint32_t)ws)
        return APP_ERR_VMA;

    /* Flush and suspend RF logging before the sector cache becomes executable
     * app code. Both a pending RX and an app-owned TX could otherwise write a
     * log entry through the same 4 KiB buffer and overwrite the running app. */
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG
    RXTX_LOG_Suspend();
#endif

    /* Repurpose the sector cache: drop any cached config sector, load the code
     * straight in (ReadBuffer bypasses the cache), and verify it in RAM before
     * trusting it. Zeroing first leaves the app's .bss clean. The assets are
     * verified first through the same buffer: a slot written by a host that
     * does not know the asset area (older UV Studio) is refused here instead of
     * handing the app unprogrammed flash. A plain app loads its whole code;
     * a paged app (API level 5) only its root, once its code area checks out.
     * First of all, the page map, through the same buffer: it must list
     * exactly the sectors the header asks for (code, assets, log), which every
     * access through the map relies on from then on. */
    PY25Q16_InvalidateCache();
    const uint32_t code_sectors = app_code_sectors(&h);
    bool ok = app_map_read(slot, (app_map_t *)ws) &&
              ((const app_map_t *)ws)->count == code_sectors +
                  app_asset_sectors(h.asset_size) + APP_LOG_SECTORS(h.flags);
#ifdef ENABLE_FEAT_F4HWN_EXT_FLASH_RW
    if (ok)
        app_flash_remember_app(slot, (const app_map_t *)ws);
    else
        memset(app_state.flash_owned, 0, sizeof(app_state.flash_owned));
#endif
    if (ok && h.asset_size) {
        const uint32_t n = h.asset_size < APP_ASSET_MAX ? h.asset_size : APP_ASSET_MAX;
        uint32_t crc;
        PY25Q16_ReadBuffer(APP_SLOT_BASE(slot) + APP_ASSET_OFFSET, ws, n);
        ok = app_assets_crc(slot, &h, ws, &crc) && (uint16_t)crc == h.asset_crc;
    }
    app_leaf_dir_t root = { .root_crc32 = h.code_crc32, .root_size = (uint16_t)h.code_size };
    app_state.leaf_count = 0u;
    app_state.leaf_cur   = APP_LEAF_NONE;
    memset(&app_log, 0, sizeof(app_log));   /* no record log until this app opens its own */
    if (ok && (h.flags & APP_FLAG_PAGED))
        ok = app_leaf_open(slot, &h, &root);
    memset(ws, 0, APP_OVERLAY_MAX);
    if (ok) {
        ok = app_span(slot, APP_CODE_OFFSET + root.root_off, ws, root.root_size,
                      APP_SPAN_READ) &&
             MB_Crc32Bytes(ws, root.root_size) == root.root_crc32;
    }

    if (!ok) {
        PY25Q16_InvalidateCache();
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG
        RXTX_LOG_Resume();
#endif
        return APP_ERR_CRC;
    }

#ifdef ENABLE_FEAT_F4HWN_APRS
    /* Resident APRS samples PA4 from a 9.6 kHz interrupt: the app may capture
     * PA4 itself, and the main loop that decodes stops while it runs. Give the
     * app ADC1, the DAC, the CPU and the RAM of the RX buffers; APRS RX starts
     * RX again itself (aprs_ctl), the main loop re-arms it afterwards. */
    APRS_Suspend();
#endif

    /* Ensure every store to the overlay is visible before we branch into it. */
    __DSB();
    __ISB();

    app_state.run_slot     = slot;   /* for cfg_load / cfg_save / asset_read */
    app_state.asset_size   = h.asset_size;
    app_state.asset_sector = (uint8_t)(1u + code_sectors);
    app_state.log_sectors  = (uint8_t)APP_LOG_SECTORS(h.flags);
    app_state.cfg_len      = 0;
    app_config_proxy_resolve();
    app_rng_mix();
#ifdef ENABLE_FMRADIO
    app_state.fm_dirty = false;
#endif
    app_state.pending_kind = 0u;

    /* Log the launch, after making room for the run if little is left; a
     * hand-off launch with its sender and message, for a resume. */
    app_state.journal_pending = false;
    if (!app_state.silent_service) {
        const uint8_t sent = app_state.handoff_unread ?
                             (uint8_t)(1u + app_state.handoff_len) : 0u;
        app_journal_write(slot, &app_state.handoff_from, sent,
                          APP_JOURNAL_RESERVE, sent != 0u);

        app_state.allow_screen_saver = (h.flags & APP_FLAG_SCREEN_SAVER) != 0;
        app_state.screen_saver_wake = false;
        APP_ModalScreenSaverExit();
        BACKLIGHT_TurnOn();
    }

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    /* The caller enters from a debounced key event, so the resident key state
     * still contains that trigger while the modal app is running. Clear it so
     * K5Viewer is allowed to mirror overlay frames immediately. */
    if (!app_state.silent_service) {
        gKeyReading0 = KEY_INVALID;
        gKeyReading1 = KEY_INVALID;
    }
#endif

    /* Pin RX to the user-selected VFO before the app runs. Under dual watch
     * gRxVfo is whichever VFO the receiver was parked on when F+7 was pressed,
     * so an RF app (FoxHunt, a future S-meter, ...) would measure and display a
     * VFO the user did not pick - sometimes A, sometimes B. Point RX at the
     * selected (TX) VFO and retune so rx_freq(), rssi_dbm() and the tuned
     * hardware all agree on the selected channel. gCurrentVfo follows too:
     * RADIO_SetTxParameters keys it, and dual watch may have left it on the
     * other VFO, so a TX app (APRS TX, Beacon, SSTV) would transmit there while
     * tx_freq() shows the selected one. Save all three pointers:
     * radio apps such as BEAM temporarily replace them while they run. */
    const uint8_t     saved_rx_vfo = gEeprom.RX_VFO;
    VFO_Info_t *const saved_rx      = gRxVfo;
    VFO_Info_t *const saved_tx      = gTxVfo;
    VFO_Info_t *const saved_current = gCurrentVfo;
    gEeprom.RX_VFO = gEeprom.TX_VFO;
    gRxVfo         = gTxVfo;
    gCurrentVfo    = gTxVfo;
    RADIO_SetupRegisters(true);

    app_entry_t entry = (app_entry_t)(((uint32_t)ws + h.entry_off) | 1u);
    app_cyc_base = APP_CYC_DIAGNOSTIC_START - app_cycles_raw();
    app_state.app_running = true;
    entry(&app_api);
    app_state.app_running = false;

    /* A capture the app left open must not keep PA4 and the DAC. */
    app_af_capture_close();
#ifdef ENABLE_FEAT_F4HWN_APRS
    /* Only the visible APRS app restarts the resident cadence. A silent
     * worker must preserve the deadline it is currently servicing, and an
     * unrelated app must not postpone beacons merely because it was opened. */
    APRS_Resume(!app_state.silent_service &&
                app_name_is(h.name, APRS_APP_NAME));
#endif
#ifdef APP_SERIAL
    app_serial_release();
#endif

    /* First thing after the app: nothing has drawn over its last screen yet. */
    if (!app_state.silent_service && (h.flags & APP_FLAG_SAVE_SCREEN))
        app_screen_save(slot, h.asset_size, ws);

    if (!app_state.silent_service)
        APP_ModalScreenSaverExit();
    app_state.allow_screen_saver = false;
    app_state.screen_saver_wake = false;

    /* Restore the resident RX/dual-watch tuning the app ran on top of. */
    gEeprom.RX_VFO = saved_rx_vfo;
    gRxVfo         = saved_rx;
    gTxVfo         = saved_tx;
    gCurrentVfo    = saved_current;
    RADIO_ConfigureSquelchAndOutputPower(gTxVfo); /* drop a tx_power override */
    RADIO_SetupRegisters(true);

    /* The overlay held app code, not a valid config sector. */
    PY25Q16_InvalidateCache();

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
    app_beam_commit();
#endif
    app_mr_commit();

    app_cfg_commit(slot, h.name);
    app_my_call_commit();
#ifdef ENABLE_FMRADIO
    /* Commit the FM config + 48 channels the app edited (shared with resident FM). */
    if (app_state.fm_dirty) {
        app_state.fm_dirty = false;
        SETTINGS_SaveFM();
        PY25Q16_InvalidateCache();
    }
#endif
    /* Everything is committed: nothing left to resume. */
    if (!app_state.silent_service)
        app_journal_write(APP_JOURNAL_IDLE, app_state.cfg_buf, 0u, 0u, false);
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG
    RXTX_LOG_Resume();
#endif
    return APP_OK;
}

bool APP_WaitKeyRelease(void)
{
    uint8_t stable = 0;
    uint8_t exit_left = 100;   /* polls of EXIT down before it counts as held */
    while (stable < 10u) {
        const KEY_Code_t key = KEYBOARD_Poll();
        if (!GPIO_IsPttPressed() && key == KEY_INVALID)
            stable++;
        else
            stable = 0;
        if (key == KEY_EXIT && exit_left)
            exit_left--;
        SYSTEM_DelayMs(10);
        APP_ModalBacklightTick(true);
    }
    return !exit_left;
}

uint8_t gAppLastSlot;

/* Run the app, then each app it hands off to, in a loop (no recursion, so no
 * stack growth).  Returns the result of the last app of the chain, which
 * gAppLastSlot names: the one that ended it, or a hand-off target
 * that failed to launch.  A runaway-chain guard returns APP_CHAIN_ABORTED. */
uint8_t APP_LaunchOverlay(uint8_t slot)
{
    gAppVfoExit = false;   /* result belongs only to this top-level launch */
    uint8_t fast_hops = 0;
    /* A menu or shortcut launch carries no message; a power-on resume gives
     * its app back the one it was launched with (APP_ResumeOverlay). */
    app_state.handoff_unread = app_state.handoff_resume == slot + 1u;
    app_state.handoff_resume = 0u;
    for (;;) {
        gAppLastSlot = slot;
        app_state.handoff_next = 0;
        const uint32_t started = SCHEDULER_GetTick10ms();
        const uint8_t rc = app_launch(slot);
        if (rc != APP_OK || !app_state.handoff_next)
            return rc;
        slot = app_state.handoff_next - 1u;
        fast_hops = SCHEDULER_GetTick10ms() - started < APP_HANDOFF_FAST_10MS ? fast_hops + 1u : 0u;
        /* The key that ended the sender must not reach the target as a press. */
        if (APP_WaitKeyRelease() || fast_hops >= APP_HANDOFF_FAST_HOPS)
            return APP_CHAIN_ABORTED;
        app_state.handoff_unread = true;   /* until read, or the target's own handoff() */
    }
}

/* A resident service owns the foreground before and after this call. Load one
 * explicitly compatible app, let it take its job through its resident API and
 * return after that single job. No hand-off, key-release wait, UI wake or
 * resume journal is part of this path. */
uint8_t APP_RunSilentService(uint8_t slot)
{
    /* A nested launch would overwrite the 4 KiB workspace from which the
     * foreground app is currently executing. The resident scheduler normally
     * prevents it; keep the loader safe if a future app calls it indirectly. */
    if (app_state.silent_service || app_state.app_running)
        return APP_ERR_CAP;
    const uint8_t saved_next = app_state.handoff_next;
    const bool saved_unread = app_state.handoff_unread;
    app_state.handoff_next = 0u;
    app_state.handoff_unread = false;
    app_state.silent_service = true;
    const uint8_t rc = app_launch(slot);
    app_state.silent_service = false;
    app_state.handoff_next = saved_next;
    app_state.handoff_unread = saved_unread;
    return rc;
}

uint8_t APP_ResumeOverlay(void)
{
    /* A locked register cannot take the IDLE record any more: its last app
     * would be started again at every power-on. Leave the journal off. */
    if (PY25Q16_SecurityLocked(1))
        return 0xFFu;

    /* Ours only when signed, or else wholly blank (signed at the first
     * write). Anything else is not ours: never touch it, journal off. A
     * signature cut by a power loss right after an erase is not told apart
     * from someone else's data either: it leaves the journal off too. */
    uint8_t rec[4u + APP_CONFIG_PROXY_MAX];
    uint32_t magic;
    uint16_t off = sizeof(magic);
    PY25Q16_Security(PY25Q16_SEC_READ, APP_JOURNAL_BASE, &magic, sizeof(magic));
    if (magic != APP_JOURNAL_MAGIC) {
        if (magic != 0xFFFFFFFFu)
            return 0xFFu;
        for (; off < PY25Q16_SECURITY_SIZE; off += sizeof(rec)) {
            const uint16_t left = PY25Q16_SECURITY_SIZE - off;
            const uint8_t n = left < sizeof(rec) ? (uint8_t)left : (uint8_t)sizeof(rec);
            PY25Q16_Security(PY25Q16_SEC_READ, APP_JOURNAL_BASE + off, rec, n);
            for (uint8_t i = 0; i < n; i++)
                if (rec[i] != 0xFFu)
                    return 0xFFu;
        }
        off = 0;
    }

    /* Find the last record. A torn one (power cut while it was programmed)
     * ends the log: the one before still counts, and the next write erases
     * first. */
    uint8_t slot = APP_JOURNAL_IDLE;
    uint8_t hand = 0;                           /* slot + 1 of a hand-off launch */
    while (off + 4u <= PY25Q16_SECURITY_SIZE) {
        const uint16_t left = PY25Q16_SECURITY_SIZE - off;
        PY25Q16_Security(PY25Q16_SEC_READ, APP_JOURNAL_BASE + off, rec,
                         left < sizeof(rec) ? left : sizeof(rec));
        const uint8_t stored_len = rec[1];
        if (rec[0] == 0xFFu && stored_len == 0xFFu)
            break;                                  /* end of the log */
        const bool handoff_record = (stored_len & APP_JOURNAL_HANDOFF) != 0u;
        const uint8_t len = stored_len & APP_JOURNAL_LEN_MASK;
        bool torn = len > APP_CONFIG_PROXY_MAX || 4u + len > left;
        if (!torn) {
            uint16_t crc;
            memcpy(&crc, rec + 2u + len, sizeof(crc));
            torn = crc != (uint16_t)MB_Crc32Bytes(rec, 2u + len);
        }
        if (torn) {
            off = PY25Q16_SECURITY_SIZE;
            break;
        }
        off += 4u + len;
        if (handoff_record) {                            /* a hand-off launch */
            const uint8_t n = len <= 1u + APP_HANDOFF_MAX ? len : 1u + APP_HANDOFF_MAX;
            slot = rec[0];
            hand = (uint8_t)(slot + 1u);
            app_state.cfg_len = 0;
            memcpy(&app_state.handoff_from, rec + 2u, n);    /* sender, message */
            app_state.handoff_len = n ? (uint8_t)(n - 1u) : 0u;
            continue;
        }
        if (rec[0] != slot)
            hand = 0;                           /* another run: no message */
        slot = rec[0];
        app_state.cfg_len = len;
        memcpy(app_state.cfg_buf, rec + 2u, len);
    }
    app_state.journal_off   = off;
    app_state.journal_ready = true;

    if (slot >= APP_SLOT_COUNT)
        return 0xFFu;

    /* The radio went off inside that app: commit as the loader would have
     * after app_main (unless the slot no longer holds a valid app), and log
     * that it is done, so that this happens once. */
    app_header_t h;
    const bool valid = app_read_validated_header(slot, &h) == APP_OK;
    if (valid) {
        app_state.run_slot   = slot;
        app_state.asset_size = h.asset_size;
        app_config_proxy_resolve();
        PY25Q16_InvalidateCache();
        app_cfg_commit(slot, h.name);
    }
    app_journal_write(APP_JOURNAL_IDLE, app_state.cfg_buf, 0u, 0u, false);
    if (!valid)
        return 0xFFu;
    app_state.handoff_resume = hand;
    return slot;
}

/* The logical span of a slot, for the host: its header page and the sectors
 * its map lists (bounds checked sector by sector by app_span). */
uint8_t APP_SlotRead(uint8_t slot, uint32_t offset, void *data, uint16_t len)
{
    if (slot >= APP_SLOT_COUNT)
        return APP_ERR_SLOT;
    if (!len || offset > APP_SECTOR_SIZE * (1u + APP_MAP_MAX) - len)
        return APP_ERR_SIZE;
    return app_span(slot, offset, data, len, APP_SPAN_READ) ? APP_OK : APP_ERR_SIZE;
}

uint8_t APP_SlotErase(uint8_t slot, bool preserve_config)
{
    if (slot >= APP_SLOT_COUNT)
        return APP_ERR_SLOT;
    const uint32_t base = APP_SLOT_BASE(slot);
    /* An update erases the slot before the host rewrites it: keep the config
     * and its owner tag across the erase (an untagged config is given the
     * installed app's name), so that the same app finds its settings again.
     * The logical order is kept as well. An untagged config no valid app
     * claims is dropped: any app would read it as its own (app_cfg_load).
     * Only the header page is erased: the pages its map listed are free from
     * then on, and the next install erases the ones it takes.
     * Only this format's own bytes are kept: those of a valid app, or of a
     * header page an interrupted update left blank (its header comes last).
     * Any other page (a header of the fixed slots, their code) holds no
     * config nor order of ours, only bytes that would read as such. */
    uint8_t keep[APP_ORDER_OFFSET + 1u - APP_CFG_OFFSET];
    uint8_t *const owner = keep + (APP_CFG_OWNER - APP_CFG_OFFSET);
    app_header_t h;
    bool valid = false;
    if (preserve_config) {
        valid = app_read_validated_header(slot, &h) == APP_OK;   /* reads h first */
        for (uint32_t i = 0; !valid && preserve_config && i < sizeof(h); i++)
            if (((const uint8_t *)&h)[i] != 0xFFu)
                preserve_config = false;
    }
    if (preserve_config) {
        PY25Q16_ReadBuffer(base + APP_CFG_OFFSET, keep, sizeof(keep));
        if (*owner == 0xFFu) {
            if (valid)
                memcpy(owner, h.name, APP_NAME_LEN);
            else
                memset(keep, 0xFF, APP_CFG_OWNER - APP_CFG_OFFSET);
        }
    }
    PY25Q16_SectorErase(base);
    PY25Q16_InvalidateCache();
    if (preserve_config) {
        PY25Q16_WriteBuffer(base + APP_CFG_OFFSET, keep, sizeof(keep), false);
        PY25Q16_InvalidateCache();
    }
    APP_NotifySlotChanged();
    return APP_OK;
}

/* Erase the pages the slot's map lists, once the host wrote that map and
 * before it writes the code. The host picked them free: the firmware does
 * not check them against the other apps' maps (an app the host broke is
 * refused at launch by its CRCs). */
uint8_t APP_SlotErasePages(uint8_t slot)
{
    if (slot >= APP_SLOT_COUNT)
        return APP_ERR_SLOT;
    app_map_t *const m = (app_map_t *)PY25Q16_OverlayBuffer();
    PY25Q16_InvalidateCache();
    if (!app_map_read(slot, m))
        return APP_ERR_SIZE;
    for (uint32_t i = 0; i < m->count; i++)
        PY25Q16_SectorErase(APP_PAGE_BASE(m->page[i]));
    PY25Q16_InvalidateCache();
    return APP_OK;
}

uint8_t APP_SlotWrite(uint8_t slot, uint32_t offset, const uint8_t *data, uint32_t len)
{
    if (slot >= APP_SLOT_COUNT)
        return APP_ERR_SLOT;
    if (offset > APP_SECTOR_SIZE * (1u + APP_MAP_MAX) ||
        len > APP_SECTOR_SIZE * (1u + APP_MAP_MAX) - offset)
        return APP_ERR_SIZE;
    const bool ok = app_span(slot, offset, (void *)data, len, APP_SPAN_WRITE);
    PY25Q16_InvalidateCache();
    app_state.shortcuts_cached = false;
    return ok ? APP_OK : APP_ERR_SIZE;
}

#endif /* ENABLE_FEAT_F4HWN_OVERLAY_APPS */
