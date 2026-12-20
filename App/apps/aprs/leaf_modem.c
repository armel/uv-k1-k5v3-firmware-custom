/* One blocking Bell-202 transmission.  This object shares the transport bank
 * with the frame builder: constructing and sending never need two code loads. */
#include "aprs_app.h"

#define SYST_LOAD   (*(volatile uint32_t *)0xE000E014u)
#define SYST_VAL    (*(volatile uint32_t *)0xE000E018u)
#define CYC_PER_BIT (48000000u / 1200u)
#define REG_51      0x51u
#define REG_70      0x70u
#define REG_71      0x71u
#define F_MARK      12389u
#define F_SPACE     22714u
#define TXDELAY_FLAGS 40u
#define TAIL_FLAGS    3u

typedef struct __attribute__((may_alias)) {
    uint8_t space, ones;
    uint32_t previous, cycles, next;
} modem_state_t;

_Static_assert(sizeof(modem_state_t) <= APRS_LEAF_STATE_MAX,
               "APRS modem state exceeds the shared leaf slot");
#define m APRS_LEAF_STATE(modem_state_t)

static uint32_t clock_cycles(void)
{
    const uint32_t value = SYST_VAL;
    m.cycles += value <= m.previous ? m.previous - value
                                    : m.previous + (SYST_LOAD + 1u - value);
    m.previous = value;
    return m.cycles;
}

static void tone(void)
{
    uint32_t level = aprs.tx_level;
    if (m.space) {
        level = (level * (uint32_t)(8 + aprs.tx_twist)) >> 3;
        if (level > 127u) level = 127u;
    }
    aprs.A->bk_write(REG_71, (uint16_t)(m.space ? F_SPACE : F_MARK));
    aprs.A->bk_write(REG_70, (uint16_t)(0x8000u | level << 8));
}

static void bit(uint8_t value)
{
    while ((int32_t)(clock_cycles() - m.next) < 0) {}
    if (!value) { m.space ^= 1u; tone(); }
    m.next += CYC_PER_BIT;
}

static void byte(uint8_t value, bool stuff)
{
    for (uint8_t i = 0u; i < 8u; i++) {
        const uint8_t value_bit = value & 1u;
        value >>= 1;
        bit(value_bit);
        if (stuff) {
            if (!value_bit) m.ones = 0u;
            else if (++m.ones == 5u) { bit(0u); m.ones = 0u; }
        }
    }
}

bool aprs_modem_send(void)
{
    const app_api_t *A = aprs.A;
    /* tx.frame or digi.frame: a byte length cannot pass the union's end. */
    const uint8_t *frame = (const uint8_t *)&aprs.w->page;
    if (!aprs.tx_len || A->tx_state())
        return false;

    memset(&m, 0, sizeof m);
    A->tx_set_params();
    A->bk_write(REG_51, 0u);
    A->tx_tone(1200u);
    m.space = 0u; m.ones = 0u; tone();
    m.previous = SYST_VAL; m.cycles = 0u; m.next = CYC_PER_BIT;
    for (uint8_t i = 0u; i < TXDELAY_FLAGS; i++) byte(0x7Eu, false);
    for (uint8_t i = 0u; i < aprs.tx_len; i++) byte(frame[i], true);
    for (uint8_t i = 0u; i < TAIL_FLAGS; i++) byte(0x7Eu, false);
    while ((int32_t)(clock_cycles() - m.next) < 0) {}
    A->tx_mute(true);
    A->tx_end();
    if (aprs.tx_sent < 9999u) aprs.tx_sent++;
    return true;
}

