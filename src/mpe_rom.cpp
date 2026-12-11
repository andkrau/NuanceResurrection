#include "basetypes.h"
#include <cmath>
#include <cstring>
#include "mpe_rom.h"

namespace
{
// ROM offsets of the generic tables (architecture manual, "MPE 0 Local ROM memory map")
constexpr uint32 ROM_RECIP = 0x0000;          // [128]: 1 / x, x = 0.5 + (i + 0.5) / 256, 2.29 to 8 fraction bits
constexpr uint32 ROM_SINE = 0x0200;           // [257]: sin(i / 1024 turn), 1.31 to 9 fraction bits
constexpr uint32 ROM_RSQRT = 0x0604;          // [192]: 1 / sqrt(x), x = 0.25 + (i + 0.5) / 256, 2.29 to 8 fraction bits

// ROM offsets of the AC-3 tables. The fractions are Q31 with 24 bits kept, rounded toward zero (Q23)
constexpr uint32 ROM_AC3_FFT = 0x0940;        // inverse FFT twiddles, bit-reversed order, (-cos, -sin) pairs
constexpr uint32 ROM_AC3_TWIDDLE_512 = 0x0A40; // 512-point IMDCT pre/post twiddles (xcos1, xsin1) pairs
constexpr uint32 ROM_AC3_TWIDDLE_256 = 0x0E40; // 256-point IMDCT pre/post twiddles (xcos2, xsin2) pairs
constexpr uint32 ROM_AC3_WINDOW = 0x1040;     // [256]: the KBD window (alpha 5), first half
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
constexpr uint32 ROM_AC3_SIXTHS = 0x2F64;     // [6]: -2^(-k/6), Q31 with 24 bits kept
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

// A fraction as Q31 with 24 bits kept, rounded toward zero; 1.0 saturates
uint32 Q23(const double value)
{
  const double scaled = std::trunc(value * 8388608.0);
  return (uint32)((int32)((scaled >= 8388607.0) ? 8388607.0 : scaled) * 256);
}

constexpr double PI = 3.14159265358979323846;

// The generic look-up tables, for Newton-Raphson reciprocals and square roots and for sines:
// 128 reciprocals of 0.5-1 and 192 reciprocal square roots of 0.25-1, each at the centre of
// its interval and rounded to 8 fraction bits (2.29), and a quarter turn of sines in 256 steps
// rounded to 9 fraction bits (1.31; sin = 1 wraps to $80000000).
void GenericTables(uint8* const rom)
{
  for(uint32 i = 0; i < 128; i++)
    Put32(rom, ROM_RECIP + i * 4, (uint32)std::floor(256. / (0.5 + (i + 0.5) / 256.) + 0.5) << 21);
  for(uint32 i = 0; i <= 256; i++)
    Put32(rom, ROM_SINE + i * 4, (uint32)std::floor(std::sin(PI / 2. * i / 256.) * 512. + 0.5) << 22);
  for(uint32 i = 0; i < 192; i++)
    Put32(rom, ROM_RSQRT + i * 4, (uint32)std::floor(256. / std::sqrt(0.25 + (i + 0.5) / 256.) + 0.5) << 21);
}

uint32 BitReverse(uint32 value, const uint32 bits)
{
  uint32 result = 0;
  for(uint32 i = 0; i < bits; i++, value >>= 1)
    result = (result << 1) | (value & 1);
  return result;
}

// A/52 7.9.4: the transforms use an in-place inverse FFT with natural order input and
// bit-reversed output. Each butterfly group takes one twiddle, in bit-reversed order, so
// every FFT size reads a prefix of one table (32 entries, enough for the 128-point FFT).
// Only even groups are stored; odd groups use the stored twiddle times j.
void FFTTwiddles(uint8* const rom)
{
  for(uint32 i = 0; i < 32; i++)
  {
    const double angle = 2. * PI * BitReverse(i, 8) / 1024.;
    Put32(rom, ROM_AC3_FFT + i * 8, Q23(-std::cos(angle)));
    Put32(rom, ROM_AC3_FFT + i * 8 + 4, Q23(-std::sin(angle)));
  }
}

// A/52 7.9.4.1 and 7.9.4.2: xcos = -cos(2 pi (8k + 1) / 8N), xsin = -sin(2 pi (8k + 1) / 8N)
void IMDCTTwiddles(uint8* const rom, const uint32 offset, const uint32 n)
{
  for(uint32 k = 0; k < n / 4; k++)
  {
    const double angle = 2. * PI * (8 * k + 1) / (8. * n);
    Put32(rom, offset + k * 8, Q23(-std::cos(angle)));
    Put32(rom, offset + k * 8 + 4, Q23(-std::sin(angle)));
  }
}

// A/52 7.9.4.1 step 3: the Kaiser-Bessel derived window, alpha 5, rising half. (A few
// entries of the hardware's table are 1 lower in the last bit than this computes.)
void KBDWindow(uint8* const rom)
{
  double w[257], sum[257];
  for(uint32 n = 0; n <= 256; n++)
  {
    const double r = 4. * n / 512. - 1.;
    const double x = PI * 5. * std::sqrt(1. - r * r) / 2.; //I0(2x) series: sum ((x / k)^2)^k
    double term = 1., i0 = 1.;
    for(uint32 k = 1; k < 60; k++)
    {
      term *= (x / k) * (x / k);
      i0 += term;
    }
    w[n] = i0;
  }
  sum[0] = 0.;
  for(uint32 n = 0; n < 256; n++)
    sum[n + 1] = sum[n] + w[n];
  for(uint32 n = 0; n < 256; n++)
    Put32(rom, ROM_AC3_WINDOW + n * 4, Q23(std::sqrt(sum[n + 1] / sum[256])));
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
    Put32(rom, ROM_AC3_MANT_BAP1 + code * 12, Q23(Level(code / 9, 3)));
    Put32(rom, ROM_AC3_MANT_BAP1 + code * 12 + 4, Q23(Level(code % 3, 3)));
    Put32(rom, ROM_AC3_MANT_BAP1 + code * 12 + 8, Q23(Level((code / 3) % 3, 3)));
  }
  for(uint32 code = 0; code < 125; code++)
  {
    Put32(rom, ROM_AC3_MANT_BAP2 + code * 12, Q23(Level(code / 25, 5)));
    Put32(rom, ROM_AC3_MANT_BAP2 + code * 12 + 4, Q23(Level(code % 5, 5)));
    Put32(rom, ROM_AC3_MANT_BAP2 + code * 12 + 8, Q23(Level((code / 5) % 5, 5)));
  }
  for(uint32 code = 0; code < 7; code++)
    Put32(rom, ROM_AC3_MANT_BAP3 + code * 4, Q23(Level(code, 7)));
  for(uint32 code = 0; code < 121; code++)
  {
    Put32(rom, ROM_AC3_MANT_BAP4 + code * 8, Q23(Level(code / 11, 11)));
    Put32(rom, ROM_AC3_MANT_BAP4 + code * 8 + 4, Q23(Level(code % 11, 11)));
  }
  for(uint32 code = 0; code < 15; code++)
    Put32(rom, ROM_AC3_MANT_BAP5 + code * 4, Q23(Level(code, 15)));

  static const uint8 bits[16] = { 0, 5, 7, 3, 7, 4, 5, 6, 7, 8, 9, 10, 11, 12, 14, 16 }; //1-5: bits per group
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
    //(the last entries are an end marker: band 50 starts at bin 256, 1 bin)
    Put32(rom, ROM_AC3_BNDTAB + band * 4, (band < 50) ? bandStart[band] : 256);
    Put32(rom, ROM_AC3_BNDSZ + band * 4, (band < 50) ? (bandStart[band + 1] - bandStart[band]) : 1);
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
    0xB0000213, //2/1: L, R, S (carried as Ls)
    0xF0000314, //3/1: L, C, R, S
    0xB8000224, //2/2: L, R, Ls, Rs
    0xF8000325  //3/2: L, C, R, Ls, Rs
  };
  for(uint32 i = 0; i < 8; i++)
    Put32(rom, ROM_AC3_ACMOD + i * 4, modes[i]);

  // Downmix matrix slots: L, C, R, Ls, Rs, LFE. Channels in A/52 table 5.8 order, then LFE,
  // then -1 for the rest
  static const int8 slots[8][6] = {
    { 0, 2, 5, -1, -1, -1 }, //1+1
    { 1, 5, -1, -1, -1, -1 }, //1/0
    { 0, 2, 5, -1, -1, -1 }, //2/0
    { 0, 1, 2, 5, -1, -1 }, //3/0
    { 0, 2, 3, 5, -1, -1 }, //2/1
    { 0, 1, 2, 3, 5, -1 }, //3/1
    { 0, 2, 3, 4, 5, -1 }, //2/2
    { 0, 1, 2, 3, 4, 5 }  //3/2
  };
  for(uint32 i = 0; i < 8; i++)
    for(uint32 c = 0; c < 6; c++)
      Put32(rom, ROM_AC3_CHANNEL_SLOT + (i * 6 + c) * 4, (uint32)(int32)slots[i][c]);
}

// A/52 tables 5.9 and 5.10: center and surround mix levels (the reserved codes as -4.5 dB and
// -6 dB), as fractions of $7FFFFFFF rounded toward zero (the hardware's -4.5 dB entry is 2 lower)
void MixLevels(uint8* const rom)
{
  const double m3dB = std::sqrt(0.5), m45dB = std::pow(2., -0.75);
  const double clev[4] = { m3dB, m45dB, 0.5, m45dB };
  const double slev[4] = { m3dB, 0.5, 0., 0.5 };
  for(uint32 i = 0; i < 4; i++)
  {
    Put32(rom, ROM_AC3_CLEV + i * 4, (uint32)(clev[i] * 2147483647.));
    Put32(rom, ROM_AC3_SLEV + i * 4, (uint32)(slev[i] * 2147483647.));
  }
}

// A/52 7.1.3: exponent groups per channel for the D15, D25 and D45 strategies,
// (last mantissa - 1 + offset) / (3, 6 or 12), rounded down. The reciprocals are rounded up so
// that the product rounds down to the exact quotient.
void ExponentGroups(uint8* const rom)
{
  static const int32 offsets[3] = { 1, 4, 10 };
  static const uint32 sizes[3] = { 3, 6, 12 };
  for(uint32 i = 0; i < 3; i++)
  {
    Put32(rom, ROM_AC3_GROUP_OFFSET + i * 4, (uint32)offsets[i]);
    Put32(rom, ROM_AC3_GROUP_RECIP + i * 4, (uint32)((0x80000000ull + sizes[i] - 1) / sizes[i]));
  }
}

// -2^(-k/6), k = 0-5: sixths of an octave (k = 0: -1 + 2^-31). Single precision, then
// rounded to nearest (ties to even), as in the hardware's table.
void Sixths(uint8* const rom)
{
  Put32(rom, ROM_AC3_SIXTHS, 0x80000001U);
  for(uint32 k = 1; k < 6; k++)
  {
    const float x = (float)std::pow(2., -(double)k / 6.);
    Put32(rom, ROM_AC3_SIXTHS + k * 4, (uint32)((int32)-std::nearbyint((double)x * 8388608.) * 256));
  }
}

// MPEG audio tables (ISO/IEC 11172-3 and 13818-3 Layers I and II), $2FF0-$3DAF. Decoders copy
// this part of the ROM to MPE 0 data RAM at $20000000, so its pointers are to the copy.
constexpr uint32 ROM_MPA = 0x2FF0;
constexpr uint32 ROM_MPA_QUANT_BITS = 0x2FF0;   // [class]: bits per sample, -(bits per 3) if grouped
constexpr uint32 ROM_MPA_QUANT_D = 0x3038;      // [class]: D, Q31
constexpr uint32 ROM_MPA_QUANT_C = 0x3080;      // [class]: C, Q30
constexpr uint32 ROM_MPA_GROUP_RECIP = 0x30C8;  // [class 0-3]: 1 / levels, Q32 (0: not grouped)
constexpr uint32 ROM_MPA_GROUP_LEVELS = 0x30D8; // [class 0-3]: bits per sample << 4 | levels
constexpr uint32 ROM_MPA_ALLOC = 0x30E8;        // allocation rows, then the tables built of them
constexpr uint32 ROM_MPA_TABLE_SELECT = 0x334C; // [stereo][bitrate index]: allocation table per fs
constexpr uint32 ROM_MPA_FRAME_BITS = 0x338C;   // [layer][fs][bitrate index]: bits per frame
constexpr uint32 ROM_MPA_SCALEFACTOR = 0x368C;  // [64]: 2^(1 - k/3), 2.21
constexpr uint32 ROM_MPA_COS = 0x3790;          // [128]: cos(k pi / 64)
constexpr uint32 ROM_MPA_WINDOW = 0x3990;       // [33][8]: synthesis window

uint32 MPAPointer(const uint32 offset) { return 0x20000000U + offset - ROM_MPA; }

// Quantization classes: ISO's 17 (3, 5, 7, 9, 15, 31 ... 65535 levels; 3, 5 and 9 sent in groups
// of three samples) and an 18th, 3 levels ungrouped (Layer I's 2-bit samples). D and C are the
// standard's, C as printed there (11 decimals) before scaling.
void MPAQuantizers(uint8* const rom)
{
  for(uint32 c = 0; c < 18; c++)
  {
    static const uint32 small[4] = { 3, 5, 7, 9 };
    const uint32 levels = (c < 4) ? small[c] : ((c < 17) ? (1U << c) - 1 : 3);
    const bool grouped = (c == 0 || c == 1 || c == 3);
    uint32 b = 0, b3 = 0; // bits for one sample, and for a group of three
    while((1U << b) < levels)
      b++;
    while((1ull << b3) < (uint64)levels * levels * levels)
      b3++;
    Put32(rom, ROM_MPA_QUANT_BITS + c * 4, grouped ? (uint32)-(int32)b3 : b);
    Put32(rom, ROM_MPA_QUANT_D + c * 4, (c < 4 || c == 17) ? ((c == 2) ? 0x20000000U : 0x40000000U) : (0x40000000U >> (c - 2)));
    const uint64 m = ((100000000000ull << (b + 1)) + levels) / (2ull * levels); // 2^b / levels, 11 decimals
    Put32(rom, ROM_MPA_QUANT_C + c * 4, (uint32)((m << 19) / 48828125ull)); // * 2^30 / 10^11
    if(c < 4)
    {
      Put32(rom, ROM_MPA_GROUP_RECIP + c * 4, grouped ? (uint32)(0x100000000ull / levels) : 0);
      Put32(rom, ROM_MPA_GROUP_LEVELS + c * 4, grouped ? (b << 4) | levels : 0);
    }
  }
}

// Allocation rows (nbal, then for each code 1 - 2^nbal - 1 its class + 1) of tables B.2a-d and
// B.1 and of Layer I, then each table as (subbands, row) runs ending in 0 and the subband limit,
// then a pointer to each table: B.2a, B.2b, B.2c, B.2d, Layer I, B.1 (13818-3).
void MPAAllocation(uint8* const rom)
{
  static const uint8 rows[9][16] = {
    { 4, 0, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 },
    { 4, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 16 },
    { 3, 0, 1, 2, 3, 4, 5, 16 },
    { 2, 0, 1, 16 },
    { 4, 0, 1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
    { 3, 0, 1, 3, 4, 5, 6, 7 },
    { 4, 17, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 }, // Layer I: 14 codes (15 is not used)
    { 4, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14 },
    { 2, 0, 1, 3 } };
  static const uint8 runs[6][4][2] = {
    { { 3, 0 }, { 8, 1 }, { 12, 2 }, { 4, 3 } },
    { { 3, 0 }, { 8, 1 }, { 12, 2 }, { 7, 3 } },
    { { 2, 4 }, { 6, 5 } },
    { { 2, 4 }, { 10, 5 } },
    { { 32, 6 } },
    { { 4, 7 }, { 7, 5 }, { 19, 8 } } };
  uint32 offset = ROM_MPA_ALLOC, rowOffset[9], tableOffset[6];
  for(uint32 r = 0; r < 9; r++)
  {
    rowOffset[r] = offset;
    const uint32 codes = (r == 6) ? 14 : (1U << rows[r][0]) - 1;
    Put32(rom, offset, rows[r][0]);
    for(uint32 i = 0; i < codes; i++)
      Put32(rom, offset + 4 + i * 4, rows[r][1 + i] + 1U);
    offset += 4 + codes * 4;
  }
  for(uint32 t = 0; t < 6; t++)
  {
    tableOffset[t] = offset;
    uint32 sblimit = 0;
    for(uint32 i = 0; i < 4 && runs[t][i][0]; i++)
    {
      Put32(rom, offset, runs[t][i][0]);
      Put32(rom, offset + 4, MPAPointer(rowOffset[runs[t][i][1]]));
      sblimit += runs[t][i][0];
      offset += 8;
    }
    Put32(rom, offset, 0);
    Put32(rom, offset + 4, sblimit);
    offset += 8;
  }
  for(uint32 t = 0; t < 6; t++)
    Put32(rom, offset + t * 4, MPAPointer(tableOffset[t]));
}

// Which of B.2a-d (0-3, $F: bitrate not allowed) a Layer II stream uses, from the bitrate per
// channel (11172-3 B.4), a nibble per sampling frequency (44.1, 48, 32 kHz, reserved), in 16-bit
// entries with the halves of each long swapped. Mono at 192 kbit/s is refused and at 224 allowed,
// as in the hardware's table.
void MPATableSelect(uint8* const rom)
{
  static const uint32 kbps[15] = { 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 };
  for(uint32 stereo = 0; stereo < 2; stereo++)
    for(uint32 i = 0; i < 16; i++)
    {
      const bool allowed = stereo ? (i == 0 || i == 4 || (i >= 6 && i <= 14)) : (i <= 9 || i == 11);
      uint32 entry = 0xFFFF;
      if(allowed)
      {
        const uint32 perChannel = (i == 0) ? 1000 : kbps[i] >> stereo; // free format: as the highest
        const uint32 low44 = (perChannel <= 48) ? 2 : ((perChannel <= 80) ? 0 : 1);
        const uint32 low48 = (perChannel <= 48) ? 2 : 0;
        const uint32 low32 = (perChannel <= 48) ? 3 : low44;
        entry = 0xF000 | (low32 << 8) | (low48 << 4) | low44;
      }
      const uint32 at = ROM_MPA_TABLE_SELECT + (((stereo * 16 + i) ^ 1) * 2);
      rom[at] = (uint8)(entry >> 8);
      rom[at + 1] = (uint8)entry;
    }
}

// Frame length in bits without the padding slot, for each bitrate index (0 and 15: 0): MPEG-1
// Layer I and II at 44.1, 48 and 32 kHz, then MPEG-2 Layer I and II at 22.05, 24 and 16 kHz.
// Layer I counts whole 4-byte slots and MPEG-1 Layer II whole bytes; MPEG-2 Layer II is not rounded
// to bytes.
void MPAFrameBits(uint8* const rom)
{
  static const uint16 kbps[4][14] = {
    { 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448 },
    { 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 },
    { 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256 },
    { 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 } };
  static const uint32 hz[2][3] = { { 44100, 48000, 32000 }, { 22050, 24000, 16000 } };
  uint32 offset = ROM_MPA_FRAME_BITS;
  for(uint32 t = 0; t < 4; t++)
    for(uint32 f = 0; f < 3; f++)
    {
      const uint32 fs = hz[t >> 1][f];
      for(uint32 i = 0; i < 14; i++)
      {
        const uint32 bps = kbps[t][i] * 1000U;
        const uint32 bits = (t == 0 || t == 2) ? (12 * bps / fs) * 32 : ((t == 1) ? (144 * bps / fs) * 8 : 1152 * bps / fs);
        Put32(rom, offset + 4 + i * 4, bits);
      }
      offset += 64;
    }
}

// The synthesis window, D[i] * 65536 for i = 0-256 (11172-3 table 3-B.3; D[512 - i] = -D[i]
// except where i is a multiple of 64)
static const int32 mpaWindow[257] = {
    0, -1, -1, -1, -1, -1, -1, -2, -2, -2, -2, -3,
    -3, -4, -4, -5, -5, -6, -7, -7, -8, -9, -10, -11,
    -13, -14, -16, -17, -19, -21, -24, -26, -29, -31, -35, -38,
    -41, -45, -49, -53, -58, -63, -68, -73, -79, -85, -91, -97,
    -104, -111, -117, -125, -132, -139, -147, -154, -161, -169, -176, -183,
    -190, -196, -202, -208, 213, 218, 222, 225, 227, 228, 228, 227,
    224, 221, 215, 208, 200, 189, 177, 163, 146, 127, 106, 83,
    57, 29, -2, -36, -72, -111, -153, -197, -244, -294, -347, -401,
    -459, -519, -581, -645, -711, -779, -848, -919, -991, -1064, -1137, -1210,
    -1283, -1356, -1428, -1498, -1567, -1634, -1698, -1759, -1817, -1870, -1919, -1962,
    -2001, -2032, -2057, -2075, -2085, -2087, -2080, -2063, 2037, 2000, 1952, 1893,
    1822, 1739, 1644, 1535, 1414, 1280, 1131, 970, 794, 605, 402, 185,
    -45, -288, -545, -814, -1095, -1388, -1692, -2006, -2330, -2663, -3004, -3351,
    -3705, -4063, -4425, -4788, -5153, -5517, -5879, -6237, -6589, -6935, -7271, -7597,
    -7910, -8209, -8491, -8755, -8998, -9219, -9416, -9585, -9727, -9838, -9916, -9959,
    -9966, -9935, -9863, -9750, -9592, -9389, -9139, -8840, -8492, -8092, -7640, -7134,
    6574, 5959, 5288, 4561, 3776, 2935, 2037, 1082, 70, -998, -2122, -3300,
    -4533, -5818, -7154, -8540, -9975, -11455, -12980, -14548, -16155, -17799, -19478, -21189,
    -22929, -24694, -26482, -28289, -30112, -31947, -33791, -35640, -37489, -39336, -41176, -43006,
    -44821, -46617, -48390, -50137, -51853, -53534, -55178, -56778, -58333, -59838, -61289, -62684,
    -64019, -65290, -66494, -67629, -68692, -69679, -70590, -71420, -72169, -72835, -73415, -73908,
    -74313, -74630, -74856, -74992, 75038,
};

// The scalefactors (11172-3 table 3-B.1) and the window as printed in the standard (14 and 9
// decimals) before scaling, cos(k pi / 64) as a fraction of $7FFFFF, all with 24 bits kept.
// The window is in rows of D[r + 32k], k = 0-7, for r = 0-32 (r = 32: odd k negated).
void MPASynthesis(uint8* const rom)
{
  for(uint32 k = 0; k < 64; k++)
  {
    const double printed = std::floor(std::pow(2., 1. - k / 3.) * 1e14 + 0.5);
    Put32(rom, ROM_MPA_SCALEFACTOR + k * 4, (uint32)std::trunc(printed * 2097152. / 1e14) << 8);
  }
  Put32(rom, ROM_MPA_SCALEFACTOR + 64 * 4, 0xDEADBEEFU);
  for(uint32 k = 0; k < 128; k++)
    Put32(rom, ROM_MPA_COS + k * 4, (uint32)((int32)std::trunc(std::cos(PI * k / 64.) * 8388607.) * 256));
  for(uint32 r = 0; r <= 32; r++)
    for(uint32 k = 0; k < 8; k++)
    {
      const uint32 i = r + 32 * k;
      int64 d = (i <= 256) ? mpaWindow[i] : 0;
      if(r == 32 && (k & 1))
        d = -d;
      const int64 printed = ((d < 0 ? -d : d) * 1953125 + 63) / 128; // D in 10^-9, halves down
      int64 v = printed * 4194304 / 1000000000; // * 2^22, toward zero
      if(d < 0)
        v = -v;
      Put32(rom, ROM_MPA_WINDOW + (r * 8 + k) * 4, (uint32)((int32)v * 256));
    }
}

// $3DB0-$3FC7 (MPEG-2 multichannel: the decoder's packed channel lists and dematrix weights)
// is not built: it is the decoder's own packing, with no formula to make it from.
}

void InitMPE0DataROM(uint8* const rom)
{
  memset(rom, 0, 0x4000); //16 KB; nothing is stored between the tables
  GenericTables(rom);
  Sixths(rom);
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
  KBDWindow(rom);
  MPAQuantizers(rom);
  MPAAllocation(rom);
  MPATableSelect(rom);
  MPAFrameBits(rom);
  MPASynthesis(rom);
}
