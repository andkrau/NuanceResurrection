#ifndef NUONMEMORYMANAGER_H
#define NUONMEMORYMANAGER_H

#include "basetypes.h"
#include "MemoryManager.h"

class NuonMemoryManager final
{
public:
  NuonMemoryManager() {}
  ~NuonMemoryManager() {}

  uint32 Alloc(const uint32 requestedBytes, const uint32 requestedAlignment, const uint32 flags);
  void Free(uint32 address);
  void Init();
  void Add(const uint32 address, const uint32 numBytes, const uint32 flags);

private:
  MemoryManager mainBusMemoryManager;
  MemoryManager otherBusMemoryManager;
};

#endif
