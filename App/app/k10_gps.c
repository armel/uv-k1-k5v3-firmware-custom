/* UV-K10 Pro built-in GNSS (CASIC AT6558-class module).
 *
 * Hardware (stock 8.02.16): module power = BK4829 GPIO6, NMEA on USART1
 * (PA9/PA10, shared with the K-port programming cable) at 115200; stock
 * switches USART1 back to 38400 when GPS is off (0x801a93c).
 *
 * This is a modal status page opened with the K10 beacon key on the main
 * screen: GPS powered and USART1 at 115200 while it is open, RMC/GGA parsed
 * from the USART1 RX DMA ring, EXIT (or the beacon key again) leaves and
 * restores 38400 so the K-port programming protocol works again.
 * Soft power-off still works here through the SysTick fallback (board.c). */

#include <string.h>
#include "app/k10_gps.h"
#include "driver/bk4819.h"
#include "driver/keyboard.h"
#include "driver/st7565.h"
#include "driver/system.h"
#include "driver/uart.h"
#include "driver/si4732.h"
#include "external/printf/printf.h"
#include "misc.h"
#include "settings.h"
#include "ui/helper.h"
#include "ui/ui.h"
#include "py32f071_ll_dma.h"

#define GPS_DMA_CHANNEL LL_DMA_CHANNEL_2   /* same channel as driver/uart.c */

typedef struct {
    char time[9];      /* hh:mm:ss */
    char date[9];      /* dd/mm/yy */
    char lat[13];      /* ddmm.mmmmm N */
    char lon[14];      /* dddmm.mmmmm E */
    char alt[9];       /* metres */
    char sats[3];
    char valid;        /* RMC status 'A' / 'V' */
    uint32_t sentences;
} gps_info_t;

static gps_info_t gGps;
static bool       gSi;   /* Si4732 fitted (detected when the page opens) */
static char       gLine[96];
static uint8_t    gLineLen;

static uint8_t hexval(char c)
{
    if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
    if (c >= 'A' && c <= 'F') return (uint8_t)(c - 'A' + 10);
    return 0xFF;
}

/* Copy NMEA field n (0 = talker+type) of the current line into dst. */
static void field(unsigned n, char *dst, unsigned size)
{
    const char *p = gLine;
    while (n && *p) { if (*p++ == ',') n--; }
    unsigned i = 0;
    while (*p && *p != ',' && *p != '*' && i + 1 < size) dst[i++] = *p++;
    dst[i] = 0;
}

/* "hhmmss..." -> "hh:mm:ss" (sep ':') or "ddmmyy" -> "dd/mm/yy" */
static void split3(char *dst, const char *f, char sep)
{
    dst[0] = f[0]; dst[1] = f[1]; dst[2] = sep;
    dst[3] = f[2]; dst[4] = f[3]; dst[5] = sep;
    dst[6] = f[4]; dst[7] = f[5]; dst[8] = 0;
}

static void parse_line(void)
{
    /* checksum: "$....*hh" */
    char *star = strchr(gLine, '*');
    if (gLine[0] != '$' || !star || hexval(star[1]) > 15 || hexval(star[2]) > 15)
        return;
    uint8_t sum = 0;
    for (const char *p = gLine + 1; p < star; p++) sum ^= (uint8_t)*p;
    if (sum != (uint8_t)(hexval(star[1]) << 4 | hexval(star[2])))
        return;

    const char *type = gLine + 3;   /* skip "$GN" / "$GP" / "$BD" */
    char f[16], h[3];

    if (memcmp(type, "RMC", 3) == 0) {
        field(1, f, sizeof(f));
        if (strlen(f) >= 6)
            split3(gGps.time, f, ':');
        field(2, f, sizeof(f));
        gGps.valid = f[0];
        field(3, f, 11); field(4, h, sizeof(h));
        if (f[0]) sprintf(gGps.lat, "%s %s", f, h);
        field(5, f, 12); field(6, h, sizeof(h));
        if (f[0]) sprintf(gGps.lon, "%s %s", f, h);
        field(9, f, sizeof(f));
        if (strlen(f) >= 6)
            split3(gGps.date, f, '/');
        gGps.sentences++;
    } else if (memcmp(type, "GGA", 3) == 0) {
        field(7, gGps.sats, sizeof(gGps.sats));
        field(9, gGps.alt, sizeof(gGps.alt));
        gGps.sentences++;
    }
}

static void feed(uint8_t c)
{
    if (c == '$') gLineLen = 0;
    if (c == '\r' || c == '\n') {
        if (gLineLen) {
            gLine[gLineLen] = 0;
            parse_line();
        }
        gLineLen = 0;
        return;
    }
    if (gLineLen < sizeof(gLine) - 1)
        gLine[gLineLen++] = (char)c;
}

static void draw(bool on)
{
    char s[24];
    UI_DisplayClear();
    (void)on;
    sprintf(s, "GPS %s  %s", gSetting_k10_gps ? "ON" : "PAGE",
            gGps.valid == 'A' ? "FIX" : (gGps.sentences ? "NO FIX" : "--"));
    UI_PrintStringSmallBold(s, 0, 0, 0);
    sprintf(s, "UTC %s %s", gGps.time[0] ? gGps.time : "--:--:--", gGps.date);
    UI_PrintStringSmallNormal(s, 0, 0, 1);
    sprintf(s, "LAT %s", gGps.lat[0] ? gGps.lat : "-");
    UI_PrintStringSmallNormal(s, 0, 0, 2);
    sprintf(s, "LON %s", gGps.lon[0] ? gGps.lon : "-");
    UI_PrintStringSmallNormal(s, 0, 0, 3);
    sprintf(s, "ALT %sm SAT %s", gGps.alt[0] ? gGps.alt : "-", gGps.sats[0] ? gGps.sats : "-");
    UI_PrintStringSmallNormal(s, 0, 0, 4);
    sprintf(s, "NMEA %u  SI4732 %s", (unsigned)gGps.sentences, gSi ? "YES" : "NO");
    UI_PrintStringSmallNormal(s, 0, 0, 5);
    UI_PrintStringSmallNormal(gSetting_k10_gps ? "* GPS OFF  EXIT" : "* GPS ON   EXIT", 0, 0, 6);
    ST7565_BlitFullScreen();
}

/* ---- background service: the "GPS" setting keeps the module on ---- */
static bool    gApplied;        /* hardware state currently applied */
static uint8_t gRd;             /* our read index in the USART1 RX DMA ring */

static void apply(bool on)
{
    if (on == gApplied)
        return;
    gApplied = on;
    K10_GpsPower(on);
    UART_SetBaudRate(on ? 115200 : 38400);   /* 38400 = K-port programming */
    gRd = (uint8_t)(sizeof(UART_DMA_Buffer) - LL_DMA_GetDataLength(DMA1, GPS_DMA_CHANNEL));
    if (on) {
        memset(&gGps, 0, sizeof(gGps));
        gLineLen = 0;
    }
}

static void drain(void)
{
    const uint8_t wr = (uint8_t)(sizeof(UART_DMA_Buffer) - LL_DMA_GetDataLength(DMA1, GPS_DMA_CHANNEL));
    while (gRd != wr)
        feed(UART_DMA_Buffer[gRd++]);
}

void K10_GPS_SetEnabled(bool on)
{
    gSetting_k10_gps = on;
    apply(on);
}

bool K10_GPS_HasFix(void)
{
    return gApplied && gGps.valid == 'A';
}

/* APRS position "ddmm.mmN" / "dddmm.mmE" from the last RMC (fix only) */
bool K10_GPS_AprsPos(char lat[9], char lon[10])
{
    if (!K10_GPS_HasFix() || strlen(gGps.lat) < 9 || strlen(gGps.lon) < 10)
        return false;
    /* gGps.lat = "ddmm.mmmm N", gGps.lon = "dddmm.mmmm E" */
    memcpy(lat, gGps.lat, 7);  lat[7] = gGps.lat[strlen(gGps.lat) - 1];  lat[8] = 0;
    memcpy(lon, gGps.lon, 8);  lon[8] = gGps.lon[strlen(gGps.lon) - 1];  lon[9] = 0;
    return lat[4] == '.' && lon[5] == '.';
}

/* own position in microdegrees (fix only) */
bool K10_GPS_Pos(int32_t *lat_ude, int32_t *lon_ude)
{
    char la[9], lo[10];
    if (!K10_GPS_AprsPos(la, lo))
        return false;
    return K10_GPS_ParseAprs(la, lo, lat_ude, lon_ude);
}

/* "ddmm.mmN" / "dddmm.mmE" -> microdegrees */
bool K10_GPS_ParseAprs(const char *la, const char *lo, int32_t *lat_ude, int32_t *lon_ude)
{
    if (la[4] != '.' || lo[5] != '.' || (la[7] != 'N' && la[7] != 'S') || (lo[8] != 'E' && lo[8] != 'W'))
        return false;
    #define D(c) ((c) - '0')
    int32_t a = (D(la[0]) * 10 + D(la[1])) * 1000000 + ((D(la[2]) * 1000 + D(la[3]) * 100 + D(la[5]) * 10 + D(la[6])) * 10000) / 60;
    int32_t b = (D(lo[0]) * 100 + D(lo[1]) * 10 + D(lo[2])) * 1000000 + ((D(lo[3]) * 1000 + D(lo[4]) * 100 + D(lo[6]) * 10 + D(lo[7])) * 10000) / 60;
    #undef D
    *lat_ude = la[7] == 'S' ? -a : a;
    *lon_ude = lo[8] == 'W' ? -b : b;
    return true;
}

/* UTC hh mm ss of the last RMC (fix only) */
bool K10_GPS_Utc(uint8_t hms[3])
{
    if (!K10_GPS_HasFix() || gGps.time[2] != ':')
        return false;
    hms[0] = (uint8_t)((gGps.time[0] - '0') * 10 + gGps.time[1] - '0');
    hms[1] = (uint8_t)((gGps.time[3] - '0') * 10 + gGps.time[4] - '0');
    hms[2] = (uint8_t)((gGps.time[6] - '0') * 10 + gGps.time[7] - '0');
    return true;
}

/* Unix seconds from the last RMC (fix, date and time) */
bool K10_GPS_Epoch(uint32_t *t)
{
    uint8_t hms[3];
    if (!K10_GPS_Utc(hms) || gGps.date[2] != '/' || gGps.date[5] != '/')
        return false;
    uint32_t d = (uint32_t)((gGps.date[0] - '0') * 10 + gGps.date[1] - '0');
    uint32_t m = (uint32_t)((gGps.date[3] - '0') * 10 + gGps.date[4] - '0');
    int32_t  y = 2000 + (gGps.date[6] - '0') * 10 + gGps.date[7] - '0';
    if (m < 1 || m > 12 || d < 1 || d > 31 || y < 2024)
        return false;
    y -= m <= 2;
    const uint32_t yoe = (uint32_t)(y - 2000);            /* era 5 starts in 2000 */
    const uint32_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const uint32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const uint32_t days = 5u * 146097u + doe - 719468u;
    *t = days * 86400u + hms[0] * 3600u + hms[1] * 60u + hms[2];
    return true;
}

void K10_GPS_Service10ms(void)
{
#ifdef ENABLE_FEAT_F4HWN_SLEEP
    apply(gSetting_k10_gps && !gWakeUp);      /* follows the menu / side-key setting, off in deep sleep */
#else
    apply(gSetting_k10_gps);      /* follows the menu / side-key setting */
#endif
    if (gApplied)
        drain();
    {   /* status-bar "G" icon: redraw when the setting or the fix changes */
        static uint8_t shown = 0xFF;
        const uint8_t now = (uint8_t)(gSetting_k10_gps | (K10_GPS_HasFix() << 1));
        if (now != shown) { shown = now; gUpdateStatus = true; }
    }
}

/* Status page. With the GPS setting off the module is powered only while the
 * page is open; '*' toggles the setting itself (saved). */
void K10_GPS_Page(void)
{
    KEY_Code_t last = KEYBOARD_Poll();       /* the key that opened us is still down */
    bool beacon_was = true, armed = false;   /* opened by a beacon-key press */
    uint8_t tick = 0;

    gSi = SI4732_Detect();
    apply(true);
    draw(true);

    for (;;) {
        drain();
        SYSTEM_DelayMs(10);

        /* keys act on release */
        const KEY_Code_t key = KEYBOARD_Poll();
        const bool beacon = KEYBOARD_K10BeaconDown();
        if (key != last) {
            if (key == KEY_INVALID) {
                if (last == KEY_EXIT)
                    break;
                if (last == KEY_STAR) {
                    gSetting_k10_gps = !gSetting_k10_gps;
                    SETTINGS_SaveSettings();
                    draw(true);
                }
            }
            last = key;
        }
        if (beacon_was && !beacon) {   /* beacon key released: the first one is the opening press */
            if (armed)
                break;
            armed = true;
        }
        beacon_was = beacon;

        if (++tick >= 50) {          /* redraw twice a second */
            tick = 0;
            draw(true);
        }
    }

    apply(gSetting_k10_gps);         /* back to the saved setting */
}

/* ------------------------------------------------ position for the apps */
static bool    gPhoneValid;
static int32_t gPhoneLat, gPhoneLon;     /* microdegrees */

static int32_t ddmm_to_ude(uint32_t v)   /* ddmm.mmmm x 10000 -> microdegrees */
{
    return (int32_t)((v / 1000000u) * 1000000u + (v % 1000000u) * 10u / 6u);
}

void K10_GPS_SetPhonePos(uint32_t lat, char ns, uint32_t lon, char ew)
{
    if (lat > 90000000u || lon > 180000000u)
        return;
    gPhoneLat = ddmm_to_ude(lat);
    gPhoneLon = ddmm_to_ude(lon);
    if (ns == 'S') gPhoneLat = -gPhoneLat;
    if (ew == 'W') gPhoneLon = -gPhoneLon;
    gPhoneValid = true;
}

bool K10_GPS_AppPos(int32_t *lat_cas, int32_t *lon_cas)
{
    int32_t la, lo;
    if (!K10_GPS_Pos(&la, &lo)) {
        if (!gPhoneValid)
            return false;
        la = gPhoneLat;
        lo = gPhoneLon;
    }
    *lat_cas = la / 25 * 9 + (la % 25) * 9 / 25;   /* x 0.36 without overflow */
    *lon_cas = lo / 25 * 9 + (lo % 25) * 9 / 25;
    return true;
}
