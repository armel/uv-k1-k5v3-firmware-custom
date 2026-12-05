/* UV-K10 Pro BLE link. Stock: power on = BK4829 GPIO5 + PB10/PB11 AF4 with
 * pull-up (0x8018994 / 0x801ab38), USART3 115200, RX by DMA; power off returns
 * PB10 to an input. The link carries the K5 / K10 programming protocol
 * (app/uart.c, UART_PORT_BLE).
 *
 * Two kinds of module firmware:
 *  - stock: 115200, what we send has to be paced (Q / G below) and may get lost;
 *  - ours (radio/uv-k10-phy6235, README "protocol"): asked with 0x0330 after the
 *    module started. It answers 0x0331 and the link goes to 500000 with numbered,
 *    acknowledged frames A5 type seq len .. crc16. Stock does not answer.
 * The fast link is served from the 10 ms system tick interrupt, so it goes on
 * while the display is drawn, flash is written or an overlay app runs. */

#include <string.h>
#include "driver/k10_ble.h"
#include "driver/bk4819.h"
#include "misc.h"
#include "app/k10_stream.h"
#include "py32f071_ll_bus.h"
#include "py32f071_ll_dma.h"
#include "py32f071_ll_gpio.h"
#include "py32f071_ll_rcc.h"
#include "py32f071_ll_system.h"
#include "py32f071_ll_usart.h"

#define BLE_DMA LL_DMA_CHANNEL_6

uint8_t BLE_DMA_Buffer[256];

static bool     gOn;
static bool     gBleLinked;
static bool     gNameDue;
static uint8_t  gRd;                 /* module event parser read index */

/* ---- fast link ---- */
#define FAST_BRR   96u                      /* 48 MHz / 500000 */
#define FAST_DMA   LL_DMA_CHANNEL_3         /* USART3 TX */
#define FT_DATA    0x01u
#define FT_PING    0x02u
#define FT_RX      0x81u
#define FT_STATUS  0x82u
static uint8_t  sRaw[256] __attribute__((aligned(4)));   /* DMA target in the fast mode */
static uint8_t  sRawRd, sWr;                /* sWr: write index into BLE_DMA_Buffer, filled by software */
static volatile bool sFast;
static uint8_t  sAsk, sSwitch;              /* main loop countdowns: ask for / switch to the fast mode */
static uint16_t sSilent;                    /* ticks without a good frame from the module */
static uint8_t  sAcked, sOutN, sOutAge, sIdle, sFlags;
static uint8_t *sOut[2];                    /* unacknowledged frames, oldest first; NULL = contents gone */
static uint8_t  sCtl[STREAM_SLOT];          /* protocol bytes in a frame of their own */
static bool     sCtlBusy, sResend;
static uint8_t  sSmall[6];

static uint8_t  gPend[400];                 /* stock mode: records len16 + payload; fast: raw bytes for the phone */
static uint16_t gPendLen;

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
        gPendLen = 0;
        sAsk = sSwitch = 0;
        gBleLinked = gNameDue = false;
    } else {
        sFast = false;
        LL_DMA_DisableChannel(DMA1, FAST_DMA);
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
    if (sFast)
        return sWr;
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
static uint8_t  gRxQuiet10ms = 255;
static uint8_t  gTxGap10ms = 255;       /* since the last frame: the module forwards ~16 frames/s */
#define TX_GAP_10MS 7u
#define gQuietTicks 3u

static void frame_now(const void *payload, uint16_t n);

/* fast mode: bytes for the phone, cut into frames by the tick */
static void queue_bytes(const void *p, uint16_t n)
{
    memcpy(gPend + gPendLen, p, n);
    gPendLen = (uint16_t)(gPendLen + n);
}

void K10_BLE_SendFrame(const void *payload, uint16_t n)
{
    if (sFast) {
        const uint16_t crc = K10_BLE_Crc8408((const uint8_t *)payload, n);
        const uint8_t hdr[4] = { 0xAB, 0xCD, (uint8_t)n, (uint8_t)(n >> 8) };
        const uint8_t ftr[4] = { (uint8_t)crc, (uint8_t)(crc >> 8), 0xDC, 0xBA };
        __disable_irq();
        if (gPendLen + n + 8u <= sizeof(gPend)) {   /* full: drop (the phone retries) */
            queue_bytes(hdr, 4);
            queue_bytes(payload, n);
            queue_bytes(ftr, 4);
        }
        __enable_irq();
        return;
    }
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

bool K10_BLE_Linked(void) { return gOn && gBleLinked; }   /* module off = not linked */

static void module_byte(uint8_t b)
{
    if (gMfLen == 0 && b != 0xAB) return;
    if (gMfLen == 1 && b != 0xCD) { gMfLen = (b == 0xAB) ? 1 : 0; return; }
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
    else if (id == 0x0331 && n >= 5 && gMf[8] == 0)
        sSwitch = 2;                    /* fast mode granted, the module has switched */
    else if (id == 0x0323 && n >= 5) {
        const bool l = gMf[8] != 0;
        if (l != gBleLinked)
            gUpdateStatus = true;       /* status bar: BT icon inverted while linked */
        gBleLinked = l;
        sAsk = l ? 0 : 25;              /* a phone was faster than the request: again when it has gone */
    }
}

/* ---- fast link: everything below runs in the system tick interrupt ---- */

/* Modbus CRC-16, the one the module has in ROM */
static uint16_t crc16_byte(uint16_t c, uint8_t b)
{
    c ^= b;
    for (uint8_t i = 0; i < 8; i++)
        c = (c & 1u) ? (uint16_t)((c >> 1) ^ 0xA001u) : (uint16_t)(c >> 1);
    return c;
}

static bool tx_idle(void)
{
    return !LL_DMA_IsEnabledChannel(DMA1, FAST_DMA) || LL_DMA_GetDataLength(DMA1, FAST_DMA) == 0;
}

static void tx_start(uint8_t *f, uint8_t type, uint8_t seq, uint8_t len)
{
    f[0] = 0xA5;
    f[1] = type;
    f[2] = seq;
    f[3] = len;
    uint16_t c = 0xFFFF;
    for (uint8_t i = 0; i < len + 3u; i++)
        c = crc16_byte(c, f[1u + i]);
    f[len + 4u] = (uint8_t)c;
    f[len + 5u] = (uint8_t)(c >> 8);
    LL_DMA_DisableChannel(DMA1, FAST_DMA);
    LL_DMA_SetMemoryAddress(DMA1, FAST_DMA, (uint32_t)f);
    LL_DMA_SetDataLength(DMA1, FAST_DMA, len + 6u);
    LL_DMA_EnableChannel(DMA1, FAST_DMA);
    sIdle = 0;
}

static void tx_data(uint8_t i)
{
    uint8_t *f = sOut[i];
    /* contents gone (K10_BLE_ForgetAudio): an empty frame keeps the numbers going */
    tx_start(f ? f : sSmall, FT_DATA, (uint8_t)(sAcked + 1u + i), f == NULL ? 0 : f == sCtl ? f[3] : STREAM_PAYLOAD);
    sOutAge = 0;
}

static void acknowledge(uint8_t seq)
{
    uint8_t n = (uint8_t)(seq - sAcked);
    if (n == 0 || n > sOutN)
        return;
    sAcked = seq;
    while (n--) {
        if (sOut[0] == sCtl)
            sCtlBusy = false;
        else if (sOut[0])
            K10_STREAM_Done();
        sOut[0] = sOut[1];
        sOutN--;
        sOutAge = 0;
    }
}

static void fast_frame(uint8_t type, uint8_t pos, uint8_t n)
{
    sSilent = 0;
    if (type == FT_RX) {
        while (n--)
            BLE_DMA_Buffer[sWr++] = sRaw[pos++];
    } else if (type == FT_STATUS && n == 10) {
        const uint8_t flags = sRaw[(uint8_t)(pos + 1u)];
        acknowledge(sRaw[pos]);
        /* no progress, the module is not waiting for the air: it did not get it */
        if (sOutN && !(flags & 4u) && sOutAge >= 3u)
            sResend = true;
        sFlags = flags;
    }
}

static void fast_rx(void)
{
    const uint8_t wr = (uint8_t)(sizeof(sRaw) - LL_DMA_GetDataLength(DMA1, BLE_DMA));
    for (uint8_t i = 0; i < 20u; i++)       /* the counter moves before the byte is in memory */
        __NOP();
    for (;;) {
        const uint8_t avail = (uint8_t)(wr - sRawRd);
        if (avail < 6u)
            return;
        const uint8_t n = sRaw[(uint8_t)(sRawRd + 3u)];
        if (sRaw[sRawRd] == 0xA5 && n <= 244u) {
            if (avail < n + 6u)
                return;
            uint16_t c = 0xFFFF;
            for (uint8_t i = 0; i < n + 3u; i++)
                c = crc16_byte(c, sRaw[(uint8_t)(sRawRd + 1u + i)]);
            if (c == (uint16_t)(sRaw[(uint8_t)(sRawRd + 4u + n)] | sRaw[(uint8_t)(sRawRd + 5u + n)] << 8)) {
                fast_frame(sRaw[(uint8_t)(sRawRd + 1u)], (uint8_t)(sRawRd + 4u), n);
                sRawRd = (uint8_t)(sRawRd + n + 6u);
                continue;
            }
        }
        sRawRd++;
    }
}

void K10_BLE_Isr10ms(void)
{
    if (!sFast)
        return;
    if (sSilent < 0xFFFFu)
        sSilent++;
    if (sOutAge < 255u)
        sOutAge++;
    if (sIdle < 255u)
        sIdle++;
    fast_rx();
    if (!tx_idle())
        return;
    if (sResend && sOutN) {                 /* repeat from the oldest, one per tick */
        static uint8_t i;
        if (i >= sOutN)
            i = 0;
        tx_data(i);
        if (++i >= sOutN) {
            i = 0;
            sResend = false;
        }
        return;
    }
    sResend = false;
    if (sOutN < 2u) {
        uint8_t *f = NULL;
        if (gPendLen && !sCtlBusy) {        /* answers go before audio */
            const uint8_t n = (uint8_t)(gPendLen > STREAM_PAYLOAD ? STREAM_PAYLOAD : gPendLen);
            memcpy(sCtl + 4, gPend, n);
            sCtl[3] = n;
            gPendLen = (uint16_t)(gPendLen - n);
            memmove(gPend, gPend + n, gPendLen);
            sCtlBusy = true;
            f = sCtl;
        } else {
            f = K10_STREAM_Frame((uint8_t)(sOutN && sOut[0] != sCtl && sOut[0] != NULL ? 1u : 0u));
        }
        if (f) {
            sOut[sOutN] = f;
            tx_data(sOutN++);
            return;
        }
    }
    if (sIdle >= 50u)
        tx_start(sSmall, FT_PING, 0, 0);
}

/* the audio buffers are taken away or the stream ends */
void K10_BLE_ForgetAudio(void)
{
    if (!sFast)
        return;
    for (uint32_t t = 200000u; t; t--) {    /* a frame on its way takes up to 4 ms */
        __disable_irq();
        if (tx_idle() || t == 1u) {
            for (uint8_t i = 0; i < 2u; i++)
                if (sOut[i] != sCtl)
                    sOut[i] = NULL;
            t = 1u;
        }
        __enable_irq();
    }
}

bool K10_BLE_Fast(void)
{
    return gOn && sFast;
}

static void fast_start(void)
{
    LL_USART_Disable(USART3);
    LL_DMA_DisableChannel(DMA1, BLE_DMA);
    USART3->BRR = FAST_BRR;
    LL_DMA_SetMemoryAddress(DMA1, BLE_DMA, (uint32_t)sRaw);
    LL_DMA_SetDataLength(DMA1, BLE_DMA, sizeof(sRaw));
    LL_DMA_EnableChannel(DMA1, BLE_DMA);

    LL_DMA_InitTypeDef d;
    LL_DMA_StructInit(&d);
    d.Direction = LL_DMA_DIRECTION_MEMORY_TO_PERIPH;
    d.PeriphOrM2MSrcAddress = LL_USART_DMA_GetRegAddr(USART3);
    d.PeriphOrM2MSrcIncMode = LL_DMA_PERIPH_NOINCREMENT;
    d.PeriphOrM2MSrcDataSize = LL_DMA_PDATAALIGN_BYTE;
    d.MemoryOrM2MDstIncMode = LL_DMA_MEMORY_INCREMENT;
    d.MemoryOrM2MDstDataSize = LL_DMA_MDATAALIGN_BYTE;
    d.Priority = LL_DMA_PRIORITY_MEDIUM;
    LL_DMA_DisableChannel(DMA1, FAST_DMA);
    LL_DMA_Init(DMA1, FAST_DMA, &d);
    LL_SYSCFG_SetDMARemap(DMA1, FAST_DMA, LL_SYSCFG_DMA_MAP_USART3_WR);
    LL_USART_EnableDMAReq_TX(USART3);
    LL_USART_Enable(USART3);

    sWr = gRd;                              /* the command parser goes on where it is */
    sRawRd = sAcked = sOutN = sOutAge = sFlags = 0;
    sCtlBusy = sResend = false;
    sSilent = 0;
    sIdle = 50;                             /* a ping at once */
    gPendLen = 0;
    sFast = true;
}

void K10_BLE_Service10ms(void)
{
    static uint8_t pause;                   /* 500 ms without power resets the module */
    if (!gOn && pause) {
        pause--;
        return;
    }
#ifdef ENABLE_FEAT_F4HWN_SLEEP
    K10_BLE_SetEnabled(gSetting_k10_ble && !gWakeUp);
#else
    K10_BLE_SetEnabled(gSetting_k10_ble);
#endif
    if (!gOn)
        return;

    if (sFast) {
        gRd = sWr;
        const bool l = sFlags & 1u;
        if (l != gBleLinked)
            gUpdateStatus = true;
        gBleLinked = l;
        if (sSilent > 300u)                 /* the module restarted or fell back: start it again */
        {
            K10_BLE_SetEnabled(false);
            pause = 50;
        }
        return;
    }

    /* module events (the command parser in app/uart.c reads the same ring) */
    const uint8_t wr = (uint8_t)K10_BLE_RxPos();
    while (gRd != wr) {
        gRxQuiet10ms = 0;
        module_byte(BLE_DMA_Buffer[gRd++]);
    }

    if (sSwitch && --sSwitch == 0) {
        fast_start();
        return;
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
        sAsk = 25;
    }
    if (sAsk && --sAsk == 0) {
        static const uint8_t ask[9] = { 0x30, 0x03, 5, 0, 1, 0x20, 0xA1, 0x07, 0 };   /* 500000 */
        K10_BLE_SendFrame(ask, sizeof(ask));
    }
}
