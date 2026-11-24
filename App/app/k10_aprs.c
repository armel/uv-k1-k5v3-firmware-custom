/* UV-K10 Pro resident APRS, done the stock way (no overlay app):
 *  - RX: while squelch is open on the main screen, PB1 is sampled at 13.2 kHz
 *    (k10_aprs_af.c) into the K1 r80 AFSK decoder (k10_aprs_rx.c); every good
 *    UI frame is stored in external flash and announced on the main screen.
 *  - TX: the beacon key (side key, stock code 25) sends a position beacon with
 *    the GPS fix (or the fixed position); optional periodic beacon. AFSK as the
 *    K1 beacon edition (app/aprs_bcn.c): BK4829 TONE1 1200/2200 Hz, TIM14 bit
 *    clock, keyed through the normal FUNCTION_TRANSMIT path.
 *  - View: long press on the beacon key opens the list (newest first) and the
 *    detail page (TNC2 text + decoded position).
 * External flash (all outside the stock and the moved F4HWN areas):
 *   0x0E0000  config sector     0x0E1000..0x0F0FFF  log, 256 x 256 B ring */

#include <string.h>
#include "app/k10_aprs.h"
#include "app/k10_aprs_af.h"
#include "app/k10_aprs_rx.h"
#include "app/k10_gps.h"
#include "app/app.h"
#include "audio.h"
#include "driver/bk4819.h"
#include "driver/keyboard.h"
#include "driver/py25q16.h"
#include "driver/st7565.h"
#include "driver/system.h"
#include "external/printf/printf.h"
#include "functions.h"
#include "misc.h"
#include "radio.h"
#include "ui/helper.h"
#include "ui/ui.h"
#include "py32f071_ll_bus.h"
#include "py32f071_ll_tim.h"

/* ------------------------------------------------------------------ config */
#define CFG_ADDR     0x0E0000u
#define CFG_MAGIC    0x4B41u          /* "AK" */
#define CFG_VERSION  1u
#define LOG_BASE     0x0E1000u
#define LOG_SLOTS    256u
#define LOG_SLOT     256u
#define LOG_MAGIC    0x5246u          /* "FR" */
#define LOG_FRAME    244u

typedef struct __attribute__((packed)) {
    uint16_t       magic;
    uint8_t        version;
    k10_aprs_cfg_t cfg;
} cfg_block_t;

typedef struct __attribute__((packed)) {
    uint16_t magic;
    uint16_t len;           /* frame bytes, no FCS */
    uint32_t seq;
    uint8_t  hms[3];        /* UTC from GPS, 0xFF if no fix */
    uint8_t  flags;
    uint8_t  frame[LOG_FRAME];
} log_rec_t;
_Static_assert(sizeof(log_rec_t) == LOG_SLOT, "log record must fill a 256 B slot");

k10_aprs_cfg_t gK10Aprs;
static k10_aprs_cfg_t gSaved;
volatile bool  gK10AprsTxActive;

static uint32_t gLogSeq;      /* seq of the newest record, 0 = empty */
static uint16_t gLogHead;     /* slot of the newest record */
static uint16_t gLogCount;

static uint16_t gBeacon500ms;

/* popup state (see the popup section) */
static uint8_t  gPop;          /* 0 none, 2 sending, 3 frame */
static uint8_t  gPop500ms;
static uint16_t gPopIdx;       /* log index, 0 = newest */
static bool     gPopHis;

static void cfg_defaults(void)
{
    memset(&gK10Aprs, 0, sizeof(gK10Aprs));
    strcpy(gK10Aprs.call, "N0CALL");
    gK10Aprs.ssid      = 7;
    gK10Aprs.path      = 1;
    gK10Aprs.interval  = 0;
    gK10Aprs.sym_table = '/';
    gK10Aprs.sym_code  = '[';
}

static void cfg_sanitize(void)
{
    gK10Aprs.call[K10_APRS_CALL_LEN] = 0;
    gK10Aprs.cmnt[K10_APRS_CMNT_LEN] = 0;
    gK10Aprs.lat[8] = 0;
    gK10Aprs.lon[9] = 0;
    if (gK10Aprs.ssid > 15) gK10Aprs.ssid = 0;
    if (gK10Aprs.path > 2)  gK10Aprs.path = 1;
    if (gK10Aprs.interval > 60) gK10Aprs.interval = 0;
    if (gK10Aprs.sym_table < '!' || gK10Aprs.sym_table > '~') gK10Aprs.sym_table = '/';
    if (gK10Aprs.sym_code  < '!' || gK10Aprs.sym_code  > '~') gK10Aprs.sym_code  = '[';
}

void K10_APRS_SaveConfig(void)
{
    cfg_block_t b;
    cfg_sanitize();
    b.magic = CFG_MAGIC;
    b.version = CFG_VERSION;
    b.cfg = gK10Aprs;
    PY25Q16_WriteBuffer(CFG_ADDR, &b, sizeof(b), false);
    gSaved = gK10Aprs;
}

static void log_init(void)
{
    gLogSeq = 0; gLogCount = 0; gLogHead = 0;
    for (uint16_t i = 0; i < LOG_SLOTS; i++) {
        struct __attribute__((packed)) { uint16_t magic, len; uint32_t seq; } h;
        PY25Q16_ReadBuffer(LOG_BASE + (uint32_t)i * LOG_SLOT, &h, sizeof(h));
        if (h.magic != LOG_MAGIC || h.len == 0 || h.len > LOG_FRAME || h.seq == 0xFFFFFFFFu)
            continue;
        gLogCount++;
        if (h.seq > gLogSeq) { gLogSeq = h.seq; gLogHead = i; }
    }
}

void K10_APRS_Init(void)
{
    cfg_block_t b;
    PY25Q16_ReadBuffer(CFG_ADDR, &b, sizeof(b));
    if (b.magic == CFG_MAGIC && b.version == CFG_VERSION)
        gK10Aprs = b.cfg;
    else
        cfg_defaults();
    cfg_sanitize();
    gSaved = gK10Aprs;
    log_init();
    gBeacon500ms = 0;
}

uint16_t K10_APRS_LogCount(void)
{
    return gLogCount;
}

/* f = 0 is the newest record */
bool K10_APRS_LogGet(uint16_t f, uint8_t *frame, uint16_t *len, uint8_t hms[3])
{
    if (f >= gLogCount)
        return false;
    const uint16_t slot = (uint16_t)((gLogHead + LOG_SLOTS - f) % LOG_SLOTS);
    log_rec_t r;
    PY25Q16_ReadBuffer(LOG_BASE + (uint32_t)slot * LOG_SLOT, &r, sizeof(r));
    if (r.magic != LOG_MAGIC || r.len == 0 || r.len > LOG_FRAME)
        return false;
    memcpy(frame, r.frame, r.len);
    *len = r.len;
    memcpy(hms, r.hms, 3);
    return true;
}

static void log_append(const uint8_t *f, uint16_t n)
{
    log_rec_t r;
    if (n > LOG_FRAME) n = LOG_FRAME;
    memset(&r, 0xFF, sizeof(r));
    r.magic = LOG_MAGIC;
    r.len = n;
    r.seq = gLogSeq + 1;
    if (!K10_GPS_Utc(r.hms))
        memset(r.hms, 0xFF, 3);
    r.flags = 0;
    memcpy(r.frame, f, n);
    const uint16_t slot = gLogSeq ? (uint16_t)((gLogHead + 1) % LOG_SLOTS) : 0;
    /* entering a sector: erase it once (it holds the 16 oldest records when the
     * ring is full), so every append is a plain page program afterwards */
    if ((slot % (4096u / LOG_SLOT)) == 0) {
        PY25Q16_SectorErase(LOG_BASE + (uint32_t)slot * LOG_SLOT);
        if (gLogCount > LOG_SLOTS - 4096u / LOG_SLOT)
            gLogCount = LOG_SLOTS - 4096u / LOG_SLOT;
    }
    PY25Q16_WriteBuffer(LOG_BASE + (uint32_t)slot * LOG_SLOT, &r, sizeof(r), false);
    gLogHead = slot;
    gLogSeq = r.seq;
    if (gLogCount < LOG_SLOTS) gLogCount++;
}

/* -------------------------------------------------------------- TNC2 text */
/* "CALL-SS" of the 7-byte AX.25 address at a; returns chars written */
static uint8_t addr_text(const uint8_t *a, char *o)
{
    uint8_t k = 0;
    for (uint8_t i = 0; i < 6; i++) {
        const char c = (char)(a[i] >> 1);
        if (c != ' ') o[k++] = c;
    }
    const uint8_t ssid = (a[6] >> 1) & 0x0F;
    if (ssid) {
        o[k++] = '-';
        if (ssid >= 10) o[k++] = '1';
        o[k++] = (char)('0' + ssid % 10);
    }
    o[k] = 0;
    return k;
}

uint16_t K10_APRS_Tnc2(const uint8_t *f, uint16_t n, char *out, uint16_t max)
{
    uint16_t k = 0;
    if (n < 16 || max < 40) { out[0] = 0; return 0; }
    k += addr_text(f + 7, out + k);
    out[k++] = '>';
    k += addr_text(f, out + k);
    uint16_t p = 14;
    if (!(f[13] & 1)) {
        while (p + 7 <= n) {
            out[k++] = ',';
            k += addr_text(f + p, out + k);
            if (f[p + 6] & 0x80) out[k++] = '*';
            const bool last = f[p + 6] & 1;
            p += 7;
            if (last || k + 12 >= max) break;
        }
    }
    p += 2;                    /* control 0x03, PID 0xF0 */
    out[k++] = ':';
    while (p < n && k + 1 < max) {
        const char c = (char)f[p++];
        out[k++] = (c >= ' ' && c <= '~') ? c : '.';
    }
    out[k] = 0;
    return k;
}

/* ------------------------------------------------------- position decode */
/* microdegrees, north / east positive */
static bool parse_plain(const char *s, int32_t *lat, int32_t *lon)
{
    /* ddmm.mmN/dddmm.mmE (spaces allowed for ambiguity) */
    for (int i = 0; i < 8; i++) if (!s[i]) return false;
    if (s[4] != '.' || (s[7] != 'N' && s[7] != 'S')) return false;
    if (s[14] != '.' || (s[17] != 'E' && s[17] != 'W')) return false;
    char t[19];
    memcpy(t, s, 18); t[18] = 0;
    for (int i = 0; i < 18; i++) if (t[i] == ' ') t[i] = '0';
    #define D(c) ((c) - '0')
    const int32_t la = (D(t[0]) * 10 + D(t[1])) * 1000000 +
        ((D(t[2]) * 1000 + D(t[3]) * 100 + D(t[5]) * 10 + D(t[6])) * 10000) / 60;
    const int32_t lo = (D(t[9]) * 100 + D(t[10]) * 10 + D(t[11])) * 1000000 +
        ((D(t[12]) * 1000 + D(t[13]) * 100 + D(t[15]) * 10 + D(t[16])) * 10000) / 60;
    #undef D
    *lat = t[7] == 'S' ? -la : la;
    *lon = t[17] == 'W' ? -lo : lo;
    return true;
}

static bool parse_compressed(const char *s, int32_t *lat, int32_t *lon)
{
    /* sym table, 4 lat, 4 lon (base 91, '!'..'{'), sym code */
    uint32_t y = 0, x = 0;
    for (int i = 1; i <= 4; i++) {
        if (s[i] < '!' || s[i] > '{' || s[i + 4] < '!' || s[i + 4] > '{') return false;
        y = y * 91 + (uint32_t)(s[i] - 33);
        x = x * 91 + (uint32_t)(s[i + 4] - 33);
    }
    /* lat = 90 - y/380926 deg, lon = -180 + x/190463 deg; microdegrees with
     * 1e-4 deg resolution, 32-bit only (rem * 10000 stays below 2^32) */
    const int32_t ly = (int32_t)(y / 380926u) * 1000000 + (int32_t)((y % 380926u) * 10000u / 380926u) * 100;
    const int32_t lx = (int32_t)(x / 190463u) * 1000000 + (int32_t)((x % 190463u) * 10000u / 190463u) * 100;
    *lat = 90000000 - ly;
    *lon = -180000000 + lx;
    return true;
}

static bool parse_mice(const uint8_t *dst, const char *info, uint16_t n, int32_t *lat, int32_t *lon)
{
    /* latitude digits and N/S, longitude offset, W/E from the destination */
    uint8_t d[6];
    for (int i = 0; i < 6; i++) {
        const char c = (char)(dst[i] >> 1);
        if (c >= '0' && c <= '9')      d[i] = (uint8_t)(c - '0');
        else if (c >= 'A' && c <= 'J') d[i] = (uint8_t)(c - 'A');
        else if (c >= 'P' && c <= 'Y') d[i] = (uint8_t)(c - 'P');
        else if (c == 'K' || c == 'L' || c == 'Z' || c == ' ') d[i] = 0;
        else return false;
    }
    const bool north = (char)(dst[3] >> 1) >= 'P';
    const bool lon100 = (char)(dst[4] >> 1) >= 'P';
    const bool west = (char)(dst[5] >> 1) >= 'P';
    const int32_t la = (d[0] * 10 + d[1]) * 1000000 +
        ((d[2] * 1000 + d[3] * 100 + d[4] * 10 + d[5]) * 10000) / 60;
    if (n < 4) return false;
    int deg = (uint8_t)info[1] - 28;
    if (lon100) deg += 100;
    if (deg >= 180 && deg <= 189) deg -= 80;
    else if (deg >= 190 && deg <= 199) deg -= 190;
    int min = (uint8_t)info[2] - 28;
    if (min >= 60) min -= 60;
    const int hun = (uint8_t)info[3] - 28;
    const int32_t lo = deg * 1000000 + ((min * 100 + hun) * 10000) / 60;
    *lat = north ? la : -la;
    *lon = west ? -lo : lo;
    return true;
}

/* type: 'P' position, 'M' message, 'O' object, 'S' status, 'W' weather, '?' */
char K10_APRS_Decode(const uint8_t *f, uint16_t n, int32_t *lat, int32_t *lon, bool *has_pos)
{
    *has_pos = false;
    uint16_t p = 14;
    if (!(f[13] & 1)) {
        while (p + 7 <= n) { const bool last = f[p + 6] & 1; p += 7; if (last) break; }
    }
    p += 2;
    if (p >= n) return '?';
    const char *info = (const char *)f + p;
    const uint16_t ilen = (uint16_t)(n - p);
    char t = info[0];
    const char *pos = 0;
    switch (t) {
        case '!': case '=': pos = info + 1; t = 'P'; break;
        case '/': case '@': if (ilen > 8) pos = info + 8; t = 'P'; break;
        case ';':           if (ilen > 18) pos = info + 18; t = 'O'; break;
        case '`': case '\'':
            *has_pos = parse_mice(f, info, ilen, lat, lon);
            return 'P';
        case ':':  return 'M';
        case '>':  return 'S';
        case '_':  return 'W';
        default:   return '?';
    }
    if (pos && (uint16_t)(pos - info) + 10 <= ilen) {
        if (pos[0] >= '0' && pos[0] <= '9')
            *has_pos = (uint16_t)(pos - info) + 19 <= ilen && parse_plain(pos, lat, lon);
        else
            *has_pos = parse_compressed(pos, lat, lon);
    }
    return t;
}

/* --------------------------------------------------------------------- RX */
static void pop_show_rx(void);
static void rx_frame(const uint8_t *f, uint16_t n)
{
    log_append(f, n);
    gBeepToPlay = BEEP_1KHZ_60MS_OPTIONAL;
    pop_show_rx();
}

/* ------------------------------------------------------------------- TX */
#define APRS_DEST      "APK10P"       /* experimental tocall (AP + Kxx) */
#define HDLC_FLAG      0x7E
#define TXDELAY_FLAGS  38
#define TAIL_FLAGS     3
#define FRAME_MAX      110

static uint8_t  frame[FRAME_MAX];
static uint16_t frame_len;

static uint8_t *put_addr(uint8_t *p, const char *call, uint8_t ssid, bool last)
{
    for (uint8_t i = 0; i < 6; i++) {
        const char c = (*call != '\0' && *call != '-') ? *call++ : ' ';
        *p++ = (uint8_t)c << 1;
    }
    *p++ = 0x60 | ((ssid & 0x0F) << 1) | (last ? 0x01 : 0x00);
    return p;
}

static bool pos_ok(const char *s, uint8_t deg_digits)
{
    const uint8_t n = deg_digits + 5;
    for (uint8_t i = 0; i < n; i++) {
        if (i == deg_digits + 2) { if (s[i] != '.') return false; }
        else if (s[i] < '0' || s[i] > '9') return false;
    }
    const char h = s[n];
    return (deg_digits == 2) ? (h == 'N' || h == 'S') : (h == 'E' || h == 'W');
}

bool K10_APRS_Ready(void)
{
    char la[9], lo[10];
    return gK10Aprs.call[0] && strcmp(gK10Aprs.call, "N0CALL") != 0 &&
           (K10_GPS_AprsPos(la, lo) || (pos_ok(gK10Aprs.lat, 2) && pos_ok(gK10Aprs.lon, 3)));
}

static bool build_frame(void)
{
    char la[9], lo[10];
    if (!gK10Aprs.call[0] || strcmp(gK10Aprs.call, "N0CALL") == 0)
        return false;
    if (!K10_GPS_AprsPos(la, lo)) {
        if (!pos_ok(gK10Aprs.lat, 2) || !pos_ok(gK10Aprs.lon, 3))
            return false;
        memcpy(la, gK10Aprs.lat, 9);
        memcpy(lo, gK10Aprs.lon, 10);
    }
    uint8_t *p = frame;
    p = put_addr(p, APRS_DEST, 0, false);
    p = put_addr(p, gK10Aprs.call, gK10Aprs.ssid, gK10Aprs.path == 0);
    if (gK10Aprs.path >= 1) p = put_addr(p, "WIDE1", 1, gK10Aprs.path == 1);
    if (gK10Aprs.path >= 2) p = put_addr(p, "WIDE2", 1, true);
    *p++ = 0x03;
    *p++ = 0xF0;
    p += sprintf((char *)p, "!%s%c%s%c%s", la, gK10Aprs.sym_table, lo, gK10Aprs.sym_code, gK10Aprs.cmnt);
    frame_len = (uint16_t)(p - frame);
    return true;
}

static inline uint16_t tone_word(uint32_t freq_hz)
{
    return (uint16_t)(((freq_hz * 1032444u) + 50000u) / 100000u);
}

static uint16_t bit_t_last;
static uint8_t  bit_phase, ones_run;
static bool     tone_is_2200;
#define AFSK_TIM TIM14            /* TIM7 is the backlight PWM: never share it */

static void send_symbol(bool bit)
{
    if (!bit) {
        tone_is_2200 = !tone_is_2200;
        BK4819_WriteRegister(BK4819_REG_71, tone_word(tone_is_2200 ? 2200 : 1200));
    }
    const uint16_t dur = (bit_phase == 2) ? 834 : 833;
    bit_phase = (bit_phase + 1) % 3;
    while ((uint16_t)(LL_TIM_GetCounter(AFSK_TIM) - bit_t_last) < dur)
        ;
    bit_t_last += dur;
}

static void send_byte(uint8_t v, bool stuff)
{
    for (uint8_t i = 0; i < 8; i++, v >>= 1) {
        const bool bit = v & 1;
        send_symbol(bit);
        if (stuff && bit) {
            if (++ones_run == 5) { send_symbol(false); ones_run = 0; }
        } else {
            ones_run = 0;
        }
    }
}

static void afsk_send_frame(void)
{
    uint16_t crc = 0xFFFF;
    for (uint16_t i = 0; i < frame_len; i++) {
        crc ^= frame[i];
        for (uint8_t b = 0; b < 8; b++)
            crc = (crc & 1) ? (crc >> 1) ^ 0x8408 : crc >> 1;
    }
    crc ^= 0xFFFF;
    LL_APB1_GRP2_EnableClock(LL_APB1_GRP2_PERIPH_TIM14);
    LL_TIM_SetPrescaler(AFSK_TIM, 47);           /* 1 MHz */
    LL_TIM_SetAutoReload(AFSK_TIM, 0xFFFF);
    LL_TIM_GenerateEvent_UPDATE(AFSK_TIM);
    LL_TIM_EnableCounter(AFSK_TIM);
    tone_is_2200 = false;
    bit_phase = 0;
    ones_run = 0;
    bit_t_last = LL_TIM_GetCounter(AFSK_TIM);
    for (uint8_t i = 0; i < TXDELAY_FLAGS; i++) send_byte(HDLC_FLAG, false);
    for (uint16_t i = 0; i < frame_len; i++)     send_byte(frame[i], true);
    send_byte((uint8_t)(crc & 0xFF), true);
    send_byte((uint8_t)(crc >> 8), true);
    for (uint8_t i = 0; i < TAIL_FLAGS; i++)      send_byte(HDLC_FLAG, false);
    LL_TIM_DisableCounter(AFSK_TIM);
}

void K10_APRS_Trigger(void)
{
    if (gK10AprsTxActive || gCurrentFunction == FUNCTION_TRANSMIT || !build_frame()) {
        gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
        return;
    }
    gK10AprsTxActive = true;
    gFlagPrepareTX   = true;            /* main loop enters FUNCTION_TRANSMIT */
}

void K10_APRS_RunTx(void)
{
    K10_AF_Stop();
    gPop = 2;                             /* stock popup 2 */
    K10_APRS_DrawPopup();
    BK4819_TransmitTone(false, 1200);   /* audio path, no local sidetone */
    SYSTEM_DelayMs(60);
    afsk_send_frame();
    gK10AprsTxActive = false;
    /* finish like a PTT release; do not touch gVfoConfigureMode (K1 docs/17 §13) */
    APP_HandleEndTransmission();
    RADIO_SetVfoState(VFO_STATE_NORMAL);
    log_append(frame, frame_len);        /* own beacons are listed too */
    gPop = 0;
    gUpdateStatus  = true;
    gUpdateDisplay = true;
}

/* ------------------------------------------------------------- services */
void K10_APRS_Service10ms(void)
{
    /* stock: demodulate only while squelch is open (here: main screen RX) */
    const bool rx = (gCurrentFunction == FUNCTION_RECEIVE) && gScreenToDisplay == DISPLAY_MAIN &&
                    !gK10AprsTxActive;
    if (rx) K10_AF_Start(); else K10_AF_Stop();
    K10_AF_Poll();

    const uint16_t n = ARX_Pending();
    if (n) {
        if (n > 2) rx_frame(ARX_Frame(), (uint16_t)(n - 2));   /* drop the FCS */
        ARX_Release();
    }

}

void K10_APRS_Tick500ms(void)
{
    static uint8_t stall;
    /* RADIO_PrepareTX may refuse (TX lock, busy channel): release after 2 s */
    if (gK10AprsTxActive && gCurrentFunction != FUNCTION_TRANSMIT) {
        if (++stall > 4) { gK10AprsTxActive = false; gFlagPrepareTX = false; stall = 0; }
    } else {
        stall = 0;
    }

    /* menu edits of the numeric fields are saved here */
    K10_APRS_PopupTick500ms();

    if (memcmp(&gSaved, &gK10Aprs, sizeof(gSaved)) != 0)
        K10_APRS_SaveConfig();

    /* periodic beacon */
    if (gK10Aprs.interval == 0) {
        gBeacon500ms = 0;
    } else if (++gBeacon500ms >= (uint16_t)gK10Aprs.interval * 120u) {
        if (gCurrentFunction != FUNCTION_TRANSMIT && gCurrentFunction != FUNCTION_RECEIVE &&
            gScreenToDisplay == DISPLAY_MAIN && K10_APRS_Ready()) {
            gBeacon500ms = 0;
            K10_APRS_Trigger();
        }
    }
}

/* ------------------------------------------------------------------ popup */
/* Stock K10 UI (0x80144b8 / 0x80164dc): a full-screen popup replaces the main
 * screen while popup state != 0. State 2 = "Sending / APRS Data..." during TX,
 * 3 = a received frame (6 s, 12 x 500 ms). While it is up, the up/down keys
 * (stock codes 12/13) browse the stored frames ("(HIS)", timer reset to 30 s),
 * any other key closes it (0x80083c6). */

static const char *const kType[] = { "POS", "MIC-E", "MSG", "OBJ", "ITEM", "WX", "NMEA", "STAT" };

/* stock type names: map our decode letter + raw data type */
static const char *type_name(const uint8_t *f, uint16_t n, char t)
{
    uint16_t p = 14;
    if (!(f[13] & 1)) while (p + 7 <= n) { const bool last = f[p + 6] & 1; p += 7; if (last) break; }
    p += 2;
    const char c = p < n ? (char)f[p] : 0;
    if (c == '`' || c == '\'') return kType[1];
    if (c == ')') return kType[4];
    if (c == '$') return kType[6];
    switch (t) {
        case 'P': return kType[0];
        case 'M': return kType[2];
        case 'O': return kType[3];
        case 'W': return kType[5];
        case 'S': return kType[7];
        default:  return "?";
    }
}

/* integer square root */
static uint32_t isqrt(uint32_t v)
{
    uint32_t r = 0, b = 1u << 30;
    while (b > v) b >>= 2;
    while (b) { if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; }
    return r;
}

/* cos(lat) in Q15, lat in microdegrees (|lat| <= 90 deg), 2nd/4th order Taylor */
static int32_t cos_q15(int32_t lat_ude)
{
    if (lat_ude < 0) lat_ude = -lat_ude;
    /* x in radians Q15: deg * pi/180 */
    const int32_t x = (int32_t)(((int64_t)lat_ude * 572) / 1000000);   /* 32768*pi/180 = 571.9 */
    const int32_t x2 = (x * x) >> 15;
    const int32_t x4 = (x2 * x2) >> 15;
    int32_t c = 32768 - x2 / 2 + x4 / 24 - ((x4 * x2) >> 15) / 720;
    return c < 0 ? 0 : c;
}

/* distance in metres and bearing in degrees from (la1,lo1) to (la2,lo2) */
static void dist_bear(int32_t la1, int32_t lo1, int32_t la2, int32_t lo2, uint32_t *m, uint16_t *deg)
{
    const int32_t dy = (la2 - la1) / 100;                                    /* 1e-4 deg */
    int32_t dlo = lo2 - lo1;
    if (dlo > 180000000) dlo -= 360000000;
    if (dlo < -180000000) dlo += 360000000;
    const int32_t dx = (int32_t)(((int64_t)(dlo / 100) * cos_q15((la1 + la2) / 2)) >> 15);
    const uint32_t ax = (uint32_t)(dx < 0 ? -dx : dx), ay = (uint32_t)(dy < 0 ? -dy : dy);
    /* 1e-4 deg = 11.1195 m */
    uint32_t d4;
    if (ax < 46000u && ay < 46000u) d4 = isqrt(ax * ax + ay * ay);
    else d4 = isqrt((ax / 16) * (ax / 16) + (ay / 16) * (ay / 16)) * 16;
    *m = (uint32_t)(((uint64_t)d4 * 111195u) / 10000u);
    /* atan2 by octant with a linear-ish approximation (about 1 deg error) */
    uint32_t a;
    if (ax == 0 && ay == 0) a = 0;
    else if (ax <= ay) a = (uint32_t)((uint64_t)ax * 45u * 1000u / ay);           /* deg*1000, 0..45 */
    else a = 90000u - (uint32_t)((uint64_t)ay * 45u * 1000u / ax);
    /* correct the linear atan: atan(t) ~= 45t + 15.6t(1-t) for t in [0,1] */
    {
        const uint32_t t = ax <= ay ? (ay ? ax * 1000u / ay : 0) : (ax ? ay * 1000u / ax : 0);   /* 0..1000 */
        const uint32_t corr = 156u * t / 10000u * (1000u - t) / 100u;                          /* deg*1000 */
        a = ax <= ay ? a + corr : a - corr;
    }
    uint32_t b = a / 1000u;          /* 0..90 from north towards east, first quadrant */
    if (dx >= 0 && dy >= 0)      *deg = (uint16_t)b;
    else if (dx >= 0 && dy < 0)  *deg = (uint16_t)(180u - b);
    else if (dx < 0 && dy < 0)   *deg = (uint16_t)(180u + b);
    else                         *deg = (uint16_t)((360u - b) % 360u);
}

static const char *compass(uint16_t deg)
{
    static const char *const c[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    return c[((deg + 22u) / 45u) % 8u];
}

/* course/speed/altitude: uncompressed "ccc/sss" after the symbol, "/A=aaaaaa",
 * Mic-E bytes 4..6. speed knots -> km/h, altitude feet -> m. */
static void extras(const uint8_t *f, uint16_t n, int16_t *course, int16_t *kmh, int32_t *alt_m, const char **cmnt)
{
    *course = -1; *kmh = -1; *alt_m = -100000; *cmnt = 0;
    uint16_t p = 14;
    if (!(f[13] & 1)) while (p + 7 <= n) { const bool last = f[p + 6] & 1; p += 7; if (last) break; }
    p += 2;
    if (p >= n) return;
    const char *in = (const char *)f + p;
    const uint16_t len = (uint16_t)(n - p);
    const char *rest = 0;
    if ((in[0] == '`' || in[0] == '\'') && len >= 9) {
        const int sp = ((uint8_t)in[4] - 28) * 10 + ((uint8_t)in[5] - 28) / 10;
        const int dc = (((uint8_t)in[5] - 28) % 10) * 100 + ((uint8_t)in[6] - 28);
        int spd = sp >= 800 ? sp - 800 : sp;
        int crs = dc >= 400 ? dc - 400 : dc;
        *kmh = (int16_t)(spd * 1852 / 1000);
        *course = (int16_t)crs;
        rest = in + 9;
    } else {
        const char *pos = 0;
        if (in[0] == '!' || in[0] == '=') pos = in + 1;
        else if ((in[0] == '/' || in[0] == '@') && len > 8) pos = in + 8;
        else if (in[0] == ';' && len > 18) pos = in + 18;
        if (pos && pos[0] >= '0' && pos[0] <= '9' && (uint16_t)(pos - in) + 19 <= len) {
            rest = pos + 19;
            if ((uint16_t)(rest - in) + 7 <= len && rest[3] == '/' &&
                rest[0] >= '0' && rest[0] <= '9' && rest[4] >= '0' && rest[4] <= '9') {
                *course = (int16_t)((rest[0] - '0') * 100 + (rest[1] - '0') * 10 + (rest[2] - '0'));
                *kmh = (int16_t)(((rest[4] - '0') * 100 + (rest[5] - '0') * 10 + (rest[6] - '0')) * 1852 / 1000);
                rest += 7;
            }
        } else if (pos && (uint16_t)(pos - in) + 13 <= len) {
            rest = pos + 13;
        } else if (in[0] == ':' || in[0] == '>') {
            rest = in + 1;
        }
    }
    if (!rest) return;
    /* altitude "/A=aaaaaa" anywhere in the comment */
    for (const char *q = rest; q + 9 <= in + len; q++) {
        if (q[0] == '/' && q[1] == 'A' && q[2] == '=') {
            int32_t ft = 0; bool neg = false;
            for (int k = 3; k < 9; k++) {
                if (q[k] == '-') neg = true;
                else if (q[k] >= '0' && q[k] <= '9') ft = ft * 10 + (q[k] - '0');
            }
            *alt_m = (neg ? -ft : ft) * 3048 / 10000;
            break;
        }
    }
    *cmnt = rest;
}

static void fmt_deg(char *o, int32_t v, char pos, char neg)
{
    const char h = v < 0 ? neg : pos;
    if (v < 0) v = -v;
    /* stock shows ddmm.mm style; use degrees and decimal minutes */
    const uint32_t d = (uint32_t)v / 1000000u;
    const uint32_t mm = ((uint32_t)v % 1000000u) * 60u / 10000u;   /* minutes x100 */
    sprintf(o, "%u %u.%u%u%c", (unsigned)d, (unsigned)(mm / 100), (unsigned)(mm % 100 / 10), (unsigned)(mm % 10), h);
}

bool K10_APRS_PopupActive(void)
{
    return gPop != 0;
}

void K10_APRS_DrawPopup(void)
{
    char s[32];
    UI_DisplayClear();
    if (gPop == 2) {
        UI_PrintString("Sending", 0, 127, 1, 8);
        UI_PrintString("APRS Data...", 0, 127, 3, 8);
        ST7565_BlitFullScreen();
        return;
    }
    uint8_t f[LOG_FRAME]; uint16_t n; uint8_t hms[3];
    if (!K10_APRS_LogGet(gPopIdx, f, &n, hms)) {
        UI_PrintString("LIST EMPTY", 0, 127, 3, 8);
        ST7565_BlitFullScreen();
        return;
    }
    int32_t la, lo; bool hp;
    const char t = K10_APRS_Decode(f, n, &la, &lo, &hp);
    sprintf(s, "APRS(%s)%s", type_name(f, n, t), gPopHis ? "(HIS)" : "");
    UI_PrintStringSmallBold(s, 0, 0, 0);

    char src[12], dst[12];
    addr_text(f + 7, src);
    addr_text(f, dst);
    int16_t crs, kmh; int32_t alt; const char *cm;
    extras(f, n, &crs, &kmh, &alt, &cm);
    uint8_t line = 1;
    if (t == 'M' && cm) {
        /* message ":ADDRESSEE:text" -> "SRC:text" */
        const char *tx = cm + 10 <= (const char *)f + n ? cm + 10 : cm;
        char m[40];
        uint8_t k = 0;
        while (tx < (const char *)f + n && k < 39 && *tx != '{') m[k++] = *tx++;
        m[k] = 0;
        sprintf(s, "%s:%s", src, m);
    } else {
        sprintf(s, "%s->%s", src, dst);
    }
    s[21] = 0;
    UI_PrintStringSmallNormal(s, 0, 0, line++);

    if (hp) {
        int32_t ola, olo;
        if (K10_GPS_Pos(&ola, &olo)) {
            uint32_t m; uint16_t deg;
            dist_bear(ola, olo, la, lo, &m, &deg);
            if (m >= 1000)
                sprintf(s, "pos:%ukm %s%u%c", (unsigned)(m / 1000), compass(deg), (unsigned)deg, 0x7F);
            else
                sprintf(s, "pos:%um %s%u%c", (unsigned)m, compass(deg), (unsigned)deg, 0x7F);
        } else {
            strcpy(s, "pos:unlock");
        }
        UI_PrintStringSmallNormal(s, 0, 0, line++);
        char a[16];
        fmt_deg(a, la, 'N', 'S');
        sprintf(s, "lat:%s", a);
        UI_PrintStringSmallNormal(s, 0, 0, line++);
        fmt_deg(a, lo, 'E', 'W');
        sprintf(s, "lon:%s", a);
        UI_PrintStringSmallNormal(s, 0, 0, line++);
    }
    if (alt > -100000 || kmh >= 0) {
        char a[12] = "", b[16] = "";
        if (alt > -100000) sprintf(a, "alt:%dm ", (int)alt);
        if (kmh >= 0) sprintf(b, "%ukm/h %u%c", (unsigned)kmh, (unsigned)crs, 0x7F);
        sprintf(s, "%s%s", a, b);
        s[21] = 0;
        UI_PrintStringSmallNormal(s, 0, 0, line++);
    }
    if (t != 'M' && cm && line < 7) {
        char c[22];
        uint8_t k = 0;
        while (cm < (const char *)f + n && k < 17) { const char ch = *cm++; c[k++] = (ch >= ' ' && ch <= '~') ? ch : '.'; }
        c[k] = 0;
        if (k) { sprintf(s, "CMT %s", c); UI_PrintStringSmallNormal(s, 0, 0, line); }
    }
    ST7565_BlitFullScreen();
}

static void pop_show(uint8_t state, uint16_t idx, bool his, uint8_t t500)
{
    gPop = state;
    gPopIdx = idx;
    gPopHis = his;
    gPop500ms = t500;
    gUpdateDisplay = true;
}

/* main-screen key hook: true = consumed */
bool K10_APRS_PopupKey(KEY_Code_t key, bool pressed, bool held)
{
    if (gPop != 3)
        return false;
    if (!pressed || held)
        return true;
    if (key == KEY_UP || key == KEY_DOWN) {
        uint16_t i = gPopIdx;
        if (key == KEY_DOWN && i + 1 < gLogCount) i++;
        if (key == KEY_UP && i > 0) i--;
        pop_show(3, i, true, 60);
        return true;
    }
    if (key == KEY_PTT)
        return false;                     /* PTT closes it and still keys up */
    pop_show(0, 0, false, 0);
    return true;
}

/* history ("(HIS)") from the beacon key long press, 30 s like stock's menu entry */
void K10_APRS_ShowHistory(void)
{
    pop_show(3, 0, true, 60);
}

void K10_APRS_PopupTick500ms(void)
{
    if (gPop == 3 && gPop500ms && --gPop500ms == 0)
        pop_show(0, 0, false, 0);
}

static void pop_show_rx(void)
{
    pop_show(3, 0, false, 12);           /* stock: 12 x 500 ms */
}
