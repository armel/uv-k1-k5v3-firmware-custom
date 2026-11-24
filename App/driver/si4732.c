/* Si4732 (UV-K10 Pro, optional AM/SW/SSB receiver on the PB8/PB9 bus shared
 * with the BK1080). Command interface as stock 0x8019c34 / 0x801a180 /
 * 0x801a1b8: 8-bit address 0x22 (write) / 0x23 (read), every command waits for
 * CTS (status bit 7) first. Only detection for now; the receiver itself
 * (AM/SSB tuning, the 15,832 B SSB patch at external flash 0xA0000) is still to
 * be written once a unit with the chip is confirmed. */

#include "driver/si4732.h"
#include "driver/i2c.h"
#include "driver/system.h"

#define SI_W 0x22u
#define SI_R 0x23u

static int8_t gSi4732Present = -1;   /* -1 unknown, 0 no, 1 yes */

static bool si_status(uint8_t *status)
{
    I2C_Start();
    if (I2C_Write(SI_R) != 0) { I2C_Stop(); return false; }
    *status = I2C_Read(true);
    I2C_Stop();
    return true;
}

/* Poll CTS for up to timeout_ms; false if no chip answers or it never clears. */
static bool si_wait_cts(uint16_t timeout_ms)
{
    uint8_t st;
    for (uint16_t i = 0; i <= timeout_ms; i++) {
        if (!si_status(&st))
            return false;
        if (st & 0x80u)
            return true;
        SYSTEM_DelayMs(1);
    }
    return false;
}

static bool si_cmd(const uint8_t *cmd, uint8_t n)
{
    I2C_Start();
    if (I2C_Write(SI_W) != 0) { I2C_Stop(); return false; }
    const int rc = I2C_WriteBuffer(cmd, n);
    I2C_Stop();
    return rc == 0;
}

static bool si_resp(uint8_t *buf, uint8_t n)
{
    I2C_Start();
    if (I2C_Write(SI_R) != 0) { I2C_Stop(); return false; }
    I2C_ReadBuffer(buf, n);   /* returns the byte count, no error path */
    I2C_Stop();
    return true;
}

bool SI4732_Detect(void)
{
    if (gSi4732Present >= 0)
        return gSi4732Present == 1;

    gSi4732Present = 0;

    /* POWER_UP: FM, crystal oscillator on, analog audio out */
    static const uint8_t power_up[3] = { 0x01, 0x10, 0x05 };
    static const uint8_t get_rev[1]  = { 0x10 };
    static const uint8_t power_down[1] = { 0x11 };
    uint8_t rev[9];

    if (!si_wait_cts(5) || !si_cmd(power_up, sizeof(power_up)))
        return false;
    /* crystal start-up can take ~500 ms */
    if (si_wait_cts(800) && si_cmd(get_rev, sizeof(get_rev)) &&
        si_wait_cts(50) && si_resp(rev, sizeof(rev)) && rev[1] == 0x20)
        gSi4732Present = 1;

    si_wait_cts(50);
    si_cmd(power_down, sizeof(power_down));
    return gSi4732Present == 1;
}
