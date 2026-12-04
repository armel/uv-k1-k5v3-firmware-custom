/* Copyright 2025 muzkr https://github.com/muzkr
 * Copyright 2023 Dual Tachyon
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

#include <string.h>

#ifdef ENABLE_FMRADIO
    #include "app/fm.h"
#endif
#include "board.h"
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    #include "apps/app_overlay.h"
#endif
#include "py32f071_ll_bus.h"
#include "py32f071_ll_gpio.h"
#include "py32f071_ll_rcc.h"
#include "py32f071_ll_adc.h"
#include "driver/voice.h"
#include "driver/backlight.h"
#ifdef ENABLE_FMRADIO
    #include "driver/bk1080.h"
#endif

#include "driver/crc.h"
#include "driver/py25q16.h"
#include "driver/flash.h"
#include "driver/gpio.h"
#include "driver/system.h"
#include "driver/st7565.h"
#ifdef ENABLE_K10
#include "driver/bk4819.h"
#include "py32f071_ll_tim.h"
#include "py32f071_ll_exti.h"
#include "app/k10_aprs_af.h"
#include "py32f071_ll_pwr.h"
#endif
#include "frequencies.h"
#include "helper/battery.h"
#include "misc.h"
#include "settings.h"
#if defined(ENABLE_OVERLAY)
    #include "sram-overlay.h"
#endif

#if defined(ENABLE_OVERLAY)
    void BOARD_FLASH_Init(void)
    {
        FLASH_Init(FLASH_READ_MODE_1_CYCLE);
        FLASH_ConfigureTrimValues();
        SYSTEM_ConfigureClocks();

        overlay_FLASH_MainClock       = 48000000;
        overlay_FLASH_ClockMultiplier = 48;

        FLASH_Init(FLASH_READ_MODE_2_CYCLE);
    }
#endif

#ifdef ENABLE_K10
/* UV-K10 Pro GPIO map (stock 8.02.16, see the K10 analysis report §3.2):
 *   keypad rows (in, pull-up): PB15 PB14 PB13 PB12 PA8
 *   keypad cols (out):         PF8 PB4 PB3 PA14
 *   PTT PC13 (in), power switch PB7 (in, low = off)
 *   LCD: SPI1 PA5/PA7, CS PB2, A0 PF2      backlight PA13
 *   BK4829: SCK PF5, SDA PF6, CS PF9       BK1080/Si4732 I2C: PB8/PB9
 *   speaker amplifier PA6                  SPI flash CS PA3
 *   RGB LED: red PB6, green PA15, blue PB5, active high */
void BOARD_GPIO_Init(void)
{
    LL_IOP_GRP1_EnableClock(
        LL_IOP_GRP1_PERIPH_GPIOA   //
        | LL_IOP_GRP1_PERIPH_GPIOB //
        | LL_IOP_GRP1_PERIPH_GPIOC //
        | LL_IOP_GRP1_PERIPH_GPIOF //
    );

    LL_GPIO_InitTypeDef InitStruct;
    LL_GPIO_StructInit(&InitStruct);
    InitStruct.OutputType = LL_GPIO_OUTPUT_PUSHPULL;
    InitStruct.Speed = LL_GPIO_SPEED_FREQ_VERY_HIGH;

    // Backlight dark first (PA13 leaves SWD here)
    LL_GPIO_ResetOutputPin(GPIOA, LL_GPIO_PIN_13);
    InitStruct.Mode = LL_GPIO_MODE_OUTPUT;
    InitStruct.Pull = LL_GPIO_PULL_NO;
    InitStruct.Pin = LL_GPIO_PIN_13;
    LL_GPIO_Init(GPIOA, &InitStruct);

    // ---- inputs ----
    InitStruct.Mode = LL_GPIO_MODE_INPUT;
    InitStruct.Pull = LL_GPIO_PULL_UP;

    // Keypad rows PB15:12 + PA8
    InitStruct.Pin = LL_GPIO_PIN_15 | LL_GPIO_PIN_14 | LL_GPIO_PIN_13 | LL_GPIO_PIN_12;
    LL_GPIO_Init(GPIOB, &InitStruct);
    InitStruct.Pin = LL_GPIO_PIN_8;
    LL_GPIO_Init(GPIOA, &InitStruct);

    // PTT PC13
    InitStruct.Pin = LL_GPIO_PIN_13;
    LL_GPIO_Init(GPIOC, &InitStruct);

    // Power switch PB7: high = on. Stock boot code uses a pull-down (0x8019866)
    InitStruct.Pull = LL_GPIO_PULL_DOWN;
    InitStruct.Pin = LL_GPIO_PIN_7;
    LL_GPIO_Init(GPIOB, &InitStruct);

    // ---- outputs ----
    LL_GPIO_SetOutputPin(GPIOF, LL_GPIO_PIN_2); // LCD A0
    LL_GPIO_SetOutputPin(GPIOB, LL_GPIO_PIN_2); // LCD CS
    LL_GPIO_SetOutputPin(GPIOF, LL_GPIO_PIN_8); // keypad cols idle high
    LL_GPIO_SetOutputPin(GPIOB, LL_GPIO_PIN_4 | LL_GPIO_PIN_3);
    LL_GPIO_SetOutputPin(GPIOA, LL_GPIO_PIN_14);
    LL_GPIO_ResetOutputPin(GPIOA, LL_GPIO_PIN_6); // amplifier off
    LL_GPIO_ResetOutputPin(GPIOA, LL_GPIO_PIN_15); // RGB green off
    LL_GPIO_ResetOutputPin(GPIOB, LL_GPIO_PIN_6 | LL_GPIO_PIN_5); // RGB red/blue off

    InitStruct.Mode = LL_GPIO_MODE_OUTPUT;

    // PA15 RGB green, PA14 keypad col, PA6 amplifier, PA3 SPI flash CS
    InitStruct.Pin = LL_GPIO_PIN_15 | LL_GPIO_PIN_14 | LL_GPIO_PIN_6 | LL_GPIO_PIN_3;
    LL_GPIO_Init(GPIOA, &InitStruct);

    // PB6/PB5 RGB red/blue (stock drives them as TIM1_CH3/TIM3_CH2 PWM,
    // on/off here), PB4/PB3 keypad cols, PB2 LCD CS
    InitStruct.Pin = LL_GPIO_PIN_6 | LL_GPIO_PIN_5 | LL_GPIO_PIN_4 | LL_GPIO_PIN_3 | LL_GPIO_PIN_2;
    LL_GPIO_Init(GPIOB, &InitStruct);

#ifdef ENABLE_FMRADIO
    // BK1080 / Si4732 I2C: PB8 SCL, PB9 SDA
    InitStruct.Pin = LL_GPIO_PIN_9 | LL_GPIO_PIN_8;
    LL_GPIO_Init(GPIOB, &InitStruct);
    /* slow edges: at VERY_HIGH the SCL edges ring and the Si4732 counts extra
     * clocks (multi-byte reads fall to 0xFF mid-transfer); pull-up on SDA */
    LL_GPIO_SetPinSpeed(GPIOB, LL_GPIO_PIN_9 | LL_GPIO_PIN_8, LL_GPIO_SPEED_FREQ_LOW);
    LL_GPIO_SetPinPull(GPIOB, LL_GPIO_PIN_9, LL_GPIO_PULL_UP);
#endif

    // PF9 BK4829 CS, PF8 keypad col, PF6/PF5 BK4829 SDA/SCK, PF2 LCD A0
    InitStruct.Pin = LL_GPIO_PIN_9 | LL_GPIO_PIN_8 | LL_GPIO_PIN_6 | LL_GPIO_PIN_5 | LL_GPIO_PIN_2;
    LL_GPIO_Init(GPIOF, &InitStruct);
}
#else
void BOARD_GPIO_Init(void)
{
    LL_IOP_GRP1_EnableClock(
        LL_IOP_GRP1_PERIPH_GPIOA   //
        | LL_IOP_GRP1_PERIPH_GPIOB //
        | LL_IOP_GRP1_PERIPH_GPIOC //
        | LL_IOP_GRP1_PERIPH_GPIOF //
    );

    LL_GPIO_InitTypeDef InitStruct;
    LL_GPIO_StructInit(&InitStruct);
    InitStruct.OutputType = LL_GPIO_OUTPUT_PUSHPULL;
    InitStruct.Speed = LL_GPIO_SPEED_FREQ_VERY_HIGH;

    /* Keep the backlight dark from the first possible GPIO write.  Its pin can
     * otherwise float while the rest of the board GPIOs are being configured. */
    LL_GPIO_ResetOutputPin(GPIOF, LL_GPIO_PIN_8);
    InitStruct.Mode = LL_GPIO_MODE_OUTPUT;
    InitStruct.Pull = LL_GPIO_PULL_NO;
    InitStruct.Pin = LL_GPIO_PIN_8;
    LL_GPIO_Init(GPIOF, &InitStruct);

    InitStruct.Pull = LL_GPIO_PULL_UP;

    // ---------------------
    // Input pins

    InitStruct.Mode = LL_GPIO_MODE_INPUT;

    // Keypad rows: PB15:12
    InitStruct.Pin = LL_GPIO_PIN_15 | LL_GPIO_PIN_14 | LL_GPIO_PIN_13 | LL_GPIO_PIN_12;
    LL_GPIO_Init(GPIOB, &InitStruct);

    // PTT: PB10
    InitStruct.Pin = LL_GPIO_PIN_10;
    LL_GPIO_Init(GPIOB, &InitStruct);

    // -----------------------
    //  Output pins

    LL_GPIO_SetOutputPin(GPIOA, LL_GPIO_PIN_6); // LCD A0
    LL_GPIO_SetOutputPin(GPIOB, LL_GPIO_PIN_2); // LCD CS

    InitStruct.Mode = LL_GPIO_MODE_OUTPUT;

    // Keypad cols: PB6:3
    InitStruct.Pin = LL_GPIO_PIN_6 | LL_GPIO_PIN_5 | LL_GPIO_PIN_4 | LL_GPIO_PIN_3;
    LL_GPIO_Init(GPIOB, &InitStruct);

    // Audio PA: PA8
    // LCD A0: PA6
    // SPI flash CS: PA3
    InitStruct.Pin = LL_GPIO_PIN_8 | LL_GPIO_PIN_6 | LL_GPIO_PIN_3;
    LL_GPIO_Init(GPIOA, &InitStruct);

    // BK4819 SCK: B8
    // BK4819 SDA: B9
    // LCD CS: PB2
    InitStruct.Pin = LL_GPIO_PIN_9 | LL_GPIO_PIN_8 | LL_GPIO_PIN_2;
    LL_GPIO_Init(GPIOB, &InitStruct);

    // TODO: conditional compile per ENABLE_FLASHLIGHT
    // Flashlight: PC13
    InitStruct.Pin = LL_GPIO_PIN_13;
    LL_GPIO_Init(GPIOC, &InitStruct);

#ifdef ENABLE_FMRADIO
    // BK1080 SCK: PF5
    // BK1080 SDA: PF6
    InitStruct.Pin = LL_GPIO_PIN_6 | LL_GPIO_PIN_5;
    LL_GPIO_Init(GPIOF, &InitStruct);
#endif

    // BK4819 CS: PF9
    InitStruct.Pin = LL_GPIO_PIN_9;
    LL_GPIO_Init(GPIOF, &InitStruct);

#ifndef ENABLE_SWD
    // A14:13
    InitStruct.Pin = LL_GPIO_PIN_14 | LL_GPIO_PIN_13;
    LL_GPIO_Init(GPIOA, &InitStruct);
#endif // ENABLE_SWD
}
#endif // ENABLE_K10

void BOARD_ADC_Init(void)
{
    LL_IOP_GRP1_EnableClock(LL_IOP_GRP1_PERIPH_GPIOB);
    LL_GPIO_SetPinMode(GPIOB, LL_GPIO_PIN_0 | LL_GPIO_PIN_1, LL_GPIO_MODE_ANALOG);

    LL_APB1_GRP2_EnableClock(LL_APB1_GRP2_PERIPH_ADC1);
    LL_RCC_SetADCClockSource(LL_RCC_ADC_CLKSOURCE_PCLK_DIV4);

    LL_ADC_SetCommonPathInternalCh(ADC1_COMMON, LL_ADC_PATH_INTERNAL_NONE);
    LL_ADC_SetResolution(ADC1, LL_ADC_RESOLUTION_12B);
    LL_ADC_SetDataAlignment(ADC1, LL_ADC_DATA_ALIGN_RIGHT);
    LL_ADC_SetSequencersScanMode(ADC1, LL_ADC_SEQ_SCAN_DISABLE);
    LL_ADC_REG_SetTriggerSource(ADC1, LL_ADC_REG_TRIG_SOFTWARE);
    LL_ADC_REG_SetContinuousMode(ADC1, LL_ADC_REG_CONV_SINGLE);
    LL_ADC_REG_SetDMATransfer(ADC1, LL_ADC_REG_DMA_TRANSFER_NONE);
    LL_ADC_REG_SetSequencerLength(ADC1, LL_ADC_REG_SEQ_SCAN_DISABLE);
    LL_ADC_REG_SetSequencerDiscont(ADC1, LL_ADC_REG_SEQ_DISCONT_DISABLE);
    LL_ADC_REG_SetSequencerDiscont(ADC1, LL_ADC_REG_SEQ_DISCONT_DISABLE);
    LL_ADC_REG_SetSequencerRanks(ADC1, LL_ADC_REG_RANK_1, LL_ADC_CHANNEL_8);
    LL_ADC_SetChannelSamplingTime(ADC1, LL_ADC_CHANNEL_8, LL_ADC_SAMPLINGTIME_41CYCLES_5);

    LL_ADC_StartCalibration(ADC1);
    while (LL_ADC_IsCalibrationOnGoing(ADC1))
        ;

    LL_ADC_Enable(ADC1);
}

void BOARD_ADC_GetBatteryInfo(uint16_t *pVoltage, uint16_t *pCurrent)
{
#ifdef ENABLE_K10
    if (K10_AF_IsOn()) {          /* APRS sampling owns the regular group */
        *pVoltage = K10_AF_ReadBattery();
        *pCurrent = 0;
        return;
    }
#endif
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    /* An overlay app may hold the ADC on PA4 (RX audio capture): the battery
     * channel back for this conversion, whoever asks for it. */
    const bool capture = APP_AfCaptureYieldAdc();
#endif
    LL_ADC_REG_StartConversionSWStart(ADC1);
    while (!LL_ADC_IsActiveFlag_EOS(ADC1))
        ;
    LL_ADC_ClearFlag_JEOS(ADC1);

    *pVoltage = LL_ADC_REG_ReadConversionData12(ADC1);
    *pCurrent = 0;
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    if (capture)
        APP_AfCaptureResumeAdc();
#endif
}

#ifdef ENABLE_K10
/* ---- UV-K10 Pro soft power switch ----
 * The K10 power switch does not cut the MCU supply: PB7 reads it (high = on).
 * Stock firmware powers "off" by shutting everything down and sleeping until
 * the switch comes back, then resets (0x80189e0 / 0x801ac54). The reset matters:
 * it is what lets the bootloader see PTT held at power-on (flash mode). Any
 * firmware that ignores PB7 can only be reset by pulling the battery. */
static volatile uint8_t gK10OffTicks;   /* consecutive 10 ms "switch off" reads, from SysTick */

static bool K10_PowerSwitchOn(void)
{
    return GPIO_IsInputPinSet(GPIO_PIN_POWER_SW);
}

void BOARD_K10_PowerOff(void)
{
    /* No interrupts from here on (delays poll SysTick->VAL, WFE wakes on the
     * EXTI event regardless). Otherwise the SysTick fallback below could enter
     * this function again after the SPI clocks are off and spin there forever. */
    __disable_irq();

    GPIO_ResetOutputPin(GPIO_PIN_BACKLIGHT);
    GPIO_ResetOutputPin(GPIO_PIN_AUDIO_PATH);   /* amplifier */
    LL_GPIO_ResetOutputPin(GPIOA, LL_GPIO_PIN_15);                 /* RGB off */
    LL_GPIO_ResetOutputPin(GPIOB, LL_GPIO_PIN_6 | LL_GPIO_PIN_5);
    K10_AllGpioOff();                           /* RX/PA/LNA/BLE/GPS off */
    BK4819_Sleep();
    ST7565_FillScreen(0x00);
#ifdef ENABLE_FEAT_F4HWN_SLEEP
    ST7565_ShutDown();
#endif

    /* Stock 0x80189e0 sends nothing to the LCD or the SPI flash here: it holds
     * the peripherals and GPIOA/C/F in reset and turns port B into inputs, so
     * the MCU drives no line. Any pin left high (chip selects, SPI/I2C clocks,
     * keypad columns) or pulled up can feed the switched-off chips through
     * their input protection all the time the radio is "off". */
    LL_AHB1_GRP1_ForceReset(LL_AHB1_GRP1_PERIPH_DMA1);
    /* whole APB (also what an overlay app may have left running, e.g. DAC)
     * except the clock: RTC, PWR, SYSCFG and the debug block */
    LL_APB1_GRP1_ForceReset(~(RCC_APBENR1_RTCAPBEN | RCC_APBENR1_PWREN));
    LL_APB1_GRP2_ForceReset(~(RCC_APBENR2_SYSCFGEN | RCC_APBENR2_DBGEN));

    /* Every pin analog without pull, except: the lamp and amplifier enables
     * stay driven low, PB7 stays the switch input. PC14/PC15 (RTC crystal)
     * are not touched. MODER: 0 input, 1 output, 3 analog. */
    #define K10_OUT(n) (2u << ((n) * 2u))       /* 3 -> 1 */
    GPIOA->PUPDR = 0;
    GPIOA->MODER = 0xFFFFFFFFu & ~(K10_OUT(6) | K10_OUT(13) | K10_OUT(15));
    GPIOB->PUPDR = 2u << (7 * 2);               /* PB7 pull-down */
    GPIOB->MODER = 0xFFFFFFFFu & ~(K10_OUT(5) | K10_OUT(6) | (3u << (7 * 2)));
    LL_GPIO_SetPinPull(GPIOC, LL_GPIO_PIN_13, LL_GPIO_PULL_NO);
    LL_GPIO_SetPinMode(GPIOC, LL_GPIO_PIN_13, LL_GPIO_MODE_ANALOG);
    GPIOF->PUPDR = 0;
    GPIOF->MODER = 0xFFFFFFFFu;
    #undef K10_OUT

    /* STOP mode until PB7 rises, as stock (low-power regulator, SLEEPDEEP, WFE
     * on EXTI line 7 event). After each wake-up the switch must read "on" 7
     * times 10 ms apart, then restart through the bootloader (where PTT selects
     * flash mode). */
    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_PWR);
    LL_APB1_GRP2_EnableClock(LL_APB1_GRP2_PERIPH_SYSCFG);
    LL_EXTI_SetEXTISource(LL_EXTI_CONFIG_PORTB, LL_EXTI_CONFIG_LINE7);
    LL_EXTI_EnableRisingTrig(LL_EXTI_LINE_7);
    LL_EXTI_DisableIT(LL_EXTI_LINE_7);
    LL_EXTI_EnableEvent(LL_EXTI_LINE_7);

    for (;;) {
        uint8_t on = 0;
        while (on < 7 && K10_PowerSwitchOn()) {
            on++;
            SYSTEM_DelayMs(10);
        }
        if (on == 7)
            NVIC_SystemReset();

        LL_EXTI_ClearFlag(LL_EXTI_LINE_7);
        if (K10_PowerSwitchOn())
            continue;                                /* rose before the event was armed */

        SysTick->CTRL &= ~SysTick_CTRL_ENABLE_Msk;
        PWR->CR1 |= PWR_CR1_LPR | PWR_CR1_VOS;       /* low-power regulator + VOS in STOP */
        SCB->SCR |= SCB_SCR_SLEEPDEEP_Msk;
        __SEV();
        __WFE();                                     /* clears the event just set */
        __WFE();                                     /* STOP until the PB7 edge */
        SCB->SCR &= ~SCB_SCR_SLEEPDEEP_Msk;
        SysTick->CTRL |= SysTick_CTRL_ENABLE_Msk;
    }
}

/* Main loop, every 10 ms: the normal place to power off. */
void BOARD_K10_PowerPoll10ms(void)
{
    if (gK10OffTicks >= 7)
        BOARD_K10_PowerOff();
}

/* SysTick ISR, every 10 ms. Screens with their own loops (spectrum, scanners,
 * apps) do not run APP_TimeSlice10ms; if the main loop has not acted 300 ms
 * after the switch went off, power off from here. BOARD_K10_PowerOff only uses
 * busy-wait delays (SysTick VAL polling), so it is safe in this context and
 * never returns (it ends in a reset). */
void BOARD_K10_PowerTick10ms(void)
{
    if (K10_PowerSwitchOn()) {
        gK10OffTicks = 0;
        return;
    }
    if (gK10OffTicks < 255)
        gK10OffTicks++;
    if (gK10OffTicks >= 7 + 30)
        BOARD_K10_PowerOff();
}
#endif

void BOARD_Init(void)
{
    BOARD_GPIO_Init();
    /* Blank and initialise the LCD as soon as its GPIOs are available. */
    ST7565_Init();
    BACKLIGHT_InitHardware();
#ifdef ENABLE_K10
    /* Powered with the switch off (battery inserted, or reset while off):
     * stay off until it is switched on. */
    for (uint8_t i = 0; i < 7 && !K10_PowerSwitchOn(); i++) {
        SYSTEM_DelayMs(1);
        if (i == 6)
            BOARD_K10_PowerOff();
    }
#endif
    BOARD_ADC_Init();
#ifdef ENABLE_VOICE
    VOICE_Init();
#endif
    PY25Q16_Init();
#ifdef ENABLE_FMRADIO
    BK1080_Init0();
#endif

#if defined(ENABLE_UART) || defined(ENABLED_AIRCOPY)
    CRC_Init();
#endif

}
