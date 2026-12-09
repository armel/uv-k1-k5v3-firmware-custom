/* Copyright 2026 — Apache-2.0
 * Leaf 0: the keys and the screen, between two runs of the sample loop. The
 * screen is the former apps' one: their four fixed rows, the decoder in the
 * title, the RS41 battery on the sensors' row.
 */
#include "sonde_app.h"
#include "sonde_assets.h"

#define BEEP_X 47u
#define SPK_X 59u
#define ATT_SETTLE 40

static char *put(char *o, const char *s){ while (*s) *o++ = *s++; return o; }
static unsigned subu(uint32_t *v, uint32_t d){ unsigned q = 0; while (*v >= d) { *v -= d; q++; } return q; }
/* The resident formatter (API level 3). One local stub keeps every call a
 * plain bl: the service lies past the ldr immediate range of the table. */
__attribute__((noinline))
static char *puti(char *o, int32_t v){ return g.A->append_i32(o, v); }
/* "48.8000N" from centi-arcseconds (360000 per degree), rounded to 0.0001 deg. */
static char *putPos(char *o, int32_t s, char pos, char neg)
{
    uint32_t a = (uint32_t)(s < 0 ? -s : s) + 18u;
    o = puti(o, subu(&a, 360000u)); *o++ = '.';
    for (unsigned k = 0; k < 4u; k++) { a *= 10u; *o++ = (char)('0' + subu(&a, 360000u)); }
    *o++ = s < 0 ? neg : pos;
    return o;
}
static char *putFreq(char *o, uint32_t f)
{
    uint16_t mhz = 0; f += 50u;
    while (f >= 100000u) { f -= 100000u; mhz++; }
    o = puti(o, mhz); *o++ = '.';
    *o++ = (char)('0' + subu(&f, 10000u));
    *o++ = (char)('0' + subu(&f, 1000u));
    *o++ = (char)('0' + subu(&f, 100u));
    return o;
}
/* Tenths: 12.3, -0.4. */
static char *put1(char *o, int32_t v10)
{
    if (v10 < 0) { *o++ = '-'; v10 = -v10; }
    o = puti(o, v10 / 10); *o++ = '.'; *o++ = (char)('0' + v10 % 10);
    return o;
}
/* Vertical speed: +5.2, -35.1; whole m/s from 100 m/s on (-105), so the ALT
 * row stays within its 18 columns at any altitude. */
static char *putVs(char *o, int32_t v)
{
    if (v >= 0) *o++ = '+';
    if (v > -1000 && v < 1000) return put1(o, v);
    return puti(o, (v + (v < 0 ? -5 : 5)) / 10);
}
static void tiny(char *buf, uint8_t x, uint8_t y, char *end)
{ *end = '\0'; g.A->print_tiny(buf, x, y, false, true); }
static void emit(char *buf, char *end, unsigned line)
{ *end = '\0'; g.A->print_normal(buf, 0, 0, line); }

static void draw(const char *s, int16_t rssi)
{
    char str[34]; char *o;
    const sonde_fix_t *in = &g.info;
    g.A->display_clear(); g.A->status_clear();
    g.A->draw_battery();
    /* "Sonde RS41", or "Auto M10" while the search tries or holds M10. */
    o = put(str, s + (g.cfg.mode == SONDE_AUTO ? T_AUTO : T_SONDE));
    o = put(o, s + T_TYPES + g.cfg.type * T_TYPES_STRIDE);
    *o = '\0';
    g.A->print_inverse(str, 2, 0, true, true, (uint8_t)(2u + (unsigned)(o - str) * 4u));
    if (g.cfg.beep) g.A->asset_read(BMP_SIGNAL, g.A->status_line + BEEP_X, ICON_W);
    if (g.fArm || g.cfg.spk)
        g.A->asset_read(g.fArm ? BMP_F : BMP_SPK, g.A->status_line + SPK_X, ICON_W);

    if (g.nOk) {
        /* Fixed rows: 1 the position (4 decimals, 11 m, keep "89.9999S
         * 179.9999W" within the 18 columns), 2 altitude and vertical speed,
         * 3 horizontal speed and heading, 4 the sonde's own sensors (RS41:
         * its battery). A missing field leaves its row blank. */
        if (in->flags & SF_POS) {
            o = putPos(str, in->latS, 'N', 'S'); *o++ = ' ';
            o = putPos(o, in->lonS, 'E', 'W');
        } else o = put(str, s + T_NOPOS);
        emit(str, o, 1);
        if (in->flags & SF_ALT) {
            o = put(str, s + T_ALT); o = puti(o, in->alt_m); o = put(o, s + T_M);
            if (in->flags & SF_VEL) {
                o = put(o, s + T_VS); o = putVs(o, in->vs_dm);
            }
            emit(str, o, 2);
        }
        if (in->flags & SF_VEL) {
            o = put(str, s + T_HS); o = puti(o, in->hs_ms);
            o = put(o, s + T_HDG);
            o = puti(o, in->hdg | (in->flags & SF_HDG256) * (256u / SF_HDG256));
            emit(str, o, 3);
        }
        o = str;
        if (in->flags & SF_TEMP) {
            o = put(o, s + T_TEMP); o = put1(o, in->temp_c10); o = put(o, s + T_C);
        }
        /* M20: 255 without a reading. */
        if ((in->flags & SF_RH) && in->rh <= 100u) {
            o = put(o, s + T_RH); o = puti(o, in->rh); *o++ = '%';
        }
        if (in->flags & SF_BAT) {
            o = put(o, s + T_BAT); o = put1(o, in->batt_dv); o = put(o, s + T_V);
        }
        if (o != str) emit(str, o, 4);
        g.A->print_bold(in->id, 0, 0, 0);
    }
    for (unsigned x = 0; x < 128u; x += 2u) g.A->fb[5][x] = 0x01u;   /* row 5 still blank */

    o = putFreq(str, g.vfoFreq + (uint32_t)(g.cfg.offSteps * STEP_10HZ));
    if (g.cfg.offSteps) {
        *o++ = ' '; if (g.cfg.offSteps > 0) *o++ = '+';
        o = puti(o, g.cfg.offSteps * 5); o = put(o, s + T_KHZ);
    }
    tiny(str, 0, 43, o);
    o = puti(str, rssi); o = put(o, s + T_DBM);
    tiny(str, (uint8_t)(128u - (unsigned)(o - str) * 4u), 43, o);
    o = put(str, s + T_FRAME); o = puti(o, g.nOk);
    tiny(str, 0, 49, o);
    /* Right-aligned: each label record starts with its x. */
    g.A->asset_read((uint16_t)(ATT_LBL + g.cfg.att * ATT_REC), str, ATT_REC);
    g.A->print_tiny(str + 1, (uint8_t)str[0], 49, false, true);
}

static void attCycle(bool reverse)
{
    if (reverse)
        g.cfg.att = g.cfg.att ? (uint8_t)(g.cfg.att - 1u) : (uint8_t)(ATT_COUNT - 1u);
    else if (++g.cfg.att >= ATT_COUNT)
        g.cfg.att = 0;
    applyAtt();
    g.A->delay_ms(ATT_SETTLE);
}

/* The next (reverse: previous) mode of M10, M20, MRZ, RS41, AUTO. A fixed
 * one brings its decoder; AUTO goes on from the decoder in use. */
static uint8_t modeCycle(bool reverse)
{
    uint8_t m = g.cfg.mode;
    if (reverse) m = m ? (uint8_t)(m - 1u) : (uint8_t)SONDE_AUTO;
    else if (++m > SONDE_AUTO) m = SONDE_M10;
    g.cfg.mode = m;
    if (m == SONDE_AUTO || m == g.cfg.type) return SONDE_UI_KEEP;
    g.cfg.type = m;
    g.track = g.locked = false;
    g.tFrame = g.A->cycles_48mhz();
    return SONDE_UI_TYPE;
}

/* One new key press. Once a position is decoded, MENU hands the frame to
 * GeoNav, which hands it back on EXIT; 7 hands QR Map its message (latitude,
 * longitude, then the ID as its label), and QR Map's EXIT starts Sonde
 * again. Not installed: nothing happens. */
static uint8_t handleKey(uint8_t key)
{
    if (key == APP_KEY_F) { g.fArm = !g.fArm; return SONDE_UI_KEEP; }
    const bool reverse = g.fArm;
    g.fArm = false;              /* any other key disarms F, MENU and 7 included */
    const sonde_fix_t *in = &g.info;
    if (key == APP_KEY_MENU || key == APP_KEY_7) {
        if (!(in->flags & SF_POS)) return SONDE_UI_KEEP;
        if (key == APP_KEY_MENU)
            return g.A->handoff(GEONAV_APP_NAME, in, APP_HANDOFF_MAX) ? SONDE_UI_EXIT : SONDE_UI_KEEP;
        int32_t m[2 + sizeof in->id / 4];        /* latitude, longitude, ID */
        m[0] = in->latS;
        m[1] = in->lonS;
        memcpy(m + 2, in->id, sizeof in->id);
        return g.A->handoff("QR Map", m, sizeof m) ? SONDE_UI_EXIT : SONDE_UI_KEEP;
    }
    uint8_t r = SONDE_UI_KEEP;
    switch (key) {
        case APP_KEY_1: g.cfg.spk = !g.cfg.spk; rxAudio(); break;
        case APP_KEY_2: {
            int32_t n = g.cfg.offSteps + (reverse ? -1 : 1);
            if (n >= -OFF_MAX && n <= OFF_MAX) { g.cfg.offSteps = n; tune(); }
            break; }
        case APP_KEY_3: attCycle(reverse); break;
        case APP_KEY_4: g.cfg.offSteps = 0; tune(); break;
        case APP_KEY_5: g.cfg.beep ^= 1u; break;
        case APP_KEY_0: r = modeCycle(reverse); break;
        case APP_KEY_UP:
        case APP_KEY_DOWN: r = modeCycle(g.A->nav_dir(key) < 0); break;   /* honours SetNav */
        default: return SONDE_UI_KEEP;
    }
    g.A->cfg_save(&g.cfg.magic, sizeof g.cfg);   /* each key: kept across a switch-off */
    return r;
}

uint8_t sonde_ui(uint8_t key)
{
    char s[UI_SIZE] __attribute__((aligned(4)));
    const uint8_t r = key == APP_KEY_INVALID ? SONDE_UI_KEEP : handleKey(key);
    if (r == SONDE_UI_EXIT) return r;
    /* After the key, as the former apps: an attenuation step shows at once. */
    const int16_t rssi = g.A->rssi_dbm();
    g.A->battery_sample();       /* yields the capture's ADC itself */
    g.A->asset_read(0, s, UI_SIZE);
    draw(s, rssi);
    return r;
}
