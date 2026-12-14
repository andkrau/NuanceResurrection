// NuanceMain implementation for Linux
#ifndef _WIN32

#include "basetypes.h"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include <GL/glew.h>
#include <GL/gl.h>
#include <mutex>
#include <unistd.h>
#include <sys/stat.h>

#include "byteswap.h"
#include "Utility.h"
#include "comm.h"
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
#include "NuanceUI.h"
#include "archive.h"
#include "gdb_stub.h"
#include "liveaudio.h"

NuonEnvironment nuonEnv;

extern ControllerData *controller;
extern std::mutex gfx_lock;
extern VidChannel structMainChannel, structOverlayChannel;
extern bool bOverlayChannelActive, bMainChannelActive;
extern vidTexInfo videoTexInfo;

extern void SDL2_SwapWindow();

bool bQuit = false;
bool bRun = false;
std::string g_ISOPath;          // path to mounted ISO (for reading data files)
std::string g_ISOPrefix;        // NUON directory name inside ISO (e.g. "NUON")
std::string g_LastLoadedPath;   // original argv path (for Reset → re-Load same game)
static bool load4firsttime = true;

GLWindow display;
static GdbStub gdb(nuonEnv); // --gdb PORT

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

static void ExecuteSingleStep()
{
  nuonEnv.mpe[3].ExecuteSingleStep();
  nuonEnv.mpe[2].ExecuteSingleStep();
  nuonEnv.mpe[1].ExecuteSingleStep();
  nuonEnv.mpe[0].ExecuteSingleStep();
  if(nuonEnv.pendingCommRequests)
    DoCommBusController();
}

void StopEmulation(int mpeIndex)
{
  bRun = false;
}

bool OnDisplayPaint(WPARAM, LPARAM)
{
  if(bRun)
    RenderVideo(display.clientWidth, display.clientHeight);
  else
    glClear(GL_COLOR_BUFFER_BIT);

  // ImGui overlay (status panel etc.) draws on top of the game scene
  // before the buffer is presented.
  NuanceUI_Render();

  SDL2_SwapWindow();
  return true;
}

// NuanceUI_TogglePause defined in NuanceUI.cpp

bool OnDisplayResize(uint16 width, uint16 height)
{
  glViewport(0, 0, width, height);
  glMatrixMode(GL_PROJECTION);
  glLoadIdentity();
  glOrtho(0.0, 1.0, 0.0, 1.0, -1.0, 1.0);
  glMatrixMode(GL_MODELVIEW);
  glLoadIdentity();
  glDisable(GL_BLEND);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_ALPHA_TEST);
  glDisable(GL_LIGHTING);
  glDisable(GL_FOG);
  glClear(GL_COLOR_BUFFER_BIT);
  OnDisplayPaint(0, 0);
  return false;
}

static void ApplyControllerState(const unsigned int controllerIdx, const uint16 buttons)
{
  if (controller)
    controller[controllerIdx].buttons = SwapBytes(buttons);
}

static void Run()
{
  uint32 bpAddr = 0;
  FILE* inFile;
  if (fopen_s(&inFile, "breakpoint.txt", "r") == 0) {
    fscanf(inFile, "%x", &bpAddr);
    fclose(inFile);
  }
  for (int i = 0; i < 4; i++)
    nuonEnv.mpe[i].breakpointAddress = bpAddr;
  bRun = true;
}

bool Load(const char* file)
{
  if (!file) return false;
  g_LastLoadedPath = file;   // remember for Reset → re-Load

  const std::string actualFile = ResolveGameFile(file);
  if (actualFile.empty()) {
    fprintf(stderr, "Cannot resolve / extract: %s\n", file);
    return false;
  }

  static bool s_loadedOnce = false;
  if (s_loadedOnce)
    nuonEnv.ResetForReload();

  // Try loading as NUONROM-DISK/Bles first, then as raw COFF
  bool bSuccess = nuonEnv.mpe[3].LoadNuonRomFile(actualFile.c_str());
  if (!bSuccess) {
    bSuccess = nuonEnv.mpe[3].LoadCoffFile(actualFile.c_str());
    if (!bSuccess) {
      fprintf(stderr, "Cannot open file or Invalid COFF/NUONROM-DISK/Bles file: %s\n", actualFile.c_str());
      return false;
    }
  }
  fprintf(stderr, "Loaded successfully: %s\n", actualFile.c_str());

  if (bSuccess) {
    nuonEnv.SetDVDBaseFromFileName(actualFile.c_str());
    nuonEnv.mpe[3].Go();
    s_loadedOnce = true;
    Run();
    if (gdb.Listening()) {
      gdb.SetProgram(actualFile);
      gdb.Hold(); // the program waits at its entry point for the debugger
    }
    return true;
  }
  return false;
}

int main(int argc, char* argv[])
{
#ifdef USE_ASMJIT
  extern bool asmjit_selftest();
  asmjit_selftest();
#endif

  init_supported_CPU_extensions();

  GenerateMirrorLookupTable();
  GenerateSaturateColorTables();

  nuonEnv.Init();

  display.applyControllerState = ApplyControllerState;
  display.resizeHandler = OnDisplayResize;
  display.paintHandler = OnDisplayPaint;
  bVideoKeep4x3 = nuonEnv.bLockAspect4x3; // picture only; the window itself isn't locked here

  display.Create();

  // Initialize OpenGL viewport
  OnDisplayResize(display.clientWidth, display.clientHeight);

  const char* game = nullptr;
  int gdbPort = 0;
  std::string gdbHost;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--gdb") && i + 1 < argc) {
      if (!GdbStub::ParseAddress(argv[++i], gdbHost, gdbPort))
        fprintf(stderr, "--gdb takes PORT or HOST:PORT\n");
    }
    else if (!game)
      game = argv[i];
  }

  if (gdbPort) {
    gdb.onMessage = [](const char* text) {
      const std::string msg = std::string("GDB server: ") + text;
      NuanceUI_ShowMessage(msg.c_str());
    };
    gdb.onScreenshot = [](const char* file) { return SaveVideoPng(file, 720, 480); };
    gdb.onReset = []() { const std::string game = g_LastLoadedPath; Load(game.c_str()); }; // Load stops it at its entry again
    gdb.Listen(gdbPort, gdbHost);
  }

  if (game) {
    if (Load(game))
      load4firsttime = false;
  } else {
    printf("Usage: nuance [--gdb [HOST:]PORT] <rom_file>\n");
    printf("  Supported formats: .run, .cd, .nuon, .cof, .iso, .img, .zip, .7z, .chd\n");
    printf("  --gdb PORT: wait for a debugger (GDB remote protocol) on 127.0.0.1:PORT (or HOST:PORT)\n");
  }

  nuonEnv.videoDisplayCycleCount = 0;
  nuonEnv.MPE3wait_fieldCounter = 0;

  while (!bQuit)
  {
    display.MessagePump();

    // while the debugger has the target stopped, this waits for its packets
    if (gdb.Listening() && !gdb.Poll(gdb.Stopped() ? 15 : 0))
      bQuit = true; // the debugger killed the program

    uint64 cycles = 0;
    while (bRun && !gdb.Stopped() && !nuonEnv.trigger_render_video)
    {
      cycles++;

      nuonEnv.ExecuteCycle();

      if (gdb.Connected() && gdb.CheckStop())
        break;

      if ((cycles % 500) == 0)
      {
        static uint64 last_time0 = useconds_since_start();
        static uint64 last_time1 = useconds_since_start();
        static uint64 last_time2 = useconds_since_start();
        static uint64 last_time3 = useconds_since_start();
        static uint64 last_time4 = useconds_since_start();
        const uint64 new_time = useconds_since_start();

        if (nuonEnv.timer_rate[0] > 0) {
          if (new_time >= last_time0 + (uint64)nuonEnv.timer_rate[0]) {
            nuonEnv.ScheduleInterrupt(INT_SYSTIMER0);
            last_time0 = new_time;
          }
        } else last_time0 = new_time;

        if (nuonEnv.timer_rate[1] > 0) {
          if (new_time >= last_time1 + (uint64)nuonEnv.timer_rate[1]) {
            nuonEnv.ScheduleInterrupt(INT_SYSTIMER1);
            last_time1 = new_time;
          }
        } else last_time1 = new_time;

        // sysTimer2 (User)
        if (nuonEnv.timer_rate[3] > 0) {
          if (new_time >= last_time4 + (uint64)nuonEnv.timer_rate[3]) {
            nuonEnv.ScheduleInterrupt(INT_SYSTIMER2);
            last_time4 += (uint64)nuonEnv.timer_rate[3];
            if (new_time - last_time4 > 50000)
              last_time4 = new_time;
          }
        } else last_time4 = new_time;

        if (nuonEnv.timer_rate[2] > 0) {
          if (new_time >= last_time2 + (uint64)nuonEnv.timer_rate[2]) {
            nuonEnv.OnVideoField();
            LiveAudio_Poll();   // live audio injection mailbox (liveaudio.h)
            last_time2 = new_time;
          }
        } else last_time2 = new_time;

        // audTimer - push one Nuon audio period into the host audio ring (byte-swapped), advance the
        // DMA half pointer, fire INT_AUDIO. Ring full -> skip this iteration
        if (nuonEnv.timer_rate[2] > 0) {
          if ((new_time >= last_time3 + (uint64)nuonEnv.timer_rate[2]) && nuonEnv.AudioPeriodRequested()) {
            if (nuonEnv.TryPushAudioPeriod())
              last_time3 = new_time;
          }
        } else last_time3 = new_time;

        nuonEnv.PumpSampleAudio(new_time);
      }

      nuonEnv.TriggerScheduledInterrupts();
    }

    if (nuonEnv.trigger_render_video)
    {
      static uint64 old_time = 0;
      static uint64 old_acc_time = 0;
      static int acc_kcs = 0;
      static uint64 acc_cycles = 0;
      acc_cycles += cycles;

      const uint64 new_time = useconds_since_start();
      if (new_time - old_acc_time > 2000000) {
        acc_kcs = (int)(acc_cycles * 1000 / (double)(new_time - old_acc_time));
        acc_cycles = 0;
        old_acc_time = new_time;
      }
      int fps = (old_time != 0) ? (int)(1000000.0 / (double)(new_time - old_time)) : 0;
      old_time = new_time;

      NuanceUI_UpdateTitle(acc_kcs, fps);
      OnDisplayPaint(0, 0);
      nuonEnv.trigger_render_video = false;
    }
    else if (!bRun || gdb.Stopped())
    {
      OnDisplayPaint(0, 0);
      if (!gdb.Stopped())
        usleep(16000);
    }
  }

  gdb.ReportExit(0);

  VideoCleanup();
  display.CleanUp();
  CleanupArchives();

  return 0;
}

#endif // !_WIN32
