/* UV-K10 Pro:从 K1 APRS 分支(r80)原样搬来的解调器,输入改由 k10_aprs_af.c 从 PB1 采。
 *
 * 原注释:K1 自己从 PA4 解 APRS(r80 试验,docs/59)。
 *
 * 用户 2026-11-18:"K1 自己解 APRS,flash、内存够吗?""先出一个 3 个判决器的看看有多大"。
 * 算法照搬上游 Labs 的 APRS RX 小程序(App/apps/aprsrx,test/model_rx.py 的 Demod):
 * 带通(1625 Hz,Q 0.9)→ 1200 / 2200 Hz 各一对一个码元长的滑动相关器 → 两个音各自跟踪峰值(AGC)→
 * 3 个判决器(mark / space 权重 2:3、1:1、3:2)各带 DPLL、NRZI、HDLC、FCS,好帧再看是不是 UI 帧。
 * 不同的是采样率:小程序 9.6 kHz 忙等采,这里用 PA4 现成的 13.2 kHz(DMA 半块 64 个样本,在 DMA 中断里算)。
 * 13.2 kHz 下一个码元正好 11 个样本 = 1200 Hz 一个周期,2200 Hz 正好 6 个样本一个周期,正弦用单独的表。
 *
 * 中断里只解,好帧放进 pend(一帧),主循环(APRS_PollUart)取走记日志。3 个判决器解出同一帧时
 * 按长度 + FCS 在 1 秒内去重。 */
#include "app/k10_aprs_rx.h"

#ifdef ENABLE_K10

#include <string.h>

#define NB        11        /* 每码元样本数 = 1200 Hz 一个周期 */
#define NS        6         /* 2200 Hz 一个周期 */
#define BP_B0     4581      /* 带通 1625 Hz、Q 0.9,Q14(b2 = −b0,b1 = 0),13.2 kHz */
#define BP_A1     (-16889)
#define BP_A2     7222
#define AGC_ATT   5
#define AGC_DEC   10
#define PK_MIN    16
#define PLL_STEP  5958      /* 65536 / 11 */
#define PLL_CTR   35746     /* 跳变拉到码元中间再加半个样本 */
#define PLL_SHIFT 2
#define NSL       3
#define FRAME_MIN 18u
#define FCS_GOOD  0xF0B8u

static const int8_t cm[NB] = { 127, 107, 53, -18, -83, -122, -122, -83, -18, 53, 107 };
static const int8_t sm[NB] = { 0, 69, 116, 126, 96, 36, -36, -96, -126, -116, -69 };
static const int8_t cs[NS] = { 127, 64, -63, -127, -64, 64 };
static const int8_t ss[NS] = { 0, 110, 110, 0, -110, -110 };
static const uint8_t wa[NSL] = { 2, 1, 3 }, wb[NSL] = { 3, 1, 2 };

typedef struct {
    int32_t  dprev, phase;
    uint16_t n, crc;
    uint8_t  last, sr, ones, byte, nb, inframe;
    uint8_t  buf[ARX_MAX];
} sl_t;

static struct {
    int32_t  dc, x1, x2, y1, y2;
    int32_t  im, qm, is, qs, pm, ps;
    uint8_t  r, ks;
    int16_t  ring[NB][4];
} d;
static sl_t     sl[NSL];
static uint8_t  pend[ARX_MAX];
static volatile uint16_t pend_n;
static uint32_t now, last_t;
static uint16_t last_n, last_fcs;

void ARX_Reset(void)
{
    memset(&d, 0, sizeof(d));
    memset(sl, 0, sizeof(sl));
    d.dc = 2048 << 4;
    d.pm = d.ps = 64;
}

/* 一个 UI 帧:地址段结束(某个 SSID 字节位 0)之后是控制 0x03、PID 0xF0。连续解时噪声大约一天
 * 碰巧过一次 16 位 FCS,这一条把它挡掉 */
static bool is_ui(const uint8_t *f, uint16_t n)
{
    uint16_t end = (uint16_t)(n - 2u), e = 13;
    while (!(f[e] & 1u) && e + 7u < end)
        e += 7;
    return (f[e] & 1u) && e + 2u < end && f[e + 1] == 0x03u && f[e + 2] == 0xF0u;
}

static void accept(const sl_t *m)
{
    const uint16_t n = m->n, fcs = (uint16_t)(m->buf[n - 2] | (m->buf[n - 1] << 8));
    if (n == last_n && fcs == last_fcs && now - last_t < 13200u) {
        last_t = now;                   /* 别的判决器解出的同一帧 */
        return;
    }
    last_n = n; last_fcs = fcs; last_t = now;
    if (!pend_n) {
        memcpy(pend, m->buf, n);
        pend_n = n;
    }
}

__attribute__((noinline))
static void hdlc_bit(sl_t *m, uint8_t b)
{
    m->sr = (uint8_t)((m->sr >> 1) | (b << 7));
    if (m->sr == 0x7Eu) {
        if (m->inframe && m->n >= FRAME_MIN && m->crc == FCS_GOOD && is_ui(m->buf, m->n))
            accept(m);
        m->inframe = 1; m->n = 0; m->crc = 0xFFFFu;
        m->ones = m->byte = m->nb = 0;
        return;
    }
    if (b) {
        if (++m->ones > 6u) { m->ones = 7; m->inframe = 0; return; }   /* 中止 / 噪声 */
    } else {
        if (m->ones == 5u) { m->ones = 0; return; }                    /* 填充的 0 */
        m->ones = 0;
    }
    if (!m->inframe)
        return;
    m->byte |= (uint8_t)(b << m->nb);
    if (++m->nb == 8u) {
        if (m->n < ARX_MAX) {
            uint16_t c = m->crc ^ m->byte;                             /* CRC-16/X.25 */
            for (uint8_t i = 0; i < 8u; i++)
                c = (c & 1u) ? (uint16_t)((c >> 1) ^ 0x8408u) : (uint16_t)(c >> 1);
            m->crc = c;
            m->buf[m->n++] = m->byte;
        } else {
            m->inframe = 0;
        }
        m->byte = m->nb = 0;
    }
}

/* |(i, q)| ≈ max + 3/8 min;峰值跟踪(AGC) */
__attribute__((noinline))
static int32_t tone(int32_t i, int32_t q, int32_t *pk)
{
    if (i < 0) i = -i;
    if (q < 0) q = -q;
    if (i < q) { const int32_t t = i; i = q; q = t; }
    const int32_t mt = i + (q >> 2) + (q >> 3);
    int32_t p = *pk;
    p += mt > p ? (mt - p) >> AGC_ATT : -(p >> AGC_DEC);
    if (p < PK_MIN) p = PK_MIN;
    *pk = p;
    return mt;
}

void ARX_Block(const uint16_t *s, uint8_t cnt)
{
    while (cnt--) {
        const int32_t adc = *s++;
        d.dc += ((adc << 4) - d.dc) >> 6;
        const int32_t x = adc - (d.dc >> 4);
        const int32_t y = (BP_B0 * (x - d.x2) - BP_A1 * d.y1 - BP_A2 * d.y2) >> 14;
        d.x2 = d.x1; d.x1 = x; d.y2 = d.y1; d.y1 = y;

        int16_t *o = d.ring[d.r];
        int32_t p;
        p = (y * cm[d.r]) >> 8;  d.im += p - o[0]; o[0] = (int16_t)p;
        p = (y * sm[d.r]) >> 8;  d.qm += p - o[1]; o[1] = (int16_t)p;
        p = (y * cs[d.ks]) >> 8; d.is += p - o[2]; o[2] = (int16_t)p;
        p = (y * ss[d.ks]) >> 8; d.qs += p - o[3]; o[3] = (int16_t)p;
        if (++d.r >= NB) d.r = 0;
        if (++d.ks >= NS) d.ks = 0;

        const int32_t mm = tone(d.im, d.qm, &d.pm), ms = tone(d.is, d.qs, &d.ps);
        const int32_t a = mm * d.ps, b = ms * d.pm;
        now++;
        for (uint8_t k = 0; k < NSL; k++) {
            sl_t *m = &sl[k];
            const int32_t dd = a * wa[k] - b * wb[k];
            m->phase += PLL_STEP;
            if ((dd > 0) != (m->dprev > 0))
                m->phase += (PLL_CTR - m->phase) >> PLL_SHIFT;
            m->dprev = dd;
            if (m->phase >= 65536) {
                m->phase -= 65536;
                const uint8_t lv = dd > 0;
                hdlc_bit(m, lv == m->last);          /* NRZI:不变 = 1 */
                m->last = lv;
            }
        }
    }
}

uint16_t ARX_Pending(void)
{
    return pend_n;
}

const uint8_t *ARX_Frame(void)
{
    return pend;
}

void ARX_Release(void)
{
    pend_n = 0;
}

#endif
