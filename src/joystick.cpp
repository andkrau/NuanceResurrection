#include "basetypes.h"
#include <atomic>
#include "Bios.h"
#include "byteswap.h"
#include "mpe.h"
#include "joystick.h"
#include "NuonEnvironment.h"

extern NuonEnvironment nuonEnv;
ControllerData *controller;
// What the controller in port 1 says it has. A frontend with an analog stick
// or a spinner to offer adds CTRLR_ANALOG1 or CTRLR_QUADSPINNER1 before the
// game starts (libretro.cpp).
uint32 nuonControllerProperties = KEYBOARD_JOYSTICK_PROPERTIES;
// The controller is announced at start-up as newly plugged in, and a game that
// looks (Tempest 3000) then stops at "your controller configuration has
// changed, press start". With this false it is presented as having been
// there all along.
bool nuonControllerAnnounceAtBoot = true;

#define NUM_CONTROLLER_ENTRIES (9)

// Quadrature spinner (CTRLR_QUADSPINNER1) on controller 1.
// The host adds raw mouse X counts from its input thread; once per video frame
// SpinnerUpdate() scales them into spinner steps and writes d5.spinner1 as a
// free-running position that wraps at 8 bits (the value a POLYFACE spinner
// reports for QUADX). Tempest 3000 turns the claw counter-clockwise when the
// position grows, so mouse right (a spinner turned clockwise) counts down.
// It also ignores large jumps (32 per game frame does nothing, 16 works), so a
// single update moves at most SPINNER_MAX_STEP; faster movement is dropped.
static constexpr int32 SPINNER_MAX_STEP = 8;
static std::atomic<int32> spinnerCounts{0};
static float spinnerRemainder = 0.0f;
static uint8 spinnerPosition = 0;

static uint32 Controller1Properties()
{
  return nuonEnv.bSpinner ? (nuonControllerProperties | CTRLR_QUADSPINNER1) : nuonControllerProperties;
}

void SpinnerAddCounts(const int32 counts)
{
  spinnerCounts.fetch_add(counts, std::memory_order_relaxed);
}

void SpinnerUpdate()
{
  const int32 counts = spinnerCounts.exchange(0, std::memory_order_relaxed);
  if (!controller || !nuonEnv.bSpinner)
    return;

  spinnerRemainder += (float)counts * nuonEnv.spinnerScale;
  int32 steps = (int32)spinnerRemainder; // toward zero, the fraction carries over
  spinnerRemainder -= (float)steps;
  if (steps > SPINNER_MAX_STEP) steps = SPINNER_MAX_STEP;
  if (steps < -SPINNER_MAX_STEP) steps = -SPINNER_MAX_STEP;

  spinnerPosition = (uint8)(spinnerPosition + (nuonEnv.bSpinnerInvert ? steps : -steps));
  controller[1].d5.spinner1 = (int8)spinnerPosition;
}

void ControllerInitialize(MPE &mpe)
{
  //return the last 144 bytes of the BIOS region
  mpe.regs[0] = CONTROLLER_ADDRESS;
  controller = (ControllerData *)(nuonEnv.GetPointerToMemory(mpe.mpeIndex, CONTROLLER_ADDRESS));
  for(uint32 i = 0; i < NUM_CONTROLLER_ENTRIES; i++)
  {
    controller[i].config = 0;
    controller[i].buttons = 0;
    controller[i].remote_buttons = 0;
    controller[i].d1.xAxis = 0;
    controller[i].d2.yAxis = 0;
    controller[i].d3.xAxis2 = 0;
    controller[i].d4.yAxis2 = 0;
    controller[i].d5.quadjoyX = 0;
    controller[i].d6.quadjoyY = 0;
  }

  spinnerCounts.store(0, std::memory_order_relaxed);
  spinnerRemainder = 0.0f;
  spinnerPosition = 0;

  const uint32 properties = Controller1Properties();
  //the controller is connected (status) either way: a program that clears changed itself and then
  //reads status would otherwise see no controller
  controller[1].config = SwapBytes((uint32)(nuonControllerAnnounceAtBoot ? CONTROLLER_CHANGED_BIT : 0) | (uint32)CONTROLLER_STATUS_BIT | properties);
}

void DeviceDetect(MPE &mpe)
{
  const uint32 slot = mpe.regs[0];

  // no such slot (programs also pass -1), or no Controller array yet: nothing changed
  if((slot >= NUM_CONTROLLER_ENTRIES) || !controller)
  {
    mpe.regs[0] = 0xFFFFFFFFU;
    return;
  }

  if(slot == 1)
  {
    uint32 config = SwapBytes(controller[1].config);

    if((config & CONTROLLER_CHANGED_BIT) == 0)
    {
      mpe.regs[0] = 0xFFFFFFFFU; //unchanged: -1
      return;
    }

    if(controller)
    {
      config = SwapBytes((uint32)CONTROLLER_STATUS_BIT | Controller1Properties());

      controller[1].config = config;
    }

    mpe.regs[0] = 1;
  }
  else
  {
    controller[slot].config = 0;
    controller[slot].buttons = 0;
    controller[slot].d1.xAxis = 0;
    controller[slot].d2.yAxis = 0;
    controller[slot].d3.xAxis2 = 0;
    controller[slot].d4.yAxis2 = 0;
    controller[slot].d5.quadjoyX = 0;
    controller[slot].d6.quadjoyY = 0;

    mpe.regs[0] = 0; //No controller, for now
  }
}
