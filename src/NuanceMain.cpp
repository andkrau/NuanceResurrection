#include "basetypes.h"

#include <cstdio>
#include <string>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <commctrl.h>
#include <tchar.h>
#include <commdlg.h>
#include <GL/glew.h>
#include <GL/gl.h>
#include <mutex>
#include <process.h>

#include "byteswap.h"
#include "Utility.h"
#include "comm.h"
//#include "CriticalSection.h"
#include "GLWindow.h"
#include "audio.h"
#include "mpe.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "NuanceRes.h"
#include "joystick.h"
#include "video.h"
#include "ExecuteMEM.h"
#include "timer.h"
#include "Bios.h"
#include "archive.h"

NuonEnvironment nuonEnv;

extern ControllerData *controller;

extern std::mutex gfx_lock;

extern VidChannel structMainChannel, structOverlayChannel;
extern bool bOverlayChannelActive, bMainChannelActive;
extern vidTexInfo videoTexInfo;

//

bool bQuit = false;
static bool bRun = false;

std::string g_ISOPath;   // path to mounted ISO (for reading data files); set by archive::ResolveGameFile
std::string g_ISOPrefix; // NUON directory name inside ISO (e.g. "NUON"); set by archive::ResolveGameFile

static bool load4firsttime = true;

GLWindow display;

static HICON iconApp;
static HBITMAP bmpLEDOn;
static HBITMAP bmpLEDOff;
static HWND picMPE0LED;
static HWND picMPE1LED;
static HWND picMPE2LED;
static HWND picMPE3LED;
static HWND textMPE0;
static HWND textMPE1;
static HWND textMPE2;
static HWND textMPE3;
static HWND textMPE0Pcexec;
static HWND textMPE1Pcexec;
static HWND textMPE2Pcexec;
static HWND textMPE3Pcexec;
static HWND cbLoadFile;
static HWND cbCfgInput;
static HWND cbSingleStep;
static HWND cbRun;
static HWND cbStop;
static HWND cbReset;
static HWND reTermDisplay;

static HWND cbCommStatus;
static HWND cbDisplayStatus;
static HWND cbMPEStatus;
static HWND cbDumpMPEs;
static HWND cbKprintfLog;
static HWND reStatus;

static OPENFILENAME ofn;
static char openFileName[512];

static unsigned int disassemblyMPE = 3;
static char whichStatus = -1;


static bool GetMPERunStatus(const uint32 which)
{
  return (nuonEnv.mpe[which & 0x03].mpectl & MPECTRL_MPEGO) != 0;
}

static void SetMPERunStatus(const uint32 which, const bool run)
{
  if(run)
    nuonEnv.mpe[which & 0x03].mpectl |= MPECTRL_MPEGO;
  else
    nuonEnv.mpe[which & 0x03].mpectl &= ~MPECTRL_MPEGO;
}

static void UpdateStatusWindowDisplay()
{
  char buf[1024];
  if(whichStatus == 0)
  {
    sprintf_s(buf, sizeof(buf),"Pending Comm Requests = %u\n",nuonEnv.pendingCommRequests);
    SendMessage(reStatus,WM_SETTEXT,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE0 commctl = $%8.8lx, commxmit0 = $%8.8lx, commrecv0 = $%8.8lx, comminfo = $%8.8lx\n",nuonEnv.mpe[0].commctl,nuonEnv.mpe[0].commxmit[0],nuonEnv.mpe[0].commrecv[0],nuonEnv.mpe[0].comminfo);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE1 commctl = $%8.8lx, commxmit0 = $%8.8lx, commrecv0 = $%8.8lx, comminfo = $%8.8lx\n",nuonEnv.mpe[1].commctl,nuonEnv.mpe[1].commxmit[0],nuonEnv.mpe[1].commrecv[0],nuonEnv.mpe[1].comminfo);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE2 commctl = $%8.8lx, commxmit0 = $%8.8lx, commrecv0 = $%8.8lx, comminfo = $%8.8lx\n",nuonEnv.mpe[2].commctl,nuonEnv.mpe[2].commxmit[0],nuonEnv.mpe[2].commrecv[0],nuonEnv.mpe[2].comminfo);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE3 commctl = $%8.8lx, commxmit0 = $%8.8lx, commrecv0 = $%8.8lx, comminfo = $%8.8lx\n",nuonEnv.mpe[3].commctl,nuonEnv.mpe[3].commxmit[0],nuonEnv.mpe[3].commrecv[0],nuonEnv.mpe[3].comminfo);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
  }
  else if(whichStatus == 1)
  {
    sprintf_s(buf, sizeof(buf),"Main Channel = %s : Overlay Channel = %s\n",bMainChannelActive ? "ON" : "OFF",bOverlayChannelActive ? "ON" : "OFF");
    SendMessage(reStatus,WM_SETTEXT,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Main Channel texture coordinates = (%.3f %.3f), (%.3f %.3f), (%.3f %.3f), (%.3f %.3f)\n",
      videoTexInfo.mainTexCoords[0],videoTexInfo.mainTexCoords[1],
      videoTexInfo.mainTexCoords[2],videoTexInfo.mainTexCoords[3],
      videoTexInfo.mainTexCoords[4],videoTexInfo.mainTexCoords[5],
      videoTexInfo.mainTexCoords[6],videoTexInfo.mainTexCoords[7]);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Overlay Channel texture coordinates = (%.3f %.3f), (%.3f %.3f), (%.3f %.3f), (%.3f %.3f)\n",
      videoTexInfo.osdTexCoords[0],videoTexInfo.osdTexCoords[1],
      videoTexInfo.osdTexCoords[2],videoTexInfo.osdTexCoords[3],
      videoTexInfo.osdTexCoords[4],videoTexInfo.osdTexCoords[5],
      videoTexInfo.osdTexCoords[6],videoTexInfo.osdTexCoords[7]);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Main Channel pixel type = %u, Overlay Channel pixel type = %u\n",(structMainChannel.dmaflags >> 4) & 0xF,(structOverlayChannel.dmaflags >> 4) & 0xF);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Main Channel base = $%8.8lx, Overlay Channel base = $%8.8lx\n",(structMainChannel.base),(structOverlayChannel.base));
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Main Channel src_width = %u, Main Channel src_height = %u\n",(structMainChannel.src_width),(structMainChannel.src_height));
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Main Channel dest_width = %u, Main Channel dest_height = %u\n",(structMainChannel.dest_width),(structMainChannel.dest_height));
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Main Channel src_xoff = %u, Main Channel src_yoff = %u\n",(structMainChannel.src_xoff),(structMainChannel.src_yoff));
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Main Channel dest_xoff = %u, Main Channel dest_yoff = %u\n",(structMainChannel.dest_xoff),(structMainChannel.dest_yoff));
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Overlay Channel src_width = %u, Overlay Channel src_height = %u\n",(structOverlayChannel.src_width),(structOverlayChannel.src_height));
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Overlay Channel dest_width = %u, Overlay Channel dest_height = %u\n",(structOverlayChannel.dest_width),(structOverlayChannel.dest_height));
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Overlay Channel src_xoff = %u, Overlay Channel src_yoff = %u\n",(structOverlayChannel.src_xoff),(structOverlayChannel.src_yoff));
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Overlay Channel dest_xoff = %u, Overlay Channel dest_yoff = %u\n",(structOverlayChannel.dest_xoff),(structOverlayChannel.dest_yoff));
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
  }
  else if (whichStatus == 2)
  {
    sprintf_s(buf, sizeof(buf),"Interpreter cache flushes: (%u, %u, %u, %u)\n",
      nuonEnv.mpe[0].numInterpreterCacheFlushes,
      nuonEnv.mpe[1].numInterpreterCacheFlushes,
      nuonEnv.mpe[2].numInterpreterCacheFlushes,
      nuonEnv.mpe[3].numInterpreterCacheFlushes);
    SendMessage(reStatus,WM_SETTEXT,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Native code cache flushes: (%u, %u, %u, %u)\n",
      nuonEnv.mpe[0].numNativeCodeCacheFlushes,
      nuonEnv.mpe[1].numNativeCodeCacheFlushes,
      nuonEnv.mpe[2].numNativeCodeCacheFlushes,
      nuonEnv.mpe[3].numNativeCodeCacheFlushes);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Non-compilable packets: (%u, %u, %u, %u)\n",
      nuonEnv.mpe[0].numNonCompilablePackets,
      nuonEnv.mpe[1].numNonCompilablePackets,
      nuonEnv.mpe[2].numNonCompilablePackets,
      nuonEnv.mpe[3].numNonCompilablePackets);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Overlays in use: (%u, %u, %u, %u)\n",
      nuonEnv.mpe[0].overlayManager.GetOverlaysInUse(),
      nuonEnv.mpe[1].overlayManager.GetOverlaysInUse(),
      nuonEnv.mpe[2].overlayManager.GetOverlaysInUse(),
      nuonEnv.mpe[3].overlayManager.GetOverlaysInUse());
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE3 intvec1 = $%8.8lx, intvec2 = $%8.8lx\n",nuonEnv.mpe[3].intvec1,nuonEnv.mpe[3].intvec2);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE3 intctl = $%8.8lx, inten1 = $%8.8lx, inten2sel = $%8.8lx\n",nuonEnv.mpe[3].intctl,nuonEnv.mpe[3].inten1,nuonEnv.mpe[3].inten2sel);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE3 intsrc = $%8.8lx, excepsrc = $%8.8lx\n",nuonEnv.mpe[3].intsrc,nuonEnv.mpe[3].excepsrc);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE2 intvec1 = $%8.8lx, intvec2 = $%8.8lx\n",nuonEnv.mpe[2].intvec1,nuonEnv.mpe[2].intvec2);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE2 intctl = $%8.8lx, inten1 = $%8.8lx, inten2sel = $%8.8lx\n",nuonEnv.mpe[2].intctl,nuonEnv.mpe[2].inten1,nuonEnv.mpe[2].inten2sel);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE2 intsrc = $%8.8lx, excepsrc = $%8.8lx\n",nuonEnv.mpe[2].intsrc,nuonEnv.mpe[2].excepsrc);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE1 intvec1 = $%8.8lx, intvec2 = $%8.8lx\n",nuonEnv.mpe[1].intvec1,nuonEnv.mpe[1].intvec2);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE1 intctl = $%8.8lx, inten1 = $%8.8lx, inten2sel = $%8.8lx\n",nuonEnv.mpe[1].intctl,nuonEnv.mpe[1].inten1,nuonEnv.mpe[1].inten2sel);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE1 intsrc = $%8.8lx, excepsrc = $%8.8lx\n",nuonEnv.mpe[1].intsrc,nuonEnv.mpe[1].excepsrc);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE0 intvec1 = $%8.8lx, intvec2 = $%8.8lx\n",nuonEnv.mpe[0].intvec1,nuonEnv.mpe[0].intvec2);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE0 intctl = $%8.8lx, inten1 = $%8.8lx, inten2sel = $%8.8lx\n",nuonEnv.mpe[0].intctl,nuonEnv.mpe[0].inten1,nuonEnv.mpe[0].inten2sel);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE0 intsrc = $%8.8lx, excepsrc = $%8.8lx\n",nuonEnv.mpe[0].intsrc,nuonEnv.mpe[0].excepsrc);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"Stack pointers = [0: $%8.8lx, 1: $%8.8lx, 2: $%8.8lx, 3: $%8.8lx]\n",nuonEnv.mpe[0].sp,nuonEnv.mpe[1].sp,nuonEnv.mpe[2].sp,nuonEnv.mpe[3].sp);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"MPE %u:\n", disassemblyMPE);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"v0 = (r00: $%8.8lx, r01: $%8.8lx, r02: $%8.8lx, r03: $%8.8lx)\n",nuonEnv.mpe[disassemblyMPE].regs[0],nuonEnv.mpe[disassemblyMPE].regs[1],nuonEnv.mpe[disassemblyMPE].regs[2],nuonEnv.mpe[disassemblyMPE].regs[3]);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"v1 = (r04: $%8.8lx, r05: $%8.8lx, r06: $%8.8lx, r07: $%8.8lx)\n",nuonEnv.mpe[disassemblyMPE].regs[4],nuonEnv.mpe[disassemblyMPE].regs[5],nuonEnv.mpe[disassemblyMPE].regs[6],nuonEnv.mpe[disassemblyMPE].regs[7]);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"v2 = (r08: $%8.8lx, r09: $%8.8lx, r10: $%8.8lx, r11: $%8.8lx)\n",nuonEnv.mpe[disassemblyMPE].regs[8],nuonEnv.mpe[disassemblyMPE].regs[9],nuonEnv.mpe[disassemblyMPE].regs[10],nuonEnv.mpe[disassemblyMPE].regs[11]);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"v3 = (r12: $%8.8lx, r13: $%8.8lx, r14: $%8.8lx, r15: $%8.8lx)\n",nuonEnv.mpe[disassemblyMPE].regs[12],nuonEnv.mpe[disassemblyMPE].regs[13],nuonEnv.mpe[disassemblyMPE].regs[14],nuonEnv.mpe[disassemblyMPE].regs[15]);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"v4 = (r16: $%8.8lx, r17: $%8.8lx, r18: $%8.8lx, r19: $%8.8lx)\n",nuonEnv.mpe[disassemblyMPE].regs[16],nuonEnv.mpe[disassemblyMPE].regs[17],nuonEnv.mpe[disassemblyMPE].regs[18],nuonEnv.mpe[disassemblyMPE].regs[19]);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"v5 = (r20: $%8.8lx, r21: $%8.8lx, r22: $%8.8lx, r23: $%8.8lx)\n",nuonEnv.mpe[disassemblyMPE].regs[20],nuonEnv.mpe[disassemblyMPE].regs[21],nuonEnv.mpe[disassemblyMPE].regs[22],nuonEnv.mpe[disassemblyMPE].regs[23]);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"v6 = (r24: $%8.8lx, r25: $%8.8lx, r26: $%8.8lx, r27: $%8.8lx)\n",nuonEnv.mpe[disassemblyMPE].regs[24],nuonEnv.mpe[disassemblyMPE].regs[25],nuonEnv.mpe[disassemblyMPE].regs[26],nuonEnv.mpe[disassemblyMPE].regs[27]);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"v7 = (r28: $%8.8lx, r29: $%8.8lx, r30: $%8.8lx, r31: $%8.8lx)\n",nuonEnv.mpe[disassemblyMPE].regs[28],nuonEnv.mpe[disassemblyMPE].regs[29],nuonEnv.mpe[disassemblyMPE].regs[30],nuonEnv.mpe[disassemblyMPE].regs[31]);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"cc/rc0/rc1 = ($%8.8lx, $%8.8lx, $%8.8lx)\n",nuonEnv.mpe[disassemblyMPE].cc,nuonEnv.mpe[disassemblyMPE].rc0,nuonEnv.mpe[disassemblyMPE].rc1);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"rx/ry/ru/rv = ($%8.8lx, $%8.8lx, $%8.8lx, $%8.8lx)\n",nuonEnv.mpe[disassemblyMPE].rx,nuonEnv.mpe[disassemblyMPE].ry,nuonEnv.mpe[disassemblyMPE].ru,nuonEnv.mpe[disassemblyMPE].rv);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"rz/rzi1/rzi2 = ($%8.8lx, $%8.8lx, $%8.8lx)\n",nuonEnv.mpe[disassemblyMPE].rz,nuonEnv.mpe[disassemblyMPE].rzi1,nuonEnv.mpe[disassemblyMPE].rzi2);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"xyctl/uvctl/xyrange/uvrange = ($%8.8lx, $%8.8lx, $%8.8lx, $%8.8lx)\n",nuonEnv.mpe[disassemblyMPE].xyctl,nuonEnv.mpe[disassemblyMPE].uvctl,nuonEnv.mpe[disassemblyMPE].xyrange,nuonEnv.mpe[disassemblyMPE].uvrange);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
    sprintf_s(buf, sizeof(buf),"acshift/svshift = ($%8.8lx, $%8.8lx)\n",nuonEnv.mpe[disassemblyMPE].acshift,nuonEnv.mpe[disassemblyMPE].svshift);
    SendMessage(reStatus,EM_REPLACESEL,NULL,LPARAM(buf));
    SendMessage(reStatus,EM_SETSEL,WPARAM(-1),LPARAM(-1));
  }
  else if (whichStatus == 3)
  {
    size_t i = nuonEnv.kprintCurrentLine;
    bool first = true;

    do {
      i = (i + 1) % NuonEnvironment::KPRINT_RING_SIZE;
      sprintf_s(buf, sizeof(buf), "%s\n", nuonEnv.kprintRingBuffer[i]);
      if (first) {
        SendMessage(reStatus, WM_SETTEXT, NULL, LPARAM(buf));
        first = false;
      }
      else
      {
        SendMessage(reStatus, EM_REPLACESEL, NULL, LPARAM(buf));
      }
      SendMessage(reStatus, EM_SETSEL, WPARAM(-1), LPARAM(-1));
    } while (i != nuonEnv.kprintCurrentLine);
  }
}

static void UpdateControlPanelDisplay()
{
  const HWND ledHandles[] = {picMPE0LED,picMPE1LED,picMPE2LED,picMPE3LED};
  const HWND pcexecHandles[] = {textMPE0Pcexec,textMPE1Pcexec,textMPE2Pcexec,textMPE3Pcexec};

  for(uint32 i = 0; i < 4; i++)
  {
    SendMessage(ledHandles[i],STM_SETIMAGE,IMAGE_BITMAP, GetMPERunStatus(i) ? LPARAM(bmpLEDOn) : LPARAM(bmpLEDOff));
    char addressStr[16];
    sprintf_s(addressStr, sizeof(addressStr), "$%8.8lX", GetMPERunStatus(i) ? nuonEnv.mpe[i].pcexec : 0);
    SendMessage(pcexecHandles[i],WM_SETTEXT,0,LPARAM(addressStr));
  }

  char buf[1024];
  sprintf_s(buf, sizeof(buf),"mpe%u: $%8.8X\n{\n", disassemblyMPE, GetMPERunStatus(disassemblyMPE) ? nuonEnv.mpe[disassemblyMPE].pcexec : 0);

  SendMessage(reTermDisplay,WM_SETTEXT,NULL,LPARAM(buf));
  SendMessage(reTermDisplay,EM_SETSEL,WPARAM(-1),LPARAM(-1));

  if(GetMPERunStatus(disassemblyMPE))
    nuonEnv.mpe[disassemblyMPE].PrintInstructionCachePacket(buf, sizeof(buf), nuonEnv.mpe[disassemblyMPE].pcexec);
  else
    buf[0] = '\0';
  SendMessage(reTermDisplay,EM_REPLACESEL,NULL,LPARAM(buf));

  sprintf_s(buf, sizeof(buf),"}\n");
  SendMessage(reTermDisplay,EM_REPLACESEL,NULL,LPARAM(buf));
}

static void OnMPELEDDoubleClick(uint32 which)
{
  const HWND handles[] = {picMPE0LED,picMPE1LED,picMPE2LED,picMPE3LED};

  which = which & 0x03;
  const bool rs = GetMPERunStatus(which);
  SetMPERunStatus(which,!rs);
  SendMessage(handles[which],STM_SETIMAGE,IMAGE_BITMAP,rs ? LPARAM(bmpLEDOff) : LPARAM(bmpLEDOn));
}

static void ExecuteSingleStep()
{
  nuonEnv.mpe[3].ExecuteSingleStep();
  nuonEnv.mpe[2].ExecuteSingleStep();
  nuonEnv.mpe[1].ExecuteSingleStep();
  nuonEnv.mpe[0].ExecuteSingleStep();
  if(nuonEnv.pendingCommRequests)
    DoCommBusController();
}

static void SetDisassemblyMPE(int mpeIndex)
{
  disassemblyMPE = mpeIndex;
  UpdateControlPanelDisplay();
}

void StopEmulation(int mpeIndex)
{
  EnableWindow(cbStop, FALSE);
  EnableWindow(cbSingleStep, TRUE);
  EnableWindow(cbLoadFile, FALSE);
  EnableWindow(cbRun, TRUE);
  bRun = false;
  SetDisassemblyMPE(mpeIndex);
}

INT_PTR CALLBACK StatusWindowDialogProc(HWND hwndDlg,UINT msg,WPARAM wParam,LPARAM lParam)
{
  switch(msg)
  {
    case WM_CLOSE:
      bQuit = true;
      return FALSE;
    case WM_COMMAND:
      switch(HIWORD(wParam))
      {
        case BN_CLICKED:
          if((HWND)lParam == cbCommStatus)
          {
            whichStatus = 0;
            UpdateStatusWindowDisplay();
            return TRUE;
          }
          else if((HWND)lParam == cbDisplayStatus)
          {
            whichStatus = 1;
            UpdateStatusWindowDisplay();
            return TRUE;
          }
          else if((HWND)lParam == cbMPEStatus)
          {
            whichStatus = 2;
            UpdateStatusWindowDisplay();
            return TRUE;
          }
          else if((HWND)lParam == cbDumpMPEs)
          {
            FILE* outFile;
            if ( fopen_s(&outFile, "mpe0.bin","wb") == 0 )
            {
              fwrite(nuonEnv.mpe[0].dtrom,sizeof(uint8),MPE_LOCAL_MEMORY_SIZE,outFile);
              fclose(outFile);
            }
            if ( fopen_s(&outFile, "mpe1.bin","wb") == 0 )
            {
              fwrite(nuonEnv.mpe[1].dtrom,sizeof(uint8),MPE_LOCAL_MEMORY_SIZE,outFile);
              fclose(outFile);
            }
            if ( fopen_s(&outFile, "mpe2.bin","wb") == 0 )
            {
              fwrite(nuonEnv.mpe[2].dtrom,sizeof(uint8),MPE_LOCAL_MEMORY_SIZE,outFile);
              fclose(outFile);
            }
            if ( fopen_s(&outFile, "mpe3.bin","wb") == 0 )
            {
              fwrite(nuonEnv.mpe[3].dtrom,sizeof(uint8),MPE_LOCAL_MEMORY_SIZE,outFile);
              fclose(outFile);
            }
            return TRUE;
          }
          else if((HWND)lParam == cbKprintfLog)
          {
            whichStatus = 3;
            UpdateStatusWindowDisplay();
            return TRUE;
          }
        default:
          return FALSE;
      }
    default:
      return FALSE;
  }
}

void Run()
{
            uint32 bpAddr = 0;
            FILE* inFile;

            if ( fopen_s(&inFile, "breakpoint.txt", "r") == 0 )
            {
              fscanf_s(inFile,"%x",&bpAddr);
              fclose(inFile);
            }

            nuonEnv.mpe[0].breakpointAddress = bpAddr;
            nuonEnv.mpe[1].breakpointAddress = bpAddr;
            nuonEnv.mpe[2].breakpointAddress = bpAddr;
            nuonEnv.mpe[3].breakpointAddress = bpAddr;

            EnableWindow(cbLoadFile,FALSE);
            EnableWindow(cbRun,FALSE);
            EnableWindow(cbSingleStep,FALSE);
            EnableWindow(cbStop,TRUE);
            bRun = true;
}

bool Load(const char* file = nullptr)
{
  if(file || GetOpenFileName(&ofn))
  {
    if(file)
      ofn.lpstrFile = (char*)file;

    // For .iso/.img/.zip/.chd, extract the boot file to a temp location and load from there.
    // For plain .run/.cd/.cof/.nuon this just returns the input unchanged.
    const std::string resolved = ResolveGameFile(ofn.lpstrFile);
    if(resolved.empty())
    {
      MessageBox(NULL,"Cannot open or extract NUON game from file",ERROR,MB_ICONWARNING);
      if(file)
        exit(0);

      return false;
    }
    const char* loadPath = resolved.c_str();

    static bool s_loadedOnce = false;
    if(s_loadedOnce)
      nuonEnv.ResetForReload();

    bool bSuccess = nuonEnv.mpe[3].LoadNuonRomFile(loadPath);
    if(!bSuccess)
    {
      bSuccess = nuonEnv.mpe[3].LoadCoffFile(loadPath);
      if(file && !bSuccess)
      {
        MessageBox(NULL,"Cannot open file or Invalid COFF or NUONROM-DISK file",ERROR,MB_ICONWARNING);
        exit(0);
      }
      else if(!bSuccess)
        MessageBox(NULL,"Invalid COFF or NUONROM-DISK file",ERROR,MB_ICONWARNING);
    }

    if(bSuccess)
    {
      nuonEnv.SetDVDBaseFromFileName(loadPath);
      nuonEnv.mpe[3].Go();
      s_loadedOnce = true;
      UpdateControlPanelDisplay();
      SetWindowPos(display.hWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE);
      Run();
      return true;
    }
  }

  return false;
}

static int EditIDToCtrlrBitnum(int id)
{
  switch (id)
  {
  case IDC_SET_DUP:
    return CTRLR_BITNUM_DPAD_UP;

  case IDC_SET_DRIGHT:
    return CTRLR_BITNUM_DPAD_RIGHT;

  case IDC_SET_DDOWN:
    return CTRLR_BITNUM_DPAD_DOWN;

  case IDC_SET_DLEFT:
    return CTRLR_BITNUM_DPAD_LEFT;

  case IDC_SET_CUP:
    return CTRLR_BITNUM_BUTTON_C_UP;

  case IDC_SET_CRIGHT:
    return CTRLR_BITNUM_BUTTON_C_RIGHT;

  case IDC_SET_CDOWN:
    return CTRLR_BITNUM_BUTTON_C_DOWN;

  case IDC_SET_CLEFT:
    return CTRLR_BITNUM_BUTTON_C_LEFT;

  case IDC_SET_A:
    return CTRLR_BITNUM_BUTTON_A;
    
  case IDC_SET_B:
    return CTRLR_BITNUM_BUTTON_B;

  case IDC_SET_L:
    return CTRLR_BITNUM_BUTTON_L;

  case IDC_SET_R:
    return CTRLR_BITNUM_BUTTON_R;

  case IDC_SET_NUON:
    return CTRLR_BITNUM_BUTTON_NUON;

  case IDC_SET_START:
    return CTRLR_BITNUM_BUTTON_START;

  default:
    return -1;
  }
}

// Analog stick axis (0 = X, 1 = Y) set by an edit control, or -1 for a button control
static int EditIDToAnalogAxis(int id)
{
  switch (id)
  {
  case IDD_SET_ANALOGX:
    return 0;

  case IDD_SET_ANALOGY:
    return 1;

  default:
    return -1;
  }
}

static const ControllerButtonMapping& GetEditMapping(int id)
{
  const int axis = EditIDToAnalogAxis(id);
  return (axis >= 0) ? nuonEnv.GetAnalogMapping(axis) : nuonEnv.GetMappingForCTRLRBitnum(EditIDToCtrlrBitnum(id));
}

static void SetEditMapping(int id, const ControllerButtonMapping& mapping)
{
  const int axis = EditIDToAnalogAxis(id);
  if (axis >= 0)
    nuonEnv.SetAnalogMapping(axis, mapping);
  else
    nuonEnv.SetControllerButtonMapping(EditIDToCtrlrBitnum(id), mapping);
}

void SetNewMapping(HWND hWnd, InputManager::InputType type, int idx, int subIdx)
{
  char mappingStr[ControllerButtonMapping::MAPPING_STRING_SIZE];
  ControllerButtonMapping newMap(type, idx, subIdx);
  newMap.toString(mappingStr, _countof(mappingStr));
  SetWindowText(hWnd, mappingStr);
  SetFocus(GetNextDlgTabItem(GetParent(hWnd), hWnd, FALSE));
}

static WNDPROC pOrigEditProc;
LRESULT APIENTRY SetButtonControlProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
  // Call down to base control handler first.
  LRESULT res = CallWindowProc(pOrigEditProc, hWnd, uMsg, wParam, lParam);

  // Intercept most keydown messages.
  if ((uMsg == WM_GETDLGCODE) && lParam)
  {
    MSG* msg = (MSG*)lParam;

    // The analog stick boxes only take joystick axes, so keys keep their default processing (Tab, Escape)
    if ((msg->message == WM_KEYDOWN) && (EditIDToAnalogAxis(GetDlgCtrlID(hWnd)) < 0))
    {
      switch (msg->wParam)
      {
        // Use default processing for Escape
      case VK_ESCAPE:
        break;

      default:
        SetNewMapping(hWnd, InputManager::KEY, (int)wParam, 0);
        return DLGC_WANTMESSAGE;
      }
    }
  }

  return res;
}

struct JoyPressedCtx
{
  InputManager::InputType type;
  int idx;
  int subIdx;
  bool pressed;
};

static void AnyJoyPressed(void* ctx, InputManager::InputType type, int idx, int subIdx)
{
  JoyPressedCtx * const joyCtx = (JoyPressedCtx *)ctx;

  if (!joyCtx->pressed)
  {
    joyCtx->type = type;
    joyCtx->idx = idx;
    joyCtx->subIdx = subIdx;
    joyCtx->pressed = true;
  }
}

#define FOR_ALL_JOY_EDIT_CTRLS(_op) \
    _op(IDC_SET_DUP); \
    _op(IDC_SET_DDOWN); \
    _op(IDC_SET_DLEFT); \
    _op(IDC_SET_DRIGHT); \
    _op(IDC_SET_START); \
    _op(IDC_SET_NUON); \
    _op(IDC_SET_CUP); \
    _op(IDC_SET_CDOWN); \
    _op(IDC_SET_CLEFT); \
    _op(IDC_SET_CRIGHT); \
    _op(IDC_SET_A); \
    _op(IDC_SET_B); \
    _op(IDC_SET_L); \
    _op(IDC_SET_R); \
    _op(IDD_SET_ANALOGX); \
    _op(IDD_SET_ANALOGY)

static constexpr unsigned int IDT_JOY_TIMER = 0x00000001;
static HWND hFocusedWnd = nullptr;
static int joyGrabbed = -1;
INT_PTR CALLBACK CfgInputDialogProc(HWND hwndDlg, UINT msg, WPARAM wParam, LPARAM lParam)
{
  InputManager* im = display.GetInputManager();
  switch (msg)
  {
  case WM_INITDIALOG:
    if (im)
    {
      size_t numJoysticks;
      const Joystick* pJoysticks = im->EnumJoysticks(&numJoysticks);
      const GUID& controller1Joystick = nuonEnv.GetController1Joystick();
      SSIZE_T controller1JoystickIdx = -1;
      HWND hwndCtrl = GetDlgItem(hwndDlg, IDC_JOYSTICK_COMBO);

      for (size_t i = 0; i < numJoysticks; i++) {
        SendMessage(hwndCtrl, CB_ADDSTRING, 0, (LPARAM)pJoysticks[i].tszName);
        if (controller1Joystick == pJoysticks[i].guid)
        {
          controller1JoystickIdx = i;
        }
      }

      if (numJoysticks)
      {
        if (controller1JoystickIdx < 0) controller1JoystickIdx = 0;
        SendMessage(hwndCtrl, CB_SETCURSEL, controller1JoystickIdx, 0);
        if (im->GrabJoystick(hwndDlg, controller1JoystickIdx)) joyGrabbed = (int)controller1JoystickIdx;
      }
      else
      {
        SendMessage(hwndCtrl, CB_ADDSTRING, 0, (LPARAM)"No Joystick/Joypad controller found");
        SendMessage(hwndCtrl, CB_SETCURSEL, 0, 0);
      }

      char mappingStr[ControllerButtonMapping::MAPPING_STRING_SIZE];
#define INIT_CTRLR_EDIT(id) \
do { \
  hwndCtrl = GetDlgItem(hwndDlg, (id)); \
  WNDPROC proc = (WNDPROC)SetWindowLongPtr(hwndCtrl, GWLP_WNDPROC, (LONG_PTR)SetButtonControlProc); \
  if (pOrigEditProc) \
  { \
      assert(pOrigEditProc == proc); \
  } \
  else \
  { \
    pOrigEditProc = proc; \
  } \
  GetEditMapping(id).toString(mappingStr, _countof(mappingStr)); \
  SetWindowText(hwndCtrl, mappingStr); \
} while (0)
      FOR_ALL_JOY_EDIT_CTRLS(INIT_CTRLR_EDIT);
#undef INIT_CTRLR_EDIT
    }
    break;

  case WM_DESTROY:
    if (im)
    {
      HWND hwndCtrl;
#define UNINIT_CTRLR_EDIT(id) \
do { \
  hwndCtrl = GetDlgItem(hwndDlg, (id)); \
  SetWindowLongPtr(hwndCtrl, GWLP_WNDPROC, (LONG_PTR)pOrigEditProc); \
} while(0)
      FOR_ALL_JOY_EDIT_CTRLS(UNINIT_CTRLR_EDIT);
#undef UNINIT_CTRLR_EDIT
    }
    return TRUE;

  case WM_CTLCOLORSTATIC:
  {
    HWND hWndCtrl = (HWND)lParam;
    if (hWndCtrl == hFocusedWnd)
    {
      HDC hDC = (HDC)wParam;
      SetBkColor(hDC, RGB(182, 208, 226));
      return (INT_PTR)CreateSolidBrush(RGB(182, 208, 226));
    }
  }
  break;

  case WM_COMMAND:
    switch (LOWORD(wParam))
    {
    case IDB_OK:
      {
        EndDialog(hwndDlg, TRUE);
        if (joyGrabbed >= 0)
        {
          im->UngrabJoystick();
          joyGrabbed = -1;
        }

        HWND hJoyCombo = GetDlgItem(hwndDlg, IDC_JOYSTICK_COMBO);
        LRESULT res = SendMessage(hJoyCombo, CB_GETCURSEL, 0, 0);

        if (res != CB_ERR)
        {
          size_t numJoysticks;
          const Joystick* pJoysticks = im->EnumJoysticks(&numJoysticks);
          im->SetJoystick((size_t)res);
          nuonEnv.SetController1Joystick(pJoysticks[res].guid);
        }

#define APPLY_MAPPING(id) \
do { \
  HWND hEditWnd = GetDlgItem(hwndDlg, (id)); \
  char dlgText[ControllerButtonMapping::MAPPING_STRING_SIZE]; \
  GetWindowTextA(hEditWnd, dlgText, _countof(dlgText)); \
  ControllerButtonMapping newMap; \
  ControllerButtonMapping::fromString(dlgText, &newMap); \
  SetEditMapping(id, newMap); \
} while (0)
        FOR_ALL_JOY_EDIT_CTRLS(APPLY_MAPPING);
#undef APPLY_MAPPING
      }
      return TRUE;

    case IDB_CANCEL:
      EndDialog(hwndDlg, FALSE);
      if (joyGrabbed >= 0)
      {
        im->UngrabJoystick();
        joyGrabbed = -1;
      }
      return TRUE;

    case IDC_JOYSTICK_COMBO:
      if (HIWORD(wParam) != CBN_SELENDOK) break;

      if (joyGrabbed >= 0)
      {
        im->UngrabJoystick();
      }
      if (im)
      {
        HWND hJoyCombo = (HWND)lParam;
        LRESULT res = SendMessage(hJoyCombo, CB_GETCURSEL, 0, 0);

        if (res != CB_ERR)
        {
          if (im->GrabJoystick(hwndDlg, (size_t)res)) joyGrabbed = (int)res;
        }
        else
        {
          MessageBox(NULL, _T("Error sending GETCURSEL message"), _T("Error"), MB_ICONERROR);
        }
      }
      return TRUE;

    case IDC_SET_DUP:
    case IDC_SET_DDOWN:
    case IDC_SET_DLEFT:
    case IDC_SET_DRIGHT:
    case IDC_SET_START:
    case IDC_SET_NUON:
    case IDC_SET_CUP:
    case IDC_SET_CDOWN:
    case IDC_SET_CLEFT:
    case IDC_SET_CRIGHT:
    case IDC_SET_A:
    case IDC_SET_B:
    case IDC_SET_L:
    case IDC_SET_R:
    case IDD_SET_ANALOGX:
    case IDD_SET_ANALOGY:
      switch (HIWORD(wParam))
      {
      case EN_SETFOCUS:
      {
        HWND hEdit = (HWND)lParam;
        hFocusedWnd = hEdit;
        if (joyGrabbed >= 0)
        {
          im->UpdateState(NULL, NULL, NULL);
          SetTimer(hwndDlg, IDT_JOY_TIMER, 50, nullptr);
        }
        InvalidateRect(hEdit, NULL, FALSE);

        break;
      }
      case EN_KILLFOCUS:
      {
        HWND hEdit = (HWND)lParam;
        if (hFocusedWnd == hEdit)
        {
          if (joyGrabbed >= 0) KillTimer(hwndDlg, IDT_JOY_TIMER);
          hFocusedWnd = nullptr;
          InvalidateRect(hEdit, NULL, FALSE);
        }
        break;

      }
      default:
        break;
      }
      break;
    }

  case WM_TIMER:
    if ((wParam == IDT_JOY_TIMER) && im && hFocusedWnd)
    {
      JoyPressedCtx ctx;
      ctx.pressed = false;

      im->UpdateState(NULL, AnyJoyPressed, &ctx);

      // An analog stick box takes only a joystick axis: push the stick right (X) or up (Y)
      if (ctx.pressed && ((ctx.type == InputManager::JOYAXIS) || (EditIDToAnalogAxis(GetDlgCtrlID(hFocusedWnd)) < 0)))
      {
        SetNewMapping(hFocusedWnd, ctx.type, ctx.idx, ctx.subIdx);
      }
      return 0;
    }
    break;

  default:
    break;
  }

  return FALSE;
}

INT_PTR CALLBACK ControlPanelDialogProc(HWND hwndDlg,UINT msg,WPARAM wParam,LPARAM lParam)
{
  switch(msg)
  {
    case WM_CLOSE:
      bQuit = true;
      return FALSE;
    case WM_DROPFILES:
    {
      HDROP hDrop = (HDROP)wParam;
      char path[MAX_PATH] = {};
      if (DragQueryFileA(hDrop, 0, path, MAX_PATH))
        Load(path);
      DragFinish(hDrop);
      return TRUE;
    }
    case WM_COMMAND:
      switch(HIWORD(wParam))
      {
        case BN_CLICKED: /* Alias for STN_CLICKED */
          if((HWND)lParam == cbRun)
          {
            Run();
            return TRUE;
          }
          else if((HWND)lParam == cbSingleStep)
          {
            EnableWindow(cbRun,FALSE);
            EnableWindow(cbSingleStep,FALSE);
            EnableWindow(cbStop,TRUE);
            ExecuteSingleStep();
            UpdateStatusWindowDisplay();
            UpdateControlPanelDisplay();
            EnableWindow(cbRun,TRUE);
            EnableWindow(cbSingleStep,TRUE);
            EnableWindow(cbStop,FALSE);

            return TRUE;
          }
          else if((HWND)lParam == cbStop)
          {
            StopEmulation(disassemblyMPE);

            return TRUE;
          }
          else if((HWND)lParam == cbReset)
          {
            for(uint32 i = 0; i < 4; i++)
              nuonEnv.mpe[i].Reset();

            EnableWindow(cbLoadFile, TRUE);

            return TRUE;
          }
          else if((HWND)lParam == cbLoadFile)
          {
            if (Load())
              load4firsttime = false;

            return TRUE;
          }
          else if ((HWND)lParam == cbCfgInput)
          {
            HINSTANCE hInstance =
#ifndef _WIN64
              (HINSTANCE)GetWindowLong(hwndDlg, GWL_HINSTANCE);
#else
              (HINSTANCE)GetWindowLongPtr(hwndDlg, GWLP_HINSTANCE);
#endif
            if (DialogBox(hInstance, MAKEINTRESOURCE(IDD_CFG_INPUT), hwndDlg, CfgInputDialogProc))
            {
              if (MessageBox(hwndDlg, _T("Save Joystick config to configuration file?"), _T("Save Config"), MB_YESNO | MB_ICONQUESTION) == IDYES)
              {
                nuonEnv.SaveConfigFile(nullptr);
              }
            }
          }
          else if((HWND)lParam == textMPE0)
          {
            SetDisassemblyMPE(0);
          }
          else if((HWND)lParam == textMPE1)
          {
            SetDisassemblyMPE(1);
          }
          else if((HWND)lParam == textMPE2)
          {
            SetDisassemblyMPE(2);
          }
          else if((HWND)lParam == textMPE3)
          {
            SetDisassemblyMPE(3);
          }
          return TRUE;
        case STN_DBLCLK:
        {
          if((HWND)lParam == picMPE0LED)
          {
            OnMPELEDDoubleClick(0);
            return TRUE;
          }
          else if((HWND)lParam == picMPE1LED)
          {
            OnMPELEDDoubleClick(1);
            return TRUE;
          }
          else if((HWND)lParam == picMPE2LED)
          {
            OnMPELEDDoubleClick(2);
            return TRUE;
          }
          else if((HWND)lParam == picMPE3LED)
          {
            OnMPELEDDoubleClick(3);
            return TRUE;
          }
        }
      }
    default:
      return FALSE;
  }
}

INT_PTR CALLBACK SplashScreenDialogProc(HWND hwndDlg,UINT msg,WPARAM wParam,LPARAM lParam)
{
  switch(msg)
  {
    case WM_CTLCOLORDLG:
      return INT_PTR(GetStockObject(BLACK_BRUSH));
    default:
      return FALSE;
  }
}

bool OnDisplayPaint(WPARAM wparam, LPARAM lparam)
{
  if(bRun)
    RenderVideo(display.clientWidth,display.clientHeight);
  else
  {
    if(bUseSeparateThread) gfx_lock.lock();
    glClear(GL_COLOR_BUFFER_BIT);
    //glFlush();
    SwapBuffers(display.hDC);
    if(bUseSeparateThread) gfx_lock.unlock();
  }

  return true;
}

bool OnDisplayResize(uint16 width, uint16 height)
{
  if(bUseSeparateThread) gfx_lock.lock();

  glViewport(0,0,width,height);

  glMatrixMode(GL_PROJECTION);
  glLoadIdentity();
  glOrtho(0.0,1.0,0.0,1.0,-1.0,1.0);

  glMatrixMode(GL_MODELVIEW);
  glLoadIdentity();

  glDisable(GL_BLEND);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_ALPHA_TEST);
  glDisable(GL_LIGHTING);
  glDisable(GL_FOG);

  glClear(GL_COLOR_BUFFER_BIT);

  if(bUseSeparateThread) gfx_lock.unlock();

  OnDisplayPaint(0,0);

  return false;
}

static void ApplyControllerState(const unsigned int controllerIdx, const uint16 buttons)
{
    if (controller)
    {
        controller[controllerIdx].buttons = SwapBytes(buttons);
        // Analog stick (see InputManager.h)
        controller[controllerIdx].d1.xAxis = g_joyAnalogX;
        controller[controllerIdx].d2.yAxis = g_joyAnalogY;
    }
}

bool CheckForInvalidCommStatus(const MPE &mpe)
{
  bool bInvalid = (mpe.intsrc & INT_COMMRECV) && 
   (!(mpe.commctl & (1U << 31)));  //&& (!(mpe.intctl & (1U << 5)) || (mpe.pcexec >= 0x807604D2))) ||
   //((mpe.commctl & (1U << 31)) && (mpe.pcexec >= 0x807604C8) && (mpe.pcexec < 0x807604D2)));
  bool bInvalid2 = (!(mpe.intsrc & INT_COMMRECV) && (mpe.commctl & (1U << 31)) &&
    ((mpe.pcexec <= 0x807604C0U) || (mpe.pcexec >= 0x807604D2U)));
  if(bInvalid || bInvalid2)
  {
    bInvalid = false;
    bInvalid2 = true;
  }
  return bInvalid || bInvalid2;
}

// MPE threads (test option NUANCE_THREADS=1, 64-bit builds): each runs its MPE while it is go and
// at most mpeQuantum packets ahead of the slowest running MPE, a few blocks at a time between
// checks for a world stop
static void ThreadBackoff(uint32& waits)
{
  CpuRelax();
  if(++waits > 2048)
    SwitchToThread();
}

template<int N> static unsigned __stdcall MPEThreadMain(void*)
{
  MPE& m = nuonEnv.mpe[N];
  PublishedMPEState& pub = mpePublished[N];
  uint32 waits = 0;
  for(;;)
  {
    WorldPoll();
    // the presentation engine runs on MPE3: its pump (PE time, timers, audio, video line, disc
    // data) runs on MPE3's thread, on every pass, so that it and the PE's HAL calls, which program
    // the same timers and channels, never run at the same time
    if((N == 3) && nuonEnv.bPEPump)
      PE_Pump();
    const uint64 minClock = MinRunningPacketClockExcept(N);
    if(!(m.mpectl & MPECTRL_MPEGO) || (N == 3 && nuonEnv.MPE3wait_fieldCounter != 0) || nuonEnv.bEmulationErrorStop)
    {
      //waiting: keeps up with the running MPEs. A halted MPE takes interrupts posted to it, which
      //may wake it (the dispatcher does that while it is halted). A start from outside published
      //this MPE as running at the starter's clock (StartedFromOutside): keep that until it runs
      const long running = pub.bRunning;
      if((running != 2) || !(m.mpectl & MPECTRL_MPEGO) || (N == 3 && nuonEnv.MPE3wait_fieldCounter != 0) || nuonEnv.bEmulationErrorStop)
      {
        _InterlockedCompareExchange(&pub.bRunning, 0, running);
        if(minClock != ~0ULL)
          m.packetClock = minClock;
      }
      if(!(m.mpectl & MPECTRL_MPEGO) && !nuonEnv.bEmulationErrorStop)
        m.FetchDecodeExecuteCopy<N>();
      ThreadBackoff(waits);
      continue;
    }
    pub.clock = m.packetClock;
    pub.bRunning = 1;
    if(((minClock != ~0ULL) && (m.packetClock > minClock + mpeQuantum)) || ThrottleAhead(m.packetClock))
    {
      ThreadBackoff(waits);
      continue;
    }
    waits = 0;
    for(int i = 0; i < 32; i++)
    {
      m.FetchDecodeExecuteCopy<N>();
      if(worldStopRequest || !(m.mpectl & MPECTRL_MPEGO))
        break;
    }
    pub.clock = m.packetClock;
  }
}

static void StartMPEThreads()
{
#if defined(_WIN64)
  WorldInitThreads(5); // four MPE threads and this one
  mpeThreaded = 1;
  unsigned id;
  _beginthreadex(NULL, 0, MPEThreadMain<0>, NULL, 0, &id);
  _beginthreadex(NULL, 0, MPEThreadMain<1>, NULL, 0, &id);
  _beginthreadex(NULL, 0, MPEThreadMain<2>, NULL, 0, &id);
  _beginthreadex(NULL, 0, MPEThreadMain<3>, NULL, 0, &id);
#endif
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow)
{
  init_supported_CPU_extensions();

  HWND hDlg = CreateDialog(hInstance,MAKEINTRESOURCE(IDD_SPLASH_SCREEN),NULL,SplashScreenDialogProc);
  Sleep(1000);
  ShowWindow(hDlg,FALSE);
  EndDialog(hDlg,IDOK);

  GenerateMirrorLookupTable();
  GenerateSaturateColorTables();

  nuonEnv.Init();

  display.hInstance = hInstance;
  display.applyControllerState = ApplyControllerState;
  display.resizeHandler = OnDisplayResize;
  display.paintHandler = OnDisplayPaint;
  display.bLockAspect = nuonEnv.bLockAspect4x3;
  bVideoKeep4x3 = nuonEnv.bLockAspect4x3;
  if(nuonEnv.windowWidth > 0)
  {
    display.clientWidth = nuonEnv.windowWidth;
    display.clientHeight = nuonEnv.windowHeight; // replaced by width*3/4 with [LockAspect4x3]
  }
  if(nuonEnv.bWindowPosValid)
  {
    display.x = nuonEnv.windowX;
    display.y = nuonEnv.windowY;
  }

  display.Create();
  while (!display.bVisible) {}

  if(bUseSeparateThread)
  {
    HGLRC hRC = wglCreateContext(display.hDC);
    wglShareLists(hRC, display.hRC);
    //wglMakeCurrent(display.hDC, hRC);
  }

  const HMODULE hRichEditLibrary = LoadLibrary("Riched20.dll"); // needs to be loaded, otherwise program hangs
  hDlg = CreateDialog(hInstance,MAKEINTRESOURCE(IDD_CONTROL_PANEL),NULL,ControlPanelDialogProc);
  const HWND hStatusDlg = CreateDialog(hInstance,MAKEINTRESOURCE(IDD_STATUS_DIALOG),NULL,StatusWindowDialogProc);

  // Accept drag-and-dropped files (.run/.cd/.cof/.nuon/.iso/.img/.zip/.chd) on the control panel and
  // the GL display window. Both route through Load() -> ResolveGameFile().
  DragAcceptFiles(hDlg, TRUE);
  if (display.hWnd)
    DragAcceptFiles(display.hWnd, TRUE);

  iconApp = LoadIcon(hInstance,MAKEINTRESOURCE(IDI_APPICON));
  bmpLEDOn = LoadBitmap(hInstance,MAKEINTRESOURCE(IDB_LED_ON));
  bmpLEDOff = LoadBitmap(hInstance,MAKEINTRESOURCE(IDB_LED_OFF));
  reTermDisplay = GetDlgItem(hDlg, RE_TERM_DISPLAY);
  reStatus = GetDlgItem(hStatusDlg, RE_STATUS_DISPLAY);
  picMPE0LED = GetDlgItem(hDlg, IDC_MPE0_LED);
  picMPE1LED = GetDlgItem(hDlg, IDC_MPE1_LED);
  picMPE2LED = GetDlgItem(hDlg, IDC_MPE2_LED);
  picMPE3LED = GetDlgItem(hDlg, IDC_MPE3_LED);
  textMPE0 = GetDlgItem(hDlg, IDC_LABEL_MPE0);
  textMPE1 = GetDlgItem(hDlg, IDC_LABEL_MPE1);
  textMPE2 = GetDlgItem(hDlg, IDC_LABEL_MPE2);
  textMPE3 = GetDlgItem(hDlg, IDC_LABEL_MPE3);
  textMPE0Pcexec = GetDlgItem(hDlg, IDC_MPE0_PCEXEC);
  textMPE1Pcexec = GetDlgItem(hDlg, IDC_MPE1_PCEXEC);
  textMPE2Pcexec = GetDlgItem(hDlg, IDC_MPE2_PCEXEC);
  textMPE3Pcexec = GetDlgItem(hDlg, IDC_MPE3_PCEXEC);
  cbLoadFile = GetDlgItem(hDlg, IDC_CB_LOAD_FILE);
  cbCfgInput = GetDlgItem(hDlg, IDC_CB_CFG_INPUT);
  cbRun = GetDlgItem(hDlg, IDC_CB_RUN);
  cbSingleStep = GetDlgItem(hDlg, IDC_CB_SINGLE_STEP);
  cbStop = GetDlgItem(hDlg, IDC_CB_STOP);
  cbReset = GetDlgItem(hDlg, IDC_CB_RESET);
  cbCommStatus = GetDlgItem(hStatusDlg, IDC_COMM_STATUS);
  cbDisplayStatus = GetDlgItem(hStatusDlg, IDC_DISPLAY_STATUS);
  cbMPEStatus = GetDlgItem(hStatusDlg, IDC_MPE_STATUS);
  cbDumpMPEs = GetDlgItem(hStatusDlg, IDC_DUMP_MPES);
  cbKprintfLog = GetDlgItem(hStatusDlg, IDC_KPRINTF_LOG);

  memset(&ofn,0,sizeof(OPENFILENAME));
  ofn.lStructSize = sizeof(OPENFILENAME);
  ofn.hwndOwner = hDlg;
  ofn.hInstance = hInstance;
  ofn.Flags = OFN_LONGNAMES|OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR;
  ofn.lpstrFile = openFileName;
  ofn.nMaxFile = sizeof(openFileName);
  // OPENFILENAME filter strings are double-NUL-terminated pairs of "label\0pattern\0..."
  ofn.lpstrFilter =
    "NUON files (*.run;*.cd;*.cof;*.nuon;*.iso;*.img;*.zip;*.chd)\0*.run;*.cd;*.cof;*.nuon;*.iso;*.img;*.zip;*.chd\0"
    "NUON executables (*.run;*.cd;*.cof;*.nuon)\0*.run;*.cd;*.cof;*.nuon\0"
    "Disc images (*.iso;*.img;*.chd)\0*.iso;*.img;*.chd\0"
    "ZIP archives (*.zip)\0*.zip\0"
    "All files (*.*)\0*.*\0";
  ofn.nFilterIndex = 1;

  SendMessage(hDlg,WM_SETICON,ICON_SMALL,LPARAM(iconApp));
  SendMessage(hStatusDlg,WM_SETICON,ICON_SMALL,LPARAM(iconApp));
  SendMessage(display.hWnd,WM_SETICON,ICON_SMALL,LPARAM(iconApp));

  UpdateControlPanelDisplay();

  //

  if (lpCmdLine && lpCmdLine[0] != '\0') // load via commandline
  {
    string fileName(lpCmdLine);
    if (lpCmdLine[0] == '\"')
    {
      size_t idx = fileName.find_last_of('\"');
      if(idx != string::npos)
        fileName = fileName.substr(1, idx-1);
    }
    Load(fileName.c_str());
    load4firsttime = false;

    if (nuonEnv.bStartFullscreen && !nuonEnv.debugLogFile) // dont want fullscreen when programming
      display.ToggleFullscreen();
  }
  else if(nuonEnv.bAutomaticLoadPopup && Load()) // load via file open popup on start
    load4firsttime = false;

  //

  //stop emulation after an emulation error message, so the messages do not repeat endlessly
  nuonEnv.bStopOnEmulationError = true;
  nuonEnv.videoDisplayCycleCount = 0;
  nuonEnv.MPE3wait_fieldCounter = 0;

  // test option NUANCE_QUANTUM=<packets>: the MPEs run that far apart (see mpeQuantum)
  if(const char* const q = getenv("NUANCE_QUANTUM"))
    mpeQuantum = (atoi(q) > 1) ? (uint32)atoi(q) : 1;
  // [MPEThreads]: one host thread per MPE (64-bit builds), skew NUANCE_QUANTUM (default 1000), no
  // faster than an MPE clock of [MPEClockMHz] (default 54, Aries 2; 0 = no limit). The environment
  // variables NUANCE_THREADS (0/1) and NUANCE_MHZ override the configuration file.
  bool bThreads = nuonEnv.bMPEThreads;
  if(const char* const t = getenv("NUANCE_THREADS"))
    bThreads = (atoi(t) > 0);
  if(bThreads)
  {
    if(mpeQuantum <= 1)
      mpeQuantum = 1000;
    const char* const mhz = getenv("NUANCE_MHZ");
    mpeThrottleRate = mhz ? (uint32)atoi(mhz) : nuonEnv.mpeClockMHz;
    StartMPEThreads();
  }
  while(!bQuit)
  {
    display.MessagePump();

    MSG msg;
    while(PeekMessage(&msg,hDlg,0,0,PM_REMOVE))
      IsDialogMessage(hDlg,&msg);

    while(PeekMessage(&msg,hStatusDlg,0,0,PM_REMOVE))
      IsDialogMessage(hStatusDlg,&msg);

    if (nuonEnv.kprintUpdated)
    {
      nuonEnv.kprintUpdated = false;
      if (whichStatus == 3) {
        UpdateStatusWindowDisplay();
      }
    }

    uint64 cycles = 0;
    uint32 timerCountdown = 500;
    // the host timers are read about every 500 blocks per MPE
    // (threads: this loop only serves the bus, timers and PE, so the timers are read often)
    const uint32 timerPasses = mpeThreaded ? 16 : (mpeQuantum >= 500) ? 1 : 500 / mpeQuantum;
    const bool bThreadsRun = mpeThreaded && bRun && !nuonEnv.trigger_render_video && !nuonEnv.bEmulationErrorStop;
    if(bThreadsRun)
      WorldResume();
    while(bRun && !nuonEnv.trigger_render_video && !nuonEnv.bEmulationErrorStop)
    {
      cycles++;

      if(mpeThreaded)
      {
        // the MPE threads run; a BIOS call or the like may stop the world
        WorldPoll();
        if((cycles & 255) == 0)
          ThrottleUpdate();
        CpuRelax();
      }
      else if(mpeQuantum > 1)
      {
        // each MPE runs in a row until its packet clock is mpeQuantum packets past the slowest
        // running MPE's (as threads that run apart would, with the skew bounded), with comm requests
        // and scheduled interrupts served after every block. An MPE that is already that far ahead
        // (it ran on before a DMA wrote into it, see SyncBeforeRemoteWrite) waits: otherwise its
        // lead grows without bound and its comm packets are held ever longer. Halted MPEs (and MPE3
        // waiting in VidSync) keep up with the slowest running one
        uint64 minClock = ~0ULL;
        uint64 maxClock = 0;
        bool bWaiting[4];
        for(int i = 0; i < 4; i++)
        {
          const MPE& m = nuonEnv.mpe[i];
          bWaiting[i] = !(m.mpectl & MPECTRL_MPEGO) || (i == 3 && nuonEnv.MPE3wait_fieldCounter != 0);
          if(!bWaiting[i] && (m.packetClock < minClock))
            minClock = m.packetClock;
          if(m.packetClock > maxClock)
            maxClock = m.packetClock;
        }
        if(minClock == ~0ULL)
          minClock = maxClock;
        for(int i = 0; i < 4; i++)
          if(bWaiting[i])
            nuonEnv.mpe[i].packetClock = minClock;
        const uint64 target = minClock + mpeQuantum;

        for(int i = 3; i >= 0; --i)
        {
          MPE& m = nuonEnv.mpe[i];
          uint64 n = 0; // (also bounds a run of blocks that do not advance the clock)
          while((m.packetClock < target) && (n < 2 * (uint64)mpeQuantum) && !(i == 3 && nuonEnv.MPE3wait_fieldCounter != 0))
          {
            if(!m.FetchDecodeExecute())
              break;
            n += m.cycleCounter ? m.cycleCounter : 1;
            if(nuonEnv.pendingCommRequests)
              DoCommBusController();
            nuonEnv.TriggerScheduledInterrupts();
            if(!bRun || nuonEnv.bEmulationErrorStop)
              break;
          }
        }
      }
      else
      {
      // execute a single cycle on each MPE, unless MPE3 is 'stuck' in the VidSync call
      if(nuonEnv.MPE3wait_fieldCounter == 0)
        nuonEnv.mpe[3].FetchDecodeExecuteCopy<3>();
      nuonEnv.mpe[2].FetchDecodeExecuteCopy<2>();
      nuonEnv.mpe[1].FetchDecodeExecuteCopy<1>();
      nuonEnv.mpe[0].FetchDecodeExecuteCopy<0>();
      }

      if(nuonEnv.pendingCommRequests)
        DoCommBusController();

      // handle the sysTimer0, sysTimer1 and vidTimer (video refresh at 50/60Hz)
      // note that these all run at the real hostCPU time rate, NOT the actual emulated time/cycles!
      if (--timerCountdown == 0) // only pull hostCPU timer every 500 passes, otherwise too costly
      {
        timerCountdown = timerPasses;
        static uint64 last_time0 = useconds_since_start();
        static uint64 last_time1 = useconds_since_start();
        static uint64 last_time2 = useconds_since_start();
        static uint64 last_time3 = useconds_since_start();
        static uint64 last_time4 = useconds_since_start();
        const uint64 new_time = useconds_since_start();

        // sysTimer0 (BIOS, should always be 200Hz) //!! IS3 maybe reconfigures it though!
        if (nuonEnv.timer_rate[0] > 0)
        {
        if (new_time >= last_time0 + nuonEnv.timer_rate[0])
        {
          nuonEnv.ScheduleInterrupt(INT_SYSTIMER0);
          last_time0 = new_time;
        }
        } else last_time0 = new_time;

        // sysTimer1 (User)
        if (nuonEnv.timer_rate[1] > 0)
        {
        if (new_time >= last_time1 + nuonEnv.timer_rate[1])
        {
          nuonEnv.ScheduleInterrupt(INT_SYSTIMER1);
          last_time1 = new_time;
        }
        } else last_time1 = new_time;

        // sysTimer2 (User): the next deadline advances by the rate so that short periods keep
        // their average rate; resynchronize when far behind
        if (nuonEnv.timer_rate[3] > 0)
        {
        if (new_time >= last_time4 + nuonEnv.timer_rate[3])
        {
          nuonEnv.ScheduleInterrupt(INT_SYSTIMER2);
          last_time4 += nuonEnv.timer_rate[3];
          if (new_time - last_time4 > 50000)
            last_time4 = new_time;
        }
        } else last_time4 = new_time;

        // vidTimer (should always be 50Hz or 60Hz)
        if (nuonEnv.timer_rate[2] > 0)
        {
        if (new_time >= last_time2 + nuonEnv.timer_rate[2])
        {
          IncrementVideoFieldCounter();
          nuonEnv.TriggerVideoInterrupt();
          nuonEnv.trigger_render_video = true;

          // check if the vsync that has passed allows the MPE3 now to continue (if it was blocked by VidSync)
          const uint32 fieldCounter = SwapBytes(*((uint32*)&nuonEnv.systemBusDRAM[VIDEO_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK]));
          if (fieldCounter >= nuonEnv.MPE3wait_fieldCounter)
            nuonEnv.MPE3wait_fieldCounter = 0;

          last_time2 = new_time;
        }
        } else last_time2 = new_time;

        // audTimer - push one Nuon audio period into the host audio ring. The ring decouples
        // Nuon period size from miniaudio's callback chunk size; if the ring is full we just
        // skip and try again next loop iteration
        if (nuonEnv.timer_rate[2] > 0)
        {
        if (nuonEnv.pNuonAudioBuffer && // was nuon audio setup already?
        (new_time >= last_time3 + nuonEnv.timer_rate[2]) && // did enough time pass for new audio data to be ready?
        ((nuonEnv.nuonAudioChannelMode & (ENABLE_WRAP_INT | ENABLE_HALF_INT)) != (nuonEnv.oldNuonAudioChannelMode & (ENABLE_WRAP_INT | ENABLE_HALF_INT))) && // was a new audio interrupt requested?
        ((((nuonEnv.mpe[0].PendingIntsrc() & nuonEnv.mpe[0].inten1) | (nuonEnv.mpe[1].PendingIntsrc() & nuonEnv.mpe[1].inten1) | (nuonEnv.mpe[2].PendingIntsrc() & nuonEnv.mpe[2].inten1) | (nuonEnv.mpe[3].PendingIntsrc() & nuonEnv.mpe[3].inten1)) & INT_AUDIO) == 0)) // & (INT_AUDIO | INT_COMMXMIT | INT_VIDTIMER) // are any audio interrupts still pending?
        {
          if (nuonEnv.TryPushAudioPeriod())
            last_time3 = new_time;
        }
        } else last_time3 = new_time;
      }

      nuonEnv.TriggerScheduledInterrupts();
    }
    // the UI, video and loading act on stopped MPEs
    if(bThreadsRun)
      WorldStop();

    if(nuonEnv.bEmulationErrorStop)
    {
      //an emulation error message was closed: stop as the Stop button does
      nuonEnv.bEmulationErrorStop = false;
      StopEmulation(disassemblyMPE);
    }

    if(nuonEnv.trigger_render_video) // set by the ~50 or 60Hz timer.cpp routine
    {
      static uint64 old_time = 0;

      static uint64 old_acc_time = 0;
      static string acc_kcs;
      static uint64 acc_cycles = 0;
      acc_cycles += cycles;

      const uint64 new_time = useconds_since_start();
      if (new_time-old_acc_time > 2000000) // update averaged cycles every 2 secs
      {
        acc_kcs = std::to_string((int)(acc_cycles*1000/(double)(new_time-old_acc_time)));
        acc_cycles = 0;
        old_acc_time = new_time;
      }
      const string title = "Nuance (F1 to toggle fullscreen) - "
          + acc_kcs + " " + std::to_string((int)(cycles*1000/(double)(new_time-old_time))) + " Kc/s - "
          + std::to_string((int)(1000000./(double)(new_time-old_time))) + "fps";
      if(old_time != 0 && !display.bFullScreen)
        SetWindowText(display.hWnd,title.c_str());
      old_time = new_time;

      //

      InvalidateRect(display.hWnd, NULL, FALSE);
      //UpdateWindow(display.hWnd);
      nuonEnv.trigger_render_video = false;
    }
  }

/********************************************************************
CLEANUP AND APPLICATION SHUTDOWN CODE
********************************************************************/

  if(nuonEnv.bRememberWindow)
  {
    int w, h, x, y;
    display.GetNormalGeometry(w, h, x, y);
    nuonEnv.SaveWindowGeometry(w, h, x, y);
  }

  ShowWindow(hDlg,FALSE);
  ShowWindow(hStatusDlg,FALSE);
  EndDialog(hDlg,IDOK);
  EndDialog(hStatusDlg,IDOK);

  VideoCleanup();
  CleanupArchives();

  return 0;
}
