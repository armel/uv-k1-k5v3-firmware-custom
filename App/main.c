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

#include <stdint.h>
#include <string.h>
#include <stdio.h>     // NULL

#include "audio.h"
#include "board.h"
#ifdef ENABLE_K10
#include "app/k10_clock.h"
#include "driver/k10_dualboot.h"
#include "driver/keyboard.h"
#endif
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG
    #include "app/rxtx_log.h"
#endif
#include "misc.h"
#include "radio.h"
#include "settings.h"
#include "version.h"
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_INFO
    #include "stack_usage.h"
#endif

#ifdef ENABLE_FEAT_F4HWN
    #ifdef ENABLE_FMRADIO
        #include "app/action.h"
        #include "ui/ui.h"
    #endif
    #ifdef ENABLE_SPECTRUM
        #include "app/spectrum.h"
    #endif
    #include "app/chFrScanner.h"
#endif

#include "app/app.h"
#include "app/dtmf.h"

#include "driver/backlight.h"
#include "driver/bk4819.h"
#include "driver/gpio.h"
#include "driver/system.h"
#include "driver/systick.h"
#include "driver/py25q16.h"
#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
    #include "driver/mb_flash.h"
    #include "ui/multiboot.h"
#endif
#ifdef ENABLE_FEAT_F4HWN_FW_ASSETS
    #include "fw_assets.h"
#endif
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    #include "apps/app_menu.h"
    #include "apps/app_overlay.h"
#endif
#ifdef ENABLE_UART
    #include "driver/uart.h"
#endif
#ifdef ENABLE_USB
#include "driver/vcp.h"
#endif
#include "helper/battery.h"
#include "helper/boot.h"

#include "ui/lock.h"
#include "ui/welcome.h"
#include "ui/menu.h"

#include "external/printf/printf.h"

void _putchar(__attribute__((unused)) char c)
{

#ifdef ENABLE_UART
    UART_Send((uint8_t *)&c, 1);
#endif

}

void Main(void)
{
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_INFO
    STACK_WatermarkInit();
#endif
    SYSTICK_Init();
    BOARD_Init();

#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
    /* Resolve the active settings bank BEFORE any EEPROM/settings access
     * below. This also adopts a normally-flashed firmware as slot 0 (discreet
     * self-backup) when the running image isn't the slot the marker points to.
     * Calibration stays shared regardless of the selected bank. */
    PY25Q16_SetBankBase(MB_BankBase(MB_BootResolveState()));
#endif
#ifdef ENABLE_FEAT_F4HWN_FW_ASSETS
    /* Fonts and menu texts come from the asset zone of the running slot.
     * Screens drawn before this point (multiboot backup / state error) are
     * blank: the assets of a freshly flashed firmware are written by UV Studio
     * once it runs. */
    FW_ASSETS_Init(MB_GetRunningSlot());
#endif

    boot_counter_10ms = 250;   // 2.5 sec

#ifdef ENABLE_UART
    UART_Init();
    UART_Send(UART_Version, strlen(UART_Version));
#endif
#ifdef ENABLE_USB
    VCP_Init();
#endif

    // Not implementing authentic device checks

    memset(gDTMF_String, '-', sizeof(gDTMF_String));
    gDTMF_String[sizeof(gDTMF_String) - 1] = 0;

    BK4819_Init();

    BOARD_ADC_GetBatteryInfo(&gBatteryCurrentVoltage, &gBatteryCurrent);

#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT_HOT_CFG
    SETTINGS_InitEEPROM(false);
#else
    SETTINGS_InitEEPROM();
#endif

#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG
    RXTX_LOG_Init();
#endif

    #ifdef ENABLE_FEAT_F4HWN
        gDW = gEeprom.DUAL_WATCH;
        gCB = gEeprom.CROSS_BAND_RX_TX;
    #endif

    SETTINGS_LoadCalibration();
#ifdef ENABLE_K10
    K10_Clock_Init();
#endif

    RADIO_ConfigureChannel(0, VFO_CONFIGURE_RELOAD);
    RADIO_ConfigureChannel(1, VFO_CONFIGURE_RELOAD);

    RADIO_SelectVfos();

    RADIO_SetupRegisters(true);

    for (unsigned int i = 0; i < ARRAY_SIZE(gBatteryVoltages); i++)
        BOARD_ADC_GetBatteryInfo(&gBatteryVoltages[i], &gBatteryCurrent);

    BATTERY_GetReadings(false);

#ifdef ENABLE_K10
    {
        bool ptt0 = GPIO_IsPttPressed();
        KEY_Code_t k0 = KEYBOARD_Poll();
        SYSTEM_DelayMs(20);
        bool ptt1 = GPIO_IsPttPressed();
        KEY_Code_t k1 = KEYBOARD_Poll();
        if (!ptt0 && !ptt1 && k0 == KEY_MENU && k1 == KEY_MENU)
        {
            K10_DualBoot_BootMenu();
        }
    }
#endif

    BOOT_Mode_t  BootMode = BOOT_GetMode();

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    /* Settle a run cut by switching the radio off inside an app now, before a
     * boot mode or the multiboot selector: its config is committed, and the
     * app starts again at the end of the boot, unless a key or PTT is held
     * (EXIT, or a boot mode). */
    const bool    AppKeyHeld    = KEYBOARD_Poll() != KEY_INVALID || GPIO_IsPttPressed();
    const uint8_t AppResumeSlot = APP_ResumeOverlay();
#endif

#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
    /* Run before the welcome screen and the normal application UI. EXIT from
     * the selector simply resumes this boot as if no special mode was held. */
    if (BootMode == BOOT_MODE_MULTIBOOT)
    {
        BOOT_ProcessMode(BootMode);
        BootMode = BOOT_MODE_NORMAL;
    }
#endif

#ifdef ENABLE_FEAT_F4HWN_RESCUE_OPS
    if (BootMode == BOOT_MODE_RESCUE_OPS)
    {
        gEeprom.MENU_LOCK = !gEeprom.MENU_LOCK;
        SETTINGS_SaveSettings();
    }

    /*
    if(gEeprom.MENU_LOCK == true) // Force Main Only
    {
        gEeprom.DUAL_WATCH = 0;
        gEeprom.CROSS_BAND_RX_TX = 0;
        //gFlagReconfigureVfos = true;
        //gUpdateStatus        = true;
    }
    */
#endif

#ifdef ENABLE_FEAT_F4HWN_RESCUE_OPS
    if (BootMode == BOOT_MODE_F_LOCK && gEeprom.MENU_LOCK == true)
    {
        BootMode = BOOT_MODE_NORMAL;
    }
#endif

    if (BootMode == BOOT_MODE_F_LOCK)
    {

        gF_LOCK = true;            // flag to say include the hidden menu items
        #ifdef ENABLE_FEAT_F4HWN
            gEeprom.KEY_LOCK = 0;
            SETTINGS_SaveSettings();
            #ifdef ENABLE_FEAT_F4HWN_MENU_CAT
                gMenuLevel    = MENU_LEVEL_ITEMS;
                gMenuCategory = CAT_ALL;
            #endif
            gMenuCursor = UI_MENU_GetMenuIdx(FIRST_HIDDEN_MENU_ITEM);
            gSubMenuSelection = gSetting_F_LOCK;
        #endif
    }

    // build the current menu view (Etape 1: vue = All, identite)
    UI_MENU_BuildView();

    // wait for user to release all butts before moving on
    if (GPIO_IsPttPressed() ||
         KEYBOARD_Poll() != KEY_INVALID ||
         BootMode != BOOT_MODE_NORMAL)
    {   // keys are pressed
        UI_DisplayReleaseKeys();
        BACKLIGHT_TurnOn();

        // 500ms
        for (int i = 0; i < 50;)
        {
            i = (!GPIO_IsPttPressed() && KEYBOARD_Poll() == KEY_INVALID) ? i + 1 : 0;
            SYSTEM_DelayMs(10);
        }
        gKeyReading0 = KEY_INVALID;
        gKeyReading1 = KEY_INVALID;
        gDebounceCounter = 0;
    }

    if (!gChargingWithTypeC && gBatteryDisplayLevel == 0)
    {
        FUNCTION_Select(FUNCTION_POWER_SAVE);

        if (gEeprom.BACKLIGHT_TIME < 61) // backlight is not set to be always on
            BACKLIGHT_TurnOff();    // turn the backlight OFF
        else
            BACKLIGHT_TurnOn();     // turn the backlight ON

        gReducedService = true;
    }
    else
    {
        UI_DisplayWelcome();

        BACKLIGHT_TurnOn();

#ifdef ENABLE_FEAT_F4HWN
        if (gEeprom.POWER_ON_DISPLAY_MODE != POWER_ON_DISPLAY_MODE_NONE && gEeprom.POWER_ON_DISPLAY_MODE != POWER_ON_DISPLAY_MODE_SOUND)
#else
        if (gEeprom.POWER_ON_DISPLAY_MODE != POWER_ON_DISPLAY_MODE_NONE)
#endif
        {   // 2.55 second boot-up screen
            while (boot_counter_10ms > 0)
            {
                if (KEYBOARD_Poll() != KEY_INVALID)
                {   // halt boot beeps
                    boot_counter_10ms = 0;
                    break;
                }
            }
            RADIO_SetupRegisters(true);
        }

#ifdef ENABLE_PWRON_PASSWORD
        if (gEeprom.POWER_ON_PASSWORD < 1000000)
        {
            bIsInLockScreen = true;
            UI_DisplayLock();
            bIsInLockScreen = false;

            // 500ms
            for (int i = 0; i < 50;)
            {
                i = (GPIO_CheckBit(&GPIOC->DATA, GPIOC_PIN_PTT) && KEYBOARD_Poll() == KEY_INVALID) ? i + 1 : 0;
                SYSTEM_DelayMs(10);
            }
            gKeyReading0 = KEY_INVALID;
            gKeyReading1 = KEY_INVALID;
            gDebounceCounter = 0;
        }
#endif

        BOOT_ProcessMode(BootMode);

        if (gEeprom.AUTO_KEYPAD_LOCK && !gEeprom.KEY_LOCK)
            gKeyLockCountdown = gEeprom.AUTO_KEYPAD_LOCK * 30; // 15 seconds step

        // GPIO_ClearBit(&GPIOA->DATA, GPIOA_PIN_VOICE_0);

        gUpdateStatus = true;

#ifdef ENABLE_VOICE
        {
            uint16_t Channel;

            AUDIO_SetVoiceID(0, VOICE_ID_WELCOME);

            Channel = gEeprom.ScreenChannel[gEeprom.TX_VFO];
            if (IS_MR_CHANNEL(Channel))
            {
                AUDIO_SetVoiceID(1, VOICE_ID_CHANNEL_MODE);
                AUDIO_SetDigitVoice(2, Channel + 1);
            }
            else if (IS_FREQ_CHANNEL(Channel))
                AUDIO_SetVoiceID(1, VOICE_ID_FREQUENCY_MODE);

            AUDIO_PlaySingleVoice(0);
        }
#endif

#ifdef ENABLE_NOAA
        RADIO_ConfigureNOAA();
#endif
    }

    #ifdef ENABLE_FEAT_F4HWN_RESUME_STATE
        if (gEeprom.CURRENT_STATE == 2 || gEeprom.CURRENT_STATE == 5)
            CHFRSCANNER_ScanRange();

        switch (gEeprom.CURRENT_STATE) {
            case 1:
                gEeprom.SCAN_LIST_DEFAULT = gEeprom.CURRENT_LIST;
                CHFRSCANNER_Start(true, SCAN_FWD);
                break;

            case 2:
                CHFRSCANNER_Start(true, SCAN_FWD);
                break;

            #ifdef ENABLE_FMRADIO
                case 3:
                    ACTION_FM();
                    GUI_SelectNextDisplay(gRequestDisplayScreen);
                    break;
            #endif

            #ifdef ENABLE_SPECTRUM
                case 4:
                case 5:
                    APP_RunSpectrum();
                    break;
            #endif

            default:
                // No action for CURRENT_STATE == 0 or other unexpected values
                break;
        }
    #endif

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    // Back into the overlay app the radio was switched off in. Not on a new
    // firmware whose assets are not written yet: UV Studio, which writes them
    // right after the flash, waits for the main loop to answer it, and the
    // app would draw blank text.
    if (AppResumeSlot < APP_SLOT_COUNT && !AppKeyHeld && !gReducedService
#ifdef ENABLE_FEAT_F4HWN_FW_ASSETS
        && FW_ASSETS_IsValid()
#endif
       )
    {
        // From the Apps menu, as if launched there: its EXIT comes back to it
        APP_MenuOpen(AppResumeSlot);
        gUpdateStatus  = true;
        gUpdateDisplay = true;
    }
#endif

    while (true) {
        APP_Update();

        if (gNextTimeslice) {

            APP_TimeSlice10ms();

            if (gNextTimeslice_500ms) {
                APP_TimeSlice500ms();
            }
        }
    }
}
