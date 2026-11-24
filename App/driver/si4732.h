#ifndef DRIVER_SI4732_H
#define DRIVER_SI4732_H

#include <stdbool.h>

/* true if a Si4732 answers on the K10 radio-chip bus (GET_REV part number 0x20).
 * Powers the chip up and back down once; the result is cached. */
bool SI4732_Detect(void);

#endif
