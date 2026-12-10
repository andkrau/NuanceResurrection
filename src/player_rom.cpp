#include "basetypes.h"
#include "player_rom.h"
#include "Bios.h"
#include "iso9660.h"
#include "mpe.h"
#include "hal_n501.h"
#include "pe_loader.h"
#include "video.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"

extern NuonEnvironment nuonEnv;
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
std::string romPath;
std::string discImage;
std::vector<uint8> rom;
bool bPlayerRunning;

constexpr char NUONROM_MAGIC[] = "NUONROM-DISK";
// Directory: a 32 byte header, then up to 7 entries of 32 bytes: name (16), offset from the
// directory (4), size (4), flags (4), unused (4)
constexpr uint32 DIRECTORY_ENTRY_SIZE = 0x20;
constexpr uint32 DIRECTORY_SIZE = 0x100;

uint32 ReadBE32(const uint8* const p)
{
  return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) | ((uint32)p[2] << 8) | p[3];
}

bool IsImage(const uint8* const data, const size_t size)
{
  return (size == PLAYER_ROM_SIZE) && (memcmp(data + PLAYER_ROM_DIRECTORY, NUONROM_MAGIC, sizeof(NUONROM_MAGIC) - 1) == 0);
}
} // namespace

bool PlayerROM_IsImage(const char* path)
{
  FILE* f = fopen(path, "rb");
  if(!f)
    return false;
  uint8 magic[sizeof(NUONROM_MAGIC) - 1];
  bool bImage = (fseek(f, 0, SEEK_END) == 0) && (ftell(f) == (long)PLAYER_ROM_SIZE) &&
                (fseek(f, PLAYER_ROM_DIRECTORY, SEEK_SET) == 0) && (fread(magic, 1, sizeof(magic), f) == sizeof(magic)) &&
                (memcmp(magic, NUONROM_MAGIC, sizeof(magic)) == 0);
  fclose(f);
  return bImage;
}

bool PlayerROM_Load(const std::string& path)
{
  if(path.empty())
    return false;
  if(path == romPath && !rom.empty())
    return true;

  std::vector<uint8> data(PLAYER_ROM_SIZE);
  FILE* f = fopen(path.c_str(), "rb");
  if(!f)
    return false;
  const size_t got = fread(data.data(), 1, data.size(), f);
  const bool bMore = (fgetc(f) != EOF);
  fclose(f);
  if(bMore || !IsImage(data.data(), got))
    return false;

  rom.swap(data);
  romPath = path;
  return true;
}

bool PlayerROM_IsLoaded()
{
  return !rom.empty();
}

const uint8* PlayerROM_File(const char* name, uint32& size)
{
  if(rom.empty())
    return nullptr;
  const uint8* const dir = &rom[PLAYER_ROM_DIRECTORY];
  for(uint32 entry = DIRECTORY_ENTRY_SIZE; entry < DIRECTORY_SIZE; entry += DIRECTORY_ENTRY_SIZE)
  {
    const uint8* const e = dir + entry;
    if(e[0] == 0)
      break;
    if(strncmp((const char*)e, name, 16) != 0)
      continue;
    const uint32 offset = ReadBE32(e + 16);
    const uint32 length = ReadBE32(e + 20);
    if(offset > PLAYER_ROM_SIZE - PLAYER_ROM_DIRECTORY || length > PLAYER_ROM_SIZE - PLAYER_ROM_DIRECTORY - offset)
      return nullptr;
    size = length;
    return dir + offset;
  }
  return nullptr;
}

uint32 PlayerROM_Address(const uint8* p)
{
  return ROM_BIOS_BASE + (uint32)(p - rom.data());
}

bool PlayerROM_Boot(MPE& mpe, const char* path)
{
  if(!PlayerROM_Load(path))
    return false;
  uint32 size;
  const uint8* const target = PlayerROM_File("target", size);
  if(!target)
    return false;
  const uint32 entryPoint = mpe.LoadCoffBuffer(target, size);
  if(!entryPoint)
    return false;
  mpe.pcexec = entryPoint;
  nuonEnv.flashEEPROM.ShowImage(rom.data());

  //the BIOS sets up the default display before it starts a program: VidConfig(NULL, NULL, NULL)
  uint32 regs[4];
  memcpy(regs, mpe.regs, sizeof(regs));
  memset(mpe.regs, 0, sizeof(regs));
  VidConfig(mpe);
  memcpy(mpe.regs, regs, sizeof(regs));
  bPlayerRunning = true;
  HAL_Reset();
  if(!discImage.empty())
    PE_SetDiscImage(discImage);
  return true;
}

bool PlayerROM_ReadDiscFile(const char* path, std::vector<uint8>& data)
{
  ISO9660Reader reader;
  uint32_t lba, size;
  if(discImage.empty() || !reader.open(discImage.c_str()) || !reader.findFile(path, lba, size))
    return false;
  data.resize(size);
  return reader.readFileStart(path, data.data(), size) == size;
}

//LoadGame(path): the player application starts the program of a NUON disc, "/udf/NUON/nuon.run"
//for an enhanced movie. The file is signed: a Bles header, then the COFF file at the offset in
//header bytes $52-$53. The program starts as it would at boot, except that the player's firmware
//stays: LoadPE gives it the ROM's PE, which mounts the same disc.
void PlayerROM_LoadGame(MPE& mpe)
{
  constexpr uint32 BLES_HEADER = 0x54;
  const char* const path = (const char*)nuonEnv.GetPointerToMemory(mpe.mpeIndex, mpe.regs[0]);
  std::vector<uint8> file;
  if(!bPlayerRunning || !path || strncmp(path, "/udf/", 5) != 0 || !PlayerROM_ReadDiscFile(path + 5, file) ||
     file.size() < BLES_HEADER || memcmp(file.data(), "Bles", 4) != 0)
  {
    mpe.regs[0] = (uint32)-1;
    return;
  }
  const uint32 offset = ((uint32)file[0x52] << 8) | file[0x53];
  if(offset >= file.size())
  {
    mpe.regs[0] = (uint32)-1;
    return;
  }

  PE_Unload();
  for(uint32 i = 0; i < 4; i++)
    nuonEnv.mpe[i].Reset();
  nuonEnv.pendingCommRequests = 0;
  MPE& mpe3 = nuonEnv.mpe[3];
  InitBios(mpe3);
  const uint32 entryPoint = mpe3.LoadCoffBuffer(file.data() + offset, (uint32)(file.size() - offset));
  if(!entryPoint)
    return;

  //the BIOS call returns to rz: there the program starts
  mpe3.pcexec = entryPoint;
  mpe3.rz = entryPoint;
  uint32 regs[4];
  memcpy(regs, mpe3.regs, sizeof(regs));
  memset(mpe3.regs, 0, sizeof(regs));
  VidConfig(mpe3);
  memcpy(mpe3.regs, regs, sizeof(regs));
  PE_SetDiscImage(discImage);
  mpe3.Go();
}

bool PlayerROM_IsPlayerRunning()
{
  return bPlayerRunning;
}

void PlayerROM_SetDisc(const std::string& image)
{
  discImage = image;
}

const std::string& PlayerROM_Disc()
{
  return discImage;
}

void PlayerROM_Reset()
{
  bPlayerRunning = false;
  nuonEnv.flashEEPROM.EndImage();
}
