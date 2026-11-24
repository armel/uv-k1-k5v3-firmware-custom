#ifndef APP_K10_APRS_AF_H
#define APP_K10_APRS_AF_H

#include <stdbool.h>
#include <stdint.h>

void     K10_AF_Start(void);        /* PB1 sampling at 13.2 kHz into the demodulator */
void     K10_AF_Stop(void);
bool     K10_AF_IsOn(void);
void     K10_AF_Poll(void);         /* 10 ms watchdog */
uint16_t K10_AF_ReadBattery(void);  /* battery ADC while sampling */

#endif
