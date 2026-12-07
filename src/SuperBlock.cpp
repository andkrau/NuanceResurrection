#include "basetypes.h"
#include "Handlers.h"
#include "InstructionCache.h"
#include "InstructionDependencies.h"
#include "mpe.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "SuperBlock.h"
#include "SuperBlockConstants.h"
#include "X86EmitTypes.h"

extern NuonEnvironment nuonEnv;
extern NativeEmitHandler emitHandlers[];

static bool PacketAllowsNativeCode(const InstructionCacheEntry &packet)
{
  for(uint32 i = 0; i < packet.nuanceCount; i++)
    if(!emitHandlers[((const Nuance &)(packet.nuances[i*FIELDS_PER_NUANCE])).fields[0]])
      return false;
  return true;
}

#ifdef ENABLE_EMULATION_MESSAGEBOXES
static FILE *blockFile;
#endif

#define NOP_IBYTE_LENGTH (2)

#define BRANCH_SLOT (0x4U)
#define DELAY_SLOT_ANY (0x3U)
#define DELAY_SLOT_1 (0x2U)
#define DELAY_SLOT_2 (0x1U)

static bool IsBranchConditionCompilable(const uint32 startAddress, const uint32 mpeIndex, const uint32 condition)
{
  switch(condition)
  {
    case 0:
      //ne
      return true;
    case 1:
      //c0z
      return true;
    case 2:
      //c1z
      return true;
    case 3:
      //cc
      return true;
    case 4:
      //eq
      return true;
    case 5:
      //cs
      return true;
    case 6:
      //vc
      return true;
    case 7:
      //vs
      return true;
    case 8:
      //lt
      return true;
    case 9:
      //mvc
      return true;
    case 10:
      //mvs
      return true;
    case 11:
      //hi
      return true;
    case 12:
      //le
      return true;
    case 13:
      //ls
      return true;
    case 14:
      //pl
      return true;
    case 15:
      //mi
      return true;
    case 16:
      //gt
      return true;
    case 17:
      //always
      return true;
    case 18:
      //modmi
      return true;
    case 19:
      //modpl
      return true;
    case 20:
      //ge
      return true;
    case 21:
      //modge
      return true;
    case 22:
      //modlt
      return true;
    case 23:
      //never
      return false;
    case 24:
      //c0ne
      return true;
    case 25:
      //never
      return false;
    case 26:
      //never
      return false;
    case 27:
      //cf0lo
      return true;
    case 28:
      //c1ne
      return true;
    case 29:
      //cf0hi
      return true;
    case 30:
      //cf1lo
      return true;
    case 31:
      //cf1hi
      return true;
    default:
      return false;
  }
}

SuperBlock::SuperBlock(MPE * const mpe)
    : pMPE(mpe)
    , constants(SuperBlockConstants(mpe))
{
  //!! init_array((uint8*)instructions, ((MAX_SUPERBLOCK_PACKETS + 2) * (MAX_SUPERBLOCK_INSTRUCTIONS_PER_PACKET + 2)) * sizeof(InstructionEntry));
  //!! init_array((uint8*)packets, (MAX_SUPERBLOCK_PACKETS + 2) * sizeof(PacketEntry));

  numInstructions = 0;
  numPackets = 0;

#ifdef ENABLE_EMULATION_MESSAGEBOXES
  blockFile = nullptr;
#endif
}

SuperBlock::~SuperBlock()
{
#ifdef ENABLE_EMULATION_MESSAGEBOXES
    if (blockFile != nullptr)
    {
        fclose(blockFile);
        blockFile = nullptr; // In destructor, so probably doesn't matter
    }
#endif
}

// This weird string hacking only works on ASCII characters
static void GetFlagString(const uint32 flags, char * buffer, int bufferSize)
{
  uint32 length;

  memset(buffer, 0, bufferSize);

  if(flags & SUPERBLOCKINFO_PACKETSTART)
  {
    length = sprintf_s(buffer, bufferSize,"SUPERBLOCKINFO_PACKETSTART\n");
    buffer += length;
    bufferSize -= length;
  }
  
  if(flags & SUPERBLOCKINFO_PACKETEND)
  {
    length = sprintf_s(buffer, bufferSize,"SUPERBLOCKINFO_PACKETEND\n");
    buffer += length;
    bufferSize -= length;
  }

  if(flags & SUPERBLOCKINFO_LOCKED)
  {
    length = sprintf_s(buffer, bufferSize,"SUPERBLOCKINFO_LOCKED\n");
    buffer += length;
    bufferSize -= length;
  }

  if(flags & SUPERBLOCKINFO_NONATIVECOMPILE)
  {
    length = sprintf_s(buffer, bufferSize,"SUPERBLOCKINFO_NONATIVECOMPILE\n");
    buffer += length;
    bufferSize -= length;
  }

  if(flags & SUPERBLOCKINFO_DEAD)
  {
    length = sprintf_s(buffer, bufferSize,"SUPERBLOCKINFO_DEAD\n");
    buffer += length;
    bufferSize -= length;
  }

  if(flags & SUPERBLOCKINFO_SYNC)
  {
    length = sprintf_s(buffer, bufferSize,"SUPERBLOCKINFO_SYNC\n");
    buffer += length;
    bufferSize -= length;
  }

  if(flags & SUPERBLOCKINFO_INHIBIT_ECU)
  {
    length = sprintf_s(buffer, bufferSize,"SUPERBLOCKINFO_INHIBIT_ECU\n");
    buffer += length;
    bufferSize -= length;
  }

  if(flags & SUPERBLOCKINFO_CHECK_ECU_INHIBIT)
  {
    length = sprintf_s(buffer, bufferSize,"SUPERBLOCKINFO_CHECK_ECU_INHIBIT\n");
    buffer += length;
    bufferSize -= length;
  }

  if(flags & SUPERBLOCKINFO_CHECK_ECUSKIPCOUNTER)
  {
    length = sprintf_s(buffer, bufferSize,"SUPERBLOCKINFO_CHECK_ECU_SKIPCOUNTER\n");
    buffer += length;
    bufferSize -= length;
  }

  if(buffer[0] == '\0')
  {
    strcpy_s(buffer,bufferSize, "NONE\n");
  }
}

static void GetIFlagsString(char *buffer, int bufferSize, const uint32 dep)
{
  const bool bN = dep & DEPENDENCY_FLAG_N;
  const bool bV = dep & DEPENDENCY_FLAG_V;
  const bool bZ = dep & DEPENDENCY_FLAG_Z;
  const bool bC = dep & DEPENDENCY_FLAG_C;
  const bool bMV = dep & DEPENDENCY_FLAG_MV;
  const bool bC0Z = dep & DEPENDENCY_FLAG_C0Z;
  const bool bC1Z = dep & DEPENDENCY_FLAG_C1Z;
  const bool bMODGE = dep & DEPENDENCY_FLAG_MODGE;
  const bool bMODMI = dep & DEPENDENCY_FLAG_MODMI;
  const bool bCF0 = dep & DEPENDENCY_FLAG_CP0;
  const bool bCF1 = dep & DEPENDENCY_FLAG_CP1;

  sprintf_s(buffer, bufferSize, "[%s%s%s%s%s%s%s%s%s%s%s]",
    bN ? "N " : "",
    bV ? "V " : "",
    bZ ? "Z " : "",
    bC ? "C " : "",
    bMV ? "MV " : "",
    bC0Z ? "C0Z " : "",
    bC1Z ? "C1Z " : "",
    bMODGE ? "MODGE " : "",
    bMODMI ? "MODMI " : "",
    bCF0 ? "CF0 " : "",
    bCF1 ? "CF1 " : "");
}

extern NuancePrintHandler printHandlers[];

bool SuperBlock::EmitCodeBlock(NativeCodeCache &codeCache, const bool bContainsBranch)
{
  // bCheckECUSkipCounter is forced to always false for now. Per NUON spec:
  // "If [a delayed] branch is taken, any ECU instructions (bra, halt,
  // jmp, jsr, rti, rts) in its delay slots will not be evaluated." The IL path
  // implements this with per-ECU-op 'if(!ecuSkipCounter)' guards plus a per-PACKETEND
  // Handler_CheckECUSkipCounter decrement. The native path takes a different/equivalent route:
  //  1. FetchSuperBlock (below) BAILS native compilation if any delay-slot packet
  //     contains an ECU op, so within a native block delay slots are ECU-free
  //     by construction - nothing to suppress
  //  2. Emit_BRAConditional etc. set ecuSkipCounter = 1 (vs IL's = 3), and the
  //     main dispatcher (see mpe.cpp) decrements it once after block exit
  //     and resolves pcexec = pcfetchnext when it hits 0
  // Consequence: the 'if(vars->bCheckECUSkipCounter)' runtime checks in EmitECU.cpp
  // are dead code paths for now, kept as a hook in case the bail-out strategy is ever
  // chaned. Same reason the native emit loop below has no PACKETEND case to emit Handler_CheckECUSkipCounter
  //codeCache.emitVars.bCheckECUSkipCounter = false;

  const SuperBlockCompileType compileType = !bAllowBlockCompile ? SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_IL_SINGLE :
    (((COMPILE_TYPE != SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_IL_SINGLE) && !bCanEmitNativeCode) ? SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_IL_BLOCK :
    COMPILE_TYPE);

  uint32 numLiveInstructions = 0;
  InstructionEntry* pInstruction = instructions;

  if((compileType == SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_IL_SINGLE) || (compileType == SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_IL_BLOCK))
  {
    uint8 * const entryPoint = codeCache.GetEmitPointer();
    Nuance* ptrEmitNuance = (Nuance *)entryPoint;

    for(uint32 i = numInstructions; i > 0; i--)
    {
      const uint32 flags = pInstruction->flags;
      if(!(flags & (SUPERBLOCKINFO_PACKETSTART | SUPERBLOCKINFO_PACKETEND)))
      {
        if(!(flags & SUPERBLOCKINFO_DEAD))
        {
          numLiveInstructions++;
          *ptrEmitNuance = pInstruction->instruction;
          ptrEmitNuance++;
        }
      }
      else if(flags & SUPERBLOCKINFO_PACKETSTART)
      {
        //Emit SaveRegs or SaveFlags only if the packet contains live instructions
        if(pInstruction->packet->liveCount)
        {
          numLiveInstructions++;

          if(flags & PACKETINFO_DEPENDENCY_PRESENT)
          {
            pInstruction->instruction.fields[0] = Handler_SaveRegs;
            ptrEmitNuance->fields[0] = Handler_SaveRegs;
            ptrEmitNuance->fields[1] = pInstruction->scalarOpDependencies;
            ptrEmitNuance->fields[2] = pInstruction->miscOpDependencies;
          }
          else
          {
            pInstruction->instruction.fields[0] = Handler_SaveFlags;
            ptrEmitNuance->fields[0] = Handler_SaveFlags;
            ptrEmitNuance->fields[1] = 0;
            ptrEmitNuance->fields[2] = 0;
          }
          ptrEmitNuance++;
        }
      }
      else //PACKET_END
      {
        //Emit CheckECUSkipCounter only if there are live instructions (nu uh!)
        //if(pInstruction->packet->liveCount)
        {
          numLiveInstructions++;

          ptrEmitNuance->fields[0] = Handler_CheckECUSkipCounter;
          ptrEmitNuance->fields[1] = 0;
          ptrEmitNuance->fields[2] = 0;
          ptrEmitNuance++;
        }
      }
      pInstruction++;
    }
    const uint32 emittedBytes = numLiveInstructions * sizeof(Nuance);
    codeCache.ReleaseBuffer((NativeCodeCacheEntryPoint)entryPoint, startAddress, exitAddress, emittedBytes, packetsProcessed, numLiveInstructions, compileType, nextDelayCounter,4);
    return codeCache.IsBeyondThreshold();
  }
  else if(compileType == SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_NATIVE_CODE_BLOCK)
  {
    uint8 * const entryPoint = codeCache.GetEmitPointer();
    codeCache.emitVars.pInstructionEntry = pInstruction;

    // Invariant: a native code block containing a delayed branch (BRANCH_ALWAYS
    // or BRANCH_CONDITIONAL without BRANCH_NOP) must extend past both delay-slot
    // packets, i.e. exitAddress must be the post-delay-slot address - not the
    // branch packet's own pcroute. The native path resolves the branch via
    // ecuSkipCounter=1 set in the branch emitter (see EmitECU.cpp) plus a single
    // decrement in the dispatcher loop (see mpe.cpp) after block exit.
    // This is only equivalent to the IL path's ecuSkipCounter=3 + per-PACKETEND
    // triple-decrement scheme when the delay slots are inlined into the same
    // native block. FetchSuperBlock enforces this by inlining both delay slots
    // or bailing native compilation entirely.
    // Check for a future regression that lets a native block end
    // mid-delay-slot, which would resolve the branch prematurely
#ifdef ENABLE_ASSERTS
    for(uint32 i = 0; i < numPackets; ++i)
    {
      if((packets[i].flags & (PACKETINFO_BRANCH_ALWAYS | PACKETINFO_BRANCH_CONDITIONAL))
         && !(packets[i].flags & PACKETINFO_BRANCH_NOP))
      {
        assert(exitAddress > packets[i].pcroute
               && "Native block containing a delayed branch must end past both delay slots");
      }
    }
#endif

#ifdef USE_ASMJIT
    codeCache.AsmJit_BeginBlock();
#elif defined(USE_A64_JIT)
    codeCache.A64_BeginBlock();
#endif

    // Also for a block without instructions: on x86-64 the store to pcexec below goes through r15,
    // which the caller expects to find unchanged
    codeCache.X86Emit_PUSHAD();

    if(numInstructions > 0)
    {
      codeCache.X86Emit_MOVIR_Ptr((uintptr_t)&(codeCache.emitVars.mpe->cc), x86Reg::x86Reg_esi);
      codeCache.X86Emit_MOVIR_Ptr((uintptr_t)&(codeCache.emitVars.mpe->tempCC), x86Reg::x86Reg_edi);

      if(bContainsBranch)
      {
        codeCache.X86Emit_MOVIM(exitAddress, x86MemPtr::x86MemPtr_dword, (uintptr_t)&(codeCache.emitVars.mpe->pcfetchnext));
      }
    }

    for(uint32 i = numInstructions; i > 0; i--)
    {
      codeCache.emitVars.pInstructionEntry = pInstruction;
      const uint32 flags = pInstruction->flags;
      if(!(flags & (SUPERBLOCKINFO_PACKETSTART | SUPERBLOCKINFO_PACKETEND)))
      {
        if(!(flags & SUPERBLOCKINFO_DEAD))
        {
          numLiveInstructions++;
          codeCache.emitVars.scalarRegOutDep = pInstruction->scalarOutputDependencies;
          codeCache.emitVars.miscRegOutDep = pInstruction->miscOutputDependencies;
#ifdef USE_A64_JIT
          {
            // Which way out of the block this instruction has, if any, and how it leaves
            // the packet count and the branch: a ",nop" branch in a guarded packet that is
            // taken (the packet's last instruction) leaves with the branch resolved; any
            // other instruction in a delay slot (a bail) leaves with the branch still pending.
            const uint32 pc = pInstruction->packet->pcexec;
            uint32 notRun = 0;
            codeCache.emitVars.bCheckECUSkipCounter = A64GuardFor(pc, notRun);
            const uint32 slotBump = (a64SlotPc[0] && pc == a64SlotPc[0]) ? 2 : (a64SlotPc[1] && pc == a64SlotPc[1]) ? 1 : 0;
            if(codeCache.emitVars.bCheckECUSkipCounter && (pInstruction[1].flags & SUPERBLOCKINFO_PACKETEND))
            {
              codeCache.emitVars.a64ExitNotRun = notRun;
              codeCache.emitVars.a64ExitSlotBump = 0;
            }
            else
            {
              codeCache.emitVars.a64ExitNotRun = slotBump; // the packet itself and what follows it do not run
              codeCache.emitVars.a64ExitSlotBump = slotBump;
            }
          }
#endif

          ((NativeEmitHandler)(emitHandlers[pInstruction->instruction.fields[0]]))(&codeCache.emitVars,pInstruction->instruction);
        }
      }
      else if(flags & SUPERBLOCKINFO_PACKETSTART)
      {
        //Emit SaveRegs or SaveFlags only if the packet contains live instructions
        if(pInstruction->packet->liveCount)
        {
          numLiveInstructions++;
          pInstruction->instruction.fields[0] = Handler_SaveRegs;
          codeCache.emitVars.scalarRegDep = 0;
          codeCache.emitVars.miscRegDep = 0;

          if(flags & PACKETINFO_DEPENDENCY_PRESENT)
          {
            codeCache.emitVars.scalarRegDep = pInstruction->scalarOpDependencies;
            codeCache.emitVars.miscRegDep = pInstruction->miscOpDependencies;

            pInstruction->instruction.fields[1] = pInstruction->scalarOpDependencies;
            pInstruction->instruction.fields[2] = pInstruction->miscOpDependencies;
          }
          else
          {
            pInstruction->instruction.fields[1] = 0;
            pInstruction->instruction.fields[2] = 0;
          }
          Emit_SaveRegs(&codeCache.emitVars,pInstruction->instruction);
        }
      }
#ifdef USE_A64_JIT
      else if((flags & SUPERBLOCKINFO_PACKETEND) && a64Chain.numActions)
      {
        A64EmitChainPacketEnd(codeCache, pInstruction->packet->pcexec);
      }
#endif
      // Note: PACKETEND is intentionally not handled here. The IL emit loop above
      // emits Handler_CheckECUSkipCounter at every PACKETEND to drive the
      // ecuSkipCounter=3 / decrement-per-packet scheme. The native path uses
      // ecuSkipCounter=1 plus a single dispatcher-side decrement (see mpe.cpp),
      // so no per-packet check is needed. See the comment near 'bCheckECUSkipCounter'
      // initialization above for the full explanation
      pInstruction++;
    }

#ifdef USE_A64_JIT
    if(a64Chain.bNormalise)
    {
      // The block ends with a branch taken, under its code: back to 1, as the
      // dispatcher expects it (it takes one off and goes to pcfetchnext).
      codeCache.patchMgr.Reset();
      codeCache.X86Emit_MOVMR(x86Reg::x86Reg_eax, (uintptr_t)&(codeCache.emitVars.mpe->ecuSkipCounter));
      codeCache.X86Emit_TESTRR(x86Reg::x86Reg_eax, x86Reg::x86Reg_eax);
      codeCache.X86Emit_JCC_Label(X86_CC_Z, 0);
      codeCache.X86Emit_MOVIM(1, x86MemPtr::x86MemPtr_dword, (uintptr_t)&(codeCache.emitVars.mpe->ecuSkipCounter));
      codeCache.SetLabelPointer(0);
      codeCache.patchMgr.ApplyPatches();
    }
#endif
    codeCache.X86Emit_MOVIM(exitAddress, x86MemPtr::x86MemPtr_dword,(uintptr_t)&(codeCache.emitVars.mpe->pcexec));

    codeCache.X86Emit_POPAD();

    codeCache.X86Emit_RETN();

#ifdef USE_ASMJIT
    const uint32 emittedBytes = codeCache.AsmJit_EndBlock();
#elif defined(USE_A64_JIT)
    const uint32 emittedBytes = codeCache.A64_EndBlock();
    A64_NoteBlock(codeCache.A64_Failure(), codeCache.A64_FailReason());
    if(!emittedBytes)
    {
      // Nothing was written to the code buffer. CompileBlock turns this into
      // "interpret this packet" or "flush and try again".
      a64EmitFailure = codeCache.A64_Failure();
      return false;
    }
#else
    const uint32 emittedBytes = (uint32)(codeCache.GetEmitPointer() - entryPoint);
#endif
    codeCache.ReleaseBuffer((NativeCodeCacheEntryPoint)entryPoint, startAddress, exitAddress, emittedBytes, packetsProcessed, numLiveInstructions, compileType, nextDelayCounter,4);
    return codeCache.IsBeyondThreshold();
  }

  return false;
}

NativeCodeCacheEntryPoint SuperBlock::CompileBlock(const uint32 address, NativeCodeCache &codeCache, bool &bError)
{
  const NativeCodeCacheEntryPoint entryPoint = (NativeCodeCacheEntryPoint)codeCache.GetEmitPointer();
  // Both kinds of block are written straight into the code buffer.
  const NativeCodeCache::WriteScope writeScope(codeCache);
  bCanEmitNativeCode = true;
  bool bContainsBranch = false;

  bError = false;
  constants.bConstantPropagated = false;

  //Step 1, fetch the block (or superblock)
  //int32 fetchSuperBlockResult; //!! never used
  if((/*fetchSuperBlockResult =*/ FetchSuperBlock(address,bContainsBranch)) <= 0)
  {
    //For whatever reason, no entries were added to the instruction list.  This is most likely due to the first instruction candidate being
    //a delayed branch followed by an instruction that cannot be compiled in a delay slot such as a control register memory operation or
    //another branch instruction.  In such cases, CompileBlock returns a negative result and the caller should assume the packet needs to
    //be interpreted.

    bError = true;
    return (NativeCodeCacheEntryPoint)-1;
  }

  if(codeCache.GetAvailableCodeBufferSize() <= (numInstructions * sizeof(Nuance)))
  {
    //Not enough room, or too close for comfort: return false to indicate cache should be
    //flushed and compile request reissued

    //Note that this check only works for code blocks being emitted as Nuances.  In this case,
    //the required size will always be less than or equal to the number of Nuances in the 
    //SuperBlock multiplied by the number of fields per Nuance multiplied by the number of
    //bytes per field.  In all but the most trivial cases, if there is enough room to emit
    //native code for a block, there will also be enough room to emit the Nuances directly.
    //This means that this check wont cause many early failures when compiling
    //to native code.  Native code emission will still require a more robust check at the
    //end of the emit phase

    return (NativeCodeCacheEntryPoint)0;
  }

#ifdef USE_A64_JIT
  // On Arm64 a block is native or it is not a block: one that cannot be emitted
  // natively is left to the interpreter, packet by packet, rather than turned
  // into an IL block (see CompilerOptions::CanCompile).
  if(!bCanEmitNativeCode)
  {
    A64_NoteBlock(A64_EMIT_UNSUPPORTED, "packet not native-compilable");
    bError = true;
    return (NativeCodeCacheEntryPoint)-1;
  }
  a64EmitFailure = A64_EMIT_OK;
#endif

  UpdateDependencyInfo();

  if(!COMPILE_SINGLE_PACKET)
  {
    if(nuonEnv.compilerOptions.bConstantPropagation)
    {
      //Step 2, perform constant propagation
      PerformConstantPropagation();
      UpdateDependencyInfo();
    }

    if(nuonEnv.compilerOptions.bDeadCodeElimination)
    {
      //Step 3, perform dead code elimination
      PerformDeadCodeElimination();
      UpdateDependencyInfo();
    }
  }

  //Step 4, emit native code or IL nodes based on compile type and
  //update code cache entry fields appropriately
  if(!EmitCodeBlock(codeCache, bContainsBranch))
  {
#ifdef USE_A64_JIT
    if(a64EmitFailure)
    {
      bError = true;
      return (NativeCodeCacheEntryPoint)((a64EmitFailure == A64_EMIT_NO_ROOM) ? 0 : -1);
    }
#endif
    return entryPoint;
  }
  else
  {
    bError = true;
    return (NativeCodeCacheEntryPoint)0;
  }
}

void SuperBlock::PerformConstantPropagation()
{
  constants.ClearConstants();
  constants.FirstInstruction(instructions);
  for(uint32 i = numInstructions; i > 0; i--)
  {     
    constants.PropagateConstants();
    constants.NextInstruction();
  }
}

#ifdef ENABLE_EMULATION_MESSAGEBOXES
void SuperBlock::PrintBlockToFile(SuperBlockCompileType compileType, uint32 size)
{
  if(blockFile == nullptr)
  {
    char fileStr[128];
    sprintf_s(fileStr,sizeof(fileStr),"SuperBlocks%li.txt",pMPE->mpeIndex);
    if (fopen_s(&blockFile, fileStr, "w") != 0)
    {
        blockFile = nullptr;
        return;
    }
  }

  InstructionEntry *pCurrentInstruction = instructions;

  //fprintf(blockFile,"***\n");
  fprintf(blockFile,"****************************************\n");
  fprintf(blockFile,"Virtual Address: $%8lx\n",startAddress);
  fprintf(blockFile,"Constants Propagated: %s\n",constants.bConstantPropagated ? "TRUE" : "FALSE");
  fprintf(blockFile,"Instruction Count: %li\n",numInstructions);
  fprintf(blockFile,"Packet Count: %li\n",packetsProcessed);
  fprintf(blockFile,"Code Size: %u bytes\n",size);
  fprintf(blockFile,"Code Cache Usage: %u bytes\n",pMPE->nativeCodeCache.GetUsedCodeBufferSize());
  if(compileType == SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_IL_SINGLE)
  {
    fprintf(blockFile,"Compile Type: IL single\n\n");
  }
  else if(compileType == SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_IL_BLOCK)
  {
    fprintf(blockFile,"Compile Type: IL block\n\n");
  }
  else if(compileType == SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_NATIVE_CODE_BLOCK)
  {
    fprintf(blockFile,"Compile Type: Native block\n\n");
  }
  else
  {
    fprintf(blockFile,"Compile Type: Unknown\n\n");
  }

  if(numInstructions > 0)
  {
    for(uint32 j = numInstructions; j > 0; j--)
    {
      uint32 handler = (uint32_t)pCurrentInstruction->instruction.fields[0];
      if((handler == Handler_PacketEnd) && (pCurrentInstruction->packet->flags & SUPERBLOCKINFO_CHECK_ECUSKIPCOUNTER))
      {
        handler = Handler_CheckECUSkipCounter;
      }
      if(pCurrentInstruction->flags & SUPERBLOCKINFO_DEAD)
      {
        fprintf(blockFile,"*DEAD*: ");
      }
      char tempStr[2048];
      (printHandlers[handler])(tempStr, sizeof(tempStr), pCurrentInstruction->instruction, false);
      fprintf(blockFile,"%s ",tempStr);

      if(!(pCurrentInstruction->flags & (SUPERBLOCKINFO_PACKETSTART | SUPERBLOCKINFO_PACKETEND)))
      //if(0)
      {
        fprintf(blockFile,"(ScalarInDep: $%8.8X, MiscInDep: $%8.8X, ScalarOutDep: $%8.8X, MiscOutDep: $%8.8X, ",
          pCurrentInstruction->scalarInputDependencies,pCurrentInstruction->miscInputDependencies,
          pCurrentInstruction->scalarOutputDependencies,pCurrentInstruction->miscOutputDependencies);

        GetIFlagsString(tempStr, sizeof(tempStr), pCurrentInstruction->miscInputDependencies);

        fprintf(blockFile,"FlagsInDep: %s ",tempStr);

        GetIFlagsString(tempStr, sizeof(tempStr), pCurrentInstruction->miscOutputDependencies);

        fprintf(blockFile,"FlagsOutDep: %s)\n",tempStr);
      }
      else if(pCurrentInstruction->flags & SUPERBLOCKINFO_PACKETSTART)
      {
        if(pCurrentInstruction->packet->flags & SUPERBLOCKINFO_NONATIVECOMPILE)
        {
          fprintf(blockFile,"(IL) ");
        }
        else
        {
          fprintf(blockFile,"(NATIVE) ");
        }

        if(pCurrentInstruction->flags & PACKETINFO_DEPENDENCY_PRESENT)
        {
          fprintf(blockFile,"(DEPENDENCY_PRESENT)");        
        }
        
        fprintf(blockFile,"\n");
      }
      else
      {
        fprintf(blockFile,"\n");
      }
      
      pCurrentInstruction++;
    }
    fprintf(blockFile,"\n");
  }
  else
  {
    fprintf(blockFile,"EMPTY BLOCK\n\n");  
  }
  fprintf(blockFile,"Next Virtual Address: $%8lx\n",exitAddress);
  fprintf(blockFile,"Next Delay Counter: $%lx\n",nextDelayCounter);
  //fprintf(blockFile,"***\n\n");
  fprintf(blockFile,"****************************************\n\n");
  fflush(blockFile);
}
#endif

void SuperBlock::AddPacketToList(const InstructionCacheEntry &packet, const uint32 index)
{
  packets[index].pcexec = packet.pcexec;
  packets[index].pcroute = packet.pcroute;
  //packets[index].pcfetchnext = packet.pcfetchnext;
  //packets[index].instructionCount = packet.nuanceCount; 
  packets[index].flags = packet.packetInfo;

  uint32 comboScalarInDep = 0;
  uint32 comboMiscInDep = 0;
  uint32 comboScalarOutDep = packet.nuanceCount > 0 ? packet.scalarOutputDependencies[0] : 0;
  uint32 comboMiscOutDep = packet.nuanceCount > 0 ? packet.miscOutputDependencies[0] : 0;

  for(uint32 i = 1; i < packet.nuanceCount; i++)
  {
    comboScalarInDep |= (packet.scalarInputDependencies[i] & comboScalarOutDep);
    comboMiscInDep |= (packet.miscInputDependencies[i] & comboMiscOutDep);
    comboScalarOutDep |= packet.scalarOutputDependencies[i];
    comboMiscOutDep |= packet.miscOutputDependencies[i];
  }

  packets[index].comboMiscInputDependencies = comboMiscInDep;
  packets[index].comboScalarInputDependencies = comboScalarInDep;
  packets[index].comboMiscOutputDependencies = comboMiscOutDep;
  packets[index].comboScalarOutputDependencies = comboScalarOutDep;
}

bool SuperBlock::AddInstructionsToList(InstructionCacheEntry &packet, PacketEntry * const pPacketEntry, const uint32 index, const bool bExplicitNOP)
{
  uint32 nuanceBase = 0;
  InstructionEntry *pCurrentInstruction = &instructions[index];
  bool bPacketAllowsNativeCode = true;

  pCurrentInstruction->instruction.fields[0] = Handler_PacketStart;
  pCurrentInstruction->instruction.fields[1] = pPacketEntry->pcexec;
  pCurrentInstruction->instruction.fields[2] = (size_t)pPacketEntry;
  pCurrentInstruction->packet = pPacketEntry;
  pCurrentInstruction->scalarInputDependencies = pPacketEntry->comboScalarInputDependencies;
  pCurrentInstruction->miscInputDependencies = pPacketEntry->comboMiscInputDependencies;
  pCurrentInstruction->scalarOutputDependencies = pPacketEntry->comboScalarOutputDependencies;
  pCurrentInstruction->miscOutputDependencies = pPacketEntry->comboMiscOutputDependencies;
  pCurrentInstruction->flags = pPacketEntry->flags | SUPERBLOCKINFO_PACKETSTART | SUPERBLOCKINFO_LOCKED;
  pCurrentInstruction++;

  if(bExplicitNOP && (packet.nuanceCount == 0))
  {
    packet.nuanceCount = 1;
    ((Nuance &)(packet.nuances[nuanceBase])).fields[0] = Handler_ECU_NOP;
  }

  for(uint32 i = 0; i < packet.nuanceCount; i++)
  {
    for(uint32 j = 0; j < FIELDS_PER_NUANCE; j++)
    {
      pCurrentInstruction->instruction.fields[j] = ((Nuance &)(packet.nuances[nuanceBase])).fields[j];
    }

    if(((Nuance &)(packet.nuances[nuanceBase])).fields[FIELD_MEM_HANDLER] == Handler_LoadScalarControlRegisterAbsolute)
    {
      //Check for ld_s pcexec, Sk and replace it with mv_s <pcroute>, Sk: some programs read from pcexec
      //which has been updated to point to the next packet prior to execution.  That is, when pcexec is
      //read in packet N, the result is always the address of packet N+1
      if(((Nuance &)(packet.nuances[nuanceBase])).fields[FIELD_MEM_FROM] == 0x20500070)
      {
        pCurrentInstruction->instruction.fields[FIELD_MEM_HANDLER] = Handler_MV_SImmediate;
        pCurrentInstruction->instruction.fields[FIELD_MEM_FROM] = pPacketEntry->pcroute;
      }
    }

    bPacketAllowsNativeCode = bPacketAllowsNativeCode && ((bool)emitHandlers[((Nuance &)(packet.nuances[nuanceBase])).fields[0]]);
    pCurrentInstruction->packet = pPacketEntry;
    pCurrentInstruction->scalarInputDependencies = packet.scalarInputDependencies[i];
    pCurrentInstruction->miscInputDependencies = packet.miscInputDependencies[i];
    pCurrentInstruction->scalarOutputDependencies = packet.scalarOutputDependencies[i];
    pCurrentInstruction->miscOutputDependencies = packet.miscOutputDependencies[i];
    pCurrentInstruction->flags = 0;
    nuanceBase += FIELDS_PER_NUANCE;
    pCurrentInstruction++;
  }
  
  pCurrentInstruction->instruction.fields[0] = Handler_PacketEnd;
  pCurrentInstruction->instruction.fields[1] = pPacketEntry->pcroute;
  pCurrentInstruction->instruction.fields[2] = (size_t)pPacketEntry;
  pCurrentInstruction->packet = pPacketEntry;
  pCurrentInstruction->scalarInputDependencies = 0;
  pCurrentInstruction->miscInputDependencies = 0;
  pCurrentInstruction->scalarOutputDependencies = 0;
  pCurrentInstruction->miscOutputDependencies = 0;
  pCurrentInstruction->flags = (SUPERBLOCKINFO_PACKETEND | SUPERBLOCKINFO_LOCKED);
  if(!bPacketAllowsNativeCode)
  {
    pPacketEntry->flags |= SUPERBLOCKINFO_NONATIVECOMPILE;
  }
  return bPacketAllowsNativeCode;
}

uint32 SuperBlock::PerformDeadCodeElimination()
{
  uint32 miscRegMask = 0, scalarRegMask = 0, scalarRegMaskNext = 0, miscRegMaskNext = 0;
  uint32 miscInDep = 0, scalarInDep = 0;

  //scalarRegMask and miscRegMask represent all registers which do not need to be 
  //output by the instruction being processed

  //scalarRegMaskNext and miscRegMaskNext work the same way except they aggregate the
  //mask values to be applied to the instructions in the next packet to be processed.  
  //These variables would not be needed on a single (instruction) issue architecture
  //but enclosing single instructions within packets does not add significant overhead
  //to the compilation process.

  uint32 numLive = 0;

  for(uint32 j = numInstructions; j > 0; j--)
  {
    const uint32 i = j-1;
    const uint32 flags = instructions[i].flags;

    if(!(flags & SUPERBLOCKINFO_DEAD))
    {
      numLive++;

      if(!(flags & (SUPERBLOCKINFO_PACKETSTART | SUPERBLOCKINFO_PACKETEND)))
      {
        const bool bLocked = flags & SUPERBLOCKINFO_LOCKED;
        if(!bLocked)
        {
          //Remove output dependencies which are not used as inputs prior to being modified
          instructions[i].scalarOutputDependencies &= ~scalarRegMask;
          instructions[i].miscOutputDependencies &= ~miscRegMask;
        }

        const uint32 scalarOutDep = instructions[i].scalarOutputDependencies;
        const uint32 miscOutDep = instructions[i].miscOutputDependencies;

        //Keep a running total of all input dependencies for this packet
        scalarInDep |= instructions[i].scalarInputDependencies;
        miscInDep |= (instructions[i].miscInputDependencies & DEPENDENCY_MASK_ALLMISC_NON_MEM);

        //Add all registers which are modified by this instruction.
        //Note: DEPENDENCY_MASK_MEM_STORE/MEM_LOAD are side-effect markers, not
        //register writes - they must not enter miscRegMaskNext, otherwise the
        //strip step above would clear them from earlier stores' output deps and
        //those stores would (incorrectly) become eligible for elimination.
        //(MEM bits are also masked out of miscInDep above for the same reason:
        // they never get "consumed" in the register-liveness sense)
        scalarRegMaskNext |= scalarOutDep;
        miscRegMaskNext |= (miscOutDep & ~(DEPENDENCY_MASK_MEM_STORE | DEPENDENCY_MASK_MEM_LOAD));

        //Remove all registers which are input dependencies of this packet
        scalarRegMaskNext &= ~scalarInDep;
        miscRegMaskNext &= ~miscInDep;

        if(!bLocked && !(scalarOutDep | miscOutDep))
        {
          //If there are no output dependencies then the current instruction can be eliminated.
          //Locked instructions must not be eliminated (e.g. memory stores to control registers)
          numLive--;
          instructions[i].flags |= SUPERBLOCKINFO_DEAD;
        }
      }
      else if(flags & SUPERBLOCKINFO_PACKETEND)
      {
        if(flags & SUPERBLOCKINFO_SYNC)
        {
          //When the sync flag is set, the register masks are reset so that all output dependencies are preserved.  
          //This is primarily used when allowing superblocks to contain multiple conditional branches.
          scalarRegMask = 0;
          miscRegMask = 0;
        }
        else
        {
          //Grab the dependency information collected from the previously processed packet
          scalarRegMask = scalarRegMaskNext;
          miscRegMask = miscRegMaskNext;
        }

        scalarInDep = 0;
        miscInDep = 0;
        //The initial state of the the masks for the packet above the current one should be the same as the initial state for the current
        //packet.  This is because the masks indicate which dependencies a packet does not need to update: assuming the current packet is empty
        //then the dependencies haven't changed.

        scalarRegMaskNext = scalarRegMask;
        miscRegMaskNext = miscRegMask;
      }
    }
  }

  return numLive;
}

void SuperBlock::UpdateDependencyInfo()
{
  uint32 miscInDep = 0, miscOutDep = 0, scalarInDep = 0, scalarOutDep = 0, miscOpDep = 0, scalarOpDep = 0;

  InstructionEntry *pCurrentInstruction = instructions;
  InstructionEntry *pCurrentPacket = pCurrentInstruction; //!! only inited to this for paranoia reasons
  for(uint32 j = numInstructions; j > 0; j--)
  {
    const uint32 flags = pCurrentInstruction->flags;
    if(!(flags & SUPERBLOCKINFO_DEAD))
    {
      if(!(flags & (SUPERBLOCKINFO_PACKETSTART | SUPERBLOCKINFO_PACKETEND)))
      {
        //Set flags for dependencies of the current instruction where the
        //input registers were output dependencies of previous instructions in
        //the packet
        scalarOpDep |= (pCurrentInstruction->scalarInputDependencies & scalarOutDep);
        miscOpDep |= (pCurrentInstruction->miscInputDependencies & miscOutDep);
        
        //Add output dependencies of the current instruction to the 
        //aggregate output dependency flags
        scalarOutDep |= pCurrentInstruction->scalarOutputDependencies;
        miscOutDep |= pCurrentInstruction->miscOutputDependencies;
        
        //Aggregate input dependencies for the heck of it
        scalarInDep |= pCurrentInstruction->scalarInputDependencies;
        miscInDep |= pCurrentInstruction->miscInputDependencies;

        pCurrentPacket->packet->liveCount++;
      }
      else
      {
        if(flags & SUPERBLOCKINFO_PACKETSTART)
        {
          //Reset aggregate dependency flags and set the packet pointer to this PacketStart node
          scalarInDep = scalarOutDep = miscInDep = miscOutDep = scalarOpDep = miscOpDep = 0;
          pCurrentPacket = pCurrentInstruction;
          pCurrentPacket->packet->liveCount = 0;
        }
        else
        {
          //Now that the PacketEnd node was reached, store the aggregated packet
          //dependency information back to the last PacketStart node
          pCurrentPacket->scalarInputDependencies = scalarInDep;
          pCurrentPacket->scalarOutputDependencies = scalarOutDep;
          pCurrentPacket->miscInputDependencies = miscInDep;
          pCurrentPacket->miscOutputDependencies = miscOutDep;
          pCurrentPacket->scalarOpDependencies = scalarOpDep;
          pCurrentPacket->miscOpDependencies = miscOpDep;
          pCurrentPacket->flags &= (~PACKETINFO_DEPENDENCY_PRESENT);
          if(scalarOpDep | miscOpDep)
          {
            pCurrentPacket->flags |= PACKETINFO_DEPENDENCY_PRESENT;
          }
        }
      }
    }
    pCurrentInstruction++;
  }
}

// What keeps a delayed branch out of a native block when it turns up in one of
// the branch's two delay-slot packets: another branch, memory access through a
// register (which may turn out to be a control register), or anything marked
// never to be compiled. Control-register access by name used to be on this list
// as well. The registers with side effects are already marked never-compile by
// the decoder; what is left are plain loads and stores of machine state - the
// index and counter registers, the texture bases - which behave in a delay slot
// as they do anywhere else, and code like "bra le, ... / st_s #0, ru" in Tempest
// 3000's drawing loops was being interpreted on their account.
#define DELAY_SLOT_BLOCKERS (PACKETINFO_MEMORY_INDIRECT|PACKETINFO_ECU|PACKETINFO_NEVERCOMPILE)

#ifdef USE_A64_JIT
// What a packet in a delay slot (or after one) is, for the branches-in-slots
// shapes of FetchSuperBlock: 0 a packet with nothing in it that keeps a block
// from being compiled, 1 a ",nop" branch (only that), 2 a delayed conditional
// branch (only that), -1 anything else.
// Whether an instruction of the packet may leave the block before the packet has run: the
// loads and stores through a register, which leave when the address turns out to be in the
// control or tag windows (EmitMEM.cpp), and the loads of control registers the emitter has no
// code for. (Not every one of these is marked MEMORY_INDIRECT: only ld_s, st_s and st_v are.)
static bool A64PacketCanBail(const InstructionCacheEntry &packet)
{
  if(packet.packetInfo & (PACKETINFO_MEMORY_INDIRECT | PACKETINFO_MEMORY_IO))
    return true;
  for(uint32 i = 0; i < packet.nuanceCount; i++)
  {
    const uint32 handler = packet.handlers[i];
    if(handler == Handler_LoadScalarLinear || handler == Handler_StoreScalarLinear || handler == Handler_LoadVectorLinear || handler == Handler_StoreVectorLinear)
      return true;
  }
  return false;
}

static int A64ClassifySlotPacket(const InstructionCacheEntry &packet)
{
  const uint32 info = packet.packetInfo;
  if(info & PACKETINFO_BREAKPOINT)
    return -1;
  // Branches in slots are kept to the shapes whose counter has only the values the
  // dispatcher expects while the block runs: a packet that can leave the block mid-way is
  // not one of them (see A64Chain).
  if(A64PacketCanBail(packet))
    return -1;
  const uint32 blockers = info & DELAY_SLOT_BLOCKERS;
  if(!blockers)
    return 0;
  if(blockers != PACKETINFO_ECU)
    return -1;
  if(info & PACKETINFO_BRANCH_NOP)
    return 1;
  if((info & (PACKETINFO_BRANCH_CONDITIONAL | PACKETINFO_BRANCH_ALWAYS | PACKETINFO_BRANCH_NOP)) == PACKETINFO_BRANCH_CONDITIONAL)
    return 2;
  return -1;
}

// The code a taken branch is kept under in ecuSkipCounter while the block runs on
// to the end of that branch's delay slots: more than any value the counter has
// outside generated code (0 to 3), different for each of the three branches.
#define A64_CHAIN_CODE_BASE (8U)

bool SuperBlock::A64GuardFor(const uint32 pc, uint32 &notRun) const
{
  if(a64GuardedPacketPc && pc == a64GuardedPacketPc)
  {
    notRun = a64GuardedNotRun;
    return true;
  }
  for(uint32 i = 0; i < a64Chain.numGuarded; i++)
  {
    if(a64Chain.guardedPc[i] == pc)
    {
      notRun = a64Chain.guardedNotRun[i];
      return true;
    }
  }
  return false;
}

// What goes after the last instruction of a packet of a chain of branches in delay slots:
// first a branch the packet has just taken gets its code (it left ecuSkipCounter at 1,
// which only the first branch taken can do: the others are skipped while it is not 0), then
// the exit of every branch whose delay slots end here.
void SuperBlock::A64EmitChainPacketEnd(NativeCodeCache &codeCache, const uint32 pc)
{
  EmitterVariables * const vars = &codeCache.emitVars;
  const uintptr_t counter = (uintptr_t)&(vars->mpe->ecuSkipCounter);
  for(uint32 a = 0; a < a64Chain.numActions; a++)
  {
    const A64Chain::Action &action = a64Chain.actions[a];
    if(action.pc != pc)
      continue;
    if(action.postCode)
    {
      codeCache.patchMgr.Reset();
      codeCache.X86Emit_MOVMR(x86Reg::x86Reg_eax, counter);
      codeCache.X86Emit_CMPIR(1, x86Reg::x86Reg_eax);
      codeCache.X86Emit_JCC_Label(X86_CC_NZ, 0);
      codeCache.X86Emit_MOVIM((int32)action.postCode, x86MemPtr::x86MemPtr_dword, counter);
      codeCache.SetLabelPointer(0);
      codeCache.patchMgr.ApplyPatches();
    }
    for(uint32 e = 0; e < action.numExits; e++)
    {
      codeCache.patchMgr.Reset();
      codeCache.X86Emit_MOVMR(x86Reg::x86Reg_eax, counter);
      codeCache.X86Emit_CMPIR((intptr_t)action.exitCode[e], x86Reg::x86Reg_eax);
      codeCache.X86Emit_JCC_Label(X86_CC_NZ, 0);
      codeCache.X86Emit_MOVIM(1, x86MemPtr::x86MemPtr_dword, counter);
      vars->a64ExitNotRun = action.exitNotRun[e];
      Emit_ExitBlock(vars);
      vars->a64ExitNotRun = 0;
      codeCache.SetLabelPointer(0);
      codeCache.patchMgr.ApplyPatches();
    }
  }
}
#endif

int32 SuperBlock::FetchSuperBlock(uint32 packetAddress, bool &bContainsBranch)
{
  uint32 decodeOptions = (DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST | DECOMPRESS_OPTIONS_SCHEDULE_MEM_FIRST);
  bCanEmitNativeCode = ALLOW_NATIVE_CODE_EMIT;
#ifdef USE_A64_JIT
  bCanEmitNativeCode = bCanEmitNativeCode && pMPE->nativeCodeCache.IsExecutable();
#endif
  bool bFirstNonNOPReached = false;
  constexpr bool bForceILBlock = false; // forced to false for now, see disabled enablement/comments below

  bContainsBranch = false;
#ifdef USE_A64_JIT
  a64GuardedPacketPc = 0;
  a64GuardedNotRun = 0;
  a64SlotPc[0] = a64SlotPc[1] = 0;
  memset(&a64Chain, 0, sizeof(a64Chain));
#endif

  nextDelayCounter = 0;
  numPackets = 0;
  numInstructions = 0;

  startAddress = packetAddress;

  //If the starting address is in the imaginary overlay region (0x20308000,0x2FF07FFF), mask the ending address so that it is within
  //the real IRAM region of (20300000,20307FFF).  The starting address should not be modified as it is used as the lookup key.

  if((startAddress < MPE_DTAGS_BASE) && (startAddress >= (MPE_IRAM_BASE + MPE::overlayLengths[pMPE->mpeIndex])))
  {
    assert(MPE::overlayLengths[pMPE->mpeIndex] == 4096 || MPE::overlayLengths[pMPE->mpeIndex] == 8192); // if non-power of 2 (like Aries 3), adopt line below to % !!
    packetAddress = (packetAddress & (MPE::overlayLengths[pMPE->mpeIndex] - 1)) | MPE_IRAM_BASE;
  }

  exitAddress = packetAddress;

  packetsProcessed = 0;

  // MPE3 packet hack (bMPE3PacketHack, see CompilerOptions): MPE3's system-bus
  // code may(!) contain a tight cross-MPE handshake (e.g. T3K level select: the
  // dispatch/spin loop around the 0x8003DE40 completion mailbox) that may(!)
  // rely on per-packet interleaving with the sub-MPEs. The scheduler
  // (NuanceMain.cpp) runs one whole native block per MPE per round-robin step
  // (cycleCounter += numPackets), whereas the interpreter advances one packet
  // per step - so batching MPE3's handshake packets into a multi-packet native
  // block lets MPE3 run a whole block ahead atomically, the sub-MPEs never get
  // to update the mailbox at the expected point, and the handshake livelocks
  // (JIT-only hang; the interpreter, at one packet/step, is fine). The ALU ops
  // themselves were tested to be correct - this is most likely an interleaving-granularity issue, not a
  // codegen bug. Capping MPE3's system-bus blocks to a single packet restores
  // the per-packet yielding for that loop; the other/sub-MPEs and MPE3 IRAM/overlay (the
  // heavy DSP work) keep full-length blocks, so the perf cost should be minimal.
  //
  // To tailor this to T3K's needs, the checked address range can even be further reduced to the bare
  // minimum needed to just avoid the level select hang.
  const uint32 stHack = nuonEnv.compilerOptions.bMPE3PacketHack == 2 ? 0x80011B6CU : SYSTEM_BUS_BASE;
  const uint32 enHack = nuonEnv.compilerOptions.bMPE3PacketHack == 2 ? 0x80011F59U : (SYSTEM_BUS_BASE + SYSTEM_BUS_SIZE);
  const int32 maxPackets = (nuonEnv.compilerOptions.bMPE3PacketHack
                            && pMPE->mpeIndex == 3
                            && startAddress >= stHack
                            && startAddress < enHack)
                           ? 1 : MAX_SUPERBLOCK_PACKETS;

  int32 packetCounter = COMPILE_SINGLE_PACKET ? 1 : maxPackets;

  while(packetCounter > 0)
  {
    InstructionCacheEntry packet;
    packet.pcexec = packetAddress;

    pMPE->DecompressPacket((uint8 *)nuonEnv.GetPointerToMemory(pMPE->mpeIndex, packetAddress, false), packet, decodeOptions);
    packetAddress = packet.pcroute;

    packetsProcessed++;

    if(!(packet.packetInfo & PACKETINFO_NOP) && (packet.nuanceCount != 0))
    {
      //Packet is not a NOP nor is it a packet containing a single inhibited ECU instruction: 
      //check to see if it contains a breakpoint or is marked as non-compilable

      if(!((packet.packetInfo & (PACKETINFO_NEVERCOMPILE | PACKETINFO_BREAKPOINT))))
      {
        //Packet does not contain a NOP: add the packet to the packet list and add the instructions to the instruction list

        if(packet.packetInfo & (PACKETINFO_BRANCH_CONDITIONAL | PACKETINFO_BRANCH_ALWAYS | PACKETINFO_BRANCH_NOP))
        {
          //Packet contains a branch instruction.  Non-delayed branches are fine.  Delayed branches can only be compiled if
          //the delay slot packets do not contain additional branch instructions, indirect memory operations or direct memory
          //operations on the control registers.

          bContainsBranch = true;

          if(packet.packetInfo & PACKETINFO_BRANCH_ALWAYS)
            decodeOptions |= DECOMPRESS_OPTIONS_INHIBIT_ECU;

          /*if(!IsBranchConditionCompilable(startAddress, pMPE->mpeIndex, packet.ecuConditionCode))// || (numPackets != 0)) //!! enable?
          {
            //Packet contains non-compilable instruction: don't add it to the list and stop adding packets
            //Don't modify the current value of the delay counter
            exitAddress = packet.pcexec;
            packetsProcessed--;
            break;
          }*/

          if(!(packet.packetInfo & PACKETINFO_BRANCH_NOP))
          {
            InstructionCacheEntry packetDelaySlot1;
            //Delayed branch with explicit delay slot instructions
            packetDelaySlot1.pcexec = packetAddress;
            pMPE->DecompressPacket((uint8 *)nuonEnv.GetPointerToMemory(pMPE->mpeIndex, packetAddress, false), packetDelaySlot1, decodeOptions);
            packetAddress = packetDelaySlot1.pcroute;

            InstructionCacheEntry packetDelaySlot2;
            packetDelaySlot2.pcexec = packetAddress;
            pMPE->DecompressPacket((uint8 *)nuonEnv.GetPointerToMemory(pMPE->mpeIndex, packetAddress, false), packetDelaySlot2, decodeOptions);
            packetAddress = packetDelaySlot2.pcroute;

            // SUPERBLOCKINFO_CHECK_ECUSKIPCOUNTER is currently vestigial: nothing
            // ever reads it again. It may have been intended to drive per-packet skip-counter
            // checks in the native emitter (gating the 'if(vars->bCheckECUSkipCounter)'
            // blocks in EmitECU.cpp), but the native path now resolves the
            // delay-slot semantic via the dispatcher-side single decrement instead
            // (see EmitCodeBlock above). Kept as a hook in case the implementation changes
            packet.packetInfo |= SUPERBLOCKINFO_CHECK_ECUSKIPCOUNTER;
            packetDelaySlot1.packetInfo |= SUPERBLOCKINFO_CHECK_ECUSKIPCOUNTER;
            packetDelaySlot2.packetInfo |= SUPERBLOCKINFO_CHECK_ECUSKIPCOUNTER;

            uint32 slotBlockers = (packetDelaySlot1.packetInfo | packetDelaySlot2.packetInfo) & DELAY_SLOT_BLOCKERS;
#ifdef USE_A64_JIT
            // A conditional branch whose second delay slot holds a ",nop"
            // branch - "bra lt, A / ... / bra le, B, nop" is how Tempest 3000
            // writes its three-way tests. If the first branch is taken the
            // second is not evaluated; otherwise it is an ordinary branch at
            // the end of the block. The emitters have a run-time check of
            // ecuSkipCounter for exactly this (bCheckECUSkipCounter), so the
            // three packets can be one native block. The second branch must be
            // the ",nop" kind: a delayed one would need its own delay slots,
            // which lie outside the block.
            if(a64CompileSlotBranches && bCanEmitNativeCode
              && ((packet.packetInfo & (PACKETINFO_BRANCH_CONDITIONAL | PACKETINFO_BRANCH_ALWAYS)) == PACKETINFO_BRANCH_CONDITIONAL)
              && !(packetDelaySlot1.packetInfo & DELAY_SLOT_BLOCKERS)
              && ((packetDelaySlot2.packetInfo & DELAY_SLOT_BLOCKERS) == PACKETINFO_ECU)
              && (packetDelaySlot2.packetInfo & PACKETINFO_BRANCH_NOP))
            {
              slotBlockers = 0;
              a64GuardedPacketPc = packetDelaySlot2.pcexec;
              a64GuardedNotRun = 0;
            }
            // The same for a ",nop" branch in the FIRST delay slot (S1.2 of
            // docs/speed-plan.md): "bra gt, A / bra B, nop / <plain packet>". If
            // the first branch is taken the second is not evaluated, as before;
            // otherwise the second is an ordinary non-delayed branch and, when
            // it is taken, the block ends there: Emit_ExitBlock leaves with
            // pcfetchnext set and ecuSkipCounter at 1, so the second delay slot
            // is not run, exactly as the interpreter leaves it unrun. Unlike in
            // the second slot there is a packet after the branch inside the
            // block, so what dead-code elimination may do needs care (see the
            // SYNC mark below). Only this shape: the second slot must be free of
            // blockers, so no second guarded packet is needed, and the inner
            // branch must be the ",nop" kind (a delayed one would need delay
            // slots of its own, which lie outside the block: S1.3).
            bool bSlot1Guarded = false;
            bool bChain = false, bChainNeed3 = false, bChainNeed4 = false;
            InstructionCacheEntry packetChain3, packetChain4;
            if(!a64GuardedPacketPc && a64CompileSlotBranches && bCanEmitNativeCode
              && ((packet.packetInfo & (PACKETINFO_BRANCH_CONDITIONAL | PACKETINFO_BRANCH_ALWAYS)) == PACKETINFO_BRANCH_CONDITIONAL)
              && ((packetDelaySlot1.packetInfo & DELAY_SLOT_BLOCKERS) == PACKETINFO_ECU)
              && (packetDelaySlot1.packetInfo & PACKETINFO_BRANCH_NOP)
              && !(packetDelaySlot2.packetInfo & DELAY_SLOT_BLOCKERS))
            {
              slotBlockers = 0;
              bSlot1Guarded = true;
              a64GuardedPacketPc = packetDelaySlot1.pcexec;
              a64GuardedNotRun = 1; // the second slot does not run when the branch is taken
            }

            // Branches in both delay slots, and delayed branches in the slots (S1.3 of
            // docs/speed-plan.md): "bra A / bra B / bra C / bra D, nop / <plain>" is how Tempest
            // 3000 writes its chains of compares. What the interpreter does, with the counter
            // ecuSkipCounter that a taken branch sets to 3 and every packet takes one off: a
            // branch is evaluated only while the counter is 0, and a taken branch lets the
            // two packets after it run, without their branches, and goes on at its target; a
            // taken ",nop" branch goes on at its target at once. So the first branch taken decides
            // where the block ends: the outer branch after its slot 2, a delayed branch in
            // slot 1 after the packet that follows slot 2 (P3), one in slot 2 after the one
            // after that (P4), a ",nop" branch at once. P3 and P4 must be there for the block
            // to be able to end where the interpreter would: P3 plain or a ",nop" branch
            // (which is evaluated only if no earlier branch was taken, as ever), P4 plain; if
            // none of the branches is taken the block runs to the end of P3 or P4 and goes on
            // from there. The emitters already skip a branch when ecuSkipCounter is not 0
            // (bCheckECUSkipCounter; set here for every branch in a slot or after them) and a
            // taken one leaves it at 1 with pcfetchnext set; what is added is that the block
            // runs on past the branch to where its delay slots end, and leaves there: the
            // counter is kept as a code of the branch while it does (see A64Chain), because
            // "taken" alone does not say which branch it was and so where the block ends.
            // Register-indirect memory access in a delay slot (S1.1 of docs/speed-plan.md): ld_s,
            // st_s and st_v through a register leave the block when the address is in the
            // control or tag windows and the interpreter runs that packet. What was holding
            // these packets out of blocks was that this left the branch resolved too soon
            // (ecuSkipCounter at 1, as the block leaves it for the dispatcher to take one off
            // and go to pcfetchnext, with the slot packets still to run); EmitCodeBlock now
            // leaves it pending for as many packets as are still to run (a64SlotPc,
            // EmitterVariables::a64ExitSlotBump), which is how the interpreter has it. Only
            // that blocker: no ECU instruction and nothing never to be compiled in either slot.
            bool bSlotMemory = false;
            if(slotBlockers == PACKETINFO_MEMORY_INDIRECT && a64CompileSlotMemory && bCanEmitNativeCode
              && !((packetDelaySlot1.packetInfo | packetDelaySlot2.packetInfo) & PACKETINFO_BREAKPOINT))
            {
              slotBlockers = 0;
              bSlotMemory = true;
            }

            if(slotBlockers && !a64GuardedPacketPc && a64CompileSlotBranches && a64CompileNested && bCanEmitNativeCode
              && packetCounter >= 4 // room for P3 and P4 in the lists, which have two packets to spare
              && ((packet.packetInfo & (PACKETINFO_BRANCH_CONDITIONAL | PACKETINFO_BRANCH_ALWAYS)) == PACKETINFO_BRANCH_CONDITIONAL))
            {
              const int kind1 = A64ClassifySlotPacket(packetDelaySlot1);
              const int kind2 = A64ClassifySlotPacket(packetDelaySlot2);
              if(kind1 >= 0 && kind2 >= 0 && (kind1 != 0 || kind2 != 0))
              {
                const bool bNeed3 = (kind1 == 2) || (kind2 == 2);
                const bool bNeed4 = (kind2 == 2);
                int kind3 = 0;
                bool bOk = true;
                if(bNeed3)
                {
                  packetChain3.pcexec = packetAddress;
                  pMPE->DecompressPacket((uint8 *)nuonEnv.GetPointerToMemory(pMPE->mpeIndex, packetAddress, false), packetChain3, decodeOptions);
                  kind3 = A64ClassifySlotPacket(packetChain3);
                  bOk = (kind3 == 0) || (kind3 == 1);
                  if(bOk && bNeed4)
                  {
                    packetChain4.pcexec = packetChain3.pcroute;
                    pMPE->DecompressPacket((uint8 *)nuonEnv.GetPointerToMemory(pMPE->mpeIndex, packetChain3.pcroute, false), packetChain4, decodeOptions);
                    bOk = (A64ClassifySlotPacket(packetChain4) == 0);
                  }
                }
                if(bOk)
                {
                  bChain = true;
                  bChainNeed3 = bNeed3;
                  bChainNeed4 = bNeed4;
                  slotBlockers = 0;

                  // Positions: 0 the outer branch, 1 and 2 its slots, 3 and 4 the packets after them.
                  const uint32 last = bNeed4 ? 4 : bNeed3 ? 3 : 2;
                  const int kinds[5] = { 2, kind1, kind2, kind3, 0 };
                  const InstructionCacheEntry * const entries[5] = { &packet, &packetDelaySlot1, &packetDelaySlot2, &packetChain3, &packetChain4 };
                  bool listed[5];
                  for(uint32 q = 0; q < 5; q++)
                    listed[q] = (q <= last) && (q == 0 || (!(entries[q]->packetInfo & PACKETINFO_NOP) && entries[q]->nuanceCount != 0));
                  // (positions after 'last' were not decoded and are not looked at)
                  for(uint32 q = 1; q <= last && q <= 3; q++)
                  {
                    if(kinds[q] != 0)
                    {
                      a64Chain.guardedPc[a64Chain.numGuarded] = entries[q]->pcexec;
                      a64Chain.guardedNotRun[a64Chain.numGuarded] = (kinds[q] == 1) ? (last - q) : 0;
                      a64Chain.numGuarded++;
                    }
                  }
                  if(kind1 == 2 || kind2 == 2)
                  {
                    // Delayed branches in the slots: every delayed branch of the chain, the
                    // outer one too, takes a code, and leaves the block where its slots end
                    // (unless that is the end of the block).
                    a64Chain.bNormalise = true;
                    A64Chain::Action actions[5];
                    memset(actions, 0, sizeof(actions));
                    for(uint32 q = 0; q <= last; q++)
                      actions[q].pc = entries[q]->pcexec;
                    for(uint32 q = 0; q <= 2; q++)
                    {
                      if(kinds[q] != 2)
                        continue;
                      actions[q].postCode = A64_CHAIN_CODE_BASE + q;
                      const uint32 ends = q + 2;
                      if(ends < last)
                      {
                        // At the last listed packet up to the one the slots end with (a packet
                        // that is only a no-op is not in the block).
                        uint32 at = ends;
                        while(!listed[at])
                          at--;
                        A64Chain::Action &action = actions[at];
                        action.exitCode[action.numExits] = A64_CHAIN_CODE_BASE + q;
                        action.exitNotRun[action.numExits] = last - ends;
                        action.numExits++;
                      }
                    }
                    for(uint32 q = 0; q <= last; q++)
                    {
                      if(listed[q] && (actions[q].postCode || actions[q].numExits))
                        a64Chain.actions[a64Chain.numActions++] = actions[q];
                    }
                  }
                }
              }
            }
#endif
            if(slotBlockers)
            {
              if(bFirstNonNOPReached)
              {
                //Packet contains non-compilable instruction: don't add it to the list and stop adding packets
                //Don't modify the current value of the delay counter: Block has prior content, so bail and leave the branch for the next fetch
                exitAddress = packet.pcexec;
                packetsProcessed--;
                break;
              }

              // Empty block + uncompilable delay slots: would downgrade to an IL block so
              // the branch + delay slots get compiled together, rather than interpreted packet-by-packet.
              // Disabled for now: T3K's (at least) first level shows flickering
              // and artifacts if enabled. With the assignment commented out, bForceILBlock
              // stays false and the 'else' branch below bails to the interpreter
              // (keeping the IL-downgrade wiring intact for potential future re-enablement)
              //bForceILBlock = true;
#ifdef USE_A64_JIT
              {
                extern void libretro_log_info(const char* text);
                static int shown = 0;
                static const bool bShow = getenv("NUANCE_A64_SHOW_BLOCKERS") != nullptr;
                if(bShow && shown < 400)
                {
                  shown++;
                  char line[256];
                  snprintf(line, sizeof(line), "blocker: MPE%u %08X slot1 %s%s%s%s slot2 %s%s%s%s", pMPE->mpeIndex, packet.pcexec,
                    (packetDelaySlot1.packetInfo & PACKETINFO_ECU) ? "ecu " : "", (packetDelaySlot1.packetInfo & PACKETINFO_MEMORY_INDIRECT) ? "indirect " : "", (packetDelaySlot1.packetInfo & PACKETINFO_NEVERCOMPILE) ? "never " : "", (packetDelaySlot1.packetInfo & PACKETINFO_BRANCH_NOP) ? "(nop-branch) " : "",
                    (packetDelaySlot2.packetInfo & PACKETINFO_ECU) ? "ecu " : "", (packetDelaySlot2.packetInfo & PACKETINFO_MEMORY_INDIRECT) ? "indirect " : "", (packetDelaySlot2.packetInfo & PACKETINFO_NEVERCOMPILE) ? "never " : "", (packetDelaySlot2.packetInfo & PACKETINFO_BRANCH_NOP) ? "(nop-branch) " : "");
                  libretro_log_info(line);
                }
              }
#endif
            }
 
            if(!slotBlockers || bForceILBlock)
            {
              {
              AddPacketToList(packet,numPackets);
              const bool bPacketAllowsNativeCode = AddInstructionsToList(packet,&packets[numPackets],numInstructions,false);
              bCanEmitNativeCode = bCanEmitNativeCode && bPacketAllowsNativeCode;
              numInstructions += (packet.nuanceCount + 2);
              numPackets++;
#ifdef USE_A64_JIT
              // A slot packet that leaves the block exposes what the packets before it did:
              // see the SYNC mark after the first slot.
              if(bSlotMemory)
                instructions[numInstructions - 1].flags |= SUPERBLOCKINFO_SYNC;
#endif
              }
              packetCounter--;

              // Delay-slot packets are added unconditionally to a block that will be
              // an IL block (IL-downgrade mode, no native emitter, or a packet without
              // a native emit handler), even if NOP, so their PACKETEND nodes drive the
              // IL path's Handler_CheckECUSkipCounter decrements at the right cadence.
              // Without a NOP delay slot the IL block ends with ecuSkipCounter still 1
              // and the packet after the block runs before the branch is taken.
              // The block ends with this branch, so whether it will be native is known
              // here; a native block resolves the branch after the block and needs no NOPs
              const bool bAddNOPDelaySlots = bForceILBlock || !bCanEmitNativeCode ||
                !PacketAllowsNativeCode(packetDelaySlot1) || !PacketAllowsNativeCode(packetDelaySlot2);
              if((!(packetDelaySlot1.packetInfo & PACKETINFO_NOP) && (packetDelaySlot1.nuanceCount != 0)) || bAddNOPDelaySlots)
              {
#ifdef USE_A64_JIT
                if(!bChain)
                  a64SlotPc[0] = packetDelaySlot1.pcexec;
#endif
                AddPacketToList(packetDelaySlot1,numPackets);              
                const bool bPacketAllowsNativeCode = AddInstructionsToList(packetDelaySlot1,&packets[numPackets],numInstructions,bAddNOPDelaySlots);
                bCanEmitNativeCode = bCanEmitNativeCode && bPacketAllowsNativeCode;
                numInstructions += (packetDelaySlot1.nuanceCount + 2);
                numPackets++;
#ifdef USE_A64_JIT
                // The guarded ",nop" branch can leave the block here, with the
                // second delay slot unrun. Dead-code elimination works backwards
                // and drops a write that a later packet overwrites before it is
                // read; with an exit in between, that write is live on the exit
                // path. SYNC on this packet's PACKETEND resets what the later
                // packets are allowed to kill (the same mark the end of every
                // block carries), so nothing written up to and including this
                // packet is removed on account of the second delay slot.
                if(bSlot1Guarded || bChain || bSlotMemory)
                  instructions[numInstructions - 1].flags |= SUPERBLOCKINFO_SYNC;
#endif
              }
              packetCounter--;

              if((!(packetDelaySlot2.packetInfo & PACKETINFO_NOP) && (packetDelaySlot2.nuanceCount != 0)) || bAddNOPDelaySlots)
              {
#ifdef USE_A64_JIT
                if(!bChain)
                  a64SlotPc[1] = packetDelaySlot2.pcexec;
#endif
                AddPacketToList(packetDelaySlot2,numPackets);              
                const bool bPacketAllowsNativeCode = AddInstructionsToList(packetDelaySlot2,&packets[numPackets],numInstructions,bAddNOPDelaySlots);
                bCanEmitNativeCode = bCanEmitNativeCode && bPacketAllowsNativeCode;
                numInstructions += (packetDelaySlot2.nuanceCount + 2);
                numPackets++;
#ifdef USE_A64_JIT
                // As for the first slot: with branches that can leave the block before
                // the end, writes up to here must stay (see the SYNC mark above).
                if(bChain && bChainNeed3)
                  instructions[numInstructions - 1].flags |= SUPERBLOCKINFO_SYNC;
#endif
              }
              packetCounter--;

              packetsProcessed += 2;
#ifdef USE_A64_JIT
              if(bChain && bChainNeed3)
              {
                // P3 and P4, the packets after the slots: see the shape above.
                for(int extra = 0; extra < (bChainNeed4 ? 2 : 1); extra++)
                {
                  InstructionCacheEntry &packetExtra = extra ? packetChain4 : packetChain3;
                  if(!(packetExtra.packetInfo & PACKETINFO_NOP) && (packetExtra.nuanceCount != 0))
                  {
                    AddPacketToList(packetExtra,numPackets);
                    const bool bPacketAllowsNativeCode = AddInstructionsToList(packetExtra,&packets[numPackets],numInstructions,false);
                    bCanEmitNativeCode = bCanEmitNativeCode && bPacketAllowsNativeCode;
                    numInstructions += (packetExtra.nuanceCount + 2);
                    numPackets++;
                    if(bChainNeed4 && !extra)
                      instructions[numInstructions - 1].flags |= SUPERBLOCKINFO_SYNC;
                  }
                  packetCounter--;
                  packetsProcessed++;
                }
              }
#endif
              packetCounter = 0; //!! ?? never used again anyway

              exitAddress = packetDelaySlot2.pcroute;
#ifdef USE_A64_JIT
              if(bChain && bChainNeed3)
                exitAddress = bChainNeed4 ? packetChain4.pcroute : packetChain3.pcroute;
#endif
              // IL downgrade: forbid native compile so the IL block path is used.
              // The IL path's per-PACKETEND Handler_CheckECUSkipCounter is required
              // to drive the delay-slot timing for the embedded branch
              if(bForceILBlock)
                bCanEmitNativeCode = false;
              break;
            }
            else
            {
              //Packet contains non-compilable instruction: don't add it to the list and stop adding packets
              //Don't modify the current value of the delay counter
              exitAddress = packet.pcexec;
              packetsProcessed--;
              break;
            }
          }
          else
          {
            //Delayed branch with implicit NOP
            AddPacketToList(packet,numPackets);
            const bool bPacketAllowsNativeCode = AddInstructionsToList(packet,&packets[numPackets],numInstructions,false);
            bCanEmitNativeCode = bCanEmitNativeCode && bPacketAllowsNativeCode;
            //Increment numInstructions by nuance count and add two to account for PacketStart and PacketEnd
            numInstructions += (packet.nuanceCount + 2);
            //Increment packet count
            numPackets++;
            packetCounter--;
            //Update the exit address
            exitAddress = packet.pcroute;
            break;
          }
        }

        bFirstNonNOPReached = true;

        AddPacketToList(packet,numPackets);
        const bool bPacketAllowsNativeCode = AddInstructionsToList(packet,&packets[numPackets],numInstructions,false);
        bCanEmitNativeCode = bCanEmitNativeCode && bPacketAllowsNativeCode;
        //Increment numInstructions by nuance count and add two to account for PacketStart and PacketEnd
        numInstructions += (packet.nuanceCount + 2);
        //Increment packet count
        numPackets++;
        packetCounter--;
        //Update the exit address
        exitAddress = packet.pcroute;
      }
      else
      {
        //Packet contains non-compilable instruction: don't add it to the list and stop adding packets
        //Don't modify the current value of the delay counter
        exitAddress = packet.pcexec;
        packetsProcessed--;
        break;
      }
    }
    else
    {
      //Packet is a NOP or the packet contains a single inhibited ECU instruction: 
      //If the packet is a NOP and not in a delay slot, don't add it to the list: just update the exit address.
      //If the packet is in a delay slot, don't add it to the list but decrement the packet counter
      exitAddress = packet.pcroute;
      if(nextDelayCounter || !bAllowBlockCompile)
      //if(nextDelayCounter)
        packetCounter--;
    }

    if(nextDelayCounter > 1)
      nextDelayCounter--;
  }

  //Assume all instructions are live for now
  //Mark the last added instruction with SUPERBLOCKINFO_SYNC to ensure EliminateDeadCode works.
  if(numInstructions)
    instructions[numInstructions-1].flags |= SUPERBLOCKINFO_SYNC;

  return packetsProcessed;
}
