#ifndef DRIVER_K10_BLE_H
#define DRIVER_K10_BLE_H

#include <stdbool.h>
#include <stdint.h>

/* UV-K10 Pro BLE module (transparent UART on USART3 PB10/PB11, 115200; power =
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
void     K10_BLE_Diag(uint32_t out[18]);
void     K10_BLE_SetBrr(uint16_t brr);     /* serial 0x07B0: counters + USART3/DMA/GPIO regs */      /* follows the setting + throughput test */

#endif
