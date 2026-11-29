/* UV-K10 Pro: radio actions behind the stock serial/BLE calibration commands.
 * See k10_proto.h and the dispatch in app/uart.c. */

#include <string.h>

#include "app/app.h"
#include "app/k10_proto.h"
#include "driver/bk4819.h"
#include "frequencies.h"
#include "functions.h"
#include "misc.h"
#include "radio.h"
#include "settings.h"
#include "audio.h"
#include "driver/py25q16.h"
#include "driver/si4732.h"
#ifdef ENABLE_FMRADIO_EMBEDDED
#include "app/fm.h"
#endif

static bool    gCalTx;
static int16_t gCalBias = -1;
static uint8_t gCalGain;
static uint8_t gCalTx500ms;

void K10_PROTO_Tune(uint32_t hz, const uint8_t *sq, const int16_t *xtal)
{
    K10_PROTO_StopTx();

    const uint8_t  vfo = gEeprom.TX_VFO;
    VFO_Info_t    *v   = &gEeprom.VfoInfo[vfo];
    const uint32_t f   = hz / 10u;                 /* 10 Hz units, like stock */
    const FREQUENCY_Band_t band = FREQUENCY_GetBand(f);

    gEeprom.ScreenChannel[vfo] = band + FREQ_CHANNEL_FIRST;
    gEeprom.FreqChannel[vfo]   = band + FREQ_CHANNEL_FIRST;
    SETTINGS_SaveVfoIndices();
    RADIO_ConfigureChannel(vfo, VFO_CONFIGURE_RELOAD);

    v->freq_config_RX.Frequency      = f;
    v->freq_config_TX.Frequency      = f;
    v->TX_OFFSET_FREQUENCY           = 0;
    v->TX_OFFSET_FREQUENCY_DIRECTION = TX_OFFSET_FREQUENCY_DIRECTION_OFF;
    SETTINGS_SaveChannel(v->CHANNEL_SAVE, vfo, v, 1);
    RADIO_ConfigureChannel(vfo, VFO_CONFIGURE_RELOAD);

    if (sq) {   /* stock VFO +0x64..+0x69 = the same six thresholds, same order */
        uint8_t *t = &v->SquelchOpenRSSIThresh;
        for (uint8_t i = 0; i < 6; i++) {
            const uint16_t x = (uint16_t)(sq[i * 2] | (sq[i * 2 + 1] << 8));
            if (x != 0xFFFFu)
                t[i] = (uint8_t)x;
        }
    }

    RADIO_SelectVfos();
    RADIO_SetupRegisters(true);
    if (xtal)
        BK4819_WriteRegister(BK4819_REG_3B, (uint16_t)(22656 + *xtal));

    gUpdateStatus  = true;
    gUpdateDisplay = true;
}

void K10_PROTO_CalTx(uint32_t hz, int16_t bias, uint8_t gain, int16_t xtal)
{
    K10_PROTO_Tune(hz, NULL, &xtal);
    gCalBias    = bias;
    gCalGain    = gain > 63 ? 63 : gain;
    gCalTx      = true;
    gCalTx500ms = 0;
    gFlagPrepareTX = true;          /* main loop: RADIO_PrepareTX -> FUNCTION_TRANSMIT */
}

bool K10_PROTO_CalTxActive(void) { return gCalTx; }

void K10_PROTO_StopTx(void)
{
    if (!gCalTx)
        return;
    gCalTx = false;
    gFlagPrepareTX = false;
    if (gCurrentFunction == FUNCTION_TRANSMIT) {
        APP_HandleEndTransmission();
        RADIO_SetVfoState(VFO_STATE_NORMAL);
    }
    gUpdateStatus  = true;
    gUpdateDisplay = true;
}

void K10_PROTO_PaHook(void)
{
    if (!gCalTx)
        return;
    const uint8_t bias = gCalBias >= 0 ? (uint8_t)gCalBias : gCurrentVfo->TXP_CalculatedSetting;
    BK4819_WriteRegister(BK4819_REG_36, (uint16_t)((bias << 8) | 0x80u | gCalGain));
}

void K10_PROTO_Tick500ms(void)
{
    if (!gCalTx)
        return;
    /* RADIO_PrepareTX refused (TX lock / band), or the safety limit */
    static uint8_t idle;
    idle = (gCurrentFunction == FUNCTION_TRANSMIT) ? 0 : idle + 1;
    if (idle > 4 || ++gCalTx500ms > 60)
        K10_PROTO_StopTx();
}

/* ------------------------------------------------------------------ Si4732
 * Stock 0x02D9 / 0x02E0 tune the Si4732 in AM (stock mode 1); 0x02D9 also sets
 * REFCLK_FREQ (the receiver's crystal calibration, stock settings +0x1E), which
 * we keep at external flash 0xE0F10. 0x02DB reads RSSI / SNR. The chip plays
 * on the speaker until any key is pressed. */
#define SI_CAL_ADDR  0x0E0F10u
#define SI_CAL_MAGIC 0x5349u           /* "SI" */

static bool     gSiOn;
static uint16_t gSiRef;

uint16_t K10_PROTO_SiRefclk(void)
{
    if (gSiRef == 0) {
        struct { uint16_t magic, ref; } b;
        PY25Q16_ReadBuffer(SI_CAL_ADDR, &b, sizeof(b));
        gSiRef = (b.magic == SI_CAL_MAGIC && b.ref >= 31130u && b.ref <= 34406u) ? b.ref : 32768u;
    }
    return gSiRef;
}

uint8_t K10_PROTO_SiTune(uint32_t hz, const uint16_t *refclk)
{
    if (!SI4732_Detect())
        return 1;
    if (refclk && *refclk >= 31130u && *refclk <= 34406u && *refclk != K10_PROTO_SiRefclk()) {
        struct { uint16_t magic, ref; } b = { SI_CAL_MAGIC, *refclk };
        PY25Q16_WriteBuffer(SI_CAL_ADDR, &b, sizeof(b), false);
        gSiRef = *refclk;
    }
    if (!gSiOn) {
#ifdef ENABLE_FMRADIO_EMBEDDED
        if (gFmRadioMode)
            FM_TurnOff();
#endif
        if (!SI4732_PowerUp(1, K10_PROTO_SiRefclk()))
            return 1;
        gSiOn = true;
        AUDIO_AudioPathOn();
        gEnableSpeaker = true;
    } else if (refclk) {
        SI4732_SetProperty(0x0201, K10_PROTO_SiRefclk());
    }
    return SI4732_Tune(hz / 10u) ? 0 : 1;
}

bool K10_PROTO_SiRsq(uint8_t *rssi, uint8_t *snr)
{
    return gSiOn && SI4732_Rsq(rssi, snr);
}

bool K10_PROTO_SiActive(void) { return gSiOn; }

void K10_PROTO_SiStop(void)
{
    if (!gSiOn)
        return;
    gSiOn = false;
    SI4732_PowerDown();
    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    gUpdateStatus = true;
}
