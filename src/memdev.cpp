#include "basetypes.h"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <vector>
#include "byteswap.h"
#include "memdev.h"
#include "mpe.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"

extern NuonEnvironment nuonEnv;

// The device record the BIOS keeps in its own memory, and gives to programs as a bootblock pointer.
// It starts with a copy of the start of the card, and programs may read and clear the error state.
#define MEMDEV_RECORD_ADDRESS (0x807A6000U)
#define MEMDEV_RECORD_SIZE (0xA4U)
#define MEMDEV_HEADER_SIZE (0x40U)
#define MEMDEV_SECTSIZE_OFFSET (0x08U)
#define MEMDEV_DEVSIZE_OFFSET (0x0CU)
#define MEMDEV_ERROR_OFFSET (0x48U) // error code and error flag (shorts), the flag is what read and write return

#define MEMDEV_ERROR_RETRIES (0x1006U) // the device didn't answer

#define MEMDEV_ERR_NO_DEVICE (0x13U)
#define MEMDEV_ERR_BAD_INDEX (0x16U)
#define MEMDEV_MAX_DEVICES (16U)

#define SB_MEMORY_PARALLEL (0x3010U) // sectors are addressed by their byte address
#define SB_MEMORY_MAGIC (0x0666U)
#define SBM_APPCODE (2U)

#define NEW_CARD_SECTOR_SIZE (256U)
#define NEW_CARD_SIZE (128U*1024U)
#define MAX_CARD_SIZE (16U*1024U*1024U)

static std::vector<uint8> card; // the whole card, empty = no card

static void PutLong(uint8* const p, const uint32 value)
{
  const uint32 v = SwapBytes(value);
  memcpy(p, &v, 4);
}

static uint32 GetLong(const uint8* const p)
{
  uint32 v;
  memcpy(&v, p, 4);
  return SwapBytes(v);
}

static uint8* Record()
{
  return &nuonEnv.systemBusDRAM[MEMDEV_RECORD_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK];
}

static void SetError(const uint32 code)
{
  PutLong(Record() + MEMDEV_ERROR_OFFSET, (code << 16) | 1U);
}

static uint32 ErrorFlag()
{
  return (uint32)(int32)(int16)(GetLong(Record() + MEMDEV_ERROR_OFFSET) & 0xFFFFU);
}

// The memory at address, or nullptr if the len bytes aren't all in one memory
static uint8* GetBuffer(const MPE &mpe, const uint32 address, const uint32 len, const bool bWrite)
{
  uint32 base, size;
  if(address >= SYSTEM_BUS_BASE)
  {
    base = SYSTEM_BUS_BASE;
    size = SYSTEM_BUS_SIZE;
  }
  else if(address >= MAIN_BUS_BASE)
  {
    base = MAIN_BUS_BASE;
    size = MAIN_BUS_SIZE;
  }
  else if((address >= MPE_ADDR_SPACE_BASE) && (address < MPE4_ADDR_BASE))
  {
    base = address & ~MPE_VALID_MEMORY_MASK; // the caller's own memory, or another MPE's
    size = MPE_LOCAL_MEMORY_SIZE;
  }
  else
    return nullptr;

  if((address - base >= size) || (len > size - (address - base)))
    return nullptr;
  return (uint8*)nuonEnv.GetPointerToBiosParam(mpe, address, bWrite ? len : 0);
}

static void CreateCard()
{
  card.assign(NEW_CARD_SIZE, 0xFF);
  memset(card.data(), 0, MEMDEV_HEADER_SIZE);
  PutLong(&card[0], (SB_MEMORY_MAGIC << 16) | SBM_APPCODE);
  PutLong(&card[MEMDEV_SECTSIZE_OFFSET], NEW_CARD_SECTOR_SIZE);
  PutLong(&card[MEMDEV_DEVSIZE_OFFSET], NEW_CARD_SIZE);
  memcpy(&card[0x18], "MEMORY CARD", 11);

  FILE* file;
  if(fopen_s(&file, nuonEnv.memoryCardFile.c_str(), "wb") != 0)
  {
    card.clear();
    return;
  }
  const bool bWritten = (fwrite(card.data(), 1, card.size(), file) == card.size());
  if((fclose(file) != 0) || !bWritten)
    card.clear();
}

void InitMemDev()
{
  card.clear();
  if(nuonEnv.memoryCardFile.empty())
    return;

  FILE* file;
  if(fopen_s(&file, nuonEnv.memoryCardFile.c_str(), "rb") == 0)
  {
    // a file that isn't usable as a card is left alone, and no card is present
    fseek(file, 0, SEEK_END);
    const long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    if((size >= (long)MEMDEV_HEADER_SIZE) && (size <= (long)MAX_CARD_SIZE))
    {
      card.resize(size);
      if(fread(card.data(), 1, size, file) != (size_t)size)
        card.clear();
    }
    fclose(file);
  }
  else if(errno == ENOENT)
    CreateCard();

  uint8* const record = Record();
  memset(record, 0, MEMDEV_RECORD_SIZE);
  if(!card.empty())
    memcpy(record, card.data(), MEMDEV_HEADER_SIZE);
}

//bootblock* _GetMemDevice(int i, int* port, int* id, int* err)
void GetMemDevice(MPE &mpe)
{
  const uint32 index = mpe.regs[0];
  const bool bPresent = (index == 0) && !card.empty() && (GetLong(Record() + MEMDEV_DEVSIZE_OFFSET) != 0);

  if(!bPresent)
  {
    if(uint8* const pErr = GetBuffer(mpe, mpe.regs[3], 4, true))
      PutLong(pErr, (index < MEMDEV_MAX_DEVICES) ? MEMDEV_ERR_NO_DEVICE : MEMDEV_ERR_BAD_INDEX);
    mpe.regs[0] = 0;
    return;
  }

  if(uint8* const pPort = GetBuffer(mpe, mpe.regs[1], 4, true))
    PutLong(pPort, 0);
  if(uint8* const pId = GetBuffer(mpe, mpe.regs[2], 4, true))
    PutLong(pId, SB_MEMORY_PARALLEL);
  mpe.regs[0] = MEMDEV_RECORD_ADDRESS;
}

//int _WriteMemDevSector(bootblock* bb, long sectno, char* ram)
//This type of card takes the byte address of the sector
void WriteMemDevSector(MPE &mpe)
{
  const uint32 bb = mpe.regs[0];
  const uint32 address = mpe.regs[1];
  const uint32 sectSize = GetLong(Record() + MEMDEV_SECTSIZE_OFFSET);

  if((bb != MEMDEV_RECORD_ADDRESS) || (address & (sectSize - 1)))
  {
    mpe.regs[0] = -1;
    return;
  }

  if(ErrorFlag() == 0)
  {
    const uint8* const pBuf = GetBuffer(mpe, mpe.regs[2], sectSize, false);
    bool bWritten = false;
    if(pBuf && (sectSize != 0) && (sectSize <= card.size()) && (address <= card.size() - sectSize))
    {
      FILE* file;
      if(fopen_s(&file, nuonEnv.memoryCardFile.c_str(), "r+b") == 0)
      {
        bWritten = (fseek(file, (long)address, SEEK_SET) == 0) && (fwrite(pBuf, 1, sectSize, file) == sectSize);
        bWritten = (fclose(file) == 0) && bWritten;
      }
    }
    if(bWritten)
      memcpy(&card[address], pBuf, sectSize);
    else
      SetError(MEMDEV_ERROR_RETRIES);
  }
  mpe.regs[0] = ErrorFlag();
}

//int _ReadMemDev(bootblock* bb, long flashaddr, char* rambuf, long len)
void ReadMemDev(MPE &mpe)
{
  const uint32 bb = mpe.regs[0];
  const uint32 address = mpe.regs[1];
  const uint32 len = mpe.regs[3];

  if(bb != MEMDEV_RECORD_ADDRESS)
  {
    mpe.regs[0] = -1;
    return;
  }

  if((ErrorFlag() == 0) && ((int32)len > 0))
  {
    uint8* const pBuf = GetBuffer(mpe, mpe.regs[2], len, true);
    if(pBuf && (len <= card.size()) && (address <= card.size() - len))
      memcpy(pBuf, &card[address], len);
    else
      SetError(MEMDEV_ERROR_RETRIES);
  }
  mpe.regs[0] = ErrorFlag();
}
