#include "basetypes.h"
#include <cstring>
#include "pe_loader.h"
#include "Bios.h"
#include "byteswap.h"
#include "comm.h"
#include "mpe.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "PresentationEngine.h"

extern NuonEnvironment nuonEnv;

namespace {

bool bLoaded = false;

// System RAM the PE image writes outside of its own memory (0x804E0000 up): the PE API jump table
// and the HAL jump table
constexpr uint32 PE_TABLE_START = DVD_JUMPTABLE_START;
constexpr uint32 PE_TABLE_SIZE = 0x2400U;
constexpr uint32 HAL_TABLE_SIZE = HAL_ENTRIES << 3;
uint8 savedPETable[PE_TABLE_SIZE];
uint8 savedHALTable[HAL_TABLE_SIZE];

// MPE3 local memory the PE start-up code replaces (its data, interrupt code and stack)
constexpr uint32 MPE3_IRAM_START = MPE_IRAM_BASE;
constexpr uint32 MPE3_IRAM_SIZE = 0x1000U;
constexpr uint32 MPE3_DTRAM_START = MPE_DTRAM_BASE + 0x800U;
constexpr uint32 MPE3_DTRAM_SIZE = 0x800U;
uint8 savedIRAM[MPE3_IRAM_SIZE];
uint8 savedDTRAM[MPE3_DTRAM_SIZE];

// MPE3 interrupt setup the PE start-up code replaces
struct SavedMPE3
{
  uint32 intvec1, intvec2, intctl, inten1, inten2sel, sp;
} savedMPE3;

uint8* SystemRAM(const uint32 address)
{
  return &nuonEnv.systemBusDRAM[address & SYSTEM_BUS_VALID_MEMORY_MASK];
}

uint8* MPE3Local(const uint32 address)
{
  return (uint8*)nuonEnv.GetPointerToMemory(3, address, false);
}

void InvalidateCode()
{
  for(uint32 i = 0; i < 4; i++)
    nuonEnv.mpe[i].bInvalidateInstructionCaches = true;
}

void Reply(const uint32 target, const uint32 source, const uint32 w0, const uint32 w1)
{
  if(target > 3)
    return;
  MPE& mpe = nuonEnv.mpe[target];
  if(mpe.commctl & COMM_RECV_BUFFER_FULL_BIT)
    return;
  mpe.commrecv[0] = w0;
  mpe.commrecv[1] = w1;
  mpe.commrecv[2] = 0;
  mpe.commrecv[3] = 0;
  mpe.comminfo &= 0xFFU;
  mpe.commctl &= ~(COMM_SOURCE_ID_BITS);
  mpe.commctl |= (COMM_RECV_BUFFER_FULL_BIT | (source << 16));
  mpe.TriggerInterrupt(INT_COMMRECV);
}

} // namespace

bool PE_IsLoaded()
{
  return bLoaded;
}

void PE_Load(MPE &mpe)
{
  (void)mpe;
  const std::string& file = nuonEnv.presentationEngineFile;
  if(bLoaded || file.empty())
    return;

  MPE& mpe3 = nuonEnv.mpe[3];

  memcpy(savedPETable, SystemRAM(PE_TABLE_START), PE_TABLE_SIZE);
  memcpy(savedHALTable, SystemRAM(HAL_JUMPTABLE_START), HAL_TABLE_SIZE);
  memcpy(savedIRAM, MPE3Local(MPE3_IRAM_START), MPE3_IRAM_SIZE);
  memcpy(savedDTRAM, MPE3Local(MPE3_DTRAM_START), MPE3_DTRAM_SIZE);
  savedMPE3 = { mpe3.intvec1, mpe3.intvec2, mpe3.intctl, mpe3.inten1, mpe3.inten2sel, mpe3.sp };

  //The image's placeholder sections for the firmware's own tables (BIOS, HAL) are not loaded;
  //its PE API jump table replaces the stub table
  if(!mpe3.LoadCoffFile(file.c_str(), false))
  {
    memcpy(SystemRAM(PE_TABLE_START), savedPETable, PE_TABLE_SIZE);
    return;
  }

  for(uint32 i = 0; i < HAL_ENTRIES; i++)
    PatchJumptable(HAL_JUMPTABLE_START + (i << 3), ROM_HAL_BASE + (i << 3));

  InvalidateCode();
  bLoaded = true;
}

void PE_Unload()
{
  if(!bLoaded)
    return;

  //The PE runs its own code on MPE0-2: stop it. The program restarts the media MPE
  //(MediaInitMPE) and its own MPEs afterwards.
  for(uint32 i = 0; i < 3; i++)
    nuonEnv.mpe[i].Halt();

  memcpy(SystemRAM(PE_TABLE_START), savedPETable, PE_TABLE_SIZE);
  memcpy(SystemRAM(HAL_JUMPTABLE_START), savedHALTable, HAL_TABLE_SIZE);
  memcpy(MPE3Local(MPE3_IRAM_START), savedIRAM, MPE3_IRAM_SIZE);
  memcpy(MPE3Local(MPE3_DTRAM_START), savedDTRAM, MPE3_DTRAM_SIZE);

  MPE& mpe3 = nuonEnv.mpe[3];
  mpe3.intvec1 = savedMPE3.intvec1;
  mpe3.intvec2 = savedMPE3.intvec2;
  mpe3.intctl = savedMPE3.intctl;
  mpe3.inten1 = savedMPE3.inten1;
  mpe3.inten2sel = savedMPE3.inten2sel;
  mpe3.sp = savedMPE3.sp;

  InvalidateCode();
  bLoaded = false;
}

void PE_CallHal(MPE &mpe, const uint32 address)
{
  (void)address;
  //const uint32 index = (address - ROM_HAL_BASE) >> 3;
  //No HAL service is emulated yet: report success
  mpe.regs[0] = 0;
}

bool PE_CommDevice(const uint32 source, const uint32 target, const uint32 packet[4])
{
  if(!bLoaded)
    return false;

  if(target == 0x45)
  {
    //miscellaneous IO interface: bit 31 clear is a register read, which is answered with
    //the register address in bits 16-31 (read status 0) and the data
    if(!(packet[0] >> 31))
      Reply(source, 0x45, (packet[0] & 0xFFFFU) << 16, 0);
    return true;
  }

  if(target == 0x47)
  {
    //DMA controller: up to four commands; the MCU semaphore commands and every command with
    //bit 31 set are answered with one packet
    static uint8 semaphores[256];
    static uint8 semaphoreRegister;
    for(uint32 i = 0; i < 4; i++)
    {
      const uint32 command = packet[i];
      const uint32 adx = (command >> 16) & 0xFFU;
      const uint8 mask = (uint8)(command & 0xFFU);
      uint32 result;
      switch(command >> 25)
      {
        case 0x78: //mcuTS
          result = semaphores[adx] & mask;
          semaphores[adx] |= mask;
          break;
        case 0x79: //mcuTC
          result = semaphores[adx] & mask;
          semaphores[adx] &= ~mask;
          break;
        case 0x7A: //mcuTSreg
          result = semaphoreRegister & mask;
          semaphoreRegister |= mask;
          break;
        case 0x7B: //mcuTCreg
          result = semaphoreRegister & mask;
          semaphoreRegister &= ~mask;
          break;
        default:
          if(!(command >> 31))
            continue;
          result = 0;
          break;
      }
      Reply(source, 0x47, result, 0);
      break;
    }
    return true;
  }

  return false;
}
