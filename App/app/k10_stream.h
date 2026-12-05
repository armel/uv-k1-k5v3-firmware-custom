#ifndef APP_K10_STREAM_H
#define APP_K10_STREAM_H

#include <stdbool.h>
#include <stdint.h>

/* Receive audio to the phone over BLE: 8 kHz, 12 bit, uncompressed, see
 * k10_stream.c. Needs our module firmware (fast link, driver/k10_ble.c). */

#define STREAM_RATE_MHZ  8000800u           /* milli-hertz: 48 MHz / 3636 * 20 / 33 */
#define STREAM_SAMPLES   120u               /* per frame, 15 ms */
#define STREAM_PAYLOAD   182u
#define STREAM_SLOT      (4u + STREAM_PAYLOAD + 2u)   /* with the module's frame around it */

bool     K10_STREAM_On(void);
uint8_t  K10_STREAM_Set(bool on);           /* 0 = done, 1 = the module cannot do it, 2 = no phone */
void     K10_STREAM_Service10ms(void);      /* main loop: status message, phone gone */

/* 13.2 kHz samples, ADC DMA interrupt: ring of 128, block of 64 at pos */
void     K10_STREAM_Block(const uint16_t *ring, uint8_t pos);
void     K10_STREAM_Gap(void);              /* sampling (re)started: time has passed */

/* flash driver: the frames live in its 4 KiB sector cache */
void     K10_STREAM_Pause(void);
void     K10_STREAM_Resume(void);

/* link driver, system tick interrupt */
uint8_t *K10_STREAM_Frame(uint8_t i);       /* i-th waiting frame or NULL */
void     K10_STREAM_Done(void);             /* the first one was acknowledged */

#endif
