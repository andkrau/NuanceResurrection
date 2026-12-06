#ifndef MPE_H
#define MPE_H

#define COMPILE_THRESHOLD 50U

#if defined(_WIN64) || (defined(__x86_64__) && !defined(_WIN32))
  #ifdef USE_ASMJIT
    #define COMPILE_TYPE SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_NATIVE_CODE_BLOCK
    #define ALLOW_NATIVE_CODE_EMIT true
  #else
    #define COMPILE_TYPE SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_IL_BLOCK
    #define ALLOW_NATIVE_CODE_EMIT false
  #endif
#elif defined(__aarch64__) || defined(_M_ARM64) || defined(__arm__)
  // No native code emitter exists for ARM yet, so always run the IL interpreter.
  #define COMPILE_TYPE SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_IL_BLOCK
  #define ALLOW_NATIVE_CODE_EMIT false
#else
  // 32-bit x86: legacy raw-byte native emitter
  //#define COMPILE_TYPE SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_IL_BLOCK
  #define COMPILE_TYPE SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_NATIVE_CODE_BLOCK
  #define ALLOW_NATIVE_CODE_EMIT true
#endif

#define COMPILE_SINGLE_PACKET false

//#define LOG_COMM
//#define LOG_PROGRAM_FLOW
//#define LOG_ADDRESS_ONLY
//#define LOG_BIOS_CALLS

#include "basetypes.h"
#ifdef _WIN32
#include <intrin.h>
#endif
#include "InstructionCache.h"
#include "NativeCodeCache.h"
#include "NuonMemoryMap.h"
#include "OverlayManager.h"
#include "Syscall.h"
#include "SuperBlock.h"

struct EmitterVariables;

// index of the MPE whose code is running on this thread (set at the start of each block, -1
// before any MPE has run on it)
extern thread_local int mpeRunningHere;

// Threads (mpeThreaded): each MPE runs on its own host thread, at most mpeQuantum packets ahead of
// the slowest running MPE; the main thread serves the comm bus, timers and the presentation engine.
// What may not run beside the MPEs (BIOS and PE calls, writes to another MPE's control registers,
// the UI) stops the world: every other thread parks at its next block boundary, or wherever it
// waits, until WorldResume. Calls nest on the same thread
extern volatile long mpeThreaded;
extern volatile long worldStopRequest;
void WorldStop();
void WorldResume();
void WorldPark();
inline void WorldPoll()
{
  if(worldStopRequest)
    WorldPark();
}
// the world is stopped by the main thread until the MPE threads are started
void WorldInitThreads(const long participants);
// The main thread, while it holds the world (once, not nested), lets the MPEs run while it does
// something that touches no emulator state (presenting a frame); WorldTakeBack stops them again
bool WorldLend();
void WorldTakeBack(const bool bLent);
// Each MPE thread publishes its packet clock and whether it runs, once per few blocks, in a cache
// line of its own (the MPE's own fields change every block: other threads reading them would
// cost the owner a cache miss per block)
struct alignas(64) PublishedMPEState
{
  volatile uint64 clock;
  volatile long bRunning; // 1: its thread runs it, 2: started from outside, its thread not there yet
};
extern PublishedMPEState mpePublished[4];
// packets all running MPEs other than self have reached, as published (~0 if none runs)
uint64 MinRunningPacketClockExcept(const int self);

// Threads: speed limit. The MPE threads run no faster than mpeThrottleRate packets per host
// microsecond (the MPE clock in MHz; 0 = as fast as the host allows): an MPE waits while its
// packet clock is past mpeThrottleRate * host usec + mpeThrottleOffset. ThrottleUpdate (main
// thread) lowers the offset so the slowest running MPE never has more than 2 ms in hand, so MPEs
// that waited or a host stall don't make them run ahead afterwards.
extern uint32 mpeThrottleRate;
extern volatile int64 mpeThrottleOffset;
void ThrottleUpdate();
bool ThrottleAhead(const uint64 clock);
// an MPE waiting in SyncBeforeRemoteWrite does not hold back the others
extern volatile long mpeSyncWaiting[4];
void CpuRelax();

// Packets each MPE may run ahead of the others (1: all MPEs run one block in turn). Above 1, the
// rules that keep MPEs which run apart in step apply: see StartedFromOutside, SyncBeforeRemoteWrite
// and the comm bus (a packet reaches a running MPE only once its packetClock has reached the
// sender's at the time of sending)
extern uint32 mpeQuantum;

// Before code outside MPE target writes into its local memory: a running target first runs on until
// it halts (at most mpeQuantum packets), as it would have on hardware before the writer got there
void SyncBeforeRemoteWrite(const uint32 target);

// postedWork bits
#define POSTED_INVALIDATE_REGION (1L << 0)
#define POSTED_INVALIDATE_CACHES (1L << 1)
#define POSTED_COMM_PACKET (1L << 2)

#define INDEX_REG 35

#define REG_X (0)
#define REG_Y (1)
#define REG_U (2)
#define REG_V (3)

#define COUNTER_REG 33
#define RZ_REG 39
#define ACS_REG 46
#define SVS_REG 47
#define XYC_REG 42
#define UVC_REG 43
#define XYR_REG 44
#define UVR_REG 45

#define DECOMPRESS_OPTIONS_INHIBIT_ECU (0x00000004U)
#define DECOMPRESS_OPTIONS_SCHEDULE_MEM_FIRST (0x00000002U)
#define DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST (0x00000001U)
#define MPECTRL_MPEGOCLR (1U << 0)
#define MPECTRL_MPEGO (1U << 1)
#define MPECTRL_MPESINGLESTEPCLR (1U << 2)
#define MPECTRL_MPESINGLESTEP (1U << 3)
#define MPECTRL_MPEDARDBRKENCLR (1U << 4)
#define MPECTRL_MPEDARDBRKEN (1U << 5)
#define MPECTRL_MPEDAWRBRKENCLR (1U << 6)
#define MPECTRL_MPEDAWRBRKEN (1U << 7)
#define MPECTRL_MPEIS2XCLR (1U << 8)
#define MPECTRL_MPEDIS2X (1U << 9)
#define MPECTRL_MPEINTTOHOSTCLR (1U << 10)
#define MPECTRL_MPEINTTOHOST (1U << 11)
#define MPECTRL_MPERESET (1U << 13)
#define MPECTRL_MPEWASRESETCLR (1U << 14)
#define MPECTRL_MPEWASRESET (1U << 15)
#define MPECTRL_MPECYCLETYPEWREN (1U << 23)
#define MPECTRL_MPECYCLETYPE (0xFU << 24)

#define INT_EXCEPTION (1U)
#define INT_SOFTWARE (1U << 1)
#define INT_COMMRECV (1U << 4)
#define INT_COMMXMIT (1U << 5)
#define INT_MDMADONE (1U << 6)
#define INT_MDMAREADY (1U << 7)
#define INT_ODMADONE (1U << 8)
#define INT_ODMAREADY (1U << 9)
#define INT_VDMADONE (1U << 12)
#define INT_VDMAREADY (1U << 13)
#define INT_SYSTIMER2 (1U << 16)
#define INT_MDMAOTF (1U << 17)
#define INT_MDMADUMP (1U << 18)
#define INT_MDMAFINISH (1U << 19)
#define INT_IICPERIPH (1U << 20)
#define INT_BDUERROR (1U << 21)
#define INT_BDUMBDONE (1U << 22)
#define INT_MCUDCTDONE (1U << 23)
#define INT_MCUMBDONE (1U << 24)
#define INT_DEBUG (1U << 25)
#define INT_HOST (1U << 26)
#define INT_AUDIO (1U << 27)
#define INT_GPIO (1U << 28)
#define INT_SYSTIMER0 (1U << 29)
#define INT_SYSTIMER1 (1U << 30)
#define INT_VIDTIMER (1U << 31)

#define CC_NUM_FLAGS (11)

#define SLOT_COPROCESSOR1 (10)
#define SLOT_COPROCESSOR0 (9)
#define SLOT_MODMI (8)
#define SLOT_MODGE (7)
#define SLOT_COUNTER1_ZERO (6)
#define SLOT_COUNTER0_ZERO (5)
#define SLOT_MUL_OVERFLOW (4)
#define SLOT_ALU_NEGATIVE (3)
#define SLOT_ALU_OVERFLOW (2)
#define SLOT_ALU_CARRY (1)
#define SLOT_ALU_ZERO (0)

#define CC_COPROCESSOR1 (0x400U)
#define CC_COPROCESSOR0 (0x200U)
#define CC_MODMI (0x100U)
#define CC_MODGE (0x80U)
#define CC_COUNTER1_ZERO (0x40U)
#define CC_COUNTER0_ZERO (0x20U)
#define CC_MUL_OVERFLOW (0x10U)
#define CC_ALU_NEGATIVE (0x08U)
#define CC_ALU_OVERFLOW (0x04U)
#define CC_ALU_CARRY (0x02U)
#define CC_ALU_ZERO (0x01U)
#define CC_ALLFLAGS (0x7FFU)

/*
The following sequence describes the condition variable sequence
utilized by 32/64 bit ECU instructions and TestConditionCode.  The
decode handler for 16/48 bit ECU instructions will convert to
this sequence
*/

#define ECU_CONDITION_NE (0x00U)
#define ECU_CONDITION_C0EQ (0x01U)
#define ECU_CONDITION_C1EQ (0x02U)
#define ECU_CONDITION_CC (0x03U)
#define ECU_CONDITION_EQ (0x04U)
#define ECU_CONDITION_CS (0x05U)
#define ECU_CONDITION_VC (0x06U)
#define ECU_CONDITION_VS (0x07U)
#define ECU_CONDITION_LT (0x08U)
#define ECU_CONDITION_MVC (0x09U)
#define ECU_CONDITION_MVS (0x0AU)
#define ECU_CONDITION_HI (0x0BU)
#define ECU_CONDITION_LE (0x0CU)
#define ECU_CONDITION_LS (0x0DU)
#define ECU_CONDITION_PL (0x0EU)
#define ECU_CONDITION_MI (0x0FU)
#define ECU_CONDITION_GT (0x10U)
#define ECU_CONDITION_T (0x11U)
#define ECU_CONDITION_MODMI (0x12U)
#define ECU_CONDITION_MODPL (0x13U)
#define ECU_CONDITION_GE (0x14U)
#define ECU_CONDITION_MODGE (0x15U)
#define ECU_CONDITION_MODLT (0x16U)
#define ECU_CONDITION_C0NE (0x18U)
#define ECU_CONDITION_CF0LO (0x1BU)
#define ECU_CONDITION_C1NE (0x1CU)
#define ECU_CONDITION_CF0HI (0x1DU)
#define ECU_CONDITION_CF1LO (0x1EU)
#define ECU_CONDITION_CF1HI (0x1FU)

/*

The following sequence is for conditions encoded
in the 16/48 bit ECU instructions.  The decode handler
will convert these values to the sequence used by 32/64
bit ECU instructions and TestConditionCode.

#define ECU_CONDITION_NE (0U)
#define ECU_CONDITION_EQ (1U)
#define ECU_CONDITION_LT (2U)
#define ECU_CONDITION_LE (3U)
#define ECU_CONDITION_GT (4U)
#define ECU_CONDITION_GE (5U)
#define ECU_CONDITION_C0NE (6U)
#define ECU_CONDITION_C1NE (7U)
#define ECU_CONDITION_C0EQ (8U)
#define ECU_CONDITION_CS (9U)
#define ECU_CONDITION_MVC (10U)
#define ECU_CONDITION_LS (11U)
#define ECU_CONDITION_T (12U)
#define ECU_CONDITION_MODGE (13U)
#define ECU_CONDITION_CF0HI (15U)
#define ECU_CONDITION_C1EQ (16U)
#define ECU_CONDITION_VC (17U)
#define ECU_CONDITION_MVS (18U)
#define ECU_CONDITION_PL (19U)
#define ECU_CONDITION_MODMI (20U)
#define ECU_CONDITION_MODLT (21U)
#define ECU_CONDITION_CF1LO (23U)
#define ECU_CONDITION_CC (24U)
#define ECU_CONDITION_VS (25U)
#define ECU_CONDITION_HI (26U)
#define ECU_CONDITION_MI (27U)
#define ECU_CONDITION_MODPL (28U)
#define ECU_CONDITION_CF0LO (30U)
#define ECU_CONDITION_CF1HI (31U)
*/

#define PACKETSTRUCT_ECU (0)
#define PACKETSTRUCT_RCU (1)
#define PACKETSTRUCT_ALU (2)
#define PACKETSTRUCT_MUL (3)
#define PACKETSTRUCT_MEM (4)

#define BilinearInfo_XRev(data) ((data) & (1U << 30))
#define BilinearInfo_YRev(data) ((data) & (1U << 29))
#define BilinearInfo_XYChnorm(data) ((data) & (1U << 28))
#define BilinearInfo_XYMipmap(data) (((data) >> 24) & 0x07U)
#define BilinearInfo_XYType(data) (((data) >> 20) & 0x0FU)
#define BilinearInfo_XTile(data) (((data) >> 16) & 0x0FU)
#define BilinearInfo_YTile(data) (((data) >> 12) & 0x0FU)
#define BilinearInfo_XYWidth(data) ((data) & 0x7FFU)
#define BilinearInfo_PixelWidth(table,data) ((table)[((data) >> 20) & 0x0FU])

#define REGINDEX_CC (0U)
#define REGINDEX_RC0 (1U)
#define REGINDEX_RC1 (2U)
#define REGINDEX_RX (3U)
#define REGINDEX_RY (4U)
#define REGINDEX_RU (5U)
#define REGINDEX_RV (6U)
#define REGINDEX_RZ (7U)
#define REGINDEX_RZI1 (8U)
#define REGINDEX_RZI2 (9U)
#define REGINDEX_XYCTL (10U)
#define REGINDEX_UVCTL (11U)
#define REGINDEX_XYRANGE (12U)
#define REGINDEX_UVRANGE (13U)
#define REGINDEX_ACSHIFT (14U)
#define REGINDEX_SVSHIFT (15U)

typedef void (* NuanceHandler)(MPE &, const uint32 pRegs[48], const Nuance &);
typedef void NuanceHandlerProto(MPE &, const uint32 pRegs[48], const Nuance &);
typedef uint32 (* NuancePrintHandler)(char *, size_t, const Nuance &, bool);
typedef uint32 NuancePrintHandlerProto(char *, size_t, const Nuance &, bool);
typedef void (* NativeEmitHandler)(EmitterVariables * const, const Nuance &);
typedef void NativeEmitHandlerProto(EmitterVariables * const, const Nuance &);
typedef void (* NativeCodeBlockFunction)();

extern const NuanceHandler nuanceHandlers[];

// This assumes emulation of a Aries 2 MPE (for now), e.g. due to how the overlay code caching works (see OverlayManager)
#ifdef _MSC_VER
__declspec(align(16))
#endif
class
#ifndef _MSC_VER
__attribute__((aligned(16)))
#endif
MPE final
{
public:
  union {
      struct {
          //don't change the order of these registers!
          uint32 regs[32];

          uint32 cc;
          uint32 rc0;
          uint32 rc1;

          uint32 rx;
          uint32 ry;
          uint32 ru;
          uint32 rv;
          uint32 rz;
          uint32 rzi1;
          uint32 rzi2;
          uint32 xyctl;
          uint32 uvctl;
          uint32 xyrange;
          uint32 uvrange;
          uint32 acshift;
          uint32 svshift;
      };
      struct {
          uint32 reg_union[32+3+13];
      };
  };

  union {
      struct {
          //don't change the order of the temp registers!
          uint32 tempScalarRegs[32];
        
          uint32 tempCC;
          uint32 tempRc0;
          uint32 tempRc1;
        
          uint32 tempRx;
          uint32 tempRy;
          uint32 tempRu;
          uint32 tempRv;
          uint32 tempRz;
          uint32 tempRzi1;
          uint32 tempRzi2;
          uint32 tempXyctl;
          uint32 tempUvctl;
          uint32 tempXyrange;
          uint32 tempUvrange;
          uint32 tempAcshift;
          uint32 tempSvshift;
      };
      struct {
          uint32 tempreg_union[32+3+13];
      };
  };

  // Interrupts raised from outside this MPE (other MPEs, the comm bus, timers, the PE and MPEG
  // hardware emulation) are posted here and folded into intsrc at the start of this MPE's next
  // block, so the code that raises them never writes intsrc while the MPE is in the middle of one.
  // (a plain word with interlocked updates, kept next to mpectl, which is read at the same point)
  // (not declared volatile: that would make MSVC copy the whole MPE for a discarded `(void)mpe`)
  long postedIntsrc;
  // Other work posted from outside this MPE, done at the same point: POSTED_* bits, the code
  // region to invalidate (guarded by postedLock)
  long postedWork;
  // with threads, a comm packet for this MPE waits here until its next block, where it reaches the
  // receive buffer together with its interrupt (as between blocks in the single thread modes).
  // postedCommFull: taken, the bus treats the receive buffer as full (all under the bus lock)
  uint32 postedCommWords[4];
  uint32 postedCommInfo;
  uint32 postedCommSource;
  uint32 postedCommFull;
  long postedLock;
  uint32 postedInvalidateStart;
  uint32 postedInvalidateEnd;

  uint32 mpectl;
  uint32 excepsrc;
  uint32 excepclr;
  uint32 excephalten;
  uint32 pcfetch;
  uint32 pcroute;
  uint32 pcexec;
  uint32 intvec1;
  uint32 intvec2;
  uint32 intsrc;
  uint32 intclr; // unused, always reads as zero
  uint32 intctl;
  uint32 inten1;
  uint32 inten1set;
  uint32 inten1clr;
  uint32 inten2sel;
  uint32 xybase;
  uint32 uvbase;
  uint32 linpixctl;
  uint32 clutbase;
  uint32 sp;
  uint32 dabreak;
  uint32 odmactl;
  uint32 odmacptr;
  uint32 mdmactl;
  uint32 mdmacptr;
  uint32 comminfo;
  uint32 commctl;
  uint64 packetClock;   // packets this MPE has executed
  // DMA timing per bus (0 main, 1 other), in packetClock cycles: when the command in the command
  // pointer has been read by the DMA controller (pending until then), and when the data of the
  // last accepted commands has been transferred (active until then)
  uint64 dmaPendingUntil[2];
  uint64 dmaActiveEnd[2][8];
  uint32 dmaActiveNext[2];
  uint64 commxmitClock; // packetClock when the packet in commxmit was sent
  uint32 commxmit[4];
  uint32 commrecv[4];
  uint32 configa; // constant
  uint32 configb; // constant
  uint32 dcachectl;
  uint32 icachectl;
  uint32 vdmactla;
  uint32 vdmactlb;
  uint32 vdmaptra;
  uint32 vdmaptrb;

  //emulator variables

  uint8  dtrom[MPE_LOCAL_MEMORY_SIZE];
  uint32 pcfetchnext;
  //uint32 prevPcexec;
  uint32 breakpointAddress;
  uint32 ecuSkipCounter;
  uint64 cycleCounter;
  uint64 CurrentCycle() const { return packetClock + cycleCounter; } // cycleCounter already holds the current block
  // DMA timing: queue a command on bus (0 main, 1 other) that reads cmdLongs of command and then
  // moves dataLongs of data in dataRuns separate bursts; status bits for the bus's control register
  void DMATimeCommand(uint32 bus, uint32 cmdLongs, uint32 dataLongs, uint32 dataRuns);
  uint32 DMATimeStatus(uint32 bus) const;

  //uint32 overlayIndex;
  uint32 overlayMask;
  uint32 interpretNextPacket;
  uint32 invalidateRegionStart;
  uint32 invalidateRegionEnd;
  uint32 interpreterInvalidateRegionStart;
  uint32 interpreterInvalidateRegionEnd;

  bool bInvalidateInterpreterCache;
  bool bInvalidateInstructionCaches;
  bool bInterpretedBranchTaken;
  bool bCallingMediaCallback; // a BIOS handler redirected pcexec to a media callback: no implicit rts
  bool nuances_use_tempreg_union; // steers which pointer to 48 MPE Regs is used, either reg_union or tempreg_union, which is then passed to the Nuances

  uint32 numInterpreterCacheFlushes;
  uint32 numNativeCodeCacheFlushes;
  uint32 numNonCompilablePackets;
  //uint32 mpeStartAddress;
  //uint32 mpeEndAddress;
  uint32 mpeIndex;

  // these are only used to communicate data into the _LoadPixelAbsolute,_LoadPixelZAbsolute,_StorePixelAbsolute,_StorePixelZAbsolute calls, but never back to anything else
  uint32 ba_reg_offset;
  uint32 ba_control;
  // this one is used to pass data from GetBilinearAddress into the single 4bit case in _LoadPixelAbsolute, but never back to anything else
  uint32 ba_mipped_xoffset; // note that only the lowest or the highest bit is used in _LoadPixelAbsolute later-on

  InstructionCache *instructionCache;
  SuperBlock superBlock;
  NativeCodeCache nativeCodeCache;
  OverlayManager overlayManager;

  uint8 *bankPtrTable[16];

  static constexpr uint32 numCacheEntries[] = { 4096,2048,2048,262144 };
  //static constexpr uint32 numTLBEntries[] = {4096,2048,2048,98304};
  static constexpr uint32 overlayLengths[] = { 8192,4096,4096,4096 }; // Aries 2 MPE program RAM (real HW size in bytes)
  //static constexpr uint32 overlayLengths[] = {20*1024,16*1024,16*1024,20*1024}; // Aries 3

  void InitMPELocalMemory();
  uint8 DecodeSingleInstruction(const uint8 * const iPtr, InstructionCacheEntry * const entry, uint32 * const immExt, bool &bTerminating);
  uint32 GetPacketDelta(const uint8 *iPtr, uint32 numLevels);
  void DecompressPacket(const uint8 *iBuffer, InstructionCacheEntry &pICacheEntry, const uint32 options = 0);
  bool ChooseInstructionPairOrdering(const InstructionCacheEntry &entry, const uint32 slot1, const uint32 slot2);
#if 0
  uint32 ScoreInstructionTriplet(const InstructionCacheEntry &srcEntry, const uint32 slot1, const uint32 slot2, const uint32 slot3);
#endif
  void GetInstructionTripletDependencies(uint32& comboScalarDep, uint32& comboMiscDep, const InstructionCacheEntry &srcEntry, const uint32 slot1, const uint32 slot2, const uint32 slot3);
  void ScheduleInstructionTriplet(InstructionCacheEntry &destEntry, const uint32 baseSlot, const InstructionCacheEntry &srcEntry, const uint32 slot1, const uint32 slot2, const uint32 slot3);
  void ScheduleInstructionQuartet(InstructionCacheEntry &destEntry, const uint32 baseSlot, const InstructionCacheEntry &srcEntry);
  __forceinline bool FetchDecodeExecuteBody(const int copy);
  bool FetchDecodeExecute();
  // The same as FetchDecodeExecute, in one copy of the code per MPE: the main loop calls the copy of
  // each MPE, so the host's branch predictors learn each MPE's branches and block calls on their own
  template<int copy> bool FetchDecodeExecuteCopy();
  void ExecuteSingleStep();

  void ExecuteNuances(const InstructionCacheEntry& entry)
  {
    if(entry.packetInfo & PACKETINFO_BREAKPOINT)
    {
      excepsrc |= 0x04;
      if(excephalten & 0x04)
      {
        //clear mpego bit
        mpectl &= ~MPECTRL_MPEGO;
      }
      else
      {
        //set exception bit in interrupt source register
        intsrc |= 0x01;
      }
    }

    if(!(entry.packetInfo & PACKETINFO_NOP))
    {
      //!! move parallelization here?!
      if(entry.packetInfo & PACKETINFO_DEPENDENCY_PRESENT)
        memcpy(tempreg_union, reg_union, sizeof(uint32) * 48);
      else
        tempCC = cc;

      //static uint64 nuanceHandlersCount[224] = {};
      //static uint64 counter = 0;
      //static uint64 oldcounter = 0;

      for(uint32 i = 0; i < entry.nuanceCount; i++)
      {
        //nuanceHandlersCount[entry.handlers[i]]++;
        //counter++;

        (nuanceHandlers[entry.handlers[i]])(*this,entry.pRegs,(Nuance &)(entry.nuances[FIXED_FIELD(i,0)]));
      }

      /*if (counter > oldcounter + 8000000)
      {
          FILE* f = fopen("op_stats.txt", "a");
          for (uint32 i = 0; i < 224; ++i)
              fprintf(f, "%3u %llu %s\n", i, nuanceHandlersCount[i], nuanceHandlersNames[i]);
          fprintf(f, "\n\n");
          fclose(f);
          oldcounter = counter;
      }*/
    }
  }

  static uint32 GetControlRegisterInputDependencies(const uint32 address, bool &bException);
  static uint32 GetControlRegisterOutputDependencies(const uint32 address, bool &bException);

  static void DecodeInstruction_RCU16(const uint8* const iPtr, InstructionCacheEntry* const entry,       uint32* const immExt);
  static void DecodeInstruction_ECU16(const uint8* const iPtr, InstructionCacheEntry* const entry, const uint32* const immExt);
  static void DecodeInstruction_ECU32(const uint8* const iPtr, InstructionCacheEntry* const entry, const uint32* const immExt);
  static void DecodeInstruction_ALU16(const uint8* const iPtr, InstructionCacheEntry* const entry, const uint32* const immExt);
  static void DecodeInstruction_ALU32(const uint8* const iPtr, InstructionCacheEntry* const entry, const uint32* const immExt);
  void DecodeInstruction_MEM16(const uint8* const iPtr, InstructionCacheEntry* const entry, const uint32* const immExt);
  void DecodeInstruction_MEM32(const uint8* const iPtr, InstructionCacheEntry* const entry, const uint32* const immExt);
  static void DecodeInstruction_MUL16(const uint8* const iPtr, InstructionCacheEntry* const entry, const uint32* const immExt);
  static void DecodeInstruction_MUL32(const uint8* const iPtr, InstructionCacheEntry* const entry, const uint32* const immExt);

  bool TestConditionCode(const uint32 whichCondition) const;
  
  MPE() : superBlock(SuperBlock(this)) {} //!! meh
  void Init(const uint32 index, uint8* mainBusPtr, uint8* systemBusPtr, uint8* flashEEPROMPtr);
  ~MPE();

#if 0
  bool LoadBinaryFile(uchar *filename, bool bIRAM);
#endif

#if 0
  bool ExecuteUntilAddress(const uint32 address)
  {
    breakpointAddress = address;
    const bool status = FetchDecodeExecute();
    breakpointAddress = 0;

    return status;
  }
#endif

  inline void InvalidateICache()
  {
    numInterpreterCacheFlushes++;
    instructionCache->Invalidate();
  }

  inline void InvalidateICacheRegion(const uint32 start, const uint32 end)
  {
    numInterpreterCacheFlushes++;
    instructionCache->InvalidateRegion(start, end);
  }

  void WriteControlRegister(const uint32 address, const uint32 data);

  void SaveRegisters()
  {
    const uint32 tmp = tempCC; // see below
    memcpy(tempreg_union,reg_union,sizeof(uint32)*48);
    tempCC = tmp;

    // The carry-over of tempCC across this sync was inherited from old code.
    // Only caller is the MPEReadRegister BIOS-syscall hook (mpe_alloc.cpp), which then reads tempCC for
    // the cc CR. 2 plausible Nuon HW models exist, but the specs do not clarify which one could be real:
    //   (A) cc at $2050_0040 is the architectural post-packet register; the within-packet
    //       snapshot is a transient pipeline shadow. Cross-MPE main-bus reads return
    //       post-packet cc. Under (A), preserving tempCC here returns stale data => bug.
    //   (B) The value exposed at $2050_0040 IS the per-packet snapshot for all readers
    //       (own ld_s cc,Rk, cross-MPE main-bus, BIOS MPEReadRegister). Flags an ALU op
    //       computes only become externally visible the NEXT packet, when snapshotted in.
    //       Under (B), tempCC is the architectural cc and preserving it here would be correct.
    // To test, via real HW, would need to employ a multi-MPE probe outside currents nuontest.s scope:
    // load a small COF into MPE0 that does LoadFlags allflags, then halts; from MPE3 call
    // BIOS::MPEReadRegister(0, $2050_0040) once MPE0's mpeGo is clear. A=>returns allflags,
    // B=>returns whatever cc was BEFORE the LoadFlags packet on MPE0. Self-MPE variant
    // (MPE3 reads its own cc via the syscall) cannot distinguish the two: the syscall
    // itself runs inside a packet whose start already snapshotted live cc into tempCC.
  }

  uint32 ReadControlRegister(const uint32 address, const uint32 entrypRegs[48]);

  inline void Halt()
  {
    mpectl &= ~MPECTRL_MPEGO;
  }

  inline void Go()
  {
    const bool bFromOutside = !(mpectl & MPECTRL_MPEGO) && (mpeRunningHere != (int)mpeIndex);
    if(bFromOutside)
      StartedFromOutside();
    mpectl |= MPECTRL_MPEGO;
    if(bFromOutside)
      PublishStartedFromOutside();
  }

  // started by another MPE: it starts at the starter's time
  void StartedFromOutside();
  void PublishStartedFromOutside();

  // Raises interrupt bits on this MPE: at once if the caller is this MPE's own code, otherwise
  // posted (see postedIntsrc)
  inline void TriggerInterrupt(const uint32 which)
  {
    if(mpeRunningHere == (int)mpeIndex)
      RaiseInterrupt(which);
    else
      _InterlockedOr(&postedIntsrc, (long)which);
  }

  inline void RaiseInterrupt(const uint32 which)
  {
    intsrc |= which;
    Syscall_InterruptTriggered(*this);
  }

  // the check is inline, the fold itself (rare) is not
  __forceinline void FoldPosted()
  {
    if(*(volatile long*)&postedIntsrc | *(volatile long*)&postedWork)
      FoldPostedSlow();
  }
  void FoldPostedSlow();

  // Drops every cached instruction of this MPE (code in main/system RAM may have changed): at
  // once from this MPE's own code, otherwise at the start of its next block
  inline void RequestInvalidateCaches()
  {
    if(mpeRunningHere == (int)mpeIndex)
      bInvalidateInstructionCaches = true;
    else
      _InterlockedOr(&postedWork, POSTED_INVALIDATE_CACHES);
  }

  // intsrc as it will be once posted interrupts are folded in, for code outside this MPE
  inline uint32 PendingIntsrc() const
  {
    return intsrc | (uint32)*(volatile long*)&postedIntsrc;
  }

  // clears interrupt bits, posted ones included (for code outside this MPE)
  inline void ClearInterrupts(const uint32 which)
  {
    if((uint32)*(volatile long*)&postedIntsrc & which) // the locked operation only when needed
      _InterlockedAnd(&postedIntsrc, (long)~which);
    intsrc &= ~which;
  }

  // DMA transfers complete immediately, so the main bus and other bus DMA can always take
  // a new command: keep their ready interrupts (level triggered) asserted while enabled
  inline void AssertDMAReady()
  {
    const uint32 ready = inten1 & (INT_MDMAREADY | INT_ODMAREADY);
    if(ready & ~intsrc)
      TriggerInterrupt(ready & ~intsrc);
  }

  inline void *GetPointerToMemory() const
  {
    return (void*)dtrom;
  }

  inline uint8 *GetPointerToMemoryBank(const uint32 address) const
  {
    return bankPtrTable[address >> 28] + (address & MPE_VALID_MEMORY_MASK);
  }

  void UpdateInvalidateRegion(const uint32 start, const uint32 length);
  void MergeInvalidateRegion(const uint32 start, const uint32 end);

  void PrintInstructionCachePacket(char *buffer, size_t bufSize, const uint32 address);
  void PrintInstructionCachePacket(char *buffer, size_t bufSize, const InstructionCacheEntry &entry);

  void Reset();

  bool LoadCoffFile(const char * const filename, bool bSetEntryPoint = true, int handle = -1);
  uint32 LoadCoffImage(const uint32 coffbase);
  bool LoadNuonRomFile(const char * const filename);
};

#endif
