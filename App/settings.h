/* Copyright 2023 Dual Tachyon
 * https://github.com/DualTachyon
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

#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdbool.h>
#include <stdint.h>

#include "frequencies.h"
#include <helper/battery.h>
#include "radio.h"
#include <driver/backlight.h>

/* Shared PY25Q16 locations for the two configurable boot-message lines. */
#define SETTINGS_BOOT_MESSAGE_LINE1_ADDR 0x00A0C8u
#define SETTINGS_BOOT_MESSAGE_LINE2_ADDR 0x00A0D8u

enum POWER_OnDisplayMode_t {
#ifdef ENABLE_FEAT_F4HWN
    POWER_ON_DISPLAY_MODE_ALL,
    POWER_ON_DISPLAY_MODE_SOUND,
#else
    POWER_ON_DISPLAY_MODE_FULL_SCREEN = 0,
#endif
    POWER_ON_DISPLAY_MODE_MESSAGE,
    POWER_ON_DISPLAY_MODE_VOLTAGE,
#ifdef ENABLE_FEAT_F4HWN_LOGO
    POWER_ON_DISPLAY_MODE_LOGO,
#endif
    POWER_ON_DISPLAY_MODE_NONE,
};
typedef enum POWER_OnDisplayMode_t POWER_OnDisplayMode_t;

enum TxLockModes_t {
    F_LOCK_DEF, //all default frequencies + configurable
    F_LOCK_FCC,
#ifdef ENABLE_FEAT_F4HWN_CA
    F_LOCK_CA,
#endif
    F_LOCK_CE,
    F_LOCK_GB,
    F_LOCK_430,
    F_LOCK_438,
#ifdef ENABLE_FEAT_F4HWN_PMR
    F_LOCK_PMR,
#endif
#ifdef ENABLE_FEAT_F4HWN_GMRS_FRS_MURS
    F_LOCK_GMRS_FRS_MURS,
#endif
    F_LOCK_ALL, // disable TX on all frequencies
    F_LOCK_NONE, // enable TX on all frequencies
    F_LOCK_LEN
};

/*
enum {
    SCAN_RESUME_TO = 0,
    SCAN_RESUME_CO,
    SCAN_RESUME_SE
};
*/

enum {
    CROSS_BAND_OFF = 0,
    CROSS_BAND_CHAN_A,
    CROSS_BAND_CHAN_B
};

enum {
    DUAL_WATCH_OFF = 0,
    DUAL_WATCH_CHAN_A,
    DUAL_WATCH_CHAN_B,
#ifdef ENABLE_FEAT_F4HWN_FULL_WATCH
    DUAL_WATCH_FULL
#endif
};

enum {
    TX_OFFSET_FREQUENCY_DIRECTION_OFF = 0,
    TX_OFFSET_FREQUENCY_DIRECTION_ADD,
    TX_OFFSET_FREQUENCY_DIRECTION_SUB
};

enum {
    OUTPUT_POWER_USER = 0,
    OUTPUT_POWER_LOW1,
    OUTPUT_POWER_LOW2,
    OUTPUT_POWER_LOW3,
    OUTPUT_POWER_LOW4,
    OUTPUT_POWER_LOW5,
    OUTPUT_POWER_MID,
    OUTPUT_POWER_HIGH
};

enum ACTION_OPT_t {
    /* Persisted in EEPROM: never renumber or make these values conditional. */
    ACTION_OPT_NONE           = 0,
    ACTION_OPT_FLASHLIGHT     = 1,
    ACTION_OPT_POWER          = 2,
    ACTION_OPT_MONITOR        = 3,
    ACTION_OPT_SCAN           = 4,
    ACTION_OPT_VOX            = 5,
    ACTION_OPT_FM             = 6,
    ACTION_OPT_1750           = 7,
    ACTION_OPT_KEYLOCK        = 8,
    ACTION_OPT_A_B            = 9,
    ACTION_OPT_VFO_MR         = 10,
    ACTION_OPT_SWITCH_DEMODUL = 11,
    ACTION_OPT_RXMODE         = 12,
    ACTION_OPT_MAINONLY       = 13,
    ACTION_OPT_PTT            = 14,
    ACTION_OPT_WN             = 15,
    ACTION_OPT_MUTE           = 16,
    ACTION_OPT_RXA            = 17,

    /* Preset-specific actions keep their IDs even when not compiled. */
    ACTION_OPT_RXTX_LOG       = 18,
    ACTION_OPT_BEAM           = 19,
    ACTION_OPT_POWER_HIGH     = 20,
    ACTION_OPT_REMOVE_OFFSET  = 21,
    ACTION_OPT_FOXHUNT        = 22,
    ACTION_OPT_BEACON         = 23,
    ACTION_OPT_TONECALL       = 24,
    ACTION_OPT_APRS           = 25,   // resident background APRS (Bell 202) RX

    ACTION_OPT_LEN            = 26
};

#ifdef ENABLE_VOICE
    enum VOICE_Prompt_t
    {
        VOICE_PROMPT_OFF = 0,
        VOICE_PROMPT_CHINESE,
        VOICE_PROMPT_ENGLISH
    };
    typedef enum VOICE_Prompt_t VOICE_Prompt_t;
#endif

enum ROGER_Mode_t {
    ROGER_MODE_OFF = 0,
    ROGER_MODE_ROGER,
    ROGER_MODE_MDC
};
typedef enum ROGER_Mode_t ROGER_Mode_t;

enum CHANNEL_DisplayMode_t {
    MDF_FREQUENCY = 0,
    MDF_CHANNEL,
    MDF_NAME,
    MDF_NAME_FREQ
};
typedef enum CHANNEL_DisplayMode_t CHANNEL_DisplayMode_t;

typedef struct {
    uint16_t               ScreenChannel[2]; // current channels set in the radio (memory or frequency channels)
    uint16_t               FreqChannel[2]; // last frequency channels used
    uint16_t               MrChannel[2]; // last memory channels used
#ifdef ENABLE_NOAA
    uint16_t           NoaaChannel[2];
#endif

    // The actual VFO index (0-upper/1-lower) that is now used for RX, 
    // It is being alternated by dual watch, and flipped by crossband
    uint8_t               RX_VFO;

    // The main VFO index (0-upper/1-lower) selected by the user
    // 
    uint8_t               TX_VFO;

    uint8_t               field7_0xa;
    uint8_t               field8_0xb;

#ifdef ENABLE_FMRADIO
    uint16_t          FM_SelectedFrequency;
    uint8_t           FM_SelectedChannel;
    bool              FM_IsMrMode;
    uint16_t          FM_FrequencyPlaying;
    uint8_t           FM_Band  : 2;
    //uint8_t         FM_Space : 2;
#endif

    uint8_t               SQUELCH_LEVEL;
    uint8_t               TX_TIMEOUT_TIMER;
    bool                  KEY_LOCK;
#ifdef ENABLE_FEAT_F4HWN
    bool                  SET_NAV;
#endif
    bool                  MENU_LOCK;   // RescueOps; kept in every edition
    uint8_t               SET_KEY;     // RescueOps power-on key (SetKey menu)
    bool                  VOX_SWITCH;
    uint8_t               VOX_LEVEL;
#ifdef ENABLE_VOICE
    VOICE_Prompt_t    VOICE_PROMPT;
#endif
    bool                  BEEP_CONTROL;
    uint8_t               CHANNEL_DISPLAY_MODE;
    bool                  TAIL_TONE_ELIMINATION;
    bool                  VFO_OPEN;
    uint8_t               DUAL_WATCH;
    uint8_t               CROSS_BAND_RX_TX;
    uint8_t               BATTERY_SAVE;
    uint8_t               BACKLIGHT_TIME;
    uint8_t               SCAN_RESUME_MODE;
    uint8_t               SCAN_LIST_DEFAULT;
    uint32_t              SCAN_LIST_MIX_MASK;
    bool                  SCAN_LIST_ENABLED;
    uint16_t              SCANLIST_PRIORITY_CH[6];
//#ifdef ENABLE_FEAT_F4HWN_RESUME_STATE // Fix me !!! What the hell is this?
    uint8_t               CURRENT_STATE;
    uint8_t               CURRENT_LIST;
//#endif                                // Fix me !!! What the hell is this?

    uint8_t               field29_0x26;
    uint8_t               field30_0x27;
    
    uint8_t               field37_0x32;
    uint8_t               field38_0x33;

    uint8_t               AUTO_KEYPAD_LOCK;
    POWER_OnDisplayMode_t POWER_ON_DISPLAY_MODE;
    ROGER_Mode_t          ROGER;
    uint8_t               REPEATER_TAIL_TONE_ELIMINATION;
    uint8_t               KEY_1_SHORT_PRESS_ACTION;
    uint8_t               KEY_1_LONG_PRESS_ACTION;
    uint8_t               KEY_2_SHORT_PRESS_ACTION;
    uint8_t               KEY_2_LONG_PRESS_ACTION;
    uint8_t               MIC_SENSITIVITY;
    uint8_t               MIC_SENSITIVITY_TUNING;
    uint16_t              CHAN_1_CALL;
#ifdef ENABLE_DTMF_CALLING
    char                  ANI_DTMF_ID[8];
    char                  KILL_CODE[8];
    char                  REVIVE_CODE[8];
#endif
    char                  DTMF_UP_CODE[16];

    uint8_t               field57_0x6c;
    uint8_t               field58_0x6d;

    char                  DTMF_DOWN_CODE[16];

    uint8_t               field60_0x7e;
    uint8_t               field61_0x7f;

#ifdef ENABLE_DTMF_CALLING
    char                  DTMF_SEPARATE_CODE;
    char                  DTMF_GROUP_CALL_CODE;
    uint8_t               DTMF_DECODE_RESPONSE;
    uint8_t               DTMF_auto_reset_time;
#endif  
    uint16_t              DTMF_PRELOAD_TIME;
    uint16_t              DTMF_FIRST_CODE_PERSIST_TIME;
    uint16_t              DTMF_HASH_CODE_PERSIST_TIME;
    uint16_t              DTMF_CODE_PERSIST_TIME;
    uint16_t              DTMF_CODE_INTERVAL_TIME;
    bool                  DTMF_SIDE_TONE;
#ifdef ENABLE_DTMF_CALLING
    bool                  PERMIT_REMOTE_KILL;
#endif
    int16_t               BK4819_XTAL_FREQ_LOW;
#ifdef ENABLE_NOAA
    bool              NOAA_AUTO_SCAN;
#endif
    uint8_t               VOLUME_GAIN;
    #ifdef ENABLE_FEAT_F4HWN
        uint8_t           VOLUME_GAIN_BACKUP;
    #endif
    uint8_t               DAC_GAIN;

    VFO_Info_t            VfoInfo[2];
    uint32_t              POWER_ON_PASSWORD;
    uint16_t              VOX1_THRESHOLD;
    uint16_t              VOX0_THRESHOLD;

    uint8_t               field77_0x95;
    uint8_t               field78_0x96;
    uint8_t               field79_0x97;

    uint8_t               KEY_M_LONG_PRESS_ACTION;
    uint8_t               BACKLIGHT_MIN;
    uint8_t               BACKLIGHT_MAX;
    BATTERY_Type_t        BATTERY_TYPE;
#ifdef ENABLE_RSSI_BAR
    uint8_t               S0_LEVEL;
    uint8_t               S9_LEVEL;
#endif
} EEPROM_Config_t;

extern EEPROM_Config_t gEeprom;

typedef struct {
    FREQ_Config_t    rx;
    FREQ_Config_t    tx;
    uint32_t         offset;
    uint16_t         stepFrequency;
    STEP_Setting_t   stepSetting;
    ModulationMode_t modulation;
    uint8_t          txOffsetFrequencyDirection;
    uint8_t          outputPower;
    bool             frequencyReverse;
    uint8_t          channelBandwidth;
    uint8_t          busyChannelLock;
    uint8_t          txLock;
#ifdef ENABLE_DTMF_CALLING
    uint8_t          dtmfDecodingEnable;
#endif
    PTT_ID_t         dtmfPttIdTxMode;
} ChannelScanDisplayInfo_t;

#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT_HOT_CFG
void     SETTINGS_InitEEPROM(bool preserve_display_mode);
#else
void     SETTINGS_InitEEPROM(void);
#endif
void     SETTINGS_LoadCalibration(void);
uint32_t SETTINGS_FetchChannelFrequency(const uint16_t channel);
bool     SETTINGS_FetchChannelScanInfo(const uint16_t channel, uint32_t *frequency, ModulationMode_t *modulation);
bool     SETTINGS_FetchChannelScanDisplayInfo(const uint16_t channel, ChannelScanDisplayInfo_t *info);
#if defined(ENABLE_FEAT_F4HWN_FULL_WATCH) || defined(ENABLE_FEAT_F4HWN_SCAN_FASTER)
void     SETTINGS_ApplyChannelScanDisplayInfo(VFO_Info_t *vfo, uint16_t channel, const ChannelScanDisplayInfo_t *info);
#endif
void     SETTINGS_FetchChannelName(char *s, const uint16_t channel);
void     SETTINGS_FactoryReset(bool bIsAll);
#ifdef ENABLE_FMRADIO
    void SETTINGS_SaveFM(void);
#endif
void SETTINGS_SaveVfoIndices(void);
void SETTINGS_SaveVfoIndicesFlush(void);
void SETTINGS_SaveSettings(void);
void SETTINGS_SaveChannelName(uint16_t channel, const char * name);
void SETTINGS_SaveChannel(uint16_t Channel, uint8_t VFO, const VFO_Info_t *pVFO, uint8_t Mode);
void SETTINGS_SaveBatteryCalibration(const uint16_t * batteryCalibration);
void SETTINGS_UpdateChannel(uint16_t channel, const VFO_Info_t *pVFO, bool keep);
#ifdef ENABLE_FEAT_F4HWN_RESUME_STATE
    void SETTINGS_WriteCurrentState(void);
#endif
#ifdef ENABLE_FEAT_F4HWN_VOL
    void SETTINGS_WriteCurrentVol(void);
#endif
#ifdef ENABLE_FEAT_F4HWN
    void SETTINGS_ResetTxLock(void);
#endif

// Resident APRS options (app/aprs.c): packed flags (AprsRx 0x01, AprsAk 0x02,
// AprsBn 0x04) and a format marker at 0xA18E..0xA18F, past the main settings
// window (0xA178) and at the addresses and values the UV-K10 Pro uses. The
// EEPROM view maps them on their own, so CHIRP can edit them. All are off when
// the marker is missing: listening keeps the radio out of power save. 0xA7 was
// the AprsRx-only record (on/off, marker). Each config bank keeps its own.
#define APRS_SETTING_ADDR     0x00A18Eu
#define APRS_SETTING_MAGIC_LEGACY 0xA7u
#define APRS_SETTING_MAGIC    0xA8u
#define APRS_OPT_LISTEN       0x01u   // AprsRx
#define APRS_OPT_ACK          0x02u   // AprsAk
#define APRS_OPT_BEACON       0x04u   // AprsBn
#define APRS_OPT_MASK         0x07u
uint8_t SETTINGS_FetchAprsOptions(void);        // APRS_OPT_* flags; 0 without the marker
void    SETTINGS_SaveAprsOptions(uint8_t options);
// The options act only with the APRS service and the overlay apps that show
// and send its frames (Fusion). Every edition has the three menus all the
// same: elsewhere they read N/A and keep their values for a compatible build.
#if defined(ENABLE_FEAT_F4HWN_APRS) && defined(ENABLE_FEAT_F4HWN_OVERLAY_APPS)
#define APRS_OPTIONS_AVAILABLE 1
#endif

// Station callsign (MyCall menu): up to 10 characters at 0xA190..0xA199,
// A-Z, 0-9 and '/', NUL-padded, at the address the UV-K10 Pro uses. Erased
// or empty means no callsign. Overlay apps read it through my_call, and
// every editor (this menu, APRS Edit, CW Mem Edit through my_call_set) writes
// it here. The EEPROM view maps it with the APRS record, so CHIRP and AirCopy
// carry it. When it is empty the MyCall menu shows NONE, and the apps and the
// Fox label "Set MyCall".
#define SETTINGS_MY_CALL_ADDR 0x00A190u
#define SETTINGS_MY_CALL_LEN  10u
void SETTINGS_FetchMyCall(char *call);      // call[SETTINGS_MY_CALL_LEN + 1]
void SETTINGS_SaveMyCall(const char *call); // SETTINGS_MY_CALL_LEN characters
// Keeps A-Z (lowercase upper-cased), 0-9 and '/' of call[0..LEN), packed,
// then NUL-pads call[] through call[LEN]: call[SETTINGS_MY_CALL_LEN + 1].
void SETTINGS_CleanMyCall(char *call);

#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG
// RF Log (RfLog menu): RX/TX logging on or off, and a format marker, at
// 0xA19A..0xA19B, right after MyCall. Off when the marker is missing (a new
// radio, "Reset All"). The EEPROM view maps it with MyCall, so CHIRP and
// AirCopy carry it. The RF LOG action opens the RF Log app, which shows the
// log whatever this setting.
#define SETTINGS_RF_LOG_ADDR  0x00A19Au
#define SETTINGS_RF_LOG_MAGIC 0xC1u
bool SETTINGS_FetchRfLog(void);
void SETTINGS_SaveRfLog(bool on);
#endif

#endif
