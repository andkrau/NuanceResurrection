#include "basetypes.h"
#include <ctime>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include "byteswap.h"
#include "NuonEnvironment.h"
#include "timer.h"
#include "mpe.h"

extern NuonEnvironment nuonEnv;

extern _LARGE_INTEGER tickFrequency;
_LARGE_INTEGER ticksAtBootTime;

static uint32 deterministicCyclesPerUs = 0; // 0 = host clock

// Emulated date at boot in deterministic mode (2001-01-01 00:00:00 UTC), so _TimeOfDay is the same on every run
constexpr time_t DETERMINISTIC_EPOCH = 978307200;

//

typedef LONG(CALLBACK* NTSETTIMERRESOLUTION)(IN ULONG DesiredTime,
	IN BOOLEAN SetResolution,
	OUT PULONG ActualTime);
static NTSETTIMERRESOLUTION NtSetTimerResolution;

typedef LONG(CALLBACK* NTQUERYTIMERRESOLUTION)(OUT PULONG MaximumTime,
	OUT PULONG MinimumTime,
	OUT PULONG CurrentTime);
static NTQUERYTIMERRESOLUTION NtQueryTimerResolution;

static HMODULE hNtDll = NULL;
static ULONG win_timer_old_period = -1;

static TIMECAPS win_timer_caps;
static MMRESULT win_timer_result = TIMERR_NOCANDO;

static void set_lowest_possible_win_timer_resolution()
{
	// First crank up the multimedia timer resolution to its max
	// this gives the system much finer timeslices (usually 1-2ms)
	win_timer_result = timeGetDevCaps(&win_timer_caps, sizeof(win_timer_caps));
	if (win_timer_result == TIMERR_NOERROR)
		timeBeginPeriod(win_timer_caps.wPeriodMin);

	// Then try the even finer sliced (usually 0.5ms) low level variant
	hNtDll = LoadLibrary("NtDll.dll");
	if (hNtDll) {
		NtQueryTimerResolution = (NTQUERYTIMERRESOLUTION)GetProcAddress(hNtDll, "NtQueryTimerResolution");
		NtSetTimerResolution = (NTSETTIMERRESOLUTION)GetProcAddress(hNtDll, "NtSetTimerResolution");
		if (NtQueryTimerResolution && NtSetTimerResolution) {
			ULONG min_period, tmp;
			NtQueryTimerResolution(&tmp, &min_period, &win_timer_old_period);
			if (min_period < 4500) // just to not screw around too much with the time (i.e. potential timer improvements in future HW/OSs), limit timer period to 0.45ms (picked 0.45 here instead of 0.5 as apparently some current setups can feature values just slightly below 0.5, so just leave them at this native rate then)
				min_period = 5000;
			if (min_period < 10000) // only set this if smaller 1ms, cause otherwise timeBeginPeriod already did the job
				NtSetTimerResolution(min_period, TRUE, &tmp);
			else
				win_timer_old_period = -1;
		}
	}
}

static void restore_win_timer_resolution()
{
	// restore both timer resolutions

	if (hNtDll) {
		if (win_timer_old_period != -1)
		{
			ULONG tmp;
			NtSetTimerResolution(win_timer_old_period, FALSE, &tmp);
			win_timer_old_period = -1;
		}
		FreeLibrary(hNtDll);
		hNtDll = NULL;
	}

	if (win_timer_result == TIMERR_NOERROR)
	{
		timeEndPeriod(win_timer_caps.wPeriodMin);
		win_timer_result = TIMERR_NOCANDO;
	}
}

//

void InitializeTimingMethod(void)
{
  set_lowest_possible_win_timer_resolution();

  const bool available = (QueryPerformanceFrequency((_LARGE_INTEGER *)&tickFrequency) != 0);
  assert(available);

  QueryPerformanceCounter((_LARGE_INTEGER *)&ticksAtBootTime);
}

void DeInitTimingMethod(void)
{
  restore_win_timer_resolution();
}

void TimeOfDay(MPE &mpe)
{
  const uint32 getset = mpe.regs[1];

  if(getset == 0)
  {
    const uint32 ptrNuonTime = mpe.regs[0];

    _currenttime *nuonTime = (_currenttime *)nuonEnv.GetPointerToBiosParam(mpe, ptrNuonTime, sizeof(_currenttime));

    //Get time and fill time structure

    static time_t oldTime{0};
    time_t currTime;
    static struct tm pcTime;
    static long offset;

    if(deterministicCyclesPerUs)
      currTime = DETERMINISTIC_EPOCH + (time_t)(useconds_since_start() / 1000000);
    else
      time(&currTime);
    if(currTime != oldTime && deterministicCyclesPerUs)
    {
      // UTC, so the result does not depend on the host's time zone either
#ifdef _WIN32
      gmtime_s(&pcTime,&currTime);
#else
      gmtime_r(&currTime,&pcTime);
#endif
      offset = 0;
      oldTime = currTime;
    }
    else if(currTime != oldTime)
    {
      localtime_s(&pcTime,&currTime);
#if defined(__MINGW32__) || defined(__MINGW64__)
      // MinGW's libmsvcrt doesn't always export _get_timezone; tzset()+_timezone is equivalent and universally available
      tzset();
      offset = _timezone;
#else
      _get_timezone(&offset);
#endif

      oldTime = currTime;
    }

    nuonTime->sec = pcTime.tm_sec;
    nuonTime->min = pcTime.tm_min;
    nuonTime->hour = pcTime.tm_hour;
    nuonTime->wday = pcTime.tm_wday;
    nuonTime->mday = pcTime.tm_mday;
    nuonTime->month = pcTime.tm_mon + 1; //according to the SDK, january = 1
    nuonTime->year = pcTime.tm_year + 1900; //Nuon year field is the actual year value, not a delta
    nuonTime->isdst = pcTime.tm_isdst;
    nuonTime->timezone = offset/60; //Nuon timezone field is in minutes rather than seconds

    //A value of -1 in the Nuon field indicates that the system doesn't keep track of DST.
    if(pcTime.tm_isdst > 0)
    {
      nuonTime->isdst = 1;
    }
    else if (pcTime.tm_isdst == 0)
    {
      nuonTime->isdst = 0;
    }
    else
    {
      nuonTime->isdst = -1;
    }

    SwapVectorBytes((uint32 *)&nuonTime->sec);
    SwapVectorBytes((uint32 *)&nuonTime->mday);
    SwapScalarBytes((uint32 *)&nuonTime->isdst);
    SwapScalarBytes((uint32 *)&nuonTime->timezone);

    mpe.regs[0] = 0;
  }
  else
  {
    //Set time using values in time structure

    //Not allowed to set the time
    mpe.regs[0] = -1;
  }
}

void SetDeterministicTiming(const uint32 cyclesPerUs)
{
  deterministicCyclesPerUs = cyclesPerUs;
}

uint32 GetDeterministicTiming()
{
  return deterministicCyclesPerUs;
}

uint64 useconds_since_start()
{
  if(deterministicCyclesPerUs)
    return nuonEnv.loopCycles / deterministicCyclesPerUs;

  _LARGE_INTEGER counter;
  QueryPerformanceCounter((_LARGE_INTEGER *)&counter);

  const unsigned long long cur_tick = (unsigned long long)(counter.QuadPart - ticksAtBootTime.QuadPart);
  return ((unsigned long long)tickFrequency.QuadPart < 100000000ull) ? (cur_tick * 1000000ull / (unsigned long long)tickFrequency.QuadPart)
        : (cur_tick * 1000ull / ((unsigned long long)tickFrequency.QuadPart / 1000ull));
}

void TimeElapsed(MPE &mpe)
{
  const uint32 ptrSecs = mpe.regs[0];
  const uint32 ptrUSecs = mpe.regs[1];

  uint64 useconds = useconds_since_start();
  const uint64 seconds = useconds / 1000000;
  const uint64 mseconds = (ptrUSecs == 0) ? (5 * (useconds / 5000)) : (useconds / 1000); // if ptrUSecs == 0, then this should actually be only in 5msec steps (as granularity of system timer 0 is 5msecs)
  useconds = useconds % 1000000; // returns number of microseconds elapsed within the second

  //Store seconds if pointer is not NULL
  if(ptrSecs)
  {
    uint32 *const memPtr = (uint32 *)nuonEnv.GetPointerToBiosParam(mpe, ptrSecs, sizeof(uint32));
    *memPtr = SwapBytes((uint32)seconds);
  }

  //Store microseconds if pointer is not NULL
  if(ptrUSecs)
  {
    uint32 *const memPtr = (uint32 *)nuonEnv.GetPointerToBiosParam(mpe, ptrUSecs, sizeof(uint32));
    *memPtr = SwapBytes((uint32)useconds);
  }

  mpe.regs[0] = (uint32)mseconds;
}

void TimerInit(const uint32 whichTimer, const uint32 rate)
{
  nuonEnv.timer_rate[whichTimer] = rate;
}

void TimerInit(MPE &mpe)
{
  const int32 whichTimer = mpe.regs[0];
  const int32 rate = mpe.regs[1];

  // TimerInit(n) programs hardware system timer n. Timer 0 is reserved for the BIOS (200Hz).
  // System timer 2 (interrupt kIntrSystimer2) is kept in timer_rate[3], because timer_rate[2]
  // is the video timer that InitBios sets up at ~50 or 60Hz.
  if(whichTimer == 1)
  {
    TimerInit(1,rate);
    mpe.regs[0] = 1;
  }
  else if(whichTimer == 2)
  {
    TimerInit(3,rate);
    mpe.regs[0] = 1;
  }
  else
  {
    mpe.regs[0] = 0; // reserved (0) or nonexistent timer
  }
}
