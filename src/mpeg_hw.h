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
// Stores a VLD DMA register of mpe and, on MPE1, tells the BDU (which updates these registers as it
// pulls data: with threads, both under the decoder lock)
void MpegHW_WriteVdmaRegister(MPE& mpe, uint32& reg, const uint32 value, const uint32 address);

// MPE1 changed its interrupt enables or cleared interrupts: re-assert vdmaready if a channel is idle
void MpegHW_AssertVdmaReady();

// Communication bus packet to the BDU (DZZ and IQ memory access)
void MpegHW_CommBDU(const uint32 source, const uint32 packet[4]);

// Motion predictor DMA command (main bus DMA type 2) for the MCU: flags, SDRAM base, x, y.
// Returns the interrupts to raise on the requesting MPE when this command ends a batch.
uint32 MpegHW_MotionCommand(const uint32 flags, const uint32 base, const uint32 x, const uint32 y);

// Advance the BDU/MCU timers by the number of cycles MPE2 just executed. MPE2 adds its cycles
// to mpegHwCycles while mpegHwBusy and calls this once they reach mpegHwDue, the cycles until
// the next BDU/MCU event (only MPE2's thread uses mpegHwCycles).
extern bool mpegHwBusy;
extern uint32 mpegHwCycles;
extern volatile uint32 mpegHwDue;
void MpegHW_Tick(const uint32 cycles);

// The coprocessor condition flags of MPE2 (cf0, cf1) are live BDU signals. Once the BDU
// is in use, mpegCoprFlags holds their current value; MPE2 re-applies it to cc after it
// executes, so a cc restored by an interrupt handler cannot keep a stale value.
extern bool mpegBduInUse;
extern uint32 mpegCoprFlags;

#endif
