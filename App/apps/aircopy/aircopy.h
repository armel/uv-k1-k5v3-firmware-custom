/* AirCopy overlay shared root/leaf state. */
#ifndef AIRCOPY_OVERLAY_H
#define AIRCOPY_OVERLAY_H

#include <stdint.h>
#include <stdbool.h>
#include "../app_api.h"

#define AC_FRAME_WORDS 100u
/* Historical Service AirCopy channel (frequencies.h DEFAULT_FREQ), in the
 * firmware/API 10 Hz units. AIR is deliberately fixed here, never inherited
 * from the user's current VFO. */
#define AC_AIR_FREQUENCY 43450000u
#define AC_BANKS 8u
#define AC_BANK_BLOCKS 68u
#define AC_SETTINGS_BLOCKS 13u
#define AC_ALL_BLOCKS (AC_BANKS * AC_BANK_BLOCKS + AC_SETTINGS_BLOCKS)
#define AC_FLASH_SELECTION 10u
#define AC_SELECTIONS 11u
/* INFO is authoritative: the same AirCopy binary handles the UV-K1 2 MiB and
 * UV-K10 Pro 4 MiB geometries. The UI leaf validates the 4 KiB sector ABI
 * before it allows a full-Flash operation. */
#define AC_FLASH_SECTORS(c) ((uint16_t)((c)->flash.size >> 12))
#define AC_BAR_WIDTH 120u
#define AC_BAR_BYTES ((AC_BAR_WIDTH + 7u) / 8u)

enum { AC_LINK_AIR = 0, AC_LINK_KPLUG = 1 };
enum { AC_ROLE_RX = 0, AC_ROLE_TX = 1 };
enum {
    AC_READY = 0,
    AC_CONFIRM,
    AC_TRANSFER,
    AC_COMPLETE,
    AC_FAILED,
    AC_CANCELLED,
    AC_REBOOT,
};

typedef struct {
    const app_api_t *api;
    uint16_t *frame;
    char *ui;
    app_flash_info_t flash;
    uint32_t done;
    uint32_t total;
    uint16_t rx_bytes;
    uint8_t copied_pixels[AC_BAR_BYTES];
    uint8_t errors;
    uint8_t link;
    uint8_t selection;  /* 0..7 banks, 8 settings, 9 all, 10 full Flash */
    uint8_t role;
    uint8_t status;
    bool running;
    bool dirty;
    bool reboot_required;
    bool ui_suspended;
    bool resume_disarmed;
    bool setup_requested;
    void (*draw)(void);       /* function in the currently loaded UI/transfer leaf */
} aircopy_ctx_t;

/* Normal RX is intentionally split across HASH and DATA leaves.  The compact
 * root keeps only this protocol cursor on its stack while it swaps the active
 * leaf; the 200-byte frame and UI cache remain shared through aircopy_ctx_t. */
typedef struct {
    uint32_t pending;
    uint32_t last_mask;
    uint16_t next_group;
    uint16_t group_start;
    uint16_t last_data;
    uint8_t count;
    uint8_t last_data_count;
    bool group_seen;
    bool finished;
} aircopy_normal_rx_t;

extern aircopy_ctx_t g_aircopy;
void aircopy_draw(void);
void aircopy_transfer_draw(void);
void aircopy_ui_draw(void);
bool aircopy_ui_key(uint8_t key);
bool aircopy_transfer_air_rx_hash(aircopy_ctx_t *ctx,
                                  aircopy_normal_rx_t *state);
bool aircopy_transfer_air_rx_data(aircopy_ctx_t *ctx,
                                  aircopy_normal_rx_t *state);
bool aircopy_transfer_air_tx(aircopy_ctx_t *ctx);
bool aircopy_transfer_cable_rx_hash(aircopy_ctx_t *ctx,
                                    aircopy_normal_rx_t *state);
bool aircopy_transfer_cable_rx_data(aircopy_ctx_t *ctx,
                                    aircopy_normal_rx_t *state);
bool aircopy_transfer_cable_tx(aircopy_ctx_t *ctx);
bool aircopy_transfer_flash_rx(aircopy_ctx_t *ctx);
bool aircopy_transfer_flash_tx(aircopy_ctx_t *ctx);

#endif
