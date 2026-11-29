#ifndef DRIVER_SI4732_H
#define DRIVER_SI4732_H

#include <stdbool.h>
#include <stdint.h>

/* true if a Si4732 answers on the K10 radio-chip bus (GET_REV part number 0x20).
 * Powers the chip up and back down once; the result is cached. */
bool SI4732_Detect(void);

/* mode 0 FM / 1 AM; refclk = REFCLK_FREQ property (32768 nominal) */
bool SI4732_PowerUp(uint8_t mode, uint16_t refclk);
bool SI4732_SetProperty(uint16_t prop, uint16_t val);
bool SI4732_Tune(uint32_t f10);                 /* frequency in 10 Hz units */
bool SI4732_Rsq(uint8_t *rssi, uint8_t *snr);   /* dBuV, dB */
void SI4732_PowerDown(void);
bool SI4732_Io(const uint8_t *cmd, uint8_t n, uint8_t *resp, uint8_t rn, uint16_t cts_ms);
bool SI4732_LoadSsbPatch(void);

#endif
