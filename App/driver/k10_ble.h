#ifndef DRIVER_K10_BLE_H
#define DRIVER_K10_BLE_H

#include <stdbool.h>
#include <stdint.h>

/* UV-K10 Pro BLE module (UART on USART3 PB10/PB11, 115200 or fast; power =
 * BK4829 GPIO5). The phone side is the module's FF12 service (FFF2 write,
 * FFF3 notify); never touch its 5833FF01 OTA service. */
extern uint8_t BLE_DMA_Buffer[256];

void     K10_BLE_SetEnabled(bool on);
bool     K10_BLE_IsEnabled(void);
void     K10_BLE_Send(const void *p, uint32_t n);
void     K10_BLE_SendFrame(const void *payload, uint16_t n);   /* AB CD .. crc DC BA */
bool     K10_BLE_Linked(void);
uint16_t K10_BLE_Crc8408(const uint8_t *p, uint16_t n);   /* stock frame CRC */
uint16_t K10_BLE_RxPos(void);            /* DMA write index into BLE_DMA_Buffer */
void     K10_BLE_Service10ms(void);

/* fast link (our module firmware only) */
bool     K10_BLE_Fast(void);
void     K10_BLE_Isr10ms(void);          /* system tick interrupt */
void     K10_BLE_ForgetAudio(void);      /* k10_stream.c: its buffers are no longer valid */

#endif
