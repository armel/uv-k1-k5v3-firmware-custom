/* K1 自己从 PA4 解 APRS(r80 试验),说明见 aprs_rx.c。 */
#ifndef APP_K10_APRS_RX_H
#define APP_K10_APRS_RX_H

#include <stdbool.h>
#include <stdint.h>

#define ARX_MAX 162u                        /* APRS_FRAME_MAX(160)+ FCS */

void            ARX_Reset(void);
void            ARX_Block(const uint16_t *s, uint8_t n);   /* DMA 中断里:13.2 kHz 的 12 位样本 */
uint16_t        ARX_Pending(void);          /* 主循环:有解好的帧 = 字节数(含 2 字节 FCS),0 = 没有 */
const uint8_t  *ARX_Frame(void);
void            ARX_Release(void);

#endif
