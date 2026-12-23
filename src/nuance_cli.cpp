// nuance-cli: headless runner for automated testing
//
// Loads a program like the other frontends, runs it with deterministic timing (see timer.h) for a
// number of frames, replays a script of controller input, saves screenshots rendered offscreen with
// the same shaders the frontends draw with, and prints a JSON report on stdout.
// A frame here is 1/60 s of emulated time, so scripts mean the same thing whatever the game sets its
// video timer to (or before it sets it at all).

#include "basetypes.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include <unistd.h>
#include <sys/stat.h>

#include "gl_headers.h"
#ifndef NUANCE_CLI_NO_VIDEO
#include <EGL/egl.h>
#include <EGL/eglext.h>
#endif
#include "miniz.h"

#include "archive.h"
#include "Bios.h"
#include "byteswap.h"
#include "comm.h"
#include "ExecuteMEM.h"
#include "GLWindow.h"
#include "joystick.h"
#include "mpe.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "timer.h"
#include "Utility.h"
#include "video.h"

// What the core expects a frontend to provide (the same set as libretro.cpp)

GLWindow::GLWindow() : bFullScreen(false), bVisible(false), keyDownHandler(nullptr), keyUpHandler(nullptr),
    paintHandler(nullptr), resizeHandler(nullptr), applyControllerState(nullptr), inputManager(nullptr),
    clientWidth(720), clientHeight(480), x(0), y(0), width(720), height(480),
    fullScreenWidth(1920), fullScreenHeight(1080), hInstance(nullptr), hWnd(nullptr), hDC(nullptr), hRC(nullptr),
    windowStyle(0), windowExtendedStyle(0), fullScreenWindowStyle(0), fullScreenWindowExtendedStyle(0),
    threadHandle(0), threadID(0), restoreWidth(720), restoreHeight(480), restoreX(0), restoreY(0) {}
GLWindow::~GLWindow() {}
void GLWindow::UpdateRestoreValues() {}
void GLWindow::ToggleFullscreen() {}
bool GLWindow::ChangeScreenResolution(int,int) { return false; }
bool GLWindow::CreateWindowGL() { return false; }
void GLWindow::CleanUp() {}
bool GLWindow::RegisterWindowClass() { return false; }
bool GLWindow::Create() { return false; }
void GLWindow::MessagePump() {}
void GLWindow::OnResize(int,int) {}
unsigned GLWindow::GLWindowMain(void*) { return 0; }
GLWindow display;

NuonEnvironment nuonEnv;
bool bQuit = false;
bool bRun = false;
std::string g_ISOPath;
std::string g_ISOPrefix;
extern ControllerData *controller;

static int breakpointMPE = -1;

// nuance.cfg names controller mappings, which the runner reads but has no use for
#include "InputManager.h"
InputManager::~InputManager() {}
InputManager* InputManager::Create() { return nullptr; }
bool InputManager::StrToInputType(const char* str, InputType* type) {
  if (!strcasecmp("KEY", str)) { *type = KEY; return true; }
  if (!strcasecmp("JOYBUT", str)) { *type = JOYBUT; return true; }
  if (!strcasecmp("JOYAXIS", str)) { *type = JOYAXIS; return true; }
  if (!strcasecmp("JOYPOV", str)) { *type = JOYPOV; return true; }
  return false;
}
const char* InputManager::InputTypeToStr(InputType type) {
  switch (type) { case KEY: return "KEY"; case JOYBUT: return "JOYBUT"; case JOYAXIS: return "JOYAXIS"; case JOYPOV: return "JOYPOV"; default: return ""; }
}

void StopEmulation(int mpeIndex) { bRun = false; breakpointMPE = mpeIndex; }
void SDL2_SwapWindow() {}
void libretro_log_info(const char* text) { fprintf(stderr, "%s\n", text); }
void libretro_log_message(const char* caption, const char* text) { fprintf(stderr, "%s: %s\n", caption, text); }

//

constexpr int FB_WIDTH = 720;
constexpr int FB_HEIGHT = 480;
constexpr uint64 FRAME_US = 16667; // 1/60 s

enum ExitCode { EXIT_DONE = 0, EXIT_USAGE = 1, EXIT_LOAD_FAILED = 2, EXIT_HALTED = 3, EXIT_BREAKPOINT = 4, EXIT_TIMEOUT = 5, EXIT_SCRIPT_FAILED = 6 };

struct Options
{
  std::string game;
  std::string script;
  std::string outDir = ".";
  std::string biosDir;
  std::string playerRom;
  std::string kprintfFile;
  std::string reportFile;
  uint64 frames = 600;
  uint64 shotEvery = 0;
  uint32 cyclesPerUs = 20;
  uint32 breakAddress = 0;
  double timeoutSeconds = 0;
  bool jit = true;
  bool video = true;
  bool crt = false;
  bool regs = false;
  unsigned players = 1;             // controllers connected (see PlayerSlot in joystick.h)
  std::vector<std::string> dumpMem; // ADDR:LEN:FILE
};

struct ScriptEvent
{
  enum Type { HOLD, RELEASE, SHOT, END } type;
  uint64 frame;
  uint16 buttons;
  std::string name;
  unsigned player; // 0 = player 1
};

struct Shot
{
  uint64 frame;
  std::string file;
  bool ok;
};

static const struct { const char* name; uint16 bits; } buttonNames[] = {
  {"UP", CTRLR_DPAD_UP}, {"DOWN", CTRLR_DPAD_DOWN}, {"LEFT", CTRLR_DPAD_LEFT}, {"RIGHT", CTRLR_DPAD_RIGHT},
  {"A", CTRLR_BUTTON_A}, {"B", CTRLR_BUTTON_B}, {"START", CTRLR_BUTTON_START}, {"NUON", CTRLR_BUTTON_NUON},
  {"L", CTRLR_BUTTON_L}, {"R", CTRLR_BUTTON_R},
  {"C_UP", CTRLR_BUTTON_C_UP}, {"C_DOWN", CTRLR_BUTTON_C_DOWN}, {"C_LEFT", CTRLR_BUTTON_C_LEFT}, {"C_RIGHT", CTRLR_BUTTON_C_RIGHT},
};

static bool ButtonFromName(std::string name, uint16 &bits)
{
  std::transform(name.begin(), name.end(), name.begin(), ::toupper);
  if (name.rfind("DPAD_", 0) == 0)
    name = name.substr(5);
  for (const auto &b : buttonNames)
    if (name == b.name)
    {
      bits = b.bits;
      return true;
    }
  return false;
}

static void Usage()
{
  fprintf(stderr,
    "usage: nuance-cli [options] <game>\n"
    "  <game> is anything the frontends load: .cof, .cd, .run, .iso, .chd, .zip, ...\n"
    "  --frames N          run N frames (1/60 s of emulated time each), default 600\n"
    "  --script FILE       frame-stamped input and screenshot script (see README.md)\n"
    "  --shot-every N      also save a screenshot every N frames\n"
    "  --out DIR           where screenshots and dumps go, default .\n"
    "  --report FILE       write the JSON report there instead of stdout\n"
    "  --break ADDR        stop when an MPE reaches this (hex) address\n"
    "  --cycles-per-us N   emulation loop cycles per emulated microsecond, default 20; 0 = host clock\n"
    "  --timeout SECONDS   give up after this much host time\n"
    "  --no-jit            interpreter only\n"
    "  --no-video          no screenshots, and no GL needed at all\n"
    "  --crt               draw screenshots with the CRT shader\n"
    "  --regs              include the MPE registers in the report\n"
    "  --players N         connect N controllers (1-4), default 1 or as many as the script uses\n"
    "  --dump-mem A:L:FILE write L bytes from (hex) address A to FILE at the end\n"
    "  --kprintf FILE      kprintf output goes there, default stderr\n"
    "  --bios-dir DIR      where bios.cof, minibios.cof, minibiosX.cof and nuance.cfg are,\n"
    "                      default: next to this executable\n"
    "  --player-rom FILE   a DVD player's firmware ROM, as [PlayerROM] in nuance.cfg (DVD-Video discs)\n"
    "exit codes: 0 ran all frames, 2 load failed, 3 all MPEs halted, 4 breakpoint, 5 timeout, 6 bad script\n");
}

static bool ParseArgs(int argc, char *argv[], Options &opt)
{
  for (int i = 1; i < argc; i++)
  {
    const std::string a = argv[i];
    auto next = [&](const char *what) -> const char* {
      if (i + 1 >= argc) { fprintf(stderr, "%s needs %s\n", a.c_str(), what); return nullptr; }
      return argv[++i];
    };
    const char *v = nullptr;
    if (a == "--frames") { if (!(v = next("a count"))) return false; opt.frames = strtoull(v, nullptr, 0); }
    else if (a == "--script") { if (!(v = next("a file"))) return false; opt.script = v; }
    else if (a == "--shot-every") { if (!(v = next("a count"))) return false; opt.shotEvery = strtoull(v, nullptr, 0); }
    else if (a == "--out") { if (!(v = next("a directory"))) return false; opt.outDir = v; }
    else if (a == "--report") { if (!(v = next("a file"))) return false; opt.reportFile = v; }
    else if (a == "--break") { if (!(v = next("an address"))) return false; opt.breakAddress = (uint32)strtoul(v, nullptr, 16); }
    else if (a == "--cycles-per-us") { if (!(v = next("a count"))) return false; opt.cyclesPerUs = (uint32)strtoul(v, nullptr, 0); }
    else if (a == "--timeout") { if (!(v = next("seconds"))) return false; opt.timeoutSeconds = atof(v); }
    else if (a == "--no-jit") opt.jit = false;
    else if (a == "--no-video") opt.video = false;
    else if (a == "--crt") opt.crt = true;
    else if (a == "--regs") opt.regs = true;
    else if (a == "--players") { if (!(v = next("a count"))) return false; opt.players = (unsigned)strtoul(v, nullptr, 0); if (opt.players < 1 || opt.players > MAX_PLAYERS) { fprintf(stderr, "--players: 1 to %u\n", MAX_PLAYERS); return false; } }
    else if (a == "--dump-mem") { if (!(v = next("ADDR:LEN:FILE"))) return false; opt.dumpMem.push_back(v); }
    else if (a == "--kprintf") { if (!(v = next("a file"))) return false; opt.kprintfFile = v; }
    else if (a == "--bios-dir") { if (!(v = next("a directory"))) return false; opt.biosDir = v; }
    else if (a == "--player-rom") { if (!(v = next("a file"))) return false; opt.playerRom = v; }
    else if (a == "-h" || a == "--help") return false;
    else if (!a.empty() && a[0] == '-') { fprintf(stderr, "unknown option %s\n", a.c_str()); return false; }
    else if (opt.game.empty()) opt.game = a;
    else { fprintf(stderr, "only one game, please\n"); return false; }
  }
  return !opt.game.empty();
}

// One command per line: <frame> <command> [args], commands in the order given. # starts a comment.
//   <frame> hold <button>...      press and keep holding
//   <frame> release <button>...   let go (release all = every button)
//   <frame> press <button> [n]    hold for n frames (default 2), then release
//   <frame> shot <name>           save <out>/<name>.png
//   <frame> end                   stop here
// The buttons are player 1's unless p2, p3 or p4 comes before them (700 press p2 START).
static bool LoadScript(const std::string &file, std::vector<ScriptEvent> &events, unsigned &playersUsed)
{
  FILE *f = fopen(file.c_str(), "r");
  if (!f)
  {
    fprintf(stderr, "cannot open script %s\n", file.c_str());
    return false;
  }
  char line[512];
  int lineNo = 0;
  bool ok = true;
  while (ok && fgets(line, sizeof(line), f))
  {
    lineNo++;
    if (char *hash = strchr(line, '#'))
      *hash = '\0';
    std::vector<std::string> tok;
    for (char *t = strtok(line, " \t\r\n"); t; t = strtok(nullptr, " \t\r\n"))
      tok.push_back(t);
    if (tok.empty())
      continue;
    auto fail = [&](const char *why) { fprintf(stderr, "%s:%d: %s\n", file.c_str(), lineNo, why); ok = false; };
    char *end = nullptr;
    const uint64 frame = strtoull(tok[0].c_str(), &end, 10);
    if (*end || tok.size() < 2) { fail("expected <frame> <command>"); break; }
    const std::string &cmd = tok[1];
    if (cmd == "hold" || cmd == "release" || cmd == "press")
    {
      uint16 bits = 0;
      size_t first = 2;
      unsigned player = 0;
      if (tok.size() > 2 && tok[2].size() == 2 && (tok[2][0] == 'p' || tok[2][0] == 'P') && tok[2][1] >= '1' && tok[2][1] <= (char)('0' + MAX_PLAYERS))
      {
        player = (unsigned)(tok[2][1] - '1');
        first = 3;
      }
      if (player + 1 > playersUsed)
        playersUsed = player + 1;
      size_t last = tok.size();
      uint64 pressFrames = 2;
      if (cmd == "press" && tok.size() == first + 2 && isdigit((unsigned char)tok[first + 1][0]))
      {
        pressFrames = strtoull(tok[first + 1].c_str(), nullptr, 10);
        last = first + 1;
      }
      for (size_t i = first; i < last; i++)
      {
        uint16 b;
        if (cmd == "release" && tok[i] == "all")
          bits = 0xFFFF;
        else if (ButtonFromName(tok[i], b))
          bits |= b;
        else { fail(("unknown button " + tok[i]).c_str()); break; }
      }
      if (!ok) break;
      if (cmd == "release")
        events.push_back({ScriptEvent::RELEASE, frame, bits, "", player});
      else
        events.push_back({ScriptEvent::HOLD, frame, bits, "", player});
      if (cmd == "press")
        events.push_back({ScriptEvent::RELEASE, frame + pressFrames, bits, "", player});
    }
    else if (cmd == "shot" && tok.size() == 3)
      events.push_back({ScriptEvent::SHOT, frame, 0, tok[2], 0});
    else if (cmd == "end")
      events.push_back({ScriptEvent::END, frame, 0, "", 0});
    else
      fail(("unknown command " + cmd).c_str());
  }
  fclose(f);
  std::stable_sort(events.begin(), events.end(), [](const ScriptEvent &a, const ScriptEvent &b) { return a.frame < b.frame; });
  return ok;
}

// Offscreen GL: an EGL context without any window, drawing into a framebuffer object

#ifndef NUANCE_CLI_NO_VIDEO
static EGLDisplay eglDisplay = EGL_NO_DISPLAY;
static EGLContext eglContext = EGL_NO_CONTEXT;
static GLuint fbo = 0, colorBuffer = 0;

static EGLDisplay OpenEGLDisplay()
{
  // A GPU without a window system first (NVIDIA: device platform, Mesa: surfaceless), then whatever the default is
  auto getPlatformDisplay = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
  auto queryDevices = (PFNEGLQUERYDEVICESEXTPROC)eglGetProcAddress("eglQueryDevicesEXT");
  if (getPlatformDisplay && queryDevices)
  {
    EGLDeviceEXT devices[8];
    EGLint numDevices = 0;
    if (queryDevices(8, devices, &numDevices))
      for (EGLint i = 0; i < numDevices; i++)
      {
        EGLDisplay d = getPlatformDisplay(EGL_PLATFORM_DEVICE_EXT, devices[i], nullptr);
        if (d != EGL_NO_DISPLAY && eglInitialize(d, nullptr, nullptr))
          return d;
      }
  }
  if (getPlatformDisplay)
  {
    EGLDisplay d = getPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
    if (d != EGL_NO_DISPLAY && eglInitialize(d, nullptr, nullptr))
      return d;
  }
  EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (d != EGL_NO_DISPLAY && eglInitialize(d, nullptr, nullptr))
    return d;
  return EGL_NO_DISPLAY;
}

static bool InitOffscreenGL()
{
  eglDisplay = OpenEGLDisplay();
  if (eglDisplay == EGL_NO_DISPLAY)
  {
    fprintf(stderr, "EGL: no display\n");
    return false;
  }
  if (!eglBindAPI(EGL_OPENGL_API))
  {
    fprintf(stderr, "EGL: no desktop OpenGL\n");
    return false;
  }
  // The default surface type is a window, which a display without a window system has no config for
  const EGLint configAttribs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
  EGLConfig config;
  EGLint numConfigs = 0;
  if (!eglChooseConfig(eglDisplay, configAttribs, &config, 1, &numConfigs) || numConfigs == 0)
  {
    fprintf(stderr, "EGL: no OpenGL config\n");
    return false;
  }
  eglContext = eglCreateContext(eglDisplay, config, EGL_NO_CONTEXT, nullptr);
  if (eglContext == EGL_NO_CONTEXT || !eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, eglContext))
  {
    fprintf(stderr, "EGL: cannot make a surfaceless context current (0x%04X)\n", eglGetError());
    return false;
  }

  glewExperimental = GL_TRUE;
  const GLenum err = glewInit();
  if (err != GLEW_OK && err != GLEW_ERROR_NO_GL_VERSION)
  {
    fprintf(stderr, "glewInit failed: %s\n", glewGetErrorString(err));
    return false;
  }

  glGenFramebuffers(1, &fbo);
  glGenRenderbuffers(1, &colorBuffer);
  glBindRenderbuffer(GL_RENDERBUFFER, colorBuffer);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, FB_WIDTH, FB_HEIGHT);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, colorBuffer);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
  {
    fprintf(stderr, "GL: offscreen framebuffer incomplete\n");
    return false;
  }
  fprintf(stderr, "GL: %s on %s (offscreen)\n", (const char*)glGetString(GL_VERSION), (const char*)glGetString(GL_RENDERER));
  return true;
}

static bool SaveScreenshot(const std::string &file)
{
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glViewport(0, 0, FB_WIDTH, FB_HEIGHT);
  glClearColor(0.f, 0.f, 0.f, 1.f);

  // The first frame RenderVideo draws once it has a picture comes out wrong (squashed into the upper
  // half, garbage below; a window shows it for one field and nobody notices), so a screenshot would
  // depend on whether one was taken earlier in the run. Drawing twice keeps the second, correct one
  for (int i = 0; i < 2; i++)
  {
    glClear(GL_COLOR_BUFFER_BIT);
    RenderVideo(FB_WIDTH, FB_HEIGHT);
  }

  std::vector<uint8> pixels(FB_WIDTH * FB_HEIGHT * 3);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, FB_WIDTH, FB_HEIGHT, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());

  size_t len = 0;
  void *png = tdefl_write_image_to_png_file_in_memory_ex(pixels.data(), FB_WIDTH, FB_HEIGHT, 3, &len, MZ_DEFAULT_LEVEL, MZ_TRUE); // GL rows are bottom-up
  if (!png)
    return false;
  FILE *f = fopen(file.c_str(), "wb");
  const bool ok = f && fwrite(png, 1, len, f) == len;
  if (f)
    fclose(f);
  mz_free(png);
  return ok;
}

static void CloseOffscreenGL()
{
  if (eglDisplay == EGL_NO_DISPLAY)
    return;
  VideoCleanup();
  if (fbo) glDeleteFramebuffers(1, &fbo);
  if (colorBuffer) glDeleteRenderbuffers(1, &colorBuffer);
  eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  if (eglContext != EGL_NO_CONTEXT)
    eglDestroyContext(eglDisplay, eglContext);
  eglTerminate(eglDisplay);
}
#else
static bool InitOffscreenGL() { fprintf(stderr, "built without video\n"); return false; }
static bool SaveScreenshot(const std::string &) { return false; }
static void CloseOffscreenGL() {}
#endif

static std::string JsonString(const std::string &s)
{
  std::string out = "\"";
  for (const char c : s)
  {
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if ((unsigned char)c < 0x20) { char buf[8]; snprintf(buf, sizeof(buf), "\\u%04x", c); out += buf; }
    else out += c;
  }
  return out + "\"";
}

static std::string ExecutableDir(const char *argv0)
{
  char buf[4096];
  const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  std::string path = (n > 0) ? std::string(buf, (size_t)n) : std::string(argv0);
  const size_t slash = path.rfind('/');
  return (slash == std::string::npos) ? std::string(".") : path.substr(0, slash);
}

static std::string Absolute(const std::string &path)
{
  if (path.empty() || path[0] == '/')
    return path;
  char cwd[4096];
  return getcwd(cwd, sizeof(cwd)) ? std::string(cwd) + "/" + path : path;
}

int main(int argc, char *argv[])
{
  Options opt;
  if (!ParseArgs(argc, argv, opt))
  {
    Usage();
    return EXIT_USAGE;
  }

  std::vector<ScriptEvent> events;
  unsigned playersUsed = 1;
  if (!opt.script.empty() && !LoadScript(opt.script, events, playersUsed))
    return EXIT_SCRIPT_FAILED;
  // Connect the controllers before the game starts, so it finds them at boot
  for (unsigned p = 1; p < MAX_PLAYERS; p++)
    ControllerSetConnected(PlayerSlot(p), p < opt.players || p < playersUsed);

  // Everything given relative to where we were started, before moving to the BIOS directory
  opt.game = Absolute(opt.game);
  opt.outDir = Absolute(opt.outDir);
  opt.reportFile = Absolute(opt.reportFile);
  opt.kprintfFile = Absolute(opt.kprintfFile);
  opt.playerRom = Absolute(opt.playerRom);
  for (auto &d : opt.dumpMem)
  {
    const size_t c = d.rfind(':');
    if (c != std::string::npos)
      d = d.substr(0, c + 1) + Absolute(d.substr(c + 1));
  }
  mkdir(opt.outDir.c_str(), 0755);

  // bios.cof, minibios.cof, minibiosX.cof and nuance.cfg are found in the working directory
  const std::string biosDir = opt.biosDir.empty() ? ExecutableDir(argv[0]) : opt.biosDir;
  if (chdir(biosDir.c_str()) != 0 || access("bios.cof", F_OK) != 0)
  {
    fprintf(stderr, "bios.cof not found in %s\n", biosDir.c_str());
    return EXIT_LOAD_FAILED;
  }

  SetDeterministicTiming(opt.cyclesPerUs);

  init_supported_CPU_extensions();
  GenerateMirrorLookupTable();
  GenerateSaturateColorTables();

  const bool video = opt.video && InitOffscreenGL();
  if (opt.video && !video)
    fprintf(stderr, "no offscreen GL: running without screenshots\n");

  nuonEnv.Init();
  if (!opt.playerRom.empty())
    nuonEnv.playerROMFile = opt.playerRom;
  nuonEnv.compilerOptions.bAllowCompile = opt.jit && nuonEnv.compilerOptions.bAllowCompile;
  nuonEnv.bUseCRTshader = opt.crt;
  FILE *kprintfOut = nullptr;
  if (!opt.kprintfFile.empty())
    kprintfOut = fopen(opt.kprintfFile.c_str(), "w");
  if (nuonEnv.debugLogFile)
    fclose(nuonEnv.debugLogFile);
  nuonEnv.debugLogFile = kprintfOut ? kprintfOut : stderr;

  const std::string gamePath = ResolveGameFile(opt.game.c_str());
  bool loaded = !gamePath.empty() && nuonEnv.mpe[3].LoadNuonRomFile(gamePath.c_str());
  if (!gamePath.empty() && !loaded)
    loaded = nuonEnv.mpe[3].LoadCoffFile(gamePath.c_str());
  if (!loaded)
  {
    fprintf(stderr, "cannot load %s\n", opt.game.c_str());
    printf("{\"game\": %s, \"result\": \"load_failed\"}\n", JsonString(opt.game).c_str());
    CleanupArchives();
    CloseOffscreenGL();
    return EXIT_LOAD_FAILED;
  }
  nuonEnv.SetDVDBaseFromFileName(gamePath.c_str());
  for (int i = 0; i < 4; i++)
    nuonEnv.mpe[i].breakpointAddress = opt.breakAddress;
  nuonEnv.mpe[3].Go();
  bRun = true;

  // The loop of the standalone frontends, except that time is emulated (unless --cycles-per-us 0) and
  // audio is paced at its real period length and drained right away, as nobody listens
  const time_t wallStart = time(nullptr);
  uint64 frame = 0, fields = 0, audioFrames = 0;
  uint64 nextFrameUs = useconds_since_start() + FRAME_US;
  uint64 lastTime0 = useconds_since_start(), lastTime1 = lastTime0, lastTime2 = lastTime0, lastTime3 = lastTime0, lastTime4 = lastTime0;
  uint16 held[MAX_PLAYERS] = {};
  size_t nextEvent = 0;
  std::vector<Shot> shots;
  std::vector<int16_t> audioScratch(65536);
  ExitCode result = EXIT_DONE;
  bool scriptEnd = false;

  auto takeShot = [&](const std::string &name) {
    if (!video)
      return;
    const std::string file = opt.outDir + "/" + name + ".png";
    shots.push_back({frame, file, SaveScreenshot(file)});
  };

  while (frame < opt.frames && !scriptEnd)
  {
    nuonEnv.ExecuteCycle();

    if ((nuonEnv.loopCycles % 500) == 0)
    {
      const uint64 now = useconds_since_start();

      if (nuonEnv.timer_rate[0] > 0)
      {
        if (now >= lastTime0 + nuonEnv.timer_rate[0])
        {
          nuonEnv.ScheduleInterrupt(INT_SYSTIMER0);
          lastTime0 = now;
        }
      }
      else lastTime0 = now;

      if (nuonEnv.timer_rate[1] > 0)
      {
        if (now >= lastTime1 + nuonEnv.timer_rate[1])
        {
          nuonEnv.ScheduleInterrupt(INT_SYSTIMER1);
          lastTime1 = now;
        }
      }
      else lastTime1 = now;

      // sysTimer2 (User): keeps to its schedule, as in the frontends
      if (nuonEnv.timer_rate[3] > 0)
      {
        if (now >= lastTime4 + nuonEnv.timer_rate[3])
        {
          nuonEnv.ScheduleInterrupt(INT_SYSTIMER2);
          lastTime4 += nuonEnv.timer_rate[3];
          if (now - lastTime4 > 50000)
            lastTime4 = now;
        }
      }
      else lastTime4 = now;

      if (nuonEnv.timer_rate[2] > 0)
      {
        if (now >= lastTime2 + nuonEnv.timer_rate[2])
        {
          nuonEnv.OnVideoField();
          lastTime2 = now;
        }
      }
      else lastTime2 = now;

      const uint64 audioIntervalUs = nuonEnv.AudioPeriodIntervalUs();
      if (audioIntervalUs > 0)
      {
        if ((now >= lastTime3 + audioIntervalUs) && nuonEnv.AudioPeriodRequested() && nuonEnv.TryPushAudioPeriod())
        {
          lastTime3 += audioIntervalUs;
          if (now - lastTime3 >= audioIntervalUs)
            lastTime3 = now;
          audioFrames += nuonEnv.DrainAudioRing(audioScratch.data(), (uint32)(audioScratch.size() / 2));
        }
      }
      else lastTime3 = now;

      nuonEnv.PumpSampleAudio(now);
      if (nuonEnv.IsSampleAudioActive())
        audioFrames += nuonEnv.DrainAudioRing(audioScratch.data(), (uint32)(audioScratch.size() / 2));

      while (now >= nextFrameUs && frame < opt.frames && !scriptEnd)
      {
        frame++;
        nextFrameUs += FRAME_US;

        for (; nextEvent < events.size() && events[nextEvent].frame <= frame; nextEvent++)
        {
          const ScriptEvent &e = events[nextEvent];
          switch (e.type)
          {
          case ScriptEvent::HOLD: held[e.player] |= e.buttons; break;
          case ScriptEvent::RELEASE: held[e.player] &= ~e.buttons; break;
          case ScriptEvent::SHOT: takeShot(e.name); break;
          case ScriptEvent::END: scriptEnd = true; break;
          }
        }
        if (controller)
        {
          for (unsigned p = 0; p < MAX_PLAYERS; p++)
          {
            if (ControllerIsConnected(PlayerSlot(p)))
              controller[PlayerSlot(p)].buttons = SwapBytes(held[p]);
          }
        }

        if (opt.shotEvery && (frame % opt.shotEvery) == 0)
        {
          char name[32];
          snprintf(name, sizeof(name), "frame_%06llu", (unsigned long long)frame);
          takeShot(name);
        }

        if (opt.timeoutSeconds > 0 && difftime(time(nullptr), wallStart) > opt.timeoutSeconds)
        {
          result = EXIT_TIMEOUT;
          scriptEnd = true;
        }
      }
    }

    nuonEnv.TriggerScheduledInterrupts();

    if (nuonEnv.trigger_render_video)
    {
      nuonEnv.trigger_render_video = false;
      fields++;
    }

    if (!bRun)
    {
      result = EXIT_BREAKPOINT;
      break;
    }
    if (!((nuonEnv.mpe[0].mpectl | nuonEnv.mpe[1].mpectl | nuonEnv.mpe[2].mpectl | nuonEnv.mpe[3].mpectl) & MPECTRL_MPEGO))
    {
      result = EXIT_HALTED;
      break;
    }
  }
  const double wallSeconds = difftime(time(nullptr), wallStart);

  for (const auto &d : opt.dumpMem)
  {
    const size_t c1 = d.find(':'), c2 = d.find(':', c1 + 1);
    if (c1 == std::string::npos || c2 == std::string::npos)
    {
      fprintf(stderr, "--dump-mem %s: expected ADDR:LEN:FILE\n", d.c_str());
      continue;
    }
    const uint32 addr = (uint32)strtoul(d.substr(0, c1).c_str(), nullptr, 16);
    const uint32 len = (uint32)strtoul(d.substr(c1 + 1, c2 - c1 - 1).c_str(), nullptr, 0);
    const uint8 *mem = (const uint8*)nuonEnv.GetPointerToMemory(3, addr, false);
    FILE *f = mem ? fopen(d.substr(c2 + 1).c_str(), "wb") : nullptr;
    if (f)
    {
      fwrite(mem, 1, len, f);
      fclose(f);
    }
    else
      fprintf(stderr, "--dump-mem %s failed\n", d.c_str());
  }

  if (!nuonEnv.cacheLineCrossings.empty())
    fprintf(stderr, "warning: %s%zu packets in external memory cross a 32-byte cache line, the first at %08X: a NUON runs them wrongly\n",
            nuonEnv.cacheLineCrossings.size() == 64 ? "at least " : "", nuonEnv.cacheLineCrossings.size(), nuonEnv.cacheLineCrossings[0]);

  static const char* const resultNames[] = { "done", "usage", "load_failed", "halted", "breakpoint", "timeout", "script_failed" };
  std::string report = "{\n";
  report += "  \"game\": " + JsonString(opt.game) + ",\n";
  report += "  \"loaded\": " + JsonString(gamePath) + ",\n";
  report += std::string("  \"result\": \"") + resultNames[result] + "\",\n";
  if (result == EXIT_BREAKPOINT)
    report += "  \"breakpoint_mpe\": " + std::to_string(breakpointMPE) + ",\n";
  report += "  \"frames\": " + std::to_string(frame) + ",\n";
  report += "  \"video_fields\": " + std::to_string(fields) + ",\n";
  report += "  \"loop_cycles\": " + std::to_string(nuonEnv.loopCycles) + ",\n";
  report += "  \"emulated_us\": " + std::to_string(useconds_since_start()) + ",\n";
  report += "  \"cycles_per_us\": " + std::to_string(opt.cyclesPerUs) + ",\n";
  report += "  \"jit\": " + std::string(nuonEnv.compilerOptions.bAllowCompile ? "true" : "false") + ",\n";
  report += "  \"audio_frames\": " + std::to_string(audioFrames) + ",\n";
  report += "  \"wall_seconds\": " + std::to_string((int)wallSeconds) + ",\n";
  report += "  \"shots\": [";
  for (size_t i = 0; i < shots.size(); i++)
    report += std::string(i ? ", " : "") + "{\"frame\": " + std::to_string(shots[i].frame) + ", \"file\": " + JsonString(shots[i].file) + ", \"ok\": " + (shots[i].ok ? "true" : "false") + "}";
  report += "],\n";
  report += "  \"cache_line_crossings\": [";
  for (size_t i = 0; i < nuonEnv.cacheLineCrossings.size(); i++)
  {
    char addr[16];
    snprintf(addr, sizeof(addr), "\"%08X\"", nuonEnv.cacheLineCrossings[i]);
    report += std::string(i ? ", " : "") + addr;
  }
  report += "],\n";
  report += "  \"mpe\": [";
  for (int i = 0; i < 4; i++)
  {
    const MPE &m = nuonEnv.mpe[i];
    char buf[128];
    snprintf(buf, sizeof(buf), "%s{\"index\": %d, \"running\": %s, \"pcexec\": \"%08X\", \"mpectl\": \"%08X\", \"cc\": \"%08X\"",
      i ? ", " : "", i, (m.mpectl & MPECTRL_MPEGO) ? "true" : "false", m.pcexec, m.mpectl, m.cc);
    report += buf;
    if (opt.regs)
    {
      report += ", \"regs\": [";
      for (int r = 0; r < 32; r++)
      {
        snprintf(buf, sizeof(buf), "%s\"%08X\"", r ? ", " : "", m.regs[r]);
        report += buf;
      }
      report += "]";
    }
    report += "}";
  }
  report += "]\n}\n";

  FILE *reportOut = opt.reportFile.empty() ? stdout : fopen(opt.reportFile.c_str(), "w");
  if (reportOut)
  {
    fputs(report.c_str(), reportOut);
    if (reportOut != stdout)
      fclose(reportOut);
  }

  nuonEnv.debugLogFile = nullptr; // not ours to fclose when it is stderr
  if (kprintfOut)
    fclose(kprintfOut);
  CloseOffscreenGL();
  CleanupArchives();

  // Leave without running the global destructors: ~NuonEnvironment sometimes crashes in asmjit's
  // JitAllocator::reset (seen after screenshot runs, about one in three for some games), which would
  // turn a finished run into a failed one. Everything that has to be undone is undone above.
  fflush(stdout);
  fflush(stderr);
  _exit(result);
}
