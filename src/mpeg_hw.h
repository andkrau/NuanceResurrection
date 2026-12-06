#ifndef MPEG_HW_H
#define MPEG_HW_H

#include "basetypes.h"

class MPE;

// MPEG decode hardware of the Aries chip (Aries 3 spec, "Macroblock Decoding Unit" and
// "Motion Compensation Unit"): the BDU (bit shifter, VLC decoder, de-zigzag, inverse
// quantizer, IDCT) driven by MPE2, fed with bitstream data by the VLD DMA of MPE1.
// Nuance is not cycle counted: bit shifter operations complete as soon as their input data
// is available, macroblock decoding completes after an approximate number of MPE2 cycles.

#define COMM_ID_BDU (0x49)

void MpegHW_Reset();

// MPE2 coprocessor registers $20501200 - $205013F0 (address relative to $20500000)
uint32 MpegHW_ReadBDU(const uint32 address);
void MpegHW_WriteBDU(const uint32 address, const uint32 data);

// MPE1 wrote one of its VLD DMA registers (vdmactla/b, vdmaptra/b)
void MpegHW_VldDmaWritten(const uint32 address);

// MPE1 changed its interrupt enables or cleared interrupts: re-assert vdmaready if a channel is idle
void MpegHW_AssertVdmaReady();

// Communication bus packet to the BDU (DZZ and IQ memory access)
void MpegHW_CommBDU(const uint32 source, const uint32 packet[4]);

// One decoded macroblock waiting in the MCU: the IDCT output of its six blocks
struct MpegMcuSlot
{
  int16 block[6][64]; // raster order, [-256,255]
  bool intra;
  bool fieldDCT;
  bool valid;
};

// The macroblock most recently written to the MCU by the BDU (nullptr if none)
const MpegMcuSlot* MpegHW_GetMcuSlot(const uint32 index);
uint32 MpegHW_GetMcuWriteIndex();

// Advance the BDU/MCU timers by the number of cycles MPE2 just executed
extern bool mpegHwBusy;
void MpegHW_Tick(const uint32 cycles);

#endif
