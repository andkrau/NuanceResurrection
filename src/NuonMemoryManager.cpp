#include "basetypes.h"
#ifdef ENABLE_EMULATION_MESSAGEBOXES
 #define WIN32_LEAN_AND_MEAN
 #include <windows.h>
#endif
#include "Bios.h"
#include "NuonMemoryMap.h"
#include "NuonMemoryManager.h"
#include "MemoryManager.h"

uint32 NuonMemoryManager::Alloc(const uint32 requestedBytes, const uint32 requestedAlignment, const uint32 flags)
{
  uint32 address = 0;

  //As the VM Labs BIOS: system RAM first, then main bus DRAM
  if(flags & kMemSysRam)
  {
    address = otherBusMemoryManager.Allocate(requestedBytes,requestedAlignment);
#ifdef ENABLE_EMULATION_MESSAGEBOXES
    if((address != 0) && ((address < SYSTEM_BUS_BASE) || (address >= BIOS_FUNCTIONS_BASE)))
    {
      char msg[128];
      sprintf_s(msg,sizeof(msg),"Illegal Other Bus memory address allocation: %8.8lX",address);
      MessageBox(NULL,"MemAlloc Error",msg,MB_OK);
    }
#endif
  }

  if((address == 0) && (flags & kMemSDRAM))
  {
    address = mainBusMemoryManager.Allocate(requestedBytes,requestedAlignment);
#ifdef ENABLE_EMULATION_MESSAGEBOXES
    if((address != 0) && ((address < MAIN_BUS_BASE) || (address >= MAIN_BUS_BASE + MAIN_BUS_SIZE)))
    {
      char msg[128];
      sprintf_s(msg,sizeof(msg),"Illegal Main Bus memory address allocation: %8.8lX",address);
      MessageBox(NULL,"MemAlloc Error",msg,MB_OK);
    }
#endif
  }

  return address;
}

void NuonMemoryManager::Free(uint32 address)
{
  if((address >= MAIN_BUS_BASE) && (address < (MAIN_BUS_BASE + MAIN_BUS_SIZE)))
  {
    mainBusMemoryManager.Free(address);
  }
  else if((address >= SYSTEM_BUS_BASE) && (address < (SYSTEM_BUS_BASE + SYSTEM_BUS_SIZE)))
  {
    otherBusMemoryManager.Free(address);
  }
}

void NuonMemoryManager::Init()
{
  otherBusMemoryManager.Reset();
  mainBusMemoryManager.Reset();

  //The VM Labs BIOS gives programs the main bus DRAM only. System RAM is the
  //program's (its code and data, the C library's heap up to $80750000, the
  //stack); it joins the pool only when the program calls MemAdd.
  mainBusMemoryManager.Add(MAIN_BUS_BASE, MAIN_BUS_BASE + MAIN_BUS_SIZE - 1);
}

void NuonMemoryManager::Add(const uint32 address, const uint32 numBytes, const uint32 flags)
{
  //As the VM Labs BIOS: a block goes to the pool its flags name, if it lies in
  //that memory (kernel memory is not managed here)
  if(numBytes == 0)
    return;
  if((flags == kMemSDRAM) && (address >= MAIN_BUS_BASE) && (address < (MAIN_BUS_BASE + MAIN_BUS_SIZE)))
  {
    mainBusMemoryManager.Add(address, address + numBytes - 1);
  }
  else if((flags == kMemSysRam) && (address >= SYSTEM_BUS_BASE) && (address < (SYSTEM_BUS_BASE + SYSTEM_BUS_SIZE)))
  {
    otherBusMemoryManager.Add(address, address + numBytes - 1);
  }
}
