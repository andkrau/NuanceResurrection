#include "basetypes.h"
#include <cstdio>
#include "byteswap.h"
#include "mpe.h"
#include "comm.h"
#include "mpeg_hw.h"
#include "NuonEnvironment.h"
#include "pe_loader.h"

extern NuonEnvironment nuonEnv;
extern uint32 vdgCLUT[];

#ifdef LOG_COMM
FILE *commLogFile;
#endif

static long commBusLock = 0;

void CommBusLock()
{
  while(_InterlockedCompareExchange(&commBusLock, 1, 0) != 0)
    while(*(volatile long*)&commBusLock)
      ;
}

void CommBusUnlock()
{
  _InterlockedExchange(&commBusLock, 0);
}

// Writes a packet into the receive buffer of an MPE (bus lock held). The data is in place before
// the buffer full bit is set, and the receiving MPE's code only clears that bit
static void DeliverLocked(MPE& dst, const uint32 sourceId, const uint32 words[4], const uint32 info)
{
  dst.commrecv[0] = words[0];
  dst.commrecv[1] = words[1];
  dst.commrecv[2] = words[2];
  dst.commrecv[3] = words[3];
  CommAtomicUpdate(&dst.comminfo, ~0xFFU, info << 16);
  CommAtomicUpdate(&dst.commctl, COMM_SOURCE_ID_BITS, COMM_RECV_BUFFER_FULL_BIT | (sourceId << 16));
}

// any of bits set in the receive side of commctl (a posted packet counts as a full buffer)
static inline bool RecvBlocked(const MPE& dst, const uint32 bits)
{
  return (dst.commctl & bits) || ((bits & COMM_RECV_BUFFER_FULL_BIT) && dst.postedCommFull);
}

// Delivers a packet (bus lock held): with threads, to another thread's MPE it is posted for its next
// block (returns true: the interrupt comes with it), otherwise written at once
static bool DeliverOrPostLocked(MPE& dst, const uint32 sourceId, const uint32 words[4], const uint32 info)
{
  if(mpeThreaded && (mpeRunningHere != (int)dst.mpeIndex))
  {
    dst.postedCommWords[0] = words[0];
    dst.postedCommWords[1] = words[1];
    dst.postedCommWords[2] = words[2];
    dst.postedCommWords[3] = words[3];
    dst.postedCommInfo = info;
    dst.postedCommSource = sourceId;
    dst.postedCommFull = 1;
    _InterlockedOr(&dst.postedWork, POSTED_COMM_PACKET);
    return true;
  }
  DeliverLocked(dst, sourceId, words, info);
  return false;
}

void CommTakePosted(MPE& mpe)
{
  CommBusLock();
  if(!mpe.postedCommFull)
  {
    CommBusUnlock();
    return;
  }
  DeliverLocked(mpe, mpe.postedCommSource, mpe.postedCommWords, mpe.postedCommInfo);
  mpe.postedCommFull = 0;
  CommBusUnlock();
  mpe.RaiseInterrupt(INT_COMMRECV);
}

bool CommDeliver(const uint32 target, const uint32 sourceId, const uint32 words[4], const uint32 info, const uint32 blockingBits)
{
  if(target > 3)
    return false;
  MPE& dst = nuonEnv.mpe[target];
  CommBusLock();
  if(RecvBlocked(dst, blockingBits))
  {
    CommBusUnlock();
    return false;
  }
  const bool bPosted = DeliverOrPostLocked(dst, sourceId, words, info);
  CommBusUnlock();
  if(!bPosted)
    dst.TriggerInterrupt(INT_COMMRECV);
  return true;
}

void DoCommBusController(void)
{
  static uint32 currentTransmitID = 0;

  // one bus: if it is already being run (from another thread), that run serves the requests
  if(_InterlockedCompareExchange(&commBusLock, 1, 0) != 0)
    return;

  bool bLocked = false;
  bool bPending = false;

  if(!(nuonEnv.mpe[currentTransmitID].commctl & COMM_LOCKED_BIT))
  {
    for(uint32 i = 0; i < 4; i++)
    {
      const uint32 idx = (currentTransmitID + i) & 0x03U;
      if(nuonEnv.mpe[idx].commctl & COMM_XMIT_BUFFER_FULL_BIT)
      {
        currentTransmitID = idx;
        bPending = true;
        break;
      }
    }
  }
  else
  {
    bLocked = true;
    bPending = (nuonEnv.mpe[currentTransmitID].commctl & COMM_XMIT_BUFFER_FULL_BIT);
  }

  if(!bPending)
  {
    CommBusUnlock();
    return;
  }

  const uint32 sourceId = currentTransmitID;
  MPE& src = nuonEnv.mpe[sourceId];
  const uint32 target = src.commctl & COMM_TARGET_ID_BITS;

  if(!bLocked)
  {
    currentTransmitID = ((currentTransmitID + 1) & 0x03U);
  }

  if(target < 4) // target is a MPE?
  {
    MPE& dst = nuonEnv.mpe[target];
    if((mpeQuantum > 1) && (dst.mpectl & MPECTRL_MPEGO) && (dst.packetClock < src.commxmitClock))
    {
      //the receiver has not yet reached the time the packet was sent: try again later
    }
    else if(!RecvBlocked(dst, COMM_DISABLED_BITS | COMM_RECV_BUFFER_FULL_BIT))
    {
      const bool bPosted = DeliverOrPostLocked(dst, sourceId, src.commxmit, src.comminfo);
      CommAtomicUpdate(&src.commctl, COMM_XMIT_BUFFER_FULL_BIT, 0);
      CommAtomicAdd(&nuonEnv.pendingCommRequests, -1);
      CommBusUnlock();

      src.TriggerInterrupt(INT_COMMXMIT);
      if(!bPosted)
        dst.TriggerInterrupt(INT_COMMRECV);

#ifdef LOG_COMM
      fprintf(commLogFile,"Comm packet sent: MPE%ld->MPE%ld, packet contents = {$%lx,$%lx,$%lx,$%lx, comminfo = $%lx\n",
        sourceId,
        target,
        src.commxmit[0],
        src.commxmit[1],
        src.commxmit[2],
        src.commxmit[3],
        src.comminfo);
      fflush(commLogFile);
#endif
      return;
    }
    else
    {
      //xmit failed
      if(src.commctl & COMM_XMIT_RETRY_BIT)
      {
#ifdef LOG_COMM
        fprintf(commLogFile,"Comm packet failed: MPE%ld->MPE%ld, will retry\n",sourceId,target);
#endif
      }
      else
      {
        //No Retry: set Transmit Failed bit, clear Transmit Buffer full bit
        CommAtomicUpdate(&src.commctl, COMM_XMIT_BUFFER_FULL_BIT, COMM_XMIT_FAILED_BIT);
        CommAtomicAdd(&nuonEnv.pendingCommRequests, -1);

#ifdef LOG_COMM
        fprintf(commLogFile,"Comm packet failed: MPE%ld->MPE%ld, no retry\n",sourceId,target);
#endif
      }
    }
    CommBusUnlock();
    return;
  }

  //Reserved MPE ID or hardware target (eg audio)

  //Pretend the device received the packet. The device emulation runs outside the bus lock, as it
  //may deliver an answer
  const uint32 packet[4] = {src.commxmit[0], src.commxmit[1], src.commxmit[2], src.commxmit[3]};
  CommAtomicUpdate(&src.commctl, COMM_XMIT_BUFFER_FULL_BIT, 0);
  CommAtomicAdd(&nuonEnv.pendingCommRequests, -1);
  CommBusUnlock();
  src.TriggerInterrupt(INT_COMMXMIT);

  {
    if (target < 64) // target is a MPE? (on future HW)
    {
        // Ballistic triggers this case on the title screen
#ifdef LOG_COMM
        fprintf(commLogFile,"Comm invalid MPE target: MPE%ld->MPE%ld\n",sourceId,target);
#endif
    }
    else if(PE_CommDevice(sourceId, target, packet))
    {
      //answered by the presentation engine support
    }
    else if(target == COMM_ID_AUDIO)
    {
      //audio target
      uint32 cmdValue = packet[0];
      switch(cmdValue >> 31)
      {
        case 0:
          break;
        case 1:
          cmdValue &= 0x7FFFFFFF;
          if(cmdValue == 0x2C)
          {
            //write channel mode register: update NuonEnviroment variable only for now
            //!! TODO modify SetChannelMode to recreate the sound buffer only if the new
            //channel mode buffer size differs from the previous value.
            assert((packet[1] & ~(ENABLE_WRAP_INT | ENABLE_HALF_INT)) == (nuonEnv.nuonAudioChannelMode & ~(ENABLE_WRAP_INT | ENABLE_HALF_INT))); // for now we only support a change in these two flags
            nuonEnv.nuonAudioChannelMode = packet[1];
          }
          break;
      }
    }
    else if(target == COMM_ID_BDU)
    {
      MpegHW_CommBDU(sourceId, packet);
    }
    else if(target == COMM_ID_VDG)
    {
      //vdg target
      uint32 cmdValue = packet[0];
      switch(cmdValue >> 31)
      {
        case 0:
          break;
        case 1:
          cmdValue &= 0x7FFFFFFF;
          if((cmdValue >= 0x200) && (cmdValue < 0x300))
          {
            //write VDG clut entry
            vdgCLUT[cmdValue - 0x200] = SwapBytes(packet[1]);
          }
          break;
      }
    }
  }
}
