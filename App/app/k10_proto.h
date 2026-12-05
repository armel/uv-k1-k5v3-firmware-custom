#ifndef APP_K10_PROTO_H
#define APP_K10_PROTO_H

#include <stdbool.h>
#include <stdint.h>

/* Radio side of the stock UV-K10 Pro serial/BLE commands (8.02.16 dispatcher
 * 0x8003468). The framing and dispatch live in app/uart.c.
 *   0x02C7 / 0x02DF  RX calibration: tune, optional squelch thresholds + crystal
 *   0x02C9           TX calibration: tune, PA bias / gain + crystal, key the TX */

/* Tune the current VFO to hz (simplex, VFO mode, saved like keypad entry).
 * sq: 6 x u16 thresholds in VFO_Info_t order (0xFFFF = keep) or NULL;
 * xtal: REG_3B offset (22656 + xtal) or NULL. */
void K10_PROTO_Tune(uint32_t hz, const uint8_t *sq, const int16_t *xtal);

/* TX calibration carrier: bias < 0 keeps the power-table bias. Ends on the
 * next tune/session command, any key, or after 30 s. */
void K10_PROTO_CalTx(uint32_t hz, int16_t bias, uint8_t gain, int16_t xtal);
void K10_PROTO_StopTx(void);
bool K10_PROTO_CalTxActive(void);

void K10_PROTO_PaHook(void);      /* radio.c, after BK4819_SetupPowerAmplifier */
void K10_PROTO_Tick500ms(void);

/* Real-time RAM-only single-VFO tune (0x07D0), no flash wear. flags: bit 0 no
 * reply, bits 7..4 squelch level + 1 (0 = keep). Simplex or cross-band RX/TX and
 * independent CTCSS tones (0.1 Hz units; 0 = off, 0xFFFF = keep).
 * Returns 0 on success, 1 if busy transmitting, 2 if frequency invalid. */
uint8_t K10_PROTO_LiveTune(uint32_t rx_hz, uint32_t tx_hz,
                           uint16_t tx_ctcss_tenths, uint16_t rx_ctcss_tenths,
                           uint8_t flags, uint8_t req_vfo,
                           uint8_t modulation, uint8_t bandwidth);

/* stock 0x02D9 / 0x02E0 / 0x02DB: Si4732 AM receiver. SiTune returns the stock
 * status byte (0 ok, 1 chip missing / failed); refclk NULL = keep. */
uint8_t K10_PROTO_SiTune(uint32_t hz, const uint16_t *refclk);
bool    K10_PROTO_SiRsq(uint8_t *rssi, uint8_t *snr);
bool    K10_PROTO_SiActive(void);
void    K10_PROTO_SiStop(void);
uint16_t K10_PROTO_SiRefclk(void);    /* stored REFCLK_FREQ, 32768 if none */

#endif
