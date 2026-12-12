// GDB remote serial protocol server (--gdb PORT) for nuance-cli, the
// standalone builds and the libretro core.
//
// A debugger (LLDB, or GDB with NUON support) connects over TCP. The four
// MPEs are its threads 1 to 4 (named MPE0 to MPE3). Breakpoints are kept
// here and checked after every emulation cycle, so code memory is never
// patched and the JIT is off while a debugger is connected. Stopping is
// all-stop: every MPE stops.
//
// The frontend calls Poll() from its loop and runs no emulation cycles while
// Stopped(). While the target runs with a debugger connected, it calls
// CheckStop() after every cycle. The server also hooks the emulation through
// NuonEnvironment (debugAfterPacket, debugEvent, debugOutput) while a
// debugger is connected: for crashes, watchpoints, hardware event
// breakpoints and the program's kprintf output.

#ifndef GDB_STUB_H
#define GDB_STUB_H

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

class NuonEnvironment;

class GdbStub
{
public:
  explicit GdbStub(NuonEnvironment &env) : env(env) {}
  ~GdbStub();

  // --gdb's argument: PORT, or HOST:PORT to listen on another address than
  // 127.0.0.1. False if it is not one of those.
  static bool ParseAddress(const char *arg, std::string &host, int &port);

  // Listens on host:port (127.0.0.1 when host is empty) for debuggers; false
  // on failure.
  bool Listen(int port, const std::string &host = std::string());
  bool Listening() const { return listener != -1; }
  bool Connected() const { return conn != -1; }

  // The program file (COFF, .run or .cd): its sections tell which overlay an
  // MPE runs from its local memory.
  void SetProgram(const std::string &path);

  // Stops the target (a program that was just loaded, at its entry point)
  // until a debugger continues it.
  void Hold();
  // The target must not run: a debugger stopped it or it waits for one.
  bool Stopped() const { return stopped; }

  // Accepts a debugger and, while the target is stopped, answers its packets
  // for up to waitMs milliseconds (-1: until the target may run again).
  // A debugger that connects while the target runs stops it. False when the
  // debugger killed the target: the frontend should quit.
  bool Poll(int waitMs);

  // Call after every emulation cycle while connected: true when the target
  // has stopped (breakpoint, finished step, crash, watchpoint, event
  // breakpoint or interrupt from the debugger).
  bool CheckStop();

  // The program ended (every MPE halted) or the emulator quits: tell the debugger.
  void ReportExit(int code);

  // Where the server's messages go (connected, went away, ...); default stderr.
  void (*onMessage)(const char *text) = nullptr;
  // Frontend services for the monitor commands; a command whose service is
  // not set says so. onReset reloads the program, which calls Hold().
  std::function<bool(const char *file)> onScreenshot;
  std::function<void()> onReset;

private:
  struct Section
  {
    std::string name;
    uint32_t vaddr, paddr, size;
  };
  struct Watch
  {
    uint32_t addr, len;
    int mpeIndex;               // whose local memory, for addresses there
    std::vector<uint8_t> value; // the bytes as last seen
  };

  NuonEnvironment &env;
  intptr_t listener = -1;     // sockets (SOCKET on Windows)
  intptr_t conn = -1;
  int port = 0;
  std::string rx;             // received bytes not yet handled
  bool noAck = false;
  bool pendingNoAck = false;
  bool stopped = false;
  bool awaitingStop = false;  // the debugger resumed the target and waits for its stop reply
  bool savedAllowCompile = false;
  std::set<uint32_t> breakpoints;
  std::vector<Watch> watches;

  // event breakpoints (monitor break ...)
  bool breakAnyBios = false;
  std::set<int> breakBios;    // BIOS call indices
  uint32_t breakInterrupts = 0; // intsrc bits
  bool breakComm = false, breakDma = false;
  int breakFields = 0;        // video fields still to go, 0: off

  bool resetPending = false;
  std::string programPath;
  std::vector<Section> programSections;

  int regThread = 4;          // thread (MPE + 1) for register access
  int stepThread = 0;         // 0: continuing; otherwise single-stepping this thread
  uint32_t stepFrom = 0;      // pcexec when the step started
  uint32_t stepCycles = 0;
  uint32_t resumedPc[4] = {}; // a breakpoint here is not hit again until the MPE moves
  uint32_t lastExcep[4] = {}; // excepsrc as last seen: new bits are a crash
  uint32_t pollCounter = 0;

  int stopSignal = 5;         // SIGTRAP
  int stopThread = 4;
  bool stopAtBreakpoint = false;
  bool stopAtWatch = false;
  uint32_t stopWatchAddr = 0;
  std::string stopDescription; // why, for LLDB (reason:exception)

  // a stop found by a hook in the middle of a cycle, made by CheckStop
  bool pending = false;
  int pendingSignal = 5, pendingThread = 4;
  std::string pendingDescription;
  bool pendingWatch = false;
  uint32_t pendingWatchAddr = 0;

  void Message(const char *fmt, ...);
  void Accept();
  void Disconnect(const char *why);
  void FlushCode();
  void InstallHooks(bool on);
  bool ReadInput(int waitMs);
  bool NextPacket(std::string &packet);
  void SendPacket(const std::string &data);
  void SendOutput(const std::string &text);
  void Stop(int signal, int thread, bool atBreakpoint, const std::string &description = std::string(),
            bool atWatch = false, uint32_t watchAddr = 0);
  void Pend(int signal, int thread, const std::string &description, bool atWatch = false, uint32_t watchAddr = 0);
  std::string StopReply() const;
  std::string ThreadName(int thread) const;
  bool Serve(const std::string &packet);
  std::string Handle(const std::string &packet, bool &resume, bool &detach, bool &kill);
  std::string Monitor(const std::string &command);
  std::string MonitorBreak(const std::vector<std::string> &args);
  std::string MemoryRegionInfo(uint32_t addr) const;
  const Section *ResidentOverlay(int mpeIndex, uint32_t addr) const;
  std::string WriteBiosSymbols(const std::string &file) const;
  std::string ReadRegister(int mpeIndex, int reg) const;
  bool WriteRegister(int mpeIndex, int reg, uint32_t value);
  std::string ReadMemory(int mpeIndex, uint32_t addr, uint32_t len) const;
  bool WriteMemory(int mpeIndex, uint32_t addr, const std::string &hex);
  void StartResume(bool step, int thread);

  // the emulation's hooks while a debugger is connected
  bool AfterPacket(int mpeIndex);
  void Event(int kind, int mpeIndex, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
  void Output(const char *text);
  static GdbStub *active;
  static bool HookAfterPacket(uint32_t mpeIndex);
  static void HookEvent(int kind, uint32_t mpeIndex, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
  static void HookOutput(const char *text);
};

#endif
