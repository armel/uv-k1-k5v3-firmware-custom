#ifndef APP_K10_CLOCK_H
#define APP_K10_CLOCK_H

#include <stdbool.h>
#include <stdint.h>
#include "driver/keyboard.h"

typedef struct {
    uint16_t year;
    uint8_t  month, day, hour, min, sec;
} k10_tm_t;

extern uint8_t gK10TzIdx;                  /* (idx - 24) half hours */

void     K10_Clock_Init(void);
void     K10_Clock_Tick500ms(void);        /* GPS sync, time zone save */
uint32_t K10_Clock_Utc(void);              /* Unix seconds, 0 if no RTC */
bool     K10_Clock_Valid(void);
uint32_t K10_Clock_Local(void);
uint32_t K10_Clock_ToLocal(uint32_t utc);
void     K10_Clock_SetUtc(uint32_t t);
void     K10_Clock_FromHost(uint32_t t);   /* programming handshake timestamp */
void     K10_Clock_Split(uint32_t t, k10_tm_t *tm);
void     K10_Clock_TzText(char *s, uint8_t idx);
void     K10_Clock_ShortText(char *s, uint32_t utc);

bool     K10_Clock_EditActive(void);
void     K10_Clock_EditStart(void);
void     K10_Clock_EditDraw(void);
bool     K10_Clock_EditKey(KEY_Code_t key, bool pressed, bool held);

#endif
