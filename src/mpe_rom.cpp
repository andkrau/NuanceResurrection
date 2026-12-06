#include "basetypes.h"
#include <cmath>
#include "mpe_rom.h"

namespace
{
// ROM offsets of the AC-3 tables
constexpr uint32 ROM_AC3_FFT = 0x0940;        // inverse FFT twiddles, bit-reversed order, (-cos, -sin) pairs, Q31
constexpr uint32 ROM_AC3_TWIDDLE_256 = 0x0E40; // 256-point IMDCT pre/post twiddles (xcos2, xsin2) pairs, Q31
constexpr uint32 ROM_AC3_TWIDDLE_512 = 0x1040; // 512-point IMDCT pre/post twiddles (xcos1, xsin1) pairs, Q31
constexpr uint32 ROM_AC3_MANT_BAP1 = 0x1440;  // [group code][3]: mantissas 1, 3, 2 of the group, Q31
constexpr uint32 ROM_AC3_MANT_BAP2 = 0x1584;  // [group code][3]: mantissas 1, 3, 2 of the group, Q31
constexpr uint32 ROM_AC3_MANT_BAP3 = 0x1B60;  // [code]: Q31
constexpr uint32 ROM_AC3_MANT_BAP4 = 0x1B7C;  // [group code][2]: mantissas 1, 2 of the group, Q31
constexpr uint32 ROM_AC3_MANT_BAP5 = 0x1F44;  // [code]: Q31
constexpr uint32 ROM_AC3_LATAB = 0x1F80;      // [min(difference / 2, 210)]: log addition
constexpr uint32 ROM_AC3_FASTDEC = 0x22CC;    // [fdcycod]
constexpr uint32 ROM_AC3_SLOWDEC = 0x22DC;    // [sdcycod]
constexpr uint32 ROM_AC3_FASTGAIN = 0x22EC;   // [fgaincod]
constexpr uint32 ROM_AC3_SLOWGAIN = 0x230C;   // [sgaincod]
constexpr uint32 ROM_AC3_DBPB = 0x231C;       // [dbpbcod]
constexpr uint32 ROM_AC3_FLOOR = 0x232C;      // [floorcod]
constexpr uint32 ROM_AC3_DELTA = 0x234C;      // [deltba]: delta bit allocation
constexpr uint32 ROM_AC3_HTH = 0x236C;        // [fscod][band]: hearing threshold
constexpr uint32 ROM_AC3_BNDTAB = 0x25C4;     // [band]: first bin, 51 entries
constexpr uint32 ROM_AC3_BNDSZ = 0x2690;      // [band]: bins, 51 entries
constexpr uint32 ROM_AC3_CPL_BAND = 0x275C;   // [cplbegf]: band of the first coupling bin
constexpr uint32 ROM_AC3_BAPTAB = 0x279C;     // [address]: bap
constexpr uint32 ROM_AC3_MANT_BITS = 0x289C;  // [bap]: bits of an asymmetric mantissa
constexpr uint32 ROM_AC3_CHANNEL_SLOT = 0x28DC; // [acmod][channel]: slot in the downmix matrix
constexpr uint32 ROM_AC3_REMATRIX = 0x2F7C;   // rematrixing band edges
constexpr uint32 ROM_AC3_FRAME_SIZE = 0x299C; // [fscod][frmsizecod]: 16-bit words per frame
constexpr uint32 ROM_AC3_CRC = 0x2B64;        // CRC-16 (x^16 + x^15 + x^2 + 1) per byte, low half
constexpr uint32 ROM_AC3_ACMOD = 0x2F90;      // [acmod]: channel layout
constexpr uint32 ROM_AC3_CLEV = 0x2FB0;       // [cmixlev]: center mix level, Q31
constexpr uint32 ROM_AC3_SLEV = 0x2FC0;       // [surmixlev]: surround mix level, Q31
constexpr uint32 ROM_AC3_GROUP_OFFSET = 0x2FD0; // [exponent strategy - 1]: added to the end mantissa
constexpr uint32 ROM_AC3_GROUP_RECIP = 0x2FDC;  // [exponent strategy - 1]: 1 / exponents per group, Q31

void Put32(uint8* const rom, const uint32 offset, const uint32 value)
{
  rom[offset] = (uint8)(value >> 24);
  rom[offset + 1] = (uint8)(value >> 16);
  rom[offset + 2] = (uint8)(value >> 8);
  rom[offset + 3] = (uint8)value;
}

uint32 Q31(const double value)
{
  const double scaled = std::floor(value * 2147483648.0 + 0.5);
  return (uint32)(int32)((scaled >= 2147483647.0) ? 2147483647.0 : scaled);
}

constexpr double PI = 3.14159265358979323846;

uint32 BitReverse(uint32 value, const uint32 bits)
{
  uint32 result = 0;
  for(uint32 i = 0; i < bits; i++, value >>= 1)
    result = (result << 1) | (value & 1);
  return result;
}

// A/52 7.9.4: the transforms use an in-place inverse FFT with natural order input and
// bit-reversed output. Each butterfly group takes one twiddle, in bit-reversed order, so
// every FFT size reads a prefix of one table. Only even groups are stored; odd groups use
// the stored twiddle times j.
void FFTTwiddles(uint8* const rom)
{
  for(uint32 i = 0; i < 160; i++)
  {
    const double angle = 2. * PI * BitReverse(i, 8) / 1024.;
    Put32(rom, ROM_AC3_FFT + i * 8, Q31(-std::cos(angle)));
    Put32(rom, ROM_AC3_FFT + i * 8 + 4, Q31(-std::sin(angle)));
  }
}

// A/52 7.9.4.1 and 7.9.4.2: xcos = -cos(2 pi (8k + 1) / 8N), xsin = -sin(2 pi (8k + 1) / 8N)
void IMDCTTwiddles(uint8* const rom, const uint32 offset, const uint32 n)
{
  for(uint32 k = 0; k < n / 8; k++)
  {
    const double angle = 2. * PI * (8 * k + 1) / (8. * n);
    Put32(rom, offset + k * 8, Q31(-std::cos(angle)));
    Put32(rom, offset + k * 8 + 4, Q31(-std::sin(angle)));
  }
}

// A/52 tables 7.19-7.23: symmetric quantizer levels, (2 m - (levels - 1)) / levels
double Level(const uint32 m, const uint32 levels)
{
  return (double)(2 * (int32)m - (int32)(levels - 1)) / (double)levels;
}

void Mantissas(uint8* const rom)
{
  for(uint32 code = 0; code < 27; code++)
  {
    Put32(rom, ROM_AC3_MANT_BAP1 + code * 12, Q31(Level(code / 9, 3)));
    Put32(rom, ROM_AC3_MANT_BAP1 + code * 12 + 4, Q31(Level(code % 3, 3)));
    Put32(rom, ROM_AC3_MANT_BAP1 + code * 12 + 8, Q31(Level((code / 3) % 3, 3)));
  }
  for(uint32 code = 0; code < 125; code++)
  {
    Put32(rom, ROM_AC3_MANT_BAP2 + code * 12, Q31(Level(code / 25, 5)));
    Put32(rom, ROM_AC3_MANT_BAP2 + code * 12 + 4, Q31(Level(code % 5, 5)));
    Put32(rom, ROM_AC3_MANT_BAP2 + code * 12 + 8, Q31(Level((code / 5) % 5, 5)));
  }
  for(uint32 code = 0; code < 7; code++)
    Put32(rom, ROM_AC3_MANT_BAP3 + code * 4, Q31(Level(code, 7)));
  for(uint32 code = 0; code < 121; code++)
  {
    Put32(rom, ROM_AC3_MANT_BAP4 + code * 8, Q31(Level(code / 11, 11)));
    Put32(rom, ROM_AC3_MANT_BAP4 + code * 8 + 4, Q31(Level(code % 11, 11)));
  }
  for(uint32 code = 0; code < 15; code++)
    Put32(rom, ROM_AC3_MANT_BAP5 + code * 4, Q31(Level(code, 15)));

  static const uint8 bits[16] = { 0, 0, 0, 0, 0, 0, 5, 6, 7, 8, 9, 10, 11, 12, 14, 16 };
  for(uint32 bap = 0; bap < 16; bap++)
    Put32(rom, ROM_AC3_MANT_BITS + bap * 4, bits[bap]);
}

// A/52 7.2: bit allocation tables
void BitAllocation(uint8* const rom)
{
  static const uint8 bandStart[51] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
    16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 31, 34, 37,
    40, 43, 46, 49, 55, 61, 67, 73, 79, 85, 97, 109, 121, 133, 157, 181,
    205, 229, 253
  };
  static const uint8 logAdd[211] = {
    0x40, 0x3F, 0x3E, 0x3D, 0x3C, 0x3B, 0x3A, 0x39, 0x38, 0x37, 0x36, 0x35, 0x34, 0x34, 0x33, 0x32, 0x31, 0x30, 0x2F, 0x2F,
    0x2E, 0x2D, 0x2C, 0x2C, 0x2B, 0x2A, 0x29, 0x29, 0x28, 0x27, 0x26, 0x26, 0x25, 0x24, 0x24, 0x23, 0x23, 0x22, 0x21, 0x21,
    0x20, 0x20, 0x1F, 0x1E, 0x1E, 0x1D, 0x1D, 0x1C, 0x1C, 0x1B, 0x1B, 0x1A, 0x1A, 0x19, 0x19, 0x18, 0x18, 0x17, 0x17, 0x16,
    0x16, 0x15, 0x15, 0x15, 0x14, 0x14, 0x13, 0x13, 0x13, 0x12, 0x12, 0x12, 0x11, 0x11, 0x11, 0x10, 0x10, 0x10, 0x0F, 0x0F,
    0x0F, 0x0E, 0x0E, 0x0E, 0x0D, 0x0D, 0x0D, 0x0D, 0x0C, 0x0C, 0x0C, 0x0C, 0x0B, 0x0B, 0x0B, 0x0B, 0x0A, 0x0A, 0x0A, 0x0A,
    0x0A, 0x09, 0x09, 0x09, 0x09, 0x09, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x06, 0x06,
    0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04,
    0x04, 0x04, 0x04, 0x04, 0x04, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x02,
    0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00
  };
  static const uint16 hearingThreshold[3][50] = { //[fscod][band]
    0x04D0, 0x04D0, 0x0440, 0x0400, 0x03E0, 0x03C0, 0x03B0, 0x03B0, 0x03A0, 0x03A0,
    0x03A0, 0x03A0, 0x03A0, 0x0390, 0x0390, 0x0390, 0x0380, 0x0380, 0x0370, 0x0370,
    0x0360, 0x0360, 0x0350, 0x0350, 0x0340, 0x0340, 0x0330, 0x0320, 0x0310, 0x0300,
    0x02F0, 0x02F0, 0x02F0, 0x02F0, 0x0300, 0x0310, 0x0340, 0x0390, 0x03E0, 0x0420,
    0x0460, 0x0490, 0x04A0, 0x0460, 0x0440, 0x0440, 0x0520, 0x0800, 0x0840, 0x0840,
    0x04F0, 0x04F0, 0x0460, 0x0410, 0x03E0, 0x03D0, 0x03C0, 0x03B0, 0x03B0, 0x03A0,
    0x03A0, 0x03A0, 0x03A0, 0x03A0, 0x0390, 0x0390, 0x0390, 0x0380, 0x0380, 0x0380,
    0x0370, 0x0370, 0x0360, 0x0360, 0x0350, 0x0350, 0x0340, 0x0340, 0x0320, 0x0310,
    0x0300, 0x02F0, 0x02F0, 0x02F0, 0x02F0, 0x0300, 0x0320, 0x0350, 0x0390, 0x03E0,
    0x0420, 0x0450, 0x04A0, 0x0490, 0x0460, 0x0440, 0x0480, 0x0630, 0x0840, 0x0840,
    0x0580, 0x0580, 0x04B0, 0x0450, 0x0420, 0x03F0, 0x03E0, 0x03D0, 0x03C0, 0x03B0,
    0x03B0, 0x03B0, 0x03A0, 0x03A0, 0x03A0, 0x03A0, 0x03A0, 0x03A0, 0x03A0, 0x03A0,
    0x0390, 0x0390, 0x0390, 0x0390, 0x0380, 0x0380, 0x0380, 0x0370, 0x0360, 0x0350,
    0x0340, 0x0330, 0x0320, 0x0310, 0x0300, 0x02F0, 0x02F0, 0x02F0, 0x0300, 0x0310,
    0x0330, 0x0350, 0x03C0, 0x0410, 0x0470, 0x04A0, 0x0460, 0x0440, 0x0450, 0x04E0
  };
  static const uint8 bapTab[64] = {
    0, 1, 1, 1, 1, 1, 2, 2, 3, 3, 3, 4, 4, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8, 8, 8, 8, 9, 9, 9, 9, 10,
    10, 10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 14, 14, 14, 14, 15, 15, 15, 15, 15, 15, 15, 15, 15
  };
  static const uint16 fastDecay[4] = { 0x3F, 0x53, 0x67, 0x7B };
  static const uint16 slowDecay[4] = { 0x0F, 0x11, 0x13, 0x15 };
  static const uint16 fastGain[8] = { 0x080, 0x100, 0x180, 0x200, 0x280, 0x300, 0x380, 0x400 };
  static const uint16 slowGain[4] = { 0x540, 0x4D8, 0x478, 0x410 };
  static const uint16 dbPerBit[4] = { 0x000, 0x700, 0x900, 0xB00 };
  static const int16 floorTab[8] = { 0x2F0, 0x2B0, 0x270, 0x230, 0x1F0, 0x170, 0x0F0, -0x800 };
  static const uint8 rematrix[5] = { 13, 25, 37, 61, 253 };

  for(uint32 band = 0; band < 51; band++)
  {
    Put32(rom, ROM_AC3_BNDTAB + band * 4, bandStart[band]);
    Put32(rom, ROM_AC3_BNDSZ + band * 4, (band < 50) ? (bandStart[band + 1] - bandStart[band]) : 3);
  }
  for(uint32 i = 0; i < 211; i++)
    Put32(rom, ROM_AC3_LATAB + i * 4, logAdd[i]);
  for(uint32 f = 0; f < 3; f++)
    for(uint32 band = 0; band < 50; band++)
      Put32(rom, ROM_AC3_HTH + (f * 50 + band) * 4, hearingThreshold[f][band]);
  for(uint32 i = 0; i < 64; i++)
    Put32(rom, ROM_AC3_BAPTAB + i * 4, bapTab[i]);
  for(uint32 i = 0; i < 4; i++)
  {
    Put32(rom, ROM_AC3_FASTDEC + i * 4, fastDecay[i]);
    Put32(rom, ROM_AC3_SLOWDEC + i * 4, slowDecay[i]);
    Put32(rom, ROM_AC3_SLOWGAIN + i * 4, slowGain[i]);
    Put32(rom, ROM_AC3_DBPB + i * 4, dbPerBit[i]);
  }
  for(uint32 i = 0; i < 8; i++)
  {
    Put32(rom, ROM_AC3_FASTGAIN + i * 4, fastGain[i]);
    Put32(rom, ROM_AC3_FLOOR + i * 4, (uint32)(int32)floorTab[i]);
    Put32(rom, ROM_AC3_DELTA + i * 4, (uint32)(((int32)i - ((i >= 4) ? 3 : 4)) * 128));
  }
  for(uint32 i = 0; i < 5; i++)
    Put32(rom, ROM_AC3_REMATRIX + i * 4, rematrix[i]);
  //The coupling channel starts at bin 37 + 12 cplbegf
  for(uint32 i = 0; i < 16; i++)
  {
    uint32 band = 0;
    while(bandStart[band + 1] <= 37 + 12 * i)
      band++;
    Put32(rom, ROM_AC3_CPL_BAND + i * 4, band);
  }
}

// A/52 table 5.18: frame size in 16-bit words for each frmsizecod at 48, 44.1 and 32 kHz
void FrameSizes(uint8* const rom)
{
  static const uint16 bitRates[19] = { 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640 };
  for(uint32 fscod = 0; fscod < 3; fscod++)
    for(uint32 code = 0; code < 38; code++)
    {
      const uint32 rate = bitRates[code >> 1];
      uint32 words;
      if(fscod == 0)
        words = rate * 2;
      else if(fscod == 2)
        words = rate * 3;
      else
        words = (rate * 320) / 147 + (code & 1); //44.1 kHz: odd codes carry the extra word
      Put32(rom, ROM_AC3_FRAME_SIZE + (fscod * 38 + code) * 4, words);
    }
}

void CRCTable(uint8* const rom)
{
  for(uint32 i = 0; i < 256; i++)
  {
    uint32 crc = i << 8;
    for(uint32 b = 0; b < 8; b++)
      crc = (crc & 0x8000) ? ((crc << 1) ^ 0x8005) : (crc << 1);
    Put32(rom, ROM_AC3_CRC + i * 4, crc & 0xFFFF);
  }
}

// Bits 31-27: channels present (L, C, R, Ls, Rs), 11-8: front channels, 7-4: surround
// channels, 3-0: full bandwidth channels
void ChannelModes(uint8* const rom)
{
  static const uint32 modes[8] = {
    0xA0000202, //1+1: two independent channels, carried as L and R
    0x40000101, //1/0: C
    0xA0000202, //2/0: L, R
    0xE0000303, //3/0: L, C, R
    0xB8000213, //2/1: L, R, S (as Ls and Rs)
    0xF8000314, //3/1: L, C, R, S
    0xB8000224, //2/2: L, R, Ls, Rs
    0xF8000325  //3/2: L, C, R, Ls, Rs
  };
  for(uint32 i = 0; i < 8; i++)
    Put32(rom, ROM_AC3_ACMOD + i * 4, modes[i]);

  // Downmix matrix slots: L, C, R, Ls, Rs, LFE. Channels in A/52 table 5.8 order, then LFE
  static const uint8 slots[8][6] = {
    { 0, 2, 5, 5, 5, 5 }, //1+1
    { 1, 5, 5, 5, 5, 5 }, //1/0
    { 0, 2, 5, 5, 5, 5 }, //2/0
    { 0, 1, 2, 5, 5, 5 }, //3/0
    { 0, 2, 3, 5, 5, 5 }, //2/1
    { 0, 1, 2, 3, 5, 5 }, //3/1
    { 0, 2, 3, 4, 5, 5 }, //2/2
    { 0, 1, 2, 3, 4, 5 }  //3/2
  };
  for(uint32 i = 0; i < 8; i++)
    for(uint32 c = 0; c < 6; c++)
      Put32(rom, ROM_AC3_CHANNEL_SLOT + (i * 6 + c) * 4, slots[i][c]);
}

// A/52 tables 5.9 and 5.10: center and surround mix levels (the reserved codes as -4.5 dB and -6 dB)
void MixLevels(uint8* const rom)
{
  static const double clev[4] = { 0.707106781, 0.594603558, 0.5, 0.594603558 };
  static const double slev[4] = { 0.707106781, 0.5, 0., 0.5 };
  for(uint32 i = 0; i < 4; i++)
  {
    Put32(rom, ROM_AC3_CLEV + i * 4, Q31(clev[i]));
    Put32(rom, ROM_AC3_SLEV + i * 4, Q31(slev[i]));
  }
}

// A/52 7.1.3: exponent groups per channel for the D15, D25 and D45 strategies,
// (end mantissa + offset) / (3, 6 or 12), rounded down. The reciprocals are rounded up so
// that the product rounds down to the exact quotient.
void ExponentGroups(uint8* const rom)
{
  static const int32 offsets[3] = { -1, 2, 8 };
  static const uint32 sizes[3] = { 3, 6, 12 };
  for(uint32 i = 0; i < 3; i++)
  {
    Put32(rom, ROM_AC3_GROUP_OFFSET + i * 4, (uint32)offsets[i]);
    Put32(rom, ROM_AC3_GROUP_RECIP + i * 4, (uint32)((0x80000000ull + sizes[i] - 1) / sizes[i]));
  }
}
}

void InitMPE0DataROM(uint8* const rom)
{
  FrameSizes(rom);
  CRCTable(rom);
  ChannelModes(rom);
  MixLevels(rom);
  ExponentGroups(rom);
  BitAllocation(rom);
  Mantissas(rom);
  FFTTwiddles(rom);
  IMDCTTwiddles(rom, ROM_AC3_TWIDDLE_256, 256);
  IMDCTTwiddles(rom, ROM_AC3_TWIDDLE_512, 512);
}
