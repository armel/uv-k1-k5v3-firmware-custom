/* Resident APRS RX - see aprs.h.
 *
 * Demodulator ported verbatim from the overlay app App/apps/aprsrx/aprsrx_app.c
 * (Armel F4HWN, Apache-2.0): DC removal, 1625 Hz band-pass, 1200/2200 Hz sliding
 * correlators over one bit, per-tone AGC, 3 slicers each with its DPLL, NRZI,
 * HDLC and FCS. The front-end init state and the two cosine tables, read from
 * the overlay assets there, are baked here as constants (gen_assets.py:
 * 127*cos(2 pi f n / 9600)). The PA4 audio capture (overlay API level 3,
 * app_overlay.c) is replicated here so this module stays self-contained.
 *
 * Every frame goes to the APRS log in the external flash; the APRS RX overlay
 * app shows it (aprs_ctl, API levels 5 and 6) and runs this demodulator while it is
 * open: one demodulator, one store.
 */
#include "app/aprs.h"

#ifdef ENABLE_FEAT_F4HWN_APRS

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "py32f0xx.h"
#include "driver/bk4819.h"
#include "driver/py25q16.h"
#include "audio.h"
#include "scheduler.h"
#include "settings.h"
#include "functions.h"
#include "misc.h"
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
#include "apps/app_api.h"
#include "apps/app_overlay.h"
#include "apps/aprs_profile.h"
#endif

#if !(defined(ENABLE_FEAT_F4HWN_EXT_FLASH_RW) || defined(ENABLE_AIRCOPY_FLASH) || \
      defined(ENABLE_FEAT_F4HWN_OVERLAY_APPS))
#error "the APRS log needs the raw flash writes (PY25Q16_WriteBufferPhysical)"
#endif

/* ---- sampling ---- */
#define FS              9600u
#define DUP_MS          1000u              /* the same frame from another slicer */
#define RING_SZ         512u               /* power of two, ~53 ms of 9.6 kHz samples:
                                              longer than a typical sector erase (35 ms) */

/* ---- demodulator (aprsrx test/model_rx.py, class Demod) ---- */
#define BP_B0       5356
#define BP_A1     (-10714)
#define BP_A2       5673
#define AGC_ATT     5
#define AGC_DEC     10
#define PK_MIN      16
#define PLL_STEP    8192
#define PLL_CTR     36864
#define PLL_SHIFT   2
#define NSL         3
#define PRE_BITS    24u

/* ---- AX.25 ---- */
#define FRAME_MAX   330u
#define FRAME_MIN   18u
#define FCS_GOOD    0xF0B8u

/* ---- APRS log: two 4 KiB sectors of the external flash, right below the
 * lowest page of the app pool (0x18A000). ---- */
#define LOG_BASE    0x188000u
#define LOG_SECTOR  0x1000u
#define LOG_TAG     8u                     /* start word + done word */
#define LOG_FREE    0xFFFFFFFFu            /* an erased word */
#define LOG_MARK    0xA5u                  /* top byte of a start word */
#define LOG_ALL     0xFFFFu                /* log_walk: count every frame */

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
_Static_assert(LOG_BASE + 2u * LOG_SECTOR == APP_POOL_HIGH_BASE &&
               2u * LOG_SECTOR == APP_APRS_LOG_SIZE,
               "the APRS log ends where the app pool's lowest page starts");
_Static_assert(FRAME_MAX == APP_APRS_FRAME_MAX, "app_aprs_frame_t holds a whole frame");
#endif

/* ---- baked front-end init (overlay DEMOD_INIT / COS1200 / COS2200) ---- */
static const int8_t COS1200[8]  = { 127, 90, 0, -90, -127, -90, 0, 90 };
static const int8_t COS2200[48] = {
     127,  17,-123, -49, 110,  77, -90,-101,  64, 117, -33,-126,
       0, 126,  33,-117, -63, 101,  90, -77,-110,  49, 123, -17,
    -127, -17, 123,  49,-110, -77,  90, 101, -64,-117,  33, 126,
       0,-126, -33, 117,  63,-101, -90,  77, 110, -49,-123,  17,
};

/* the front end shared by the slicers */
typedef struct {
    int32_t  dc;
    int32_t  x1, x2, y1, y2;
    int32_t  im, qm, is, qs;
    int32_t  pm, ps;
    uint32_t r, ks;
    int16_t  ring[8][4];
    int8_t   cm[8], cs[48];
} dem_t;

/* one slicer: decision weights, DPLL, NRZI, HDLC */
typedef struct {
    int32_t  dprev, phase;
    uint16_t n, crc;
    uint8_t  wa, wb, last;
    uint8_t  sr, ones, byte, nb;
    uint8_t  inframe, hdr;
    uint8_t  bits;
    bool     pre;
    uint8_t  buf[FRAME_MAX];
} sl_t;

/* ---- module state ----
 * The big buffers (2.2 KiB) form one block in .aprs_shared, which the linker
 * script places last in static RAM, right below the stack. An overlay app
 * runs with RX suspended (APRS_Suspend), and its stack may grow down into
 * them as it grew into this RAM before resident APRS took it: every RX start
 * rebuilds them. The frames themselves are in the flash log, out of reach. */
static struct {
    dem_t             dem;              /* persistent demod front-end */
    sl_t              sl[NSL];
    volatile uint16_t ring[RING_SZ];    /* TIM14 ISR -> aprs_drain */
} s_ram __attribute__((section(".aprs_shared")));

static uint32_t aprs_ms(void) { return SCHEDULER_GetTick10ms() * 10u; }

/* ---- PA4 audio capture, replicated from app_overlay.c (API level 3) ---- */
#define AFC_ADC_CH_PA4  4u
#define AFC_SMP4_POS    12u
#define AFC_SMP8_POS    24u
#define AFC_DAC_BIAS    ((1u << 0) | (1u << 1) | (1u << 2) | (7u << 3))
#define AFC_BIAS_CODE   2048u

static struct {
    uint32_t moder4, dacen, dac, dhr, sqr3, smpr3;
    bool     open;
} afc;

static void afc_select_pa4(void)
{
    ADC1->SMPR3 = (afc.smpr3 & ~(7u << AFC_SMP4_POS)) |
                  (((afc.smpr3 >> AFC_SMP8_POS) & 7u) << AFC_SMP4_POS);
    ADC1->SQR3  = (afc.sqr3 & ~0x1Fu) | AFC_ADC_CH_PA4;
}

static void afc_select_battery(void)
{
    ADC1->SQR3  = afc.sqr3;
    ADC1->SMPR3 = afc.smpr3;
}

static void afc_open(void)
{
    if (afc.open)
        return;
    /* Keep only what is ours: PA4's mode and the DAC clock. Unlike an overlay
     * capture, resident RX stays open from power-on, and meanwhile the rest of
     * GPIOA and APBENR1 moves on (UART on PA9/PA10, USB, backlight timers):
     * restoring whole registers at the stop would roll that back. */
    afc.moder4 = GPIOA->MODER & (3u << 8);
    afc.dacen  = RCC->APBENR1 & RCC_APBENR1_DACEN;
    afc.dac    = DAC1->CR;
    afc.dhr    = DAC1->DHR12R1;
    afc.sqr3   = ADC1->SQR3;
    afc.smpr3  = ADC1->SMPR3;
    afc.open   = true;
    GPIOA->MODER |= 3u << 8;                        /* PA4 analog */
    RCC->APBENR1 |= RCC_APBENR1_DACEN;
    DAC1->CR      = AFC_DAC_BIAS;
    DAC1->DHR12R1 = AFC_BIAS_CODE;
    DAC1->SWTRIGR = 1u;
    afc_select_pa4();
}

/* ---- background sampler state (TIM14 ISR at FS Hz -> ring -> aprs_drain) ---- */
bool gAprsRxActive   = false;          /* drives power-save suppression + main-loop BgPoll */
bool gAprsAutoListen = false;          /* saved (APRS_Init): listening keeps the radio out of power save */

static bool              s_held;       /* an overlay app runs (APRS_Suspend) */
static volatile uint16_t s_head;       /* ISR writes */
static uint16_t          s_tail;       /* aprs_drain reads */
static volatile bool     s_rebias;     /* PA4 DAC bias must be re-asserted after TX/voice */

/* The last frame logged, to drop the copy another slicer gives of it. */
static uint16_t s_rx;                  /* frames logged since power-on */
static uint16_t s_seen;                /* s_rx at APRS RX's last poll: the frames
                                          after it are unread (status bar) */
static uint16_t s_last_n, s_last_fcs;
static uint32_t s_last_ms;

static inline void aprs_push(uint16_t v)
{
    uint16_t h = s_head;
    s_ram.ring[h & (RING_SZ - 1u)] = v;
    s_head = (uint16_t)(h + 1u);
}

/* TX or a voice prompt owns PA4 / the DAC: do not sample or decode then. */
static bool aprs_busy_elsewhere(void)
{
    if (gCurrentFunction == FUNCTION_TRANSMIT)
        return true;
#ifdef ENABLE_VOICE
    if (gVoiceWriteIndex)
        return true;
#endif
    return false;
}

/* front-end + slicer init */
static void aprs_demod_init(void)
{
    for (uint8_t k = 0; k < NSL; k++) {
        sl_t *m = &s_ram.sl[k];
        for (unsigned b = 0; b < sizeof *m; b++) ((uint8_t *)m)[b] = 0;
    }
    s_ram.sl[0].wa = 2; s_ram.sl[0].wb = 3;
    s_ram.sl[1].wa = 1; s_ram.sl[1].wb = 1;
    s_ram.sl[2].wa = 3; s_ram.sl[2].wb = 2;
    for (unsigned b = 0; b < sizeof s_ram.dem; b++) ((uint8_t *)&s_ram.dem)[b] = 0;
    s_ram.dem.dc = 2048 << 4;
    s_ram.dem.pm = 64; s_ram.dem.ps = 64;
    for (uint8_t k = 0; k < 8u; k++)  s_ram.dem.cm[k] = COS1200[k];
    for (uint8_t k = 0; k < 48u; k++) s_ram.dem.cs[k] = COS2200[k];
}

/* 9.6 kHz tick: read the previous conversion into the ring, re-select PA4
 * (the firmware steals the ADC for the battery on channel 8 every 500 ms) and
 * start the next one. Pipelined: no EOC busy-wait inside the ISR. */
void TIM14_IRQHandler(void)
{
    TIM14->SR = 0;                                   /* clear update flag */
    if (!gAprsRxActive)
        return;
    if (aprs_busy_elsewhere()) {                     /* PA4/DAC not ours right now */
        s_rebias = true;
        return;
    }
    if (s_rebias) {                                  /* restore our mid-scale DC bias */
        DAC1->DHR12R1 = AFC_BIAS_CODE;
        DAC1->SWTRIGR = 1u;
        s_rebias = false;
    }
    if (ADC1->SR & ADC_SR_EOC)
        aprs_push((uint16_t)(ADC1->DR & 0x0FFFu));
    ADC1->SQR3 = (afc.sqr3 & ~0x1Fu) | AFC_ADC_CH_PA4;
    ADC1->CR2 |= ADC_CR2_SWSTART | ADC_CR2_EXTTRIG;
}

static void afc_close(void)
{
    if (!afc.open)
        return;
    afc.open = false;
    afc_select_battery();
    DAC1->CR      = afc.dac;
    DAC1->DHR12R1 = afc.dhr;
    RCC->APBENR1  = (RCC->APBENR1 & ~RCC_APBENR1_DACEN) | afc.dacen;
    GPIOA->MODER  = (GPIOA->MODER & ~(3u << 8)) | afc.moder4;
}

/* ---- the APRS log ----
 * Two sectors, newest frames last, shown newest first. A sector starts with
 * its generation, programmed right after its erase: of two sectors, the one
 * with the higher generation is the newest, the other one is full. Then come
 * the frames, one after the other, each in a place of its own size: a start
 * word (LOG_MARK in the top byte, -RSSI in dBm, the frame bytes with their
 * FCS in the low half), a done word, the bytes (rounded up to 4). The start
 * word is programmed first, so the place after the last one started is always
 * blank; then the bytes; the done word (0) last, so a frame a switch-off cut
 * short is skipped. When the next frame does not fit in the newest sector, it
 * erases the other one, which becomes the newest: the frames it held, the
 * oldest, are dropped. As rec_log (app_overlay.c) does, every erase and program
 * goes straight to the flash, never through the sector cache, which is the
 * RAM an overlay app runs from: the app writes here through aprs_ctl. The log
 * lies above the config banks, where physical and mapped addresses agree. */
static struct {
    uint32_t cur;          /* the newest sector; 0: none written yet */
    uint32_t gen;          /* its generation                         */
    uint16_t used;         /* its bytes used: where the next frame goes */
    uint16_t count;        /* complete frames in the newest sector   */
    uint16_t count_old;    /* complete frames in the other one       */
} s_log;

static uint32_t log_other(uint32_t sector)
{
    return sector == LOG_BASE ? LOG_BASE + LOG_SECTOR : LOG_BASE;
}

/* Walk a sector from its first place: the complete frames before the n-th one
 * (LOG_ALL: all of them), *off where the walk stopped, at that frame or at the
 * first blank place. A word that is neither blank nor a start word ends the
 * sector (*off = LOG_SECTOR): nothing is ever programmed over it. */
static uint16_t log_walk(uint32_t sector, uint16_t n, uint32_t *off)
{
    uint32_t o = 4u;
    uint16_t done = 0;
    while (o + LOG_TAG <= LOG_SECTOR) {
        uint32_t tag[2];
        PY25Q16_ReadBuffer(sector + o, tag, sizeof tag);
        if (tag[0] == LOG_FREE)
            break;
        const uint32_t len = tag[0] & 0xFFFFu;
        if ((tag[0] >> 24) != LOG_MARK || len < FRAME_MIN || len > FRAME_MAX) {
            o = LOG_SECTOR;
            break;
        }
        if (tag[1] == 0u) {
            if (done == n)
                break;
            done++;
        }
        o += LOG_TAG + ((len + 3u) & ~3u);
    }
    *off = o;
    return done;
}

static void log_open(void)
{
    uint32_t other = 0;
    s_log.cur = 0;
    for (uint32_t s = LOG_BASE; s < LOG_BASE + 2u * LOG_SECTOR; s += LOG_SECTOR) {
        uint32_t gen;
        PY25Q16_ReadBuffer(s, &gen, sizeof gen);
        if (gen == LOG_FREE)
            continue;
        if (s_log.cur && gen < s_log.gen) {
            other = s;
            continue;
        }
        other     = s_log.cur;
        s_log.cur = s;
        s_log.gen = gen;
    }
    s_log.count = s_log.count_old = 0;
    if (s_log.cur) {
        uint32_t off;
        s_log.count = log_walk(s_log.cur, LOG_ALL, &off);
        s_log.used  = (uint16_t)off;
        if (other)
            s_log.count_old = log_walk(other, LOG_ALL, &off);
    }
}

/* One frame, FCS included. Three page programs (about 1.5 ms); a sector erase
 * first when the newest sector is full (35 ms typically, 300 ms at worst). */
static void log_append(const uint8_t *buf, uint16_t n, int16_t rssi)
{
    const uint32_t place = LOG_TAG + ((n + 3u) & ~3u);
    if (!s_log.cur || s_log.used + place > LOG_SECTOR) {
        const uint32_t s = log_other(s_log.cur);
        s_log.count_old = s_log.cur ? s_log.count : 0u;
        s_log.gen++;
        PY25Q16_SectorErasePhysical(s);
        PY25Q16_WriteBufferPhysical(s, &s_log.gen, sizeof s_log.gen);
        s_log.cur   = s;
        s_log.count = 0;
        s_log.used  = 4u;
    }
    const uint32_t a = s_log.cur + s_log.used;
    const uint32_t level = rssi < 0 ? (uint32_t)(-rssi) & 0xFFu : 0u;
    const uint32_t tag[2] = { ((uint32_t)LOG_MARK << 24) | (level << 16) | n, 0u };
    PY25Q16_WriteBufferPhysical(a, &tag[0], sizeof tag[0]);
    PY25Q16_WriteBufferPhysical(a + LOG_TAG, buf, n);
    PY25Q16_WriteBufferPhysical(a + 4u, &tag[1], sizeof tag[1]);
    s_log.count++;
    s_log.used = (uint16_t)(s_log.used + place);
}

/* ---- demodulator (verbatim from aprsrx_app.c) ---- */
static bool callChar(uint8_t c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' '; }

static bool isUI(const uint8_t *f, uint16_t n)
{
    uint16_t end = (uint16_t)(n - 2u), e = 13;
    while (!(f[e] & 1u) && e + 7u < end) e += 7;
    return (f[e] & 1u) && e + 2u < end && f[e + 1] == 0x03u && f[e + 2] == 0xF0u;
}

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
static uint8_t s_message_ack;          /* ackNN of the newest frame, 0 if it is not
                                          an ACK to this station (APP_APRS_ACK_ID) */
static uint8_t s_tx_slot, s_tx_revision;   /* APRS TX's slot, at that slot revision */
static bool    s_tx_known;

/* The slot of APRS TX, whose profile holds this station's callsign; 0xFF when
 * it is not installed. Looked up again after every install or removal. */
static uint8_t aprs_tx_slot(void)
{
    const uint8_t revision = APP_SlotRevision();
    if (s_tx_known && s_tx_revision == revision)
        return s_tx_slot;
    s_tx_known = true;
    s_tx_revision = revision;
    s_tx_slot = 0xFFu;
    for (uint8_t slot = 0; slot < APP_SLOT_COUNT; slot++) {
        app_header_t h;
        if (APP_ValidateSlot(slot, &h) == APP_OK &&
            !memcmp(h.name, APRS_TX_APP_NAME, sizeof(APRS_TX_APP_NAME)) &&
            h.asset_size >= APRS_PROFILE_LEN) {
            s_tx_slot = slot;
            break;
        }
    }
    return s_tx_slot;
}

/* The addressee of a message to this station, as a message field pads it to
 * 9 characters ("F4HWN-7  "): the callsign and SSID of the profile APRS TX
 * sends with (aprs_profile.h, at offset 0 of its assets), else the callsign
 * of the boot message with no SSID. The UV-K10 Pro looks it up the same way,
 * in its APRS app. */
static bool own_addressee(char out[9])
{
    uint8_t n = 0, ssid = 0;
    const uint8_t slot = aprs_tx_slot();
    if (slot < APP_SLOT_COUNT) {
        uint8_t prefix[APRS_PROFILE_ROUTE + 1u];
        uint8_t raw[1u + APRS_CALL_MAX];
        const uint32_t base = APP_SLOT_BASE(slot) + APP_ASSET_OFFSET;
        uint32_t magic;
        PY25Q16_ReadBuffer(base, prefix, sizeof(prefix));
        PY25Q16_ReadBuffer(base + APRS_PROFILE_CALL_LEN, raw, sizeof(raw));
        memcpy(&magic, prefix, sizeof(magic));
        if (magic == APRS_PROFILE_MAGIC && raw[0] <= APRS_CALL_MAX) {
            ssid = prefix[APRS_PROFILE_ROUTE] & 15u;
            for (; n < raw[0]; n++) {
                const char c = (char)raw[n + 1u];
                if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
                    n = 0u;
                    ssid = 0u;
                    break;
                }
                out[n] = c;
            }
        }
    }
    if (!n) {
        char raw[12];
        PY25Q16_ReadBuffer(SETTINGS_BOOT_MESSAGE_LINE1_ADDR, raw, sizeof(raw));
        for (uint8_t i = 0; i < sizeof(raw) && n < APRS_CALL_MAX; i++) {
            char c = raw[i];
            if (c == '\0' || (uint8_t)c == 0xFFu)
                break;
            if (c >= 'a' && c <= 'z')
                c -= 32;
            if (c == '/')
                return false;
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
                out[n++] = c;
        }
    }
    if (!n)
        return false;
    if (ssid) {
        out[n++] = '-';
        if (ssid >= 10u) {
            out[n++] = '1';
            ssid -= 10u;
        }
        out[n++] = (char)('0' + ssid);
    }
    while (n < 9u) out[n++] = ' ';
    return true;
}

/* APP_APRS_ACK_ID: NN when this frame is an APRS message to this station
 * whose text is "ackNN" (the ACK of a message it sent), else 0. The text is
 * checked first: the callsign lookup reads the flash. Out of line, so that
 * its stack is taken only for such a frame. */
__attribute__((noinline))
static void rx_ack(const uint8_t *buf, uint16_t n)
{
    s_message_ack = 0u;
    const uint16_t end = (uint16_t)(n - 2u);
    uint16_t address = 13u;
    while (!(buf[address] & 1u) && address + 7u < end) address += 7u;
    const uint16_t info = (uint16_t)(address + 3u);
    if (info + 16u > end || buf[info] != ':' || buf[info + 10u] != ':' ||
        buf[info + 11u] != 'a' || buf[info + 12u] != 'c' || buf[info + 13u] != 'k')
        return;
    const uint8_t tens  = (uint8_t)(buf[info + 14u] - '0');
    const uint8_t units = (uint8_t)(buf[info + 15u] - '0');
    char own[9];
    if (tens >= 10u || units >= 10u ||
        !own_addressee(own) || memcmp(buf + info + 1u, own, sizeof(own)) != 0)
        return;
    s_message_ack = (uint8_t)(tens * 10u + units);
}
#endif

/* A good frame from a slicer: logged unless another slicer just gave it (the
 * same length and FCS within DUP_MS). */
static void accept(const sl_t *m)
{
    const uint16_t n   = m->n;
    const uint16_t fcs = (uint16_t)(m->buf[n - 2u] | (m->buf[n - 1u] << 8));
    const uint32_t t   = aprs_ms();
    if (!(s_rx && n == s_last_n && fcs == s_last_fcs && t - s_last_ms < DUP_MS)) {
        log_append(m->buf, n, BK4819_GetRSSI_dBm());   /* while the carrier is still up */
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
        rx_ack(m->buf, n);
#endif
        s_last_n   = n;
        s_last_fcs = fcs;
        s_rx++;
    }
    s_last_ms = t;
}

__attribute__((noinline))
static void hdlcBit(sl_t *m, uint8_t b)
{
    if (m->bits < 255u) m->bits++;
    m->sr = (uint8_t)((m->sr >> 1) | (b << 7));
    if (m->sr == 0x7Eu) {
        bool ok = m->inframe && m->n >= FRAME_MIN && m->crc == FCS_GOOD && isUI(m->buf, m->n);
        m->pre  = m->bits == 8u;
        m->bits = 0;
        if (ok) accept(m);
        m->inframe = 1; m->hdr = 1; m->n = 0; m->crc = 0xFFFFu;
        m->ones = m->byte = m->nb = 0;
        return;
    }
    if (b) {
        if (++m->ones > 6u) { m->ones = 7; m->inframe = 0; return; }
    } else {
        if (m->ones == 5u) { m->ones = 0; return; }
        m->ones = 0;
    }
    if (!m->inframe) return;
    m->byte |= (uint8_t)(b << m->nb);
    if (++m->nb == 8u) {
        if (m->n < FRAME_MAX) {
            uint16_t c = m->crc ^ m->byte;
            for (uint8_t i = 0; i < 8u; i++) c = (c & 1u) ? (uint16_t)((c >> 1) ^ 0x8408u) : (uint16_t)(c >> 1);
            m->crc = c;
            if (m->n < 6u && ((m->byte & 1u) || !callChar((uint8_t)(m->byte >> 1)))) m->hdr = 0;
            m->buf[m->n++] = m->byte;
        } else m->inframe = 0;
        m->byte = m->nb = 0;
    }
}

static int32_t mag(int32_t i, int32_t q)
{
    if (i < 0) i = -i;
    if (q < 0) q = -q;
    if (i < q) { int32_t t = i; i = q; q = t; }
    return i + (q >> 2) + (q >> 3);
}

__attribute__((noinline))
static int32_t tone(int32_t i, int32_t q, int32_t *pk)
{
    int32_t mt = mag(i, q), p = *pk;
    p += mt > p ? (mt - p) >> AGC_ATT : -(p >> AGC_DEC);
    if (p < PK_MIN) p = PK_MIN;
    *pk = p;
    return mt;
}

static void front(dem_t *m, int32_t adc, int32_t *a, int32_t *b)
{
    m->dc += ((adc << 4) - m->dc) >> 6;
    int32_t x = adc - (m->dc >> 4);
    int32_t y = (BP_B0 * (x - m->x2) - BP_A1 * m->y1 - BP_A2 * m->y2) >> 14;
    m->x2 = m->x1; m->x1 = x; m->y2 = m->y1; m->y1 = y;

    int16_t *o = m->ring[m->r];
    uint32_t k = m->ks + 12u; if (k >= 48u) k -= 48u;
    int32_t p;
    p = (y * m->cm[m->r]) >> 8;             m->im += p - o[0]; o[0] = (int16_t)p;
    p = (y * m->cm[(m->r + 6u) & 7u]) >> 8; m->qm += p - o[1]; o[1] = (int16_t)p;
    p = (y * m->cs[m->ks]) >> 8;            m->is += p - o[2]; o[2] = (int16_t)p;
    p = (y * m->cs[k]) >> 8;                m->qs += p - o[3]; o[3] = (int16_t)p;
    m->r = (m->r + 1u) & 7u;
    if (++m->ks >= 48u) m->ks = 0;

    int32_t mm = tone(m->im, m->qm, &m->pm), ms = tone(m->is, m->qs, &m->ps);
    *a = mm * m->ps;
    *b = ms * m->pm;
}

static void slice(sl_t *m, int32_t a, int32_t b)
{
    int32_t d = a * m->wa - b * m->wb;
    m->phase += PLL_STEP;
    if ((d > 0) != (m->dprev > 0)) m->phase += (PLL_CTR - m->phase) >> PLL_SHIFT;
    m->dprev = d;
    if (m->phase >= 65536) {
        m->phase -= 65536;
        uint8_t lv = d > 0;
        hdlcBit(m, lv == m->last);
        m->last = lv;
    }
}

/* Drain the sample ring through the demodulator. Past an overrun (a sector
 * erase longer than the ring) the oldest samples are gone: skip to the
 * RING_SZ newest instead of decoding a ring the ISR has lapped. */
static void aprs_drain(void)
{
    const uint16_t head = s_head;           /* volatile snapshot */
    if ((uint16_t)(head - s_tail) > RING_SZ)
        s_tail = (uint16_t)(head - RING_SZ);
    while (s_tail != head) {
        int32_t adc = (int32_t)s_ram.ring[s_tail & (RING_SZ - 1u)];
        s_tail = (uint16_t)(s_tail + 1u);
        int32_t a, b;
        front(&s_ram.dem, adc, &a, &b);
        for (uint8_t k = 0; k < NSL; k++) slice(&s_ram.sl[k], a, b);
    }
}

/* ---- background RX: start / stop / poll ---- */

/* Arm continuous Bell 202 RX on the current VFO/channel. PA4 audio is captured
 * by the TIM14 ISR at FS Hz into the ring; aprs_drain() runs the demodulator,
 * from the main loop (APRS_BgPoll) or from the APRS RX app (aprs_ctl). */
static void aprs_rx_start(void)
{
    if (gAprsRxActive)
        return;

    aprs_demod_init();                      /* an app's stack may have used s_ram */
    s_head = s_tail = 0;
    s_rebias = false;

    /* No BK4819_SetAF() here or at the stop: the firmware keeps the AF output
     * on the VFO's own modulation (RADIO_SetModulation) and squelches through
     * the speaker amplifier, so PA4 already carries the FM audio. Forcing FM
     * would break a USB VFO, and muting at the stop would silence the radio
     * until the next squelch opening. */
    afc_open();

    /* prime the first conversion so the ISR has a result to read on tick 1 */
    ADC1->SQR3 = (afc.sqr3 & ~0x1Fu) | AFC_ADC_CH_PA4;
    ADC1->CR2 |= ADC_CR2_SWSTART | ADC_CR2_EXTTRIG;

    /* TIM14 update interrupt at FS Hz (timer kernel clock = SystemCoreClock) */
    RCC->APBENR2 |= RCC_APBENR2_TIM14EN;
    TIM14->CR1  = 0;
    TIM14->PSC  = 0;
    TIM14->ARR  = (uint16_t)((SystemCoreClock / FS) - 1u);   /* 4999 @ 48 MHz */
    TIM14->CNT  = 0;
    TIM14->SR   = 0;
    TIM14->DIER = TIM_DIER_UIE;
    NVIC_SetPriority(TIM14_IRQn, 2);
    NVIC_EnableIRQ(TIM14_IRQn);
    TIM14->CR1  = TIM_CR1_CEN;

    gAprsRxActive = true;
}

void APRS_RxStart(void)
{
    if (!s_held)
        aprs_rx_start();
}

/* Stop background RX and give PA4 / the ADC / DAC back to the firmware. */
void APRS_RxStop(void)
{
    if (!gAprsRxActive)
        return;
    gAprsRxActive = false;

    TIM14->CR1  = 0;
    TIM14->DIER = 0;
    NVIC_DisableIRQ(TIM14_IRQn);
    RCC->APBENR2 &= ~RCC_APBENR2_TIM14EN;

    afc_close();
}

/* An overlay app runs: it may capture PA4 itself (API level 3) and the main
 * loop stops, so stop sampling for the duration instead of racing the app for
 * ADC1 conversions; its stack may also take the RX buffers (s_ram). The APRS
 * RX app restarts RX itself (aprs_ctl). */
void APRS_Suspend(void)
{
    s_held = true;
    APRS_RxStop();
}

/* The app returned: the main loop re-arms RX if AprsRx is on. RX the APRS RX
 * app started ends with it otherwise. */
void APRS_Resume(void)
{
    s_held = false;
    if (!gAprsAutoListen)
        APRS_RxStop();
    gUpdateStatus = true;                   /* APRS RX may have read the unread frames */
}

/* Saved setting: 2 bytes at APRS_SETTING_ADDR = on/off, format marker. Off when
 * the marker is missing: listening keeps the radio out of power save. Then
 * find the newest frames in the log. */
/* The setting lives in the settings sector of the active config bank: read at
 * boot, and again when a config bank is applied without a reboot (SetCfg). */
void APRS_LoadSetting(void)
{
    uint8_t rec[2];
    PY25Q16_ReadBuffer(APRS_SETTING_ADDR, rec, sizeof(rec));
    gAprsAutoListen = rec[1] == APRS_SETTING_MAGIC && rec[0] != 0u;
    if (!gAprsAutoListen)
        APRS_RxStop();    /* ON starts from the main loop (APRS_BgPoll) */
}

void APRS_Init(void)
{
    APRS_LoadSetting();
    log_open();
}

void APRS_SetAutoListen(bool on)
{
    const uint8_t rec[2] = { on ? 1u : 0u, APRS_SETTING_MAGIC };
    PY25Q16_WriteBuffer(APRS_SETTING_ADDR, rec, sizeof(rec), false);
    gAprsAutoListen = on;
    if (!on)
        APRS_RxStop();    /* ON starts from the main loop (APRS_BgPoll) */
}

/* ADC arbitration with the firmware's battery read (ADC1 channel 8, ~every
 * 500 ms). BOARD_ADC_GetBatteryInfo() converts whatever channel is selected and
 * busy-waits for EOS; our 9.6 kHz ISR would otherwise preempt it, force channel
 * 4 (PA4) and make the battery read return the audio mid-scale as a near-empty
 * voltage. So mask the TIM14 interrupt and hand channel 8 back for the duration,
 * then re-arm channel 4. Mirrors the overlay's APP_AfCaptureYieldAdc/Resume.
 *
 * Masking is not enough on its own: every tick ends by starting a PA4
 * conversion, so for ~4.5 us after a tick (54 ADC cycles at PCLK/4, about 4 %
 * of the period) one is still running, and the battery read could end up
 * with its result. Let it land first (bounded: no conversion runs while TX or
 * a voice prompt holds the sampler) and keep it as an audio sample. */
bool APRS_AdcYield(void)
{
    if (!gAprsRxActive)
        return false;
    NVIC_DisableIRQ(TIM14_IRQn);
    for (uint16_t n = 0; !(ADC1->SR & ADC_SR_EOC) && n < 200u; n++) {}
    if (ADC1->SR & ADC_SR_EOC)
        aprs_push((uint16_t)(ADC1->DR & 0x0FFFu));
    afc_select_battery();
    return true;
}

void APRS_AdcResume(void)
{
    afc_select_pa4();
    ADC1->CR2 |= ADC_CR2_SWSTART | ADC_CR2_EXTTRIG;   /* prime a PA4 conversion */
    NVIC_EnableIRQ(TIM14_IRQn);
}

/* Drain the sample ring and run the demodulator. Call once per main loop. */
void APRS_BgPoll(void)
{
    if (s_held || aprs_busy_elsewhere())    /* never grab PA4/DAC under an app, TX or a voice prompt */
        return;

    if (!gAprsRxActive) {
        if (!gAprsAutoListen)               /* setting off: stay off */
            return;
        APRS_RxStart();                     /* listen on the current VFO without a key press */
    }
    const uint16_t rx = s_rx;
    aprs_drain();
    if (s_rx != rx)
        gUpdateStatus = true;               /* the unread count in the status bar */
}

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
/* A slicer is busy inside a preamble (two back-to-back flags, then 3 bytes) or
 * a frame whose first bytes look like a callsign: noise is busy ~4 % of the time. */
static bool aprs_busy(void)
{
    for (uint8_t k = 0; k < NSL; k++) {
        const sl_t *m = &s_ram.sl[k];
        if ((m->pre && m->bits < PRE_BITS) || (m->inframe && m->n && m->hdr))
            return true;
    }
    return false;
}

/* Frame `back` of the log (0 the newest) into *out; its length, or
 * APP_APRS_ERROR (out->len 0) past the oldest. */
static int32_t log_read(uint32_t back, app_aprs_frame_t *out)
{
    out->len  = 0;
    out->rssi = 0;
    if (back >= (uint32_t)s_log.count + s_log.count_old)
        return APP_APRS_ERROR;
    /* The newest sector's frames, then the other one's. */
    uint32_t sector = s_log.cur;
    uint32_t i = s_log.count - 1u - back;
    if (back >= s_log.count) {
        sector = log_other(sector);
        i += s_log.count_old;
    }
    uint32_t off;
    log_walk(sector, (uint16_t)i, &off);
    if (off + LOG_TAG > LOG_SECTOR)
        return APP_APRS_ERROR;
    uint32_t tag;
    PY25Q16_ReadBuffer(sector + off, &tag, sizeof tag);
    const uint32_t n = tag & 0xFFFFu;
    if ((tag >> 24) != LOG_MARK || n < FRAME_MIN || n > FRAME_MAX)
        return APP_APRS_ERROR;
    PY25Q16_ReadBuffer(sector + off + LOG_TAG, out->buf, n);
    out->len  = (uint16_t)n;
    out->rssi = (int16_t)-(int16_t)((tag >> 16) & 0xFFu);
    return (int32_t)n;
}

/* The aprs_ctl service (API levels 5 and 6, APP_APRS_* in app_api.h). The
 * UV-K10 Pro's own, but for the one-shot beacon and ACK jobs: this firmware
 * never asks for one, so TX_JOB and TX_DONE answer APP_APRS_ERROR and
 * TX_GUARD 0, as the UV-K10 Pro does outside a job. */
int32_t APRS_Ctl(uint8_t op, uint32_t arg, void *out)
{
    switch (op) {
    case APP_APRS_POLL:
        /* The loader suspended RX for the app: this app asks for it. */
        if (arg & APP_APRS_POLL_RESET_RX) {
            /* After the app's own TX (APP_APRS_RX_STOP before it): a clean
             * start, from a fresh demodulator. */
            APRS_RxStop();
            aprs_rx_start();
        }
        if (!aprs_busy_elsewhere()) {
            aprs_rx_start();
            aprs_drain();
        }
        if (!(arg & APP_APRS_POLL_PRESERVE_UNREAD))
            s_seen = s_rx;                  /* APRS RX shows them: none unread */
        return s_rx;
    case APP_APRS_BUSY:
        return gAprsRxActive && aprs_busy();
    case APP_APRS_COUNT:
        return (int32_t)s_log.count + s_log.count_old;
    case APP_APRS_READ:
        return log_read(arg, out);
    case APP_APRS_CLEAR:
        PY25Q16_SectorErasePhysical(LOG_BASE);
        PY25Q16_SectorErasePhysical(LOG_BASE + LOG_SECTOR);
        s_log.cur = 0;
        s_log.count = s_log.count_old = 0;
        s_message_ack = 0u;
        return 0;
    case APP_APRS_TX_GUARD:
        return 0;
    case APP_APRS_RX_STOP:
        APRS_RxStop();
        return 0;
    case APP_APRS_ACK_ID:
        return s_message_ack;
    default:                                /* TX_JOB, TX_DONE included */
        return APP_APRS_ERROR;
    }
}

uint8_t APRS_Unread(void)
{
    uint16_t n = (uint16_t)(s_rx - s_seen);
    /* Only with APRS RX installed: it alone reads them, and clears the count.
     * Looked up after n, so a status redraw with nothing unread costs nothing. */
    if (!n || !APP_OverlayShortcutInstalled(APP_SHORTCUT_APRS))
        return 0;
    /* Only those still in the log: an erase drops the oldest sector to make
     * room, and APRS RX cannot show them any more. The count never exceeds
     * the n of APRS RX's "1/n", and falls with the log when it overflows. */
    const uint16_t held = (uint16_t)(s_log.count + s_log.count_old);
    if (n > held)
        n = held;
    return n > 99u ? 99u : (uint8_t)n;
}
#endif

#endif /* ENABLE_FEAT_F4HWN_APRS */
