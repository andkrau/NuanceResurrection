#include "basetypes.h"
#ifdef ENABLE_EMULATION_MESSAGEBOXES
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include "byteswap.h"
#include "NuonEnvironment.h"
#include "video.h"
#include "bdma_type6.h"

extern VidChannel structMainChannel;
extern NuonEnvironment nuonEnv;

void BDMA_Type5_Write_0(MPE &mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
  const bool bRemote = flags & (1U << 28);
  const bool bDirect = flags & (1U << 27);
  const bool bDup = flags & (3U << 26); //bDup = dup | direct
  //const bool bTrigger = flags & (1U << 25);
  //const bool bRead = flags & (1U << 13);
  const int32 xsize = (flags >> 13) & 0x7F8U;
  //const uint32 type = (flags >> 14) & 0x03U;
  //const uint32 mode = flags & 0xFFFU;
  const uint32 zcompare = (flags >> 1) & 0x07U;
  const uint32 pixtype = (flags >> 4) & 0x0FU;
  //const uint32 bva = ((flags >> 7) & 0x06U) | (flags & 0x01U);
  const uint32 sdramBase = baseaddr & 0x7FFFFFFEU;
  const uint32 mpeBase = intaddr & 0x7FFFFFFCU;
  const uint32 xlen = (xinfo >> 16) & 0x3FFU;
  const uint32 xpos = xinfo & 0x7FFU;
        uint32 ylen = (yinfo >> 16) & 0x3FFU;
  const uint32 ypos = yinfo & 0x7FFU;

  uint32 map = 0;
  uint32 zmap = 1;
  if(pixtype >= 13)
  {
    map = pixtype - 13;
    zmap = 2;
  }
  else if(pixtype >= 9)
  {
    map = pixtype - 9;
    zmap = 3;
  }

  uint8 srcStrideShift;
  bool bCompareZ; //, bUpdatePixel;
  const bool bUpdateZ = (zcompare != 7);
  if(bUpdateZ)
  {
    //pixel+Z write (16 + 16Z)
    bCompareZ = (zcompare != 0);
    //bUpdatePixel = true;
    srcStrideShift = 1;
  }
  else
  {
    //pixel only write (16 bit)
    bCompareZ = false;
    //bUpdatePixel = true;
    srcStrideShift = 0;
  }

  //internal address is: bRemote ? system address (but still in MPE memory) : local to MPE
  void* const intMemory = nuonEnv.GetPointerToMemory(bRemote ? (mpeBase >> 23) & 0x1Fu : mpe.mpeIndex, mpeBase & 0x207FFFFF, false);

  //base address is always a system address (absolute)
  void* const baseMemory = nuonEnv.GetPointerToMemory((sdramBase >> 23) & 0x1Fu, sdramBase, false);

  //const uint32 srcOffset = 0;
  const uint32 destOffset = ypos*(uint32)xsize + xpos;

  const uint16* pSrcColor = (uint16 *)intMemory;
  const uint16* pSrcZ = pSrcColor+1;

  uint16* pDestColor = ((uint16 *)baseMemory) + (xsize * structMainChannel.src_height * map + destOffset);
  uint16* pDestZ = ((uint16 *)baseMemory) + (xsize * structMainChannel.src_height * zmap + destOffset);

  uint16 directZ, directColor;
  int32 srcAStep, srcBStep;
  if(bDup)
  {
    if(bDirect)
    {
      //Direct and Dup: intaddr is data.
      directColor = SwapBytes((uint16)(intaddr >> 16));
      directZ = SwapBytes((uint16)(intaddr & 0xFFFFU));
    }
    else
    {
      //Dup but not Direct: read scalar from memory, no need to swap
      directColor = *((uint16 *)intMemory);
      directZ = *(((uint16 *)intMemory) + 1);
    }

    pSrcColor = &directColor;
    pSrcZ = &directZ;
    srcAStep = 0;
    srcBStep = 0;
  }
  else
  {
    //if zcompare == 7 then then mpe pixel type is 16-bit without Z and the stride shift value is 0
    //if zcompare != 7 then the mpe pixel type is 16+16Z and the stride shift value is 1
    srcAStep = 1u << srcStrideShift;
    srcBStep = xsize << srcStrideShift;
  }

  /*if((GetPixBaseAddr(sdramBase,destOffset,2) >= nuonEnv.mainChannelLowerLimit) && (GetPixBaseAddr(sdramBase,destOffset,2) <= nuonEnv.mainChannelUpperLimit) ||
      (GetPixBaseAddr(sdramBase,(destOffset+((xsize - 1)*ylen)+xlen),2) >= nuonEnv.mainChannelLowerLimit) && (GetPixBaseAddr(sdramBase,(destOffset+((xsize - 1)*ylen)+xlen),2) <= nuonEnv.mainChannelUpperLimit))
  {
    nuonEnv.bMainBufferModified = true;
  }
  else if((GetPixBaseAddr(sdramBase,destOffset,2) >= nuonEnv.overlayChannelLowerLimit) && (GetPixBaseAddr(sdramBase,destOffset,2) <= nuonEnv.overlayChannelUpperLimit) ||
      (GetPixBaseAddr(sdramBase,(destOffset+((xsize - 1)*ylen)+xlen),2) >= nuonEnv.overlayChannelLowerLimit) && (GetPixBaseAddr(sdramBase,(destOffset+((xsize - 1)*ylen)+xlen),2) <= nuonEnv.overlayChannelUpperLimit))
  {
    nuonEnv.bOverlayBufferModified = true;
  }*/

  const bool bCompareZ2 = bCompareZ && (zcompare > 0) && (zcompare < 7);

  while(ylen--)
  {
    uint32 srcA = 0;

    //BVA = 000 (horizontal DMA, x increment, y increment)
    constexpr int32 destAStep = 1;
    const int32 destBStep = xsize;

    if(!bCompareZ2)
    {
    for(uint32 destA = 0; destA < xlen; destA++) // as destAStep == 1
    {
      pDestColor[destA] = pSrcColor[srcA];
      if(bUpdateZ)
        pDestZ[destA] = pSrcZ[srcA];

      srcA += srcAStep;
    }
    }
    else
    for(uint32 destA = 0; destA < xlen; destA++) // as destAStep == 1
    {
      bool bZTestResult = false;

      //if(bCompareZ)
      {
        const uint16 ztarget = SwapBytes(pDestZ[destA]);
        const uint16 ztransfer = SwapBytes(pSrcZ[srcA]);

        switch(zcompare)
        {
          //case 0x0:
            //bZTestResult = false;
            //break;
          case 0x1:
            bZTestResult = (ztarget < ztransfer);
            break;
          case 0x2:
            bZTestResult = (ztarget == ztransfer);
            break;
          case 0x3:
            bZTestResult = (ztarget <= ztransfer);
            break;
          case 0x4:
            bZTestResult = (ztarget > ztransfer);
            break;
          case 0x5:
            bZTestResult = (ztarget != ztransfer);
            break;
          case 0x6:
            bZTestResult = (ztarget >= ztransfer);
            break;
          //case 0x7:
            //bZTestResult = false;
            //break;
        }
      }

      if(!bZTestResult)
      {
        pDestColor[destA] = pSrcColor[srcA];
        if(bUpdateZ)
          pDestZ[destA] = pSrcZ[srcA];
      }

      srcA += srcAStep;
    }

    pSrcColor += srcBStep;
    pSrcZ += srcBStep;
    pDestColor += destBStep;
    pDestZ += destBStep;
  }
}

// 16+16Z writes (pixel types 9-11 and 13-14) in any direction (bva). Same DRAM layout and Z handling
// as BDMA_Type5_Write_0; the MPE pixels are consecutive (16+16Z, or 16 bit when the Z comparison
// field is 7).
void BDMA_Type5_Write_Dir(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
  const bool bRemote = flags & (1U << 28);
  const bool bDirect = flags & (1U << 27);
  const bool bDup = flags & (3U << 26); //bDup = dup | direct
  const int32 xsize = (int32)((flags >> 13) & 0x7F8U);
  const uint32 zcompare = (flags >> 1) & 0x07U;
  const uint32 pixtype = (flags >> 4) & 0x0FU;
  const uint32 bva = ((flags >> 7) & 0x06U) | (flags & 0x01U);
  const uint32 sdramBase = baseaddr & 0x7FFFFFFEU;
  const uint32 mpeBase = intaddr & 0x7FFFFFFCU;
  const int32 xlen = (int32)((xinfo >> 16) & 0x3FFU);
  const int32 xpos = (int32)(xinfo & 0x7FFU);
  const int32 ylen = (int32)((yinfo >> 16) & 0x3FFU);
  const int32 ypos = (int32)(yinfo & 0x7FFU);

  uint32 map = 0;
  uint32 zmap = 1;
  if(pixtype >= 13)
  {
    map = pixtype - 13;
    zmap = 2;
  }
  else if(pixtype >= 9)
  {
    map = pixtype - 9;
    zmap = 3;
  }

  const bool bUpdateZ = (zcompare != 7);

  //internal address is: bRemote ? system address (but still in MPE memory) : local to MPE
  const uint16* const intMemory = (uint16*)nuonEnv.GetPointerToMemory(bRemote ? (mpeBase >> 23) & 0x1Fu : mpe.mpeIndex, mpeBase & 0x207FFFFF, false);

  //base address is always a system address (absolute)
  uint16* const baseMemory = (uint16*)nuonEnv.GetPointerToMemory((sdramBase >> 23) & 0x1Fu, sdramBase, false);

  const int32 destOffset = ypos * xsize + xpos;
  uint16* const pDestColor = baseMemory + (xsize * structMainChannel.src_height * map + destOffset);
  uint16* const pDestZ = baseMemory + (xsize * structMainChannel.src_height * zmap + destOffset);

  //source pixel (color, Z), kept in memory (big endian) order
  uint16 dupValue[2];
  const uint16* pSrc;
  int32 srcStep; //in 16 bit units
  if(bDup)
  {
    if(bDirect)
    {
      //Direct and Dup: intaddr is data
      dupValue[0] = SwapBytes((uint16)(intaddr >> 16));
      dupValue[1] = SwapBytes((uint16)(intaddr & 0xFFFFU));
    }
    else
    {
      //Dup but not Direct: one MPE pixel repeated
      dupValue[0] = intMemory[0];
      dupValue[1] = intMemory[1];
    }
    pSrc = dupValue;
    srcStep = 0;
  }
  else
  {
    pSrc = intMemory;
    srcStep = bUpdateZ ? 2 : 1;
  }

  int32 aStart, aStep, bStart, bStep, aCount, bCount;
  BilinearWalkOrder(bva, xsize, xlen, ylen, aStart, aStep, bStart, bStep, aCount, bCount);

  for(int32 b = 0; b < bCount; b++)
  {
    for(int32 a = 0; a < aCount; a++)
    {
      const int32 i = bStart + b * bStep + aStart + a * aStep;
      if(!bUpdateZ)
        pDestColor[i] = pSrc[0];
      else if(!BilinearZInhibitsWrite(zcompare, SwapBytes(pDestZ[i]), SwapBytes(pSrc[1])))
      {
        pDestColor[i] = pSrc[0];
        pDestZ[i] = pSrc[1];
      }
      pSrc += srcStep;
    }
  }
}

void BDMA_Type5_Write_1(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL, "BDMA_Type5_Write_1", "Error", MB_OK);
#endif
}

void BDMA_Type5_Write_2(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL, "BDMA_Type5_Write_2", "Error", MB_OK);
#endif
}

void BDMA_Type5_Write_3(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL, "BDMA_Type5_Write_3", "Error", MB_OK);
#endif
}

void BDMA_Type5_Write_4(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL, "BDMA_Type5_Write_4", "Error", MB_OK);
#endif
}

void BDMA_Type5_Write_5(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL, "BDMA_Type5_Write_5", "Error", MB_OK);
#endif
}

void BDMA_Type5_Write_6(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL, "BDMA_Type5_Write_6", "Error", MB_OK);
#endif
}

void BDMA_Type5_Write_7(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL, "BDMA_Type5_Write_7", "Error", MB_OK);
#endif
}

void BDMA_Type5_Read_0(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
  //const bool bBatch = flags & (1U << 30);
  const bool bChain = flags & (1U << 29);

  if (bChain)
  {
#ifdef ENABLE_EMULATION_MESSAGEBOXES
    MessageBox(NULL, "Chained DMA not supported", "DMABiLinear Error", MB_OK);
#endif
    return;
  }

  const bool bRemote = flags & (1U << 28);
  //const bool bDirect = flags & (1U << 27);
  //const bool bDup = flags & (3U << 26); //bDup = dup | direct
  //const bool bTrigger = flags & (1U << 25);
  const int32 xsize = (flags >> 13) & 0x7F8U;
  //const uint32 type = (flags >> 14) & 0x03U;
  //const uint32 mode = flags & 0xFFFU;
  const uint32 zcompare = (flags >> 1) & 0x07U;
  const uint32 pixtype = (flags >> 4) & 0x0FU;
  //const uint32 bva = ((flags >> 7) & 0x06U) | (flags & 0x01U);
  const uint32 sdramBase = baseaddr & 0x7FFFFFFEU;
  const uint32 mpeBase = intaddr & 0x7FFFFFFCU;
  const uint32 xlen = (xinfo >> 16) & 0x3FFU;
  const uint32 xpos = xinfo & 0x7FFU;
        uint32 ylen = (yinfo >> 16) & 0x3FFU;
  const uint32 ypos = yinfo & 0x7FFU;

  uint32 map = 0;
  uint32 zmap = 1;

  if(pixtype >= 13)
  {
    map = pixtype - 13;
    zmap = 2;
  }
  else if(pixtype >= 9)
  {
    map = pixtype - 9;
    zmap = 3;
  }

  /*
  bool bCompareZ; //, bUpdatePixel;
  const bool bUpdateZ = (zcompare != 7);
  uint8 srcStrideShift;
  if(bUpdateZ)
  {
    //pixel+Z write (16 + 16Z)
    bCompareZ = (zcompare != 0);
    //bUpdatePixel = true;
    srcStrideShift = 1;
  }
  else
  {
    //pixel only write (16 bit)
    bCompareZ = false;
    //bUpdatePixel = true;
    srcStrideShift = 0;
  }*/

  //internal address is: bRemote ? system address (but still in MPE memory) : local to MPE
  void* const intMemory = nuonEnv.GetPointerToMemory(bRemote ? (mpeBase >> 23) & 0x1Fu : mpe.mpeIndex, mpeBase & 0x207FFFFF, false);

  //base address is always a system address (absolute)
  void * const baseMemory = nuonEnv.GetPointerToMemory((sdramBase >> 23) & 0x1Fu, sdramBase, false);

  if(((intaddr & MPE_LOCAL_MEMORY_MASK) >= MPE_IRAM_BASE) &&
    ((intaddr & MPE_LOCAL_MEMORY_MASK) < MPE_DTAGS_BASE))
  {
    if (bRemote)
      assert(((mpeBase >> 23) & 0x1Fu) < 4);
    //Maintain cache coherency!  This assumes that code will not be
    //dynamically created in the dtrom/dtram section, bypassing the need
    //to flush the cache on data writes.
    MPE& m = bRemote ? nuonEnv.mpe[(mpeBase >> 23) & 0x1Fu] : mpe;
    //m.InvalidateICache();
    //m.nativeCodeCache.Flush();
    m.UpdateInvalidateRegion(MPE_IRAM_BASE, MPE::overlayLengths[bRemote ? (mpeBase >> 23) & 0x1Fu : mpe.mpeIndex]);
  }

  constexpr int32 srcAStep = 1;
  const int32 srcBStep = xsize;
  constexpr int32 destAStep = 1;
  const int32 destBStep = xlen;

  const uint32 srcOffset = ypos * (uint32)xsize + xpos;
  const uint16* pSrcColor = (uint16*)baseMemory + (xsize * structMainChannel.src_height * map + srcOffset);

  constexpr uint32 destOffset = 0;
  uint16* pDest16 = (uint16 *)intMemory + destOffset;

  if(zcompare == 7)
  {
    while(ylen--)
    {
      for(uint32 A = 0; A < xlen; ++A) // as both srcAStep and destAStep == 1
        pDest16[A] = pSrcColor[A];

      pSrcColor += srcBStep;
      pDest16 += destBStep;
    }
  }
  else
  {
    const uint16* pSrcZ = (uint16 *)baseMemory + (xsize * structMainChannel.src_height * zmap + srcOffset);

    while(ylen--)
    {
      for(uint32 A = 0; A < xlen; ++A) // as both srcAStep and destAStep == 1
      {
        pDest16[A*2]   = pSrcColor[A];
        pDest16[A*2+1] = pSrcZ[A];
      }

      pSrcColor += srcBStep;
      pSrcZ += srcBStep;
      pDest16 += destBStep;
    }
  }
}

void BDMA_Type5_Read_1(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL, "BDMA_Type5_Read_1", "Error", MB_OK);
#endif
}

void BDMA_Type5_Read_2(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL, "BDMA_Type5_Read_2", "Error", MB_OK);
#endif
}

void BDMA_Type5_Read_3(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL, "BDMA_Type5_Read_3", "Error", MB_OK);
#endif
}

void BDMA_Type5_Read_4(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL, "BDMA_Type5_Read_4", "Error", MB_OK);
#endif
}

void BDMA_Type5_Read_5(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL, "BDMA_Type5_Read_5", "Error", MB_OK);
#endif
}

void BDMA_Type5_Read_6(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL, "BDMA_Type5_Read_6", "Error", MB_OK);
#endif
}

void BDMA_Type5_Read_7(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL, "BDMA_Type5_Read_7", "Error", MB_OK);
#endif
}
