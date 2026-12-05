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
#include "app/k10_stream.h"
#include "app/k10_aprs_rx.h"
#include "app/k10_gps.h"
#include "app/k10_clock.h"
#include "app/app.h"
#include "audio.h"
#include "driver/bk4819.h"
#include "driver/keyboard.h"
#include "driver/py25q16.h"
#include "driver/st7565.h"
#include "driver/system.h"
#include "external/printf/printf.h"
#include "font.h"
#include "functions.h"
#include "misc.h"
#include "radio.h"
#include "app/uart.h"
#include "ui/helper.h"
#include "ui/ui.h"
#include "py32f071_ll_bus.h"
#include "py32f071_ll_tim.h"

/* ------------------------------------------------------------------ config */
#define CFG_ADDR        0x0E0000u
#define CFG_MAGIC       0x4B41u     /* "AK" */
#define CFG_VERSION     2u          /* 2: comment 27 -> 43 chars */
#define STOCK_APRS_ADDR 0x01E000u   /* stock APRS settings block, 256 B, physical */
#define STOCK_APRS_LEN  0x100u
#define STOCK_PATH_OFF  0x38u
#define STOCK_PATH_N    48u
#define STOCK_CMNT_OFF  0xC8u
#define STOCK_CMNT_N    49u
/* Received frames live where stock 8.02.16 keeps them, in its format, so both
 * firmwares share one history: 0x22000 + (seq % 64) * 256 (dumped 2026-11-25). */
#define LOG_BASE     0x022000u
#define LOG_SLOTS    64u
#define LOG_SLOT     256u
#define LOG_FRAME    (LOG_SLOT - 0x18u - 1u)

typedef struct __attribute__((packed)) {
    uint16_t       magic;
    uint8_t        version;
    k10_aprs_cfg_t cfg;
} cfg_block_t;

typedef struct __attribute__((packed)) {   /* version 1 layout */
    char    call[K10_APRS_CALL_LEN + 1];
    uint8_t ssid, path, interval;
    char    sym_table, sym_code;
    char    cmnt[28];
    char    lat[9], lon[10];
} cfg_v1_t;

typedef struct __attribute__((packed)) {
    uint32_t seq;           /* 0, 1, 2 ... (0xFFFFFFFF = empty) */
    uint32_t utc;           /* receive time, Unix seconds */
    char     call[12];      /* source "CALL-SS" text */
    uint8_t  pad[4];        /* 00 FF FF FF */
    uint8_t  frame[LOG_SLOT - 0x18u];   /* AX.25 frame without FCS, 0x00-terminated */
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
static uint8_t  gPopPage;      /* text page inside the frame (MENU) */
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

/* Stock APRS settings (external flash 0x01E000, physical, 256 B):
 *   +0x0C..0x0D  u16 LE  beacon interval in seconds (0 = manual)
 *   +0x0E/+0x0F  u8      SSID (0..15)
 *   +0x18/+0x1C  i32 LE  fixed latitude / longitude in micro-degrees
 *   +0x20/+0x21  char    hemisphere 'N'/'S', 'E'/'W'
 *   +0x28/+0x30  char[8] callsign (NUL-terminated, max 6 chars)
 *   +0x38..0x67  char[48] path text ("", "WIDE1-1", "WIDE1-1,WIDE2-1")
 *   +0xC8..0xF8  char[49] comment (0-padded)
 * Unified bidirectionally with gK10Aprs so stock firmware, stock phone App,
 * and ported firmware share one APRS configuration. */
static void cfg_from_stock(void)
{
    uint8_t s[STOCK_APRS_LEN];
    PY25Q16_ReadBufferPhysical(STOCK_APRS_ADDR, s, sizeof(s));
    if (s[0x28] >= 'A' && s[0x28] <= 'Z') {
        memcpy(gK10Aprs.call, s + 0x28, K10_APRS_CALL_LEN);
        gK10Aprs.call[K10_APRS_CALL_LEN] = 0;
        for (uint8_t i = 0; i < K10_APRS_CALL_LEN; i++)
            if (gK10Aprs.call[i] < '0' || gK10Aprs.call[i] > 'Z') { gK10Aprs.call[i] = 0; break; }
        if (s[0x0E] <= 15u)
            gK10Aprs.ssid = s[0x0E];
        uint16_t sec;
        memcpy(&sec, s + 0x0C, 2);
        if (sec != 0xFFFFu) {
            uint16_t mins = (uint16_t)(sec / 60u);
            gK10Aprs.interval = (mins <= 60u) ? (uint8_t)mins : 60u;
        }
        if (s[STOCK_PATH_OFF] != 0xFFu) {
            char pbuf[STOCK_PATH_N + 1];
            memcpy(pbuf, s + STOCK_PATH_OFF, STOCK_PATH_N);
            pbuf[STOCK_PATH_N] = 0;
            gK10Aprs.path = strstr(pbuf, "WIDE2") ? 2 : strstr(pbuf, "WIDE1") ? 1 : 0;
        }
    }
    if (s[STOCK_CMNT_OFF] != 0xFFu) {
        uint8_t k = 0;
        while (k < K10_APRS_CMNT_LEN && s[STOCK_CMNT_OFF + k] >= ' ' && s[STOCK_CMNT_OFF + k] <= '~') {
            gK10Aprs.cmnt[k] = (char)s[STOCK_CMNT_OFF + k];
            k++;
        }
        gK10Aprs.cmnt[k] = 0;
    }
    int32_t la, lo;
    memcpy(&la, s + 0x18, 4);
    memcpy(&lo, s + 0x1C, 4);
    if (la > -90000000 && la < 90000000 && lo > -180000000 && lo < 180000000 && (la || lo)) {
        char ns = (s[0x20] == 'N' || s[0x20] == 'S') ? (char)s[0x20] : (la < 0 ? 'S' : 'N');
        char ew = (s[0x21] == 'E' || s[0x21] == 'W') ? (char)s[0x21] : (lo < 0 ? 'W' : 'E');
        if (la < 0) la = -la;
        if (lo < 0) lo = -lo;
        /* micro-degrees -> ddmm.mm / dddmm.mm */
        const uint32_t lam = (uint32_t)(la % 1000000) * 6u / 1000u;   /* 1/100 min */
        const uint32_t lom = (uint32_t)(lo % 1000000) * 6u / 1000u;
        sprintf(gK10Aprs.lat, "%02u%02u.%02u%c", (unsigned)(la / 1000000), (unsigned)(lam / 100), (unsigned)(lam % 100), ns);
        sprintf(gK10Aprs.lon, "%03u%02u.%02u%c", (unsigned)(lo / 1000000), (unsigned)(lom / 100), (unsigned)(lom % 100), ew);
    }
}

static void cfg_to_stock(void)
{
    uint8_t s[STOCK_APRS_LEN];
    PY25Q16_ReadBufferPhysical(STOCK_APRS_ADDR, s, sizeof(s));

    const uint16_t sec = (uint16_t)gK10Aprs.interval * 60u;
    memcpy(s + 0x0C, &sec, 2);
    s[0x0E] = gK10Aprs.ssid;
    s[0x0F] = gK10Aprs.ssid;

    int32_t la, lo;
    if (K10_GPS_ParseAprs(gK10Aprs.lat, gK10Aprs.lon, &la, &lo)) {
        const char ns = la < 0 ? 'S' : 'N';
        const char ew = lo < 0 ? 'W' : 'E';
        const int32_t ala = la < 0 ? -la : la;
        const int32_t alo = lo < 0 ? -lo : lo;
        memcpy(s + 0x18, &ala, 4);
        memcpy(s + 0x1C, &alo, 4);
        s[0x20] = (uint8_t)ns;
        s[0x21] = (uint8_t)ew;
    }

    memset(s + 0x28, 0, 8);
    memcpy(s + 0x28, gK10Aprs.call, strlen(gK10Aprs.call));
    memset(s + 0x30, 0, 8);
    memcpy(s + 0x30, gK10Aprs.call, strlen(gK10Aprs.call));

    memset(s + STOCK_PATH_OFF, 0, STOCK_PATH_N);
    if (gK10Aprs.path == 1)
        memcpy(s + STOCK_PATH_OFF, "WIDE1-1", 7);
    else if (gK10Aprs.path >= 2)
        memcpy(s + STOCK_PATH_OFF, "WIDE1-1,WIDE2-1", 15);

    memset(s + STOCK_CMNT_OFF, 0, STOCK_CMNT_N);
    memcpy(s + STOCK_CMNT_OFF, gK10Aprs.cmnt, strlen(gK10Aprs.cmnt));

    /* Driver skips erase/program automatically when bytes are unchanged */
    PY25Q16_WriteBufferPhys(STOCK_APRS_ADDR, s, sizeof(s));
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
    cfg_to_stock();
    gSaved = gK10Aprs;
}

static void log_init(void)
{
    gLogSeq = 0; gLogCount = 0; gLogHead = 0;
    bool any = false;
    for (uint16_t i = 0; i < LOG_SLOTS; i++) {
        uint32_t seq;
        PY25Q16_ReadBuffer(LOG_BASE + (uint32_t)i * LOG_SLOT, &seq, sizeof(seq));
        if (seq == 0xFFFFFFFFu || (seq % LOG_SLOTS) != i)
            continue;
        gLogCount++;
        if (!any || seq > gLogSeq) { gLogSeq = seq; gLogHead = i; any = true; }
    }
}

void K10_APRS_Init(void)
{
    cfg_block_t b;
    PY25Q16_ReadBuffer(CFG_ADDR, &b, sizeof(b));
    if (b.magic == CFG_MAGIC && b.version == CFG_VERSION) {
        gK10Aprs = b.cfg;
    } else if (b.magic == CFG_MAGIC && b.version == 1u) {
        const cfg_v1_t *o = (const cfg_v1_t *)&b.cfg;
        cfg_defaults();
        memcpy(gK10Aprs.call, o->call, sizeof(o->call));
        gK10Aprs.ssid = o->ssid; gK10Aprs.path = o->path; gK10Aprs.interval = o->interval;
        gK10Aprs.sym_table = o->sym_table; gK10Aprs.sym_code = o->sym_code;
        memcpy(gK10Aprs.cmnt, o->cmnt, sizeof(o->cmnt));
        memcpy(gK10Aprs.lat, o->lat, sizeof(o->lat));
        memcpy(gK10Aprs.lon, o->lon, sizeof(o->lon));
    } else {
        cfg_defaults();
    }
    /* Always pull shared fields from stock 0x01E000 so stock and ported stay unified */
    cfg_from_stock();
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
bool K10_APRS_LogGet(uint16_t f, uint8_t *frame, uint16_t *len, uint32_t *utc)
{
    if (f >= gLogCount || f > gLogSeq)
        return false;
    const uint32_t seq = gLogSeq - f;
    log_rec_t r;
    PY25Q16_ReadBuffer(LOG_BASE + (seq % LOG_SLOTS) * LOG_SLOT, &r, sizeof(r));
    if (r.seq != seq)
        return false;
    uint16_t n = 0;
    while (n < LOG_FRAME && r.frame[n] != 0)
        n++;
    if (n < 16)
        return false;
    memcpy(frame, r.frame, n);
    *len = n;
    *utc = r.utc;
    return true;
}

static uint8_t addr_text(const uint8_t *a, char *o);

static void log_append(const uint8_t *f, uint16_t n)
{
    log_rec_t r;
    memset(&r, 0xFF, sizeof(r));
    /* stock stores the frame 0x00-terminated: cut at a 0x00 in the info field */
    uint16_t k = 0;
    while (k < n && k < LOG_FRAME && (k < 16 || f[k] != 0))
        k++;
    r.seq = gLogCount ? gLogSeq + 1u : 0u;
    r.utc = K10_Clock_Valid() ? K10_Clock_Utc() : 0;
    memset(r.call, 0, sizeof(r.call));
    addr_text(f + 7, r.call);
    r.pad[0] = 0;
    memcpy(r.frame, f, k);
    r.frame[k] = 0;
    const uint16_t slot = (uint16_t)(r.seq % LOG_SLOTS);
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
static void last_take(const uint8_t *f, uint16_t n);

static void rx_frame(const uint8_t *f, uint16_t n)
{
    UART_K10_ForwardAprs(f, n);         /* stock 0x02E1 to the phone */
    log_append(f, n);
    last_take(f, n);
    pop_show_rx();
}

/* ------------------------------------------------------------------- TX */
#define APRS_DEST      "APK10P"       /* experimental tocall (AP + Kxx) */
#define HDLC_FLAG      0x7E
#define TXDELAY_FLAGS  38
#define TAIL_FLAGS     3
#define FRAME_MAX      130            /* stock 0x02DD / 0x02E1 carry up to 128 B */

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

static const char *gPopWhy;               /* popup 6: why the beacon was not sent */
static void pop_show(uint8_t state, uint16_t idx, bool his, uint8_t t500);

void K10_APRS_Trigger(void)
{
    const char *why = NULL;
    if (gK10AprsTxActive || gCurrentFunction == FUNCTION_TRANSMIT)
        why = "Busy";
    else if (!gK10Aprs.call[0] || strcmp(gK10Aprs.call, "N0CALL") == 0)
        why = "Set callsign";
    else if (!build_frame())
        why = "No position";
    if (why) {
        /* tell it on screen too: the beep is silent when Beep is off */
        gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
        gPopWhy = why;
        pop_show(6, 0, false, 6);         /* 3 s */
        return;
    }
    gK10AprsTxActive = true;
    gFlagPrepareTX   = true;            /* main loop enters FUNCTION_TRANSMIT */
}

/* stock 0x02DD: the phone hands over a whole AX.25 frame (no FCS) */
bool K10_APRS_SendRaw(const uint8_t *f, uint16_t n)
{
    if (n < 16 || n > FRAME_MAX || gK10AprsTxActive || gCurrentFunction == FUNCTION_TRANSMIT ||
        gCurrentFunction == FUNCTION_RECEIVE)
        return false;
    memcpy(frame, f, n);
    frame_len = n;
    gK10AprsTxActive = true;
    gFlagPrepareTX   = true;
    return true;
}

/* stock 0x02BC position (ddmm.mmmm x 10000 + 'N'/'S', 'E'/'W'): becomes the
 * default position, as a GPS fix does (saved by the 500 ms tick) */
void K10_APRS_SetPhonePos(uint32_t lat, char ns, uint32_t lon, char ew)
{
    if (lat > 90000000u || lon > 180000000u || (ns != 'N' && ns != 'S') || (ew != 'E' && ew != 'W'))
        return;
    const uint32_t lam = (lat % 1000000u + 50u) / 100u, lom = (lon % 1000000u + 50u) / 100u;
    if (lam >= 6000u || lom >= 6000u)
        return;
    sprintf(gK10Aprs.lat, "%02u%02u.%02u%c", (unsigned)(lat / 1000000u), (unsigned)(lam / 100u), (unsigned)(lam % 100u), ns);
    sprintf(gK10Aprs.lon, "%03u%02u.%02u%c", (unsigned)(lon / 1000000u), (unsigned)(lom / 100u), (unsigned)(lom % 100u), ew);
}

/* stock 0x02C5 wrote raw flash: pick up stock APRS settings / log changes */
void K10_APRS_FlashWritten(uint32_t addr, uint16_t n)
{
    const uint32_t end = addr + n;
    if (addr < STOCK_APRS_ADDR + 0x1000u && end > STOCK_APRS_ADDR) {
        cfg_from_stock();
        cfg_sanitize();
        gSaved = gK10Aprs;
    }
    if (addr < LOG_BASE + LOG_SLOTS * LOG_SLOT && end > LOG_BASE)
        log_init();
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
    /* audio for the phone: on every screen, and with the squelch held open */
    const bool rx = ((gCurrentFunction == FUNCTION_RECEIVE && (gScreenToDisplay == DISPLAY_MAIN || K10_STREAM_On())) ||
                     (gCurrentFunction == FUNCTION_MONITOR && K10_STREAM_On())) && !gK10AprsTxActive;
    if (rx) K10_AF_Start(); else K10_AF_Stop();
    K10_AF_Poll();

    /* The log goes to flash, and that throws away the audio still waiting for the
     * phone, the end of this very packet: let it go out first (300 ms) */
    static uint8_t wait;
    const uint16_t n = ARX_Pending();
    if (n && K10_STREAM_On() && ++wait < 30u)
        return;
    wait = 0;
    if (n) {
        rx_frame(ARX_Frame(), (uint16_t)(n - 2));   /* drop the FCS */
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

    /* the last GPS fix becomes the default (fixed) position, like stock:
     * on the first fix after power-on, then at most every 10 min (flash wear) */
    {
        static uint16_t since = 0xFFFF;
        char la[9], lo[10];
        if (since < 0xFFFF) since++;
        if (since >= 1200u && K10_GPS_AprsPos(la, lo)) {
            since = 0;
            memcpy(gK10Aprs.lat, la, sizeof(la));
            memcpy(gK10Aprs.lon, lo, sizeof(lo));
        }
    }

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

/* stock: E103°47'01" / N36°05'43" (degrees, minutes, seconds) */
static void fmt_deg(char *o, int32_t v, char pos, char neg)
{
    const char h = v < 0 ? neg : pos;
    if (v < 0) v = -v;
    const uint32_t d = (uint32_t)v / 1000000u;
    const uint32_t sec = ((uint32_t)v % 1000000u) * 36u / 10000u;     /* seconds of the degree */
    sprintf(o, "%c%u%c%02u'%02u\"", h, (unsigned)d, 0x7F, (unsigned)(sec / 60u), (unsigned)(sec % 60u));
}

bool K10_APRS_PopupActive(void)
{
    return gPop != 0;
}

/* ---- stock-style compass (bottom right of the frame detail) ---- */
static void px(int16_t x, int16_t y)
{
    if (x >= 0 && x < 128 && y >= 0 && y < 56)
        gFrameBuffer[y >> 3][x] |= (uint8_t)(1u << (y & 7));
}

/* sin(deg) * 64 */
static int16_t isin64(int16_t d)
{
    static const uint8_t t[19] = {0,6,11,17,22,27,32,37,41,45,49,52,55,58,60,62,63,64,64};
    d %= 360; if (d < 0) d += 360;
    int16_t sign = 1;
    if (d >= 180) { d -= 180; sign = -1; }
    if (d > 90) d = 180 - d;
    const int16_t i = d / 5, r = d % 5;
    return sign * (int16_t)(t[i] + ((t[i + 1] - t[i]) * r) / 5);
}

static void glyph(int16_t x, int16_t y, const uint8_t g[5])
{
    for (int16_t r = 0; r < 5; r++)
        for (int16_t c = 0; c < 3; c++)
            if (g[r] & (4u >> c)) px(x + c, y + r);
}

static void draw_compass(uint16_t bearing)
{
    /* the K10 LCD pixels are ~1.5x taller than wide (a 14 px "circle" came out
     * 215 x 320 in a photo): draw an ellipse that looks round */
    static const uint8_t gN[5] = {5,7,7,7,5}, gS[5] = {7,4,7,1,7}, gE[5] = {7,4,6,4,7}, gW[5] = {5,5,7,7,5};
    const int16_t cx = 108, cy = 39, RY = 13, RX = 19;
    #define EX(d, r) (cx + (isin64(d) * (r) * RX) / (64 * RY))
    #define EY(d, r) (cy - (isin64((d) + 90) * (r)) / 64)
    for (int16_t d = 0; d < 360; d += 3)
        px(EX(d, RY), EY(d, RY));
    for (int16_t d = 45; d < 360; d += 90)            /* ticks at NE / SE / SW / NW */
        for (int16_t k = RY - 3; k < RY; k++)
            px(EX(d, k), EY(d, k));
    glyph(cx - 1, cy - RY + 2, gN);
    glyph(cx - 1, cy + RY - 6, gS);
    glyph(cx + RX - 6, cy - 2, gE);
    glyph(cx - RX + 4, cy - 2, gW);
    const int16_t L = RY - 4;
    for (int16_t k = -3; k <= L; k++)
        px(EX((int16_t)bearing, k), EY((int16_t)bearing, k));
    const int16_t hx = EX((int16_t)bearing, L), hy = EY((int16_t)bearing, L);
    for (int16_t k = 1; k <= 3; k++) {          /* head: two strokes back at +-30 deg */
        px(hx - (isin64((int16_t)bearing + 30) * k * RX) / (64 * RY), hy + (isin64((int16_t)bearing + 120) * k) / 64);
        px(hx - (isin64((int16_t)bearing - 30) * k * RX) / (64 * RY), hy + (isin64((int16_t)bearing + 60) * k) / 64);
    }
    #undef EX
    #undef EY
}

/* information field of a frame (after the address field + control/PID) */
static const char *info_field(const uint8_t *f, uint16_t n, uint16_t *len)
{
    uint16_t p = 14;
    if (!(f[13] & 1)) while (p + 7 <= n) { const bool last = f[p + 6] & 1; p += 7; if (last) break; }
    p += 2;
    if (p > n) p = n;
    *len = (uint16_t)(n - p);
    return (const char *)f + p;
}

/* ------------------------------------------------------------- screens
 * Stock K10 (photos 2026-11-25):
 *   INFO BOX  list, one entry ">hh:mm:ss CALL", "nn/NN"; left/right select,
 *             MENU opens the entry, EXIT leaves.
 *   detail    page 0 = APRS(FIX)(type)(HIS) / src->dst / pos / lon / lat /
 *             comment + compass; following pages (user's choice) = src->dst,
 *             t:yyyy-mm-dd hh:mm:ss and the whole packet text, 4 lines a page.
 *             Right = next page, left = previous page. A new frame opens its
 *             detail at once (12 x 500 ms unless a key is used). */
#define W_TXT 21u                       /* stock 6 px font: 21 characters a line */

static void detail_title(const uint8_t *f, uint16_t n, char t, bool fix)
{
    char s[32];
    sprintf(s, "APRS%s(%s)%s", fix ? "(FIX)" : "", type_name(f, n, t), gPopHis ? "(HIS)" : "");
    UI_PrintStringSmallNormal(s, 0, 127, 0);
}

static uint8_t text_pages(uint16_t tlen)
{
    const uint16_t lines = (uint16_t)((tlen + 5u + W_TXT - 1u) / W_TXT);   /* "TEXT:" prefix */
    return (uint8_t)(1u + (lines + 3u) / 4u);
}

static void draw_detail(void)
{
    char s[40];
    uint8_t f[LOG_FRAME]; uint16_t n; uint32_t utc;
    if (!K10_APRS_LogGet(gPopIdx, f, &n, &utc)) {
        UI_PrintString("LIST EMPTY", 0, 127, 3, 8);
        return;
    }
    int32_t la, lo; bool hp;
    const char t = K10_APRS_Decode(f, n, &la, &lo, &hp);
    int32_t ola = 0, olo = 0;
    const bool fix = K10_GPS_Pos(&ola, &olo);
    const bool own = fix || K10_GPS_ParseAprs(gK10Aprs.lat, gK10Aprs.lon, &ola, &olo);
    char src[12], dst[12];
    addr_text(f + 7, src);
    addr_text(f, dst);
    uint16_t tlen;
    const char *txt = info_field(f, n, &tlen);
    const uint8_t pages = text_pages(tlen);
    if (gPopPage >= pages) gPopPage = (uint8_t)(pages - 1u);

    detail_title(f, n, t, fix);
    sprintf(s, "%s->%s", src, dst);
    s[W_TXT] = 0;
    UI_PrintStringSmallNormal(s, 0, 0, 1);

    if (gPopPage == 0) {
        uint8_t line = 2;
        bool comp = false;
        uint16_t bearing = 0;
        int16_t crs, kmh; int32_t alt; const char *cm;
        extras(f, n, &crs, &kmh, &alt, &cm);
        if (hp) {
            if (own) {
                uint32_t m; uint16_t deg;
                dist_bear(ola, olo, la, lo, &m, &deg);
                bearing = deg;
                comp = true;
                if (m >= 1000)
                    sprintf(s, "pos:%ukm %s%u%c", (unsigned)(m / 1000), compass(deg), (unsigned)deg, 0x7F);
                else
                    sprintf(s, "pos:%um %s%u%c", (unsigned)m, compass(deg), (unsigned)deg, 0x7F);
            } else {
                strcpy(s, "pos:unlock");
            }
            UI_PrintStringSmallNormal(s, 0, 0, line++);
            char a[16];
            fmt_deg(a, lo, 'E', 'W');
            sprintf(s, "lon:%s", a);
            UI_PrintStringSmallNormal(s, 0, 0, line++);
            fmt_deg(a, la, 'N', 'S');
            sprintf(s, "lat:%s", a);
            UI_PrintStringSmallNormal(s, 0, 0, line++);
        }
        /* message text or comment on the remaining rows */
        const char *c = (t == 'M' && tlen > 10) ? txt + 10 : (hp ? cm : txt);
        const char *end = (const char *)f + n;
        const uint8_t w = comp ? 15u : W_TXT;
        while (c && c < end && line < 7) {
            uint8_t k = 0;
            while (c < end && k < w) {
                const char ch = *c++;
                if (t == 'M' && ch == '{') { c = end; break; }
                s[k++] = (ch >= ' ' && ch <= '~') ? ch : '.';
            }
            s[k] = 0;
            if (k) UI_PrintStringSmallNormal(s, 0, 0, line++);
            if (hp) break;                      /* stock: one comment line beside the compass */
        }
        if (comp)
            draw_compass(bearing);
    } else {
        if (utc) {
            k10_tm_t tm;
            K10_Clock_Split(K10_Clock_ToLocal(utc), &tm);
            sprintf(s, "t:%04u-%02u-%02u %02u:%02u:%02u", tm.year, tm.month, tm.day, tm.hour, tm.min, tm.sec);
        } else {
            strcpy(s, "t:--");
        }
        UI_PrintStringSmallNormal(s, 0, 0, 2);
        /* "TEXT:" + info field, W_TXT per line, 4 lines a page */
        const uint16_t first = (uint16_t)(gPopPage - 1u) * 4u;
        for (uint8_t r = 0; r < 4; r++) {
            const uint16_t ln = first + r;
            uint8_t k = 0;
            for (uint16_t i = 0; i < W_TXT; i++) {
                const uint16_t pos = (uint16_t)(ln * W_TXT + i);   /* position in "TEXT:"+txt */
                char ch;
                if (pos < 5u) ch = "TEXT:"[pos];
                else if (pos - 5u < tlen) ch = txt[pos - 5u];
                else break;
                s[k++] = (ch >= ' ' && ch <= '~') ? ch : '.';
            }
            s[k] = 0;
            if (!k) break;
            UI_PrintStringSmallNormal(s, 0, 0, (uint8_t)(3 + r));
        }
    }
}

/* K1 APRS style log (user, 2026-11-25): "LOG n/N", 3 entries a screen, each
 * a bold ">R CALL     hh:mm" line and the start of the packet text; MENU shows
 * the whole frame 5 lines at a time. Rows 0..6 sit under the status bar. */
static void log_dir_call(const uint8_t *f, char *call, char *dir)
{
    addr_text(f + 7, call);
    char own[12];
    if (gK10Aprs.ssid) sprintf(own, "%s-%u", gK10Aprs.call, (unsigned)gK10Aprs.ssid);
    else strcpy(own, gK10Aprs.call);
    *dir = strcmp(call, own) == 0 ? 'T' : 'R';
}

static void draw_list(void)
{
    char s[32];
    sprintf(s, "LOG %u/%u", gLogCount ? (unsigned)(gPopIdx + 1) : 0u, (unsigned)gLogCount);
    UI_PrintStringSmallBold(s, 0, 0, 0);
    if (gLogCount == 0) {
        UI_PrintStringSmallNormal("No messages", 0, 127, 3);
        return;
    }
    const uint16_t page = gPopIdx / 3u;
    for (uint8_t k = 0; k < 3; k++) {
        const uint16_t i = (uint16_t)(page * 3u + k);
        uint8_t f[LOG_FRAME]; uint16_t n; uint32_t utc;
        if (!K10_APRS_LogGet(i, f, &n, &utc))
            break;
        char call[12], dir;
        log_dir_call(f, call, &dir);
        char hm[6] = "--:--";
        if (utc) {
            k10_tm_t tm;
            K10_Clock_Split(K10_Clock_ToLocal(utc), &tm);
            sprintf(hm, "%02u:%02u", tm.hour, tm.min);
        }
        /* bold font is 7 px: 18 characters */
        uint8_t m = (uint8_t)sprintf(s, "%c%c %s", i == gPopIdx ? '>' : ' ', dir, call);
        while (m < 13) s[m++] = ' ';
        strcpy(s + m, hm);
        s[18] = 0;
        UI_PrintStringSmallBold(s, 0, 0, (uint8_t)(1 + k * 2));
        uint16_t tl;
        const char *txt = info_field(f, n, &tl);
        uint8_t j = 0;
        for (; j < 20 && j < tl; j++)
            s[j] = (txt[j] >= ' ' && txt[j] <= '~') ? txt[j] : '.';
        s[j] = 0;
        UI_PrintStringSmallNormal(s, FONT_SMALL_PITCH, 0, (uint8_t)(2 + k * 2));
    }
}

/* the whole frame as text lines: "SRC>DST:" then the info field from a new line */
static uint16_t log_line(const uint8_t *f, uint16_t n, uint16_t line, char *o)
{
    char head[40];
    char src[12], dst[12];
    addr_text(f + 7, src);
    addr_text(f, dst);
    sprintf(head, "%s>%s:", src, dst);
    const uint16_t hl = (uint16_t)((strlen(head) + W_TXT - 1u) / W_TXT);
    uint16_t tl;
    const char *txt = info_field(f, n, &tl);
    const uint16_t lines = (uint16_t)(hl + (tl + W_TXT - 1u) / W_TXT);
    if (o) {
        o[0] = 0;
        if (line < hl) {
            strncpy(o, head + line * W_TXT, W_TXT);
            o[W_TXT] = 0;
        } else if (line < lines) {
            const uint16_t p = (uint16_t)((line - hl) * W_TXT);
            uint8_t k = 0;
            for (; k < W_TXT && p + k < tl; k++)
                o[k] = (txt[p + k] >= ' ' && txt[p + k] <= '~') ? txt[p + k] : '.';
            o[k] = 0;
        }
    }
    return lines;
}

static void draw_log_detail(void)
{
    char s[32];
    uint8_t f[LOG_FRAME]; uint16_t n; uint32_t utc;
    sprintf(s, "LOG %u/%u", (unsigned)(gPopIdx + 1), (unsigned)gLogCount);
    UI_PrintStringSmallBold(s, 0, 0, 0);
    if (!K10_APRS_LogGet(gPopIdx, f, &n, &utc))
        return;
    char call[12], dir;
    log_dir_call(f, call, &dir);
    k10_tm_t tm = {0};
    if (utc) {
        K10_Clock_Split(K10_Clock_ToLocal(utc), &tm);
        sprintf(s, "%02u-%02u", tm.month, tm.day);
        UI_PrintStringSmallNormal(s, 128 - 5 * FONT_SMALL_PITCH, 0, 0);
        uint8_t m = (uint8_t)sprintf(s, "%c %s", dir, call);
        while (m < 12) s[m++] = ' ';
        sprintf(s + m, "%02u:%02u:%02u", tm.hour, tm.min, tm.sec);
    } else {
        sprintf(s, "%c %s", dir, call);
    }
    UI_PrintStringSmallNormal(s, 0, 0, 1);
    const uint16_t lines = log_line(f, n, 0, NULL);
    for (uint8_t r = 0; r < 5; r++) {
        const uint16_t v = (uint16_t)((gPopPage - 1u) * 5u + r);   /* page 0 is the compass page */
        if (v >= lines) break;
        log_line(f, n, v, s);
        UI_PrintStringSmallNormal(s, 0, 0, (uint8_t)(2 + r));
    }
}

void K10_APRS_DrawPopup(void)
{
    UI_DisplayClear();
    if (gPop == 2) {
        UI_PrintString("Sending", 0, 127, 1, 8);
        UI_PrintString("APRS Data...", 0, 127, 3, 8);
    } else if (gPop == 6) {
        UI_PrintString("Beacon not sent", 0, 127, 1, 8);
        UI_PrintString(gPopWhy, 0, 127, 3, 8);
    } else if (gPop == 4) {
        draw_list();
    } else if (gPop == 5) {
        if (gPopPage == 0) {                /* from the list: stock detail first, then the text */
            gPopHis = true;
            draw_detail();
            gPopPage = 0;                   /* draw_detail clamps it to its own pages */
        } else {
            draw_log_detail();
        }
    } else {
        draw_detail();
    }
    ST7565_BlitFullScreen();
}

static bool gFromList;

static void pop_show(uint8_t state, uint16_t idx, bool his, uint8_t t500)
{
    if (state != 3 || idx != gPopIdx) gPopPage = 0;
    gPop = state;
    gPopIdx = idx;
    gPopHis = his;
    gPop500ms = t500;
    gUpdateDisplay = true;
}

/* main-screen key hook: true = consumed. K10 left = KEY_DOWN, right = KEY_UP. */
bool K10_APRS_PopupKey(KEY_Code_t key, bool pressed, bool held)
{
    if (gPop != 3 && gPop != 4 && gPop != 5 && gPop != 6)
        return false;
    if (!pressed || held)
        return true;
    if (gPop == 6) {                              /* "Beacon not sent": any key closes */
        pop_show(0, 0, false, 0);
        return key != KEY_PTT;
    }
    if (gPop == 4) {                              /* log list */
        if (key == KEY_UP && gPopIdx + 1u < gLogCount)  gPopIdx++;   /* right: older */
        else if (key == KEY_DOWN && gPopIdx > 0)        gPopIdx--;   /* left: newer */
        else if (key == KEY_MENU && gLogCount) { gPop = 5; gPopPage = 0; }
        else if (key == KEY_EXIT || key == KEY_PTT) { pop_show(0, 0, false, 0); return key != KEY_PTT; }
        gUpdateDisplay = true;
        return true;
    }
    if (gPop == 5) {                              /* log entry: 5 lines a screen */
        uint8_t f[LOG_FRAME]; uint16_t n; uint32_t utc;
        const uint16_t lines = K10_APRS_LogGet(gPopIdx, f, &n, &utc) ? log_line(f, n, 0, NULL) : 0;
        if (key == KEY_UP) {                      /* right: next screen, then the next entry */
            if (gPopPage * 5u < lines) gPopPage++;    /* page 0 = compass, 1.. = text */
            else if (gPopIdx + 1u < gLogCount) { gPopIdx++; gPopPage = 0; }
        } else if (key == KEY_DOWN) {             /* left: previous screen / entry */
            if (gPopPage) gPopPage--;
            else if (gPopIdx > 0) { gPopIdx--; gPopPage = 0; }
        } else if (key == KEY_MENU || key == KEY_EXIT) {
            gPop = 4;
        } else if (key == KEY_PTT) {
            pop_show(0, 0, false, 0);
            return false;
        }
        gUpdateDisplay = true;
        return true;
    }
    /* detail */
    gPop500ms = gFromList ? 0 : 60;               /* a key keeps it up (30 s) */
    if (key == KEY_UP) {                          /* right: next page */
        uint8_t f[LOG_FRAME]; uint16_t n; uint32_t utc; uint16_t tl;
        if (K10_APRS_LogGet(gPopIdx, f, &n, &utc)) {
            info_field(f, n, &tl);
            if (gPopPage + 1u < text_pages(tl)) gPopPage++;
        }
        gUpdateDisplay = true;
        return true;
    }
    if (key == KEY_DOWN) {                        /* left: previous page */
        if (gPopPage) gPopPage--;
        gUpdateDisplay = true;
        return true;
    }
    if (key == KEY_EXIT && gFromList) {           /* back to the list */
        gPop = 4;
        gUpdateDisplay = true;
        return true;
    }
    if (key == KEY_PTT) {
        gFromList = false;
        pop_show(0, 0, false, 0);
        return false;                             /* PTT closes it and still keys up */
    }
    gFromList = false;
    pop_show(0, 0, false, 0);
    return true;
}

/* INFO BOX (F+2 / beacon long press) */
void K10_APRS_ShowHistory(void)
{
    gFromList = false;
    pop_show(4, 0, true, 0);
}

void K10_APRS_PopupTick500ms(void)
{
    if ((gPop == 3 || gPop == 6) && gPop500ms && --gPop500ms == 0) {
        gFromList = false;
        pop_show(0, 0, false, 0);
    }
}

static void pop_show_rx(void)
{
    gFromList = false;
    gPopPage = 0;
    pop_show(3, 0, false, 12);           /* stock: 12 x 500 ms */
}

/* ------------------------------------------------------- comment editor
 * Multi-tap like a phone: a digit key cycles its letters at the cursor, a
 * different key (or right) moves on. Left / right move, * deletes, F (#)
 * toggles lower case, long digit = the digit, MENU saves, EXIT cancels. */
static const char *const kTap[10] = {
    " 0", ".,-/1!?", "ABC2", "DEF3", "GHI4", "JKL5", "MNO6", "PQRS7", "TUV8", "WXYZ9"
};
static char    gCe[K10_APRS_CMNT_LEN + 1];
static bool    gCeOn, gCeLower;
static uint8_t gCePos, gCeKey = 0xFF, gCeTap;

void K10_APRS_CmntEditStart(void)
{
    memset(gCe, 0, sizeof(gCe));
    strcpy(gCe, gK10Aprs.cmnt);
    gCePos = (uint8_t)strlen(gCe);
    if (gCePos >= K10_APRS_CMNT_LEN) gCePos = K10_APRS_CMNT_LEN - 1;
    gCeKey = 0xFF;
    gCeLower = false;
    gCeOn = true;
    gUpdateDisplay = true;
}

bool K10_APRS_CmntEditActive(void) { return gCeOn; }

void K10_APRS_CmntEditDraw(void)
{
    char s[22];
    UI_DisplayClear();
    UI_PrintString("COMMENT", 0, 127, 0, 8);
    sprintf(s, "%u/%u %s", (unsigned)strlen(gCe), (unsigned)K10_APRS_CMNT_LEN, gCeLower ? "abc" : "ABC");
    UI_PrintStringSmallNormal(s, 0, 127, 2);
    for (uint8_t row = 0; row < 3; row++) {          /* 3 lines of 18 chars, bold 7 px */
        char l[19];
        memset(l, 0, sizeof(l));
        for (uint8_t i = 0; i < 18; i++) {
            const uint8_t k = (uint8_t)(row * 18 + i);
            if (k >= K10_APRS_CMNT_LEN) break;
            l[i] = gCe[k] ? gCe[k] : (k <= gCePos ? ' ' : 0);
            if (!l[i]) break;
        }
        UI_PrintStringSmallBold(l, 1, 0, (uint8_t)(3 + row));
    }
    {   /* cursor bar under the character */
        const uint8_t row = (uint8_t)(3 + gCePos / 18), col = (uint8_t)(gCePos % 18);
        for (uint8_t x = 0; x < 6; x++)
            gFrameBuffer[row][1 + col * 7 + x] |= 0x80;
    }
    UI_PrintStringSmallNormal("MENU save EXIT quit", 0, 127, 6);
    ST7565_BlitFullScreen();
}

static void ce_trim(void)
{
    for (int8_t i = K10_APRS_CMNT_LEN - 1; i >= 0 && (gCe[i] == ' ' || gCe[i] == 0); i--)
        gCe[i] = 0;
}

bool K10_APRS_CmntEditKey(KEY_Code_t key, bool pressed, bool held)
{
    if (!gCeOn)
        return false;
    if (!pressed)
        return true;
    if (key <= KEY_9) {
        const uint8_t d = (uint8_t)(key - KEY_0);
        if (held) {                                   /* long press: the digit itself */
            gCe[gCePos] = (char)('0' + d);
            gCeKey = 0xFF;
        } else {
            if (d == gCeKey) {
                gCeTap++;
                if (!kTap[d][gCeTap]) gCeTap = 0;
            } else {
                if (gCeKey != 0xFF && gCePos < K10_APRS_CMNT_LEN - 1) gCePos++;
                gCeKey = d;
                gCeTap = 0;
            }
            char c = kTap[d][gCeTap];
            if (gCeLower && c >= 'A' && c <= 'Z') c = (char)(c + 32);
            gCe[gCePos] = c;
            for (uint8_t i = 0; i < gCePos; i++) if (!gCe[i]) gCe[i] = ' ';
        }
        return true;
    }
    if (held)
        return true;
    switch (key) {
    case KEY_UP:                                      /* right */
        if (gCePos < K10_APRS_CMNT_LEN - 1 && gCe[gCePos]) gCePos++;
        gCeKey = 0xFF;
        break;
    case KEY_DOWN:                                    /* left */
        if (gCePos) gCePos--;
        gCeKey = 0xFF;
        break;
    case KEY_STAR:                                    /* delete at the cursor */
        memmove(gCe + gCePos, gCe + gCePos + 1, K10_APRS_CMNT_LEN - gCePos);
        gCe[K10_APRS_CMNT_LEN] = 0;
        if (!gCe[gCePos] && gCePos) gCePos--;
        gCeKey = 0xFF;
        break;
    case KEY_F:
        gCeLower = !gCeLower;
        break;
    case KEY_MENU:
        ce_trim();
        memcpy(gK10Aprs.cmnt, gCe, sizeof(gK10Aprs.cmnt));   /* our copy: saved by the 500 ms tick */

        gCeOn = false;
        gBeepToPlay = BEEP_1KHZ_60MS_OPTIONAL;
        break;
    case KEY_EXIT:
        gCeOn = false;
        break;
    default:
        break;
    }
    return true;
}

/* ------------------------------------------- last station (single watch) */
static struct { bool ok, seeded; char call[12]; int32_t la, lo; } gLast;

static void last_take(const uint8_t *f, uint16_t n)
{
    int32_t la, lo; bool hp;
    K10_APRS_Decode(f, n, &la, &lo, &hp);
    if (!hp)
        return;                          /* messages / status: popup only */
    addr_text(f + 7, gLast.call);
    gLast.la = la; gLast.lo = lo;
    gLast.ok = true;
}

/* 1e-6 deg -> APRS "ddmm.mmN" / "dddmm.mmE" */
static char *aprs_deg(char *o, int32_t v, uint8_t dd, char pos, char neg)
{
    const char h = v < 0 ? neg : pos;
    uint32_t a = (uint32_t)(v < 0 ? -v : v);
    uint32_t d = a / 1000000u, mm = ((a % 1000000u) * 6u + 500u) / 1000u;   /* minutes x 100 */
    if (mm >= 6000u) { d++; mm -= 6000u; }
    return o + sprintf(o, dd == 2 ? "%02u%02u.%02u%c" : "%03u%02u.%02u%c",
                       (unsigned)d, (unsigned)(mm / 100u), (unsigned)(mm % 100u), h);
}

bool K10_APRS_LastPos(char *call, char *pos, char *dist)
{
    if (!gLast.seeded) {                 /* after power-on: newest logged frame with a position */
        gLast.seeded = true;
        uint8_t f[LOG_FRAME]; uint16_t n; uint32_t utc;
        for (uint16_t i = 0; i < gLogCount && i < 16u && !gLast.ok; i++)
            if (K10_APRS_LogGet(i, f, &n, &utc))
                last_take(f, n);
    }
    if (!gLast.ok)
        return false;
    strcpy(call, gLast.call);
    char *p = aprs_deg(pos, gLast.la, 2, 'N', 'S');
    *p++ = ' ';
    aprs_deg(p, gLast.lo, 3, 'E', 'W');
    dist[0] = 0;
    int32_t ola, olo;
    if (K10_GPS_Pos(&ola, &olo) || K10_GPS_ParseAprs(gK10Aprs.lat, gK10Aprs.lon, &ola, &olo)) {
        uint32_t m; uint16_t deg;
        dist_bear(ola, olo, gLast.la, gLast.lo, &m, &deg);
        const char *c = compass(deg);
        if (m < 1000u)          sprintf(dist, "%s%um", c, (unsigned)m);
        else if (m < 100000u)   sprintf(dist, "%s%u.%ukm", c, (unsigned)(m / 1000u), (unsigned)(m / 100u % 10u));
        else                    sprintf(dist, "%s%ukm", c, (unsigned)(m / 1000u));
    }
    return true;
}
