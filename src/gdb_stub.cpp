// GDB remote serial protocol server: see gdb_stub.h.

#ifdef _WIN32
// before basetypes.h, which brings in windows.h (and with it the old winsock.h)
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "basetypes.h"
#include "gdb_stub.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "mpe.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"

#ifdef _WIN32
typedef SOCKET socket_t;
#define CloseSocket closesocket
#else
typedef int socket_t;
#define CloseSocket close
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0 // Windows has no SIGPIPE; macOS gets SO_NOSIGPIPE on the socket instead
#endif

// The registers the debugger sees, in its numbering. Scalar registers and the
// registers that follow them in MPE::reg_union are read directly, the rest
// through the MPE's memory-mapped control registers (offset from MPE_CTRL_BASE).
namespace {

enum RegKind { REG_UNION, REG_PC, REG_CTRL };

struct RegDef
{
  const char *name;
  RegKind kind;
  uint32_t where;       // reg_union index or control register offset
  int dwarf;            // -1: none
  const char *generic;  // LLDB/GDB generic role, or nullptr
  const char *group;
};

const RegDef regDefs[] = {
  {"r0", REG_UNION, 0, 0, nullptr, "general"}, {"r1", REG_UNION, 1, 1, nullptr, "general"},
  {"r2", REG_UNION, 2, 2, nullptr, "general"}, {"r3", REG_UNION, 3, 3, nullptr, "general"},
  {"r4", REG_UNION, 4, 4, nullptr, "general"}, {"r5", REG_UNION, 5, 5, nullptr, "general"},
  {"r6", REG_UNION, 6, 6, nullptr, "general"}, {"r7", REG_UNION, 7, 7, nullptr, "general"},
  {"r8", REG_UNION, 8, 8, nullptr, "general"}, {"r9", REG_UNION, 9, 9, nullptr, "general"},
  {"r10", REG_UNION, 10, 10, nullptr, "general"}, {"r11", REG_UNION, 11, 11, nullptr, "general"},
  {"r12", REG_UNION, 12, 12, nullptr, "general"}, {"r13", REG_UNION, 13, 13, nullptr, "general"},
  {"r14", REG_UNION, 14, 14, nullptr, "general"}, {"r15", REG_UNION, 15, 15, nullptr, "general"},
  {"r16", REG_UNION, 16, 16, nullptr, "general"}, {"r17", REG_UNION, 17, 17, nullptr, "general"},
  {"r18", REG_UNION, 18, 18, nullptr, "general"}, {"r19", REG_UNION, 19, 19, nullptr, "general"},
  {"r20", REG_UNION, 20, 20, nullptr, "general"}, {"r21", REG_UNION, 21, 21, nullptr, "general"},
  {"r22", REG_UNION, 22, 22, nullptr, "general"}, {"r23", REG_UNION, 23, 23, nullptr, "general"},
  {"r24", REG_UNION, 24, 24, nullptr, "general"}, {"r25", REG_UNION, 25, 25, nullptr, "general"},
  {"r26", REG_UNION, 26, 26, nullptr, "general"}, {"r27", REG_UNION, 27, 27, nullptr, "general"},
  {"r28", REG_UNION, 28, 28, nullptr, "general"}, {"r29", REG_UNION, 29, 29, nullptr, "general"},
  {"r30", REG_UNION, 30, 30, "fp", "general"},  // frame pointer of compiled code
  {"r31", REG_UNION, 31, 31, "sp", "general"},  // stack pointer of compiled code
  {"pc", REG_PC, 0, -1, "pc", "general"},       // pcexec
  {"cc", REG_UNION, 32, -1, "flags", "general"},
  {"rc0", REG_UNION, 33, -1, nullptr, "general"},
  {"rc1", REG_UNION, 34, -1, nullptr, "general"},
  {"rx", REG_UNION, 35, -1, nullptr, "general"},
  {"ry", REG_UNION, 36, -1, nullptr, "general"},
  {"ru", REG_UNION, 37, -1, nullptr, "general"},
  {"rv", REG_UNION, 38, -1, nullptr, "general"},
  {"rz", REG_UNION, 39, 32, "ra", "general"},   // return address
  {"rzi1", REG_UNION, 40, -1, nullptr, "general"},
  {"rzi2", REG_UNION, 41, -1, nullptr, "general"},
  {"xyctl", REG_UNION, 42, -1, nullptr, "general"},
  {"uvctl", REG_UNION, 43, -1, nullptr, "general"},
  {"xyrange", REG_UNION, 44, -1, nullptr, "general"},
  {"uvrange", REG_UNION, 45, -1, nullptr, "general"},
  {"acshift", REG_UNION, 46, -1, nullptr, "general"},
  {"svshift", REG_UNION, 47, -1, nullptr, "general"},
  {"mpectl", REG_CTRL, 0x000, -1, nullptr, "control"},
  {"excepsrc", REG_CTRL, 0x010, -1, nullptr, "control"},
  {"excephalten", REG_CTRL, 0x030, -1, nullptr, "control"},
  {"pcfetch", REG_CTRL, 0x050, -1, nullptr, "control"},
  {"pcroute", REG_CTRL, 0x060, -1, nullptr, "control"},
  {"intvec1", REG_CTRL, 0x0B0, -1, nullptr, "control"},
  {"intvec2", REG_CTRL, 0x0C0, -1, nullptr, "control"},
  {"intsrc", REG_CTRL, 0x0D0, -1, nullptr, "control"},
  {"intctl", REG_CTRL, 0x0F0, -1, nullptr, "control"},
  {"inten1", REG_CTRL, 0x100, -1, nullptr, "control"},
  {"inten2sel", REG_CTRL, 0x130, -1, nullptr, "control"},
  {"xybase", REG_CTRL, 0x230, -1, nullptr, "control"},
  {"uvbase", REG_CTRL, 0x280, -1, nullptr, "control"},
  {"linpixctl", REG_CTRL, 0x2A0, -1, nullptr, "control"},
  {"clutbase", REG_CTRL, 0x2B0, -1, nullptr, "control"},
  {"sp", REG_CTRL, 0x2E0, -1, nullptr, "control"},          // the push/pop stack, not r31
  {"dabreak", REG_CTRL, 0x2F0, -1, nullptr, "control"},
};
const int numRegs = (int)(sizeof(regDefs) / sizeof(regDefs[0]));
const int pcRegNum = 32;

const char hexDigits[] = "0123456789abcdef";

std::string Hex32(uint32_t v) // big-endian, as the target stores it
{
  std::string s(8, '0');
  for (int i = 7; i >= 0; i--, v >>= 4)
    s[i] = hexDigits[v & 15];
  return s;
}

std::string HexBytes(const std::string &bytes)
{
  std::string s;
  for (unsigned char c : bytes)
  {
    s += hexDigits[c >> 4];
    s += hexDigits[c & 15];
  }
  return s;
}

int HexVal(char c)
{
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

uint32_t ParseHex(const std::string &s, size_t &pos)
{
  uint32_t v = 0;
  int d;
  while (pos < s.size() && (d = HexVal(s[pos])) >= 0)
  {
    v = (v << 4) | (uint32_t)d;
    pos++;
  }
  return v;
}

std::string TargetXml()
{
  std::string x =
    "<?xml version=\"1.0\"?>\n<!DOCTYPE target SYSTEM \"gdb-target.dtd\">\n"
    "<target version=\"1.0\">\n  <architecture>nuon</architecture>\n"
    "  <feature name=\"org.nuance.nuon.mpe\">\n";
  for (int i = 0; i < numRegs; i++)
  {
    const RegDef &r = regDefs[i];
    char line[256];
    snprintf(line, sizeof(line),
             "    <reg name=\"%s\" bitsize=\"32\" regnum=\"%d\" type=\"%s\" group=\"%s\"",
             r.name, i, i == pcRegNum ? "code_ptr" : (r.generic && !strcmp(r.generic, "sp")) ? "data_ptr" : "uint32",
             r.group);
    x += line;
    if (r.dwarf >= 0)
    {
      snprintf(line, sizeof(line), " dwarf_regnum=\"%d\"", r.dwarf);
      x += line;
    }
    if (r.generic)
    {
      x += " generic=\"";
      x += r.generic;
      x += "\"";
    }
    x += "/>\n";
  }
  x += "  </feature>\n</target>\n";
  return x;
}

std::string RegisterInfo(int i) // LLDB's qRegisterInfo, for debuggers without XML support
{
  const RegDef &r = regDefs[i];
  char s[256];
  snprintf(s, sizeof(s), "name:%s;bitsize:32;offset:%d;encoding:uint;format:hex;set:%s;", r.name, i * 4,
           !strcmp(r.group, "general") ? "General Purpose Registers" : "Control Registers");
  std::string out = s;
  if (r.dwarf >= 0)
  {
    snprintf(s, sizeof(s), "ehframe:%d;dwarf:%d;", r.dwarf, r.dwarf);
    out += s;
  }
  if (r.generic)
  {
    out += "generic:";
    out += r.generic;
    out += ";";
  }
  return out;
}

} // namespace

namespace {

std::string SocketErrorText()
{
#ifdef _WIN32
  return "error " + std::to_string(WSAGetLastError());
#else
  return strerror(errno);
#endif
}

// Waits up to waitMs milliseconds (-1: for ever) until the socket can be read
bool WaitReadable(intptr_t sock, int waitMs)
{
  fd_set fds;
  FD_ZERO(&fds);
  FD_SET((socket_t)sock, &fds);
  timeval tv = {waitMs / 1000, (waitMs % 1000) * 1000};
  return select((int)sock + 1, &fds, nullptr, nullptr, waitMs < 0 ? nullptr : &tv) > 0;
}

} // namespace

GdbStub::~GdbStub()
{
  if (conn != -1) CloseSocket((socket_t)conn);
  if (listener != -1) CloseSocket((socket_t)listener);
}

void GdbStub::Message(const char *fmt, ...)
{
  char text[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(text, sizeof(text), fmt, ap);
  va_end(ap);
  if (onMessage)
    onMessage(text);
  else
    fprintf(stderr, "gdb: %s\n", text);
}

bool GdbStub::Listen(int port_)
{
#ifdef _WIN32
  static bool wsaStarted = false;
  WSADATA wsa;
  if (!wsaStarted && WSAStartup(MAKEWORD(2, 2), &wsa) == 0)
    wsaStarted = true;
#endif
  port = port_;
  const socket_t s = socket(AF_INET, SOCK_STREAM, 0);
  if (s == (socket_t)-1)
  {
    Message("cannot listen on port %d: %s", port, SocketErrorText().c_str());
    return false;
  }
#ifndef _WIN32
  const int one = 1; // a restarted server gets its port back at once (on Windows this would share it)
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons((uint16_t)port);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(s, (sockaddr *)&addr, sizeof(addr)) < 0 || listen(s, 1) < 0)
  {
    Message("cannot listen on port %d: %s", port, SocketErrorText().c_str());
    CloseSocket(s);
    return false;
  }
  listener = (intptr_t)s;
  Message("waiting for a debugger on 127.0.0.1:%d", port);
  return true;
}

void GdbStub::Accept()
{
  const socket_t c = accept((socket_t)listener, nullptr, nullptr);
  if (c == (socket_t)-1)
    return;
  const int one = 1;
  setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
#ifdef SO_NOSIGPIPE
  setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
  conn = (intptr_t)c;
  rx.clear();
  noAck = pendingNoAck = awaitingStop = false;
  breakpoints.clear();

  // breakpoints are checked between interpreted packets
  savedAllowCompile = env.compilerOptions.bAllowCompile;
  env.compilerOptions.bAllowCompile = false;
  FlushCode();

  if (!stopped)
    Stop(2, 4, false); // SIGINT, as for an interrupt: the debugger finds the target stopped
  Message("debugger connected");
}

// The debugger is gone (detach, kill or a closed connection): the target runs on
void GdbStub::Disconnect(const char *why)
{
  CloseSocket((socket_t)conn);
  conn = -1;
  rx.clear();
  breakpoints.clear();
  stepThread = 0;
  awaitingStop = false;
  stopped = false;
  env.compilerOptions.bAllowCompile = savedAllowCompile;
  if (savedAllowCompile)
    FlushCode(); // packets decoded while connected are marked never to be compiled
  if (why)
    Message("%s", why);
}

// Drops all decoded and compiled code, which is then decoded again under the
// current compiler setting
void GdbStub::FlushCode()
{
  for (int i = 0; i < 4; i++)
  {
    env.mpe[i].InvalidateICache();
    env.mpe[i].nativeCodeCache.Flush();
  }
}

// Appends what the debugger sent within waitMs to rx; false when it went away
bool GdbStub::ReadInput(int waitMs)
{
  if (!WaitReadable(conn, waitMs))
    return true;
  char buf[4096];
  const int n = (int)recv((socket_t)conn, buf, sizeof(buf), 0);
  if (n <= 0)
  {
    Disconnect("debugger went away; running on");
    return false;
  }
  rx.append(buf, (size_t)n);
  return true;
}

// Takes one packet ("$data#cs") out of rx, acknowledging it unless in no-ack
// mode. A lone 0x03 (interrupt) is returned as "\x03".
bool GdbStub::NextPacket(std::string &packet)
{
  const size_t start = rx.find_first_of("$\x03");
  if (start == std::string::npos)
  {
    rx.clear(); // '+', '-' and noise
    return false;
  }
  rx.erase(0, start);
  if (rx[0] == 0x03)
  {
    rx.erase(0, 1);
    packet = "\x03";
    return true;
  }
  const size_t hash = rx.find('#');
  if (hash == std::string::npos || rx.size() < hash + 3)
    return false; // the rest has not arrived yet
  packet = rx.substr(1, hash - 1);
  rx.erase(0, hash + 3);
  if (!noAck)
    send((socket_t)conn, "+", 1, MSG_NOSIGNAL);
  return true;
}

// A '-' from the debugger would ask for the packet again, but TCP does not
// lose it, so the acknowledgement is not waited for (and ignored by NextPacket)
void GdbStub::SendPacket(const std::string &data)
{
  uint8_t sum = 0;
  for (unsigned char c : data)
    sum += c;
  std::string out = "$" + data + "#";
  out += hexDigits[sum >> 4];
  out += hexDigits[sum & 15];
  send((socket_t)conn, out.data(), (int)out.size(), MSG_NOSIGNAL);
}

void GdbStub::Stop(int signal, int thread, bool atBreakpoint)
{
  stopped = true;
  stopSignal = signal;
  stopThread = thread;
  stopAtBreakpoint = atBreakpoint;
  stepThread = 0;
  regThread = thread;
  if (awaitingStop)
  {
    awaitingStop = false;
    SendPacket(StopReply());
  }
}

void GdbStub::Hold()
{
  Stop(5, 4, false);
}

std::string GdbStub::StopReply() const
{
  char s[128];
  const MPE &m = env.mpe[stopThread - 1];
  snprintf(s, sizeof(s), "T%02xthread:%x;name:MPE%d;%02x:%s;%s", stopSignal, stopThread, stopThread - 1,
           pcRegNum, Hex32(m.pcexec & ~1u).c_str(), stopAtBreakpoint ? "swbreak:;" : "");
  return s;
}


bool GdbStub::Poll(int waitMs)
{
  using Clock = std::chrono::steady_clock;
  const Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(waitMs > 0 ? waitMs : 0);

  // one debugger at a time: another one is turned away instead of waiting unanswered
  if (conn != -1 && listener != -1 && WaitReadable(listener, 0))
  {
    const socket_t other = accept((socket_t)listener, nullptr, nullptr);
    if (other != (socket_t)-1)
      CloseSocket(other);
  }

  for (;;)
  {
    int left = -1;
    if (waitMs >= 0)
    {
      const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
      left = ms > 0 ? (int)ms : 0;
    }

    if (conn == -1)
    {
      // only a target that waits for a debugger waits here
      if (listener == -1 || !WaitReadable(listener, stopped ? left : 0))
        return true;
      Accept();
      continue;
    }
    if (!stopped)
    {
      ReadInput(0); // CheckStop finds an interrupt there
      return true;
    }

    std::string packet;
    while (stopped && conn != -1 && NextPacket(packet))
      if (!Serve(packet))
        return false;
    if (!stopped || conn == -1 || left == 0)
      return true;
    ReadInput(left);
  }
}

// Answers one packet while the target is stopped; false after a kill
bool GdbStub::Serve(const std::string &packet)
{
  if (packet == "\x03")
    return true; // already stopped
  bool resume = false, detach = false, kill = false;
  const std::string reply = Handle(packet, resume, detach, kill);
  if (kill)
  {
    SendPacket("X09"); // LLDB waits for the exit; GDB ignores it
    Disconnect(nullptr);
    return false;
  }
  if (detach)
  {
    SendPacket("OK");
    Disconnect("debugger detached; running on");
    return true;
  }
  if (resume)
  {
    stopped = false;
    awaitingStop = true; // the stop reply goes out when the target stops
    return true;
  }
  SendPacket(reply);
  if (pendingNoAck)
  {
    noAck = true;
    pendingNoAck = false;
  }
  return true;
}

std::string GdbStub::ReadRegister(int mpeIndex, int reg) const
{
  if (reg < 0 || reg >= numRegs)
    return "";
  MPE &m = env.mpe[mpeIndex];
  const RegDef &r = regDefs[reg];
  switch (r.kind)
  {
  case REG_UNION: return Hex32(m.reg_union[r.where]);
  case REG_PC: return Hex32(m.pcexec & ~1u);
  case REG_CTRL: return Hex32(m.ReadControlRegister(r.where, m.reg_union));
  }
  return "";
}

bool GdbStub::WriteRegister(int mpeIndex, int reg, uint32_t value)
{
  if (reg < 0 || reg >= numRegs)
    return false;
  MPE &m = env.mpe[mpeIndex];
  const RegDef &r = regDefs[reg];
  switch (r.kind)
  {
  case REG_UNION: m.reg_union[r.where] = value; break;
  case REG_PC: m.WriteControlRegister(0x70, value); break;
  case REG_CTRL: m.WriteControlRegister(r.where, value); break;
  }
  return true;
}

std::string GdbStub::ReadMemory(int mpeIndex, uint32_t addr, uint32_t len) const
{
  std::string bytes;
  for (uint32_t i = 0; i < len; i++)
  {
    const uint32_t a = addr + i;
    if ((a & 0xFFF00000u) == MPE_CTRL_BASE) // control registers: whole words
    {
      MPE &m = env.mpe[mpeIndex];
      const uint32_t w = m.ReadControlRegister((a & ~3u) - MPE_CTRL_BASE, m.reg_union);
      bytes += (char)(w >> (24 - 8 * (a & 3)));
      continue;
    }
    const uint8_t *p = (const uint8_t *)env.GetPointerToMemory((uint32_t)mpeIndex, a, true);
    if (!p)
      break;
    bytes += (char)*p;
  }
  return bytes;
}

bool GdbStub::WriteMemory(int mpeIndex, uint32_t addr, const std::string &hex)
{
  const uint32_t len = (uint32_t)(hex.size() / 2);
  for (uint32_t i = 0; i < len; i++)
  {
    uint8_t *p = (uint8_t *)env.GetPointerToMemory((uint32_t)mpeIndex, addr + i, true);
    const int hi = HexVal(hex[2 * i]), lo = HexVal(hex[2 * i + 1]);
    if (!p || hi < 0 || lo < 0)
      return false;
    *p = (uint8_t)(hi << 4 | lo);
  }
  // decoded packets of code that was overwritten must go
  for (int i = 0; i < 4; i++)
  {
    env.mpe[i].UpdateInvalidateRegion(addr, len ? len : 1);
    env.mpe[i].InvalidateICacheRegion(addr, addr + (len ? len : 1) - 1);
  }
  return true;
}

void GdbStub::StartResume(bool step, int thread)
{
  stepThread = step ? (thread > 0 && thread <= 4 ? thread : regThread) : 0;
  if (stepThread)
  {
    stepFrom = env.mpe[stepThread - 1].pcexec & ~1u;
    stepCycles = 0;
  }
  for (int i = 0; i < 4; i++)
    resumedPc[i] = env.mpe[i].pcexec & ~1u;
  stopAtBreakpoint = false;
}

bool GdbStub::CheckStop()
{
  if (conn == -1)
    return false;

  if ((++pollCounter & 4095) == 0 && !ReadInput(0))
    return false;
  const size_t brk = rx.find('\x03');
  if (brk != std::string::npos)
  {
    rx.erase(brk, 1);
    Stop(2, regThread, false); // SIGINT
    return true;
  }

  if (stepThread)
  {
    const MPE &m = env.mpe[stepThread - 1];
    if ((m.pcexec & ~1u) != stepFrom || ++stepCycles > 1000000)
    {
      Stop(5, stepThread, false);
      return true;
    }
  }

  if (!breakpoints.empty())
    for (int i = 0; i < 4; i++)
    {
      const MPE &m = env.mpe[i];
      if (!(m.mpectl & MPECTRL_MPEGO))
        continue;
      const uint32_t pc = m.pcexec & ~1u;
      if (pc == resumedPc[i])
        continue;
      resumedPc[i] = 1; // moved on: the next visit to the same address counts
      if (breakpoints.count(pc))
      {
        Stop(5, i + 1, true);
        return true;
      }
    }
  return false;
}

void GdbStub::ReportExit(int code)
{
  if (conn == -1)
    return;
  char s[8];
  snprintf(s, sizeof(s), "W%02x", code & 0xFF);
  SendPacket(s);
  Disconnect(nullptr);
}

std::string GdbStub::Handle(const std::string &p, bool &resume, bool &detach, bool &kill)
{
  const int mpeIndex = regThread - 1;
  size_t pos;

  if (p == "?")
    return StopReply();

  if (p.compare(0, 10, "qSupported") == 0)
    return "PacketSize=4000;qXfer:features:read+;QStartNoAckMode+;vContSupported+;swbreak+;hwbreak+";
  if (p == "QStartNoAckMode")
  {
    pendingNoAck = true; // after this OK has been acknowledged
    return "OK";
  }
  if (p.compare(0, 31, "qXfer:features:read:target.xml:") == 0)
  {
    pos = 31;
    const uint32_t offset = ParseHex(p, pos);
    pos++; // ','
    const uint32_t length = ParseHex(p, pos);
    static const std::string xml = TargetXml();
    if (offset >= xml.size())
      return "l";
    const std::string part = xml.substr(offset, length);
    return (offset + part.size() >= xml.size() ? "l" : "m") + part;
  }
  if (p == "qHostInfo" || p == "qProcessInfo")
    return std::string(p == "qProcessInfo" ? "pid:1;" : "") + "triple:" +
           HexBytes("nuon-unknown-unknown") + ";endian:big;ptrsize:4;";
  if (p.compare(0, 13, "qRegisterInfo") == 0)
  {
    pos = 13;
    const uint32_t n = ParseHex(p, pos);
    return n < (uint32_t)numRegs ? RegisterInfo((int)n) : "E45";
  }
  if (p == "qfThreadInfo")
    return "m1,2,3,4";
  if (p.compare(0, 15, "qThreadStopInfo") == 0) // LLDB: why a thread stopped, and its name
  {
    pos = 15;
    const uint32_t t = ParseHex(p, pos);
    if (t < 1 || t > 4)
      return "E01";
    if ((int)t == stopThread)
      return StopReply();
    char s[32];
    snprintf(s, sizeof(s), "T00thread:%x;name:MPE%u;", t, t - 1); // signal 0: no reason of its own
    return s;
  }
  if (p == "qsThreadInfo")
    return "l";
  if (p == "qC")
  {
    char s[16];
    snprintf(s, sizeof(s), "QC%x", regThread);
    return s;
  }
  if (p.compare(0, 17, "qThreadExtraInfo,") == 0)
  {
    pos = 17;
    const uint32_t t = ParseHex(p, pos);
    if (t < 1 || t > 4)
      return "E01";
    char s[64];
    snprintf(s, sizeof(s), "MPE%u %s", t - 1, (env.mpe[t - 1].mpectl & MPECTRL_MPEGO) ? "running" : "halted");
    return HexBytes(s);
  }
  if (p == "qAttached")
    return "1";
  if (p == "qOffsets")
    return "Text=0;Data=0;Bss=0";
  if (p == "qSymbol::")
    return "OK";
  if (p[0] == 'H' && p.size() >= 2)
  {
    pos = 2;
    const bool any = p.compare(2, 2, "-1") == 0 || p.compare(2, std::string::npos, "0") == 0;
    const uint32_t t = any ? 0 : ParseHex(p, pos);
    if (p[1] == 'g' && t >= 1 && t <= 4)
      regThread = (int)t;
    return "OK";
  }
  if (p[0] == 'T')
  {
    pos = 1;
    const uint32_t t = ParseHex(p, pos);
    return t >= 1 && t <= 4 ? "OK" : "E01";
  }

  if (p == "g")
  {
    std::string s;
    for (int i = 0; i < numRegs; i++)
      s += ReadRegister(mpeIndex, i);
    return s;
  }
  if (p[0] == 'G')
  {
    for (int i = 0; i < numRegs && 1 + (size_t)i * 8 + 8 <= p.size(); i++)
    {
      pos = 1 + (size_t)i * 8;
      std::string word = p.substr(pos, 8);
      size_t wp = 0;
      WriteRegister(mpeIndex, i, ParseHex(word, wp));
    }
    return "OK";
  }
  if (p[0] == 'p')
  {
    pos = 1;
    const uint32_t n = ParseHex(p, pos);
    // LLDB may add ";thread:N;"
    const size_t th = p.find("thread:");
    int m = mpeIndex;
    if (th != std::string::npos)
    {
      size_t tp = th + 7;
      const uint32_t t = ParseHex(p, tp);
      if (t >= 1 && t <= 4) m = (int)t - 1;
    }
    const std::string v = ReadRegister(m, (int)n);
    return v.empty() ? "E45" : v;
  }
  if (p[0] == 'P')
  {
    pos = 1;
    const uint32_t n = ParseHex(p, pos);
    if (pos >= p.size() || p[pos] != '=')
      return "E01";
    pos++;
    const uint32_t v = ParseHex(p, pos);
    int m = mpeIndex;
    const size_t th = p.find("thread:");
    if (th != std::string::npos)
    {
      size_t tp = th + 7;
      const uint32_t t = ParseHex(p, tp);
      if (t >= 1 && t <= 4) m = (int)t - 1;
    }
    return WriteRegister(m, (int)n, v) ? "OK" : "E45";
  }

  if (p[0] == 'm')
  {
    pos = 1;
    const uint32_t addr = ParseHex(p, pos);
    pos++;
    const uint32_t len = ParseHex(p, pos);
    const std::string bytes = ReadMemory(mpeIndex, addr, len > 0x2000 ? 0x2000 : len);
    return bytes.empty() && len ? "E14" : HexBytes(bytes);
  }
  if (p[0] == 'M')
  {
    pos = 1;
    const uint32_t addr = ParseHex(p, pos);
    pos++;
    ParseHex(p, pos); // length: implied by the data
    if (pos >= p.size() || p[pos] != ':')
      return "E01";
    return WriteMemory(mpeIndex, addr, p.substr(pos + 1)) ? "OK" : "E14";
  }

  if (p[0] == 'Z' || p[0] == 'z')
  {
    if (p.size() < 2 || (p[1] != '0' && p[1] != '1'))
      return ""; // watchpoints: not supported
    pos = 3;
    const uint32_t addr = ParseHex(p, pos) & ~1u;
    if (p[0] == 'Z')
      breakpoints.insert(addr);
    else
      breakpoints.erase(addr);
    return "OK";
  }

  if (p == "c" || p[0] == 'C' || (p[0] == 'c' && p.size() > 1))
  {
    StartResume(false, 0);
    resume = true;
    return "";
  }
  if (p == "s" || p[0] == 'S' || (p[0] == 's' && p.size() > 1))
  {
    StartResume(true, regThread);
    resume = true;
    return "";
  }
  if (p == "vCont?")
    return "vCont;c;C;s;S";
  if (p.compare(0, 6, "vCont;") == 0)
  {
    // the first action that names a thread with s/S decides the step;
    // otherwise everything continues
    int stepT = 0;
    bool step = false;
    for (size_t i = 6; i < p.size();)
    {
      const char a = p[i];
      size_t end = p.find(';', i);
      if (end == std::string::npos) end = p.size();
      const std::string act = p.substr(i, end - i);
      if (a == 's' || a == 'S')
      {
        step = true;
        const size_t colon = act.find(':');
        if (colon != std::string::npos)
        {
          size_t tp = colon + 1;
          stepT = (int)ParseHex(act, tp);
        }
        break;
      }
      i = end + 1;
    }
    StartResume(step, step ? (stepT ? stepT : regThread) : 0);
    resume = true;
    return "";
  }

  if (p == "D" || p.compare(0, 2, "D;") == 0)
  {
    breakpoints.clear();
    detach = true;
    return "OK";
  }
  if (p == "k" || p.compare(0, 5, "vKill") == 0)
  {
    kill = true;
    return "";
  }
  return ""; // not supported
}
