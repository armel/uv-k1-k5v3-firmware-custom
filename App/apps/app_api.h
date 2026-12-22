/* Copyright 2026 Armel F4HWN
 * https://github.com/armel
 * Copyright 2026 Johan Denoyer (F4WAT) - https://github.com/jdenoy
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 *     Unless required by applicable law or agreed to in writing, software
 *     distributed under the License is distributed on an "AS IS" BASIS,
 *     WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *     See the License for the specific language governing permissions and
 *     limitations under the License.
 */

/*
 * Overlay-app ABI (POC).
 *
 * A leaf, modal "overlay app" is a self-contained code blob stored in the
 * external SPI flash and copied into the 4 KiB overlay RAM (the PY25Q16 sector
 * cache) to run, then discarded. It is linked with NOCROSSREFS and must not
 * reference resident firmware symbols: every service it needs is reached through
 * this table, which the loader fills and passes to the entry point.
 *
 *   void app_main(const app_api_t *api);   // entry, at blob offset 0
 *
 * Both the firmware loader and the app include THIS header.  Within one ABI
 * major, app_api_t is append-only: existing fields may never move, disappear or
 * change signature.  Append a service and bump APP_API_LEVEL; only apps using
 * that service need the new level.  A breaking layout change bumps
 * APP_ABI_MAJOR and resets APP_API_LEVEL to 1.
 */

#ifndef APPS_APP_API_H
#define APPS_APP_API_H

#include <stddef.h>   /* offsetof */
#include <stdint.h>
#include <stdbool.h>

/* API levels within ABI major 1, one per published release (what a release
 * ships is frozen; services added before the next release join its level):
 *   1  v6.0.0 baseline: every service up to and including beam_draw
 *   2  ticks_ms, rand32, asset_read (+ app_header_t asset_size / asset_crc),
 *      idivmod, uidivmod (the resident division helpers), Labs system info,
 *      current and minimum-since-boot free stack/RAM margin
 *   3  append_i32 / append_u32 (resident decimal formatters), af_capture_open /
 *      sample / close (RX audio on PA4), cycles_48mhz, draw_frequency,
 *      handoff / handoff_read, tx_prepare; the Labs system information slots
 *      become part of the layout in every build, so level 3 services have one
 *      offset; serial_read / serial_write / serial_ctl (USB-C and K-plug
 *      serial ports; APP_CAP_SERIAL); blit_page, lcd_feed,
 *      viewer_update (the LCD without the K5Viewer side effect), vfo_stage
 *      (deferred update of the current VFO)
 *   4  mr: memory-channel query, scan-list name and deferred selection;
 *      tx_power (the PA setting of the app's own transmissions);
 *      gps_position: fresh onboard UV-K10 Pro GNSS position, with a connected
 *      K5Viewer host as fallback
 *   5  leaf_load: paged apps (APP_FLAG_PAGED), whose code is a resident root
 *      plus leaves copied on demand into a window of the overlay, the code
 *      area taking as many 4 KiB sectors of the app pool as it needs;
 *      mr: complete stored-channel settings through APP_MR_READ_FULL;
 *      radio_ctl: model-specific radio
 *      operations, Spectrum's RX state, settled raw-RSSI sample and the raw
 *      NMEA sentences and the local time settings of the UV-K10 Pro GNSS
 *      (GPS Info) included;
 *      rec_log: a record log in log sectors of the app's own (APP_FLAG_LOG),
 *      written while the app runs (the sector cache is not used); aprs_ctl:
 *      the resident APRS RX demodulator and its log of the frames received,
 *      in the background or while the app runs (APRS RX); sys_debug: the RAM
 *      layout, and the stack depth of the last apps in a debug build. The
 *      APRS service also offers one-shot beacon/ACK jobs to a silent provider;
 *      aprs_ctl reports the identifier of an ACK addressed to this station
 *      when it is the newest received frame; my_call_set stages the MyCall
 *      station callsign that my_call (the former boot_callsign) reads;
 *      rflog_ctl walks and clears the resident RX/TX log; flash_ctl provides
 *      raw external-Flash operations for trusted service apps. */
#define APP_ABI_MAJOR  1u
#define APP_API_LEVEL  5u

/* App name length in app_header_t, the name handoff() takes (API level 3). */
#define APP_NAME_LEN    16

/* Largest message handoff() carries from one app to the next (API level 3):
 * raw bytes, not NUL-terminated.  32 covers a position, a symbol and a short
 * ID.  It can be raised in a later release (one byte of resident RAM, i.e. of
 * stack margin, per byte; len stays uint8_t, 255 at most); an older firmware
 * then clamps, so receivers must check the length handoff_read() returns.  It
 * must never be lowered. */
#define APP_HANDOFF_MAX 32u

/* Minimum API level of an app that ships read-only assets (pack_app.py). */
#define APP_API_ASSETS 2u
/* Minimum API level for the memory-channel service. */
#define APP_API_MEMORY 4u
/* Minimum API level for APP_MR_READ_FULL. */
#define APP_API_MEMORY_FULL 5u
/* Minimum API level for the live GPS service. */
#define APP_API_GPS    4u
/* Minimum API level of a paged app (leaf_load, APP_FLAG_PAGED). */
#define APP_API_LEAVES 5u
/* Minimum API level for the model-specific radio operations (radio_ctl). */
#define APP_API_RADIO  5u
/* API level of the record log (rec_log). An app that keeps working without
 * it checks api_level at run time and keeps its own minimum. */
#define APP_API_LOG    5u
/* API level of the resident APRS service (aprs_ctl). */
#define APP_API_APRS   5u
/* API level of APP_APRS_ACK_ID. */
#define APP_API_APRS_ACK 5u
/* API level of the resident RX/TX log (rflog_ctl). */
#define APP_API_RFLOG  5u
/* API level of raw external-Flash service and its layout query. */
#define APP_API_FLASH        5u
#define APP_API_FLASH_LAYOUT 5u

/* Raw external-Flash operations. Addresses are physical and bypass the
 * overlay sector cache. INFO reports the model's capacity, active settings
 * bank and one writable transaction sector. The resident firmware protects
 * calibration and every physical page occupied by the running app. */
enum {
    APP_FLASH_INFO    = 0,
    APP_FLASH_READ    = 1,
    APP_FLASH_ERASE   = 2,
    APP_FLASH_PROGRAM = 3,
    /* Operation 4 belonged to an unreleased prototype and stays vacant. */
    APP_FLASH_DISARM_RESUME = 5,
    APP_FLASH_SECTOR_FLAGS  = 6,
    APP_FLASH_RESTART       = 7,
};
#define APP_FLASH_OK                 0
#define APP_FLASH_SECTOR_APP         (1u << 0)
#define APP_FLASH_SECTOR_PRESERVE    (1u << 1)
#define APP_FLASH_SECTOR_UI_ASSET    (1u << 2)
/* The sector also holds a few bytes that belong to this radio (UV-K10 Pro:
 * the BatCal record of each config bank; none on the UV-K1): a clone compares
 * and sends them as 0xFF and the receiver keeps its own. Their offset in the
 * sector is in bits 8..19 of the flags, their count (1..APP_FLASH_KEEP_MAX)
 * in bits 20..23. The result stays positive, never APP_FLASH_ERROR. */
#define APP_FLASH_SECTOR_KEEP        (1u << 3)
#define APP_FLASH_KEEP(offset, size) \
    (((uint32_t)(offset) << 8) | ((uint32_t)(size) << 20))
#define APP_FLASH_KEEP_OFFSET(flags) \
    ((uint16_t)(((uint32_t)(flags) >> 8) & 0x0FFFu))
#define APP_FLASH_KEEP_SIZE(flags) \
    ((uint8_t)(((uint32_t)(flags) >> 20) & 0x0Fu))
#define APP_FLASH_KEEP_MAX           15u
#define APP_FLASH_ERROR             (-1)
#define APP_FLASH_MAX_SIZE    0x00400000u
#define APP_FLASH_SECTOR_SIZE 0x00001000u
#define APP_FLASH_CHUNK_MAX   256u
typedef struct {
    uint32_t size;
    uint32_t bank_base;
    uint32_t scratch_base;
    uint16_t sector_size;
    uint16_t chunk_max;
} app_flash_info_t;
_Static_assert(sizeof(app_flash_info_t) == 16u,
               "app Flash geometry layout changed");

/* KEY codes mirrored from driver/keyboard.h (enum KEY_Code_e). Kept in sync by
 * value so the app stays independent of the firmware headers. */
enum {
    APP_KEY_0       = 0,
    APP_KEY_1       = 1,
    APP_KEY_2       = 2,
    APP_KEY_3       = 3,
    APP_KEY_4       = 4,
    APP_KEY_5       = 5,
    APP_KEY_6       = 6,
    APP_KEY_7       = 7,
    APP_KEY_8       = 8,
    APP_KEY_9       = 9,
    APP_KEY_MENU    = 10,
    APP_KEY_UP      = 11,
    APP_KEY_DOWN    = 12,
    APP_KEY_EXIT    = 13,
    APP_KEY_STAR    = 14,
    APP_KEY_F       = 15,
    APP_KEY_PTT     = 16,
    APP_KEY_SIDE2   = 17,
    APP_KEY_SIDE1   = 18,
    APP_KEY_INVALID = 19,
    /* UV-K10 Pro only (after KEY_INVALID, never sent by a UV-K1/K5): */
    APP_KEY_K10_AB    = 20,  /* VFO A/B                                  */
    APP_KEY_K10_VM    = 21,  /* VFO/MEM                                  */
    APP_KEY_K10_BAND  = 22,  /* BAND                                     */
    APP_KEY_K10_SIDE3 = 23,  /* blue side key                            */
    APP_KEY_SAVER   = 0xFD, /* virtual: saver active, skip this app frame       */
    APP_KEY_WAKE    = 0xFE, /* virtual: saver dismissed, redraw without action */
};

/* The framebuffer is the resident gFrameBuffer[FRAME_LINES][128]; the app draws
 * into it and calls a blit_* to push it to the LCD. */
typedef uint8_t (*app_fb_t)[128];

/* Signed centi-arcseconds: 360000 units per degree. */
typedef struct {
    int32_t lat_cas;
    int32_t lon_cas;
} app_gps_position_t;

_Static_assert(sizeof(app_gps_position_t) == 8u,
               "app GPS position layout must stay stable");

/* Model/build-dependent radio information used by API level 5 applications.
 * Frequencies are in the firmware's 10 Hz units. */
typedef struct {
    uint32_t scan_start;       /* active scan-range lower bound, 0 if none */
    uint32_t scan_stop;        /* active scan-range upper bound, 0 if none */
    uint32_t f_min;            /* first frequency-band lower bound         */
    uint32_t f_max;            /* last frequency-band upper bound          */
    int8_t   dbm_corr;         /* selected RX VFO's RSSI correction, dB    */
    uint8_t  modulation;       /* selected VFO modulation                  */
    uint8_t  modulation_count; /* exclusive upper bound                    */
    uint8_t  backlight_time;   /* resident BLTime setting                  */
} app_radio_info_t;

_Static_assert(sizeof(app_radio_info_t) == 20u,
               "app radio information layout must stay stable");

/* radio_ctl operations (API level 5, APP_API_RADIO). A successful operation
 * returns 0; unsupported operations or invalid arguments return
 * APP_RADIO_ERROR. */
enum {
    APP_RADIO_INFO       = 0, /* out: app_radio_info_t *                  */
    APP_RADIO_RX_PATH    = 1, /* arg: frequency, selects cached LNA path  */
    APP_RADIO_MODULATION = 2, /* arg: modulation index                    */
    APP_RADIO_AGC        = 3, /* arg bits: LISTEN_AM, DISABLE              */
    APP_RADIO_FILTER     = 4, /* arg bits: bandwidth, WEAK                 */
    APP_RADIO_BRIGHTNESS = 5, /* arg: 0 resident minimum, nonzero maximum  */
    APP_RADIO_SPECTRUM_RX = 6, /* arg: APP_RADIO_SPECTRUM_* packed state   */
    APP_RADIO_RSSI_SAMPLE = 7, /* out: uint16_t *, settled raw RSSI        */
    APP_RADIO_GNSS_LINE  = 8, /* arg: APP_RADIO_GNSS_SKY, out: char[]     */
    APP_RADIO_GNSS_TZ    = 9, /* out: app_gnss_tz_t *                     */
};
/* APP_RADIO_GNSS_LINE (UV-K10 Pro GNSS): drains the receiver and copies the
 * next NMEA sentence with a valid checksum into out (APP_GNSS_LINE_MAX bytes),
 * without its '$', NUL-terminated ("GPGSV,3,1,10,...*7D"). Returns the
 * sentence length, 0 when none is waiting, APP_RADIO_ERROR when the GNSS is
 * off, absent or not in this build. Call it until it returns 0: the receiver
 * ring holds about half a second. APP_RADIO_GNSS_SKY in arg adds GSA and GSV
 * to the module's GGA + RMC output; arg 0 with out NULL restores the filter
 * (the loader also restores it after the app). */
#define APP_RADIO_GNSS_SKY      0x01u
#define APP_GNSS_LINE_MAX       84u
/* APP_RADIO_GNSS_TZ (UV-K10 Pro): the GPS menu's local time settings, for an
 * app that shows the GNSS UTC time as local time. zone_min is the UTC offset
 * of the GpsTZ menu in minutes (-720..+840), dst 1 when GpsDST adds one hour.
 * APP_RADIO_ERROR without the GNSS in the build, or from a firmware older
 * than the operation: the app then shows UTC. */
typedef struct {
    int16_t zone_min;
    uint8_t dst;
    uint8_t reserved;
} app_gnss_tz_t;

_Static_assert(sizeof(app_gnss_tz_t) == 4u, "app_gnss_tz_t layout must stay stable");
#define APP_RADIO_AGC_LISTEN_AM 0x01u
#define APP_RADIO_AGC_DISABLE   0x02u
#define APP_RADIO_FILTER_BW_MASK 0xFFu
#define APP_RADIO_FILTER_WEAK   0x100u
#define APP_RADIO_SPECTRUM_ON          0x00000001u
#define APP_RADIO_SPECTRUM_AGC_DISABLE 0x00000002u
#define APP_RADIO_SPECTRUM_STEP_SHIFT  8u
#define APP_RADIO_SPECTRUM_BW_SHIFT    16u
#define APP_RADIO_ERROR         (-1)

/* Broadcast FM shared state (mirrors gEeprom.FM_*), read/written via fm_state. */
#define APP_FM_CH_MAX 48
typedef struct {
    uint16_t freq_playing;   /* current tuned frequency (0.1 MHz) */
    uint16_t sel_freq;       /* last VFO frequency                */
    uint8_t  band;           /* 0..3                              */
    uint8_t  is_mr;          /* memory mode                       */
    uint8_t  sel_ch;         /* selected memory channel 0..47     */
} app_fm_state_t;

/* Pointer-free BEAM channel description.  The resident bridge translates this
 * stable ABI type to/from feature-dependent VFO_Info_t. */
typedef struct {
    uint32_t rx_frequency;
    uint32_t tx_offset_frequency;
    uint8_t  rx_code;
    uint8_t  tx_code;
    uint8_t  rx_codetype;
    uint8_t  tx_codetype;
    uint8_t  modulation;
    uint8_t  tx_offset_direction;
    uint8_t  tx_lock;
    uint8_t  busy_channel_lock;
    uint8_t  output_power;
    uint8_t  channel_bandwidth;
    uint8_t  frequency_reverse;
    uint8_t  dtmf_ptt_id_mode;
    uint8_t  dtmf_decoding_enable;
    uint8_t  step_setting;
    uint8_t  scrambling_type;
    uint8_t  band;
    uint8_t  scanlist;
    uint8_t  compander;
    char     name[16]; /* fixed-width wire field; NUL termination is not required */
} app_beam_channel_t;

/* Minimal memory-channel view used by the API level 4 service. */
typedef struct {
    uint32_t rx_frequency; /* 10 Hz units */
    char     name[11];     /* at most 10 characters plus NUL */
} app_mr_channel_t;

_Static_assert(offsetof(app_mr_channel_t, name) == 4u &&
               sizeof(app_mr_channel_t) == 16u,
               "memory-channel ABI layout changed");

/* Memory-channel service operations and results (API levels 4 and 5). */
enum {
    APP_MR_READ       = 0, /* index: memory; out: app_mr_channel_t * or NULL         */
    APP_MR_LIST_NAME  = 1, /* index: 1..APP_MR_LISTS; out: char[5] or NULL           */
    APP_MR_STAGE      = 2, /* index: memory; out ignored                              */
    APP_MR_READ_FULL  = 3, /* API 5; index: memory; out: app_beam_channel_t * or NULL */
};
#define APP_MR_LISTS 24u
#define APP_MR_COUNT 1024u
#define APP_MR_EVERY (APP_MR_LISTS + 1u)
#define APP_MR_INVALID (-1)

/* Record log operations and results (API level 5, rec_log below). */
enum {
    APP_LOG_OPEN  = 0, /* arg: record bytes, | APP_LOG_LEN_AT(offset) for
                          records of their own length; rec: the app's
                          app_log_queue_t, or NULL                             */
    APP_LOG_COUNT = 1, /* records held: the queue's, then the log's           */
    APP_LOG_READ  = 2, /* arg: 0 = newest .. count - 1; rec receives it        */
    APP_LOG_FLUSH = 3, /* the queue to the log, oldest first                   */
    APP_LOG_CLEAR = 4, /* empty the queue, erase the log                       */
};
#define APP_LOG_REC_MAX     252u     /* largest record, bytes: a multiple of 4
                                        that a start word's low byte holds     */
/* OPEN: byte `off` of a record counts the bytes that follow it; the log keeps
 * the record up to there and those bytes (rounded up to 4, within the
 * record), so that a short record takes little flash. */
#define APP_LOG_LEN_AT(off) (((uint32_t)(off) + 1u) << 16)
#define APP_LOG_THIS_BOOT   0x100    /* READ: added when the record was
                                        written since this power-on, so that
                                        ticks_ms values in it still hold       */
#define APP_LOG_NO_AREA     (-1)     /* OPEN: no free sector for a log (the
                                        queue still works)                     */
#define APP_LOG_BAD_ARG     (-2)     /* size out of range, READ past the oldest */
#define APP_LOG_LOST        (-3)     /* READ: that record was never completed   */

/* The records an app keeps in its own RAM, newest first, that the record log
 * shows before its own and that FLUSH moves to it (API level 5). The app owns
 * both: it adds records (and may change them) as it likes; FLUSH appends
 * rec[*count - 1], then decrements *count, and so on. Both must stay valid
 * until app_main() returns. */
typedef struct {
    void *const *rec;     /* rec[0] the newest; each points to a record      */
    uint8_t     *count;   /* records in the queue                            */
} app_log_queue_t;

/* Resident APRS RX operations (API level 5, aprs_ctl below). */
enum {
    APP_APRS_POLL  = 0, /* runs the demodulator, starting RX first if needed;
                           arg is an APP_APRS_POLL_* flag set;
                           returns the frames logged since power-on            */
    APP_APRS_BUSY  = 1, /* 1 while a slicer is inside a preamble or a frame    */
    APP_APRS_COUNT = 2, /* frames held in the log                             */
    APP_APRS_READ  = 3, /* arg: 0 = newest .. count - 1; out: app_aprs_frame_t */
    APP_APRS_CLEAR = 4, /* erases the log (two sector erases)                 */
    /* APRS silent worker. JOB returns sizeof(app_aprs_tx_job_t) only
     * during a resident-requested one-shot launch, otherwise APP_APRS_ERROR.
     * GUARD is rechecked immediately before keying. DONE arg is 1 on-air, 0
     * refused/invalid; the resident retains or completes the pending request. */
    APP_APRS_TX_JOB   = 5,
    APP_APRS_TX_GUARD = 6,
    APP_APRS_TX_DONE  = 7,
    /* Stop the app-started resident decoder before a direct app TX.  POLL
     * with RESET_RX starts it cleanly again after the radio settles. */
    APP_APRS_RX_STOP  = 8,
    /* Identifier 1..99 only when the newest logged frame is an ACK addressed
     * to this station, 0 otherwise.  arg and out are unused (API level 5). */
    APP_APRS_ACK_ID   = 9,
    /* The automatic ACK waiting to be sent, for the open app to send at once:
     * out is an app_aprs_tx_job_t, returns its size.  APP_APRS_ERROR while
     * there is none, transmission is refused or the channel is not clear yet
     * (ask again at every pass), and on a firmware without this operation.
     * A taken ACK is no longer pending: there is no TX_DONE to give. */
    APP_APRS_TAKE_ACK = 10,
};
#define APP_APRS_POLL_RESET_RX       0x01u
#define APP_APRS_POLL_PRESERVE_UNREAD 0x02u
#define APP_APRS_ERROR      (-1)
#define APP_APRS_FRAME_MAX  330u   /* 10 addresses + control + PID + 256 info + FCS */

/* One frame of the log, as AX.25 sent it (the FCS included). */
typedef struct {
    uint16_t len;      /* bytes in buf; 0 when READ fails                     */
    int16_t  rssi;     /* dBm at the end of the frame                         */
    uint8_t  buf[APP_APRS_FRAME_MAX];
} app_aprs_frame_t;
_Static_assert(sizeof(app_aprs_frame_t) == 334u,
               "app APRS frame layout must stay stable");

enum {
    APP_APRS_TX_JOB_BEACON = 1,
    APP_APRS_TX_JOB_ACK    = 2,
};
typedef struct {
    uint8_t kind;          /* APP_APRS_TX_JOB_*                                */
    uint8_t id_len;        /* ACK only: 1..5                                   */
    uint8_t source[7];     /* ACK only: encoded AX.25 source address           */
    uint8_t id[5];         /* ACK only: message id, without '{'                */
} app_aprs_tx_job_t;
_Static_assert(sizeof(app_aprs_tx_job_t) == 14u,
               "silent APRS job layout changed");

/* Resident RX/TX log operations (API level 5, rflog_ctl below).
 *
 * The log is a ring of entries, each at a slot (0..APP_RFLOG_SLOTS - 1). An
 * app walks it slot by slot: OLDER from APP_RFLOG_HEAD gives the newest
 * entry, OLDER from a slot the next older one, NEWER the next newer one, up
 * to the newest. Both return the slot of the entry and fill out, or
 * APP_RFLOG_END. OLDER stops past the 512 newest RX/TX rows, as K5Viewer
 * does. Session markers (APP_RFLOG_SESSION) separate power-ons and RfLog
 * switch-ons: they carry no traffic, and their number is APP_RFLOG_NO_NUMBER.
 * Slots stay valid while the app runs (nothing is logged meanwhile), until
 * CLEAR, which erases the whole log (eight sector erases, up to a second or
 * two) and returns 0. STATE returns APP_RFLOG_STATE_* bits; arg and out are
 * unused for STATE and CLEAR. */
enum {
    APP_RFLOG_STATE = 0,
    APP_RFLOG_OLDER = 1,  /* arg: a slot or APP_RFLOG_HEAD; out: app_rflog_entry_t */
    APP_RFLOG_NEWER = 2,  /* arg: a slot;                   out: app_rflog_entry_t */
    APP_RFLOG_CLEAR = 3,
};
#define APP_RFLOG_HEAD          0xFFFFu
#define APP_RFLOG_END           (-1)
#define APP_RFLOG_SLOTS         1024u
#define APP_RFLOG_STATE_ON      0x01u  /* RfLog on: RX and TX are logged     */
#define APP_RFLOG_STATE_TRAFFIC 0x02u  /* at least one RX/TX row is held     */
#define APP_RFLOG_TX            0x01u  /* entry flags                        */
#define APP_RFLOG_MONITOR       0x04u  /* RX opened by MONITOR               */
#define APP_RFLOG_SESSION       0x08u  /* session marker                     */
#define APP_RFLOG_NO_CHANNEL    0xFFFFu
#define APP_RFLOG_NO_NUMBER     0xFFFFu
#define APP_RFLOG_BATT_UNKNOWN  0xFFu
#define APP_RFLOG_NAME_LEN      10u

/* One entry of the log. */
typedef struct {
    uint32_t frequency;   /* 10 Hz units (TX frequency for a TX row)          */
    uint16_t duration_s;  /* 1.. seconds                                      */
    uint16_t channel;     /* memory channel 0.., APP_RFLOG_NO_CHANNEL for VFO */
    uint8_t  flags;       /* APP_RFLOG_TX, _MONITOR, _SESSION                 */
    uint8_t  meter;       /* RX: S-meter peak, 0..9 then S9+(meter - 9) dB;
                             TX: power 0 (USER) .. 7 (HIGH)                    */
    uint8_t  batt;        /* lowest battery voltage, centivolts above 6.00 V,
                             APP_RFLOG_BATT_UNKNOWN                            */
    uint8_t  reserved;
    uint16_t number;      /* 0 for the newest RX/TX row, 1 for the one before  */
    char     name[APP_RFLOG_NAME_LEN + 1u]; /* channel name, "" when none      */
} app_rflog_entry_t;
_Static_assert(sizeof(app_rflog_entry_t) == 28u,
               "app RF log entry layout must stay stable");

/* RAM layout and stack probe (API level 5, sys_debug below).
 *
 * The static RAM ends with the APRS RX buffers, right below the stack:
 *   ram_start .. static_end   .data and .bss: the stack must never reach it
 *   static_end .. shared_end  the APRS RX buffers: the stack of an app may
 *                             take them while RX is off
 *   shared_end .. stack_top   free; the stack grows down from stack_top
 * So the stack of an app that leaves APRS RX off may go down to static_end,
 * and to shared_end only while RX runs (APRS RX).
 *
 * A firmware built with ENABLE_STACK_PROBE (debug builds) measures every app:
 * the loader fills the RAM below the stack with a pattern before app_main and
 * finds the lowest word changed when it returns: the app, the services it
 * called and the interrupts that came in between. It is a lower bound: stack
 * reserved but never written (a buffer partly filled) still looks free. */
#define APP_DEBUG_VERSION 1u
#define APP_PROBE_RECS    8u        /* launches kept, a power of two */

#define APP_PROBE_VALID   0x01u     /* the record holds a launch                  */
#define APP_PROBE_RX      0x02u     /* APRS RX ran: the limit is shared_end       */
#define APP_PROBE_LIMIT   0x04u     /* the stack reached its limit (margin 0) and
                                       may have gone past it                      */

typedef struct {
    uint8_t  slot;     /* the app's slot                                      */
    uint8_t  flags;    /* APP_PROBE_*                                         */
    uint16_t launch;   /* stack in use when app_main was called, bytes        */
    uint16_t depth;    /* deepest stack below that point, bytes               */
    uint16_t margin;   /* bytes the stack left above its limit                */
} app_probe_rec_t;

typedef struct {
    uint16_t seq;      /* launches measured since power-on; the newest record
                          is last[(seq - 1) % APP_PROBE_RECS]                 */
    uint16_t reserved;
    app_probe_rec_t last[APP_PROBE_RECS];
    app_probe_rec_t worst[2];   /* smallest margin since power-on, or since the
                                   app cleared the probe: [0] RX off, [1] RX on */
} app_probe_t;

typedef struct {
    uint8_t     version;      /* APP_DEBUG_VERSION                            */
    uint8_t     size;         /* sizeof(app_debug_t)                          */
    uint16_t    reserved;
    const void *ram_start;
    const void *static_end;   /* __aprs_shared_start (Core/py32f071xb.ld)     */
    const void *shared_end;   /* _ebss                                        */
    const void *stack_top;    /* _estack                                      */
    app_probe_t *probe;       /* NULL without ENABLE_STACK_PROBE; an app may
                                 clear it (zeros)                             */
} app_debug_t;
_Static_assert(sizeof(app_probe_rec_t) == 8u &&
               sizeof(app_probe_t) == 4u + 8u * (APP_PROBE_RECS + 2u) &&
               sizeof(app_debug_t) == 24u &&
               (APP_PROBE_RECS & (APP_PROBE_RECS - 1u)) == 0u,
               "app debug layout must stay stable");

_Static_assert(sizeof(app_beam_channel_t) == 44u,
               "BEAM ABI/wire channel layout changed");

enum {
    APP_BEAM_RX_WAIT  = 0,
    APP_BEAM_RX_READY = 1,
    APP_BEAM_RX_ERROR = 2,
};

/* CRITICAL PERSISTENCE RULE
 *
 * The app executes from the RAM buffer also used as PY25Q16's sector cache.
 * Therefore no API callback may erase or write the main array of the external
 * flash while app_main() is running: a read-modify-write would overwrite the
 * executing app.  Services such as cfg_save, fm_commit and beam_save must only
 * stage resident RAM state; APP_LaunchOverlay commits it after app_main()
 * returns. rec_log and flash_ctl (API level 5) are explicit
 * exceptions: they erase/program through cache-bypass primitives.
 *
 * RESUME: the radio has no soft power-off, so it may be switched off while an
 * app runs. The loader logs the running app and each config cfg_save stages
 * in a PY25Q16 security register, which is written without the sector cache;
 * at the next power-on the app's last config is committed and the app is
 * started again (any key held at power-on skips the restart). Only what
 * cfg_save staged survives: call it whenever a setting changes, not only on
 * EXIT. Identical bytes cost nothing, and changes are logged at most every
 * 2 s (the last one is held until the app next polls get_key), so a change
 * made less than 2 s before the switch-off can be lost. The register is never
 * erased under a running app: a launch leaves at least 512 bytes for the run,
 * 25 logs of a 16-byte config, 4 of the largest proxy config (117 bytes).
 * Past that, the run's later changes are kept on EXIT only, and a switch-off
 * resumes on the last one logged. An app started by a hand-off reads the same
 * message again (handoff_read) after a resume. */

typedef struct app_api {
    /* Fixed four-byte prefix; services remain naturally pointer-aligned. */
    uint8_t   abi_major;            /* == APP_ABI_MAJOR                         */
    uint8_t   api_level;            /* == APP_API_LEVEL                         */
    uint16_t  api_size;             /* sizeof(app_api_t), for optional probing  */

    app_fb_t  fb;                   /* -> gFrameBuffer                          */

    /* ---- display ---- */
    void (*display_clear)(void);                                   /* UI_DisplayClear      */
    void (*status_clear)(void);                                    /* UI_StatusClear       */
    void (*draw_line)(app_fb_t fb, int16_t x1, int16_t y1,
                      int16_t x2, int16_t y2, bool black);         /* UI_DrawLineBuffer    */
    void (*draw_rect)(app_fb_t fb, int16_t x1, int16_t y1,
                      int16_t x2, int16_t y2, bool black);         /* UI_DrawRectangleBuffer */
    void (*print_bold)(const char *s, uint8_t start,
                       uint8_t end, uint8_t line);                 /* UI_PrintStringSmallBold */
    void (*print_tiny)(const char *s, uint8_t x, uint8_t y,
                       bool statusbar, bool fill);                 /* GUI_DisplaySmallest  */
    void (*blit_full)(void);                                       /* ST7565_BlitFullScreen */
    void (*blit_line)(unsigned line);                              /* ST7565_BlitLine      */
    void (*blit_status)(void);                                     /* ST7565_BlitStatusLine */

    /* ---- input / system ---- */
    uint8_t (*get_key)(void);       /* KEYBOARD_GetKey, returns an APP_KEY_* code */
    void    (*delay_ms)(uint32_t ms);                              /* SYSTEM_DelayMs        */
    /* ---- audio / indicator ---- */
    void (*play_tone)(uint16_t tone, uint16_t ms);  /* full BK4819 tone burst + AF path */
    void (*led)(bool on);                           /* green GPIO indicator             */

    /* ---- extra text drawing ---- */
    void (*print_normal)(const char *s, uint8_t start, uint8_t end, uint8_t line); /* UI_PrintStringSmallNormal */
    void (*print_inverse)(const char *s, uint8_t x, uint8_t line,
                          bool statusbar, bool fill, uint8_t endX);                /* GUI_DisplaySmallestInverse */
    void (*display_freq)(const char *s, uint8_t x, uint8_t y, bool statusbar);     /* UI_DisplayFrequency (big font) */

    /* ---- BK4819 radio access ---- */
    int16_t  (*rssi_dbm)(void);                  /* corrected RSSI of the RX VFO, dBm      */
    uint16_t (*bk_read)(uint8_t reg);            /* BK4819_ReadRegister                    */
    void     (*bk_write)(uint8_t reg, uint16_t v);/* BK4819_WriteRegister                  */
    void     (*set_agc)(bool on);                /* BK4819_SetAGC                          */
    void     (*set_af)(uint8_t mode);            /* BK4819_SetAF (APP_AF_* below)          */
    void     (*audio_path)(bool on);             /* AUDIO_AudioPathOn/Off                  */
    void     (*prepare_tone)(void);              /* BK4819_PrepareToPlayTone(true)         */
    void     (*play_tone_raw)(uint16_t hz, uint16_t ms); /* BK4819_PlayToneRaw             */
    void     (*tones_off_rx)(void);              /* BK4819_TurnsOffTones_TurnsOnRX         */
    uint32_t (*rx_freq)(void);                   /* current RX VFO frequency (x10 Hz)      */

    /* ---- config persistence (deferred: staged now, committed on exit) ---- */
    void (*cfg_load)(uint8_t *buf, uint8_t len); /* read the app's saved config bytes      */
    void (*cfg_save)(const uint8_t *buf, uint8_t len); /* stage bytes; resident commits after the app returns,
                                                          or at power-on after a switch-off (see RESUME) */

    /* ---- battery + backlight ---- */
    void (*draw_battery)(void);      /* UI_DrawStatusBattery into the status line */
    void (*battery_sample)(void);    /* periodic ADC sample so the level stays live */
    void (*backlight_on)(void);      /* BACKLIGHT_TurnOn                          */
    void (*backlight_update)(void);  /* resident fade + BLTime service            */
    void (*audio_scope)(uint8_t line, bool active); /* shared MAIN microphone scope */

    uint8_t *status_line;            /* -> gStatusLine (for status-bar icons)     */

    /* ---- TX (beacon) ---- */
    uint8_t  (*tx_state)(void);      /* 0 = OK to transmit, else a denial code    */
    void     (*tx_set_params)(void); /* RADIO_SetTxParameters (key up: carrier+PA) */
    void     (*tx_tone)(uint16_t hz);/* BK4819_TransmitTone prime (MCW tone)       */
    void     (*tx_mute)(bool on);    /* key the tone on(false)/off(true) via TxMute */
    void     (*tx_end)(void);        /* PA off + RADIO_SetupRegisters (back to RX) */
    void     (*tx_carrier)(bool on); /* gate the PA on/off (beacon A1A carrier keying)  */
    uint32_t (*tx_freq)(void);       /* current TX VFO frequency (x10 Hz)          */
    void     (*my_call)(char *buf, uint8_t len);  /* MyCall callsign, NUL-padded to len, "" when unset */
    void     (*print_string)(const char *s, uint8_t start, uint8_t end,
                             uint8_t line, uint8_t width);   /* UI_PrintString (big font) */

    /* ---- broadcast FM (BK1080), sovereign: no BK4819 dual-watch ---- */
    void     (*fm_enter)(uint16_t freq, uint8_t band);  /* BK1080_Init + antenna filter + audio on */
    void     (*fm_exit)(void);                          /* audio off + BK1080_Init0 + restore filter */
    void     (*fm_set_freq)(uint16_t freq, uint8_t band);/* BK1080_SetFrequency (freq in 0.1 MHz) */
    uint16_t (*fm_lo)(uint8_t band);                    /* band low  limit (0.1 MHz) */
    uint16_t (*fm_hi)(uint8_t band);                    /* band high limit (0.1 MHz) */
    void     (*fm_mute)(bool mute);                     /* BK1080_Mute                */
    int8_t   (*fm_valid)(uint16_t freq, uint16_t lo);   /* FM_CheckFrequencyLock: 0 = station */
    uint16_t *fm_channels;                              /* -> gFM_Channels[APP_FM_CH_MAX], shared RAM r/w */
    void     (*fm_state)(app_fm_state_t *s, bool write);/* read/write the resident gEeprom.FM_* */
    void     (*fm_commit)(void);                        /* deferred SETTINGS_SaveFM (config + channels) */

    /* ---- navigation (API level 1 baseline) ----
     * Convert a raw APP_KEY_UP/DOWN into a semantic value direction:
     *   UV-K5 UP/DOWN    -> +1/-1
     *   UV-K1 LEFT/RIGHT -> -1/+1
     * Returns 0 for any other key. Keep get_key() raw for spatial controls. */
    int8_t (*nav_dir)(uint8_t key);

    /* ---- BEAM channel transfer ----
     * APP_CAP_BEAM (v6.0.0, retired): every service below, FSK included.
     * APP_CAP_BEAM2: only beam_prepare (tunes the channel, no FSK setup),
     * beam_get, beam_save and beam_draw; the app drives the FSK modem through
     * bk_read/bk_write, and beam_leave/send/rx/rx_poll are NULL. */
    void     (*beam_prepare)(void); /* tune the fixed narrow-band FSK channel */
    void     (*beam_leave)(void); /* defensively stop FSK before app return */
    void     (*beam_get)(app_beam_channel_t *channel); /* export selected VFO */
    uint16_t (*beam_save)(const app_beam_channel_t *channel); /* first free MR, or 0xffff */
    void     (*beam_send)(uint16_t *packet); /* transmit one 36-word FSK packet */
    void     (*beam_rx)(bool start);         /* arm or stop FSK reception */
    uint8_t  (*beam_rx_poll)(uint16_t *packet); /* APP_BEAM_RX_* */
    void     (*beam_draw)(const char *status); /* MAIN display with one BEAM center line */

    /* ---- API level 2: time, randomness, read-only assets ---- */
    /* Free-running millisecond clock with 10 ms resolution (SysTick).  Compare
     * with unsigned subtraction: (api->ticks_ms() - start) >= period. */
    uint32_t (*ticks_ms)(void);
    /* xorshift32 PRNG, never 0.  The resident state persists across launches
     * and is re-mixed with RSSI noise and SysTick jitter at each launch, so apps
     * need no seed of their own. */
    uint32_t (*rand32)(void);
    /* Copy len bytes of this app's assets, starting at offset, into buf.  The
     * read is clamped to the packed asset size; returns the byte count copied
     * (0 past the end or when the app has no assets).  The loader verified the
     * assets' CRC before launch.  buf may live in the overlay (.bss) or on the
     * stack. */
    uint16_t (*asset_read)(uint16_t offset, void *buf, uint16_t len);

    /* ---- API level 2: integer division ---- */
    /* The resident run-time helpers (the Cortex-M0+ has no divide
     * instruction), so an app needs no libgcc division of its own: its
     * __aeabi_idivmod / __aeabi_uidivmod (and the __aeabi_idiv / __aeabi_uidiv
     * aliases) just forward here.  C division (truncated toward zero), the
     * quotient in the low word (r0) and the remainder in the high word (r1), as
     * the AEABI helpers return them; x / 0 gives 0, remainder x. */
    uint64_t (*idivmod)(int32_t n, int32_t d);
    uint64_t (*uidivmod)(uint32_t n, uint32_t d);

    /* ---- API level 2: zero-code Labs system information ----
     * Valid only with APP_CAP_SYSINFO (the loader sets them only with
     * ENABLE_FEAT_F4HWN_OVERLAY_INFO, NULL otherwise).  The fields themselves
     * are in the layout of every build, not under that #ifdef: apps are built
     * apart from the firmware and mostly without the define, so an #ifdef here
     * would put every later service at one offset in the app (276) and another
     * in a Labs firmware (328), and the app would call the wrong address.
     * Costs nothing in Labs, the only edition with overlay apps. */
    const char *sys_edition;
    const char *sys_version;
    const char *sys_build_date;
    const char *sys_build_time;
    const char *sys_build_commit;
    const void *sys_flash_end;
    const void *sys_ram_end;
    const uint16_t *sys_battery_voltage;
    const void *sys_battery_type;
    unsigned int (*sys_battery_percent)(unsigned int voltage_10mV);
    void (*sys_storage_read)(uint32_t address, void *buffer, uint32_t size);

    /* ---- API level 2: stack watermark diagnostics ---- */
    uint32_t (*sys_stack_free_now)(void);
    uint32_t (*sys_stack_free_min)(void);

    /* ---- API level 3: number formatting ---- */
    /* Signed decimal of v at dst, no leading zeros, '-' when negative, over the
     * whole int32 range. Not NUL-terminated: returns the end, so calls chain
     * as o = append_i32(o, v). Writes at most 11 characters. */
    char *(*append_i32)(char *dst, int32_t v);

    /* ---- API level 3: RX audio capture on PA4 ----
     * The RX audio reaches PA4 (the voice DAC pin), AC-coupled: open snapshots
     * GPIOA_MODER, RCC_APBENR1, DAC_CR, DAC_DHR12R1, ADC_SQR3 and ADC_SMPR3,
     * holds PA4 at mid-scale with the MCU DAC (channel 1, output buffer off)
     * and selects ADC channel 4 with the battery channel's sample time. While
     * the capture is open, battery_sample() switches the ADC to the battery
     * and back by itself. close restores all six registers; the loader also
     * closes a capture the app left open. open and close may be repeated. */
    void     (*af_capture_open)(void);
    uint16_t (*af_capture_sample)(void);   /* one bounded 12-bit conversion  */
    void     (*af_capture_close)(void);

    /* Per-application-run count of 48 MHz core cycles: the 10 ms tick and the
     * SysTick phase, read race-free. It wraps every ~89.5 s; its origin is
     * deliberately rebased before entry so the first wrap occurs ~10 s after
     * launch and exposes unsafe direct comparisons early. Never order readings
     * with < or >. Use app_cycles_before() / app_cycles_reached() for deadlines
     * less than 2^31 cycles (~44.7 s) away, or unsigned subtraction to measure
     * an elapsed interval shorter than one full wrap. */
    uint32_t (*cycles_48mhz)(void);

    /* ---- API level 3: the frequency as the main screen draws it ----
     * f in 10 Hz units, from column x. Below 1 GHz: the big digits up to the
     * kHz ("144.800") on lines line and line + 1, the last two digits in the
     * small font on line + 1 right after them (big digits 13 px, the point
     * 3 px: 95 px in all). From 1 GHz: the whole string in the normal font on
     * line (80 px). Nothing clips, so x is held at 33 at most. */
    void (*draw_frequency)(uint32_t f_10hz, uint8_t x, uint8_t line);

    /* Unsigned decimal of u at dst, no leading zeros, over the whole uint32
     * range. Not NUL-terminated: returns the end. Writes at most 10 chars. */
    char *(*append_u32)(char *dst, uint32_t u);

    /* ---- API level 3: hand-off to another app ----
     * Only one app runs at a time, so an app asks the loader to launch the
     * next one after it returns.  handoff() names the installed app to launch
     * and stages up to APP_HANDOFF_MAX bytes for it, in RAM only.  name is a
     * C string, e.g. handoff("APRS TX", ...), compared with the header name
     * over APP_NAME_LEN bytes at most.  The calling app then returns as usual:
     * the loader commits its config, waits for every key to be released, then
     * launches the target instead of going back to the menu, and the target's
     * APP_FLAG_EXIT_TO_MAIN decides where the chain ends.  true means a
     * compatible target (valid header, this firmware's overlay VMA) was found
     * and the launch is scheduled, not that it will succeed: a CRC failure is
     * reported by the menu under the target's name.  The last call wins: no
     * compatible app with that name returns false and leaves nothing pending,
     * which also cancels an earlier call.  Copies min(len, APP_HANDOFF_MAX)
     * bytes from msg; a longer len is clamped.  len 0 (msg may then be NULL)
     * is a hand-off without payload: the target still learns its sender.
     * A chain that never ends is cut back to the menu: a long EXIT press
     * between two apps, or 8 hand-offs in a row from apps that each ran less
     * than 300 ms. */
    bool    (*handoff)(const char *name, const void *msg, uint8_t len);
    /* The message handed to this app and its sender's name.  Returns -1 when
     * the app was launched from the menu or a shortcut (buf and from are then
     * untouched), else the message length (0 to APP_HANDOFF_MAX), of which
     * min(length, max) bytes are copied into buf: a return above max means
     * the message was cut.  buf may be NULL when max is 0.  from, unless NULL,
     * receives the sender's name as a C string: give it char[APP_NAME_LEN + 1].
     * Read once, -1 afterwards: call it at launch, before handoff(), which
     * replaces the message. */
    int16_t (*handoff_read)(void *buf, uint8_t max, char *from);

    /* tx_set_params without the FM waits and with PA_ENABLE left off, for a
     * caller that keys the PA itself (tx_set_params leaves an unshaped
     * carrier burst). On an older level 3 table, check api_size first. */
    void    (*tx_prepare)(void);

    /* ---- API level 3: serial ports (APP_CAP_SERIAL) ----
     * APP_SERIAL_USB is the USB-C CDC port (the radio is a USB device, never a
     * host). APP_SERIAL_KPLUG is the 3.3 V TTL programming UART; RX shares its
     * contact with a speaker-mic's PTT.
     * From the app's first serial call until it returns, the resident command
     * parser and K5Viewer leave the selected port alone; when the app returns,
     * the loader drops the bytes it left unread.
     * serial_read copies up to len received bytes, returns their count (0 when
     * nothing waits).  The port receives into a 256-byte ring: poll it before
     * 256 bytes can arrive (a few ms while a host streams).  A lapped ring is
     * reported by serial_ctl (APP_SERIAL_LOST) and read on from the newest
     * byte.
     * serial_write sends len bytes and returns once the host has taken them;
     * false when no host has the port open (DTR clear) or the host did not
     * take the data within 50 ms: the unsent rest is then dropped, and the
     * next write starts clean.  It needs interrupts enabled (the transfer
     * completes in the USB interrupt).
     * serial_ctl returns the port state: APP_SERIAL_* bits, the events since
     * the previous serial_ctl. baud selects the K-plug rate and is ignored for
     * USB. The K-plug uses a 256-byte DMA ring that cannot report a lap, writes
     * unconditionally at the selected rate and restores 38400 baud when the
     * app returns. */
    uint16_t (*serial_read)(uint8_t port, void *buf, uint16_t len);
    bool     (*serial_write)(uint8_t port, const void *buf, uint16_t len);
    uint8_t  (*serial_ctl)(uint8_t port, uint32_t baud);

    /* ---- API level 3: the LCD without the K5Viewer side effect ----
     * blit_page: one LCD page, 0 the status line, 1-7 a frame buffer line, 8
     * the 7 of them (blit_status and blit_full are 0 and 8, but blit_full and
     * blit_line also send a blocking K5Viewer frame).
     * lcd_feed: the screen a few bytes at a time, for an app that sends it
     * between its audio samples (a whole-screen blit, an 11 ms burst on the
     * LCD SPI, is heard as a flutter while the speaker is on). 0 starts a
     * frame; n > 0 sends its next n bytes (10.7 us each, 1048 in all: per
     * page, 3 command bytes then 128 data bytes, from the status line), each
     * one done before it returns. True while bytes remain. The status line
     * and the frame buffer are read as the bytes go: change them only once a
     * frame is out. Any blit may follow; lcd_feed(0) then starts over.
     * viewer_update: a K5Viewer frame of the status line and the frame buffer,
     * for an app that does not use blit_full; nothing when no viewer is
     * connected. Blocking: short on USB, up to ~0.3 s for a full frame on the
     * K-plug at 38400 bauds. */
    void     (*blit_page)(uint8_t page);
    bool     (*lcd_feed)(unsigned n);
    void     (*viewer_update)(void);

    /* ---- API level 3: set the VFO on exit (builds with the BEAM bridge) ----
     * Stage a VFO setting: the loader applies it to the current VFO after
     * app_main() returns (frequency, offset, codes, modulation, bandwidth,
     * power, step), before it launches a hand-off target or returns to the
     * main screen, where it then goes. The VFO is saved as a keypad entry
     * saves it. One staging per run, shared with beam_save: false when one is
     * already pending or the frequency is out of the radio's range. Only the
     * frequency is checked: the other fields are taken as they are, as with
     * beam_save, so start from beam_get and change what is needed. NULL on a
     * build without the BEAM bridge. */
    bool     (*vfo_stage)(const app_beam_channel_t *ch);

    /* ---- API level 4: memory channels and scan lists ----
     * One append-only service keeps the resident API surface small:
     *
     * APP_MR_READ returns the channel's scan-list value (0 for none,
     * 1..APP_MR_LISTS, or APP_MR_EVERY), or APP_MR_INVALID. If out is not
     * NULL, it receives the RX frequency and NUL-terminated name.
     *
     * APP_MR_READ_FULL (API level 5) returns the same result and, if out is
     * not NULL, the complete stored channel as an app_beam_channel_t:
     * frequency and offset, RX/TX subaudible codes and types, modulation,
     * step, bandwidth, power, locks, scan list, compander and name. Fields
     * unavailable in the resident build are zero.
     *
     * APP_MR_LIST_NAME returns the trimmed name length (0..4), or
     * APP_MR_INVALID for an invalid list. If out is not NULL, char[5] receives
     * the NUL-terminated name.
     *
     * APP_MR_STAGE returns 0 after staging a valid memory for selection when
     * app_main() returns, a negative APP_MR_* result otherwise. It writes no
     * flash while the overlay executes and makes the Apps menu return to the
     * main screen. Only one selection can be staged per run. */
    int      (*mr)(uint8_t op, uint16_t index, void *out);

    /* ---- API level 4: TX power of the app's own transmissions ----
     * level 0 (USER) to 7 (HIGH) recomputes the TX VFO's PA setting from the
     * calibration tables; the next tx_set_params or tx_prepare keys it. The
     * VFO keeps its own power, recomputed when app_main() returns. Any other
     * level changes nothing. Returns the VFO's own power level. */
    uint8_t  (*tx_power)(uint8_t level);

    /* ---- API level 4: live position (UV-K10 Pro onboard GNSS fix, else a
     * connected K5Viewer host) ----
     * Returns false when no valid fix was received recently. Nothing is
     * persisted: applications keep their own stored position as fallback. */
    bool     (*gps_position)(app_gps_position_t *out);

    /* ---- API level 5: paged apps (APP_FLAG_PAGED) ----
     * A paged app is a resident root, loaded at launch like any app, plus
     * leaves: code and read-only data linked at one fixed window of the
     * overlay (an ld OVERLAY with NOCROSSREFS), of which one at a time is
     * there.  leaf_load copies leaf id into the window, unless it already is,
     * and checks its CRC; only then may the root call into that leaf.
     *
     * Returns false, the window then holding no usable leaf, for an unknown
     * leaf, a CRC error, an app that is not paged, or a call from code that
     * runs in the window: a leaf never loads another one (that would pull the
     * code from under it), it returns to the root, which loads the next.
     * Leaves may call the root and the API, never another leaf; their writable
     * data lives in the root (the linker script keeps .data/.bss there).
     * The copy and CRC cost a millisecond or two per KiB (Paged Demo shows
     * the measured time). */
    bool     (*leaf_load)(uint8_t id);

    /* ---- API level 5: model-specific radio operations ----
     * Model/build-dependent radio operations needed by paged RF apps. This
     * multiplexed service keeps driver types out of the stable ABI and, for
     * RX_PATH, updates the resident REG_33 GPIO mirror rather than letting an
     * app write the register behind the driver's back. */
    int32_t  (*radio_ctl)(uint8_t op, uint32_t arg, void *out);

    /* ---- API level 5: record log (APP_LOG_* above) ----
     * Fixed-size records kept in the flash, in log sectors of the app's own:
     * the packer's --log-sectors N (APP_FLAG_LOG, app_overlay.h, 1 to
     * APP_LOG_SECTORS_MAX) has the installer give the app N pages of the app
     * pool for it, past its code and its assets. The log survives EXIT and a
     * switch-off; installing or updating the app erases it.
     *
     * In front of it, the app's queue (app_log_queue_t): its own history in
     * RAM, as an app keeps one anyway. COUNT and READ give the queue's records
     * then the log's, newest first, so the app reads every record the same
     * way, and FLUSH moves the queue to the log when the app chooses (once
     * nothing will change the records any more). Without a log (no log
     * sectors), the queue is all there is: FLUSH leaves it as it is, and the
     * app keeps the history it had in RAM.
     *
     * OPEN once at launch, with the record size (1..APP_LOG_REC_MAX), plus
     * APP_LOG_LEN_AT(offset) when a byte of the record counts the bytes that
     * follow it (a text and its length, last), and the queue (or NULL). OPEN
     * reads the log (a few ms) and returns the records held, or
     * APP_LOG_NO_AREA without a log (the queue is set all the same). In flash
     * a record takes the bytes kept, rounded up to 4, plus 8: a 4 KiB sector
     * holds 4092 bytes of them. The newest records replace the oldest, a
     * sector at a time: the log sectors make a ring, and when the next record
     * does not fit in the newest sector, it erases the next one (35 ms
     * typically, 300 ms at worst), dropping the records it held, the oldest;
     * with one sector, it erases that one. FLUSH
     * may do it: call FLUSH when such a pause costs nothing. Otherwise a
     * record is three page programs (about 1.5 ms). READ walks the sector to
     * the record (a read of 4 bytes per record before it, a few ms at worst)
     * and returns the bytes kept (the record size for the queue's records),
     * plus APP_LOG_THIS_BOOT (always set for the queue's records); rec gets
     * zeros past them, and zeros only when READ fails. COUNT, FLUSH and CLEAR
     * return the records then held. A switch-off during a write loses that
     * record only (APP_LOG_LOST); during an erase, the records of that sector,
     * which were being dropped anyway. CLEAR empties the queue (*count = 0)
     * and erases the log. */
    int32_t  (*rec_log)(uint8_t op, uint32_t arg, void *rec);
    /* ---- API level 5: resident APRS RX (APP_APRS_* above) ----
     * The firmware decodes APRS itself (app/aprs.c) and keeps every frame in
     * its APRS log, two sectors of the external flash: in the background when
     * the AprsRx setting is on, and while an app polls it. The loader stops
     * RX for every app (the PA4 capture and the RAM of its buffers become the
     * app's); the first POLL starts it again for this app, on its own: do not
     * open the PA4 capture (af_capture_*) as well. While RX runs, the stack
     * must stay above the RX buffers: about 2 KiB below app_main's caller
     * on the UV-K10 Pro and 3 KiB on the UV-K1 / UV-K5 V3, where an app that
     * leaves RX off has about 4.2 KiB and 5 KiB (the launcher already uses
     * about 1 KiB; sys_debug gives the exact limits).
     *
     * POLL drains the samples taken since the previous call (53 ms of them
     * at most; older ones are lost) through the demodulator; a frame it
     * completes goes to the log (three page programs, about 1.5 ms, or a
     * sector erase first, 35 ms typically). Call it at least every 50 ms.
     * BUSY tells when a frame may be on its way, to keep slow work (the key
     * scan, a redraw) out of it as long as possible. READ walks the log to
     * the frame (a few ms at worst). After the app, RX goes on in the
     * background if AprsRx is on, and stops otherwise. RX_STOP lets an app
     * suspend the decoder and its 9.6 kHz interrupt immediately before its
     * own transmitter; POLL with RESET_RX restarts it. ACK_ID
     * exposes the already-decoded ID of a direct ACK without making an app
     * read and parse the same frame again. A build without resident APRS
     * leaves the slot NULL. */
    int32_t  (*aprs_ctl)(uint8_t op, uint32_t arg, void *out);

    /* ---- API level 5: RAM layout and stack probe (app_debug_t above) ----
     * Added within level 5: a level 5 firmware built before it has a shorter
     * table, so check api_size before reading it:
     *   api->api_size >= offsetof(app_api_t, sys_debug) + sizeof(void *)
     * The layout is in every build; probe is NULL without ENABLE_STACK_PROBE. */
    const app_debug_t *sys_debug;

    /* ---- API level 5: the MyCall station callsign ----
     * Stores up to APP_MY_CALL_MAX characters of call[0..len) as the radio's
     * callsign, the one my_call reads: A-Z, 0-9 and '/', upper-cased, others
     * dropped; len 0 clears it. Staged in RAM like cfg_save, and my_call
     * returns it at once; the loader writes the flash after app_main returns
     * (the app runs from the sector cache a write would reuse). Not kept if
     * the radio is switched off inside the app. */
    void (*my_call_set)(const char *call, uint8_t len);

    /* ---- API level 5: the resident RX/TX log (APP_RFLOG_* above) ----
     * Reads the log through the sector-cache bypass and erases it without
     * touching the cache, so the app may call it at any time. A build without
     * the RX/TX log leaves the slot NULL. */
    int32_t (*rflog_ctl)(uint8_t op, uint32_t arg, void *out);

    /* ---- API level 5: raw external Flash (APP_FLASH_* above) ----
     * The app remains in overlay RAM while these cache-bypass operations run.
     * A build without external-Flash writes leaves the slot NULL. */
    int32_t (*flash_ctl)(uint8_t op, uint32_t address, void *buffer,
                         uint16_t size);

} app_api_t;

/* Longest MyCall callsign (my_call needs a buffer one byte longer). */
#define APP_MY_CALL_MAX 10u

/* Serial ports and serial_ctl state bits (API level 3). */
enum { APP_SERIAL_USB = 0, APP_SERIAL_KPLUG = 1 };
#define APP_SERIAL_OK      0x01u  /* the port exists in this build            */
#define APP_SERIAL_HOST    0x02u  /* USB: a host has the port open (DTR)      */
#define APP_SERIAL_LOST    0x04u  /* event: received bytes overwritten unread */
#define APP_SERIAL_TIMEOUT 0x08u  /* event: a write timed out, data dropped   */
#define APP_SERIAL_ENUM    0x10u  /* event: USB (re-)enumerated by a host     */

/* Unconditional, for the same reason: these offsets are what the apps and
 * the firmware must agree on, whatever the build options. */
_Static_assert(offsetof(app_api_t, sys_edition) == 276u &&
               offsetof(app_api_t, append_i32) == 328u,
               "the level 2 API prefix must stay 328 bytes");
_Static_assert(offsetof(app_api_t, handoff) == 356u &&
               offsetof(app_api_t, tx_prepare) == 364u &&
               offsetof(app_api_t, serial_read) == 368u &&
               offsetof(app_api_t, blit_page) == 380u &&
               offsetof(app_api_t, vfo_stage) == 392u &&
               offsetof(app_api_t, mr) == 396u &&
               offsetof(app_api_t, tx_power) == 400u &&
               offsetof(app_api_t, gps_position) == 404u &&
               offsetof(app_api_t, leaf_load) == 408u &&
               offsetof(app_api_t, radio_ctl) == 412u &&
               offsetof(app_api_t, rec_log) == 416u &&
               offsetof(app_api_t, aprs_ctl) == 420u &&
               offsetof(app_api_t, sys_debug) == 424u &&
               offsetof(app_api_t, my_call_set) == 428u &&
               offsetof(app_api_t, rflog_ctl) == 432u &&
               offsetof(app_api_t, flash_ctl) == 436u &&
               sizeof(app_api_t) == 440u,
               "app_api_t is append-only: every edition shares this layout");

/* Wrap-safe modular ordering for deadlines less than half a cycle-counter
 * period away (~44.7 s at 48 MHz). Unused helpers emit no application code. */
static inline bool app_cycles_before(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) < 0;
}

static inline bool app_cycles_reached(uint32_t now, uint32_t deadline)
{
    return !app_cycles_before(now, deadline);
}

/* BK4819 AF modes for set_af (mirror driver/bk4819.h values). */
enum { APP_AF_MUTE = 0, APP_AF_FM = 1, APP_AF_AM = 7 };

/* Register ids the apps use (mirror driver/bk4819-regs.h). */
enum { APP_BK_REG_13 = 0x13 };

/* Entry point every app blob exports, placed at blob offset 0. */
typedef void (*app_entry_t)(const app_api_t *api);

#endif /* APPS_APP_API_H */
