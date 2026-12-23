// InputManager implementation for Linux - keyboard only (no SDL2 dependency)
#ifndef _WIN32

#include "InputManager.h"
#include "joystick.h"
#include "NuonEnvironment.h"
#include <cstdio>
#include <cstring>

extern NuonEnvironment nuonEnv;

InputManager::~InputManager() {}

// Every player's buttons come from the keyboard. Player 1 is always connected.
// Players 2-4 are connected only if they have at least one key set.
class InputManagerImpl : public InputManager
{
private:
  unsigned int player1Slot; // Z switches player 1 to the remote's slot (0) and back, unless a player has Z as a button
  uint16 keyButtons[MAX_PLAYERS];

  void Apply(CONTROLLER_CALLBACK applyState) const {
    for (unsigned int p = 1; p < MAX_PLAYERS; p++)
      ControllerSetConnected(PlayerSlot(p), nuonEnv.PlayerHasKeyMapping(p));
    if (!applyState) return;
    for (unsigned int p = 0; p < MAX_PLAYERS; p++) {
      const uint32 slot = (p == 0) ? player1Slot : PlayerSlot(p);
      if ((p == 0) || ControllerIsConnected(slot))
        applyState(slot, keyButtons[p], 0, 0);
    }
  }

  // Returns whether any player has the key as a button
  bool SetKey(int16 vkey, bool down) {
    bool isMapped = false;
    for (unsigned int p = 0; p < MAX_PLAYERS; p++) {
      const uint16 buttons = nuonEnv.GetCTRLRButtonsFromMapping(ControllerButtonMapping(KEY, vkey, 0), p);
      if (down) keyButtons[p] |= buttons;
      else keyButtons[p] &= (uint16)~buttons;
      isMapped |= (buttons != 0);
    }
    return isMapped;
  }

public:
  InputManagerImpl() : InputManager(), player1Slot(1), keyButtons{} {}
  ~InputManagerImpl() {}

  bool Init(HWND) override { Apply(nullptr); return true; }
  void Activate() override {}
  bool SetJoystick(unsigned int, int) override { return false; }

  void UpdateState(CONTROLLER_CALLBACK applyState, ANYPRESSED_CALLBACK anyPressed, void*) override {
    if (!anyPressed) Apply(applyState);
  }

  void keyDown(CONTROLLER_CALLBACK applyState, int16 vkey) override {
    SetKey(vkey, true);
    Apply(applyState);
  }

  void keyUp(CONTROLLER_CALLBACK applyState, int16 vkey) override {
    const bool isMapped = SetKey(vkey, false);
    // Z is the remote switch only while no player uses it as a button
    if (vkey == 'Z' && !isMapped) player1Slot = 1 - player1Slot;
    Apply(applyState);
  }

  bool GrabJoystick(HWND, size_t) override { return false; }
  void UngrabJoystick() override {}
  const Joystick* EnumJoysticks(size_t* pNumJoysticks) override { *pNumJoysticks = 0; return nullptr; }
};

InputManager* InputManager::Create() { return new InputManagerImpl(); }

bool InputManager::StrToInputType(const char* str, InputType* type)
{
  if (!strcasecmp("KEY", str)) { *type = KEY; return true; }
  if (!strcasecmp("JOYPOV", str)) { *type = JOYPOV; return true; }
  if (!strcasecmp("JOYAXIS", str)) { *type = JOYAXIS; return true; }
  if (!strcasecmp("JOYBUT", str)) { *type = JOYBUT; return true; }
  return false;
}

const char* InputManager::InputTypeToStr(InputType type)
{
  switch (type) {
    case KEY: return "KEY";
    case JOYPOV: return "JOYPOV";
    case JOYAXIS: return "JOYAXIS";
    case JOYBUT: return "JOYBUT";
    default: return "<unknown>";
  }
}

#endif
