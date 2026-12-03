#ifndef BDMA_TYPE6_H
#define BDMA_TYPE6_H

#include "dma.h"
#include "mpe.h"

//pixel type 6 (32 bit pixels with 32 bit Z), reads and writes in every direction
BilinearDMAHandlerProto BDMA_Type6;
//pixel type 7 (Z field only of type 6 data), writes in every direction
BilinearDMAHandlerProto BDMA_Type7;

//true if Z comparison mode zcompare (1-6) inhibits the write of a pixel
bool BilinearZInhibitsWrite(const uint32 zcompare, const uint32 ztarget, const uint32 ztransfer);
//walk order of the DRAM pixels for the bva flags, in pixels relative to (xpos, ypos):
//pixel (a, b) of the transfer is at bStart + b * bStep + aStart + a * aStep
void BilinearWalkOrder(const uint32 bva, const int32 xsize, const int32 xlen, const int32 ylen,
  int32& aStart, int32& aStep, int32& bStart, int32& bStep, int32& aCount, int32& bCount);

#endif
