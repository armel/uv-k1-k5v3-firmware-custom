/* Copyright 2025 muzkr https://github.com/muzkr
 * Copyright 2023 Manuel Jinger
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

#include "driver/gpio.h"
#include "driver/keyboard.h"
#include "driver/systick.h"
#include "driver/i2c.h"
#include "misc.h"

KEY_Code_t gKeyReading0     = KEY_INVALID;
KEY_Code_t gKeyReading1     = KEY_INVALID;
uint16_t   gDebounceCounter = 0;
bool       gWasFKeyPressed  = false;

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
#include "k5viewer.h"

// Short press: hold key for SERIAL_KEY_SHORT_POLLS calls.
// Must exceed key_debounce_10ms (2) to trigger ProcessKey(key, true, false).
#define SERIAL_KEY_SHORT_POLLS  5

// Long press: hold key for SERIAL_KEY_LONG_POLLS calls.
// Must exceed key_repeat_delay_10ms (40) to trigger ProcessKey(key, true, true).
#define SERIAL_KEY_LONG_POLLS   45

// Packet types for serial key injection (K5Viewer → radio)
#define SERIAL_KEY_TYPE         0x03
#define SERIAL_KEY_TYPE_LONG    0x04
#define SERIAL_GPS_TYPE         0x07
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER
#define SERIAL_FEATURE_TYPE     0x05
#endif

volatile KEY_Code_t gKeyFromSerial      = KEY_INVALID;
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER
volatile uint8_t    gSerialViewerFeatures = 0;
#endif
static   uint8_t    gSerialKeyHoldCount = 0;
static   uint8_t    gSerialKeyLong      = 0;  // 0 = short press, 1 = long press

// Inject a short or long press from serial (UART or VCP).
// KEY_PTT is explicitly blocked — PTT release cannot be guaranteed over serial.
static inline void KEYBOARD_InjectKey(uint8_t keyCode, bool keyLong)
{
    if (keyCode < KEY_INVALID && keyCode != KEY_PTT) {
        gKeyFromSerial      = (KEY_Code_t)keyCode;
        gSerialKeyHoldCount = 0;
        gSerialKeyLong      = keyLong;
    }
}

static int32_t KEYBOARD_ReadI32Le(const uint8_t *bytes)
{
    const uint32_t value = (uint32_t)bytes[0] |
                           ((uint32_t)bytes[1] << 8) |
                           ((uint32_t)bytes[2] << 16) |
                           ((uint32_t)bytes[3] << 24);
    return (int32_t)value;
}

void KEYBOARD_ResetProtocolParser(ParseState_t *state)
{
    state->state = STATE_IDLE;
    state->payload_pos = 0;
}

bool KEYBOARD_ProcessProtocolByte(ParseState_t *state, uint8_t b)
{
    bool connected = false;

    switch (state->state)
    {
        case STATE_IDLE:
            if      (b == 0x55) state->state = STATE_KA_1;
            else if (b == 0xAA) state->state = STATE_KEY_1;
            break;
            
        case STATE_KA_1:
            state->state = (b == 0xAA) ? STATE_KA_2 : STATE_IDLE;
            break;
            
        case STATE_KA_2:
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER
            if (b == 0x00)
                state->state = STATE_KA_3;
            else if (b == SERIAL_FEATURE_TYPE)
                state->state = STATE_KA_FEATURE;
            else
                state->state = STATE_IDLE;
#else
            state->state = (b == 0x00) ? STATE_KA_3 : STATE_IDLE;
#endif
            break;

        case STATE_KA_3:
            if (b == 0x00) {
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER
                gSerialViewerFeatures = 0;
#endif
                connected = true;
            }
            state->state = STATE_IDLE;
            break;

#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER
        case STATE_KA_FEATURE:
            gSerialViewerFeatures = b;
            connected = true;
            state->state = STATE_IDLE;
            break;
#endif
            
        case STATE_KEY_1:
            state->state = (b == 0x55) ? STATE_KEY_2 : STATE_IDLE;
            break;
            
        case STATE_KEY_2:
            if (b == SERIAL_KEY_TYPE) {
                state->state = STATE_KEY_3;
            } else if (b == SERIAL_KEY_TYPE_LONG) {
                state->state = STATE_KEY_3L;
            } else if (b == SERIAL_GPS_TYPE) {
                state->state = STATE_GPS;
                state->payload_pos = 0;
            } else {
                state->state = STATE_IDLE;
            }
            break;
            
        case STATE_KEY_3:
        case STATE_KEY_3L:
            KEYBOARD_InjectKey(b, state->state == STATE_KEY_3L);
            connected = true;
            state->state = STATE_IDLE;
            break;

        case STATE_GPS:
            state->payload[state->payload_pos++] = b;
            if (state->payload_pos == sizeof(state->payload)) {
                uint8_t checksum = SERIAL_GPS_TYPE;
                for (uint8_t i = 0; i < sizeof(state->payload) - 1u; i++)
                    checksum ^= state->payload[i];
                if (checksum == state->payload[sizeof(state->payload) - 1u]) {
                    connected = K5VIEWER_SetGps(
                        KEYBOARD_ReadI32Le(state->payload),
                        KEYBOARD_ReadI32Le(state->payload + 4));
                }
                KEYBOARD_ResetProtocolParser(state);
            }
            break;

        default:
            KEYBOARD_ResetProtocolParser(state);
            break;
    }

    return connected;
}
#endif

#ifdef ENABLE_K10
/* UV-K10 Pro keypad (stock scan 0x8018c54): 4 columns PF8/PB4/PB3/PA14 driven
 * low one at a time, 5 rows PB15/PB14/PB13/PB12/PA8 read with pull-ups.
 * With every column high, PB15/PB14/PB13 low are the three direct side keys.
 * Stock key codes 0..15 follow the K5 numbering (10 MENU, 11 UP, 12 DOWN,
 * 13 EXIT, 14 *, 15 F, 21 PTT, 23 SIDE1, 24 SIDE2). The K10-only keys are
 * A/B, V/M, BAND (matrix codes 16/17/18) and the beacon key (side code 25).
 * A/B, V/M and BAND act as the F4HWN F+2 / F+3 / F+1 functions on the main
 * screen (the main key scan in app.c); which stock code is which key is a guess,
 * see K10_EXTRA_*. The beacon key does nothing until APRS is ported. */
/* Physical keys confirmed on hardware 2026-11-24 (user): A/B = 10, V/M = 11,
 * left = 12, right = 13, MENU = 15, EXIT = 18. 14/16/17 (BAND, F, * / #) are
 * still to be confirmed with the on-screen key code (K10_KeyDebug). */
#define K10_EXTRA_AB   KEY_2     /* A/B  -> F+2 */
#define K10_EXTRA_VM   KEY_3     /* V/M  -> F+3 */
#define K10_EXTRA_BAND KEY_1     /* BAND -> F+1 */
#define K10_EXTRA_FLAG 0x80u     /* marks an extra key in keyboard[][] */
static bool gK10ExtraKey;        /* last KEYBOARD_Poll() result came from an extra key */
static bool gK10BeaconDown;      /* side key PB13 (stock code 25), from the last poll */

bool KEYBOARD_K10BeaconDown(void)
{
    return gK10BeaconDown;
}

bool KEYBOARD_K10ExtraKey(void)
{
    return gK10ExtraKey;
}
#define K10_ROWS_B  (LL_GPIO_PIN_15 | LL_GPIO_PIN_14 | LL_GPIO_PIN_13 | LL_GPIO_PIN_12)

static inline void k10_cols_high(void)
{
    LL_GPIO_SetOutputPin(GPIOF, LL_GPIO_PIN_8);
    LL_GPIO_SetOutputPin(GPIOB, LL_GPIO_PIN_4 | LL_GPIO_PIN_3);
    LL_GPIO_SetOutputPin(GPIOA, LL_GPIO_PIN_14);
}

static inline void k10_col_low(unsigned int c)
{
    switch (c) {
        case 0: LL_GPIO_ResetOutputPin(GPIOF, LL_GPIO_PIN_8);  break;
        case 1: LL_GPIO_ResetOutputPin(GPIOB, LL_GPIO_PIN_4);  break;
        case 2: LL_GPIO_ResetOutputPin(GPIOB, LL_GPIO_PIN_3);  break;
        default: LL_GPIO_ResetOutputPin(GPIOA, LL_GPIO_PIN_14); break;
    }
}

/* rows as 5 bits, 1 = pressed: bit0 PB15, bit1 PB14, bit2 PB13, bit3 PB12, bit4 PA8 */
static inline uint32_t read_rows()
{
    const uint32_t b = ~LL_GPIO_ReadInputPort(GPIOB) & K10_ROWS_B;
    const uint32_t a = ~LL_GPIO_ReadInputPort(GPIOA) & LL_GPIO_PIN_8;
    return ((b >> 15) & 1u) | ((b >> 13) & 2u) | ((b >> 11) & 4u) | ((b >> 9) & 8u) | (a ? 16u : 0u);
}

static const uint8_t keyboard[5][5] = {
    /* all columns high: side keys PB15 (stock 24 = SIDE2), PB14 (stock 23 = SIDE1),
     * PB13 (stock 25 = beacon, not mapped yet) */
    { KEY_SIDE1,  KEY_SIDE2, KEY_INVALID, KEY_INVALID, KEY_INVALID },   /* user: side 1 / 2 were swapped */
    /* col PF8:  rows PB15..PA8 = stock 17, 1, 4, 7, 10 */
    { KEY_MENU,    KEY_1,    KEY_4,       KEY_7,       K10_EXTRA_FLAG | K10_EXTRA_AB },   /* 17 = MENU key (M8) */
    /* col PB4:  12 (left = DOWN: values/frequency; app.c swaps it in menu lists), 2, 5, 8, 11 (V/M) */
    { KEY_DOWN,    KEY_2,    KEY_5,       KEY_8,       K10_EXTRA_FLAG | K10_EXTRA_VM },
    /* col PB3:  13 (right), 3, 6, 9, - */
    { KEY_UP,      KEY_3,    KEY_6,       KEY_9,       KEY_INVALID },
    /* col PA14: 18 (EXIT), 14, 0, 15 (MENU), 16 */
    { KEY_EXIT,    KEY_STAR, KEY_0,       KEY_F,       K10_EXTRA_FLAG | K10_EXTRA_BAND },   /* 15 = '#' (F), 16 = BAND (M8) */
};

/* stock key codes at the same matrix positions, for the on-screen key test */
static const uint8_t k10_stock_code[5][5] = {
    { 24, 23, 25, 0xFF, 0xFF },
    { 17,  1,  4,  7, 10 },
    { 12,  2,  5,  8, 11 },
    { 13,  3,  6,  9, 0xFF },
    { 18, 14,  0, 15, 16 },
};
uint8_t  gK10KeyCode = 0xFF;       /* last stock code seen */
uint16_t gK10KeyShow10ms;          /* >0: main screen shows it */
KEY_Code_t KEYBOARD_Poll(void)
{
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    // Serial-injected key: hold it for SHORT or LONG polls depending on press type,
    // so the debounce counter in app.c reaches the right threshold:
    //   - Short: key_debounce_10ms (2)  → ProcessKey(key, true, false)
    //   - Long:  key_repeat_delay_10ms (40) → ProcessKey(key, true, true)
    // Once the hold count is exhausted we clear it — next call returns KEY_INVALID,
    // which triggers the release path in app.c naturally.
    if (gKeyFromSerial != KEY_INVALID) {
        KEY_Code_t injected  = gKeyFromSerial;
        uint8_t    threshold = gSerialKeyLong ? SERIAL_KEY_LONG_POLLS : SERIAL_KEY_SHORT_POLLS;
        if (++gSerialKeyHoldCount >= threshold) {
            gKeyFromSerial      = KEY_INVALID;
            gSerialKeyHoldCount = 0;
            gSerialKeyLong      = 0;
        }
        return injected;
    }
#endif

    KEY_Code_t Key = KEY_INVALID;
    gK10ExtraKey = false;
    gK10BeaconDown = false;

    // Scan all 5 columns - never break early to avoid GPIO state issues
    for (unsigned int j = 0; j < 5; j++)
    {
        uint32_t reg;
        uint32_t match_count = 0;  // Count consecutive matching reads

        // Set all columns high first
        k10_cols_high();

        // Clear the specific column we are selecting
        if (j > 0)
        {
            k10_col_low(j - 1);
        }

        // Debounce: Read rows multiple times and look for stable reads
        // CRITICAL FIX #1: Proper debounce logic (replaces confusing i *= syntax)
        // CRITICAL FIX #2: Increased delay from 1µs to 10µs for real keyboard bounce capture
        // CRITICAL FIX #3: Clear match_count if reads differ (noise detection)
        reg = 0;
        for (unsigned int k = 0; k < 8; k++)
        {
            SYSTICK_DelayUs(10);  // FIX #2: Increased from 1µs to 10µs
            uint32_t reg2 = read_rows();
            
            // FIX #3: Clear match counter if values don't match
            if (reg2 != reg)
            {
                match_count = 0;
                reg = reg2;
            }
            else
            {
                match_count++;
            }
            
            // Success: We have 3 consecutive matching reads = stable signal
            if (match_count >= 2)
            {
                break;  // Debounce complete for this column
            }
        }

        // FIX #1: Do NOT break on noise - continue scanning all columns
        // Only skip key detection if debounce failed, but GPIO state is cleaned
        if (match_count < 2)
        {
            // Debounce failed (too much noise), but continue to next column
            // This prevents GPIO from staying in invalid state and blocking other columns
            continue;
        }

        // Debounce successful, check which row is pressed in this column
        for (unsigned int i = 0; i < 5; i++)
        {
            if ((reg & (1u << i)) && k10_stock_code[j][i] != 0xFF) {
                gK10KeyCode = k10_stock_code[j][i];
                gK10KeyShow10ms = 200;
            }
            if (j == 0 && i == 2)   /* PB13 side key = beacon: reported separately */
            {
                if (reg & (1u << i)) {
                    /* PB13 is pulled low directly, so every column scan would
                     * also see it as 4/5/6/0: stop here */
                    gK10BeaconDown = true;
                    break;
                }
                continue;
            }
            if (reg & (1u << i))
            {
                gK10ExtraKey = (keyboard[j][i] & K10_EXTRA_FLAG) != 0;
                Key = (KEY_Code_t)(keyboard[j][i] & ~K10_EXTRA_FLAG);
                break;
            }
        }

        if (Key != KEY_INVALID || gK10BeaconDown)
        {
            break;  // Found a valid key, stop scanning
        }
    }

    // CRITICAL FIX #4: Always clean up GPIO state - set all columns high at end
    // This ensures GPIO pins are in a known state even if function exited early due to noise
    k10_cols_high();

    return Key;
}
#else
#define GPIOx               GPIOB
#define PIN_MASK_COLS       (LL_GPIO_PIN_6 | LL_GPIO_PIN_5 | LL_GPIO_PIN_4 | LL_GPIO_PIN_3)
#define PIN_COLS            GPIO_MAKE_PIN(GPIOx, PIN_MASK_COLS)
#define PIN_COL(n)          GPIO_MAKE_PIN(GPIOx, 1u << (6 - (n)))

#define PIN_MASK_ROWS       (LL_GPIO_PIN_15 | LL_GPIO_PIN_14 | LL_GPIO_PIN_13 | LL_GPIO_PIN_12)
#define PIN_MASK_ROW(n)     (1u << (15 - (n)))

static inline uint32_t read_rows()
{
    return PIN_MASK_ROWS & LL_GPIO_ReadInputPort(GPIOx);
}

static const KEY_Code_t keyboard[5][4] = {
    {   // Zero col
        // Set to zero to handle special case of nothing pulled down
        KEY_SIDE1, 
        KEY_SIDE2, 

        // Duplicate to fill the array with valid values
        KEY_INVALID, 
        KEY_INVALID, 
    },
    {   // First col
        KEY_MENU, 
        KEY_1, 
        KEY_4, 
        KEY_7, 
    },
    {   // Second col
        KEY_UP, 
        KEY_2 , 
        KEY_5 , 
        KEY_8 , 
    },
    {   // Third col
        KEY_DOWN, 
        KEY_3   , 
        KEY_6   , 
        KEY_9   , 
    },
    {   // Fourth col
        KEY_EXIT, 
        KEY_STAR, 
        KEY_0   , 
        KEY_F   , 
    }
};

KEY_Code_t KEYBOARD_Poll(void)
{
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    // Serial-injected key: hold it for SHORT or LONG polls depending on press type,
    // so the debounce counter in app.c reaches the right threshold:
    //   - Short: key_debounce_10ms (2)  → ProcessKey(key, true, false)
    //   - Long:  key_repeat_delay_10ms (40) → ProcessKey(key, true, true)
    // Once the hold count is exhausted we clear it — next call returns KEY_INVALID,
    // which triggers the release path in app.c naturally.
    if (gKeyFromSerial != KEY_INVALID) {
        KEY_Code_t injected  = gKeyFromSerial;
        uint8_t    threshold = gSerialKeyLong ? SERIAL_KEY_LONG_POLLS : SERIAL_KEY_SHORT_POLLS;
        if (++gSerialKeyHoldCount >= threshold) {
            gKeyFromSerial      = KEY_INVALID;
            gSerialKeyHoldCount = 0;
            gSerialKeyLong      = 0;
        }
        return injected;
    }
#endif

    KEY_Code_t Key = KEY_INVALID;

    // Scan all 5 columns - never break early to avoid GPIO state issues
    for (unsigned int j = 0; j < 5; j++)
    {
        uint32_t reg;
        uint32_t match_count = 0;  // Count consecutive matching reads

        // Set all columns high first
        GPIO_SetOutputPin(PIN_COLS);

        // Clear the specific column we are selecting
        if (j > 0)
        {
            GPIO_ResetOutputPin(PIN_COL(j - 1));
        }

        // Debounce: Read rows multiple times and look for stable reads
        // CRITICAL FIX #1: Proper debounce logic (replaces confusing i *= syntax)
        // CRITICAL FIX #2: Increased delay from 1µs to 10µs for real keyboard bounce capture
        // CRITICAL FIX #3: Clear match_count if reads differ (noise detection)
        reg = 0;
        for (unsigned int k = 0; k < 8; k++)
        {
            SYSTICK_DelayUs(10);  // FIX #2: Increased from 1µs to 10µs
            uint32_t reg2 = read_rows();
            
            // FIX #3: Clear match counter if values don't match
            if (reg2 != reg)
            {
                match_count = 0;
                reg = reg2;
            }
            else
            {
                match_count++;
            }
            
            // Success: We have 3 consecutive matching reads = stable signal
            if (match_count >= 2)
            {
                break;  // Debounce complete for this column
            }
        }

        // FIX #1: Do NOT break on noise - continue scanning all columns
        // Only skip key detection if debounce failed, but GPIO state is cleaned
        if (match_count < 2)
        {
            // Debounce failed (too much noise), but continue to next column
            // This prevents GPIO from staying in invalid state and blocking other columns
            continue;
        }

        // Debounce successful, check which row is pressed in this column
        for (unsigned int i = 0; i < 4; i++)
        {
            if (!(reg & PIN_MASK_ROW(i)))
            {
                Key = keyboard[j][i];
                break;
            }
        }

        if (Key != KEY_INVALID)
        {
            break;  // Found a valid key, stop scanning
        }
    }

    // CRITICAL FIX #4: Always clean up GPIO state - set all columns high at end
    // This ensures GPIO pins are in a known state even if function exited early due to noise
    GPIO_SetOutputPin(PIN_COLS);

    return Key;
}
#endif // ENABLE_K10

KEY_Code_t KEYBOARD_GetKey(void)
{
    KEY_Code_t btn = KEYBOARD_Poll();
#ifdef ENABLE_K10
    /* KEYBOARD_GetKey serves the modal screens (spectrum, apps, games): the
     * K10 A/B, V/M, BAND keys mean nothing there (see APP's key scan) */
    if (gK10ExtraKey)
        btn = KEY_INVALID;
#endif
    if (btn == KEY_INVALID && GPIO_IsPttPressed())
    {
        btn = KEY_PTT;
    }
    return btn;
}

void HideFKeyIcon(void) {
    gWasFKeyPressed       = false;
    gUpdateStatus         = true;
}
