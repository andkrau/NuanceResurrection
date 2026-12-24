#ifndef InputManagerH
#define InputManagerH

#include "basetypes.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tchar.h>

struct Joystick
{
  GUID guid;
  TCHAR tszName[MAX_PATH];
};

class InputManager
{
protected:
  InputManager() {}
public:
  enum InputType {
    // When modifying, update StrToInputType().
    KEY,
    JOYPOV,
    JOYAXIS,
    JOYBUT,
  };

  static InputManager* Create();
  static bool StrToInputType(const char* str, InputType* type);
  static const char* InputTypeToStr(InputType type);


  // Hands a controller's state to the NUON controller block: slot is the
  // _Controller[] entry (see PlayerSlot in joystick.h), buttons the CTRLR_*
  // bits, and the analog stick -128..127 with right and up positive.
  typedef void (*CONTROLLER_CALLBACK)(unsigned int slot, uint16 buttons, int8 analogX, int8 analogY);
  typedef void (*ANYPRESSED_CALLBACK)(void* ctx, InputType type, int idx, int subIdx);

  virtual ~InputManager() = 0;

  virtual bool Init(HWND hDisplayWnd) = 0;
  virtual void Activate() = 0;
  // The joystick (an index into EnumJoysticks) a player uses, or -1 for none
  virtual bool SetJoystick(unsigned int player, int idx) = 0;
  // The joystick a player uses, or -1 for none (Linux)
  virtual int GetJoystick(unsigned int /*player*/) const { return -1; }
  // The joystick input that presses a player's button (a CTRLR_BITNUM_*), including one that comes
  // from the joystick's standard layout and not from the config. False if there is none. (Linux)
  virtual bool GetPadMapping(unsigned int /*player*/, unsigned int /*bitnum*/, InputType* /*type*/, int* /*idx*/, int* /*subIdx*/) const { return false; }
  // Polls the players' joysticks and hands every player's state to applyState.
  // While a joystick is grabbed only that one is read, for anyPressed: it is
  // called with the first input newly pressed.
  virtual void UpdateState(CONTROLLER_CALLBACK applyState, ANYPRESSED_CALLBACK anyPressed, void* anyCtx) = 0;
  virtual void keyDown(CONTROLLER_CALLBACK applyState, int16 vkey) = 0;
  virtual void keyUp(CONTROLLER_CALLBACK applyState, int16 vkey) = 0;
  virtual bool GrabJoystick(HWND hWnd, size_t i) = 0;
  virtual void UngrabJoystick() = 0;
  virtual const Joystick* EnumJoysticks(size_t* pNumJoysticks) = 0;
};

#endif
