/* Copyright 2023 Manuel Jinger
 * Copyright 2023 Dual Tachyon
 * https://github.com/DualTachyon
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 *     Unless required by applicable law or agreed to in writing, software
 *     distributed under the License is distributed on an "AS IS" BASIS,
 *     WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *     See the License for the specific language governing permissions and
 *     limitations under the License.
 */

#ifndef DRIVER_KEYBOARD_H
#define DRIVER_KEYBOARD_H

#include <stdbool.h>
#include <stdint.h>

enum KEY_Code_e {
    KEY_0 = 0,  // 0
    KEY_1,      // 1
    KEY_2,      // 2
    KEY_3,      // 3
    KEY_4,      // 4
    KEY_5,      // 5
    KEY_6,      // 6
    KEY_7,      // 7
    KEY_8,      // 8
    KEY_9,      // 9
    KEY_MENU,   // A
    KEY_UP,     // B
    KEY_DOWN,   // C
    KEY_EXIT,   // D
    KEY_STAR,   // *
    KEY_F,      // #
    KEY_PTT,    //
    KEY_SIDE2,  //
    KEY_SIDE1,  //
    KEY_INVALID //
};
typedef enum KEY_Code_e KEY_Code_t;

typedef enum {
    STATE_IDLE = 0,
    STATE_KA_1,
    STATE_KA_2,
    STATE_KA_3,
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER
    STATE_KA_FEATURE,
#endif
    STATE_KEY_1,
    STATE_KEY_2,
    STATE_KEY_3,
    STATE_KEY_3L,
    STATE_GPS,
} ParseStateCode_t;

typedef struct {
    uint8_t state;
    uint8_t payload_pos;
    uint8_t payload[9];
} ParseState_t;

extern KEY_Code_t gKeyReading0;
extern KEY_Code_t gKeyReading1;
extern uint16_t   gDebounceCounter;
extern bool       gWasFKeyPressed;

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
// Serial-injected key (written by UART/VCP parser, consumed by KEYBOARD_Poll).
extern volatile KEY_Code_t gKeyFromSerial;

#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER
#define SERIAL_VIEWER_FEATURE_RF_LOG 0x01u
#define SERIAL_VIEWER_FEATURE_RF_LOG_HISTORY 0x02u
#define SERIAL_VIEWER_FEATURE_RF_LOG_RESTART 0x80u

// Extension flags announced by the viewer's feature keepalive.
extern volatile uint8_t    gSerialViewerFeatures;
#endif

void KEYBOARD_ResetProtocolParser(ParseState_t *state);
bool KEYBOARD_ProcessProtocolByte(ParseState_t *state, uint8_t b);
#endif

KEY_Code_t KEYBOARD_Poll(void);
#ifdef ENABLE_K10
bool       KEYBOARD_K10BeaconDown(void);
extern uint8_t  gK10KeyCode;
extern uint16_t gK10KeyShow10ms;
bool       KEYBOARD_K10ExtraKey(void);   /* last poll came from A/B, V/M or BAND */
#endif
KEY_Code_t KEYBOARD_GetKey(void);

void HideFKeyIcon(void);

#endif
