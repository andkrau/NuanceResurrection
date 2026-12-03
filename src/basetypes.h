#ifndef BASETYPES_H
#define BASETYPES_H

#if defined(__aarch64__) || defined(_M_ARM64) || defined(__arm__)
  // ARM has no x86 SSE intrinsics. The vendored sse2neon translation layer maps
  // the _mm_* / __m128i API onto NEON so the x86 emitter's lookup tables and the
  // SSSE3 byteswap helpers still compile (the JIT itself never runs on ARM, but
  // those translation units are always built).
  #define SSE2NEON_SUPPRESS_WARNINGS
  #include "sse2neon.h"
#else
  #include <immintrin.h>
#endif

#define ENABLE_ASSERTS
#define ENABLE_EMULATION_MESSAGEBOXES // also enables "DumpCompiledBlocks" option

#ifdef ENABLE_EMULATION_MESSAGEBOXES
// Shows an emulation error message. If the frontend sets nuonEnv.bStopOnEmulationError,
// emulation is stopped when the message is closed (see NuonEnvironment.cpp).
void EmulationMessageBox(const char* text, const char* caption);
#endif

#ifdef _WIN32
#define STRICT
#define WIN32_LEAN_AND_MEAN
typedef signed __int8 int8;
typedef signed __int16 int16;
typedef signed __int32 int32;
typedef signed __int64 int64;
typedef unsigned __int8 uint8;
typedef unsigned __int16 uint16;
typedef unsigned __int32 uint32;
typedef unsigned __int64 uint64;
typedef signed __int64 off64_t;
#else
#include <cstdint>
typedef int8_t int8;
typedef int16_t int16;
typedef int32_t int32;
typedef int64_t int64;
typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef uint64_t uint64;
#include "linux_compat.h"
#endif
typedef __m128 uint128;
typedef unsigned char uchar;
typedef signed char schar;

#if 1 // initialize all nuon memory to a defined value (0xcd, like VS debugger)
#include <cstring>
inline void init_nuon_mem(uint8* const p, const size_t length)
{
  memset(p,0xcd,length);
}
#else
inline void init_nuon_mem(const uint8* const p, const size_t length) {}
#endif

#ifdef ENABLE_ASSERTS
#include <cassert>
#else
#define assert(expression) ((void)0)
#endif

#endif
