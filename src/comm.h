#ifndef commH
#define commH

#define COMM_RECV_BUFFER_FULL_BIT (1U << 31)
#define COMM_RECV_DISABLE_BIT (1U << 30)
#define COMM_DISABLED_BITS (3U << 30)
#define COMM_SOURCE_ID_BITS (0xFFU << 16)
#define COMM_XMIT_BUFFER_FULL_BIT (1U << 15)
#define COMM_XMIT_FAILED_BIT (1U << 14)
#define COMM_XMIT_RETRY_BIT (1U << 13)
#define COMM_LOCKED_BIT (1U << 12)
#define COMM_TARGET_ID_BITS (0xFFU)

#define COMM_ID_VDG (0x41)
#define COMM_ID_AUDIO (0x43)

#include "basetypes.h"
#ifdef _WIN32
#include <intrin.h>
#endif

void DoCommBusController(void);

// Hands a packet from a device or the BIOS emulation to MPE target, as the comm bus would.
// Fails (returns false) if any of blockingBits is set in the target's commctl
bool CommDeliver(const uint32 target, const uint32 sourceId, const uint32 words[4], const uint32 info, const uint32 blockingBits);

// The bus and every packet delivery are serialised by one lock; the MPEs' own changes of
// commctl/comminfo and the bus's changes are single atomic updates, so neither loses the other's
inline uint32 CommAtomicUpdate(uint32* const p, const uint32 clearBits, const uint32 setBits)
{
#ifdef _WIN32
  long old = *(volatile long*)p;
  for(;;)
  {
    const long seen = _InterlockedCompareExchange((volatile long*)p, (long)(((uint32)old & ~clearBits) | setBits), old);
    if(seen == old)
      return (uint32)old;
    old = seen;
  }
#else
  uint32 old = __atomic_load_n(p, __ATOMIC_RELAXED);
  while(!__atomic_compare_exchange_n(p, &old, (old & ~clearBits) | setBits, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
    ;
  return old;
#endif
}

inline void CommAtomicAdd(uint32* const p, const int32 delta)
{
#ifdef _WIN32
  _InterlockedExchangeAdd((volatile long*)p, (long)delta);
#else
  __atomic_fetch_add(p, (uint32)delta, __ATOMIC_SEQ_CST);
#endif
}

// the owner takes a posted comm packet into its receive buffer (start of its block)
class MPE;
void CommTakePosted(MPE& mpe);

void CommBusLock();
void CommBusUnlock();

#endif
