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
#include "timer.h"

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

// System timers as programmed by the PE over the miscellaneous IO interface. The timers count
// the 54 MHz system clock divided by (timerPre + 1).
constexpr uint64 SYSTEM_CLOCKS_PER_USEC = 54;
uint32 timerPre;
int32 savedTimerRate[2];
uint64 timer0Clocks;   // system clocks per timer 0 interrupt
uint64 timer0Start;    // host time (usec) at which timer 0 was started
uint64 timer0Due;      // interrupts due by the last host time check
uint64 timer0Raised;   // interrupts raised since timer 0 was started
uint32 timer0Calls;

// HAL table the PE hands over with HAL $6148; its third word points to the PE's clock
uint32 halTable;

uint8* SystemRAM(const uint32 address)
{
  return &nuonEnv.systemBusDRAM[address & SYSTEM_BUS_VALID_MEMORY_MASK];
}

uint8* MPE3Local(const uint32 address)
{
  return (uint8*)nuonEnv.GetPointerToMemory(3, address, false);
}

uint32 Read32(const uint32 address)
{
  //system bus, other bus or MPE3 local memory
  return SwapBytes(*(const uint32*)nuonEnv.GetPointerToMemory(3, address & ~3U, false));
}

void SetTimer(const uint32 which, const uint32 count)
{
  const uint64 clocks = (uint64)(timerPre + 1) * (uint64)((count & 0xFFFFFU) + 1);
  if(which == 0)
  {
    if(count & 0xFFFFFU)
    {
      timer0Clocks = clocks;
      timer0Start = useconds_since_start();
      timer0Due = 0;
      timer0Raised = 0;
      nuonEnv.timer_rate[0] = 0;
      nuonEnv.bPETimer0 = true;
    }
    else
      nuonEnv.bPETimer0 = false;
  }
  else if(which == 1)
  {
    //timer 1 runs from the main loop, in whole microseconds
    nuonEnv.timer_rate[1] = (count & 0xFFFFFU) ? (int32)((clocks + SYSTEM_CLOCKS_PER_USEC - 1) / SYSTEM_CLOCKS_PER_USEC) : 0;
  }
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
  savedTimerRate[0] = nuonEnv.timer_rate[0];
  savedTimerRate[1] = nuonEnv.timer_rate[1];
  timerPre = 0;
  halTable = 0;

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

  nuonEnv.bPETimer0 = false;
  nuonEnv.timer_rate[0] = savedTimerRate[0];
  nuonEnv.timer_rate[1] = savedTimerRate[1];

  InvalidateCode();
  bLoaded = false;
}

void PE_Timer0Pump()
{
  //refresh the due count from host time every 64 calls
  if((++timer0Calls & 63U) == 0)
    timer0Due = ((useconds_since_start() - timer0Start) * SYSTEM_CLOCKS_PER_USEC) / timer0Clocks;

  if(timer0Raised < timer0Due)
  {
    //more than a second behind (host stalled): drop the backlog
    if((timer0Due - timer0Raised) * timer0Clocks > SYSTEM_CLOCKS_PER_USEC * 1000000)
      timer0Raised = timer0Due - 1;

    if(!(nuonEnv.mpe[3].intsrc & INT_SYSTIMER0))
    {
      timer0Raised++;
      for(uint32 i = 0; i < 4; i++)
        nuonEnv.mpe[i].TriggerInterrupt(INT_SYSTIMER0);
    }
  }
}

void PE_CallHal(MPE &mpe, const uint32 address)
{
  const uint32 offset = (address - ROM_HAL_BASE);
  switch(offset)
  {
    case 0x118:
      //current time: the clock the HAL table points to
      mpe.regs[0] = halTable ? Read32(Read32(halTable + 8)) : 0;
      return;
    case 0x148:
      //HAL table from the PE
      halTable = mpe.regs[0];
      mpe.regs[0] = 0;
      return;
    case 0x378:
      //drive status: 0 is disc loaded and ready
      mpe.regs[0] = 0;
      return;
    default:
      //report success
      mpe.regs[0] = 0;
      return;
  }
}

bool PE_CommDevice(const uint32 source, const uint32 target, const uint32 packet[4])
{
  if(!bLoaded)
    return false;

  if(target == 0x45)
  {
    //miscellaneous IO interface: bit 31 clear is a register read, which is answered with
    //the register address in bits 16-31 (read status 0) and the data
    const uint32 reg = packet[0] & 0xFFFFU;
    if(!(packet[0] >> 31))
      Reply(source, 0x45, reg << 16, 0);
    else if(reg == 0)
      timerPre = packet[1] & 0xFFU;
    else if(reg <= 2)
      SetTimer(reg - 1, packet[1]);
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
