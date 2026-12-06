#include "basetypes.h"
#include <cmath>
#include <cstring>
#include <vector>
#include "comm.h"
#include "mpe.h"
#include "mpeg_hw.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"

extern NuonEnvironment nuonEnv;

// BDU command codes (vldcmd)
#define BDU_CMD_NOP              (0)
#define BDU_CMD_GET_START_CODE   (1)
#define BDU_CMD_RESET_DC_PRED    (2)
#define BDU_CMD_RESET_BITSHIFTER (3)
#define BDU_CMD_RESET_BDU        (4)
#define BDU_CMD_DECODE_MBLOCK    (5)
#define BDU_CMD_CLEAR_ERRORS     (6)

// vldctrl bits
#define BDU_CTRL_START_CODE_ENABLE  (1U << 0)
#define BDU_CTRL_BIT_SHIFTER_ENABLE (1U << 1)

// vldmode bits
#define BDU_MODE_INTRA_VLC_FORMAT (1U << 0)
#define BDU_MODE_ALTERNATE_SCAN   (1U << 2)
#define BDU_MODE_MPEG1            (1U << 7)

// vldmblock bits
#define BDU_MBLOCK_INTRA     (1U << 7)
#define BDU_MBLOCK_FIELD_DCT (1U << 8)

// vldstatus bits
#define BDU_STATUS_AC_VLC_ERROR (1U << 0)
#define BDU_STATUS_DC_VLC_ERROR (1U << 1)
#define BDU_STATUS_IQ_VALID     (1U << 7)

// VLD DMA control register bits (MPE1)
#define VDMA_ACTIVE     (1U << 24)
#define VDMA_COUNT_MASK (0xFFFFEU)

bool mpegHwBusy = false;
uint32 mpegHwCycles = 0;
volatile uint32 mpegHwDue = 0;
bool mpegBduInUse = false;
alignas(64) uint32 mpegCoprFlags = 0;

namespace {

// One decoded macroblock waiting in the MCU: the IDCT output of its six blocks
struct MpegMcuSlot
{
  int16 block[6][64]; // raster order
  bool intra;
  bool fieldDCT;
  bool valid;
};

// ------------------------------------------------------------------------------------------
// MPEG-2 variable length code tables (ISO/IEC 13818-2 Annex B)

struct VlcEntry
{
  uint8 len;   // 0 = invalid code
  int8  run;   // VLC_EOB, VLC_ESCAPE or the run of zero coefficients
  int16 level; // magnitude (the sign bit follows the code)
};

constexpr int8 VLC_EOB = -1;
constexpr int8 VLC_ESCAPE = -2;

struct VlcCode { const char* bits; int8 run; int16 level; };

// Table B.14, DCT coefficients table zero (without the sign bit). "10" (end of block) and
// "11" (run 0, level 1) are not used for the first coefficient of a non-intra block, where
// "1" codes run 0, level 1.
const VlcCode tableB14[] = {
  {"10",VLC_EOB,0}, {"11",0,1}, {"011",1,1}, {"0100",0,2}, {"0101",2,1}, {"00101",0,3},
  {"00111",3,1}, {"00110",4,1}, {"000110",1,2}, {"000111",5,1}, {"000101",6,1}, {"000100",7,1},
  {"0000110",0,4}, {"0000100",2,2}, {"0000111",8,1}, {"0000101",9,1}, {"000001",VLC_ESCAPE,0},
  {"00100110",0,5}, {"00100001",0,6}, {"00100101",1,3}, {"00100100",3,2}, {"00100111",10,1},
  {"00100011",11,1}, {"00100010",12,1}, {"00100000",13,1},
  {"0000001010",0,7}, {"0000001100",1,4}, {"0000001011",2,3}, {"0000001111",4,2},
  {"0000001001",5,2}, {"0000001110",14,1}, {"0000001101",15,1}, {"0000001000",16,1},
  {"000000011101",0,8}, {"000000011000",0,9}, {"000000010011",0,10}, {"000000010000",0,11},
  {"000000011011",1,5}, {"000000010100",2,4}, {"000000011100",3,3}, {"000000010010",4,3},
  {"000000011110",6,2}, {"000000010101",7,2}, {"000000010001",8,2}, {"000000011111",17,1},
  {"000000011010",18,1}, {"000000011001",19,1}, {"000000010111",20,1}, {"000000010110",21,1},
  {"0000000011010",0,12}, {"0000000011001",0,13}, {"0000000011000",0,14}, {"0000000010111",0,15},
  {"0000000010110",1,6}, {"0000000010101",1,7}, {"0000000010100",2,5}, {"0000000010011",3,4},
  {"0000000010010",5,3}, {"0000000010001",9,2}, {"0000000010000",10,2}, {"0000000011111",22,1},
  {"0000000011110",23,1}, {"0000000011101",24,1}, {"0000000011100",25,1}, {"0000000011011",26,1},
  {"00000000011111",0,16}, {"00000000011110",0,17}, {"00000000011101",0,18}, {"00000000011100",0,19},
  {"00000000011011",0,20}, {"00000000011010",0,21}, {"00000000011001",0,22}, {"00000000011000",0,23},
  {"00000000010111",0,24}, {"00000000010110",0,25}, {"00000000010101",0,26}, {"00000000010100",0,27},
  {"00000000010011",0,28}, {"00000000010010",0,29}, {"00000000010001",0,30}, {"00000000010000",0,31},
  {"000000000011000",0,32}, {"000000000010111",0,33}, {"000000000010110",0,34}, {"000000000010101",0,35},
  {"000000000010100",0,36}, {"000000000010011",0,37}, {"000000000010010",0,38}, {"000000000010001",0,39},
  {"000000000010000",0,40}, {"000000000011111",1,8}, {"000000000011110",1,9}, {"000000000011101",1,10},
  {"000000000011100",1,11}, {"000000000011011",1,12}, {"000000000011010",1,13}, {"000000000011001",1,14},
  {"0000000000010011",1,15}, {"0000000000010010",1,16}, {"0000000000010001",1,17}, {"0000000000010000",1,18},
  {"0000000000010100",6,3}, {"0000000000011010",11,2}, {"0000000000011001",12,2}, {"0000000000011000",13,2},
  {"0000000000010111",14,2}, {"0000000000010110",15,2}, {"0000000000010101",16,2}, {"0000000000011111",27,1},
  {"0000000000011110",28,1}, {"0000000000011101",29,1}, {"0000000000011100",30,1}, {"0000000000011011",31,1},
};

// Table B.15, DCT coefficients table one (intra blocks with intra_vlc_format = 1). Codes of
// 12 bits and more that are not listed here are the same as in table B.14.
const VlcCode tableB15[] = {
  {"0110",VLC_EOB,0}, {"10",0,1}, {"010",1,1}, {"110",0,2}, {"00101",2,1}, {"0111",0,3},
  {"00111",3,1}, {"000110",4,1}, {"00110",1,2}, {"000111",5,1}, {"0000110",6,1}, {"0000100",7,1},
  {"11100",0,4}, {"0000111",2,2}, {"0000101",8,1}, {"1111000",9,1}, {"000001",VLC_ESCAPE,0},
  {"11101",0,5}, {"000101",0,6}, {"1111001",1,3}, {"00100110",3,2}, {"1111010",10,1},
  {"00100001",11,1}, {"00100101",12,1}, {"00100100",13,1}, {"000100",0,7}, {"00100111",1,4},
  {"11111100",2,3}, {"11111101",4,2}, {"000000100",5,2}, {"000000101",14,1}, {"000000111",15,1},
  {"0000001101",16,1}, {"1111011",0,8}, {"1111100",0,9}, {"00100011",0,10}, {"00100010",0,11},
  {"00100000",1,5}, {"0000001100",2,4}, {"11111010",0,12}, {"11111011",0,13}, {"11111110",0,14},
  {"11111111",0,15},
};

// Table B.12 / B.13, dct_dc_size_luminance / dct_dc_size_chrominance (the size is the index)
const char* const tableB12[12] = { "100","00","01","101","110","1110","11110","111110","1111110","11111110","111111110","111111111" };
const char* const tableB13[12] = { "00","01","10","110","1110","11110","111110","1111110","11111110","111111110","1111111110","1111111111" };

const uint8 scanZigzag[64] = {
   0, 1, 8,16, 9, 2, 3,10,17,24,32,25,18,11, 4, 5,12,19,26,33,40,48,41,34,27,20,13, 6, 7,14,21,28,
  35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63 };
const uint8 scanAlternate[64] = {
   0, 8,16,24, 1, 9, 2,10,17,25,32,40,48,56,57,49,41,33,26,18, 3,11, 4,12,19,27,34,42,50,58,35,43,
  51,59,20,28, 5,13, 6,14,21,29,36,44,52,60,37,45,53,61,22,30, 7,15,23,31,38,46,54,62,39,47,55,63 };

const uint8 defaultIntraMatrix[64] = {
   8,16,19,22,26,27,29,34,16,16,22,24,27,29,34,37,19,22,26,27,29,34,34,38,22,22,26,27,29,34,37,40,
  22,26,27,29,32,35,40,48,26,27,29,32,35,40,48,58,26,27,29,34,38,46,56,69,27,29,35,38,46,56,69,83 };

// 16-bit lookup tables: indexed by the next 16 bits of the bitstream
VlcEntry vlcTable0[65536], vlcTable1[65536], dcLumaTable[65536], dcChromaTable[65536];
double idctCos[8][8]; // C(u)/2 * cos((2x+1)u*pi/16), [x][u]
bool tablesBuilt = false;

void AddCode(VlcEntry* const table, const char* const bits, const int8 run, const int16 level)
{
  const uint32 len = (uint32)strlen(bits);
  uint32 code = 0;
  for(uint32 i = 0; i < len; i++)
    code = (code << 1) | (bits[i] == '1');
  const uint32 first = code << (16 - len);
  const uint32 count = 1U << (16 - len);
  for(uint32 i = 0; i < count; i++)
    table[first + i] = { (uint8)len, run, level };
}

void BuildTables()
{
  if(tablesBuilt)
    return;
  memset(vlcTable0, 0, sizeof(vlcTable0));
  memset(vlcTable1, 0, sizeof(vlcTable1));
  for(const VlcCode& c : tableB14)
  {
    AddCode(vlcTable0, c.bits, c.run, c.level);
    if(strlen(c.bits) >= 12)
      AddCode(vlcTable1, c.bits, c.run, c.level);
  }
  for(const VlcCode& c : tableB15)
    AddCode(vlcTable1, c.bits, c.run, c.level);
  for(int16 i = 0; i < 12; i++)
  {
    AddCode(dcLumaTable, tableB12[i], 0, i);
    AddCode(dcChromaTable, tableB13[i], 0, i);
  }
  for(int x = 0; x < 8; x++)
    for(int u = 0; u < 8; u++)
      idctCos[x][u] = ((u == 0) ? sqrt(0.5) : 1.0) * 0.5 * cos((2 * x + 1) * u * 3.14159265358979323846 / 16.0);
  tablesBuilt = true;
}

// ------------------------------------------------------------------------------------------
// BDU state

struct BDU
{
  // bit shifter: bitstream bytes pulled from the VLD DMA, consumed from bit position rd
  std::vector<uint8> fifo;
  uint32 rd;

  uint32 mode, mblock, cbp, ctrl, status;
  uint32 lastCmd, lastBits;
  int32 dcPred[3];

  bool searching;    // getStartCode waiting for more data
  bool startFound;   // coprCC[1]
  uint32 pendingShift;
  bool pendingDecode;

  uint8 iqWeights[2][64]; // [0] non-intra, [1] intra, raster order
  int16 dzz[64];          // de-zigzag memory, raster order

  // comm packets that follow a fill command
  uint32 commCmd, commPackets, commIndex;

  // VLD DMA channel state (the registers themselves are in MPE1)
  uint32 vdmaOffset[2];
  // channels are read in the order they were started
  uint32 vdmaStartOrder[2], vdmaStarts;
  bool vdmaRunning[2];

  MpegMcuSlot mcu[2];
  uint32 mcuWrite;

  // MPE2 cycles until the BDU finishes the current macroblock, and until the MCU has its IDCT
  uint32 bduBusy, dctBusy;
};

BDU bdu;

// Approximate hardware timing: the VLC decoder handles about one symbol per clock, the
// MCU then needs a few hundred clocks for the IDCT of six blocks. Drivers prepare the
// motion compensation commands for a macroblock while it is being decoded, so the
// completion interrupts must not arrive at once.
constexpr uint32 BDU_DECODE_BASE_CYCLES = 32;
constexpr uint32 MCU_DCT_CYCLES = 400;

void ResetBitShifter()
{
  bdu.fifo.clear();
  bdu.rd = 0;
  bdu.searching = false;
  bdu.pendingShift = 0;
  bdu.pendingDecode = false;
}

void ResetDcPredictors()
{
  // reset value is 2^(7 + intra_dc_precision) = 1024 / intra_dc_mult
  uint32 mult = (bdu.mode >> 3) & 0xF;
  if(mult == 0)
    mult = 8;
  bdu.dcPred[0] = bdu.dcPred[1] = bdu.dcPred[2] = (int32)(1024 / mult);
}

// Pull the next 16 bits from the VLD DMA of MPE1. Returns false if no channel has data.
bool PullWord()
{
  if(!(bdu.ctrl & BDU_CTRL_BIT_SHIFTER_ENABLE))
    return false;

  MPE& mpe1 = nuonEnv.mpe[1];
  for(uint32 tries = 0; tries < 2; tries++)
  {
    // the active channel that was started first
    int32 ch = -1;
    for(uint32 c = 0; c < 2; c++)
    {
      const uint32 ctlc = c ? mpe1.vdmactlb : mpe1.vdmactla;
      if(!(ctlc & VDMA_ACTIVE))
      {
        bdu.vdmaRunning[c] = false;
        continue;
      }
      if(!bdu.vdmaRunning[c])
      {
        bdu.vdmaRunning[c] = true;
        bdu.vdmaStartOrder[c] = ++bdu.vdmaStarts;
      }
      if(ch < 0 || (int32)(bdu.vdmaStartOrder[c] - bdu.vdmaStartOrder[ch]) < 0)
        ch = (int32)c;
    }
    if(ch < 0)
      break;

    uint32& ctl = ch ? mpe1.vdmactlb : mpe1.vdmactla;
    uint32& ptr = ch ? mpe1.vdmaptrb : mpe1.vdmaptra;
    uint32 count = ctl & VDMA_COUNT_MASK;
    const bool pushed = (count != 0);
    if(pushed)
    {
      const uint8* const src = &mpe1.dtrom[((ptr & 0x007FFFF0U) + bdu.vdmaOffset[ch]) & MPE_VALID_MEMORY_MASK];
      bdu.fifo.push_back(src[0]);
      bdu.fifo.push_back(src[1]);
      bdu.vdmaOffset[ch] += 2;
      if(bdu.vdmaOffset[ch] == 16)
      {
        ptr = (ptr + 16) & 0x007FFFF0U;
        bdu.vdmaOffset[ch] = 0;
      }
      count -= 2;
      ctl = (ctl & ~VDMA_COUNT_MASK) | count;
    }
    if(count == 0)
    {
      //channel finished
      ctl &= ~VDMA_ACTIVE;
      bdu.vdmaRunning[ch] = false;
      mpe1.TriggerInterrupt(INT_VDMADONE | INT_VDMAREADY);
    }
    if(pushed)
      return true;
  }

  // both channels idle: ask MPE1 for more data
  if(!(mpe1.PendingIntsrc() & INT_VDMAREADY))
    mpe1.TriggerInterrupt(INT_VDMAREADY);
  return false;
}

inline uint32 Available() { return (uint32)bdu.fifo.size() * 8 - bdu.rd; }

bool Need(const uint32 bits)
{
  while(Available() < bits)
    if(!PullWord())
      return false;
  return true;
}

// Next n bits (1..32), MSB first. Need(n) must have succeeded.
uint32 Peek(const uint32 n)
{
  const uint32 byte = bdu.rd >> 3;
  uint64 v = 0;
  for(uint32 i = 0; i < 5; i++)
    v = (v << 8) | ((byte + i < bdu.fifo.size()) ? bdu.fifo[byte + i] : 0);
  return (uint32)((v << (24 + (bdu.rd & 7))) >> (64 - n));
}

inline void Skip(const uint32 n) { bdu.rd += n; }

void Compact()
{
  if(bdu.rd >= 8 * 4096)
  {
    const uint32 bytes = bdu.rd >> 3;
    bdu.fifo.erase(bdu.fifo.begin(), bdu.fifo.begin() + bytes);
    bdu.rd -= bytes * 8;
  }
}

bool ReadBits(const uint32 n, uint32& value)
{
  if(!Need(n))
    return false;
  value = Peek(n);
  Skip(n);
  return true;
}

// ------------------------------------------------------------------------------------------
// Macroblock decode

enum DecodeResult { DECODE_OK, DECODE_NEED_DATA, DECODE_DC_ERROR, DECODE_AC_ERROR };

DecodeResult DecodeBlock(const uint32 blockNum, const bool intra, int32 qf[64])
{
  const bool mpeg1 = (bdu.mode & BDU_MODE_MPEG1) != 0;
  const uint8* const scan = (bdu.mode & BDU_MODE_ALTERNATE_SCAN) ? scanAlternate : scanZigzag;
  const VlcEntry* const table = (intra && (bdu.mode & BDU_MODE_INTRA_VLC_FORMAT)) ? vlcTable1 : vlcTable0;
  uint32 n = 0;

  memset(qf, 0, 64 * sizeof(int32));

  if(intra)
  {
    const uint32 cc = (blockNum < 4) ? 0 : (blockNum - 3);
    // dc size codes are at most 10 bits; a shorter code may still be complete
    if(!Need(10) && Available() == 0)
      return DECODE_NEED_DATA;
    const uint32 dcAvail = Available();
    const uint32 dcPeek = dcAvail >= 16 ? 16 : dcAvail;
    const VlcEntry& e = ((cc == 0) ? dcLumaTable : dcChromaTable)[Peek(dcPeek) << (16 - dcPeek)];
    // with fewer than 16 bits buffered a missing entry may just be a truncated code
    if(e.len == 0 || e.len > Available())
      return (e.len == 0 && dcAvail >= 16) ? DECODE_DC_ERROR : DECODE_NEED_DATA;
    Skip(e.len);
    const uint32 size = (uint32)e.level;
    int32 diff = 0;
    if(size != 0)
    {
      uint32 bits;
      if(!ReadBits(size, bits))
        return DECODE_NEED_DATA;
      diff = (int32)bits;
      if(bits < (1U << (size - 1)))
        diff = (int32)bits - (int32)((1U << size) - 1);
    }
    bdu.dcPred[cc] += diff;
    qf[0] = bdu.dcPred[cc];
    n = 1;
  }
  else
  {
    // first coefficient of a non-intra block: "1s" is run 0, level 1
    if(!Need(2))
      return DECODE_NEED_DATA;
    if(Peek(1))
    {
      qf[scan[0]] = Peek(2) & 1 ? -1 : 1;
      Skip(2);
      n = 1;
    }
  }

  while(true)
  {
    // longest code is 16 bits + sign, or a 24 bit escape (28 for MPEG-1)
    if(!Need(28))
    {
      // the end of the data may still hold a complete short code
      if(Available() == 0)
        return DECODE_NEED_DATA;
    }
    const uint32 avail = Available();
    const uint32 peekBits = avail >= 16 ? 16 : avail;
    const VlcEntry& e = table[Peek(peekBits) << (16 - peekBits)];
    if(e.len == 0)
      return (avail >= 16) ? DECODE_AC_ERROR : DECODE_NEED_DATA;
    if(e.run == VLC_EOB)
    {
      if(e.len > avail)
        return DECODE_NEED_DATA;
      Skip(e.len);
      break;
    }

    int32 run, level;
    if(e.run == VLC_ESCAPE)
    {
      const uint32 escBits = mpeg1 ? 6 + 6 + 8 : 6 + 6 + 12;
      if(avail < escBits)
        return DECODE_NEED_DATA;
      Skip(6);
      run = (int32)Peek(6);
      Skip(6);
      if(mpeg1)
      {
        level = (int32)(int8)Peek(8);
        Skip(8);
        if(level == 0 || level == -128)
        {
          if(!Need(8))
            return DECODE_NEED_DATA;
          const int32 ext = (int32)Peek(8);
          Skip(8);
          level = (level == 0) ? ext : ext - 256;
        }
      }
      else
      {
        level = (int32)(Peek(12) << 20) >> 20;
        Skip(12);
        if(level == 0 || level == -2048)
          return DECODE_AC_ERROR;
      }
    }
    else
    {
      if(e.len + 1U > avail)
        return DECODE_NEED_DATA;
      Skip(e.len);
      run = e.run;
      level = Peek(1) ? -e.level : e.level;
      Skip(1);
    }

    n += (uint32)run;
    if(n > 63)
      return DECODE_AC_ERROR;
    qf[scan[n]] = level;
    n++;
  }

  return DECODE_OK;
}

void InverseQuantize(const bool intra, const int32 qf[64], int32 f[64])
{
  const bool mpeg1 = (bdu.mode & BDU_MODE_MPEG1) != 0;
  const uint32 quant = bdu.mblock & 0x7F;
  const uint8* const w = bdu.iqWeights[intra ? 1 : 0];
  int32 sum = 0;

  for(uint32 i = 0; i < 64; i++)
  {
    int32 v;
    if(intra && i == 0)
    {
      uint32 mult = (bdu.mode >> 3) & 0xF;
      if(mult == 0)
        mult = 8;
      v = qf[0] * (int32)mult;
    }
    else if(qf[i] == 0)
      v = 0;
    else
    {
      const int32 mag = qf[i] < 0 ? -qf[i] : qf[i];
      int32 r = ((2 * mag + (intra ? 0 : 1)) * (int32)w[i] * (int32)quant) / 32;
      if(mpeg1 && r != 0 && (r & 1) == 0)
        r--; // oddification
      v = qf[i] < 0 ? -r : r;
    }
    if(v > 2047) v = 2047;
    if(v < -2048) v = -2048;
    f[i] = v;
    sum += v;
  }

  // mismatch control
  if(!mpeg1 && (sum & 1) == 0)
    f[63] += (f[63] & 1) ? -1 : 1;
}

void IDCT(const int32 f[64], int16 out[64])
{
  bool acZero = true;
  for(uint32 i = 1; i < 64; i++)
    if(f[i]) { acZero = false; break; }

  if(acZero)
  {
    int32 v = (int32)floor(f[0] / 8.0 + 0.5);
    if(v > 255) v = 255;
    if(v < -256) v = -256;
    for(uint32 i = 0; i < 64; i++)
      out[i] = (int16)v;
    return;
  }

  double tmp[64];
  // rows: tmp[v][x] = sum_u c(x,u) F[v][u]
  for(uint32 v = 0; v < 8; v++)
    for(uint32 x = 0; x < 8; x++)
    {
      double s = 0.0;
      for(uint32 u = 0; u < 8; u++)
        s += idctCos[x][u] * f[v * 8 + u];
      tmp[v * 8 + x] = s;
    }
  // columns: out[y][x] = sum_v c(y,v) tmp[v][x]
  for(uint32 x = 0; x < 8; x++)
    for(uint32 y = 0; y < 8; y++)
    {
      double s = 0.0;
      for(uint32 v = 0; v < 8; v++)
        s += idctCos[y][v] * tmp[v * 8 + x];
      int32 r = (int32)floor(s + 0.5);
      if(r > 255) r = 255;
      if(r < -256) r = -256;
      out[y * 8 + x] = (int16)r;
    }
}

void UpdateFlags();

void UpdateBusy()
{
  mpegHwBusy = (bdu.bduBusy | bdu.dctBusy) != 0;
  mpegHwDue = (bdu.bduBusy && (!bdu.dctBusy || (bdu.bduBusy < bdu.dctBusy))) ? bdu.bduBusy : bdu.dctBusy;
}

// MPE2 executed cycles: count down the macroblock decode and the IDCT
void Advance(const uint32 cycles)
{
  MPE& mpe2 = nuonEnv.mpe[2];
  if(bdu.bduBusy)
  {
    if(bdu.bduBusy > cycles)
      bdu.bduBusy -= cycles;
    else
    {
      bdu.bduBusy = 0;
      mpe2.TriggerInterrupt(INT_BDUMBDONE);
      UpdateFlags();
    }
  }
  if(bdu.dctBusy)
  {
    if(bdu.dctBusy > cycles)
      bdu.dctBusy -= cycles;
    else
    {
      bdu.dctBusy = 0;
      mpe2.TriggerInterrupt(INT_MCUDCTDONE);
    }
  }
  UpdateBusy();
}

// Decode the macroblock at the bit shifter into the next MCU slot. Returns false if the
// bitstream ran out (the bit shifter is then left where the macroblock starts).
bool DecodeMacroblock()
{
  const bool intra = (bdu.mblock & BDU_MBLOCK_INTRA) != 0;
  // the driver writes vlcbp for every macroblock (0x3F for intra ones, 0 for skipped ones)
  const uint32 cbp = bdu.cbp & 0x3F;
  const uint32 startRd = bdu.rd;
  int32 savedPred[3];
  memcpy(savedPred, bdu.dcPred, sizeof(savedPred));

  int32 qf[6][64];
  DecodeResult result = DECODE_OK;
  for(uint32 b = 0; b < 6 && result == DECODE_OK; b++)
  {
    if(cbp & (0x20U >> b))
      result = DecodeBlock(b, intra, qf[b]);
    else
      memset(qf[b], 0, sizeof(qf[b]));
  }

  if(result == DECODE_NEED_DATA)
  {
    bdu.rd = startRd;
    memcpy(bdu.dcPred, savedPred, sizeof(savedPred));
    return false;
  }

  MPE& mpe2 = nuonEnv.mpe[2];
  if(result != DECODE_OK)
  {
    bdu.status |= (result == DECODE_DC_ERROR) ? BDU_STATUS_DC_VLC_ERROR : BDU_STATUS_AC_VLC_ERROR;
    mpe2.TriggerInterrupt(INT_BDUERROR | INT_BDUMBDONE);
    return true;
  }

  MpegMcuSlot& slot = bdu.mcu[bdu.mcuWrite];
  for(uint32 b = 0; b < 6; b++)
  {
    if(cbp & (0x20U >> b))
    {
      int32 f[64];
      InverseQuantize(intra, qf[b], f);
      IDCT(f, slot.block[b]);
    }
    else
      memset(slot.block[b], 0, sizeof(slot.block[b]));
  }
  slot.intra = intra;
  slot.fieldDCT = (bdu.mblock & BDU_MBLOCK_FIELD_DCT) != 0;
  slot.valid = true;
  bdu.mcuWrite ^= 1;

  // MPE2 cycles of earlier blocks not counted yet belong to the work in progress (with threads,
  // only MPE2's own thread holds them)
  if(mpegHwCycles && (!mpeThreaded || (mpeRunningHere == 2)))
  {
    const uint32 cycles = mpegHwCycles;
    mpegHwCycles = 0;
    Advance(cycles);
  }
  bdu.bduBusy = BDU_DECODE_BASE_CYCLES + (bdu.rd - startRd) / 2;
  bdu.dctBusy = bdu.bduBusy + MCU_DCT_CYCLES;
  UpdateBusy();
  Compact();
  return true;
}

// Continue whatever is waiting for bitstream data
void Resume()
{
  if(bdu.searching)
  {
    // start codes are byte aligned
    if(bdu.rd & 7)
      bdu.rd = (bdu.rd + 7) & ~7U;
    while(true)
    {
      if(!Need(24))
        break;
      if(Peek(24) == 0x000001)
      {
        Skip(24);
        bdu.searching = false;
        bdu.startFound = true;
        Compact();
        break;
      }
      Skip(8);
      Compact();
    }
  }

  if(!bdu.searching && bdu.pendingShift)
  {
    if(Need(bdu.pendingShift))
    {
      Skip(bdu.pendingShift);
      bdu.pendingShift = 0;
    }
  }

  if(!bdu.searching && !bdu.pendingShift && bdu.pendingDecode)
  {
    if(DecodeMacroblock())
      bdu.pendingDecode = false;
  }

  UpdateFlags();
}

// coprCC[0]: vlddata holds 28 valid bits; coprCC[1]: start code found
void UpdateFlags()
{
  uint32 flags = 0;
  if(!bdu.searching && !bdu.pendingShift && !bdu.pendingDecode && !bdu.bduBusy && Need(28))
    flags |= CC_COPROCESSOR0;
  if(bdu.startFound)
    flags |= CC_COPROCESSOR1;
  mpegCoprFlags = flags;
  mpegBduInUse = true;
  // only MPE2's own thread writes its cc: from another thread (MPE1 restarting the VLD DMA)
  // the write could undo flags MPE2 has just set. MPE2 applies mpegCoprFlags after each block.
  if(!mpeThreaded || (mpeRunningHere == 2))
  {
    MPE& mpe2 = nuonEnv.mpe[2];
    mpe2.cc = (mpe2.cc & ~(CC_COPROCESSOR0 | CC_COPROCESSOR1)) | flags;
  }
}

uint32 VldData()
{
  if(bdu.searching || bdu.pendingShift || bdu.pendingDecode || bdu.bduBusy)
    return 0;
  if(Need(28))
    return Peek(28);
  const uint32 avail = Available();
  return avail ? (Peek(avail) << (28 - avail)) : 0;
}

void ReplyPacket(const uint32 target, const uint32 packet[4])
{
  // no queueing (dropped if the buffer is full): only the IQ fill commands are used by known drivers
  CommDeliver(target, COMM_ID_BDU, packet, 0, COMM_RECV_BUFFER_FULL_BIT);
}

} // namespace

// ------------------------------------------------------------------------------------------

// With threads, MPE1, MPE2 and the comm bus (main thread) reach the decoder hardware: one lock,
// nested calls on the same thread pass
alignas(64) static volatile long mpegLock = 0;
static thread_local int mpegLockDepth = 0;
struct MpegLockScope
{
  const bool bOn;
  MpegLockScope() : bOn(mpeThreaded != 0)
  {
    if(bOn && (mpegLockDepth++ == 0))
      while(_InterlockedCompareExchange(&mpegLock, 1, 0) != 0)
        CpuRelax();
  }
  ~MpegLockScope()
  {
    if(bOn && (--mpegLockDepth == 0))
      _InterlockedExchange(&mpegLock, 0);
  }
};

void MpegHW_Reset()
{
  BuildTables();
  ResetBitShifter();
  bdu.mode = 8 << 3;
  bdu.mblock = 0;
  bdu.cbp = 0;
  bdu.ctrl = 0;
  bdu.status = 0;
  bdu.lastCmd = 0;
  bdu.lastBits = 0;
  bdu.startFound = false;
  ResetDcPredictors();
  memcpy(bdu.iqWeights[1], defaultIntraMatrix, 64);
  memset(bdu.iqWeights[0], 16, 64);
  memset(bdu.dzz, 0, sizeof(bdu.dzz));
  bdu.commCmd = 0;
  bdu.commPackets = 0;
  bdu.commIndex = 0;
  bdu.vdmaOffset[0] = bdu.vdmaOffset[1] = 0;
  bdu.vdmaStartOrder[0] = bdu.vdmaStartOrder[1] = 0;
  bdu.vdmaStarts = 0;
  bdu.vdmaRunning[0] = bdu.vdmaRunning[1] = false;
  memset(bdu.mcu, 0, sizeof(bdu.mcu));
  bdu.mcuWrite = 0;
  bdu.bduBusy = bdu.dctBusy = 0;
  mpegHwBusy = false;
  mpegHwCycles = 0;
  mpegHwDue = 0;
  mpegBduInUse = false;
  mpegCoprFlags = 0;
}

void MpegHW_Tick(const uint32 cycles)
{
  const MpegLockScope lock;
  Advance(cycles);
}

uint32 MpegHW_ReadBDU(const uint32 address)
{
  const MpegLockScope lock;
  switch((address >> 4) & 0x3F)
  {
    case 0x30: //vldstatus
      return bdu.status & (BDU_STATUS_IQ_VALID | BDU_STATUS_DC_VLC_ERROR | BDU_STATUS_AC_VLC_ERROR);
    case 0x31: //vlddata
    {
      const uint32 v = VldData();
      UpdateFlags();
      return v;
    }
    case 0x32: //vldzeros
    {
      const uint32 v = VldData();
      uint32 zeros = 0;
      while(zeros < 15 && !(v & (1U << (27 - zeros))))
        zeros++;
      return zeros;
    }
    case 0x33: //vlddebug1
      return ((bdu.mode & 0xFF) << 13) | ((bdu.cbp & 0x3F) << 7) | ((bdu.lastBits & 0x1F) << 2) | (bdu.ctrl & 3);
    case 0x34: //vlddebug2
      return ((bdu.lastCmd & 7) << 9) | (bdu.mblock & 0x1FF);
    case 0x35: //vlddebug3
      return (Available() > 44 ? 44 : Available()) << 25;
    default:
      return 0;
  }
}

void MpegHW_WriteBDU(const uint32 address, const uint32 data)
{
  const MpegLockScope lock;
  switch((address >> 4) & 0x3F)
  {
    case 0x20: //vldcmd
      bdu.lastCmd = data & 7;
      switch(data & 7)
      {
        case BDU_CMD_GET_START_CODE:
          bdu.startFound = false;
          bdu.pendingShift = 0;
          bdu.searching = (bdu.ctrl & BDU_CTRL_START_CODE_ENABLE) != 0;
          break;
        case BDU_CMD_RESET_DC_PRED:
          ResetDcPredictors();
          break;
        case BDU_CMD_RESET_BITSHIFTER:
          ResetBitShifter();
          break;
        case BDU_CMD_RESET_BDU:
          ResetBitShifter();
          bdu.status &= ~(BDU_STATUS_DC_VLC_ERROR | BDU_STATUS_AC_VLC_ERROR);
          bdu.startFound = false;
          ResetDcPredictors();
          break;
        case BDU_CMD_DECODE_MBLOCK:
          if(!bdu.bduBusy)
            bdu.pendingDecode = true;
          break;
        case BDU_CMD_CLEAR_ERRORS:
          bdu.status &= ~(BDU_STATUS_DC_VLC_ERROR | BDU_STATUS_AC_VLC_ERROR);
          break;
      }
      Resume();
      return;
    case 0x21: //vldmode
      bdu.mode = data & 0xFF;
      return;
    case 0x22: //vldmblock
      bdu.mblock = data & 0x1FF;
      return;
    case 0x23: //vlcbp
      bdu.cbp = data & 0x3F;
      return;
    case 0x24: //vldbits
      bdu.lastBits = data & 0x1F;
      bdu.pendingShift += data & 0x1F;
      Resume();
      return;
    case 0x25: //vldctrl
      bdu.ctrl = data & 3;
      Resume();
      return;
    case 0x26: //vldresetiqvalid
      bdu.status &= ~BDU_STATUS_IQ_VALID;
      return;
    default:
      return;
  }
}

void MpegHW_WriteVdmaRegister(MPE& mpe, uint32& reg, const uint32 value, const uint32 address)
{
  const MpegLockScope lock;
  reg = value;
  if(mpe.mpeIndex == 1)
    MpegHW_VldDmaWritten(address);
}

void MpegHW_AssertVdmaReady()
{
  const MpegLockScope lock;
  // vdmaready is a level: it stays asserted while a VLD DMA channel is idle, so a driver
  // that disables it until it has more data gets the interrupt again when it re-enables it
  MPE& mpe1 = nuonEnv.mpe[1];
  if((mpe1.inten1 & INT_VDMAREADY) && !(mpe1.PendingIntsrc() & INT_VDMAREADY) &&
     (!(mpe1.vdmactla & VDMA_ACTIVE) || !(mpe1.vdmactlb & VDMA_ACTIVE)))
    mpe1.TriggerInterrupt(INT_VDMAREADY);
}

void MpegHW_VldDmaWritten(const uint32 address)
{
  const MpegLockScope lock;
  // a new pointer restarts the channel at the first byte of its vector
  if(address == 0x1120)
    bdu.vdmaOffset[0] = 0;
  else if(address == 0x1130)
    bdu.vdmaOffset[1] = 0;
  // note the start order of a channel as soon as it is activated
  MPE& mpe1 = nuonEnv.mpe[1];
  for(uint32 c = 0; c < 2; c++)
  {
    const bool active = ((c ? mpe1.vdmactlb : mpe1.vdmactla) & VDMA_ACTIVE) != 0;
    if(active && !bdu.vdmaRunning[c])
    {
      bdu.vdmaRunning[c] = true;
      bdu.vdmaStartOrder[c] = ++bdu.vdmaStarts;
    }
    else if(!active)
      bdu.vdmaRunning[c] = false;
  }
  Resume();
}

void MpegHW_CommBDU(const uint32 source, const uint32 packet[4])
{
  const MpegLockScope lock;
  if(bdu.commPackets)
  {
    // data packet of a fill command
    for(uint32 i = 0; i < 4; i++)
    {
      if(bdu.commCmd == 4)
      {
        // DZZ fill: 12-bit entries, written through the zigzag scan
        if(bdu.commIndex < 64)
          bdu.dzz[scanZigzag[bdu.commIndex]] = (int16)(packet[i] & 0xFFF);
        bdu.commIndex++;
      }
      else
      {
        // IQ fill: four weights per long word, first byte first
        for(uint32 j = 0; j < 4; j++, bdu.commIndex++)
          if(bdu.commIndex < 64)
            bdu.iqWeights[bdu.commCmd == 1 ? 1 : 0][bdu.commIndex] = (uint8)(packet[i] >> (24 - 8 * j));
      }
    }
    bdu.commPackets--;
    return;
  }

  bdu.commCmd = packet[0] & 7;
  bdu.commIndex = 0;
  switch(bdu.commCmd)
  {
    case 1: //Fill IQ Intra
    case 2: //Fill IQ Non-Intra
      bdu.commPackets = 4;
      break;
    case 3: //DZZ read
      for(uint32 p = 0; p < 16; p++)
      {
        const uint32 reply[4] = { (uint32)bdu.dzz[p * 4] & 0xFFF, (uint32)bdu.dzz[p * 4 + 1] & 0xFFF, (uint32)bdu.dzz[p * 4 + 2] & 0xFFF, (uint32)bdu.dzz[p * 4 + 3] & 0xFFF };
        ReplyPacket(source, reply);
      }
      break;
    case 4: //DZZ fill
      bdu.commPackets = 16;
      break;
    case 5: //IntraTransfer
    case 6: //non-intraTransfer
      for(uint32 i = 0; i < 64; i++)
        bdu.iqWeights[bdu.commCmd == 5 ? 1 : 0][i] = (uint8)bdu.dzz[i];
      bdu.status |= BDU_STATUS_IQ_VALID;
      break;
    case 7: //Read IQ
      for(uint32 p = 0; p < 8; p++)
      {
        uint32 reply[4];
        for(uint32 i = 0; i < 4; i++)
        {
          const uint32 a = p * 16 + i * 4;
          const uint8* const w = &bdu.iqWeights[a >> 6][a & 63];
          reply[i] = ((uint32)w[0] << 24) | ((uint32)w[1] << 16) | ((uint32)w[2] << 8) | w[3];
        }
        ReplyPacket(source, reply);
      }
      break;
  }
}

// ------------------------------------------------------------------------------------------
// Motion compensation unit
//
// The MPEG driver sends the MCU one group of motion predictor DMA commands per macroblock
// and component (Y, Cr, Cb): prediction reads from reference frames, then write-backs of
// prediction + IDCT residual into the frame being decoded. Command mode bits:
//   13    read (fetch a prediction) / write back
//   11    pixel mode (raw transfer) instead of MCU mode
//   10    last command of the macroblock
//   6     4:3 horizontal scaling on write-back
//   5     average with the prediction already held (bidirectional prediction)
//   4-3   component: 00 Y, 01 Cr, 11 Cb (10 Cr/Cb, pixel mode only)
//   2-0   000/001 16x16 frame, 010/011 16x16 field, 1x0/1x1 16x8 field: bit 0 selects the
//         destination field (top/bottom lines of the macroblock)
// x and y are half-pel positions (in field lines for field transfers). Bit 7 of the base
// address selects the bottom field of the frame for field transfers. Frames are stored as a
// raster luminance map (xsize*16 bytes per line) followed by a raster map of Cr,Cb byte pairs.

namespace {

struct MCU
{
  uint8 pred[3][16][16]; // Y, Cr, Cb (chroma uses 8x8)
  uint8 predCount[3][16];
  int16 residual[3][16][16];
  bool haveResidual;
};

MCU mcu;

inline const uint8* MainBusByte(const uint32 address)
{
  return &nuonEnv.mainBusDRAM[address & (MAIN_BUS_SIZE - 1)];
}

inline uint8* MainBusByteW(const uint32 address)
{
  return &nuonEnv.mainBusDRAM[address & (MAIN_BUS_SIZE - 1)];
}

// Take the oldest decoded macroblock from the BDU and arrange it in frame line order
void LoadResidual()
{
  memset(mcu.residual, 0, sizeof(mcu.residual));
  MpegMcuSlot& slot = bdu.mcu[bdu.mcuWrite ^ 1].valid ? bdu.mcu[bdu.mcuWrite ^ 1] : bdu.mcu[bdu.mcuWrite];
  if(!slot.valid)
    return;
  for(uint32 b = 0; b < 4; b++)
  {
    const uint32 x0 = (b & 1) * 8;
    for(uint32 r = 0; r < 8; r++)
    {
      // field DCT: blocks 0/1 hold the top field lines, blocks 2/3 the bottom field lines
      const uint32 line = slot.fieldDCT ? (r * 2 + (b >> 1)) : ((b >> 1) * 8 + r);
      for(uint32 i = 0; i < 8; i++)
        mcu.residual[0][line][x0 + i] = slot.block[b][r * 8 + i];
    }
  }
  for(uint32 r = 0; r < 8; r++)
    for(uint32 i = 0; i < 8; i++)
    {
      mcu.residual[2][r][i] = slot.block[4][r * 8 + i]; // Cb
      mcu.residual[1][r][i] = slot.block[5][r * 8 + i]; // Cr
    }
  slot.valid = false;
}

struct Geometry
{
  uint32 comp;      // 0 Y, 1 Cr, 2 Cb
  uint32 size;      // 16 or 8
  uint32 rows;      // macroblock lines transferred
  uint32 firstRow, rowStep;
  uint32 frameBase; // address of the first line of the (field of the) frame
  uint32 lineStride;
  uint32 sampleStep, sampleOffset;
};

Geometry GetGeometry(const uint32 flags, const uint32 base)
{
  Geometry g;
  const uint32 rc = (flags >> 3) & 3;
  g.comp = (rc == 0) ? 0 : ((rc == 3) ? 2 : 1);
  g.size = g.comp ? 8 : 16;
  const uint32 stride = ((flags >> 16) & 0xFF) * 16;
  const uint32 fff = flags & 7;
  const bool field = (fff >= 2);
  g.frameBase = (base & ~0x80U) + (field && (base & 0x80U) ? stride : 0);
  g.lineStride = field ? stride * 2 : stride;
  if(fff >= 4)
  {
    g.rows = g.size / 2;
    g.firstRow = fff & 1;
    g.rowStep = 2;
  }
  else
  {
    g.rows = g.size;
    g.firstRow = 0;
    g.rowStep = 1;
  }
  g.sampleStep = g.comp ? 2 : 1;
  g.sampleOffset = (g.comp == 2) ? 1 : 0;
  return g;
}

void Predict(const uint32 flags, const uint32 base, const uint32 x, const uint32 y)
{
  const Geometry g = GetGeometry(flags, base);
  // field transfers: y counts frame lines, so field line = y / 4
  const bool field = (flags & 7) >= 2;
  const uint32 hx = x & 1, hy = field ? ((y >> 1) & 1) : (y & 1);
  const uint32 sx = (x & 0x7FF) >> 1, sy = (y & 0x7FF) >> (field ? 2 : 1);
  const bool average = (flags & (1U << 5)) != 0;
  for(uint32 i = 0; i < g.rows; i++)
  {
    const uint32 row = g.firstRow + i * g.rowStep;
    const uint32 line0 = g.frameBase + (sy + i) * g.lineStride + g.sampleOffset;
    const uint32 line1 = line0 + g.lineStride;
    const bool avg = average && mcu.predCount[g.comp][row];
    for(uint32 c = 0; c < g.size; c++)
    {
      const uint32 o0 = (sx + c) * g.sampleStep, o1 = o0 + g.sampleStep;
      uint32 p;
      const uint32 a = *MainBusByte(line0 + o0);
      if(hx && hy)
        p = (a + *MainBusByte(line0 + o1) + *MainBusByte(line1 + o0) + *MainBusByte(line1 + o1) + 2) >> 2;
      else if(hx)
        p = (a + *MainBusByte(line0 + o1) + 1) >> 1;
      else if(hy)
        p = (a + *MainBusByte(line1 + o0) + 1) >> 1;
      else
        p = a;
      uint8& d = mcu.pred[g.comp][row][c];
      d = avg ? (uint8)((d + p + 1) >> 1) : (uint8)p;
    }
    mcu.predCount[g.comp][row]++;
  }
}

void WriteBack(const uint32 flags, const uint32 base, const uint32 x, const uint32 y)
{
  const Geometry g = GetGeometry(flags, base);
  if(!mcu.haveResidual)
  {
    LoadResidual();
    mcu.haveResidual = true;
  }
  const uint32 dx = (x & 0x7FF) >> 1, dy = (y & 0x7FF) >> (((flags & 7) >= 2) ? 2 : 1);
  for(uint32 i = 0; i < g.rows; i++)
  {
    const uint32 row = g.firstRow + i * g.rowStep;
    const uint32 line = g.frameBase + (dy + i) * g.lineStride + g.sampleOffset;
    const bool predicted = mcu.predCount[g.comp][row] != 0;
    for(uint32 c = 0; c < g.size; c++)
    {
      int32 v = mcu.residual[g.comp][row][c] + (predicted ? mcu.pred[g.comp][row][c] : 0);
      v = (v < 0) ? 0 : ((v > 255) ? 255 : v);
      *MainBusByteW(line + (dx + c) * g.sampleStep) = (uint8)v;
    }
  }
}

void EndMacroblock()
{
  memset(mcu.predCount, 0, sizeof(mcu.predCount));
  mcu.haveResidual = false;
}

} // namespace

uint32 MpegHW_MotionCommand(const uint32 flags, const uint32 base, const uint32 x, const uint32 y)
{
  const MpegLockScope lock;
  const bool bRead = (flags & (1U << 13)) != 0;
  if(!(flags & (1U << 11))) // pixel mode transfers are not used by known drivers
  {
    if(bRead)
      Predict(flags, base, x, y);
    else
      WriteBack(flags, base, x, y);
  }

  if(!bRead && (flags & (1U << 10)))
    EndMacroblock();

  if(flags & (1U << 30))
    return 0;
  // after the prediction reads the MCU holds the reconstructed macroblock
  return bRead ? (INT_MDMADONE | INT_MDMAREADY | INT_MCUMBDONE) : (INT_MDMADONE | INT_MDMAREADY);
}
