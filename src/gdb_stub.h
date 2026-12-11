// GDB remote serial protocol server (--gdb PORT) for nuance-cli and the
// standalone builds.
//
// A debugger (LLDB, or GDB with NUON support) connects over TCP. The four
// MPEs are its threads 1 to 4 (named MPE0 to MPE3). Breakpoints are kept
// here and checked after every emulation cycle, so code memory is never
// patched and the JIT is off while a debugger is connected. Stopping is
// all-stop: every MPE stops.
//
// The frontend calls Poll() from its loop and runs no emulation cycles while
// Stopped(). While the target runs with a debugger connected, it calls
// CheckStop() after every cycle.

#ifndef GDB_STUB_H
#define GDB_STUB_H

#include <cstdint>
#include <set>
#include <string>

class NuonEnvironment;

class GdbStub
{
public:
  explicit GdbStub(NuonEnvironment &env) : env(env) {}
  ~GdbStub();

  // Listens on 127.0.0.1:port for debuggers; false on failure.
  bool Listen(int port);
  bool Listening() const { return listener != -1; }
  bool Connected() const { return conn != -1; }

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
  // has stopped (breakpoint, finished step or interrupt from the debugger).
  bool CheckStop();

  // The program ended (every MPE halted) or the emulator quits: tell the debugger.
  void ReportExit(int code);

  // Where the server's messages go (connected, went away, ...); default stderr.
  void (*onMessage)(const char *text) = nullptr;

private:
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

  int regThread = 4;          // thread (MPE + 1) for register access
  int stepThread = 0;         // 0: continuing; otherwise single-stepping this thread
  uint32_t stepFrom = 0;      // pcexec when the step started
  uint32_t stepCycles = 0;
  uint32_t resumedPc[4] = {}; // a breakpoint here is not hit again until the MPE moves
  uint32_t pollCounter = 0;

  int stopSignal = 5;         // SIGTRAP
  int stopThread = 4;
  bool stopAtBreakpoint = false;

  void Message(const char *fmt, ...);
  void Accept();
  void Disconnect(const char *why);
  void FlushCode();
  bool ReadInput(int waitMs);
  bool NextPacket(std::string &packet);
  void SendPacket(const std::string &data);
  void Stop(int signal, int thread, bool atBreakpoint);
  std::string StopReply() const;
  bool Serve(const std::string &packet);
  std::string Handle(const std::string &packet, bool &resume, bool &detach, bool &kill);
  std::string ReadRegister(int mpeIndex, int reg) const;
  bool WriteRegister(int mpeIndex, int reg, uint32_t value);
  std::string ReadMemory(int mpeIndex, uint32_t addr, uint32_t len) const;
  bool WriteMemory(int mpeIndex, uint32_t addr, const std::string &hex);
  void StartResume(bool step, int thread);
};

#endif
