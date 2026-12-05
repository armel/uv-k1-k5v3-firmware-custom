/* UV-K10 Pro APRS receive audio: PB1 = ADC channel 9 (stock 8.02.16 samples it
 * with TIM15 + DMA at 9.6 kHz while squelch is open). Here TIM3 TRGO triggers
 * the ADC regular group at 13.2 kHz and DMA channel 1 fills 2 x 64 samples; the
 * half / full interrupts feed the demodulator (k10_aprs_rx.c, the K1 r80
 * decoder, tuned for 13.2 kHz). The chain only runs while squelch is open, as
 * stock does; the battery shares the regular group and is read by pausing TIM3
 * (K10_AF_ReadBattery). Same structure as the K1 APRS branch app/aprs_af.c,
 * without the PA4 DAC bias (PB1 is biased by the K10 hardware). */

#include "app/k10_aprs_af.h"
#include "app/k10_aprs_rx.h"
#include "app/k10_stream.h"
#include "board.h"
#include "py32f071_ll_adc.h"
#include "py32f071_ll_bus.h"
#include "py32f071_ll_dma.h"
#include "py32f071_ll_system.h"
#include "py32f071_ll_tim.h"

#define AF_N      64u
#define AF_TIM    TIM3                  /* free on the K10 port (RGB LED is plain GPIO) */
#define AF_DMA_CH LL_DMA_CHANNEL_1      /* 2 USART1, 4/5 SPI flash, 6 BLE, 7 backlight */
#define AF_FS     13200u
#define AF_ARR    (48000000u / AF_FS)   /* 3636 -> 13.2013 kHz */

static uint16_t      af_buf[2 * AF_N];
static volatile bool af_on;
static uint16_t      af_last_left;
static uint8_t       af_stuck;

void DMA1_Channel1_IRQHandler(void)
{
    if (LL_DMA_IsActiveFlag_HT1(DMA1)) {
        LL_DMA_ClearFlag_HT1(DMA1);
        ARX_Block(af_buf, AF_N);
        K10_STREAM_Block(af_buf, 0);
    }
    if (LL_DMA_IsActiveFlag_TC1(DMA1)) {
        LL_DMA_ClearFlag_TC1(DMA1);
        ARX_Block(af_buf + AF_N, AF_N);
        K10_STREAM_Block(af_buf, AF_N);
    }
}

void K10_AF_Start(void)
{
    if (af_on)
        return;

    LL_ADC_SetChannelSamplingTime(ADC1, LL_ADC_CHANNEL_9, LL_ADC_SAMPLINGTIME_41CYCLES_5);
    LL_ADC_REG_SetSequencerRanks(ADC1, LL_ADC_REG_RANK_1, LL_ADC_CHANNEL_9);
    LL_ADC_REG_SetTriggerSource(ADC1, LL_ADC_REG_TRIG_EXT_TIM3_TRGO);
    LL_ADC_REG_SetDMATransfer(ADC1, LL_ADC_REG_DMA_TRANSFER_UNLIMITED);

    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1);
    LL_DMA_DisableChannel(DMA1, AF_DMA_CH);
    LL_SYSCFG_SetDMARemap(DMA1, AF_DMA_CH, LL_SYSCFG_DMA_MAP_ADC1);
    LL_DMA_InitTypeDef d;
    LL_DMA_StructInit(&d);
    d.Direction              = LL_DMA_DIRECTION_PERIPH_TO_MEMORY;
    d.Mode                   = LL_DMA_MODE_CIRCULAR;
    d.PeriphOrM2MSrcAddress  = (uint32_t)&ADC1->DR;
    d.PeriphOrM2MSrcIncMode  = LL_DMA_PERIPH_NOINCREMENT;
    d.PeriphOrM2MSrcDataSize = LL_DMA_PDATAALIGN_HALFWORD;
    d.MemoryOrM2MDstAddress  = (uint32_t)af_buf;
    d.MemoryOrM2MDstIncMode  = LL_DMA_MEMORY_INCREMENT;
    d.MemoryOrM2MDstDataSize = LL_DMA_MDATAALIGN_HALFWORD;
    d.NbData                 = 2u * AF_N;
    d.Priority               = LL_DMA_PRIORITY_MEDIUM;
    LL_DMA_Init(DMA1, AF_DMA_CH, &d);
    LL_DMA_ClearFlag_GI1(DMA1);
    LL_DMA_EnableIT_HT(DMA1, AF_DMA_CH);
    LL_DMA_EnableIT_TC(DMA1, AF_DMA_CH);
    NVIC_SetPriority(DMA1_Channel1_IRQn, 2);
    NVIC_EnableIRQ(DMA1_Channel1_IRQn);
    LL_DMA_EnableChannel(DMA1, AF_DMA_CH);

    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_TIM3);
    LL_TIM_DisableCounter(AF_TIM);
    LL_TIM_SetPrescaler(AF_TIM, 0);
    LL_TIM_SetAutoReload(AF_TIM, AF_ARR - 1u);
    LL_TIM_SetTriggerOutput(AF_TIM, LL_TIM_TRGO_UPDATE);
    LL_TIM_GenerateEvent_UPDATE(AF_TIM);
    ARX_Reset();
    K10_STREAM_Gap();
    LL_ADC_REG_StartConversionExtTrig(ADC1, LL_ADC_REG_TRIG_EXT_RISING);
    LL_TIM_EnableCounter(AF_TIM);
    af_last_left = 0xFFFFu;
    af_stuck = 0;
    af_on = true;
}

void K10_AF_Stop(void)
{
    if (!af_on)
        return;
    af_on = false;
    LL_TIM_DisableCounter(AF_TIM);
    NVIC_DisableIRQ(DMA1_Channel1_IRQn);
    LL_DMA_DisableChannel(DMA1, AF_DMA_CH);
    /* give the regular group back to the battery (as BOARD_ADC_Init) */
    LL_ADC_REG_SetDMATransfer(ADC1, LL_ADC_REG_DMA_TRANSFER_NONE);
    LL_ADC_REG_SetTriggerSource(ADC1, LL_ADC_REG_TRIG_SOFTWARE);
    LL_ADC_REG_SetSequencerRanks(ADC1, LL_ADC_REG_RANK_1, LL_ADC_CHANNEL_8);
}

bool K10_AF_IsOn(void)
{
    return af_on;
}

/* 10 ms watchdog: a stalled DMA (ADC hung) is recovered by resetting the ADC */
void K10_AF_Poll(void)
{
    if (!af_on)
        return;
    const uint16_t left = (uint16_t)LL_DMA_GetDataLength(DMA1, AF_DMA_CH);
    if (left != af_last_left) {
        af_last_left = left;
        af_stuck = 0;
        return;
    }
    if (++af_stuck >= 3) {
        K10_AF_Stop();
        LL_APB1_GRP2_ForceReset(LL_APB1_GRP2_PERIPH_ADC1);
        LL_APB1_GRP2_ReleaseReset(LL_APB1_GRP2_PERIPH_ADC1);
        BOARD_ADC_Init();
        K10_AF_Start();
    }
}

/* Battery while sampling: pause TIM3, one software conversion of channel 8,
 * then back to channel 9 / TIM3 / DMA (K1 r63 AF_ReadBattery). */
uint16_t K10_AF_ReadBattery(void)
{
    /* every reading stops the sample clock for some 20 us: seldom while the audio
     * goes to the phone (SSTV) */
    static uint16_t v;
    static uint8_t  skip;
    if (K10_STREAM_On() && v && skip) {
        skip--;
        return v;
    }
    skip = 40;
    __disable_irq();
    LL_TIM_DisableCounter(AF_TIM);
    __enable_irq();
    for (volatile uint16_t n = 0; n < 150u; n++)
        ;
    LL_ADC_REG_SetDMATransfer(ADC1, LL_ADC_REG_DMA_TRANSFER_NONE);
    LL_ADC_REG_SetTriggerSource(ADC1, LL_ADC_REG_TRIG_SOFTWARE);
    LL_ADC_REG_SetSequencerRanks(ADC1, LL_ADC_REG_RANK_1, LL_ADC_CHANNEL_8);
    LL_ADC_ClearFlag_EOS(ADC1);
    LL_ADC_REG_StartConversionSWStart(ADC1);
    for (uint16_t n = 0; !LL_ADC_IsActiveFlag_EOS(ADC1) && n < 2000u; n++)
        ;
    v = LL_ADC_REG_ReadConversionData12(ADC1);
    LL_ADC_REG_SetSequencerRanks(ADC1, LL_ADC_REG_RANK_1, LL_ADC_CHANNEL_9);
    LL_ADC_REG_SetTriggerSource(ADC1, LL_ADC_REG_TRIG_EXT_TIM3_TRGO);
    LL_ADC_REG_SetDMATransfer(ADC1, LL_ADC_REG_DMA_TRANSFER_UNLIMITED);
    LL_ADC_REG_StartConversionExtTrig(ADC1, LL_ADC_REG_TRIG_EXT_RISING);
    LL_TIM_EnableCounter(AF_TIM);
    return v;
}
