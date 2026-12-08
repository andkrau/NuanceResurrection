#ifndef GLWindowH
#define GLWindowH

#include "basetypes.h"
#include "InputManager.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define bUseSeparateThread false

//---------------------------------------------------------------------------
typedef bool (* GLWINDOW_CALLBACK)(WPARAM wparam, LPARAM lparam);
typedef bool (* GLWINDOW_RESIZECALLBACK)(uint16 width, uint16 height);
typedef bool (* GLWINDOW_KEYCALLBACK)(int16 vkey, uint32 keydata);

#define WM_TOGGLEFULLSCREEN (WM_USER+1)

#ifndef CDS_FULLSCREEN
#define CDS_FULLSCREEN (4)
#endif

class GLWindow final
{
public:
  HINSTANCE hInstance;
  HWND  hWnd;
  HDC   hDC;
  HGLRC hRC;

  int x, y;
  int width, height;
  int clientWidth, clientHeight;
  int fullScreenWidth, fullScreenHeight;
  volatile bool bVisible;
  bool bFullScreen;
  bool bLockAspect = false; // keep the client area 4:3 when the window is resized or maximized
  bool bAlwaysOnTop = true; // stay topmost when leaving fullscreen

  GLWindow();
  ~GLWindow();

  bool Create();
  void MessagePump();
  void ToggleFullscreen();
  void UpdateRestoreValues();
  // Client area size and top left corner of the window in its normal (not maximized, not fullscreen) state
  void GetNormalGeometry(int& clientW, int& clientH, int& clientX, int& clientY) const;
  InputManager* GetInputManager() { return inputManager; }

  GLWINDOW_KEYCALLBACK keyDownHandler;
  GLWINDOW_KEYCALLBACK keyUpHandler;
  GLWINDOW_RESIZECALLBACK resizeHandler;
  GLWINDOW_CALLBACK paintHandler;
  InputManager::CONTROLLER_CALLBACK applyControllerState;

  void CleanUp();

private:
  void OnResize(int _width, int _height);
  bool CreateWindowGL();
  bool RegisterWindowClass();
  bool ChangeScreenResolution(int width, int height);

  static unsigned WINAPI GLWindowMain(void *glWindow);
  static LRESULT CALLBACK GLWindowProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam);

  uintptr_t threadHandle;
  unsigned int threadID;

  uint32 windowStyle, windowExtendedStyle;
  uint32 fullScreenWindowStyle, fullScreenWindowExtendedStyle;

  InputManager *inputManager;

  int restoreWidth;
  int restoreHeight;
  int restoreX;
  int restoreY;
};

#endif
