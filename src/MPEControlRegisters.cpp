#include "basetypes.h"
#include "byteswap.h"
#include "comm.h"
#include "dma.h"
#include "mpe.h"
#include "NuonMemoryMap.h"
#include "NuonEnvironment.h"
#include "mpeg_hw.h"

extern NuonEnvironment nuonEnv;
#ifdef LOG_COMM
extern FILE* commLogFile;
#endif

uint32 MPE::ReadControlRegister(const uint32 address, const uint32 entrypRegs[48])
{
  switch(address >> 4)
  {
    case 0x0:
      //mpectl: bits 0,2,4,6,8,10,12,14 and 23 read as 0
      //bits 16,17,18,19,20,21,22,28,29,30 and 31 are reserved
      //and also forced to 0
      return mpectl & ~(0xF0FF5555U);
    case 0x1:
      //excepsrc
      return excepsrc;
    case 0x2:
      //excepclr: always reads as zero
      return 0;
    case 0x3:
      //excephalten
      return excephalten & 0x1FFFU;
    case 0x4:
      return tempCC & 0x7FFU;
    case 0x5:
      return pcfetch & 0xFFFFFFFEU;
    case 0x6:
      return pcroute & 0xFFFFFFFEU;
    case 0x7:
      return pcexec & 0xFFFFFFFEU;
    case 0x8:
      return entrypRegs[RZ_REG];
    case 0x9:
      return rzi1;
    case 0xA:
      return rzi2;
    case 0xB:
      return intvec1;
    case 0xC:
      return intvec2;
    case 0xD:
      return PendingIntsrc();
    case 0xE:
      //intclr: always reads as zero
      return 0;
    case 0xF:
      //intctl
      return (intctl & 0xAAU);
    case 0x10:
      //inten1
    case 0x11:
      //inten1set: always reads the same as inten1
      return inten1;
    case 0x12:
      //inten1clr: always reads as zero
      return 0;
    case 0x13:
      //inten2sel
      return (inten2sel & 0x1FU);
    case 0x1E:
      return entrypRegs[COUNTER_REG+0] & 0xFFFFU;
    case 0x1F:
      return entrypRegs[COUNTER_REG+1] & 0xFFFFU;
    case 0x20:
      //rx
      return entrypRegs[INDEX_REG+REG_X];
    case 0x21:
      //ry
      return entrypRegs[INDEX_REG+REG_Y];
    case 0x22:
      return entrypRegs[XYR_REG] & ((0x3FFU << 16) | 0x3FFU);
    case 0x23:
      return xybase & 0xFFFFFFFCU;
    case 0x24:
      return entrypRegs[XYC_REG] & ~((1U << 11) | (1U << 27) | (1U << 31));
    case 0x25:
      //ru
      return entrypRegs[INDEX_REG+REG_U];
    case 0x26:
      //rv
      return entrypRegs[INDEX_REG+REG_V];
    case 0x27:
      return entrypRegs[UVR_REG] & ((0x3FFU << 16) | 0x3FFU);
    case 0x28:
      return uvbase & 0xFFFFFFFCU;
    case 0x29:
      return entrypRegs[UVC_REG] & ~((1U << 11) | (1U << 27) | (1U << 31));
    case 0x2A:
      return linpixctl & ((1U << 28) | (15U << 20));
    case 0x2B:
      return clutbase & 0xFFFFFFC0U;
    case 0x2C:
      return entrypRegs[SVS_REG] & 0x03U;
    case 0x2D:
      return (((int32)(entrypRegs[ACS_REG] << 25)) >> 25);
    case 0x2E:
      return sp & 0xFFFFFFF0U;
    case 0x2F:
      return dabreak;
    case 0x30:
    case 0x31:
    case 0x32:
    case 0x33:
    case 0x34:
    case 0x35:
    case 0x36:
    case 0x37:
    case 0x38:
    case 0x39:
    case 0x3A:
    case 0x3B:
    case 0x3C:
    case 0x3D:
    case 0x3E:
    case 0x3F:
    case 0x40:
    case 0x41:
    case 0x42:
    case 0x43:
    case 0x44:
    case 0x45:
    case 0x46:
    case 0x47:
    case 0x48:
    case 0x49:
    case 0x4A:
    case 0x4B:
    case 0x4C:
    case 0x4D:
    case 0x4E:
    case 0x4F:
      return entrypRegs[(address >> 4) - 0x30];
    case 0x50:
      return (odmactl & 0x60U) | DMATimeStatus(1);
    case 0x51:
      return odmacptr & 0x207FFFF0U;
    case 0x60:
      return (mdmactl & ~((3U << 14) | (1U << 8) | 0x1FU)) | DMATimeStatus(0);
    case 0x61:
      return mdmacptr & 0x207FFFF0U;
    case 0x7E:
      //comminfo
      return comminfo & ((0xFFU << 16) | 0xFFU); // matches with doc
    case 0x7F:
      //commctl
      return commctl & ((0x3U << 30) | (0xFFFU << 12) | 0xFFU); // matches with doc
    case 0x80:
    {
      //scalar commxmit register
      return commxmit[(address & 0x0FU)>>2];
    }
    case 0x81:
    {
      //scalar commrecv register
      const uint32 value = commrecv[(address & 0x0FU)>>2];
      if((address & 0x0FU)==0x0CU)
        //commrecv3: reading this register clears recv buffer full bit in commctl (after the read:
        //the bus may refill the buffer as soon as the bit is clear)
        CommAtomicUpdate(&commctl, COMM_RECV_BUFFER_FULL_BIT, 0);
      return value;
    }
    case 0xFF:
    {
      switch(address & 0x0FU)
      {
        case 0x00:
          //configa
          return configa;
        case 0x04:
          //configb: reserved
          return configb;
        case 0x08:
          //dcachectl
          return dcachectl;
        case 0x0C:
          //icachectl
          return icachectl;
        default:
          return 0;
      }
    }
    case 0x110:
      //vdmactla (MPE1 only)
      return vdmactla & ((1U << 24) | 0xFFFFEU);
    case 0x111:
      //vdmactlb (MPE1 only)
      return vdmactlb & ((1U << 24) | 0xFFFFEU);
    case 0x112:
      //vdmaptra (MPE1 only)
      return vdmaptra & 0x007FFFF0U;
    case 0x113:
      //vdmaptrb (MPE1 only)
      return vdmaptrb & 0x007FFFF0U;
    default:
      if((address >= 0x1200) && (address < 0x1400))
      {
        //vld and bdu control registers (MPE2 only)
        return (mpeIndex == 2) ? MpegHW_ReadBDU(address) : 0;
      }
      //no special handling: return control register contents verbatim
      return *(&mpectl + (address >> 4));
  }
}

void MPE::WriteControlRegister(const uint32 address, const uint32 data)
{
  switch(address >> 4)
  {
    case 0x0:
    {
      //Conditionally clear all bits according to their associated bit clear bit
      const uint32 prevGoState = mpectl & MPECTRL_MPEGO;
      const uint32 clearBits = data &
        (MPECTRL_MPEGOCLR | 
         MPECTRL_MPESINGLESTEPCLR |
         MPECTRL_MPEDARDBRKENCLR |
         MPECTRL_MPEDAWRBRKENCLR |
         MPECTRL_MPEIS2XCLR |
         MPECTRL_MPEINTTOHOSTCLR |
         MPECTRL_MPEWASRESETCLR);
      const uint32 setBits = data & ~clearBits;

      mpectl &= ~(clearBits << 1);

      //Even though they should already be clear, explicitly set the bit clear bits to zero
      mpectl &=  
        ~(MPECTRL_MPEGOCLR | 
          MPECTRL_MPESINGLESTEPCLR |
          MPECTRL_MPEDARDBRKENCLR |
          MPECTRL_MPEDAWRBRKENCLR |
          MPECTRL_MPEIS2XCLR |
          MPECTRL_MPEINTTOHOSTCLR |
          MPECTRL_MPEWASRESETCLR);

      mpectl |= (setBits & 0xFFFF);

      //If the cycleType_wren bit is set, write the cycleType bits
      if(setBits & MPECTRL_MPECYCLETYPEWREN)
      {
        mpectl = (mpectl & 0xFFFF) | (setBits & MPECTRL_MPECYCLETYPE);
      }

      //If the resetMpe bit is set, perform a software MPE reset, Spec: "Writing a one
      //causes the MPE to be reset. Writing a zero has no effect. Reset clears this bit."
      //Reset() leaves the MPE halted with MPECTRL_MPEWASRESET set and pcfetch/pcexec at
      //the IRAM base, matching the where_on_reset=00 value we use in configa
      if(data & MPECTRL_MPERESET)
      {
        Reset();
        return;
      }

      if(!prevGoState && (mpectl & MPECTRL_MPEGO))
      {
        if(mpeRunningHere != (int)mpeIndex)
        {
          StartedFromOutside();
          PublishStartedFromOutside();
        }
        if(((mpectl & MPECTRL_MPECYCLETYPE) >> 24) == 9)
        {
          pcexec = pcfetch;
          mpectl &= ~MPECTRL_MPECYCLETYPE;
          ecuSkipCounter = 0;
        }
        InvalidateICache();
        nativeCodeCache.Flush();
        if (MPE_IRAM_BASE < invalidateRegionStart)
          invalidateRegionStart = MPE_IRAM_BASE;
        if ((MPE_IRAM_BASE + MPE::overlayLengths[mpeIndex] - 1) > invalidateRegionEnd)
          invalidateRegionEnd = MPE_IRAM_BASE + MPE::overlayLengths[mpeIndex] - 1;
      }

      return;
    }
    case 0x1:
      //excepsrc: writing 0 has no effect, writing 1 sets bit
      excepsrc |= data;
      return;
    case 0x2:
      //excepclr: clear corresponding bits in excepsrc
      excepsrc &= ~data;
      return;
    case 0x3:
      //excephalten
      excephalten = data & 0x1FFFU;
      return;
    case 0x4:
      cc = data & 0x7FFU;
      return;
    case 0x5:
      //pcfetch: PC value (16-bit aligned).
      if(mpectl & MPECTRL_MPEGO) // per spec only writable while mpeGo is clear
        return;
      pcfetch = data & 0xFFFFFFFEU;
      return;
    case 0x6:
      pcroute = data & 0xFFFFFFFEU;
      return;
    case 0x7:
      //pcexec: PC value (16-bit aligned)
      pcexec = data & 0xFFFFFFFEU;
      return;
    case 0x8:
      //rz/rzi1/rzi2 hold instruction addresses; hardware forces bit 0 to 0 (16-bit alignment)
      rz = data & 0xFFFFFFFEU;
      return;
    case 0x9:
      rzi1 = data & 0xFFFFFFFEU;
      return;
    case 0xA:
      rzi2 = data & 0xFFFFFFFEU;
      return;
    case 0xB:
      intvec1 = data & 0xFFFFFFFEU;
      return;
    case 0xC:
      intvec2 = data & 0xFFFFFFFEU;
      return;
    case 0xD:
      //intsrc: writing 0 has no effect, writing 1 sets bit
      intsrc |= data;
      if(data)
      {
        Syscall_InterruptTriggered(*this);
      }
      return;
    case 0xE:
      //intclr: clears corresponding bit in intsrc
      /*if((data & 0x10) && (pcexec > 0x80000000) && (commctl & 0x80000000) && ((pcexec < 0x807604C0) || (pcexec > 0x807604C8)))
      {
        intsrc &= ~data;
      }*/
      //(from this MPE's own code, as in compiled code: only the bits raised before this block. An
      //interrupt posted since, such as the next comm packet arriving, is a new one)
      if(mpeRunningHere == (int)mpeIndex)
        intsrc &= ~data;
      else
        ClearInterrupts(data);
      AssertDMAReady();
      if(mpeIndex == 1) MpegHW_AssertVdmaReady();
      return;
    case 0xF:
      //intctl
      intctl |= (data & 0xAAU);
      intctl &= ~((data << 1) & 0xAAU);
      return;
    case 0x10:
      //inten1
      inten1 = data & (~((3U << 2) | (3U << 10) | (3U << 14)));
      AssertDMAReady();
      if(mpeIndex == 1) MpegHW_AssertVdmaReady();
      return;
    case 0x11:
      //inten1set: sets corresponding bits of inten1
      inten1 |= data;
      AssertDMAReady();
      if(mpeIndex == 1) MpegHW_AssertVdmaReady();
      return;
    case 0x12:
      //inten1clr: clears corresponding bits of inten1
      inten1 &= ~data;
      return;
    case 0x13:
      //inten2sel
      inten2sel = data & 0x1FU;
      return;
    case 0x1E:
      //rc0: lower 16 bits only
      rc0 = data & 0xFFFFU;
      cc |= CC_COUNTER0_ZERO;

      if(rc0 != 0)
      {
        cc &= (~CC_COUNTER0_ZERO);
      }
      return;
    case 0x1F:
      //rc1: lower 16 bits only
      rc1 = data & 0xFFFFU;
      cc |= CC_COUNTER1_ZERO;

      if(rc1 != 0)
      {
        cc &= (~CC_COUNTER1_ZERO);
      }
      return;
    case 0x20:
      //Rx
      rx = data;
      return;
    case 0x21:
      //Ry
      ry = data;
      return;
    case 0x22:
      //xyrange: spec only defines bits 25-16 (X range) and 9-0 (Y range); reserved bits stored verbatim here, masked off on read
      xyrange = data;
      return;
    case 0x23:
      //xybase: always on scalar boundary
      xybase = data & 0xFFFFFFFCU;
      return;
    case 0x24:
      //xyctl
      xyctl = data & ~((1U << 31) | (1U << 27) | (1U << 11));
      return;
    case 0x25:
      //Ru
      ru = data;
      return;
    case 0x26:
      //Rv
      rv = data;
      return;
    case 0x27:
      //uvrange: spec only defines bits 25-16 (U range) and 9-0 (V range); reserved bits stored verbatim here, masked off on read
      uvrange = data;
      return;
    case 0x28:
      //uvbase: always on scalar boundary
      uvbase = data & 0xFFFFFFFCU;
      return;
    case 0x29:
      //uvctl
      uvctl = data & ~((1U << 31) | (1U << 27) | (1U << 11));
      return;
    case 0x2A:
      //linpixctl: bits 20-23 and 28 only
      linpixctl = data & ((0x01U << 28) | (0xFU << 20));
      if(data & 0xFU)
      {
        //!! M3DL sets the lower four bits in MPR_START, and the value seems
        //to be the pixel type, so this hack allows bits 0-3 to be mapped
        //to linpixctl bits 20-23
        linpixctl |= ((data & 0x0FU) << 20);
      }
      return;
    case 0x2B:
      //clutbase: always on 64 byte boundary (possibly 1024 byte boundary)
      clutbase = data & 0xFFFFFFC0U;
      return;
    case 0x2C:
      //svshift: lower 2 bits
      svshift = data & 0x03U;
      return;
    case 0x2D:
      //acshift: lower 7 bits, sign extended
      acshift = ((int32)(data << 25)) >> 25;
      return;
    case 0x2E:
      //stack pointer: always lies on vector boundary
      sp = data & 0xFFFFFFF0U;
      return;
    case 0x2F:
      dabreak = data;
      return;
    case 0x30:
    case 0x31:
    case 0x32:
    case 0x33:
    case 0x34:
    case 0x35:
    case 0x36:
    case 0x37:
    case 0x38:
    case 0x39:
    case 0x3A:
    case 0x3B:
    case 0x3C:
    case 0x3D:
    case 0x3E:
    case 0x3F:
    case 0x40:
    case 0x41:
    case 0x42:
    case 0x43:
    case 0x44:
    case 0x45:
    case 0x46:
    case 0x47:
    case 0x48:
    case 0x49:
    case 0x4A:
    case 0x4B:
    case 0x4C:
    case 0x4D:
    case 0x4E:
    case 0x4F:
      regs[(address >> 4) - 0x30] = data;
      return;
    case 0x50:
      //odmactl: bits 0 through 4 are read only and bits
      //7 through 31 are unused

      //force bits 0 through 4 to 0 since DMA transfers
      //will execute immediately so commands are never
      //pending nor does data transfer ever appear active
      odmactl = data & 0x60U;
      return;
    case 0x51:
      //odmacptr: writing triggers Other BUS DMA
      odmacptr = data & 0x207FFFF0U;
      //Call GetPointerToMemory to warn if the address is invalid
      nuonEnv.GetPointerToMemory(this->mpeIndex, odmacptr & 0xFFFFFFF0U);

      if(odmactl & 0x60U)
      {
        //other bus DMA is enabled so do it!
        const uint32 * const dmacmd = (uint32 *)(&dtrom[odmacptr & MPE_VALID_MEMORY_MASK]);
              uint32 dmaflags = SwapBytes(dmacmd[0]);
        const uint32 baseaddr = SwapBytes(dmacmd[1]);
        const uint32 intaddr = SwapBytes(dmacmd[2]);
        //clear all bits except bits 13, 16 - 23, and 28
        dmaflags &= ((1U << 28) | (0xFFU << 16) | (1U << 13));
        //if(((baseaddr >= 0x20700000) && (baseaddr < 0x30000000)) || ((intaddr >= 0x20700000) && (intaddr < 0x30000000)))
        //{
          //!! assert??
          //dmacmd = 0;
          //return;
        //}

        DMALinear(*this,dmaflags,baseaddr,intaddr);
        DMATimeCommand(1, 3, (dmaflags >> 16) & 0xFFU, 1);
        //the data has moved: the command buffer is free again (the status bits follow DMATimeCommand)
        TriggerInterrupt(INT_ODMADONE | INT_ODMAREADY);
      }
      return;
    case 0x60:
    {
      //mdmactl;
      //clear pending and active bits since DMA transfers always execute immediately

      uint32 done_cnt_wr = (mdmactl >> 24);
      uint32 done_cnt_rd = (mdmactl >> 16) & 0xFF;

      //clear all existing mdmactl bits except for done_cnt_enable
      mdmactl &= (~(1U << 9));

      //if done cnt disable bit is to be set
      if(data & (1U << 8))
      {
        //if the done count enable bit is also to be set
        if(data & (1U << 9))
        {
          //clear any errors, and reset the read and write counts to zero
          done_cnt_wr = done_cnt_rd = 0;
          mdmactl |= (1U << 9);
        }
        else
        {
          //clear the enable bit
          mdmactl &= (~(1U << 9));
        }
      }
      else if(data & (1U << 9))
      {
        mdmactl |= (1U << 9);
      }

      //if done_cnt_wr_dec is set and done count enabled
      if((data & (1U << 11)) && (mdmactl & (1U << 9)))
      {
        //if the write counter is not at an error state
        if(done_cnt_wr < 0xFEU)
        {
          //decrement the write counter
          done_cnt_wr--;
        }
      }

      //if done_cnt_rd_dec is set and done count enabled
      if((data & (1U << 10)) && (mdmactl & (1U << 9)))
      {
        //if the read counter is not at an error state
        if(done_cnt_rd < 0xFEU)
        {
          //decrement the read counter
          done_cnt_rd--;
        }
      }

      mdmactl |= ((done_cnt_wr << 24) | (done_cnt_rd << 16) | (data & 0x60U));
      return;
    }
    case 0x61:
    {
      //mdmacptr: writing triggers Main BUS DMA
      mdmacptr = data & 0x207FFFF0U;
      //Call GetPointerToMemory to warn if the address is invalid
      nuonEnv.GetPointerToMemory(this->mpeIndex, data & 0xFFFFFFF0U);
do_mdmacmd: // for batch commands
      const uint32* const dmacmd = (uint32 *)(&dtrom[mdmacptr & MPE_VALID_MEMORY_MASK]);
      const uint32 dmaflags = SwapBytes(dmacmd[0]);
      const uint32 baseaddr = SwapBytes(dmacmd[1]);
            uint32 intaddr = SwapBytes(dmacmd[2]);

      switch((dmaflags >> 14) & 0x03U)
      {
        case 0:
          //linear DMA. An external address outside the mapped regions transfers nothing, but
          //the command still completes, so a program waiting for it does not hang.
          switch(baseaddr >> 28)
          {
            case 0x2:
            case 0x4:
            case 0x8:
            case 0xF:
              DMALinear(*this,dmaflags,baseaddr,intaddr);
              break;
            default:
              break;
          }
          DMATimeCommand(0, 3, (dmaflags >> 16) & 0xFFU, 1);
          if(dmaflags & (1U << 30)) // batch? -> repeat //!! was data before, but this should lead to potentially endless loops?
          {
            mdmacptr += 16;
            goto do_mdmacmd;
          }
          else
          {
            if(dmaflags & (1U << 13))
            {
              mdmactl &= (~(0xFFU << 16));
              //increment done_rd_cnt in mdmactl
              uint32 done_cnt_rd = (mdmactl >> 16) & 0xFFU;
              done_cnt_rd++;

              if(done_cnt_rd > 0x1DU)
              {
                //overflow
                done_cnt_rd = 0xFEU; //!! was wr before but does not make sense
              }

              mdmactl |= ((done_cnt_rd & 0xFFU) << 16);
            }
            else
            {
              mdmactl &= (~(0xFFU << 24));
              //increment done_cnt_wr in mdmactl
              uint32 done_cnt_wr = (mdmactl >> 24);
              done_cnt_wr++;

              if(done_cnt_wr > 0x1DU)
              {
                //overflow
                done_cnt_wr = 0xFEU;
              }

              mdmactl |= (done_cnt_wr << 24);
            }
            //transfers complete immediately: the command buffer is free again
            TriggerInterrupt(INT_MDMADONE | INT_MDMAREADY);
          }
          return;
        case 3:
        {
          //bilinear pixel DMA
          const uint32 xptr = intaddr;
          uint32 yptr = SwapBytes(dmacmd[3]);
          intaddr = SwapBytes(dmacmd[4]);
          DMABiLinear(*this,dmaflags,baseaddr,xptr,yptr,intaddr);
          {
            // bytes per pixel by pixel type (4 bit .. 32 bit + 32 bit Z), one SDRAM burst per row;
            // a Z compare reads the Z buffer as well
            static constexpr uint8 eighths[16] = {16, 4, 16, 8, 32, 32, 64, 32, 32, 32, 32, 32, 32, 32, 32, 32};
            const uint32 xlen = (xptr >> 16) & 0x3FFU, ylen = (yptr >> 16) & 0x3FFU;
            const uint32 rows = ylen ? ylen : 1;
            uint32 longs = (xlen * rows * eighths[(dmaflags >> 4) & 0xFU] + 31) / 32;
            if((dmaflags >> 1) & 0x07U)
              longs *= 2;
            DMATimeCommand(0, 5, longs, rows);
          }
          if(dmaflags & (1U << 30)) // batch? -> repeat
          {
            mdmacptr += 16;
            goto do_mdmacmd;
          }
          else
          {
            if(dmaflags & (1U << 13))
            {
              mdmactl &= (~(0xFFU << 16));
              //increment done_rd_cnt in mdmactl
              uint32 done_cnt_rd = (mdmactl >> 16) & 0xFFU;
              done_cnt_rd++;

              if(done_cnt_rd > 0x1DU)
              {
                //overflow
                done_cnt_rd = 0xFEU; //!! was wr before but does not make sense
              }

              mdmactl |= ((done_cnt_rd & 0xFFU) << 16);
            }
            else
            {
              mdmactl &= (~(0xFFU << 24));
              //increment done_cnt_wr in mdmactl
              uint32 done_cnt_wr = (mdmactl >> 24);
              done_cnt_wr++;

              if(done_cnt_wr > 0x1DU)
              {
                //overflow
                done_cnt_wr = 0xFEU;
              }

              mdmactl |= (done_cnt_wr << 24);
            }
            //transfers complete immediately: the command buffer is free again
            TriggerInterrupt(INT_MDMADONE | INT_MDMAREADY);
          }
          return;
        }
        case 2:
        {
          //motion predictor DMA for the MPEG motion compensation unit
          const uint32 ints = MpegHW_MotionCommand(dmaflags, baseaddr, intaddr, SwapBytes(dmacmd[3]));
          if(dmaflags & (1U << 30)) // batch? -> repeat
          {
            mdmacptr += 16;
            goto do_mdmacmd;
          }
          TriggerInterrupt(ints);
          return;
        }
        default:
          return;
      }

      return;
    }
    case 0x7E:
      //comminfo: only lower 8 bits are writable // matches with doc
      CommAtomicUpdate(&comminfo, 0xFFU, data & 0xFFU);
      return;
    case 0x7F:
      //commctl:
      CommAtomicUpdate(&commctl, (1U << 30) | 0x30FFU, data & ((1U << 30) | 0x30FFU)); // matches with doc now //!! was 0x3FFFU, though only here!
      return;
    case 0x80:
    {
      //commxmit: scalar write
      commxmit[(address & 0x0FU)>>2] = data;
      if((address & 0x0FU)==0x0CU)
      {
        //commxmit3: also triggers comm bus xmit request (once the data is in place)
        commxmitClock = packetClock;
        CommAtomicUpdate(&commctl, COMM_XMIT_FAILED_BIT, COMM_XMIT_BUFFER_FULL_BIT);
        CommAtomicAdd(&nuonEnv.pendingCommRequests, 1);
      }
      return;
    }
    case 0x81:
      //commrecv: read only
      return;
    case 0xFF:
    {
      switch(address & 0x0FU)
      {
        case 0x00:
          //configa: treat as syscall
          ExecuteSyscall(*this, data);
          return;
        case 0x04:
          //configb: read only
          return;
        case 0x08:
          //dcachectl
          dcachectl = data;
          return;
        case 0x0C:
          //icachectl
          icachectl = data;
          return;
      }
    }
    break;
    case 0x110:
      //vdmactla (MPE1 only): bit 24 a_active + bits 19-0 a_count (must be even)
      MpegHW_WriteVdmaRegister(*this, vdmactla, data & ((1U << 24) | 0xFFFFEU), address);
      return;
    case 0x111:
      //vdmactlb (MPE1 only): bit 24 b_active + bits 19-0 b_count (must be even)
      MpegHW_WriteVdmaRegister(*this, vdmactlb, data & ((1U << 24) | 0xFFFFEU), address);
      return;
    case 0x112:
      //vdmaptra (MPE1 only): bits 22-4 vector address in MPE memory
      MpegHW_WriteVdmaRegister(*this, vdmaptra, data & 0x007FFFF0U, address);
      return;
    case 0x113:
      //vdmaptrb (MPE1 only): bits 22-4 vector address in MPE memory
      MpegHW_WriteVdmaRegister(*this, vdmaptrb, data & 0x007FFFF0U, address);
      return;
    default:
      if((address >= 0x1200) && (address < 0x1400))
      {
        //vld and bdu control registers (MPE2 only)
        if(mpeIndex == 2)
          MpegHW_WriteBDU(address, data);
        return;
      }
      //no special handling: write control register contents verbatim
      *(&mpectl + (address >> 4)) = data;
      return;
  }
}
