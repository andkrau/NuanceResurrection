#include "basetypes.h"
#include "byteswap.h"
#include "bdma_type6.h"
#include "NuonEnvironment.h"

extern NuonEnvironment nuonEnv;

// Pixel type 6: 32 bit pixels with 32 bit Z.
// In DRAM each pixel is stored as the 32 bit pixel followed by its 32 bit Z (8 bytes per pixel,
// the layout the video output uses for this type). In MPE memory the pixel type is 32+32Z
// (pixel scalar, then Z scalar), or 32 bit without Z when the Z comparison field is 7.
// In direct mode the 32 bit value in the command is used for both the pixel and the Z.
//
// Pixel type 7 writes only the Z field of type 6 DRAM data, from 32 bit values in MPE memory.

bool BilinearZInhibitsWrite(const uint32 zcompare, const uint32 ztarget, const uint32 ztransfer)
{
  switch(zcompare)
  {
    case 1: return ztarget < ztransfer;
    case 2: return ztarget == ztransfer;
    case 3: return ztarget <= ztransfer;
    case 4: return ztarget > ztransfer;
    case 5: return ztarget != ztransfer;
    case 6: return ztarget >= ztransfer;
    default: return false; // 0: never inhibit, 7: pixel only write without Z compare
  }
}

//walk order of the DRAM pixels, in pixels relative to (xpos, ypos)
void BilinearWalkOrder(const uint32 bva, const int32 xsize, const int32 xlen, const int32 ylen,
  int32& aStart, int32& aStep, int32& bStart, int32& bStep, int32& aCount, int32& bCount)
{
  //a decrement counts down from xpos or ypos, as on the N501 (see DMABiLinear)
  switch(bva)
  {
    default:
    case 0: //horizontal, x increment, y increment
      aStart = 0;                    aStep = 1;      bStart = 0;                    bStep = xsize;  aCount = xlen; bCount = ylen; break;
    case 1: //horizontal, x decrement, y increment
      aStart = 0;                    aStep = -1;     bStart = 0;                    bStep = xsize;  aCount = xlen; bCount = ylen; break;
    case 2: //vertical, y increment, x increment
      aStart = 0;                    aStep = xsize;  bStart = 0;                    bStep = 1;      aCount = ylen; bCount = xlen; break;
    case 3: //vertical, y decrement, x increment
      aStart = 0;                    aStep = -xsize; bStart = 0;                    bStep = 1;      aCount = ylen; bCount = xlen; break;
    case 4: //horizontal, x increment, y decrement
      aStart = 0;                    aStep = 1;      bStart = 0;                    bStep = -xsize; aCount = xlen; bCount = ylen; break;
    case 5: //horizontal, x decrement, y decrement
      aStart = 0;                    aStep = -1;     bStart = 0;                    bStep = -xsize; aCount = xlen; bCount = ylen; break;
    case 6: //vertical, y increment, x decrement
      aStart = 0;                    aStep = xsize;  bStart = 0;                    bStep = -1;     aCount = ylen; bCount = xlen; break;
    case 7: //vertical, y decrement, x decrement
      aStart = 0;                    aStep = -xsize; bStart = 0;                    bStep = -1;     aCount = ylen; bCount = xlen; break;
  }
}

void BDMA_Type6(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
  const bool bRemote = flags & (1U << 28);
  const bool bDirect = flags & (1U << 27);
  const bool bDup = flags & (3U << 26); //bDup = dup | direct
  const bool bRead = flags & (1U << 13);
  const int32 xsize = (int32)((flags >> 13) & 0x7F8U);
  const uint32 zcompare = (flags >> 1) & 0x07U;
  const uint32 bva = ((flags >> 7) & 0x06U) | (flags & 0x01U);
  const uint32 sdramBase = baseaddr & 0x7FFFFFFEU;
  const uint32 mpeBase = intaddr & 0x7FFFFFFCU;
  const int32 xlen = (int32)((xinfo >> 16) & 0x3FFU);
  const int32 xpos = (int32)(xinfo & 0x7FFU);
  const int32 ylen = (int32)((yinfo >> 16) & 0x3FFU);
  const int32 ypos = (int32)(yinfo & 0x7FFU);

  //Z comparison field 7: pixel only, MPE data is 32 bit without Z
  const bool bWithZ = (zcompare != 7);
  const uint32 mpeStride = bWithZ ? 2 : 1; //in scalars

  //base address is always a system address (absolute)
  uint32* const baseMemory = (uint32*)nuonEnv.GetPointerToMemory((sdramBase >> 23) & 0x1Fu, sdramBase, false);

  int32 aStart, aStep, bStart, bStep, aCount, bCount;
  BilinearWalkOrder(bva, xsize, xlen, ylen, aStart, aStep, bStart, bStep, aCount, bCount);

  uint32* const pDram = baseMemory + 2 * (ypos * xsize + xpos);

  if(bRead)
  {
    //internal address is: bRemote ? system address (but still in MPE memory) : local to MPE
    uint32* pMpe = (uint32*)nuonEnv.GetPointerToMemory(bRemote ? (mpeBase >> 23) & 0x1Fu : mpe.mpeIndex, mpeBase & 0x207FFFFF, false);

    for(int32 b = 0; b < bCount; b++)
    {
      for(int32 a = 0; a < aCount; a++)
      {
        const uint32* const p = pDram + 2 * (bStart + b * bStep + aStart + a * aStep);
        pMpe[0] = p[0];
        if(bWithZ)
          pMpe[1] = p[1];
        pMpe += mpeStride;
      }
    }
    return;
  }

  //source data, kept in memory (big endian) order
  const uint32* pSrc;
  uint32 dupValue[2];
  uint32 srcStep;
  if(bDup)
  {
    if(bDirect)
    {
      //Direct: intaddr is the data, used for both the pixel and the Z
      dupValue[0] = dupValue[1] = SwapBytes(intaddr);
    }
    else
    {
      //Dup but not direct: one MPE pixel repeated
      const uint32* const pMpe = (uint32*)nuonEnv.GetPointerToMemory(bRemote ? (mpeBase >> 23) & 0x1Fu : mpe.mpeIndex, mpeBase & 0x207FFFFF, false);
      dupValue[0] = pMpe[0];
      dupValue[1] = bWithZ ? pMpe[1] : pMpe[0];
    }
    pSrc = dupValue;
    srcStep = 0;
  }
  else
  {
    pSrc = (uint32*)nuonEnv.GetPointerToMemory(bRemote ? (mpeBase >> 23) & 0x1Fu : mpe.mpeIndex, mpeBase & 0x207FFFFF, false);
    srcStep = mpeStride;
  }

  for(int32 b = 0; b < bCount; b++)
  {
    for(int32 a = 0; a < aCount; a++)
    {
      uint32* const p = pDram + 2 * (bStart + b * bStep + aStart + a * aStep);
      if(!bWithZ)
        p[0] = pSrc[0];
      else if(!BilinearZInhibitsWrite(zcompare, SwapBytes(p[1]), SwapBytes(pSrc[1])))
      {
        p[0] = pSrc[0];
        p[1] = pSrc[1];
      }
      pSrc += srcStep;
    }
  }
}

void BDMA_Type7(MPE& mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr)
{
  const bool bRemote = flags & (1U << 28);
  const bool bDirect = flags & (1U << 27);
  const bool bDup = flags & (3U << 26); //bDup = dup | direct
  const int32 xsize = (int32)((flags >> 13) & 0x7F8U);
  const uint32 bva = ((flags >> 7) & 0x06U) | (flags & 0x01U);
  const uint32 sdramBase = baseaddr & 0x7FFFFFFEU;
  const uint32 mpeBase = intaddr & 0x7FFFFFFCU;
  const int32 xlen = (int32)((xinfo >> 16) & 0x3FFU);
  const int32 xpos = (int32)(xinfo & 0x7FFU);
  const int32 ylen = (int32)((yinfo >> 16) & 0x3FFU);
  const int32 ypos = (int32)(yinfo & 0x7FFU);

  uint32* const baseMemory = (uint32*)nuonEnv.GetPointerToMemory((sdramBase >> 23) & 0x1Fu, sdramBase, false);

  int32 aStart, aStep, bStart, bStep, aCount, bCount;
  BilinearWalkOrder(bva, xsize, xlen, ylen, aStart, aStep, bStart, bStep, aCount, bCount);

  uint32* const pDram = baseMemory + 2 * (ypos * xsize + xpos);

  //source Z values, kept in memory (big endian) order
  const uint32* pSrc;
  uint32 dupValue;
  uint32 srcStep;
  if(bDirect)
  {
    dupValue = SwapBytes(intaddr);
    pSrc = &dupValue;
    srcStep = 0;
  }
  else
  {
    pSrc = (uint32*)nuonEnv.GetPointerToMemory(bRemote ? (mpeBase >> 23) & 0x1Fu : mpe.mpeIndex, mpeBase & 0x207FFFFF, false);
    srcStep = bDup ? 0 : 1;
  }

  for(int32 b = 0; b < bCount; b++)
  {
    for(int32 a = 0; a < aCount; a++)
    {
      pDram[2 * (bStart + b * bStep + aStart + a * aStep) + 1] = *pSrc;
      pSrc += srcStep;
    }
  }
}
