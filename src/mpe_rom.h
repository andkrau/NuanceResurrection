#ifndef MPE_ROM_H
#define MPE_ROM_H

#include "basetypes.h"

// Aries 1 and 2 MPE 0 data ROM ($20000000-$20003FFF). Firmware audio decoders read their
// AC-3 tables from it. The tables are generated from the published AC-3 specification
// (ATSC A/52) in the layout the decoders read them in.
void InitMPE0DataROM(uint8* const rom);

#endif
