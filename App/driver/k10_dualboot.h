/*
 * UV-K10 Pro Dual-Boot Support (Ported F4HWN <-> Patched Stock Firmware)
 *
 * External PY25Q16 Flash layout (strictly inside free 0x1A0000-0x1DFFFF):
 *   Slot 0 (0x1A0000): 4 KiB header + 120 KiB Ported K10 firmware (0x1A1000)
 *   Slot 1 (0x1C0000): 4 KiB header + 120 KiB Stock APRS+Stub firmware (0x1C1000)
 *
 * Hold MENU at power-on:
 *   - In Ported firmware -> validates Slot 1 (0x1C0000) and switches to Stock.
 *   - In Stock firmware  -> tail stub validates Slot 0 (0x1A0000) and switches to Ported.
 */

#ifndef DRIVER_K10_DUALBOOT_H
#define DRIVER_K10_DUALBOOT_H

#include <stdint.h>
#include <stdbool.h>

#define K10_DB_MAGIC            0x4230314Bu /* "K10B" */
#define K10_DB_REGION_START     0x00160000u
#define K10_DB_REGION_END       0x001E0000u
#define K10_DB_SLOT_COUNT       4u
#define K10_DB_SLOT0_BASE       0x001A0000u /* Slot 0: Ported K10 firmware (legacy dualboot) */
#define K10_DB_SLOT1_BASE       0x001C0000u /* Slot 1: Stock APRS+Stub firmware (legacy dualboot) */
#define K10_DB_SLOT2_BASE       0x00160000u /* Slot 2: Extra K10 firmware slot */
#define K10_DB_SLOT3_BASE       0x00180000u /* Slot 3: Extra K10 firmware slot */
#define K10_DB_IMG_OFFSET       0x00001000u /* +4 KiB */
#define K10_DB_INT_BASE         0x08002000u
#define K10_DB_INT_SIZE         0x0001E000u /* 120 KiB */

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t image_size;
    uint32_t image_crc32;
    uint32_t sp;
    uint32_t reset_vec;
    char     name[16];
    uint8_t  reserved[24];
} k10_db_header_t;

/* Called at boot right after BOARD_Init / BOOT_GetMode when MENU is held.
 * Displays an interactive 4-slot boot selector (Slot 0..3). Selecting a valid
 * slot validates CRC32, reflashes internal flash via RAM overlay, and resets.
 * Pressing EXIT returns false so normal boot continues. */
bool K10_DualBoot_BootMenu(void);
bool K10_DualBoot_TrySwitchToStock(void);

/* Host UART/BLE helpers (strictly bounded to 0x160000..0x1DFFFF, 4 slots). */
uint32_t K10_DualBoot_SlotBase(uint8_t slot);
uint8_t  K10_DualBoot_EraseSector(uint32_t addr);
uint8_t  K10_DualBoot_WriteChunk(uint32_t addr, const uint8_t *data, uint16_t len);
uint8_t  K10_DualBoot_ValidateSlot(uint8_t slot, uint32_t *out_size, uint32_t *out_crc);
uint8_t  K10_DualBoot_GetSlotInfo(uint8_t slot, k10_db_header_t *out_hdr);
uint8_t  K10_DualBoot_FlashAndBootSlot(uint8_t slot);

#endif
