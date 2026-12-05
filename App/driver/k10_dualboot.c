/*
 * UV-K10 Pro Dual-Boot Support (Ported F4HWN <-> Patched Stock Firmware)
 */

#ifdef ENABLE_K10

#include <stddef.h>
#include <string.h>

#include "app/k10_stream.h"
#include "driver/k10_dualboot.h"
#include "driver/py25q16.h"
#include "driver/backlight.h"
#include "driver/keyboard.h"
#include "driver/st7565.h"
#include "driver/system.h"
#include "ui/helper.h"
#include "py32f0xx.h"

#define K10_DB_FLASH_KEY1    0x45670123u
#define K10_DB_FLASH_KEY2    0xCDEF89ABu
#define K10_DB_FLASH_PAGE    256u
#define K10_DB_PAGE_RETRIES  3u
#define K10_DB_SPI_TIMEOUT   100000u
#define K10_DB_FLASH_TIMEOUT 10000000u

extern uint8_t __mb_ramfunc_load_start;
extern uint8_t __mb_ramfunc_start;
extern uint8_t __mb_ramfunc_end;

/* ========================================================================== */
/* RAM-resident reflasher (linked in .MBRamFunc overlay at 0x20000280)        */
/* ========================================================================== */
#define K10_RAMFUNC __attribute__((section(".MBRamFunc"), noinline, noclone, used))

K10_RAMFUNC static uint32_t k10_ram_spi(uint8_t v, uint8_t *out)
{
    uint32_t to = K10_DB_SPI_TIMEOUT;
    while (!(SPI2->SR & SPI_SR_TXE))
        if (!--to) return 0u;
    *(volatile uint8_t *)&SPI2->DR = v;
    to = K10_DB_SPI_TIMEOUT;
    while (!(SPI2->SR & SPI_SR_RXNE))
        if (!--to) return 0u;
    *out = *(volatile uint8_t *)&SPI2->DR;
    return 1u;
}

K10_RAMFUNC static uint32_t k10_ram_flash_idle(void)
{
    uint32_t to = K10_DB_FLASH_TIMEOUT;
    while (FLASH->SR & FLASH_SR_BSY)
        if (!--to) return 0u;
    return 1u;
}

K10_RAMFUNC __attribute__((noreturn)) static void k10_ram_reset(void)
{
    __DSB();
    SCB->AIRCR = (0x5FAu << SCB_AIRCR_VECTKEY_Pos) | SCB_AIRCR_SYSRESETREQ_Msk;
    __DSB();
    for (;;) {}
}

K10_RAMFUNC __attribute__((noreturn))
static void k10_ram_reflash(uint32_t extAddr, uint32_t imageSize)
{
    uint8_t buf[K10_DB_FLASH_PAGE] __attribute__((aligned(4)));
    uint32_t intAddr = K10_DB_INT_BASE;
    uint32_t remaining = imageSize;
    uint32_t regionRemaining = K10_DB_INT_SIZE;
    uint32_t pageIdx = 0;

    __disable_irq();

    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = K10_DB_FLASH_KEY1;
        FLASH->KEYR = K10_DB_FLASH_KEY2;
    }
    FLASH->SR = FLASH_SR_EOP | FLASH_SR_WRPERR | FLASH_SR_OPTVERR;

    while (regionRemaining >= K10_DB_FLASH_PAGE) {
        uint32_t readSize = (remaining < K10_DB_FLASH_PAGE) ? remaining : K10_DB_FLASH_PAGE;
        uint32_t needProgram = 0u;
        uint32_t success = 0u;
        uint8_t ignored;

        volatile uint8_t *fill = buf;
        for (uint32_t i = 0; i < K10_DB_FLASH_PAGE; i++)
            fill[i] = 0xFFu;

        if (readSize) {
            GPIOA->BRR = (1u << 3); /* CS low */
            if (!k10_ram_spi(0x03u, &ignored) ||
                !k10_ram_spi((uint8_t)(extAddr >> 16), &ignored) ||
                !k10_ram_spi((uint8_t)(extAddr >> 8), &ignored) ||
                !k10_ram_spi((uint8_t)extAddr, &ignored))
                goto fatal;
            for (uint32_t i = 0; i < readSize; i++)
                if (!k10_ram_spi(0xFFu, &buf[i]))
                    goto fatal;
            GPIOA->BSRR = (1u << 3); /* CS high */
        }

        for (uint32_t i = 0; i < K10_DB_FLASH_PAGE; i++) {
            if (buf[i] != 0xFFu) {
                needProgram = 1u;
                break;
            }
        }

        for (uint32_t retry = 0; retry < K10_DB_PAGE_RETRIES; retry++) {
            const uint32_t *src = (const uint32_t *)(const void *)buf;
            volatile uint32_t *dst = (volatile uint32_t *)intAddr;
            uint32_t ok = 1u;

            if (!k10_ram_flash_idle()) goto fatal;
            FLASH->CR |= FLASH_CR_PER;
            *(volatile uint32_t *)intAddr = 0xFFFFFFFFu;
            if (!k10_ram_flash_idle()) goto fatal;
            FLASH->CR &= ~FLASH_CR_PER;
            FLASH->SR = FLASH_SR_EOP | FLASH_SR_WRPERR | FLASH_SR_OPTVERR;

            if (needProgram) {
                FLASH->CR |= FLASH_CR_PG;
                for (uint32_t i = 0; i < 64u; i++) {
                    dst[i] = src[i];
                    if (i == 62u)
                        FLASH->CR |= FLASH_CR_PGSTRT;
                }
                if (!k10_ram_flash_idle()) goto fatal;
                FLASH->CR &= ~FLASH_CR_PG;
                FLASH->SR = FLASH_SR_EOP | FLASH_SR_WRPERR | FLASH_SR_OPTVERR;
            }

            for (uint32_t i = 0; i < 64u; i++) {
                if (dst[i] != src[i]) {
                    ok = 0u;
                    break;
                }
            }
            if (ok) {
                success = 1u;
                break;
            }
        }

        if (!success)
            goto fatal;

        if ((pageIdx & 15u) == 0u) {
            if (GPIOB->ODR & (1u << 6))
                GPIOB->BRR = (1u << 6);
            else
                GPIOB->BSRR = (1u << 6);
        }

        pageIdx++;
        intAddr += K10_DB_FLASH_PAGE;
        extAddr += readSize;
        remaining -= readSize;
        regionRemaining -= K10_DB_FLASH_PAGE;
    }

    FLASH->CR |= FLASH_CR_LOCK;
    k10_ram_reset();

fatal:
    GPIOA->BSRR = (1u << 3);
    FLASH->CR &= ~(FLASH_CR_PER | FLASH_CR_PG | FLASH_CR_PGSTRT);
    FLASH->CR |= FLASH_CR_LOCK;
    k10_ram_reset();
}

/* ========================================================================== */
/* Flash-resident polled SPI2 helpers & validation                            */
/* ========================================================================== */

static void k10_spi_polled_mode(void)
{
    SPI2->CR2 &= ~(SPI_CR2_RXDMAEN | SPI_CR2_TXDMAEN);
    DMA1_Channel4->CCR &= ~DMA_CCR_EN;
    DMA1_Channel5->CCR &= ~DMA_CCR_EN;
    for (uint32_t g = 64u; (SPI2->SR & SPI_SR_RXNE) && g; g--)
        (void)*(volatile uint8_t *)&SPI2->DR;
}

static uint8_t k10_spi_byte(uint8_t v, bool *err)
{
    uint32_t to = 20000u;
    while (!(SPI2->SR & SPI_SR_TXE)) { if (!--to) { *err = true; return 0xFFu; } }
    *(volatile uint8_t *)&SPI2->DR = v;
    to = 20000u;
    while (!(SPI2->SR & SPI_SR_RXNE)) { if (!--to) { *err = true; return 0xFFu; } }
    return *(volatile uint8_t *)&SPI2->DR;
}

static uint32_t k10_ext_crc32(uint32_t addr, uint32_t len, uint32_t *out_sp, uint32_t *out_rv, bool *err)
{
    uint32_t crc = 0xFFFFFFFFu;
    uint8_t vec[8] = {0};
    uint32_t pos = 0;

    k10_spi_polled_mode();

    while (len && !*err) {
        uint32_t chunk = (len < 2048u) ? len : 2048u;
        uint32_t primask = __get_PRIMASK();
        __disable_irq();

        GPIOA->BRR = (1u << 3);
        k10_spi_byte(0x03u, err);
        k10_spi_byte((uint8_t)(addr >> 16), err);
        k10_spi_byte((uint8_t)(addr >> 8), err);
        k10_spi_byte((uint8_t)addr, err);
        for (uint32_t i = 0; i < chunk && !*err; i++) {
            uint8_t b = k10_spi_byte(0xFFu, err);
            if (pos < 8u) vec[pos] = b;
            pos++;
            crc ^= b;
            for (int k = 0; k < 8; k++)
                crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
        GPIOA->BSRR = (1u << 3);

        __set_PRIMASK(primask);
        addr += chunk;
        len -= chunk;
    }

    if (out_sp)
        *out_sp = (uint32_t)vec[0] | ((uint32_t)vec[1] << 8) | ((uint32_t)vec[2] << 16) | ((uint32_t)vec[3] << 24);
    if (out_rv)
        *out_rv = (uint32_t)vec[4] | ((uint32_t)vec[5] << 8) | ((uint32_t)vec[6] << 16) | ((uint32_t)vec[7] << 24);
    return crc ^ 0xFFFFFFFFu;
}

static bool k10_ext_wait_wip(bool *err)
{
    for (uint32_t i = 0; i < 5000000u; i++) {
        uint32_t primask = __get_PRIMASK();
        __disable_irq();
        GPIOA->BRR = (1u << 3);
        k10_spi_byte(0x05u, err);
        uint8_t st = k10_spi_byte(0xFFu, err);
        GPIOA->BSRR = (1u << 3);
        __set_PRIMASK(primask);
        if (*err) return false;
        if (!(st & 1u)) return true;
    }
    return false;
}

static bool k10_ext_wren(bool *err)
{
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    GPIOA->BRR = (1u << 3);
    k10_spi_byte(0x06u, err);
    GPIOA->BSRR = (1u << 3);
    __set_PRIMASK(primask);
    return !*err;
}

uint8_t K10_DualBoot_EraseSector(uint32_t addr)
{
    if (addr < K10_DB_REGION_START || addr >= K10_DB_REGION_END || (addr & 0xFFFu) != 0u)
        return 1u;

    PY25Q16_InvalidateCache();
    bool err = false;
    k10_spi_polled_mode();
    if (!k10_ext_wren(&err)) return 2u;

    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    GPIOA->BRR = (1u << 3);
    k10_spi_byte(0x20u, &err);
    k10_spi_byte((uint8_t)(addr >> 16), &err);
    k10_spi_byte((uint8_t)(addr >> 8), &err);
    k10_spi_byte((uint8_t)addr, &err);
    GPIOA->BSRR = (1u << 3);
    __set_PRIMASK(primask);

    if (err || !k10_ext_wait_wip(&err)) return 2u;
    return 0u;
}

uint8_t K10_DualBoot_WriteChunk(uint32_t addr, const uint8_t *data, uint16_t len)
{
    if (len == 0u || len > 128u ||
        addr < K10_DB_REGION_START || addr >= K10_DB_REGION_END ||
        len > K10_DB_REGION_END - addr)
        return 1u;

    PY25Q16_InvalidateCache();
    bool err = false;
    k10_spi_polled_mode();

    while (len) {
        uint32_t pageRem = 256u - (addr & 0xFFu);
        uint32_t n = (len < pageRem) ? len : pageRem;
        if (!k10_ext_wren(&err)) return 2u;

        uint32_t primask = __get_PRIMASK();
        __disable_irq();
        GPIOA->BRR = (1u << 3);
        k10_spi_byte(0x02u, &err);
        k10_spi_byte((uint8_t)(addr >> 16), &err);
        k10_spi_byte((uint8_t)(addr >> 8), &err);
        k10_spi_byte((uint8_t)addr, &err);
        for (uint32_t i = 0; i < n && !err; i++)
            k10_spi_byte(data[i], &err);
        GPIOA->BSRR = (1u << 3);
        __set_PRIMASK(primask);

        if (err || !k10_ext_wait_wip(&err)) return 2u;
        addr += n;
        data += n;
        len  -= (uint16_t)n;
    }
    return 0u;
}

uint32_t K10_DualBoot_SlotBase(uint8_t slot)
{
    switch (slot) {
    case 0u: return K10_DB_SLOT0_BASE;
    case 1u: return K10_DB_SLOT1_BASE;
    case 2u: return K10_DB_SLOT2_BASE;
    case 3u: return K10_DB_SLOT3_BASE;
    default: return 0u;
    }
}

uint8_t K10_DualBoot_GetSlotInfo(uint8_t slot, k10_db_header_t *out_hdr)
{
    const uint32_t base = K10_DualBoot_SlotBase(slot);
    if (base == 0u) return 1u;

    k10_db_header_t hdr;
    PY25Q16_ReadBufferPhysical(base, &hdr, sizeof(hdr));
    if (out_hdr)
        *out_hdr = hdr;
    if (hdr.magic != K10_DB_MAGIC) return 2u;
    if (hdr.image_size <= 256u || hdr.image_size > K10_DB_INT_SIZE) return 3u;
    if ((hdr.sp & 0xFFF00000u) != 0x20000000u ||
        hdr.reset_vec < K10_DB_INT_BASE ||
        hdr.reset_vec >= K10_DB_INT_BASE + K10_DB_INT_SIZE)
        return 4u;
    return 0u;
}

uint8_t K10_DualBoot_ValidateSlot(uint8_t slot, uint32_t *out_size, uint32_t *out_crc)
{
    const uint32_t base = K10_DualBoot_SlotBase(slot);
    if (base == 0u) return 1u;

    k10_db_header_t hdr;
    uint8_t st = K10_DualBoot_GetSlotInfo(slot, &hdr);
    if (st != 0u) return st;

    bool err = false;
    uint32_t img_sp = 0u, img_rv = 0u;
    uint32_t crc = k10_ext_crc32(base + K10_DB_IMG_OFFSET, hdr.image_size, &img_sp, &img_rv, &err);
    if (err) return 5u;
    if (crc != hdr.image_crc32 || img_sp != hdr.sp || img_rv != hdr.reset_vec) return 6u;

    if (out_size) *out_size = hdr.image_size;
    if (out_crc)  *out_crc  = crc;
    return 0u;
}

static void k10_prepare_internal_flash(void)
{
    static const uint32_t timing_tbl[8] = {
        0x1FFF3238u, 0x1FFF3260u, 0x1FFF3288u, 0x1FFF32B0u,
        0x1FFF32D8u, 0x1FFF3238u, 0x1FFF3238u, 0x1FFF3238u
    };

    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = K10_DB_FLASH_KEY1;
        FLASH->KEYR = K10_DB_FLASH_KEY2;
    }

    uint32_t base = timing_tbl[(RCC->ICSCR & RCC_ICSCR_HSI_FS) >> RCC_ICSCR_HSI_FS_Pos];
    uint32_t p0 = *(volatile uint32_t *)(base + 0u);
    uint32_t p1 = *(volatile uint32_t *)(base + 8u);
    uint32_t p2 = *(volatile uint32_t *)(base + 16u);
    uint32_t p3 = *(volatile uint32_t *)(base + 24u);
    uint32_t p4 = *(volatile uint32_t *)(base + 32u);

    FLASH->TS0     =  p0 & 0xFFu;
    FLASH->TS1     = (p0 >> 16) & 0x1FFu;
    FLASH->TS3     = (p0 >> 8) & 0xFFu;
    FLASH->TS2P    =  p1 & 0xFFu;
    FLASH->TPS3    = (p1 >> 16) & 0x7FFu;
    FLASH->PERTPE  =  p2 & 0x1FFFFu;
    FLASH->SMERTPE =  p3 & 0x1FFFFu;
    FLASH->PRGTPE  =  p4 & 0xFFFFu;
    FLASH->PRETPE  = (p4 >> 16) & 0x3FFFu;
}

static bool k10_exec_slot_reflash(uint8_t slot, const char *line1, const char *line2)
{
    const uint32_t base = K10_DualBoot_SlotBase(slot);
    uint32_t imageSize = 0u;
    if (base == 0u || K10_DualBoot_ValidateSlot(slot, &imageSize, NULL) != 0u)
        return false;
    K10_STREAM_Set(false);

    /* Show clear on-screen prompt before taking internal flash offline */
    UI_StatusClear();
    UI_DisplayClear();
    UI_PrintString(line1, 0, 127, 1, 10);
    UI_PrintString(line2, 0, 127, 3, 10);
    UI_PrintStringSmallNormal("DO NOT POWER OFF", 0, 127, 6);
    ST7565_BlitStatusLine();
    ST7565_BlitFullScreen();
    BACKLIGHT_TurnOn();

    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    k10_spi_polled_mode();
    PY25Q16_InvalidateCache();

    /* Load RAM reflasher into .mb_workspace (0x20000280) and verify */
    const volatile uint8_t *src = &__mb_ramfunc_load_start;
    volatile uint8_t *dst = &__mb_ramfunc_start;
    volatile uint8_t *end = &__mb_ramfunc_end;
    while (dst < end)
        *dst++ = *src++;
    __DSB();
    __ISB();

    src = &__mb_ramfunc_load_start;
    dst = &__mb_ramfunc_start;
    while (dst < end) {
        if (*dst++ != *src++) {
            __set_PRIMASK(primask);
            return false;
        }
    }

    /* Configure PB6 as plain GPIO output for progress blink */
    GPIOB->MODER = (GPIOB->MODER & ~(3u << (6u * 2u))) | (1u << (6u * 2u));
    GPIOB->BSRR  = (1u << 6);

    k10_prepare_internal_flash();

    void (*volatile fn)(uint32_t, uint32_t) = k10_ram_reflash;
    fn(base + K10_DB_IMG_OFFSET, imageSize);
    return true; /* unreachable */
}

bool K10_DualBoot_TrySwitchToStock(void)
{
    return k10_exec_slot_reflash(1u, "SWITCH TO", "STOCK FW");
}

uint8_t K10_DualBoot_FlashAndBootSlot(uint8_t slot)
{
    uint8_t st = K10_DualBoot_ValidateSlot(slot, NULL, NULL);
    if (st != 0u)
        return st;
    char label[10] = "SLOT 0";
    label[5] = (char)('0' + slot);
    return k10_exec_slot_reflash(slot, "OTA / BOOT", label) ? 0u : 7u;
}

static void k10_bootmenu_draw(uint8_t sel,
                              const k10_db_header_t hdrs[K10_DB_SLOT_COUNT],
                              const bool valid[K10_DB_SLOT_COUNT],
                              const char *msg)
{
    UI_StatusClear();
    UI_DisplayClear();
    UI_PrintStringSmallNormal("BOOT 0-3", 2, 0, 0);

    for (uint8_t i = 0u; i < K10_DB_SLOT_COUNT; i++) {
        char line[18];
        line[0] = (char)('0' + i);
        line[1] = ':';
        if (valid[i]) {
            uint8_t n = 0u;
            while (n < 15u && hdrs[i].name[n] >= 0x20 && hdrs[i].name[n] <= 0x7E) {
                line[2u + n] = hdrs[i].name[n];
                n++;
            }
            if (n == 0u) {
                memcpy(&line[2], "FW", 3u);
            } else {
                line[2u + n] = '\0';
            }
        } else {
            memcpy(&line[2], "EMPTY", 6u);
        }
        if (i == sel)
            UI_PrintStringSmallNormalInverse(line, 2, 0, (uint8_t)(i + 1u));
        else
            UI_PrintStringSmallNormal(line, 2, 0, (uint8_t)(i + 1u));
    }

    if (msg && msg[0])
        UI_PrintStringSmallNormal(msg, 2, 0, 5);
    ST7565_BlitStatusLine();
    ST7565_BlitFullScreen();
    BACKLIGHT_TurnOn();
}

bool K10_DualBoot_BootMenu(void)
{
    k10_db_header_t hdrs[K10_DB_SLOT_COUNT];
    bool valid[K10_DB_SLOT_COUNT];
    uint8_t sel = 0u;

    for (uint8_t i = 0u; i < K10_DB_SLOT_COUNT; i++) {
        memset(&hdrs[i], 0, sizeof(hdrs[i]));
        valid[i] = (K10_DualBoot_GetSlotInfo(i, &hdrs[i]) == 0u);
    }

    k10_bootmenu_draw(sel, hdrs, valid, NULL);

    uint8_t idleCnt = 0u;
    while (idleCnt < 5u) {
        idleCnt = (KEYBOARD_Poll() == KEY_INVALID) ? (uint8_t)(idleCnt + 1u) : 0u;
        SYSTEM_DelayMs(10);
    }

    KEY_Code_t lastKey = KEY_INVALID;
    for (;;) {
        KEY_Code_t k = KEYBOARD_Poll();
        if (k == lastKey || k == KEY_INVALID) {
            lastKey = k;
            SYSTEM_DelayMs(20);
            continue;
        }
        lastKey = k;

        const char *msg = NULL;
        if (k == KEY_DOWN) {
            sel = (uint8_t)((sel - 1u) & 3u);
        } else if (k == KEY_UP) {
            sel = (uint8_t)((sel + 1u) & 3u);
        } else if (k >= KEY_0 && k <= KEY_3) {
            sel = (uint8_t)(k - KEY_0);
        } else if (k == KEY_EXIT) {
            return false;
        } else if (k == KEY_MENU) {
            if (!valid[sel]) {
                msg = "NIL";
            } else {
                k10_bootmenu_draw(sel, hdrs, valid, "CHK");
                if (K10_DualBoot_ValidateSlot(sel, NULL, NULL) == 0u) {
                    k10_bootmenu_draw(sel, hdrs, valid, "GO");
                    K10_DualBoot_FlashAndBootSlot(sel);
                }
                msg = "ERR";
            }
        }
        k10_bootmenu_draw(sel, hdrs, valid, msg);
        SYSTEM_DelayMs(20);
    }
}

#endif /* ENABLE_K10 */
