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
uint8_t  gK10BleRaw[128];            /* first 128 bytes after enable/clear, raw */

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

/* The BLE module (PhyPlus) only forwards MCU data framed like stock does
 * (0x801aaf0): AB CD len16 payload crc16 DC BA, CRC-16 poly 0x8408 (reflected,
 * init 0xFFFF, inverted) over the payload. Unframed bytes are dropped. */
uint16_t K10_BLE_Crc8408(const uint8_t *p, uint16_t n)
{
    uint16_t c = 0xFFFF;
    while (n--) {
        c ^= *p++;
        for (uint8_t i = 0; i < 8; i++)
            c = (c & 1) ? (uint16_t)((c >> 1) ^ 0x8408) : (uint16_t)(c >> 1);
    }
    return (uint16_t)~c;
}

/* Replies are held until the link has been quiet for 30 ms: the module drops
 * MCU bytes that arrive while it is still handling the phone's write (the
 * echo / handshake answers went missing, spontaneous frames got through). */
static uint8_t  gPend[400];
static uint16_t gPendLen;
static uint8_t  gRxQuiet10ms = 255;
static uint8_t  gTxGap10ms = 255;       /* since the last frame: the module forwards ~16 frames/s */
static uint8_t  gGapTicks = 7, gQuietTicks = 3;   /* tunable: 'G<n>' / 'Q<n>' test lines */
#define TX_GAP_10MS gGapTicks

static void frame_now(const void *payload, uint16_t n);

void K10_BLE_SendFrame(const void *payload, uint16_t n)
{
    if ((uint8_t)K10_BLE_RxPos() != gRd)
        gRxQuiet10ms = 0;               /* bytes the 10 ms parser has not seen yet */
    if (gRxQuiet10ms >= gQuietTicks && gPendLen == 0 && gTxGap10ms >= TX_GAP_10MS) {
        frame_now(payload, n);
        gTxGap10ms = 0;
        return;
    }
    if (gPendLen + n + 2u > sizeof(gPend))
        return;                         /* full: drop (the phone retries) */
    gPend[gPendLen++] = (uint8_t)n;
    gPend[gPendLen++] = (uint8_t)(n >> 8);
    memcpy(gPend + gPendLen, payload, n);
    gPendLen += n;
}

static void pend_flush(void)
{   /* one frame per call: the caller paces them */
    if (gPendLen < 2u)
        return;
    const uint16_t n = (uint16_t)(gPend[0] | (gPend[1] << 8));
    frame_now(gPend + 2, n);
    gTxGap10ms = 0;
    gPendLen = (uint16_t)(gPendLen - 2u - n);
    memmove(gPend, gPend + 2 + n, gPendLen);
}

static void frame_now(const void *payload, uint16_t n)
{
    const uint16_t crc = K10_BLE_Crc8408((const uint8_t *)payload, n);
    const uint8_t hdr[4] = { 0xAB, 0xCD, (uint8_t)n, (uint8_t)(n >> 8) };
    const uint8_t ftr[4] = { (uint8_t)crc, (uint8_t)(crc >> 8), 0xDC, 0xBA };
    K10_BLE_Send(hdr, 4);
    K10_BLE_Send(payload, n);
    K10_BLE_Send(ftr, 4);
}

/* module -> MCU frames (plain, same envelope): 0x0320 = module info (16 B
 * version, 6 B address) at power-up, answered with 0x0321 + 16 B name like
 * stock (0x8002c20); 0x0323 = link state (1 connected / 0 not). */
static uint8_t  gMf[40];
static uint8_t  gMfLen;
static bool     gBleLinked;
static bool     gNameDue;

bool K10_BLE_Linked(void) { return gOn && gBleLinked; }   /* module off = not linked */

static void module_byte(uint8_t b)
{
    if (gMfLen == 0 && b != 0xAB) return;
    if (gMfLen == 1 && b != 0xCD) { gMfLen = (b == 0xAB) ? 1 : 0; return; }
    if (gMfLen == 1) {                  /* AB CD: a programming frame or a module event: */
        gTestArmed = false;             /* stop the throughput-test stream / status packets */
        gRate = 0;
    }
    if (gMfLen >= sizeof(gMf)) { gMfLen = 0; return; }
    gMf[gMfLen++] = b;
    if (gMfLen < 4) return;
    const uint16_t n = (uint16_t)(gMf[2] | (gMf[3] << 8));
    if (n > sizeof(gMf) - 8) { gMfLen = 0; return; }
    if (gMfLen < n + 8u) return;
    gMfLen = 0;
    if (gMf[n + 6] != 0xDC || gMf[n + 7] != 0xBA) return;
    if (K10_BLE_Crc8408(gMf + 4, n) != (uint16_t)(gMf[n + 4] | (gMf[n + 5] << 8))) return;
    const uint16_t id = (uint16_t)(gMf[4] | (gMf[5] << 8));
    if (id == 0x0320)
        gNameDue = true;
    else if (id == 0x0323 && n >= 5) {
        const bool l = gMf[8] != 0;
        if (l != gBleLinked)
            gUpdateStatus = true;       /* status bar: BT icon inverted while linked */
        gBleLinked = l;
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
    } else if (gLine[0] == 'Q' || gLine[0] == 'G') {
        uint32_t v = 0;
        for (uint8_t i = 1; i < gLineLen && gLine[i] >= '0' && gLine[i] <= '9'; i++)
            v = v * 10u + (uint32_t)(gLine[i] - '0');
        if (v > 0 && v < 100) {
            if (gLine[0] == 'Q') gQuietTicks = (uint8_t)v; else gGapTicks = (uint8_t)v;
        }
        gLine[gLineLen] = '\n';
        K10_BLE_SendFrame(gLine, (uint16_t)(gLineLen + 1u));
    } else if (gLine[0] == 'E') {
        gTestArmed = true;
        gLine[gLineLen] = '\n';
        K10_BLE_SendFrame(gLine, (uint16_t)(gLineLen + 1u));
    }
}

void K10_BLE_Service10ms(void)
{
#ifdef ENABLE_FEAT_F4HWN_SLEEP
    K10_BLE_SetEnabled(gSetting_k10_ble && !gWakeUp);
#else
    K10_BLE_SetEnabled(gSetting_k10_ble);
#endif
    if (!gOn)
        return;

    /* ASCII test lines (the protocol parser skips everything that is not AB CD) */
    const uint8_t wr = (uint8_t)K10_BLE_RxPos();
    while (gRd != wr) {
        const char c = (char)BLE_DMA_Buffer[gRd++];
        if (gRxCount < sizeof(gK10BleRaw))
            gK10BleRaw[gRxCount] = (uint8_t)c;
        gRxCount++;
        gRxQuiet10ms = 0;
        module_byte((uint8_t)c);
        if (c == 0)
            continue;               /* the module emits 0x00 runs around (dis)connects */
        if ((uint8_t)c < 0x20 && c != '\n' && c != '\r') {
            gLineLen = 0;           /* binary (module frames): not a test line */
            continue;
        }
        if ((uint8_t)c >= 0x7F) {
            gLineLen = 0;
            continue;
        }
        if (c == '\n' || c == '\r') {
            if (gLineLen && (gLine[0] == 'R' || gLine[0] == 'E' || gLine[0] == 'Q' || gLine[0] == 'G'))
                test_line();
            gLineLen = 0;
        } else if (gLineLen < sizeof(gLine) - 1) {
            gLine[gLineLen++] = c;
        } else {
            gLineLen = 0;
        }
    }

    if (gRxQuiet10ms < 255)
        gRxQuiet10ms++;
    if (gTxGap10ms < 255)
        gTxGap10ms++;
    if (gPendLen && gRxQuiet10ms >= gQuietTicks && gTxGap10ms >= TX_GAP_10MS)
        pend_flush();

    if (gNameDue) {                     /* stock answers 0x0320 with the advertised name */
        gNameDue = false;
        uint8_t m[24] = { 0x21, 0x03, 20, 0 };
        memcpy(m + 4, "UV-K10Pro-F4HWN", 15);
        K10_BLE_SendFrame(m, sizeof(m));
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
        K10_BLE_SendFrame(s, 32);
    }

    /* data packets are batched, up to 5 x 32 B per frame and one frame per
     * 50 ms at most: the module disconnected at ~31 frames/s (1000 B/s in
     * 40 B frames), stock sends ~148 B frames */
    static uint8_t batch[160];
    static uint8_t nb, age;
    gCredit += (uint32_t)gRate * 10u;   /* milli-bytes per 10 ms tick */
    if (gCredit > 256000u) gCredit = 256000u;
    while (gRate && gCredit >= 32000u && nb < 5) {
        gCredit -= 32000u;
        uint8_t *pkt = batch + nb * 32u;
        pkt[0] = 0x55; pkt[1] = 0xAA; pkt[2] = (uint8_t)gSeq; pkt[3] = (uint8_t)(gSeq >> 8);
        uint8_t sum = (uint8_t)(0x55 + 0xAA + pkt[2] + pkt[3]);
        for (int i = 4; i < 31; i++) { pkt[i] = (uint8_t)(gSeq + i); sum += pkt[i]; }
        pkt[31] = sum;
        gSeq++;
        nb++;
    }
    if (nb && (nb == 5 || ++age >= 5) && gPendLen == 0) {
        K10_BLE_SendFrame(batch, (uint16_t)(nb * 32u));
        nb = 0;
        age = 0;
    }
    if (!gRate) { nb = 0; age = 0; }
}

void K10_BLE_Diag(uint32_t out[18])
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
    out[10] = RCC->CR;
    out[11] = RCC->ICSCR;
    out[13] = RTC->CNTL | (RTC->CNTH << 16);   /* clock check */
    out[12] = RCC->BDCR;
    /* the 16 most recently received bytes */
    const uint8_t w = (uint8_t)K10_BLE_RxPos();
    uint8_t *o = (uint8_t *)&out[14];
    for (uint8_t i = 0; i < 16; i++)
        o[i] = BLE_DMA_Buffer[(uint8_t)(w - 16u + i)];
}

/* serial 0x07B2: try another USART3 divider (baud = 48 MHz / brr), clear counters */
void K10_BLE_SetBrr(uint16_t brr)
{
    if (!gOn || brr < 16u)
        return;
    LL_USART_Disable(USART3);
    USART3->BRR = brr;
    LL_USART_Enable(USART3);
    memset(BLE_DMA_Buffer, 0x55, sizeof(BLE_DMA_Buffer));
    gRxCount = 0;
    gLineLen = 0;
    memset(gK10BleRaw, 0xEE, sizeof(gK10BleRaw));
}
