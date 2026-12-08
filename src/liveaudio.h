#ifndef _LIVEAUDIO_H
#define _LIVEAUDIO_H

// Live audio injection: host audio (WASAPI loopback of what the PC is playing, or
// a capture device) streamed into a ring buffer in NUON system RAM, for apps such
// as the VLM-2 runner that want a live audio source.
//
// Mailbox at LIVEAUDIO_MAILBOX (NUON address, big-endian longs):
//   +0x00 magic 'VLMA'        written by the app to request audio
//   +0x04 version (1)         app
//   +0x08 ring frames N       app, power of two, 256..65536
//   +0x0C write count         host: total frames written (monotonic, wraps at 2^32)
//   +0x10 sample rate         host: rate of the frames in the ring
//   +0x14 state               host: 0 idle, 1 running, 2 failed, 3 disabled in nuance.cfg
//   +0x18 source              host: 1 loopback, 2 capture device
//   +0x1C host features       host, written while the magic is present (even if disabled):
//                             bit 0 = video channels honour the DMA-flags row stride
//   +0x40 ring                N frames of big-endian int16 L, R
//
// Configure with [LiveAudio] Loopback / Capture / Disabled in nuance.cfg.
// Loopback needs WASAPI (Windows); elsewhere it uses the default capture device.
// Not available in the libretro core (no-op stubs).

#include "basetypes.h"

#define LIVEAUDIO_MAILBOX   0x80700000u
#define LIVEAUDIO_MAGIC     0x564C4D41u   // 'VLMA'
#define LIVEAUDIO_RING_OFS  0x40u
#define LIVEAUDIO_FEATURES  0x00000001u   // bit 0: DMA-flags stride fix in video.cpp

enum class LiveAudioMode { Disabled = 0, Loopback = 1, Capture = 2 };

void LiveAudio_SetMode(LiveAudioMode mode);
LiveAudioMode LiveAudio_GetMode();
void LiveAudio_Poll();     // call once per video field: starts/stops capture as the app requests
void LiveAudio_Stop();     // stop capture (program reload / exit)

#endif
