#ifndef APP_K10_APRS_H
#define APP_K10_APRS_H

#include <stdbool.h>
#include <stdint.h>
#include "driver/keyboard.h"

#define K10_APRS_CALL_LEN 6
#define K10_APRS_CMNT_LEN 43        /* APRS position comment limit; stored at stock 0x1E0C8 */

/* Stored at external flash 0x0E0000; set from the menu (SSID, path, interval)
 * and over USB/BLE (command 0x07A0, tools: uv-k10pro/analysis/k10_aprs_cfg.py). */
typedef struct __attribute__((packed)) {
    char    call[K10_APRS_CALL_LEN + 1];
    uint8_t ssid;                      /* 0..15 */
    uint8_t path;                      /* 0 none, 1 WIDE1-1, 2 WIDE1-1,WIDE2-1 */
    uint8_t interval;                  /* beacon minutes, 0 = manual only */
    char    sym_table, sym_code;
    char    cmnt[K10_APRS_CMNT_LEN + 1];
    char    lat[9];                    /* fixed position "ddmm.mmN" (no GPS fix) */
    char    lon[10];                   /* "dddmm.mmE" */
} k10_aprs_cfg_t;

extern k10_aprs_cfg_t gK10Aprs;
extern volatile bool  gK10AprsTxActive;

void     K10_APRS_Init(void);
void     K10_APRS_SaveConfig(void);
void     K10_APRS_Service10ms(void);
void     K10_APRS_Tick500ms(void);
void     K10_APRS_Trigger(void);          /* send a position beacon */
void     K10_APRS_RunTx(void);            /* from FUNCTION_TRANSMIT */
bool     K10_APRS_Ready(void);
bool     K10_APRS_SendRaw(const uint8_t *f, uint16_t n);        /* stock 0x02DD */
void     K10_APRS_SetPhonePos(uint32_t lat, char ns, uint32_t lon, char ew);   /* 0x02BC */
void     K10_APRS_FlashWritten(uint32_t addr, uint16_t n);       /* 0x02C5 */

uint16_t K10_APRS_LogCount(void);
bool     K10_APRS_LogGet(uint16_t f, uint8_t *frame, uint16_t *len, uint32_t *utc);
uint16_t K10_APRS_Tnc2(const uint8_t *f, uint16_t n, char *out, uint16_t max);
char     K10_APRS_Decode(const uint8_t *f, uint16_t n, int32_t *lat, int32_t *lon, bool *has_pos);

/* beacon comment editor (menu AprsCm): full screen on the main screen */
void     K10_APRS_CmntEditStart(void);
bool     K10_APRS_CmntEditActive(void);
void     K10_APRS_CmntEditDraw(void);
bool     K10_APRS_CmntEditKey(KEY_Code_t key, bool pressed, bool held);

/* stock-style popup over the main screen */
/* last received station with a position (single-watch lines 4/5): call,
 * "ddmm.mmN dddmm.mmE", "NE12.3km" (empty without an own position) */
bool     K10_APRS_LastPos(char *call, char *pos, char *dist);
bool     K10_APRS_PopupActive(void);
void     K10_APRS_DrawPopup(void);
bool     K10_APRS_PopupKey(KEY_Code_t key, bool pressed, bool held);
void     K10_APRS_ShowHistory(void);
void     K10_APRS_PopupTick500ms(void);

#endif
