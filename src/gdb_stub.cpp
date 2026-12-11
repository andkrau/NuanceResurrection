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
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "basetypes.h"
#include "gdb_stub.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "mpe.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"

extern const char *BiosRoutineNames[]; // bios.cpp: BIOS call i has its handler at ROM_BIOS_BASE + 2 * i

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

const int numBiosCalls = 256;

// intsrc bits by name, for monitor break interrupt and the stop descriptions
const char *const interruptNames[32] = {
  "exception", "software", nullptr, nullptr, "commrecv", "commxmit", "mdmadone", "mdmaready",
  "odmadone", "odmaready", nullptr, nullptr, "vdmadone", "vdmaready", nullptr, nullptr,
  "systimer2", "mdmaotf", "mdmadump", "mdmafinish", "iicperiph", "bduerror", "bdumbdone", "mcudctdone",
  "mcumbdone", "debug", "host", "audio", "gpio", "systimer0", "systimer1", "vidtimer"};

std::string Format(const char *fmt, ...)
{
  char text[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(text, sizeof(text), fmt, ap);
  va_end(ap);
  return text;
}

std::string InterruptList(uint32_t bits)
{
  std::string s;
  for (int i = 0; i < 32; i++)
    if (bits & (1u << i))
    {
      if (!s.empty())
        s += ",";
      s += interruptNames[i] ? interruptNames[i] : Format("bit%d", i);
    }
  return s;
}

// "MemAlloc", "_MemAlloc" and "memalloc" all name BIOS call MemAlloc; -1 if none does
int FindBiosCall(std::string name)
{
  while (!name.empty() && name[0] == '_')
    name.erase(0, 1);
  for (int i = 0; i < numBiosCalls; i++)
  {
    const char *const n = BiosRoutineNames[i];
    if (!n || strlen(n) != name.size())
      continue;
    size_t k = 0;
    while (k < name.size() && tolower((unsigned char)n[k]) == tolower((unsigned char)name[k]))
      k++;
    if (k == name.size())
      return i;
  }
  return -1;
}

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

std::vector<uint8_t> ReadFile(const std::string &path)
{
  std::vector<uint8_t> data;
  FILE *const f = fopen(path.c_str(), "rb");
  if (!f)
    return data;
  uint8_t buf[65536];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
    data.insert(data.end(), buf, buf + n);
  fclose(f);
  return data;
}

std::string ExecutableDir()
{
  char path[1024];
#ifdef _WIN32
  const long n = (long)GetModuleFileNameA(NULL, path, sizeof(path));
#elif defined(__linux__)
  const long n = (long)readlink("/proc/self/exe", path, sizeof(path) - 1);
#else
  const long n = -1;
#endif
  if (n <= 0 || n >= (long)sizeof(path))
    return "";
  path[n] = 0;
  const std::string s(path);
  const size_t slash = s.find_last_of("/\\");
  return slash == std::string::npos ? "" : s.substr(0, slash + 1);
}

std::string AbsolutePath(const std::string &file)
{
#ifdef _WIN32
  char path[1024];
  if (_fullpath(path, file.c_str(), sizeof(path)))
    return path;
#else
  if (char *const path = realpath(file.c_str(), nullptr)) // allocated: a fixed buffer would have to be PATH_MAX long
  {
    const std::string s = path;
    free(path);
    return s;
  }
#endif
  return file;
}

uint32_t BE32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint32_t BE16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }

// VM Labs COFF: a 20-byte file header, 44-byte section headers (their
// relocation and line number counts are 32-bit) and 18-byte symbols
const size_t coffHeaderSize = 20, coffSectionSize = 44, coffSymbolSize = 18;

struct CoffSection { std::string name; uint32_t paddr, vaddr, size, flags; };
struct CoffSymbol { std::string name; uint32_t value; };

bool CoffHeaderAt(const std::vector<uint8_t> &d, size_t off)
{
  if (off + coffHeaderSize > d.size() || BE16(&d[off]) != 0x0120)
    return false;
  const uint32_t nscns = BE16(&d[off + 2]), opthdr = BE16(&d[off + 16]);
  if (nscns == 0 || nscns > 200 || opthdr > 256)
    return false;
  const size_t first = off + coffHeaderSize + opthdr;
  if (first + nscns * coffSectionSize > d.size())
    return false;
  for (uint32_t i = 0; i < nscns; i++)
  {
    const uint8_t *const s = &d[first + i * coffSectionSize];
    if (BE32(s + 16) > 0x1000000 || off + BE32(s + 20) > d.size())
      return false;
  }
  return true;
}

// Where the COFF image is in a .cof, a .run (Bles) or a .cd (NUONROM-DISK)
// file: the first plausible COFF header
size_t FindCoff(const std::vector<uint8_t> &d)
{
  for (size_t off = 0; off + coffHeaderSize <= d.size(); off += 2)
    if (d[off] == 0x01 && d[off + 1] == 0x20 && CoffHeaderAt(d, off))
      return off;
  return std::string::npos;
}

void ReadCoff(const std::vector<uint8_t> &d, size_t off, std::vector<CoffSection> &sections, std::vector<CoffSymbol> *symbols)
{
  const uint32_t nscns = BE16(&d[off + 2]), symptr = BE32(&d[off + 8]), nsyms = BE32(&d[off + 12]);
  const size_t first = off + coffHeaderSize + BE16(&d[off + 16]);
  for (uint32_t i = 0; i < nscns; i++)
  {
    const uint8_t *const s = &d[first + i * coffSectionSize];
    CoffSection sec;
    sec.name.assign((const char *)s, strnlen((const char *)s, 8));
    sec.paddr = BE32(s + 8);
    sec.vaddr = BE32(s + 12);
    sec.size = BE32(s + 16);
    sec.flags = BE32(s + 40);
    sections.push_back(sec);
  }
  if (!symbols || !symptr)
    return;
  const size_t table = off + symptr, strings = table + (size_t)nsyms * coffSymbolSize;
  for (uint32_t i = 0; i < nsyms; i++)
  {
    const size_t e = table + (size_t)i * coffSymbolSize;
    if (e + coffSymbolSize > d.size())
      break;
    CoffSymbol sym;
    if (BE32(&d[e]) == 0) // the name is in the string table
    {
      const size_t at = strings + BE32(&d[e + 4]);
      if (at < d.size())
        sym.name.assign((const char *)&d[at], strnlen((const char *)&d[at], d.size() - at));
    }
    else
      sym.name.assign((const char *)&d[e], strnlen((const char *)&d[e], 8));
    sym.value = BE32(&d[e + 8]);
    const uint8_t sclass = d[e + 16], naux = d[e + 17];
    if ((sclass == 2 || sclass == 3 || sclass == 6) && !sym.name.empty() && sym.name[0] != '.') // external, static, label
      symbols->push_back(sym);
    i += naux;
  }
}

bool IsLocal(uint32_t addr) { return addr >= MPE_ADDR_SPACE_BASE && addr < MPE1_ADDR_BASE; }

// len bytes at addr are all in one of the memories (MPE local, main bus, system bus)
bool InMemory(uint32_t addr, uint32_t len)
{
  const bool known = IsLocal(addr) || (addr >= MAIN_BUS_BASE && addr < MAIN_BUS_BASE + MAIN_BUS_SIZE) ||
                     (addr >= SYSTEM_BUS_BASE && addr < SYSTEM_BUS_BASE + SYSTEM_BUS_SIZE);
  return known && len <= 0x800000u - (addr & 0x7FFFFFu);
}

std::string JsonString(const std::string &s)
{
  std::string out = "\"";
  for (char c : s)
  {
    if (c == '"' || c == '\\')
      out += '\\';
    if ((unsigned char)c >= 32)
      out += c;
  }
  return out + "\"";
}

std::vector<std::string> Words(const std::string &s)
{
  std::vector<std::string> words;
  size_t i = 0;
  while (i < s.size())
  {
    while (i < s.size() && s[i] == ' ')
      i++;
    const size_t start = i;
    while (i < s.size() && s[i] != ' ')
      i++;
    if (i > start)
      words.push_back(s.substr(start, i - start));
  }
  return words;
}

} // namespace

GdbStub *GdbStub::active = nullptr;

bool GdbStub::HookAfterPacket(uint32_t mpeIndex)
{
  return active && active->AfterPacket((int)mpeIndex);
}

void GdbStub::HookEvent(int kind, uint32_t mpeIndex, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
  if (active)
    active->Event(kind, (int)mpeIndex, a, b, c, d);
}

void GdbStub::HookOutput(const char *text)
{
  if (active)
    active->Output(text);
}

void GdbStub::InstallHooks(bool on)
{
  active = on ? this : nullptr;
  env.debugAfterPacket = on ? HookAfterPacket : nullptr;
  env.debugEvent = on ? HookEvent : nullptr;
  env.debugOutput = on ? HookOutput : nullptr;
}

GdbStub::~GdbStub()
{
  if (active == this)
    InstallHooks(false);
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

bool GdbStub::ParseAddress(const char *arg, std::string &host, int &port)
{
  const char *const colon = strrchr(arg, ':');
  const char *const number = colon ? colon + 1 : arg;
  char *end;
  const long p = strtol(number, &end, 10);
  if (!*number || *end || p <= 0 || p > 65535)
    return false;
  host = colon ? std::string(arg, colon - arg) : std::string();
  port = (int)p;
  return true;
}

bool GdbStub::Listen(int port_, const std::string &host)
{
#ifdef _WIN32
  static bool wsaStarted = false;
  WSADATA wsa;
  if (!wsaStarted && WSAStartup(MAKEWORD(2, 2), &wsa) == 0)
    wsaStarted = true;
#endif
  port = port_;
  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons((uint16_t)port);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (!host.empty())
  {
    addrinfo hints = {}, *found = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &found) != 0 || !found)
    {
      Message("cannot listen on %s:%d: unknown address", host.c_str(), port);
      return false;
    }
    addr.sin_addr = ((sockaddr_in *)found->ai_addr)->sin_addr;
    freeaddrinfo(found);
  }
  char shown[INET_ADDRSTRLEN] = "?";
  inet_ntop(AF_INET, &addr.sin_addr, shown, sizeof(shown));

  const socket_t s = socket(AF_INET, SOCK_STREAM, 0);
  if (s == (socket_t)-1)
  {
    Message("cannot listen on %s:%d: %s", shown, port, SocketErrorText().c_str());
    return false;
  }
#ifndef _WIN32
  const int one = 1; // a restarted server gets its port back at once (on Windows this would share it)
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
  if (bind(s, (sockaddr *)&addr, sizeof(addr)) < 0 || listen(s, 1) < 0)
  {
    Message("cannot listen on %s:%d: %s", shown, port, SocketErrorText().c_str());
    CloseSocket(s);
    return false;
  }
  listener = (intptr_t)s;
  Message("waiting for a debugger on %s:%d", shown, port);
  if (addr.sin_addr.s_addr != htonl(INADDR_LOOPBACK))
    Message("anyone who can reach %s:%d can control the emulator and read its memory", shown, port);
  return true;
}

void GdbStub::SetProgram(const std::string &path)
{
  programPath = path;
  programSections.clear();
  const std::vector<uint8_t> d = ReadFile(path);
  const size_t off = FindCoff(d);
  if (off == std::string::npos)
    return;
  std::vector<CoffSection> sections;
  ReadCoff(d, off, sections, nullptr);
  // overlays: sections that run from MPE local memory and are kept in DRAM until copied there
  for (const CoffSection &s : sections)
    if (s.size && IsLocal(s.vaddr) && InMemory(s.vaddr, s.size) && !IsLocal(s.paddr) && InMemory(s.paddr, s.size))
      programSections.push_back({s.name, s.vaddr, s.paddr, s.size});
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
  noAck = pendingNoAck = awaitingStop = pending = false;
  breakpoints.clear();

  // breakpoints are checked between interpreted packets
  savedAllowCompile = env.compilerOptions.bAllowCompile;
  env.compilerOptions.bAllowCompile = false;
  FlushCode();
  for (int i = 0; i < 4; i++)
    lastExcep[i] = env.mpe[i].excepsrc;
  InstallHooks(true);

  if (!stopped)
    Stop(2, 4, false); // SIGINT, as for an interrupt: the debugger finds the target stopped
  Message("debugger connected");
}

// The debugger is gone (detach, kill or a closed connection): the target runs on
void GdbStub::Disconnect(const char *why)
{
  InstallHooks(false);
  CloseSocket((socket_t)conn);
  conn = -1;
  rx.clear();
  breakpoints.clear();
  watches.clear();
  breakAnyBios = breakComm = breakDma = false;
  breakBios.clear();
  breakInterrupts = 0;
  breakFields = 0;
  resetPending = pending = false;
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

// Text for the debugger's console ("O" packets): the program's kprintf
// output while it runs, a monitor command's answer while it is stopped
void GdbStub::SendOutput(const std::string &text)
{
  for (size_t i = 0; i < text.size(); i += 512)
    SendPacket("O" + HexBytes(text.substr(i, 512)));
}

void GdbStub::Stop(int signal, int thread, bool atBreakpoint, const std::string &description, bool atWatch, uint32_t watchAddr)
{
  stopped = true;
  stopSignal = signal;
  stopThread = thread;
  stopAtBreakpoint = atBreakpoint;
  stopAtWatch = atWatch;
  stopWatchAddr = watchAddr;
  stopDescription = description;
  stepThread = 0;
  regThread = thread;
  if (awaitingStop)
  {
    awaitingStop = false;
    SendPacket(StopReply());
  }
}

// A stop found in the middle of a cycle; the first one counts
void GdbStub::Pend(int signal, int thread, const std::string &description, bool atWatch, uint32_t watchAddr)
{
  if (pending)
    return;
  pending = true;
  pendingSignal = signal;
  pendingThread = thread;
  pendingDescription = description;
  pendingWatch = atWatch;
  pendingWatchAddr = watchAddr;
}

void GdbStub::Hold()
{
  for (int i = 0; i < 4; i++)
    lastExcep[i] = env.mpe[i].excepsrc;
  pending = false;
  Stop(5, 4, false);
}

std::string GdbStub::ThreadName(int thread) const
{
  std::string name = Format("MPE%d", thread - 1);
  const uint32_t pc = env.mpe[thread - 1].pcexec & ~1u;
  if (IsLocal(pc))
    if (const Section *const s = ResidentOverlay(thread - 1, pc))
      name += " " + s->name;
  return name;
}

std::string GdbStub::StopReply() const
{
  const MPE &m = env.mpe[stopThread - 1];
  std::string s = Format("T%02xthread:%x;hexname:%s;%02x:%s;", stopSignal, stopThread, HexBytes(ThreadName(stopThread)).c_str(),
                         pcRegNum, Hex32(m.pcexec & ~1u).c_str());
  if (stopAtBreakpoint)
    s += "swbreak:;";
  if (stopAtWatch)
    s += Format("watch:%x;", stopWatchAddr);
  // LLDB shows the description as the stop reason: a crash's as an exception, an event breakpoint's as SIGTRAP's
  if (!stopDescription.empty())
    s += std::string(stopSignal == 5 ? "" : "reason:exception;") + "description:" + HexBytes(stopDescription) + ";";
  return s;
}

const GdbStub::Section *GdbStub::ResidentOverlay(int mpeIndex, uint32_t addr) const
{
  for (const Section &s : programSections)
  {
    if (addr - s.vaddr >= s.size)
      continue;
    // resident: the MPE's memory holds the same bytes as the copy in DRAM (a
    // copy of nothing but zeros, such as an empty table, tells nothing)
    const uint8_t *const here = (const uint8_t *)env.GetPointerToMemory((uint32_t)mpeIndex, s.vaddr, false);
    const uint8_t *const kept = (const uint8_t *)env.GetPointerToMemory((uint32_t)mpeIndex, s.paddr, false);
    if (!here || !kept || memcmp(here, kept, s.size) != 0)
      continue;
    for (uint32_t i = 0; i < s.size; i++)
      if (kept[i])
        return &s;
  }
  return nullptr;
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
    if (resetPending && onReset)
    {
      resetPending = false;
      onReset(); // the program is loaded again and stops at its entry point (Hold)
    }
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
  {
    resumedPc[i] = env.mpe[i].pcexec & ~1u;
    lastExcep[i] = env.mpe[i].excepsrc;
  }
  for (Watch &w : watches) // the debugger may have written the memory
    memcpy(w.value.data(), env.GetPointerToMemory((uint32_t)w.mpeIndex, w.addr, false), w.len);
  pending = false;
  stopAtBreakpoint = false;
}

// After each packet of an MPE: a crash, or a watched value that changed
bool GdbStub::AfterPacket(int mpeIndex)
{
  const MPE &m = env.mpe[mpeIndex];
  const uint32_t fresh = m.excepsrc & ~lastExcep[mpeIndex];
  lastExcep[mpeIndex] = m.excepsrc;
  // halt (bit 0) is how MPE0 to MPE2 end their work, so only MPE3's counts;
  // the breakpoint instruction (bit 2) and the errors (bits 4-12) count everywhere
  const uint32_t crash = fresh & (mpeIndex == 3 ? 0x1FF5u : 0x1FF4u);
  if (crash)
  {
    // the signals of the player's debug stub (nuonstub): SIGILL, SIGSEGV, SIGABRT, SIGTRAP
    const int signal = (crash & 0x1030u) ? 4 : (crash & 0x0FC0u) ? 11 : (crash & 1u) ? 6 : 5;
    const char *const what = (crash & 0x1030u) ? "register file conflict or coprocessor error"
                           : (crash & 0x0FC0u) ? "address or DMA error"
                           : (crash & 1u) ? "halt" : "breakpoint instruction";
    Pend(signal, mpeIndex + 1, Format("%s (excepsrc 0x%x)", what, crash));
  }
  for (Watch &w : watches)
  {
    const uint8_t *const now = (const uint8_t *)env.GetPointerToMemory((uint32_t)w.mpeIndex, w.addr, false);
    if (memcmp(now, w.value.data(), w.len) != 0)
    {
      memcpy(w.value.data(), now, w.len);
      Pend(5, mpeIndex + 1, std::string(), true, w.addr);
    }
  }
  return pending;
}

// A hardware event: stop if an event breakpoint asks for it
void GdbStub::Event(int kind, int mpeIndex, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
  switch (kind)
  {
  case NuonEnvironment::DEBUG_EVENT_INTERRUPT: // a: intsrc bits, b: level, c: interrupted pc
    if (a & breakInterrupts)
      Pend(5, mpeIndex + 1, Format("level %u interrupt: %s (interrupted at 0x%08x)", b, InterruptList(a & breakInterrupts).c_str(), c));
    break;
  case NuonEnvironment::DEBUG_EVENT_COMM: // a: target, b and c: the first two words, d: comminfo
    if (breakComm)
      Pend(5, mpeIndex + 1, Format("comm bus packet to %s%u: %08x %08x ... (comminfo 0x%02x)", a < 4 ? "MPE" : "device ", a, b, c, d & 0xFF));
    break;
  case NuonEnvironment::DEBUG_EVENT_DMA: // a: flags, b: memory address, c: MPE address, d: 1 for bilinear
    if (breakDma)
      Pend(5, mpeIndex + 1, Format("%s DMA %s 0x%08x, MPE address 0x%08x (flags 0x%08x)", d ? "bilinear" : "linear",
                                    (a & (1u << 13)) ? "reading" : "writing", b, c, a));
    break;
  case NuonEnvironment::DEBUG_EVENT_FIELD:
    if (breakFields > 0 && --breakFields == 0)
      Pend(5, mpeIndex + 1, "video field");
    break;
  }
}

// kprintf output goes to the debugger's console while the program runs
void GdbStub::Output(const char *text)
{
  if (conn != -1 && awaitingStop)
    SendOutput(text);
}

bool GdbStub::CheckStop()
{
  if (conn == -1)
    return false;

  if (pending)
  {
    pending = false;
    Stop(pendingSignal, pendingThread, false, pendingDescription, pendingWatch, pendingWatchAddr);
    return true;
  }

  if ((++pollCounter & 4095) == 0 && !ReadInput(0))
    return false;
  const size_t brk = rx.find('\x03');
  if (brk != std::string::npos)
  {
    rx.erase(brk, 1);
    Stop(2, 4, false); // SIGINT, on MPE3, which runs the program (not whichever MPE the debugger looked at last)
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

  if (!breakpoints.empty() || breakAnyBios || !breakBios.empty())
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
      // a BIOS call is about to run: its handler is at ROM_BIOS_BASE + 2 * call
      const int call = (int)((pc - ROM_BIOS_BASE) >> 1);
      if (pc >= ROM_BIOS_BASE && call < numBiosCalls && (breakAnyBios || breakBios.count(call)))
      {
        Stop(5, i + 1, false, Format("BIOS call _%s", BiosRoutineNames[call] ? BiosRoutineNames[call] : "?"));
        return true;
      }
    }

  // the program ended: every MPE has halted
  if (!((env.mpe[0].mpectl | env.mpe[1].mpectl | env.mpe[2].mpectl | env.mpe[3].mpectl) & MPECTRL_MPEGO))
    ReportExit(0);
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

// LLDB's qMemoryRegionInfo: what is at addr, or the gap up to the next memory
std::string GdbStub::MemoryRegionInfo(uint32_t addr) const
{
  struct Region { uint32_t start, size; const char *permissions, *name; };
  static const Region regions[] = {
    {MPE_DTROM_BASE, 0x100000, "r", "MPE data ROM"},
    {MPE_DTRAM_BASE, 0x100000, "rw", "MPE data RAM"},
    {MPE_IROM_BASE, 0x100000, "rx", "MPE instruction ROM"},
    {MPE_IRAM_BASE, 0x100000, "rwx", "MPE instruction RAM"},
    {MPE_DTAGS_BASE, 0x100000, "rw", "MPE cache tags"},
    {MPE_CTRL_BASE, 0x100000, "rw", "MPE control registers"},
    {MAIN_BUS_BASE, MAIN_BUS_SIZE, "rwx", "main bus DRAM"},
    {SYSTEM_BUS_BASE, SYSTEM_BUS_SIZE, "rwx", "system bus DRAM"},
    {ROM_BIOS_BASE, 0x10000, "x", "BIOS calls"},
  };
  uint32_t next = 0;
  for (const Region &r : regions)
  {
    if (addr - r.start < r.size)
      return Format("start:%x;size:%x;permissions:%s;name:%s;", r.start, r.size, r.permissions, HexBytes(r.name).c_str());
    if (r.start > addr && (next == 0 || r.start < next))
      next = r.start;
  }
  return Format("start:%x;size:%x;", addr, (next ? next : 0) - addr); // nothing there
}

// A symbol file for LLDB (its JSON object file format) with the BIOS's
// routines and calls: bios.cof's symbols in the BIOS's own memory, and each
// BIOS call's name at the address its handler runs from
std::string GdbStub::WriteBiosSymbols(const std::string &file) const
{
  std::vector<uint8_t> d = ReadFile("bios.cof"); // where InitBios looks
  if (d.empty())
    d = ReadFile(ExecutableDir() + "bios.cof");
  std::vector<CoffSection> sections;
  std::vector<CoffSymbol> symbols;
  if (!d.empty() && CoffHeaderAt(d, 0))
    ReadCoff(d, 0, sections, &symbols);

  struct Sym { uint32_t addr, size; std::string name; bool code; };
  std::vector<Sym> syms;
  std::string json = "{\"triple\":\"nuon-unknown-unknown\",\"uuid\":\"4E55414E-4345-4249-4F53-000000000001\",\"type\":\"sharedlibrary\",\n\"sections\":[\n";
  json += Format("{\"name\":\"BIOS calls\",\"type\":\"code\",\"address\":%u,\"size\":%u,\"read\":true,\"execute\":true}", ROM_BIOS_BASE, numBiosCalls * 2);
  for (int i = 0; i < numBiosCalls; i++)
    if (BiosRoutineNames[i] && BiosRoutineNames[i][0])
      syms.push_back({ROM_BIOS_BASE + 2u * i, 2, std::string("_") + BiosRoutineNames[i], true});
  // only the BIOS's own memory: below it are the jump tables, which programs link a copy of
  for (const CoffSection &s : sections)
  {
    if (s.vaddr < BIOS_FUNCTIONS_BASE || !s.size)
      continue;
    const bool code = (s.flags & 0x20) != 0;
    json += Format(",\n{\"name\":%s,\"type\":\"%s\",\"address\":%u,\"size\":%u,\"read\":true,\"write\":%s,\"execute\":%s}",
                   JsonString("bios." + s.name).c_str(), code ? "code" : "data", s.vaddr, s.size, code ? "false" : "true", code ? "true" : "false");
    std::vector<Sym> in;
    for (const CoffSymbol &sym : symbols)
      if (sym.value - s.vaddr < s.size)
        in.push_back({sym.value, 0, sym.name, code});
    std::sort(in.begin(), in.end(), [](const Sym &x, const Sym &y) { return x.addr < y.addr; });
    for (size_t k = 0; k < in.size(); k++) // each symbol runs up to the next one
      in[k].size = (k + 1 < in.size() ? in[k + 1].addr : s.vaddr + s.size) - in[k].addr;
    syms.insert(syms.end(), in.begin(), in.end());
  }
  json += "\n],\n\"symbols\":[\n";
  for (size_t k = 0; k < syms.size(); k++)
    json += Format("%s{\"name\":%s,\"type\":\"%s\",\"address\":%u,\"size\":%u}", k ? ",\n" : "", JsonString(syms[k].name).c_str(),
                   syms[k].code ? "code" : "data", syms[k].addr, syms[k].size);
  json += "\n]}\n";

  FILE *const f = fopen(file.c_str(), "wb");
  if (!f || fwrite(json.data(), 1, json.size(), f) != json.size())
  {
    if (f)
      fclose(f);
    return "cannot write " + file + "\n";
  }
  fclose(f);
  const std::string path = AbsolutePath(file);
  const size_t slash = path.find_last_of("/\\");
  return Format("wrote %s: %u symbols%s. Load it into LLDB with:\n", path.c_str(), (unsigned)syms.size(),
                sections.empty() ? " (BIOS calls only: no bios.cof here)" : "") +
         "  target modules add " + path + "\n  target modules load --file " + path.substr(slash == std::string::npos ? 0 : slash + 1) + " --slide 0\n";
}

std::string GdbStub::MonitorBreak(const std::vector<std::string> &a)
{
  const std::string kind = a.size() > 1 ? a[1] : "";
  if (kind == "bios")
  {
    if (a.size() == 2)
      breakAnyBios = true;
    for (size_t k = 2; k < a.size(); k++)
    {
      const int call = FindBiosCall(a[k]);
      if (call < 0)
        return "no BIOS call is named " + a[k] + "\n";
      breakBios.insert(call);
    }
  }
  else if (kind == "interrupt")
  {
    if (a.size() == 2)
      breakInterrupts = ~0u;
    for (size_t k = 2; k < a.size(); k++)
    {
      int bit = -1;
      for (int i = 0; i < 32; i++)
        if ((interruptNames[i] && a[k] == interruptNames[i]) || a[k] == Format("bit%d", i))
          bit = i;
      if (bit < 0)
        return "no interrupt is named " + a[k] + "; the names are " + InterruptList(~0u) + "\n";
      breakInterrupts |= 1u << bit;
    }
  }
  else if (kind == "comm")
    breakComm = true;
  else if (kind == "dma")
    breakDma = true;
  else if (kind == "field")
    breakFields = a.size() > 2 ? atoi(a[2].c_str()) : 1;
  else if (kind == "clear")
  {
    const std::string what = a.size() > 2 ? a[2] : "";
    if (what.empty() || what == "bios") { breakAnyBios = false; breakBios.clear(); }
    if (what.empty() || what == "interrupt") breakInterrupts = 0;
    if (what.empty() || what == "comm") breakComm = false;
    if (what.empty() || what == "dma") breakDma = false;
    if (what.empty() || what == "field") breakFields = 0;
  }
  else if (!kind.empty())
    return "monitor break takes bios, interrupt, comm, dma, field or clear\n";

  std::string s = "event breakpoints:";
  if (breakAnyBios)
    s += " every BIOS call;";
  else if (!breakBios.empty())
  {
    s += " BIOS calls";
    for (int call : breakBios)
      s += std::string(" _") + BiosRoutineNames[call];
    s += ";";
  }
  if (breakInterrupts)
    s += breakInterrupts == ~0u ? std::string(" every interrupt;") : " interrupts " + InterruptList(breakInterrupts) + ";";
  if (breakComm)
    s += " comm bus packets;";
  if (breakDma)
    s += " DMA transfers;";
  if (breakFields)
    s += Format(" in %d video field%s;", breakFields, breakFields == 1 ? "" : "s");
  if (s.back() == ':')
    s += " none";
  return s + "\n";
}

std::string GdbStub::Monitor(const std::string &command)
{
  const std::vector<std::string> a = Words(command);
  const std::string cmd = a.empty() ? "help" : a[0];
  if (cmd == "help")
    return "Nuance's monitor commands:\n"
           "  status                    the MPEs: pc, interrupts, exceptions, comm bus, overlay\n"
           "  break                     list the event breakpoints\n"
           "  break bios [NAME...]      stop at every BIOS call, or at these (MemAlloc, CommSend, ...)\n"
           "  break interrupt [NAME...] stop when an MPE takes an interrupt (vidtimer, commrecv, ...)\n"
           "  break comm                stop when an MPE sends a comm bus packet\n"
           "  break dma                 stop when an MPE starts a DMA transfer\n"
           "  break field [N]           stop after N video fields (default 1)\n"
           "  break clear [KIND]        remove the event breakpoints (all, or bios, interrupt, ...)\n"
           "  overlays                  the overlays in each MPE's local memory, and which one runs\n"
           "  bios-symbols [FILE]       write a symbol file of the BIOS for LLDB (default nuance-bios.json)\n"
           "  screenshot [FILE]         save the picture as PNG (default nuance-screenshot.png)\n"
           "  dump [MPE] [FILE]         save an MPE's local memory (default every MPE, mpeN.bin)\n"
           "  reset                     load the program again at the next continue; it stops at its entry\n"
           "  jit [on|off]              the JIT; while it is on, breakpoints and steps can be missed\n";
  if (cmd == "status")
  {
    std::string s;
    for (int i = 0; i < 4; i++)
    {
      const MPE &m = env.mpe[i];
      s += Format("MPE%d %-7s pc %08x  intsrc %08x inten1 %08x intctl %02x  excepsrc %04x excephalten %04x  commctl %08x",
                  i, (m.mpectl & MPECTRL_MPEGO) ? "running" : "halted", m.pcexec & ~1u, m.intsrc, m.inten1, m.intctl,
                  m.excepsrc, m.excephalten, m.commctl);
      const std::string name = ThreadName(i + 1);
      s += name.size() > 4 ? "  in " + name.substr(5) + "\n" : "\n";
    }
    return s + Format("comm bus requests pending: %u; JIT %s\n", (unsigned)env.pendingCommRequests,
                      env.compilerOptions.bAllowCompile ? "on" : "off");
  }
  if (cmd == "break")
    return MonitorBreak(a);
  if (cmd == "overlays")
  {
    if (programSections.empty())
      return "the program has no overlays (sections that run from MPE local memory)" +
             std::string(programPath.empty() ? ", or its file is not known\n" : "\n");
    std::string s;
    bool shared = false;
    for (int i = 0; i < 4; i++)
    {
      const uint32_t pc = env.mpe[i].pcexec & ~1u;
      std::string here;
      for (const Section &sec : programSections)
        if (ResidentOverlay(i, sec.vaddr) == &sec)
        {
          here += Format("%s %s (0x%08x-0x%08x)%s", here.empty() ? "" : ",", sec.name.c_str(), sec.vaddr, sec.vaddr + sec.size - 1,
                         pc - sec.vaddr < sec.size ? ", running" : "");
          for (const Section &other : programSections)
            shared |= &other != &sec && other.vaddr < sec.vaddr + sec.size && sec.vaddr < other.vaddr + other.size;
        }
      s += Format("MPE%d:", i) + (here.empty() ? std::string(" none") : here) + "\n";
    }
    if (shared)
      s += "Some overlays share their addresses. LLDB keeps one section per address, the first the ELF file has there:\n"
           "code from the others shows without symbols.\n";
    return s;
  }
  if (cmd == "bios-symbols")
    return WriteBiosSymbols(a.size() > 1 ? a[1] : "nuance-bios.json");
  if (cmd == "screenshot")
  {
    const std::string file = a.size() > 1 ? a[1] : "nuance-screenshot.png";
    if (!onScreenshot)
      return "screenshots are not available here\n";
    return onScreenshot(file.c_str()) ? "saved " + AbsolutePath(file) + "\n" : "cannot save " + file + "\n";
  }
  if (cmd == "dump")
  {
    const int only = a.size() > 1 ? atoi(a[1].c_str()) : -1;
    if (a.size() > 1 && (only < 0 || only > 3))
      return "monitor dump takes an MPE from 0 to 3\n";
    std::string s;
    for (int i = 0; i < 4; i++)
    {
      if (only >= 0 && i != only)
        continue;
      const std::string file = a.size() > 2 ? a[2] : Format("mpe%d.bin", i);
      FILE *const f = fopen(file.c_str(), "wb");
      const bool ok = f && fwrite(env.mpe[i].dtrom, 1, MPE_LOCAL_MEMORY_SIZE, f) == MPE_LOCAL_MEMORY_SIZE;
      if (f)
        fclose(f);
      s += ok ? Format("wrote MPE%d's local memory (0x20000000-0x207fffff) to ", i) + AbsolutePath(file) + "\n" : "cannot write " + file + "\n";
    }
    return s;
  }
  if (cmd == "reset")
  {
    if (!onReset)
      return "reset is not available here\n";
    resetPending = true;
    return "the program is loaded again at the next continue, and stops at its entry point\n";
  }
  if (cmd == "jit")
  {
    if (a.size() > 1 && (a[1] == "on" || a[1] == "off"))
    {
      env.compilerOptions.bAllowCompile = a[1] == "on";
      FlushCode();
    }
    return env.compilerOptions.bAllowCompile ? "JIT on: breakpoints and steps can be missed in compiled code\n" : "JIT off\n";
  }
  return "no monitor command " + cmd + "; monitor help lists them\n";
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
    return std::string(p == "qProcessInfo" ? "pid:1;" : "watchpoint_exceptions_received:after;") + "triple:" +
           HexBytes("nuon-unknown-unknown") + ";endian:big;ptrsize:4;";
  if (p.compare(0, 13, "qRegisterInfo") == 0)
  {
    pos = 13;
    const uint32_t n = ParseHex(p, pos);
    return n < (uint32_t)numRegs ? RegisterInfo((int)n) : "E45";
  }
  if (p.compare(0, 22, "qWatchpointSupportInfo") == 0)
    return "num:16;";
  if (p.compare(0, 18, "qMemoryRegionInfo:") == 0)
  {
    pos = 18;
    return MemoryRegionInfo(ParseHex(p, pos));
  }
  if (p.compare(0, 6, "qRcmd,") == 0) // monitor command
  {
    std::string command;
    for (size_t i = 6; i + 1 < p.size(); i += 2)
      command += (char)(HexVal(p[i]) << 4 | HexVal(p[i + 1]));
    SendOutput(Monitor(command));
    return "OK";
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
    return Format("T00thread:%x;hexname:%s;", t, HexBytes(ThreadName((int)t)).c_str()); // signal 0: no reason of its own
  }
  if (p == "qsThreadInfo")
    return "l";
  if (p == "qC")
    return Format("QC%x", regThread);
  if (p.compare(0, 17, "qThreadExtraInfo,") == 0)
  {
    pos = 17;
    const uint32_t t = ParseHex(p, pos);
    if (t < 1 || t > 4)
      return "E01";
    return HexBytes(ThreadName((int)t) + ((env.mpe[t - 1].mpectl & MPECTRL_MPEGO) ? " running" : " halted"));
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

  if ((p[0] == 'Z' || p[0] == 'z') && p.size() >= 3)
  {
    pos = 3;
    const uint32_t addr = ParseHex(p, pos);
    pos++; // ','
    const uint32_t kind = ParseHex(p, pos); // a watchpoint's length
    if (p[1] == '0' || p[1] == '1') // breakpoints
    {
      if (p[0] == 'Z')
        breakpoints.insert(addr & ~1u);
      else
        breakpoints.erase(addr & ~1u);
      return "OK";
    }
    if (p[1] == '2') // write watchpoints: stop when the value changes
    {
      if (p[0] == 'z')
      {
        for (size_t i = 0; i < watches.size(); i++)
          if (watches[i].addr == addr && watches[i].len == kind)
          {
            watches.erase(watches.begin() + i);
            break;
          }
        return "OK";
      }
      if (kind == 0 || kind > 64 || !InMemory(addr, kind))
        return "E22";
      Watch w = {addr, kind, mpeIndex, {}};
      const uint8_t *const now = (const uint8_t *)env.GetPointerToMemory((uint32_t)mpeIndex, addr, false);
      w.value.assign(now, now + kind);
      watches.push_back(w);
      return "OK";
    }
    return ""; // read and access watchpoints: not supported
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
