// Live audio injection (see liveaudio.h).
#include "basetypes.h"
#include "liveaudio.h"

#ifdef LIBRETRO
// The libretro core gets its audio from the frontend and does not link miniaudio,
// so live audio is not available there. The mode is still kept for the config file.
static LiveAudioMode g_mode = LiveAudioMode::Loopback;
void LiveAudio_SetMode(LiveAudioMode mode) { g_mode = mode; }
LiveAudioMode LiveAudio_GetMode() { return g_mode; }
void LiveAudio_Poll() {}
void LiveAudio_Stop() {}
#else

#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "miniaudio.h"
#include <atomic>
#include <cstring>

extern NuonEnvironment nuonEnv;

static LiveAudioMode g_mode = LiveAudioMode::Loopback;
static ma_device *g_device = nullptr;
static bool g_failed = false;            // don't retry every field after a failed open
static uint32 g_ringFrames = 0;          // as the app set it when capture started
static std::atomic<uint32> g_written{0};

static inline uint8 *Mem(uint32 addr)
{
  return &nuonEnv.systemBusDRAM[addr & SYSTEM_BUS_VALID_MEMORY_MASK];
}
static inline uint32 Rd32(uint32 addr)
{
  const uint8 *p = Mem(addr);
  return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) | ((uint32)p[2] << 8) | p[3];
}
static inline void Wr32(uint32 addr, uint32 v)
{
  uint8 *p = Mem(addr);
  p[0] = (uint8)(v >> 24); p[1] = (uint8)(v >> 16); p[2] = (uint8)(v >> 8); p[3] = (uint8)v;
}

// Capture thread: copy frames into the NUON ring, then publish the write count.
static void LiveAudioCallback(ma_device *, void *, const void *pInput, ma_uint32 frameCount)
{
  if (!pInput || !g_ringFrames)
    return;
  const int16 *in = (const int16 *)pInput;
  uint32 w = g_written.load(std::memory_order_relaxed);
  uint8 *ring = Mem(LIVEAUDIO_MAILBOX + LIVEAUDIO_RING_OFS);
  const uint32 mask = g_ringFrames - 1;
  for (ma_uint32 i = 0; i < frameCount; i++, w++)
  {
    uint8 *f = ring + (size_t)(w & mask) * 4;
    const uint16 l = (uint16)in[2 * i], r = (uint16)in[2 * i + 1];
    f[0] = (uint8)(l >> 8); f[1] = (uint8)l; f[2] = (uint8)(r >> 8); f[3] = (uint8)r;
  }
  g_written.store(w, std::memory_order_release);
  Wr32(LIVEAUDIO_MAILBOX + 0x0C, w);
}

void LiveAudio_SetMode(LiveAudioMode mode)
{
  if (mode != g_mode)
  {
    LiveAudio_Stop();
    g_failed = false;
  }
  g_mode = mode;
}

LiveAudioMode LiveAudio_GetMode()
{
  return g_mode;
}

void LiveAudio_Stop()
{
  if (g_device)
  {
    ma_device_uninit(g_device);           // joins the capture thread
    delete g_device;
    g_device = nullptr;
  }
  g_ringFrames = 0;
  g_failed = false;
}

static bool Start()
{
  const uint32 frames = Rd32(LIVEAUDIO_MAILBOX + 0x08);
  if (frames < 256 || frames > 65536 || (frames & (frames - 1)))
    return false;

  // Loopback is WASAPI-only. Elsewhere the default capture device is used instead
  // (on PulseAudio/PipeWire, a monitor source set as the default gives the same result).
#ifdef _WIN32
  const bool loopback = (g_mode == LiveAudioMode::Loopback);
#else
  const bool loopback = false;
#endif
  ma_device_config cfg = ma_device_config_init(loopback ? ma_device_type_loopback : ma_device_type_capture);
  cfg.capture.format   = ma_format_s16;
  cfg.capture.channels = 2;
  cfg.sampleRate       = 0;               // the device's own rate (the app adapts)
  cfg.dataCallback     = LiveAudioCallback;

  ma_device *dev = new ma_device;
  ma_result res;
#ifdef _WIN32
  ma_backend backends[] = { ma_backend_wasapi };
  res = loopback ? ma_device_init_ex(backends, 1, NULL, &cfg, dev)
                 : ma_device_init(NULL, &cfg, dev);
#else
  res = ma_device_init(NULL, &cfg, dev);
#endif
  if (res != MA_SUCCESS)
  {
    delete dev;
    return false;
  }

  g_ringFrames = frames;
  g_written.store(0, std::memory_order_relaxed);
  std::memset(Mem(LIVEAUDIO_MAILBOX + LIVEAUDIO_RING_OFS), 0, (size_t)frames * 4);
  Wr32(LIVEAUDIO_MAILBOX + 0x0C, 0);
  Wr32(LIVEAUDIO_MAILBOX + 0x10, dev->sampleRate);
  Wr32(LIVEAUDIO_MAILBOX + 0x18, loopback ? (uint32)LiveAudioMode::Loopback : (uint32)LiveAudioMode::Capture);

  if (ma_device_start(dev) != MA_SUCCESS)
  {
    ma_device_uninit(dev);
    delete dev;
    g_ringFrames = 0;
    return false;
  }
  g_device = dev;
  return true;
}

void LiveAudio_Poll()
{
  const bool requested = Rd32(LIVEAUDIO_MAILBOX) == LIVEAUDIO_MAGIC;
  if (!requested)
  {
    if (g_device)
      LiveAudio_Stop();
    g_failed = false;
    return;
  }
  Wr32(LIVEAUDIO_MAILBOX + 0x1C, LIVEAUDIO_FEATURES);
  if (g_mode == LiveAudioMode::Disabled)
  {
    Wr32(LIVEAUDIO_MAILBOX + 0x14, 3);
    return;
  }
  if (!g_device && !g_failed)
  {
    g_failed = !Start();
    if (nuonEnv.debugLogFile)
      fprintf(nuonEnv.debugLogFile, "LiveAudio: %s (%s)\n", g_failed ? "failed to open" : "started",
              g_mode == LiveAudioMode::Loopback ? "loopback" : "capture");
  }
  Wr32(LIVEAUDIO_MAILBOX + 0x14, g_device ? 1 : (g_failed ? 2 : 0));
}

#endif // LIBRETRO
