#include "basetypes.h"
#include "byteswap.h"
#include "ExecuteMEM.h"
#include "InstructionCache.h"
#include "mpe.h"
#include "NuonMemoryMap.h"
#include "NuonEnvironment.h"

#define MIP(mip_me) (((uint32)(mip_me)) >> BilinearInfo_XYMipmap(control))
static constexpr uint32 tilemask[16] = { 0xFFFF,0x7FFF,0x3FFF,0x1FFF,0xFFF,0x7FF,0x3FF,0x1FF,0xFF,0x7F,0x3F,0x1F,0xF,0x7,0x3,0x1 }; // already shifted by 16

static constexpr int8 pixel_type_width[16] = {
-2,//Type 0: MPEG Pixel (macroblock size of 16 bytes)
-1,//Type 1: 4 bit (must be accessed in groups of four)
1, //Type 2: 16 bit
0, //Type 3: 8 bit (must be accessed in groups of two)
2, //Type 4: 32 bit
2, //Type 5: 16 bit + 16 bit Z
3, //Type 6: 32 bit + 32 bit Z
0, //Type 7: Reserved
0, //Type 8: Byte
1, //Type 9: Word
2, //Type 10: Scalar
0, //Type 11: Reserved
3, //Type 12: Short Vector
4, //Type 13: Vector
0, //Type 14: Reserved
0  //Type 15: Reserved
};

extern NuonEnvironment nuonEnv;

//Byte offset of a bilinear address: the pixel offset scaled by the pixel width. MPEG and 4-bit
//pixels (negative widths) take the byte address, as the pixel loads do (a negative shift count
//would move the offset into the top address bits)
static inline uint32 BilinearByteOffset(const uint32 offset, const uint32 control)
{
  const int8 pixwidth = BilinearInfo_PixelWidth(pixel_type_width, control);
  return (pixwidth >= 0) ? (offset << pixwidth) : (offset >> 1);
}

static uint16 mirrorLookup[65536]; // = bit-reversal

static uint8 satColY[1024];
static uint8 satColCrCb[2048]; // last 1024 are for Chnorm

static uint8 satColY16[1024];
static uint8 satColCrCb16[2048]; // last 1024 are for Chnorm

void GenerateMirrorLookupTable()
{
    uint8 mirrorLookup8[256];
    for (uint32 i = 0; i <= 0xFF; i++)
    {
        uint8 mirror = 0;
        mirror |= ((i & 0x01) << 7) & 0x80;
        mirror |= ((i & 0x02) << 5) & 0x40;
        mirror |= ((i & 0x04) << 3) & 0x20;
        mirror |= ((i & 0x08) << 1) & 0x10;
        mirror |= ((i & 0x10) >> 1) & 0x08;
        mirror |= ((i & 0x20) >> 3) & 0x04;
        mirror |= ((i & 0x40) >> 5) & 0x02;
        mirror |= ((i & 0x80) >> 7) & 0x01;

        mirrorLookup8[i] = mirror;
    }

    for (uint32 i = 0; i <= 0xFFFF; i++)
    {
        union {
            struct { uint8 u8[2]; };
            uint16 u16;
        } xtmp;
#ifdef NUANCE_LITTLE_ENDIAN
        xtmp.u8[1] = mirrorLookup8[i&0xFF];
        xtmp.u8[0] = mirrorLookup8[(i>>8)&0xFF];
#else
        xtmp.u8[0] = mirrorLookup8[i&0xFF];
        xtmp.u8[1] = mirrorLookup8[(i>>8)&0xFF];
#endif
        mirrorLookup[i] = xtmp.u16;
    }
}

inline void SaturateColorComponentsOrg(uint32 &Y, uint32 &Cr, uint32 &Cb, const bool bChnorm)
{
  // Y is unsigned 2.14 in bits 31-16. Per the MPE architecture manual (pixel data
  // types: "For stores, the pixel value is saturated ... so that the Y value lies in
  // the range 0-1 ($00 to $FF)"), [1,2) saturates to $FF and negative values
  // ([-2,0), bits 31-30 = 10 or 11) saturate to $00, not $FF. Verified against a
  // real Samsung Extiva: VLM-2 effects 92, 147 and 148 overdrive their feedback
  // (decay above 1, or negative) and show deep colours there, not white/pastels.
  const uint32 YLookup[4] = {(Y >> (16 + 13 - 7)) & 0xFFU,0xFFU,0x00U,0x00U};
  Y = YLookup[Y >> (16 + 14)];

  switch(Cr >> (16+14))
  {
    case 0:
      //If chnorm bit is set, clamp to 0x7F
      if(bChnorm && ((Cr>>16) > 0x1FFFu))
        Cr = 0x7F;
      else
        Cr = (Cr >> (16 + 13 - 7)) & 0xFFU;
      break;
    case 1:
      //clamp to 0x7F or 0xFF
      Cr = bChnorm ? 0x7F : 0xFF;
      break;
    case 2:
      //clamp to 0x80 or 0x00
      Cr = bChnorm ? 0x80 : 0x00;
      break;
    case 3:
      //Clamp to 0x80 or 0x00
      if(bChnorm && ((Cr>>16) < 0xE000u))
        Cr = 0x80;
      else
      {
        if(bChnorm)
          Cr = (Cr >> (16 + 13 - 7)) & 0xFFU;
        else
          Cr = 0x00;
      }
      break;
  }

  switch(Cb >> (16+14))
  {
    case 0:
      //If chnorm bit is set, clamp to 0x7F
      if(bChnorm && ((Cb>>16) > 0x1FFFu))
        Cb = 0x7F;
      else
        Cb = (Cb >> (16 + 13 - 7)) & 0xFFU;
      break;
    case 1:
      //clamp to 0x7F or 0xFF
      Cb = bChnorm ? 0x7F : 0xFF;
      break;
    case 2:
      //clamp to 0x80 or 0x00
      Cb = bChnorm ? 0x80 : 0x00;
      break;
    case 3:
      //Clamp to 0x80 or 0x00
      if(bChnorm && ((Cb>>16) < 0xE000u))
        Cb = 0x80;
      else
      {
        if(bChnorm)
          Cb = (Cb >> (16 + 13 - 7)) & 0xFFU;
        else
          Cb = 0x00;
      }
      break;
  }

  if(bChnorm)
  {
    Cr = (Cr + 0x80) & 0xFFU;
    Cb = (Cb + 0x80) & 0xFFU;
  }
}

__forceinline uint32 SaturateColorComponents32bit(uint32 Y, uint32 Cr, uint32 Cb, const uint32 ChnormOffset)
{
  /*uint32 Y2 = Y;
  uint32 Cr2 = Cr;
  uint32 Cb2 = Cb;
  SaturateColorComponentsOrg(Y2, Cr2, Cb2, bChnorm);*/

  Y  = satColY[Y >> 22];
  Cr = satColCrCb[(Cr >> 22) + ChnormOffset];
  Cb = satColCrCb[(Cb >> 22) + ChnormOffset];

  /*assert(Y2 == Y);
  assert(Cr2 == Cr);
  assert(Cb2 == Cb);*/

#ifdef NUANCE_LITTLE_ENDIAN
  return Y | (Cr << 8) | (Cb << 16);
#else
  return (Y << 24) | (Cr << 16) | (Cb << 8);
#endif
}

__forceinline uint16 SaturateColorComponents16bitSwapped(uint32 Y, uint32 Cr, uint32 Cb, const uint32 ChnormOffset)
{
  Y  = satColY16[Y >> 22];
  Cr = satColCrCb16[(Cr >> 22) + ChnormOffset];
  Cb = satColCrCb16[(Cb >> 22) + ChnormOffset];

#ifdef NUANCE_LITTLE_ENDIAN
  return (uint16)Y | SwapBytes((uint16)((Cr << 5) | Cb));
#else
  return (uint16)((Y << 8) | (Cr << 5) | Cb);
#endif
}

void GenerateSaturateColorTables()
{
  for (uint32 i = 0; i < 1024; ++i)
  {
    uint32 Y  = i << 22;
    uint32 Cr = i << 22;
    uint32 Cb = i << 22;
    SaturateColorComponentsOrg(Y, Cr, Cb, true);
    satColCrCb[i+1024] = Cr; // Chnorm variant
    satColCrCb16[i+1024] = (Cr & 0xF8) >> 3; // Chnorm variant

    Y  = i << 22;
    Cr = i << 22;
    Cb = i << 22;
    SaturateColorComponentsOrg(Y, Cr, Cb, false);
    satColY[i] = Y;
    satColCrCb[i] = Cr;
    satColY16[i] = Y & 0xFC;
    satColCrCb16[i] = (Cr & 0xF8) >> 3;
  }
}

inline uint32 CalculateBilinearAddress(MPE &mpe, const uint32 control, uint32 x, uint32 y)
{
  x>>=16;
  y>>=16;

  if ((x|y) == 0) // quick computation possible?
    return 0;

  if (BilinearInfo_XRev(control))
    x = mirrorLookup[x];
  if (BilinearInfo_YRev(control))
    y = mirrorLookup[y];

  mpe.ba_mipped_xoffset = MIP(x & tilemask[BilinearInfo_XTile(control)]);
  return MIP(y & tilemask[BilinearInfo_YTile(control)]) * MIP(BilinearInfo_XYWidth(control)) + mpe.ba_mipped_xoffset;
}

// leave __fastcall here!
uint32 __fastcall GetBilinearAddress(const uint32 xy, const uint32 control)
{
  if (xy == 0) // quick computation possible?
    return 0;

  uint32 x = xy>>16;
  uint32 y = xy&0xFFFFu;

  const int8 pixwidth = BilinearInfo_PixelWidth(pixel_type_width,control);

  uint32 mipped_xoffset;
  if (x == 0) // quick computation possible?
    mipped_xoffset = 0;
  else
  {
    if (BilinearInfo_XRev(control))
      x = mirrorLookup[x];

    mipped_xoffset = MIP(x & tilemask[BilinearInfo_XTile(control)]);
  }

  uint32 offset;
  if (y == 0) // quick computation possible?
    offset = mipped_xoffset;
  else
  {
    if (BilinearInfo_YRev(control))
      y = mirrorLookup[y];

    offset = MIP(y & tilemask[BilinearInfo_YTile(control)]) * MIP(BilinearInfo_XYWidth(control)) + mipped_xoffset;
  }

  return (pixwidth >= 0) ? (offset << pixwidth) : //Everything but 4-bit pixels and MPEG
                           ((offset >> 1) | (mipped_xoffset<<31)); //4-bit pixels, store single/lowest bit for later-on addressing in MSB (see _LoadPixelAbsolute)
}

void Execute_Mirror(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 x = pRegs[nuance.fields[FIELD_MEM_FROM]];

  x = (((x & 0xaaaaaaaa) >> 1) | ((x & 0x55555555) << 1));
  x = (((x & 0xcccccccc) >> 2) | ((x & 0x33333333) << 2));
  x = (((x & 0xf0f0f0f0) >> 4) | ((x & 0x0f0f0f0f) << 4));
  x = (((x & 0xff00ff00) >> 8) | ((x & 0x00ff00ff) << 8));

  mpe.regs[nuance.fields[FIELD_MEM_TO]] = ((x >> 16) | (x << 16));
}

void Execute_MV_SImmediate(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  mpe.regs[nuance.fields[FIELD_MEM_TO]] = (uint32_t)nuance.fields[FIELD_MEM_FROM];
}

void Execute_MV_SScalar(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  mpe.regs[nuance.fields[FIELD_MEM_TO]] = pRegs[nuance.fields[FIELD_MEM_FROM]];
}

void Execute_MV_V(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 src  = (uint32_t)nuance.fields[FIELD_MEM_FROM];
  const uint32 dest = (uint32_t)nuance.fields[FIELD_MEM_TO];

  mpe.regs[dest    ] = pRegs[src];
  mpe.regs[dest + 1] = pRegs[src + 1];
  mpe.regs[dest + 2] = pRegs[src + 2];
  mpe.regs[dest + 3] = pRegs[src + 3];
}

void Execute_PopVector(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32* const srcPtr = (uint32 *)&(mpe.dtrom[mpe.sp & MPE_VALID_MEMORY_MASK]);
  uint32 dest_vector[4] = {srcPtr[0],srcPtr[1],srcPtr[2],srcPtr[3]};

  uint32* const destPtr = (uint32 *)&(mpe.regs[nuance.fields[FIELD_MEM_TO]]);

  SwapVectorBytes(dest_vector);

  destPtr[0] = dest_vector[0];
  destPtr[1] = dest_vector[1];
  destPtr[2] = dest_vector[2];
  destPtr[3] = dest_vector[3];

  mpe.sp += 16;
}

void Execute_PopVectorRz(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32* const srcPtr = (uint32 *)&(mpe.dtrom[mpe.sp & MPE_VALID_MEMORY_MASK]);
  uint32 dest_vector[4] = {srcPtr[0],srcPtr[1],srcPtr[2],srcPtr[3]};

  uint32* const destPtr = (uint32 *)&mpe.regs[nuance.fields[FIELD_MEM_TO]];

  SwapVectorBytes(dest_vector);

  destPtr[0] = dest_vector[0];
  destPtr[1] = dest_vector[1];
  destPtr[2] = dest_vector[2];
  //rz holds an instruction address; hardware forces bit 0 to 0 (16-bit alignment)
  mpe.rz = dest_vector[3] & 0xFFFFFFFEU;

  mpe.sp += 16;
}

void Execute_PopScalarRzi1(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32* const srcPtr = (uint32 *)&(mpe.dtrom[mpe.sp & MPE_VALID_MEMORY_MASK]);
  uint32 dest_vector[4] = {srcPtr[0],srcPtr[1],srcPtr[2],srcPtr[3]};

  SwapVectorBytes(dest_vector);

  mpe.regs[nuance.fields[FIELD_MEM_TO]] = dest_vector[0];
  mpe.cc = dest_vector[1];
  //rzi1/rz hold instruction addresses; hardware forces bit 0 to 0 (16-bit alignment)
  mpe.rzi1 = dest_vector[2] & 0xFFFFFFFEU;
  mpe.rz = dest_vector[3] & 0xFFFFFFFEU;

  mpe.sp += 16;
}

void Execute_PopScalarRzi2(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32* const srcPtr = (uint32 *)&(mpe.dtrom[mpe.sp & MPE_VALID_MEMORY_MASK]);
  uint32 dest_vector[4] = {srcPtr[0],srcPtr[1],srcPtr[2],srcPtr[3]};

  SwapVectorBytes(dest_vector);

  mpe.regs[nuance.fields[FIELD_MEM_TO]] = dest_vector[0];
  mpe.cc = dest_vector[1];
  //rzi2/rz hold instruction addresses; hardware forces bit 0 to 0 (16-bit alignment)
  mpe.rzi2 = dest_vector[2] & 0xFFFFFFFEU;
  mpe.rz = dest_vector[3] & 0xFFFFFFFEU;

  mpe.sp += 16;
}

void Execute_PushVector(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  mpe.sp -= 16;

  const uint32* const pVal = &(pRegs[nuance.fields[FIELD_MEM_FROM]]);
  uint32 src_vector[4] = {pVal[0],pVal[1],pVal[2],pVal[3]};

  uint32* const destPtr = (uint32 *)&(mpe.dtrom[mpe.sp & MPE_VALID_MEMORY_MASK]);

  SwapVectorBytes(src_vector);

  destPtr[0] = src_vector[0];
  destPtr[1] = src_vector[1];
  destPtr[2] = src_vector[2];
  destPtr[3] = src_vector[3];
}

void Execute_PushVectorRz(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  mpe.sp -= 16;

  const uint32* const pVal = &(pRegs[nuance.fields[FIELD_MEM_FROM]]);
  uint32 src_vector[4] = {pVal[0],pVal[1],pVal[2],pRegs[RZ_REG+0]};

  uint32* const destPtr = (uint32 *)&(mpe.dtrom[mpe.sp & MPE_VALID_MEMORY_MASK]);

  SwapVectorBytes(src_vector);

  destPtr[0] = src_vector[0];
  destPtr[1] = src_vector[1];
  destPtr[2] = src_vector[2];
  destPtr[3] = src_vector[3];
}

void Execute_PushScalarRzi1(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  mpe.sp -= 16;

  uint32 src_vector[4] = {pRegs[nuance.fields[FIELD_MEM_FROM]],mpe.tempCC,pRegs[RZ_REG+1],pRegs[RZ_REG+0]};

  uint32* const destPtr = (uint32 *)&(mpe.dtrom[mpe.sp & MPE_VALID_MEMORY_MASK]);

  SwapVectorBytes(src_vector);

  destPtr[0] = src_vector[0];
  destPtr[1] = src_vector[1];
  destPtr[2] = src_vector[2];
  destPtr[3] = src_vector[3];
}

void Execute_PushScalarRzi2(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  mpe.sp -= 16;

  uint32 src_vector[4] = {pRegs[nuance.fields[FIELD_MEM_FROM]],mpe.tempCC,pRegs[RZ_REG+2],pRegs[RZ_REG+0]};

  uint32* const destPtr = (uint32 *)&(mpe.dtrom[mpe.sp & MPE_VALID_MEMORY_MASK]);

  SwapVectorBytes(src_vector);

  destPtr[0] = src_vector[0];
  destPtr[1] = src_vector[1];
  destPtr[2] = src_vector[2];
  destPtr[3] = src_vector[3];
}

void Execute_LoadScalarControlRegisterAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  mpe.regs[nuance.fields[FIELD_MEM_TO]] = mpe.ReadControlRegister((uint32_t)nuance.fields[FIELD_MEM_FROM] - MPE_CTRL_BASE, pRegs);
}

void Execute_LoadByteAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 data = *((uint8 *)nuance.fields[FIELD_MEM_POINTER]);
  data <<= 24;

  mpe.regs[nuance.fields[FIELD_MEM_TO]] = data;
}

void Execute_LoadWordAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 data = ((uint32)(*((uint8 *)nuance.fields[FIELD_MEM_POINTER]))) << 24;
  data |= ((uint32)( *((uint8 *)(nuance.fields[FIELD_MEM_POINTER]+1)) )) << 16;

  mpe.regs[nuance.fields[FIELD_MEM_TO]] = data;
}

void Execute_LoadScalarAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  mpe.regs[nuance.fields[FIELD_MEM_TO]] = SwapBytes(*((uint32 *)nuance.fields[FIELD_MEM_POINTER]));
}

void Execute_LoadScalarLinear(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 dest = (uint32_t)nuance.fields[FIELD_MEM_TO];
  const uint32 address = pRegs[nuance.fields[FIELD_MEM_FROM]];

  if((address < MPE_CTRL_BASE) || (address >= MPE_RESV_BASE))
  {
    mpe.regs[dest] = SwapBytes(*((uint32 *)nuonEnv.GetPointerToMemory(mpe.mpeIndex, address & 0xFFFFFFFC)));
  }
  else
  {
    mpe.regs[dest] = mpe.ReadControlRegister(address - MPE_CTRL_BASE, pRegs);
  }
}

void Execute_LoadVectorAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 * const srcPtr = (uint32 *)nuance.fields[FIELD_MEM_POINTER];

  uint32* const destPtr = &mpe.regs[nuance.fields[FIELD_MEM_TO]];

  destPtr[0] = srcPtr[0];
  destPtr[1] = srcPtr[1];
  destPtr[2] = srcPtr[2];
  destPtr[3] = srcPtr[3];

  SwapVectorBytes(destPtr);
}

void Execute_LoadVectorControlRegisterAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 dest = (uint32_t)nuance.fields[FIELD_MEM_TO];
  const uint32 address = (uint32_t)nuance.fields[FIELD_MEM_FROM];

  mpe.regs[dest    ] = mpe.ReadControlRegister(address      - MPE_CTRL_BASE, pRegs);
  mpe.regs[dest + 1] = mpe.ReadControlRegister(address + 4  - MPE_CTRL_BASE, pRegs);
  mpe.regs[dest + 2] = mpe.ReadControlRegister(address + 8  - MPE_CTRL_BASE, pRegs);
  mpe.regs[dest + 3] = mpe.ReadControlRegister(address + 12 - MPE_CTRL_BASE, pRegs);
}

// leave __fastcall here!
void __fastcall _LoadPixelAbsolute(MPE* const __restrict mpe, const void* const __restrict memPtr)
{
  const uint32 control = mpe->ba_control;
  uint32* const __restrict regs = mpe->regs+mpe->ba_reg_offset;
  const uint32 pixType = BilinearInfo_XYType(control);
  const bool bChnorm = BilinearInfo_XYChnorm(control);

  switch(pixType)
  {
    case 0x0:
      //MPEG
      return;
    case 0x1:
    {
      //4 bit
      //The initial xoffset is guaranteed to start at the first pixel of a group of four.
      //This means that for even values of X, the pixel bits to be extracted are always [7:4]
      //and for odd values of X, the pixel bits to be extracted are [3:0]
      //
      //The Nibble selector is stored in bit 31 of ba_mipped_xoffset, which GetBilinearAddress
      //packs into its returned address (see ExecuteMEM.cpp and the MOVRM into ba_mipped_xoffset in EmitMEM.cpp's bilinear LD_P paths).
      //Note that Execute_LoadPixelAbsolute instead reads bit 0 (set by CalculateBilinearAddress) - both bits hold the same X parity
      //in their respective bilinear path, but the conventions are not interchangeable!
      //For Linear/Absolute LD_P with 4-bit pixels, ba_mipped_xoffset is not freshly written by
      //either path - nibble-selector semantics are also undefined per the NUON OEM spec AFAIK (the only
      //documented 4-bit LD_P pattern is bilinear; linear LD_P with linpix_type=1 is not explicitly mentioned
      //and "boundary alignment" is incoherent for sub-byte pixels)
      //!! may need to be revisited!
      const uint32 pixelData8 = *((uint8 *)memPtr);
      const uint32 pixelData32 = (mpe->ba_mipped_xoffset&0x80000000u) ? (pixelData8 & 0x0FU) : (pixelData8 >> 4);
      regs[0] = (mpe->clutbase & 0xFFFFFFC0U) | (pixelData32 << 2);
      regs[1] = 0;
      regs[2] = 0;
      return;
    }
    case 0x2:
    case 0x5:
    {
      //16+16Z
      const uint16 pixelData16 = SwapBytes(*((uint16*)memPtr));
      regs[0] = ((uint32)pixelData16 << 14) & (0xFCU << 22);
      regs[1] = ((uint32)pixelData16 << 20) & (0xF8U << 22);
      regs[2] = ((uint32)pixelData16 << 25) & (0xF8U << 22);

      if(bChnorm)
      {
        regs[1] = (regs[1] - 0x20000000U) & 0xFE000000U;
        regs[2] = (regs[2] - 0x20000000U) & 0xFE000000U;
      }

      return;
    }
    case 0x3:
    {
      //8 bit
      const uint32 pixelData32 = *((uint8 *)memPtr);
      regs[0] = (mpe->clutbase & 0xFFFFFC00U) | (pixelData32 << 2);
      regs[1] = 0;
      regs[2] = 0;
      return;
    }
    case 0x4:
    case 0x6:
    {
      //32 bit or 32+32Z (both behave the same for LD_P)
      const uint32 pixelData32 = *((uint32*)memPtr);
#if 0 // SSSE3 check needed!
      __m128i tmp0 = _mm_shuffle_epi8(_mm_cvtsi32_si128(pixelData32), _mm_set_epi8(-1,-1,-1,-1, 2,-1,-1,-1, 1,-1,-1,-1, 0,-1,-1,-1));
      tmp0 = _mm_srli_epi32(tmp0, 2);
      if (bChnorm)
      {
        tmp0 = _mm_sub_epi32(tmp0, _mm_set_epi32(0, 0x20000000U, 0x20000000U, 0));
        tmp0 = _mm_and_si128(tmp0, _mm_set_epi32(0xFFFFFFFFU, 0xFFC00000U, 0xFFC00000U, 0xFFFFFFFFU));
      }

      const unsigned int regs3 = regs[3]; //!! meh
      _mm_store_si128((__m128i*)regs, tmp0); //!! is this always aligned?
      regs[3] = regs3;
#else
#ifdef NUANCE_LITTLE_ENDIAN
      regs[0] = (pixelData32 << 22) & (0xFFU << 22);
      regs[1] = (pixelData32 << 14) & (0xFFU << 22);
      regs[2] = (pixelData32 <<  6) & (0xFFU << 22);
#else
      regs[0] = (pixelData32 >>  2) & (0xFFU << 22);
      regs[1] = (pixelData32 <<  6) & (0xFFU << 22);
      regs[2] = (pixelData32 << 14) & (0xFFU << 22);
#endif

      if(bChnorm)
      {
        regs[1] = (regs[1] - 0x20000000U) & 0xFFC00000U;
        regs[2] = (regs[2] - 0x20000000U) & 0xFFC00000U;
      }
#endif
      //Type 6: the pixel's low byte, unused in the manual, comes along in
      //Vn[2] bits 7-0 (measured on a Samsung DVD-N501 by nuon-probe)
      if(pixType == 0x6)
#ifdef NUANCE_LITTLE_ENDIAN
        regs[2] |= pixelData32 >> 24;
#else
        regs[2] |= pixelData32 & 0xFFu;
#endif
      return;
    }
  }
}

void Execute_LoadPixelAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  void * const memPtr = (void *)((uint32 *)nuance.fields[FIELD_MEM_POINTER]);
  const uint32 dest = (uint32_t)nuance.fields[FIELD_MEM_TO];

  uint32 pixType;
  bool bChnorm;
  if(nuance.fields[FIELD_MEM_INFO] & MEM_INFO_BILINEAR_UV)
  {
    pixType = BilinearInfo_XYType(pRegs[UVC_REG]);
    bChnorm = BilinearInfo_XYChnorm(pRegs[UVC_REG]);
  }
  else if(nuance.fields[FIELD_MEM_INFO] & MEM_INFO_BILINEAR_XY)
  {
    pixType = BilinearInfo_XYType(pRegs[XYC_REG]);
    bChnorm = BilinearInfo_XYChnorm(pRegs[XYC_REG]);
  }
  else
  {
    pixType = BilinearInfo_XYType(mpe.linpixctl);
    bChnorm = BilinearInfo_XYChnorm(mpe.linpixctl);
  }

  switch(pixType)
  {
    case 0x0:
      //MPEG
      return;
    case 0x1:
    {
      //4 bit
      //The initial xoffset is guaranteed to start at the first pixel of a group of four.
      //This means that for even values of X, the pixel bits to be extracted are always [7:4]
      //and for odd values of X, the pixel bits to be extracted are [3:0]
      //
      //Nibble selector is stored in bit 0 of ba_mipped_xoffset, set by CalculateBilinearAddress
      //(which stores MIP(x & tilemask)). The JIT's _LoadPixelAbsolute reads bit 31 instead -
      //both bits hold the same X parity in their respective bilinear path, but the conventions are
      //not interchangeable. For Linear/Absolute LD_P with 4-bit pixels, ba_mipped_xoffset is not
      //freshly written by either path - nibble-selector semantics are not explicitly mentioned in the NUON OEM
      //spec (the only documented 4-bit LD_P pattern is bilinear; linear LD_P with linpix_type=1
      //is missing and "boundary alignment" is incoherent for sub-byte pixels)
      //!! may need to be revisited!
      const uint32 pixelData8 = *((uint8 *)memPtr);
      const uint32 pixelData32 = (mpe.ba_mipped_xoffset&1u) ? (pixelData8 & 0x0FU) : (pixelData8 >> 4);
      mpe.regs[dest  ] = (mpe.clutbase & 0xFFFFFFC0U) | (pixelData32 << 2);
      mpe.regs[dest+1] = 0;
      mpe.regs[dest+2] = 0;
      return;
    }
    case 0x2:
    case 0x5:
    {
      //16+16Z
      const uint16 pixelData16 = SwapBytes(*((uint16*)memPtr));
      mpe.regs[dest  ] = ((uint32)pixelData16 << 14) & (0xFCU << 22);
      mpe.regs[dest+1] = ((uint32)pixelData16 << 20) & (0xF8U << 22);
      mpe.regs[dest+2] = ((uint32)pixelData16 << 25) & (0xF8U << 22);

      if(bChnorm)
      {
        mpe.regs[dest+1] = (mpe.regs[dest+1] - 0x20000000U) & 0xFE000000U;
        mpe.regs[dest+2] = (mpe.regs[dest+2] - 0x20000000U) & 0xFE000000U;
      }

      return;
    }
    case 0x3:
    {
      //8 bit
      const uint32 pixelData32 = *((uint8 *)memPtr);
      mpe.regs[dest  ] = (mpe.clutbase & 0xFFFFFC00U) | (pixelData32 << 2);
      mpe.regs[dest+1] = 0;
      mpe.regs[dest+2] = 0;
      return;
    }
    case 0x4:
    case 0x6:
    {
      //32 bit or 32+32Z (both behave the same for LD_P)
      const uint32 pixelData32 = *((uint32*)memPtr);
#ifdef NUANCE_LITTLE_ENDIAN
      mpe.regs[dest  ] = (pixelData32 << 22) & (0xFFU << 22);
      mpe.regs[dest+1] = (pixelData32 << 14) & (0xFFU << 22);
      mpe.regs[dest+2] = (pixelData32 <<  6) & (0xFFU << 22);
#else
      mpe.regs[dest  ] = (pixelData32 >>  2) & (0xFFU << 22);
      mpe.regs[dest+1] = (pixelData32 <<  6) & (0xFFU << 22);
      mpe.regs[dest+2] = (pixelData32 << 14) & (0xFFU << 22);
#endif

      if(bChnorm)
      {
        mpe.regs[dest+1] = (mpe.regs[dest+1] - 0x20000000U) & 0xFFC00000U;
        mpe.regs[dest+2] = (mpe.regs[dest+2] - 0x20000000U) & 0xFFC00000U;
      }
      //Type 6: the pixel's low byte, unused in the manual, comes along in
      //Vn[2] bits 7-0 (measured on a Samsung DVD-N501 by nuon-probe)
      if(pixType == 0x6)
#ifdef NUANCE_LITTLE_ENDIAN
        mpe.regs[dest+2] |= pixelData32 >> 24;
#else
        mpe.regs[dest+2] |= pixelData32 & 0xFFu;
#endif

      return;
    }
  }
}

// leave __fastcall here!
void __fastcall _LoadPixelZAbsolute(MPE* const __restrict mpe, const void* const __restrict memPtr)
{
  const uint32 control = mpe->ba_control;
  uint32* const __restrict regs = mpe->regs+mpe->ba_reg_offset;
  const uint32 pixType = BilinearInfo_XYType(control);
  const bool bChnorm = BilinearInfo_XYChnorm(control);

  switch(pixType)
  {
    case 0x0:
      //MPEG
      return;
    case 0x1:
      //4 bit
      return;
    case 0x2:
    {
      //16
      const uint16 pixelData16 = SwapBytes(*((uint16*)memPtr));
      regs[0] = ((uint32)pixelData16 << 14) & (0xFCU << 22);
      regs[1] = ((uint32)pixelData16 << 20) & (0xF8U << 22);
      regs[2] = ((uint32)pixelData16 << 25) & (0xF8U << 22);

      if(bChnorm)
      {
        regs[1] = (regs[1] - 0x20000000U) & 0xFE000000U;
        regs[2] = (regs[2] - 0x20000000U) & 0xFE000000U;
      }

      return;
    }
    case 0x5:
    {
      //16+16Z
      const uint32 pixelData32 = SwapBytes(*((uint32*)memPtr));
      regs[0] = (pixelData32 >> 2) & (0xFCU << 22);
      regs[1] = (pixelData32 << 4) & (0xF8U << 22);
      regs[2] = (pixelData32 << 9) & (0xF8U << 22);
      regs[3] = (pixelData32 << 16);

      if(bChnorm)
      {
        regs[1] = (regs[1] - 0x20000000U) & 0xFE000000U;
        regs[2] = (regs[2] - 0x20000000U) & 0xFE000000U;
      }

      return;
    }
    case 0x3:
      //8 bit
      return;
    case 0x4:
    case 0x6:
    {
      //32 bit
      const uint32 pixelData32 = ((uint32*)memPtr)[0];
#if 0 // SSSE3 check needed!
      __m128i tmp0 = _mm_shuffle_epi8(_mm_cvtsi32_si128(pixelData32), _mm_set_epi8(-1,-1,-1,-1, 2,-1,-1,-1, 1,-1,-1,-1, 0,-1,-1,-1));
      tmp0 = _mm_srli_epi32(tmp0, 2);
      if (bChnorm)
      {
        tmp0 = _mm_sub_epi32(tmp0, _mm_set_epi32(0, 0x20000000U, 0x20000000U, 0));
        tmp0 = _mm_and_si128(tmp0, _mm_set_epi32(0xFFFFFFFFU, 0xFFC00000U, 0xFFC00000U, 0xFFFFFFFFU));
      }

      _mm_store_si128((__m128i*)regs, tmp0); //!! is this always aligned?
#else
#ifdef NUANCE_LITTLE_ENDIAN
      regs[0] = (pixelData32 << 22) & (0xFFU << 22);
      regs[1] = (pixelData32 << 14) & (0xFFU << 22);
      regs[2] = (pixelData32 <<  6) & (0xFFU << 22);
#else
      regs[0] = (pixelData32 >>  2) & (0xFFU << 22);
      regs[1] = (pixelData32 <<  6) & (0xFFU << 22);
      regs[2] = (pixelData32 << 14) & (0xFFU << 22);
#endif

      if(bChnorm)
      {
        regs[1] = (regs[1] - 0x20000000U) & 0xFFC00000U;
        regs[2] = (regs[2] - 0x20000000U) & 0xFFC00000U;
      }
#endif
      //Type 6: the pixel's low byte, unused in the manual, comes along in
      //Vn[2] bits 7-0 (measured on a Samsung DVD-N501 by nuon-probe)
      if(pixType == 0x6)
#ifdef NUANCE_LITTLE_ENDIAN
        regs[2] |= pixelData32 >> 24;
#else
        regs[2] |= pixelData32 & 0xFFu;
#endif
      if(pixType == 0x4)
#ifdef NUANCE_LITTLE_ENDIAN
        regs[3] = (pixelData32 & 0xFF000000u);
#else
        regs[3] = (pixelData32 << 24);
#endif
      else //+32Z
        regs[3] = SwapBytes(((uint32*)memPtr)[1]);

      return;
    }
  }
}

void Execute_LoadPixelZAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  void * const memPtr = (void *)((uint32 *)nuance.fields[FIELD_MEM_POINTER]);
  const uint32 dest = (uint32_t)nuance.fields[FIELD_MEM_TO];
  
  uint32 pixType;
  bool bChnorm;
  if(nuance.fields[FIELD_MEM_INFO] & MEM_INFO_BILINEAR_UV)
  {
    pixType = BilinearInfo_XYType(pRegs[UVC_REG]);
    bChnorm = BilinearInfo_XYChnorm(pRegs[UVC_REG]);
  }
  else if(nuance.fields[FIELD_MEM_INFO] & MEM_INFO_BILINEAR_XY)
  {
    pixType = BilinearInfo_XYType(pRegs[XYC_REG]);
    bChnorm = BilinearInfo_XYChnorm(pRegs[XYC_REG]);
  }
  else
  {
    pixType = BilinearInfo_XYType(mpe.linpixctl);
    bChnorm = BilinearInfo_XYChnorm(mpe.linpixctl);
  }

  switch(pixType)
  {
    case 0x0:
      //MPEG
      return;
    case 0x1:
      //4 bit
      return;
    case 0x2:
    {
      //16
      const uint16 pixelData16 = SwapBytes(*((uint16*)memPtr));
      mpe.regs[dest  ] = ((uint32)pixelData16 << 14) & (0xFCU << 22);
      mpe.regs[dest+1] = ((uint32)pixelData16 << 20) & (0xF8U << 22);
      mpe.regs[dest+2] = ((uint32)pixelData16 << 25) & (0xF8U << 22);

      if(bChnorm)
      {
        mpe.regs[dest+1] = (mpe.regs[dest+1] - 0x20000000U) & 0xFE000000U;
        mpe.regs[dest+2] = (mpe.regs[dest+2] - 0x20000000U) & 0xFE000000U;
      }

      return;
    }
    case 0x5:
    {
      //16+16Z
      const uint32 pixelData32 = SwapBytes(*((uint32*)memPtr));
      mpe.regs[dest  ] = (pixelData32 >> 2) & (0xFCU << 22);
      mpe.regs[dest+1] = (pixelData32 << 4) & (0xF8U << 22);
      mpe.regs[dest+2] = (pixelData32 << 9) & (0xF8U << 22);
      mpe.regs[dest+3] = (pixelData32 << 16);

      if(bChnorm)
      {
        mpe.regs[dest+1] = (mpe.regs[dest+1] - 0x20000000U) & 0xFE000000U;
        mpe.regs[dest+2] = (mpe.regs[dest+2] - 0x20000000U) & 0xFE000000U;
      }

      return;
    }
    case 0x3:
      //8 bit
      return;
    case 0x4:
    case 0x6:
    {
      //32 bit
      const uint32 pixelData32 = ((uint32*)memPtr)[0];
#ifdef NUANCE_LITTLE_ENDIAN
      mpe.regs[dest  ] = (pixelData32 << 22) & (0xFFU << 22);
      mpe.regs[dest+1] = (pixelData32 << 14) & (0xFFU << 22);
      mpe.regs[dest+2] = (pixelData32 <<  6) & (0xFFU << 22);
#else
      mpe.regs[dest  ] = (pixelData32 >>  2) & (0xFFU << 22);
      mpe.regs[dest+1] = (pixelData32 <<  6) & (0xFFU << 22);
      mpe.regs[dest+2] = (pixelData32 << 14) & (0xFFU << 22);
#endif
      if(pixType == 0x4)
#ifdef NUANCE_LITTLE_ENDIAN
        mpe.regs[dest+3] = (pixelData32 & 0xFF000000u);
#else
        mpe.regs[dest+3] = (pixelData32 << 24);
#endif
      else //+32Z
        mpe.regs[dest+3] = SwapBytes(((uint32*)memPtr)[1]);

      if(bChnorm)
      {
        mpe.regs[dest+1] = (mpe.regs[dest+1] - 0x20000000U) & 0xFFC00000U;
        mpe.regs[dest+2] = (mpe.regs[dest+2] - 0x20000000U) & 0xFFC00000U;
      }
      //Type 6: the pixel's low byte, unused in the manual, comes along in
      //Vn[2] bits 7-0 (measured on a Samsung DVD-N501 by nuon-probe)
      if(pixType == 0x6)
#ifdef NUANCE_LITTLE_ENDIAN
        mpe.regs[dest+2] |= pixelData32 >> 24;
#else
        mpe.regs[dest+2] |= pixelData32 & 0xFFu;
#endif

      return;
    }
  }
}

void Execute_LoadByteLinear(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  // No CTRL-window handling: per NUON spec, MPE control registers are accessible
  // only via ld_s/st_s and ld_v/st_v (commrecv/commxmit). ld_b / ld_w / ld_sv into
  // CTRL space have no defined behavior, so the special-case used by ld_s / ld_v
  // is not needed here
  const uint32 address = pRegs[nuance.fields[FIELD_MEM_FROM]];

  const uint32 data = *((uint8 *)(nuonEnv.GetPointerToMemory(mpe.mpeIndex,address)));
  mpe.regs[nuance.fields[FIELD_MEM_TO]] = data << 24;
}

void Execute_LoadByteBilinearUV(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[UVC_REG],pRegs[INDEX_REG+REG_U],pRegs[INDEX_REG+REG_V]);
  address = (mpe.uvbase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[UVC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_HANDLER] = (size_t)Execute_LoadByteAbsolute;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  Execute_LoadByteAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadByteBilinearXY(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[XYC_REG],pRegs[INDEX_REG+REG_X],pRegs[INDEX_REG+REG_Y]);
  address = (mpe.xybase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[XYC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_HANDLER] = (size_t)Execute_LoadByteAbsolute;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  Execute_LoadByteAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadWordLinear(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  // No CTRL-window handling: per NUON spec, MPE control registers are accessible
  // only via ld_s/st_s and ld_v/st_v (commrecv/commxmit). ld_b / ld_w / ld_sv into
  // CTRL space have no defined behavior, so the special-case used by ld_s / ld_v
  // is not needed here
  const uint32 dest = (uint32_t)nuance.fields[FIELD_MEM_TO];
  const uint32 address = pRegs[nuance.fields[FIELD_MEM_FROM]];

  const uint8* const memPtr = (uint8 *)(nuonEnv.GetPointerToMemory(mpe.mpeIndex,address & 0xFFFFFFFE));
  uint32 data = ((uint32)memPtr[0]) << 24;
  data |= ((uint32)memPtr[1]) << 16;

  mpe.regs[dest] = data;
}

void Execute_LoadWordBilinearUV(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[UVC_REG],pRegs[INDEX_REG+REG_U],pRegs[INDEX_REG+REG_V]);
  address = (mpe.uvbase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[UVC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_HANDLER] = (size_t)Execute_LoadWordAbsolute;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  Execute_LoadWordAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadWordBilinearXY(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[XYC_REG],pRegs[INDEX_REG+REG_X],pRegs[INDEX_REG+REG_Y]);
  address = (mpe.xybase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[XYC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_HANDLER] = (size_t)Execute_LoadWordAbsolute;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  Execute_LoadWordAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadScalarBilinearUV(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[UVC_REG],pRegs[INDEX_REG+REG_U],pRegs[INDEX_REG+REG_V]);
  address = (mpe.uvbase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[UVC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_HANDLER] = (size_t)Execute_LoadScalarAbsolute;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  Execute_LoadScalarAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadScalarBilinearXY(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[XYC_REG],pRegs[INDEX_REG+REG_X],pRegs[INDEX_REG+REG_Y]);
  address = (mpe.xybase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[XYC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_HANDLER] = (size_t)Execute_LoadScalarAbsolute;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  Execute_LoadScalarAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadShortVectorAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 dest = (uint32_t)nuance.fields[FIELD_MEM_TO];
  const uint8 * const ptr = (uint8 *)nuance.fields[FIELD_MEM_POINTER];
  uint32 data[4] = {*((uint32 *)(ptr + 0)),*((uint32 *)(ptr + 2)),*((uint32 *)(ptr + 4)),*((uint32 *)(ptr + 6))};
  SwapVectorBytes(data);
  data[0] &= 0xFFFF0000;
  data[1] &= 0xFFFF0000;
  data[2] &= 0xFFFF0000;
  data[3] &= 0xFFFF0000;

  mpe.regs[dest    ] = data[0];
  mpe.regs[dest + 1] = data[1];
  mpe.regs[dest + 2] = data[2];
  mpe.regs[dest + 3] = data[3];
}

void Execute_LoadShortVectorLinear(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  // No CTRL-window handling: per NUON spec, MPE control registers are accessible
  // only via ld_s/st_s and ld_v/st_v (commrecv/commxmit). ld_b / ld_w / ld_sv into
  // CTRL space have no defined behavior, so the special-case used by ld_s / ld_v
  // is not needed here
  const uint32 dest = (uint32_t)nuance.fields[FIELD_MEM_TO];
  const uint8 * const ptr = (uint8 *)(nuonEnv.GetPointerToMemory(mpe.mpeIndex,pRegs[nuance.fields[FIELD_MEM_FROM]] & 0xFFFFFFF8));
  uint32 data[4] = {*((uint32 *)(ptr + 0)),*((uint32 *)(ptr + 2)),*((uint32 *)(ptr + 4)),*((uint32 *)(ptr + 6))};
  SwapVectorBytes(data);
  data[0] &= 0xFFFF0000;
  data[1] &= 0xFFFF0000;
  data[2] &= 0xFFFF0000;
  data[3] &= 0xFFFF0000;

  mpe.regs[dest    ] = data[0];
  mpe.regs[dest + 1] = data[1];
  mpe.regs[dest + 2] = data[2];
  mpe.regs[dest + 3] = data[3];
}

void Execute_LoadShortVectorBilinearUV(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[UVC_REG],pRegs[INDEX_REG+REG_U],pRegs[INDEX_REG+REG_V]);
  address = (mpe.uvbase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[UVC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_HANDLER] = (size_t)Execute_LoadShortVectorAbsolute;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  Execute_LoadShortVectorAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadShortVectorBilinearXY(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[XYC_REG],pRegs[INDEX_REG+REG_X],pRegs[INDEX_REG+REG_Y]);
  address = (mpe.xybase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[XYC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_HANDLER] = (size_t)Execute_LoadShortVectorAbsolute;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)mpe.GetPointerToMemoryBank(address);
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  Execute_LoadShortVectorAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadVectorLinear(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 address = pRegs[nuance.fields[FIELD_MEM_FROM]];
  uint32 * const destPtr = &mpe.regs[nuance.fields[FIELD_MEM_TO]];
  const uint32 * const srcPtr = (uint32 *)(nuonEnv.GetPointerToMemory(mpe.mpeIndex,address & 0xFFFFFFF0));

  if((address < MPE_CTRL_BASE) || (address >= MPE_RESV_BASE))
  {
    destPtr[0] = srcPtr[0];
    destPtr[1] = srcPtr[1];
    destPtr[2] = srcPtr[2];
    destPtr[3] = srcPtr[3];
    SwapVectorBytes(destPtr);
  }
  else
  {
    destPtr[0] = mpe.ReadControlRegister(address      - MPE_CTRL_BASE, pRegs);
    destPtr[1] = mpe.ReadControlRegister(address + 4  - MPE_CTRL_BASE, pRegs);
    destPtr[2] = mpe.ReadControlRegister(address + 8  - MPE_CTRL_BASE, pRegs);
    destPtr[3] = mpe.ReadControlRegister(address + 12 - MPE_CTRL_BASE, pRegs);
  }
}

void Execute_LoadVectorBilinearUV(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[UVC_REG],pRegs[INDEX_REG+REG_U],pRegs[INDEX_REG+REG_V]);
  address = (mpe.uvbase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[UVC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_HANDLER] = (size_t)Execute_LoadVectorAbsolute;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  Execute_LoadVectorAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadVectorBilinearXY(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[XYC_REG],pRegs[INDEX_REG+REG_X],pRegs[INDEX_REG+REG_Y]);
  address = (mpe.xybase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[XYC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_HANDLER] = (size_t)Execute_LoadVectorAbsolute;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  Execute_LoadVectorAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadPixelLinear(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 address = pRegs[nuance.fields[FIELD_MEM_FROM]];
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_LINEAR_INDIRECT;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_LoadPixelAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadPixelBilinearUV(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[UVC_REG],pRegs[INDEX_REG+REG_U],pRegs[INDEX_REG+REG_V]);
  const int8 pixwidth = BilinearInfo_PixelWidth(pixel_type_width,pRegs[UVC_REG]);
  if(pixwidth >= 0)
  {
    address = (mpe.uvbase & 0xFFFFFFFC) + (address << pixwidth);
  }
  else
  {
    //type1: 4-bit pixels
    address = (mpe.uvbase & 0xFFFFFFFC) + (address >> 1);
  }
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_BILINEAR_UV;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_LoadPixelAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadPixelBilinearXY(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[XYC_REG],pRegs[INDEX_REG+REG_X],pRegs[INDEX_REG+REG_Y]);
  const int8 pixwidth = BilinearInfo_PixelWidth(pixel_type_width,pRegs[XYC_REG]);
  if(pixwidth >= 0)
  {
    address = (mpe.xybase & 0xFFFFFFFC) + (address << pixwidth);
  }
  else
  {
    //type1: 4-bit pixels
    address = (mpe.xybase & 0xFFFFFFFC) + (address >> 1);
  }
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_BILINEAR_XY;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_LoadPixelAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadPixelZLinear(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 address = pRegs[nuance.fields[FIELD_MEM_FROM]];
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_LINEAR_INDIRECT;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_LoadPixelZAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadPixelZBilinearUV(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[UVC_REG],pRegs[INDEX_REG+REG_U],pRegs[INDEX_REG+REG_V]);
  address = (mpe.uvbase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[UVC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_BILINEAR_UV;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_LoadPixelZAbsolute(mpe,pRegs,newNuance);
}

void Execute_LoadPixelZBilinearXY(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[XYC_REG],pRegs[INDEX_REG+REG_X],pRegs[INDEX_REG+REG_Y]);
  address = (mpe.xybase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[XYC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_BILINEAR_XY;
  newNuance.fields[FIELD_MEM_TO] = nuance.fields[FIELD_MEM_TO];
  newNuance.fields[FIELD_MEM_FROM] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_LoadPixelZAbsolute(mpe,pRegs,newNuance);
}

void Execute_StoreScalarImmediate(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 * const destPtr = (uint32 *)nuance.fields[FIELD_MEM_POINTER];
  *destPtr = SwapBytes((uint32)nuance.fields[FIELD_MEM_FROM]);
}

void Execute_StoreScalarAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 * const destPtr = (uint32 *)nuance.fields[FIELD_MEM_POINTER];
  *destPtr = SwapBytes(pRegs[nuance.fields[FIELD_MEM_FROM]]);
}

void Execute_StoreScalarControlRegisterImmediate(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 reg = (uint32_t)nuance.fields[FIELD_MEM_TO];
  //normal control register write
  mpe.WriteControlRegister(reg - MPE_CTRL_BASE, (uint32_t)nuance.fields[FIELD_MEM_FROM]);
}

void Execute_StoreScalarLinear(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  // Trap-range check uses the raw address to match Emit_StoreScalarLinear's
  // raw-address range check. The 4-byte mask is applied only on the data path
  // (pointer dereference / WriteControlRegister offset), so JIT and interpreter
  // are bit-equivalent regardless of whether MPE_ITAGS_BASE / MPE_RESV_BASE are
  // aligned to the store width
  const uint32 raw_address = pRegs[nuance.fields[FIELD_MEM_TO]];
  const uint32 address = raw_address & 0xFFFFFFFC;

  if((raw_address < MPE_ITAGS_BASE) || (raw_address >= MPE_RESV_BASE))
  {
    uint32* const destPtr = (uint32 *)(nuonEnv.GetPointerToMemory(mpe.mpeIndex,address));
    *destPtr = SwapBytes(pRegs[nuance.fields[FIELD_MEM_FROM]]);
  }
  else
  {
    if((address & 0xFFFF0000) == MPE_ITAGS_BASE)
    {
      //the tag RAM also holds the data written to it, which code may use as data memory
      uint32* const destPtr = (uint32 *)(nuonEnv.GetPointerToMemory(mpe.mpeIndex,address));
      *destPtr = SwapBytes(pRegs[nuance.fields[FIELD_MEM_FROM]]);
      mpe.bInvalidateInstructionCaches = true;
    }
    else
    {
      mpe.WriteControlRegister(address - MPE_CTRL_BASE, pRegs[nuance.fields[FIELD_MEM_FROM]]);
    }
  }
}

void Execute_StoreScalarBilinearUV(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[UVC_REG],pRegs[INDEX_REG+REG_U],pRegs[INDEX_REG+REG_V]);
  address = (mpe.uvbase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[UVC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_BILINEAR_UV;
  newNuance.fields[FIELD_MEM_FROM] = nuance.fields[FIELD_MEM_FROM];
  newNuance.fields[FIELD_MEM_TO] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_StoreScalarAbsolute(mpe,pRegs,newNuance);
}

void Execute_StoreScalarBilinearXY(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[XYC_REG],pRegs[INDEX_REG+REG_X],pRegs[INDEX_REG+REG_Y]);
  address = (mpe.xybase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[XYC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_BILINEAR_XY;
  newNuance.fields[FIELD_MEM_FROM] = nuance.fields[FIELD_MEM_FROM];
  newNuance.fields[FIELD_MEM_TO] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_StoreScalarAbsolute(mpe,pRegs,newNuance);
}

void Execute_StoreScalarControlRegisterAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 reg = (uint32_t)nuance.fields[FIELD_MEM_TO];
  if(reg != 0x20500FF0)
  {
    mpe.WriteControlRegister(reg - MPE_CTRL_BASE, pRegs[nuance.fields[FIELD_MEM_FROM]]);
  }
  else
  {
    //syscall
  }
}

void Execute_StoreVectorControlRegisterAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 address = (uint32_t)nuance.fields[FIELD_MEM_TO];
  const uint32 * const srcPtr = &(pRegs[nuance.fields[FIELD_MEM_FROM]]);

  mpe.WriteControlRegister(address      - MPE_CTRL_BASE, srcPtr[0]);
  mpe.WriteControlRegister(address + 4  - MPE_CTRL_BASE, srcPtr[1]);
  mpe.WriteControlRegister(address + 8  - MPE_CTRL_BASE, srcPtr[2]);
  mpe.WriteControlRegister(address + 12 - MPE_CTRL_BASE, srcPtr[3]);
}

// leave __fastcall here!
void __fastcall _StorePixelAbsolute(const MPE* const __restrict mpe, void* const __restrict memPtr)
{
  const uint32 control = mpe->ba_control;
  const uint32 * const __restrict regs = mpe->regs+mpe->ba_reg_offset;
  const uint32 pixType = BilinearInfo_XYType(control);
  const uint32 ChnormOffset = BilinearInfo_XYChnorm(control) ? 1024 : 0;

  switch(pixType)
  {
    case 0x0:
      //MPEG
      return;
    case 0x1:
      //4 bit
      return;
    case 0x2:
    case 0x5:
    {
      //16 bit
      *((uint16 *)memPtr) = SaturateColorComponents16bitSwapped(regs[0], regs[1], regs[2], ChnormOffset);
      return;
    }
    case 0x3:
      //8 bit
      return;
    case 0x4:
    case 0x6:
    {
      //32 bit
      //Type 4 keeps the byte in memory; type 6 stores Vn[2] bits 7-0 there
      //(measured on a Samsung DVD-N501 by nuon-probe)
#ifdef NUANCE_LITTLE_ENDIAN
      const uint32 low = (pixType == 0x6) ? (regs[2] << 24) : (*((uint32*)memPtr) & 0xFF000000u);
#else
      const uint32 low = (pixType == 0x6) ? (regs[2] & 0xFFu) : (*((uint32*)memPtr) & 0xFFu);
#endif
      *((uint32 *)memPtr) = SaturateColorComponents32bit(regs[0], regs[1], regs[2], ChnormOffset) | low;
    }
  }
}

void Execute_StorePixelAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 src = (uint32_t)nuance.fields[FIELD_MEM_FROM];
  const uint32 address = (uint32_t)nuance.fields[FIELD_MEM_TO];
  void * const memPtr = (void *)(nuonEnv.GetPointerToMemory(mpe.mpeIndex,address));

  uint32 pixType;
  uint32 ChnormOffset;
  if(nuance.fields[FIELD_MEM_INFO] & MEM_INFO_BILINEAR_UV)
  {
    pixType = BilinearInfo_XYType(pRegs[UVC_REG]);
    ChnormOffset = BilinearInfo_XYChnorm(pRegs[UVC_REG]) ? 1024 : 0;
  }
  else if(nuance.fields[FIELD_MEM_INFO] & MEM_INFO_BILINEAR_XY)
  {
    pixType = BilinearInfo_XYType(pRegs[XYC_REG]);
    ChnormOffset = BilinearInfo_XYChnorm(pRegs[XYC_REG]) ? 1024 : 0;
  }
  else
  {
    pixType = BilinearInfo_XYType(mpe.linpixctl);
    ChnormOffset = BilinearInfo_XYChnorm(mpe.linpixctl) ? 1024 : 0;
  }

  switch(pixType)
  {
    case 0x0:
      //MPEG
      return;
    case 0x1:
      //4 bit
      return;
    case 0x2:
    case 0x5:
    {
      //16 bit
      *((uint16 *)memPtr) = SaturateColorComponents16bitSwapped(pRegs[src], pRegs[src+1], pRegs[src+2], ChnormOffset);
      return;
    }
    case 0x3:
      //8 bit
      return;
    case 0x4:
    case 0x6:
    {
      //32 bit
      //Type 4 keeps the byte in memory; type 6 stores Vn[2] bits 7-0 there
      //(measured on a Samsung DVD-N501 by nuon-probe)
#ifdef NUANCE_LITTLE_ENDIAN
      const uint32 low = (pixType == 0x6) ? (pRegs[src+2] << 24) : (*((uint32*)memPtr) & 0xFF000000u);
#else
      const uint32 low = (pixType == 0x6) ? (pRegs[src+2] & 0xFFu) : (*((uint32*)memPtr) & 0xFFu);
#endif
      *((uint32 *)memPtr) = SaturateColorComponents32bit(pRegs[src], pRegs[src+1], pRegs[src+2], ChnormOffset) | low;
    }
  }
}

// leave __fastcall here!
void __fastcall _StorePixelZAbsolute(const MPE* const __restrict mpe, void* const __restrict memPtr)
{
  const uint32 control = mpe->ba_control;
  const uint32 * const __restrict regs = mpe->regs+mpe->ba_reg_offset;
  const uint32 pixType = BilinearInfo_XYType(control);
  const uint32 ChnormOffset = BilinearInfo_XYChnorm(control) ? 1024 : 0;

  switch(pixType)
  {
    case 0x0:
      //MPEG
      return;
    case 0x1:
      //4 bit
      return;
    case 0x2:
    case 0x5:
    {
      //16 bit
      ((uint16 *)memPtr)[0] = SaturateColorComponents16bitSwapped(regs[0], regs[1], regs[2], ChnormOffset);
      //+16Z
      if(pixType == 0x5)
        ((uint16 *)memPtr)[1] = (uint16)SwapBytes(regs[3]);
      return;
    }
    case 0x3:
      //8 bit
      return;
    case 0x4:
    case 0x6:
    {
      //32 bit
      uint32 pixelData32 = SaturateColorComponents32bit(regs[0], regs[1], regs[2], ChnormOffset);
#ifdef NUANCE_LITTLE_ENDIAN
      if(pixType == 0x4)
        pixelData32 |= (regs[3] & 0xFF000000u);
      else //Vn[2] bits 7-0 (measured on a Samsung DVD-N501 by nuon-probe)
        pixelData32 |= (regs[2] << 24);
#else
      if(pixType == 0x4)
        pixelData32 |= (regs[3] >> 24);
      else
        pixelData32 |= (regs[2] & 0xFFu);
#endif
      ((uint32 *)memPtr)[0] = pixelData32;
      //+32Z
      if(pixType == 0x6)
        ((uint32 *)memPtr)[1] = SwapBytes(regs[3]);
      return;
    }
  }
}

void Execute_StorePixelZAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 src = (uint32_t)nuance.fields[FIELD_MEM_FROM];
  const uint32 address = (uint32_t)nuance.fields[FIELD_MEM_TO];
  //const uint32* const srcPtr = &(pRegs[src]);
  //uint16* const destPtr = (uint16 *)nuance.fields[FIELD_MEM_POINTER];

  void * const memPtr = (void *)(nuonEnv.GetPointerToMemory(mpe.mpeIndex,address));

  uint32 pixType;
  uint32 ChnormOffset;
  if(nuance.fields[FIELD_MEM_INFO] & MEM_INFO_BILINEAR_UV)
  {
    pixType = BilinearInfo_XYType(pRegs[UVC_REG]);
    ChnormOffset = BilinearInfo_XYChnorm(pRegs[UVC_REG]) ? 1024 : 0;
  }
  else if(nuance.fields[FIELD_MEM_INFO] & MEM_INFO_BILINEAR_XY)
  {
    pixType = BilinearInfo_XYType(pRegs[XYC_REG]);
    ChnormOffset = BilinearInfo_XYChnorm(pRegs[XYC_REG]) ? 1024 : 0;
  }
  else
  {
    pixType = BilinearInfo_XYType(mpe.linpixctl);
    ChnormOffset = BilinearInfo_XYChnorm(mpe.linpixctl) ? 1024 : 0;
  }

  switch(pixType)
  {
    case 0x0:
      //MPEG
      return;
    case 0x1:
      //4 bit
      return;
    case 0x2:
    case 0x5:
    {
      //16 bit
      ((uint16 *)memPtr)[0] = SaturateColorComponents16bitSwapped(pRegs[src], pRegs[src+1], pRegs[src+2], ChnormOffset);
      //+16Z
      if(pixType == 0x5)
        ((uint16 *)memPtr)[1] = (uint16)SwapBytes(pRegs[src+3]);
      return;
    }
    case 0x3:
      //8 bit
      return;
    case 0x4:
    case 0x6:
    {
      //32 bit
      uint32 pixelData32 = SaturateColorComponents32bit(pRegs[src], pRegs[src+1], pRegs[src+2], ChnormOffset);
#ifdef NUANCE_LITTLE_ENDIAN
      if(pixType == 0x4)
        pixelData32 |= (pRegs[src+3] & 0xFF000000u);
      else //Vn[2] bits 7-0 (measured on a Samsung DVD-N501 by nuon-probe)
        pixelData32 |= (pRegs[src+2] << 24);
#else
      if(pixType == 0x4)
        pixelData32 |= (pRegs[src+3] >> 24);
      else
        pixelData32 |= (pRegs[src+2] & 0xFFu);
#endif
      ((uint32 *)memPtr)[0] = pixelData32;
      //+32Z
      if(pixType == 0x6)
        ((uint32 *)memPtr)[1] = SwapBytes(pRegs[src+3]);
      return;
    }
  }
}

void Execute_StoreShortVectorAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32* const srcPtr = &pRegs[nuance.fields[FIELD_MEM_FROM]];
  uint16* const destPtr = (uint16 *)nuance.fields[FIELD_MEM_POINTER];

  destPtr[0] = srcPtr[0] >> 16U;
  destPtr[1] = srcPtr[1] >> 16U;
  destPtr[2] = srcPtr[2] >> 16U;
  destPtr[3] = srcPtr[3] >> 16U;
  SwapShortVectorBytes((uint16 *)destPtr);
}

void Execute_StoreShortVectorLinear(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  // No CTRL-window handling: per NUON spec, MPE control registers are accessible
  // only via ld_s/st_s and ld_v/st_v (commrecv/commxmit). st_sv into CTRL space
  // has no defined behavior, so the special-case used by st_s / st_v is not
  // needed here
  const uint32* const srcPtr = &pRegs[nuance.fields[FIELD_MEM_FROM]];
  uint16* const destPtr = (uint16 *)(nuonEnv.GetPointerToMemory(mpe.mpeIndex,pRegs[nuance.fields[FIELD_MEM_TO]] & 0xFFFFFFF8));

  destPtr[0] = srcPtr[0] >> 16U;
  destPtr[1] = srcPtr[1] >> 16U;
  destPtr[2] = srcPtr[2] >> 16U;
  destPtr[3] = srcPtr[3] >> 16U;
  SwapShortVectorBytes(destPtr);
}

void Execute_StoreShortVectorBilinearUV(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[UVC_REG],pRegs[INDEX_REG+REG_U],pRegs[INDEX_REG+REG_V]);
  address = (mpe.uvbase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[UVC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_BILINEAR_UV;
  newNuance.fields[FIELD_MEM_FROM] = nuance.fields[FIELD_MEM_FROM];
  newNuance.fields[FIELD_MEM_TO] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_StoreShortVectorAbsolute(mpe,pRegs,newNuance);
}

void Execute_StoreShortVectorBilinearXY(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[XYC_REG],pRegs[INDEX_REG+REG_X],pRegs[INDEX_REG+REG_Y]);
  address = (mpe.xybase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[XYC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_BILINEAR_XY;
  newNuance.fields[FIELD_MEM_FROM] = nuance.fields[FIELD_MEM_FROM];
  newNuance.fields[FIELD_MEM_TO] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_StoreShortVectorAbsolute(mpe,pRegs,newNuance);
}

void Execute_StoreVectorAbsolute(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 *const destPtr = (uint32 *)nuance.fields[FIELD_MEM_POINTER];
  const uint32 src = (uint32_t)nuance.fields[FIELD_MEM_FROM];
  destPtr[0] = pRegs[src];
  destPtr[1] = pRegs[src+1];
  destPtr[2] = pRegs[src+2];
  destPtr[3] = pRegs[src+3];
  SwapVectorBytes(destPtr);
}

void Execute_StoreVectorLinear(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  // Same as Execute_StoreScalarLinear: raw address for the trap-range
  // check (to match Emit_StoreVectorLinear), 16-byte mask applied only on the
  // data path where alignment is actually required
  const uint32 raw_address = pRegs[nuance.fields[FIELD_MEM_TO]];
  const uint32 address = raw_address & 0xFFFFFFF0;
  const uint32 * const srcPtr = &pRegs[nuance.fields[FIELD_MEM_FROM]];

  if((raw_address < MPE_ITAGS_BASE) || (raw_address >= MPE_RESV_BASE))
  {
    uint32 * const destPtr = (uint32 *)(nuonEnv.GetPointerToMemory(mpe.mpeIndex,address));
    destPtr[0] = srcPtr[0];
    destPtr[1] = srcPtr[1];
    destPtr[2] = srcPtr[2];
    destPtr[3] = srcPtr[3];
    SwapVectorBytes(destPtr);
  }
  else
  {
    if((address & 0xFFFF0000) == MPE_ITAGS_BASE)
    {
      //the tag RAM also holds the data written to it, which code may use as data memory
      uint32 * const destPtr = (uint32 *)(nuonEnv.GetPointerToMemory(mpe.mpeIndex,address));
      destPtr[0] = srcPtr[0];
      destPtr[1] = srcPtr[1];
      destPtr[2] = srcPtr[2];
      destPtr[3] = srcPtr[3];
      SwapVectorBytes(destPtr);
      mpe.bInvalidateInstructionCaches = true;
    }
    else
    {
      mpe.WriteControlRegister(address      - MPE_CTRL_BASE, srcPtr[0]);
      mpe.WriteControlRegister(address + 4  - MPE_CTRL_BASE, srcPtr[1]);
      mpe.WriteControlRegister(address + 8  - MPE_CTRL_BASE, srcPtr[2]);
      mpe.WriteControlRegister(address + 12 - MPE_CTRL_BASE, srcPtr[3]);
    }
  }
}

void Execute_StoreVectorBilinearUV(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[UVC_REG],pRegs[INDEX_REG+REG_U],pRegs[INDEX_REG+REG_V]);
  address = (mpe.uvbase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[UVC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_BILINEAR_UV;
  newNuance.fields[FIELD_MEM_FROM] = nuance.fields[FIELD_MEM_FROM];
  newNuance.fields[FIELD_MEM_TO] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_StoreVectorAbsolute(mpe,pRegs,newNuance);
}

void Execute_StoreVectorBilinearXY(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[XYC_REG],pRegs[INDEX_REG+REG_X],pRegs[INDEX_REG+REG_Y]);
  address = (mpe.xybase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[XYC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_BILINEAR_XY;
  newNuance.fields[FIELD_MEM_FROM] = nuance.fields[FIELD_MEM_FROM];
  newNuance.fields[FIELD_MEM_TO] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_StoreVectorAbsolute(mpe,pRegs,newNuance);
}

void Execute_StorePixelLinear(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 address = pRegs[nuance.fields[FIELD_MEM_TO]];
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_LINEAR_INDIRECT;
  newNuance.fields[FIELD_MEM_FROM] = nuance.fields[FIELD_MEM_FROM];
  newNuance.fields[FIELD_MEM_TO] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_StorePixelAbsolute(mpe,pRegs,newNuance);
}

void Execute_StorePixelBilinearUV(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[UVC_REG],pRegs[INDEX_REG+REG_U],pRegs[INDEX_REG+REG_V]);
  address = (mpe.uvbase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[UVC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_BILINEAR_UV;
  newNuance.fields[FIELD_MEM_FROM] = nuance.fields[FIELD_MEM_FROM];
  newNuance.fields[FIELD_MEM_TO] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_StorePixelAbsolute(mpe,pRegs,newNuance);
}

void Execute_StorePixelBilinearXY(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[XYC_REG],pRegs[INDEX_REG+REG_X],pRegs[INDEX_REG+REG_Y]);
  address = (mpe.xybase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[XYC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_BILINEAR_XY;
  newNuance.fields[FIELD_MEM_FROM] = nuance.fields[FIELD_MEM_FROM];
  newNuance.fields[FIELD_MEM_TO] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_StorePixelAbsolute(mpe,pRegs,newNuance);
}

void Execute_StorePixelZLinear(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  const uint32 address = pRegs[nuance.fields[FIELD_MEM_TO]];
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_LINEAR_INDIRECT;
  newNuance.fields[FIELD_MEM_FROM] = nuance.fields[FIELD_MEM_FROM];
  newNuance.fields[FIELD_MEM_TO] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_StorePixelZAbsolute(mpe,pRegs,newNuance);
}

void Execute_StorePixelZBilinearUV(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[UVC_REG],pRegs[INDEX_REG+REG_U],pRegs[INDEX_REG+REG_V]);
  address = (mpe.uvbase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[UVC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_BILINEAR_UV;
  newNuance.fields[FIELD_MEM_FROM] = nuance.fields[FIELD_MEM_FROM];
  newNuance.fields[FIELD_MEM_TO] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_StorePixelZAbsolute(mpe,pRegs,newNuance);
}

void Execute_StorePixelZBilinearXY(MPE &mpe, const uint32 pRegs[48], const Nuance &nuance)
{
  uint32 address = CalculateBilinearAddress(mpe,pRegs[XYC_REG],pRegs[INDEX_REG+REG_X],pRegs[INDEX_REG+REG_Y]);
  address = (mpe.xybase & 0xFFFFFFFC) + BilinearByteOffset(address, pRegs[XYC_REG]);
  Nuance newNuance;
  newNuance.fields[FIELD_MEM_INFO] = MEM_INFO_BILINEAR_XY;
  newNuance.fields[FIELD_MEM_FROM] = nuance.fields[FIELD_MEM_FROM];
  newNuance.fields[FIELD_MEM_TO] = address;
  newNuance.fields[FIELD_MEM_POINTER] = (size_t)nuonEnv.GetPointerToMemory(mpe.mpeIndex,address);
  Execute_StorePixelZAbsolute(mpe,pRegs,newNuance);
}
