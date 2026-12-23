#include "InputManager.h"
#include "joystick.h"
#include "NuonEnvironment.h"

#include <cstdio>

#pragma warning(push)
#pragma warning(disable:6000 28251)
#define DIRECTINPUT_VERSION  0x0800
#include <dinput.h>
#pragma warning(pop)

extern NuonEnvironment nuonEnv;

InputManager::~InputManager() {}

class InputManagerImpl final : public InputManager
{
private:
  HINSTANCE hInstance;
  HWND hWnd;
  HWND hDisplayWnd;

  static BOOL CALLBACK EnumJoystickObjectsCallback(const DIDEVICEOBJECTINSTANCE* pDi8DevObj, VOID* pContext);
  static BOOL CALLBACK EnumJoysticksCallback(const DIDEVICEINSTANCE* pDi8Dev, VOID* pContext);

  LPDIRECTINPUT8 pDi8;
  LPDIRECTINPUTDEVICE8* pDi8Devs;

  Joystick* pJoysticks;
  size_t joyArrayLen;

  size_t numJoysticks;
  LPDIRECTINPUTDEVICE8 pPlayerJoy[MAX_PLAYERS]; // each player's joystick, or null
  LPDIRECTINPUTDEVICE8 pGrabbedJoy;

  // Z switches player 1 to the remote's slot (0) and back, unless a player has Z as a button
  unsigned int player1Slot;
  uint16 keyButtons[MAX_PLAYERS];
  // Each player's joystick as last read, for key events between reads
  uint16 joyButtons[MAX_PLAYERS];
  int8 joyAnalog[MAX_PLAYERS][2];

  // For anyPressed: what the grabbed joystick showed when last read
  bool povLastState[4][4];
  bool axisLastState[8][2];
  bool butLastState[128];

  bool IsUsed(LPDIRECTINPUTDEVICE8 pDev) const;
  void Acquire(LPDIRECTINPUTDEVICE8 pDev);
  void Unacquire(LPDIRECTINPUTDEVICE8 pDev);
  static bool ReadJoystick(LPDIRECTINPUTDEVICE8 pDev, DIJOYSTATE2& js);
  void ReportAnyPressed(const DIJOYSTATE2& js, ANYPRESSED_CALLBACK anyPressed, void* anyCtx);
  void UpdateConnections() const;
  void ApplyPlayer(CONTROLLER_CALLBACK applyState, unsigned int player) const;

public:
  InputManagerImpl() : InputManager(),
    hInstance(nullptr),
    hWnd(nullptr),
    hDisplayWnd(nullptr),
    pDi8(nullptr),
    pDi8Devs(nullptr),
    pJoysticks(nullptr),
    joyArrayLen(0),
    numJoysticks(0),
    pPlayerJoy{},
    pGrabbedJoy(nullptr),
    player1Slot(1),
    keyButtons{},
    joyButtons{},
    joyAnalog{},
    povLastState{},
    axisLastState{},
    butLastState{}
  {
  }
  ~InputManagerImpl();

  bool Init(HWND hDpyWnd) override;
  void Activate() override;
  bool SetJoystick(unsigned int player, int idx) override;
  void UpdateState(CONTROLLER_CALLBACK applyState, ANYPRESSED_CALLBACK anyPressed, void* anyCtx) override;
  void keyDown(CONTROLLER_CALLBACK applyState, int16 vkey) override;
  void keyUp(CONTROLLER_CALLBACK applyState, int16 vkey) override;
  bool GrabJoystick(HWND hWnd, size_t i) override;
  void UngrabJoystick() override;
  const Joystick* EnumJoysticks(size_t* pNumJoysticks) override;
};

struct ManagerAndDev
{
  InputManagerImpl* im;
  LPDIRECTINPUTDEVICE8 pDi8Dev;
};

BOOL CALLBACK InputManagerImpl::EnumJoystickObjectsCallback(const DIDEVICEOBJECTINSTANCE* pDi8DevObj, VOID* pContext)
{
  ManagerAndDev* md = (ManagerAndDev*)pContext;
  //TCHAR objMsg[1024];

  if (pDi8DevObj->dwType & DIDFT_PSHBUTTON)
  {
    /*_tcscpy_s(objMsg, _countof(objMsg), _T("Found a joystick button: "));
    _tcscat_s(objMsg, _countof(objMsg), pDi8DevObj->tszName);
    MessageBox(nullptr, objMsg, "Button found", MB_ICONINFORMATION);*/
  }
  else if (pDi8DevObj->dwType & DIDFT_ABSAXIS)
  {
    /*_tcscpy_s(objMsg, _countof(objMsg), _T("Found a joystick axis: "));
    _tcscat_s(objMsg, _countof(objMsg), pDi8DevObj->tszName);
    MessageBox(nullptr, objMsg, "Button found", MB_ICONINFORMATION);*/

    // Axes report -128..127 (was forced to -1, 0, 1). X/Y feed the NUON
    // analog stick; every axis still acts as a digital min/max "button" past half travel.
    DIPROPRANGE propRange = {};
    propRange.diph.dwSize = sizeof(propRange);
    propRange.diph.dwHeaderSize = sizeof(propRange.diph);
    propRange.diph.dwHow = DIPH_BYID;
    propRange.diph.dwObj = pDi8DevObj->dwType;
    propRange.lMin = -128;
    propRange.lMax = 127;

    const HRESULT hr = md->pDi8Dev->SetProperty(DIPROP_RANGE, &propRange.diph);

    if (FAILED(hr))
    {
      MessageBox(nullptr, "Failed DIRECTINPUTDEVICE8::SetProperty()", "Error", MB_ICONWARNING);
      return DIENUM_STOP;
    }
  }

  return DIENUM_CONTINUE;
}

BOOL CALLBACK InputManagerImpl::EnumJoysticksCallback(const DIDEVICEINSTANCE* pDi8Dev, VOID* pContext)
{
  InputManagerImpl* im = (InputManagerImpl*)pContext;
  const size_t i = im->numJoysticks;

  if (im->joyArrayLen < (i + 1))
  {
    size_t newJoyArrayLen = im->joyArrayLen ? im->joyArrayLen * 2 : 1;
    Joystick* newJoyArray = (Joystick*)realloc(im->pJoysticks, sizeof(im->pJoysticks[0]) * newJoyArrayLen);
    LPDIRECTINPUTDEVICE8* newDi8Devs = (LPDIRECTINPUTDEVICE8*)realloc(im->pDi8Devs, sizeof(im->pDi8Devs[0]) * newJoyArrayLen);

    if (!newJoyArray || !newDi8Devs) {
      im->numJoysticks--;
      return DIENUM_STOP;
    }

    im->pJoysticks = newJoyArray;
    im->pDi8Devs = newDi8Devs;
    im->joyArrayLen = newJoyArrayLen;
  }

  /*TCHAR joyMsg[1024];

  _sntprintf_s(joyMsg, _countof(joyMsg), _T("Found a joystick: %s - %s"), pDi8Dev->tszProductName, pDi8Dev->tszInstanceName);
  MessageBox(nullptr, joyMsg, "Joystick found", MB_ICONINFORMATION); */

  HRESULT hr = im->pDi8->CreateDevice(pDi8Dev->guidInstance, &im->pDi8Devs[i], nullptr);

  if (FAILED(hr))
  {
    MessageBox(nullptr, "Failed DirectInput::CreateDevice()", "Error", MB_ICONWARNING);
    return DIENUM_CONTINUE;
  }

  hr = im->pDi8Devs[i]->SetDataFormat(&c_dfDIJoystick2);

  if (FAILED(hr))
  {
    MessageBox(nullptr, "Failed DIRECTINPUTDEVICE8::SetDataFormat()", "Error", MB_ICONWARNING);
    im->pDi8Devs[i]->Release();
    im->pDi8Devs[i] = nullptr;
    return DIENUM_CONTINUE;
  }

  hr = im->pDi8Devs[i]->SetCooperativeLevel(im->hWnd, DISCL_EXCLUSIVE | DISCL_BACKGROUND);

  if (FAILED(hr))
  {
    MessageBox(nullptr, "Failed DIRECTINPUTDEVICE8::SetCooperativeLevel()", "Error", MB_ICONWARNING);
    im->pDi8Devs[i]->Release();
    im->pDi8Devs[i] = nullptr;
    return DIENUM_CONTINUE;
  }

  ManagerAndDev md;
  md.im = im;
  md.pDi8Dev = im->pDi8Devs[i];
  hr = im->pDi8Devs[i]->EnumObjects(EnumJoystickObjectsCallback, &md, DIDFT_ABSAXIS | DIDFT_PSHBUTTON | DIDFT_POV);

  if (FAILED(hr))
  {
    MessageBox(nullptr, "Failed DIRECTINPUTDEVICE8::EnumObjects()", "Error", MB_ICONWARNING);
    im->pDi8Devs[i]->Release();
    im->pDi8Devs[i] = nullptr;
    return DIENUM_CONTINUE;
  }

  im->pJoysticks[i].guid = pDi8Dev->guidInstance;
  _tcscpy_s(im->pJoysticks[i].tszName, _countof(im->pJoysticks[i].tszName), pDi8Dev->tszInstanceName);
  im->numJoysticks++;

  for (unsigned int p = 0; p < MAX_PLAYERS; p++)
  {
    if (im->pJoysticks[i].guid == nuonEnv.GetControllerJoystick(p))
      im->pPlayerJoy[p] = im->pDi8Devs[i];
  }

  return DIENUM_CONTINUE;
}

bool InputManagerImpl::Init(HWND hDpyWnd)
{
  hDisplayWnd = hWnd = hDpyWnd;
  hInstance =
#ifndef _WIN64
    (HINSTANCE)GetWindowLong(hWnd, GWL_HINSTANCE);
#else
    (HINSTANCE)GetWindowLongPtr(hWnd, GWLP_HINSTANCE);
#endif

  HRESULT hr = DirectInput8Create(hInstance, DIRECTINPUT_VERSION,
    IID_IDirectInput8, (VOID**)&pDi8, nullptr);

  if (FAILED(hr))
  {
    MessageBox(nullptr, "Failed DirectInput8Create()", "Error", MB_ICONWARNING);
    return false;
  }

  hr = pDi8->EnumDevices(DI8DEVCLASS_GAMECTRL, EnumJoysticksCallback, this, DIEDFL_ATTACHEDONLY);

  /*if (FAILED(hr) || (numJoysticks == 0))
  {
    MessageBox(nullptr, "Failed to enumerate joysticks, or no joystick found", "Error", MB_ICONWARNING);
    return false;
  }*/

  // Player 1 takes the first joystick when the one in the config is not there
  if (!pPlayerJoy[0] && !FAILED(hr) && (numJoysticks != 0)) pPlayerJoy[0] = pDi8Devs[0];

  UpdateConnections();

  return true;
}

InputManagerImpl::~InputManagerImpl()
{
  for (unsigned int p = 0; p < MAX_PLAYERS; p++)
  {
    if (pPlayerJoy[p]) pPlayerJoy[p]->Unacquire();
    pPlayerJoy[p] = nullptr;
  }

  for (size_t i = 0; i < numJoysticks; i++)
  {
    pDi8Devs[i]->Release();
  }

  free(pDi8Devs);
  free(pJoysticks);

  if (pDi8)
  {
    pDi8->Release();
    pDi8 = nullptr;
  }
}

bool InputManagerImpl::IsUsed(LPDIRECTINPUTDEVICE8 pDev) const
{
  for (unsigned int p = 0; p < MAX_PLAYERS; p++)
    if (pDev && (pPlayerJoy[p] == pDev)) return true;
  return false;
}

void InputManagerImpl::Acquire(LPDIRECTINPUTDEVICE8 pDev)
{
  if (pDev && (pDev != pGrabbedJoy)) pDev->Acquire();
}

void InputManagerImpl::Unacquire(LPDIRECTINPUTDEVICE8 pDev)
{
  // Only once no player uses it any more
  if (pDev && (pDev != pGrabbedJoy) && !IsUsed(pDev)) pDev->Unacquire();
}

// Player 1 is always connected. Players 2-4 are connected only if they have a
// joystick or at least one key set.
void InputManagerImpl::UpdateConnections() const
{
  for (unsigned int p = 1; p < MAX_PLAYERS; p++)
    ControllerSetConnected(PlayerSlot(p), (pPlayerJoy[p] != nullptr) || nuonEnv.PlayerHasKeyMapping(p));
}

void InputManagerImpl::Activate()
{
  for (unsigned int p = 0; p < MAX_PLAYERS; p++)
    Acquire(pPlayerJoy[p]);
}

bool InputManagerImpl::SetJoystick(const unsigned int player, const int idx)
{
  if (player >= MAX_PLAYERS) return false;
  if ((idx >= 0) && ((size_t)idx >= numJoysticks)) return false;
  if (pGrabbedJoy) return false;

  LPDIRECTINPUTDEVICE8 pOld = pPlayerJoy[player];
  pPlayerJoy[player] = (idx >= 0) ? pDi8Devs[idx] : nullptr;
  Unacquire(pOld);
  Acquire(pPlayerJoy[player]);

  joyButtons[player] = 0;
  joyAnalog[player][0] = joyAnalog[player][1] = 0;
  UpdateConnections();

  return true;
}

bool InputManagerImpl::GrabJoystick(HWND hWndGrab, size_t i)
{
  // Can't grab twice without ungrabbing
  if (hWnd != hDisplayWnd) return false;

  if (i >= numJoysticks) return false;

  if (IsUsed(pDi8Devs[i])) pDi8Devs[i]->Unacquire();

  HRESULT hr = pDi8Devs[i]->SetCooperativeLevel(hWndGrab, DISCL_EXCLUSIVE | DISCL_BACKGROUND);

  if (FAILED(hr))
  {
    MessageBox(nullptr, "Failed DIRECTINPUTDEVICE8::SetCooperativeLevel()", "Error", MB_ICONWARNING);
    return false;
  }

  hr = pDi8Devs[i]->Acquire();

  if (FAILED(hr))
  {
    pDi8Devs[i]->SetCooperativeLevel(hWnd, DISCL_EXCLUSIVE | DISCL_BACKGROUND);
    MessageBox(nullptr, "Failed DIRECTINPUTDEVICE8::Acquire()", "Error", MB_ICONWARNING);
    return false;
  }

  hWnd = hWndGrab;
  pGrabbedJoy = pDi8Devs[i];

  // Whatever is held as the grab starts is not a new press
  DIJOYSTATE2 js;
  if (ReadJoystick(pGrabbedJoy, js))
    ReportAnyPressed(js, nullptr, nullptr);

  return true;
}

void InputManagerImpl::UngrabJoystick()
{
  if (hWnd == hDisplayWnd) return;

  hWnd = hDisplayWnd;

  pGrabbedJoy->Unacquire();

  pGrabbedJoy->SetCooperativeLevel(hWnd, DISCL_EXCLUSIVE | DISCL_BACKGROUND);

  LPDIRECTINPUTDEVICE8 pDev = pGrabbedJoy;
  pGrabbedJoy = nullptr;

  if (IsUsed(pDev))
  {
    pDev->Acquire();
  }
}

const Joystick* InputManagerImpl::EnumJoysticks(size_t* pNumJoysticks)
{
  *pNumJoysticks = numJoysticks;
  return pJoysticks;
}

bool InputManagerImpl::ReadJoystick(LPDIRECTINPUTDEVICE8 pDev, DIJOYSTATE2& js)
{
  HRESULT hr;
  int tries = 0;
  do {
    hr = pDev->Poll();
    if (!FAILED(hr)) hr = pDev->GetDeviceState(sizeof(DIJOYSTATE2), &js);
    if (FAILED(hr)) hr = pDev->Acquire();
  } while ((hr == DIERR_INPUTLOST) && (++tries < 4));

  return !FAILED(hr);
}

// The joystick axes lX..rglSlider[1], in the order JOYAXIS_<idx> numbers them
static constexpr size_t AxisCount = (offsetof(DIJOYSTATE2, rglSlider) + sizeof(DIJOYSTATE2::rglSlider) -
                                     offsetof(DIJOYSTATE2, lX)) / sizeof(LONG);

// Which of the POV hat's directions (0 = up, 1 = right, 2 = down, 3 = left) an angle holds:
// a diagonal holds both of its neighbours
static void PovDirections(const DWORD angle, bool dirs[4])
{
  dirs[0] = dirs[1] = dirs[2] = dirs[3] = false;

  if (LOWORD(angle) == 0xFFFF) return; // Centered

  // Eight sectors of 45 degrees, the first centred on north
  const unsigned int sector = ((angle + 2250) / 4500) % 8;
  switch (sector)
  {
  case 0: dirs[0] = true; break;
  case 1: dirs[0] = dirs[1] = true; break;
  case 2: dirs[1] = true; break;
  case 3: dirs[1] = dirs[2] = true; break;
  case 4: dirs[2] = true; break;
  case 5: dirs[2] = dirs[3] = true; break;
  case 6: dirs[3] = true; break;
  default: dirs[3] = dirs[0] = true; break;
  }
}

// Is the joystick input a mapping names held? An axis counts past half travel.
static bool IsHeld(const DIJOYSTATE2& js, const ControllerButtonMapping& m)
{
  switch (m.type)
  {
  case InputManager::JOYBUT:
    return (m.idx >= 0) && ((size_t)m.idx < _countof(js.rgbButtons)) && (js.rgbButtons[m.idx] & 0x80);

  case InputManager::JOYAXIS:
    if ((m.idx < 0) || ((size_t)m.idx >= AxisCount)) return false;
    return m.subIdx ? ((&js.lX)[m.idx] >= 64) : ((&js.lX)[m.idx] <= -64);

  case InputManager::JOYPOV:
  {
    if ((m.idx < 0) || ((size_t)m.idx >= _countof(js.rgdwPOV)) || (m.subIdx < 0) || (m.subIdx > 3)) return false;
    bool dirs[4];
    PovDirections(js.rgdwPOV[m.idx], dirs);
    return dirs[m.subIdx];
  }

  default:
    return false;
  }
}

// Calls anyPressed (when given) with the first input pressed since the last call
void InputManagerImpl::ReportAnyPressed(const DIJOYSTATE2& js, ANYPRESSED_CALLBACK anyPressed, void* anyCtx)
{
  static_assert(_countof(js.rgdwPOV) <= _countof(povLastState), "POV state");
  static_assert(AxisCount <= _countof(axisLastState), "axis state");
  static_assert(_countof(js.rgbButtons) <= _countof(butLastState), "button state");

  bool reported = !anyPressed;
  auto report = [&](bool now, bool& last, InputType type, int idx, int subIdx) {
    if (now && !last && !reported)
    {
      anyPressed(anyCtx, type, idx, subIdx);
      reported = true;
    }
    last = now;
  };

  for (int idx = 0; idx < (int)_countof(js.rgdwPOV); idx++)
  {
    bool dirs[4];
    PovDirections(js.rgdwPOV[idx], dirs);
    // A diagonal is not clear enough to bind
    const int held = dirs[0] + dirs[1] + dirs[2] + dirs[3];
    for (int subIdx = 0; subIdx < 4; subIdx++)
      report(dirs[subIdx] && (held == 1), povLastState[idx][subIdx], JOYPOV, idx, subIdx);
  }

  for (int idx = 0; idx < (int)AxisCount; idx++)
  {
    const LONG v = (&js.lX)[idx];
    report(v <= -64, axisLastState[idx][0], JOYAXIS, idx, 0);
    report(v >= 64, axisLastState[idx][1], JOYAXIS, idx, 1);
  }

  for (int idx = 0; idx < (int)_countof(js.rgbButtons); idx++)
    report((js.rgbButtons[idx] & 0x80) != 0, butLastState[idx], JOYBUT, idx, 0);
}

void InputManagerImpl::ApplyPlayer(CONTROLLER_CALLBACK applyState, const unsigned int player) const
{
  if (!applyState) return;
  const uint32 slot = (player == 0) ? player1Slot : PlayerSlot(player);
  if ((player != 0) && !ControllerIsConnected(slot)) return;
  applyState(slot, keyButtons[player] | joyButtons[player], joyAnalog[player][0], joyAnalog[player][1]);
}

void InputManagerImpl::UpdateState(CONTROLLER_CALLBACK applyState, ANYPRESSED_CALLBACK anyPressed, void* anyCtx)
{
  // Binding an input in the configuration dialog: only the grabbed joystick
  if (anyPressed)
  {
    DIJOYSTATE2 js;
    if (pGrabbedJoy && ReadJoystick(pGrabbedJoy, js))
      ReportAnyPressed(js, anyPressed, anyCtx);
    return;
  }

  // Setting or removing a player's keys can connect or disconnect that player
  UpdateConnections();

  for (unsigned int p = 0; p < MAX_PLAYERS; p++)
  {
    uint16 buttons = 0;
    int8 analog[2] = {};

    // The same joystick can serve more than one player; one being bound in the dialog serves none
    LPDIRECTINPUTDEVICE8 pJoy = pPlayerJoy[p];
    DIJOYSTATE2 js;
    if (pJoy && (pJoy != pGrabbedJoy) && ReadJoystick(pJoy, js))
    {
      for (unsigned int bit = 0; bit < 16; bit++)
        if (IsHeld(js, nuonEnv.GetMappingForCTRLRBitnum(bit, p)))
          buttons |= (uint16)(1u << bit);

      // Analog stick for the NUON controller (right and up = positive). Each axis
      // reads the joystick axis its mapping names, negated when the mapping says
      // that axis's minimum is the positive end (DirectInput Y grows downwards)
      for (unsigned int a = 0; a < 2; a++)
      {
        const ControllerButtonMapping& m = nuonEnv.GetAnalogMapping(a, p);
        LONG v = 0;
        if ((m.idx >= 0) && ((size_t)m.idx < AxisCount))
          v = m.subIdx ? (&js.lX)[m.idx] : -(&js.lX)[m.idx];
        analog[a] = (int8)(v < -128 ? -128 : v > 127 ? 127 : v);
      }
    }

    joyButtons[p] = buttons;
    joyAnalog[p][0] = analog[0];
    joyAnalog[p][1] = analog[1];
    ApplyPlayer(applyState, p);
  }
}

void InputManagerImpl::keyDown(CONTROLLER_CALLBACK applyState, int16 vkey)
{
  for (unsigned int p = 0; p < MAX_PLAYERS; p++)
    keyButtons[p] |= nuonEnv.GetCTRLRButtonsFromMapping(ControllerButtonMapping(KEY, vkey, 0), p);

  for (unsigned int p = 0; p < MAX_PLAYERS; p++)
    ApplyPlayer(applyState, p);
}

void InputManagerImpl::keyUp(CONTROLLER_CALLBACK applyState, int16 vkey)
{
  bool isMapped = false;
  for (unsigned int p = 0; p < MAX_PLAYERS; p++)
  {
    const uint16 buttons = nuonEnv.GetCTRLRButtonsFromMapping(ControllerButtonMapping(KEY, vkey, 0), p);
    keyButtons[p] &= ~buttons;
    isMapped |= (buttons != 0);
  }

  // Z is the remote switch only while no player uses it as a button
  if ((vkey == 'Z') && !isMapped)
  {
    player1Slot = 1 - player1Slot;
  }

  for (unsigned int p = 0; p < MAX_PLAYERS; p++)
    ApplyPlayer(applyState, p);
}


InputManager* InputManager::Create()
{
  return new InputManagerImpl();
}

bool InputManager::StrToInputType(const char* str, InputType* type)
{
#define TYPE_CASE(t) \
do { \
  if (!_stricmp(#t, str)) \
  { \
    *type = t; \
    return true; \
  } \
} while (0)

  TYPE_CASE(KEY);
  TYPE_CASE(JOYPOV);
  TYPE_CASE(JOYAXIS);
  TYPE_CASE(JOYBUT);

#undef TYPE_CASE

  return false;
}

const char* InputManager::InputTypeToStr(InputType type)
{
#define TYPE_CASE(t) \
do { \
  case t: return #t; \
} while (0)

  switch (type)
  {
    TYPE_CASE(KEY);
    TYPE_CASE(JOYPOV);
    TYPE_CASE(JOYAXIS);
    TYPE_CASE(JOYBUT);
  default:
    // Only reached if someone adds a new type and forgets to update this function
    return "<Update_InputTypeToStr>";
  }

#undef TYPE_CASE
}
