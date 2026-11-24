/* UV-K10 Pro BLE link. Stock: power on = BK4829 GPIO5 + PB10/PB11 AF4 with
 * pull-up (0x8018994 / 0x801ab38), USART3 115200, RX by DMA; power off returns
 * PB10 to an input. Here the link carries the same K5 programming protocol as
 * USB/UART (app/uart.c, UART_PORT_BLE) plus a throughput test compatible with
 * uv-k10pro/bletest/ble_rate.py:
 *   phone -> radio  "R<n>\n"  stream 32 B packets at n B/s (0 = stop)
 *                   "E<x>\n"  echo the line back
 *   radio -> phone  55 AA seq16 27 B (seq+i) sum8        data
 *                   55 AB tx32 rx32 ovr16 rate16 up16 err16 ... sum8, once a second
 * The radio sends nothing on its own until the phone sent a test line, so a
 * plain protocol client never sees test packets. */

#include <string.h>
#include "driver/k10_ble.h"
#include "driver/bk4819.h"
#include "misc.h"
#include "py32f071_ll_bus.h"
#include "py32f071_ll_dma.h"
#include "py32f071_ll_gpio.h"
#include "py32f071_ll_rcc.h"
#include "py32f071_ll_system.h"
#include "py32f071_ll_usart.h"

#define BLE_DMA LL_DMA_CHANNEL_6

uint8_t BLE_DMA_Buffer[256];

static bool     gOn;
static uint8_t  gRd;                 /* test-line parser read index */
static char     gLine[24];
static uint8_t  gLineLen;
static bool     gTestArmed;
static uint16_t gRate, gSeq, gErr, gTick;
static uint32_t gCredit, gTx, gRxCount, gUp;

static void pins(bool af)
{
    LL_GPIO_InitTypeDef g;
    LL_GPIO_StructInit(&g);
    g.Pin = LL_GPIO_PIN_10 | LL_GPIO_PIN_11;
    g.Mode = af ? LL_GPIO_MODE_ALTERNATE : LL_GPIO_MODE_INPUT;
    g.Alternate = LL_GPIO_AF4_USART3;
    g.Speed = LL_GPIO_SPEED_FREQ_HIGH;
    g.OutputType = LL_GPIO_OUTPUT_PUSHPULL;
    g.Pull = LL_GPIO_PULL_UP;
    LL_GPIO_Init(GPIOB, &g);
}

void K10_BLE_SetEnabled(bool on)
{
    if (on == gOn)
        return;
    gOn = on;
    if (on) {
        K10_BlePower(true);
        LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_USART3);
        LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1);
        LL_APB1_GRP2_EnableClock(LL_APB1_GRP2_PERIPH_SYSCFG);
        pins(true);

        LL_DMA_DisableChannel(DMA1, BLE_DMA);
        LL_DMA_InitTypeDef d;
        LL_DMA_StructInit(&d);
        d.Direction = LL_DMA_DIRECTION_PERIPH_TO_MEMORY;
        d.Mode = LL_DMA_MODE_CIRCULAR;
        d.PeriphOrM2MSrcAddress = LL_USART_DMA_GetRegAddr(USART3);
        d.PeriphOrM2MSrcIncMode = LL_DMA_PERIPH_NOINCREMENT;
        d.PeriphOrM2MSrcDataSize = LL_DMA_PDATAALIGN_BYTE;
        d.MemoryOrM2MDstAddress = (uint32_t)BLE_DMA_Buffer;
        d.MemoryOrM2MDstDataSize = LL_DMA_MDATAALIGN_BYTE;
        d.MemoryOrM2MDstIncMode = LL_DMA_MEMORY_INCREMENT;
        d.NbData = sizeof(BLE_DMA_Buffer);
        d.Priority = LL_DMA_PRIORITY_MEDIUM;
        LL_DMA_Init(DMA1, BLE_DMA, &d);
        LL_SYSCFG_SetDMARemap(DMA1, BLE_DMA, LL_SYSCFG_DMA_MAP_USART3_RD);

        LL_APB1_GRP1_ForceReset(LL_APB1_GRP1_PERIPH_USART3);
        LL_APB1_GRP1_ReleaseReset(LL_APB1_GRP1_PERIPH_USART3);
        LL_USART_InitTypeDef u;
        LL_USART_StructInit(&u);
        u.BaudRate = 115200;
        u.TransferDirection = LL_USART_DIRECTION_TX_RX;
        LL_USART_Init(USART3, &u);
        LL_USART_EnableDMAReq_RX(USART3);
        LL_DMA_EnableChannel(DMA1, BLE_DMA);
        LL_USART_Enable(USART3);

        gRd = (uint8_t)K10_BLE_RxPos();
        gLineLen = 0;
        gTestArmed = false;
        gRate = 0;
    } else {
        LL_USART_Disable(USART3);
        LL_DMA_DisableChannel(DMA1, BLE_DMA);
        pins(false);
        K10_BlePower(false);
    }
}

bool K10_BLE_IsEnabled(void)
{
    return gOn;
}

uint16_t K10_BLE_RxPos(void)
{
    return (uint16_t)(sizeof(BLE_DMA_Buffer) - LL_DMA_GetDataLength(DMA1, BLE_DMA)) & 0xFFu;
}

void K10_BLE_Send(const void *p, uint32_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    if (!gOn)
        return;
    while (n--) {
        uint32_t t = 20000;
        while (!LL_USART_IsActiveFlag_TXE(USART3) && --t) {}
        if (!t)
            return;
        LL_USART_TransmitData8(USART3, *b++);
        gTx++;
    }
}

static void test_line(void)
{
    gLine[gLineLen] = 0;
    if (gLine[0] == 'R') {
        uint32_t v = 0;
        bool ok = gLineLen > 1;
        for (uint8_t i = 1; i < gLineLen; i++) {
            if (gLine[i] < '0' || gLine[i] > '9') { ok = false; break; }
            v = v * 10 + (uint32_t)(gLine[i] - '0');
        }
        if (ok && v <= 20000) { gRate = (uint16_t)v; gCredit = 0; gTestArmed = true; }
        else gErr++;
    } else if (gLine[0] == 'E') {
        gTestArmed = true;
        K10_BLE_Send(gLine, gLineLen);
        K10_BLE_Send("\n", 1);
    }
}

void K10_BLE_Service10ms(void)
{
    K10_BLE_SetEnabled(gSetting_k10_ble);
    if (!gOn)
        return;

    /* ASCII test lines (the protocol parser skips everything that is not AB CD) */
    const uint8_t wr = (uint8_t)K10_BLE_RxPos();
    while (gRd != wr) {
        const char c = (char)BLE_DMA_Buffer[gRd++];
        gRxCount++;
        if (c == '\n' || c == '\r') {
            if (gLineLen && (gLine[0] == 'R' || gLine[0] == 'E'))
                test_line();
            gLineLen = 0;
        } else if (gLineLen < sizeof(gLine) - 1) {
            gLine[gLineLen++] = c;
        } else {
            gLineLen = 0;
        }
    }

    if (!gTestArmed)
        return;

    if (++gTick >= 100) {               /* status packet once a second */
        gTick = 0;
        gUp++;
        uint8_t s[32] = { 0x55, 0xAB };
        memcpy(s + 2, &gTx, 4);
        memcpy(s + 6, &gRxCount, 4);
        const uint16_t ovr = 0;
        memcpy(s + 10, &ovr, 2);
        memcpy(s + 12, &gRate, 2);
        memcpy(s + 14, &gUp, 2);
        memcpy(s + 16, &gErr, 2);
        uint8_t sum = 0;
        for (int i = 0; i < 31; i++) sum += s[i];
        s[31] = sum;
        K10_BLE_Send(s, 32);
    }

    gCredit += (uint32_t)gRate * 10u;   /* milli-bytes per 10 ms tick */
    if (gCredit > 128000u) gCredit = 128000u;
    while (gRate && gCredit >= 32000u) {
        gCredit -= 32000u;
        uint8_t pkt[32] = { 0x55, 0xAA, (uint8_t)gSeq, (uint8_t)(gSeq >> 8) };
        uint8_t sum = (uint8_t)(0x55 + 0xAA + pkt[2] + pkt[3]);
        for (int i = 4; i < 31; i++) { pkt[i] = (uint8_t)(gSeq + i); sum += pkt[i]; }
        pkt[31] = sum;
        K10_BLE_Send(pkt, 32);
        gSeq++;
    }
}

void K10_BLE_Diag(uint32_t out[10])
{
    out[0] = gOn | (gTestArmed << 1) | ((uint32_t)gLineLen << 8);
    out[1] = gRxCount;
    out[2] = gTx;
    out[3] = K10_BLE_RxPos() | ((uint32_t)gRd << 16);
    out[4] = USART3->SR;
    out[5] = USART3->CR1 | (USART3->CR3 << 16);
    out[6] = USART3->BRR;
    out[7] = DMA1_Channel6->CCR | (DMA1_Channel6->CNDTR << 16);
    out[8] = GPIOB->MODER;
    out[9] = GPIOB->AFR[1];
}
