#include "basetypes.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <process.h>
#include <tchar.h>
#include <mutex>
#include <GL/glew.h>
#include <GL/gl.h>
#include "GLWindow.h"
#include "NuanceMain.h"
#include "hal_n501.h"
#include "NuonEnvironment.h"
#include "joystick.h"
#include "video.h"

extern NuonEnvironment nuonEnv;
extern bool Load(const char* file);

/****************************************************************************
OpenGL Window Code
****************************************************************************/

extern vidTexInfo videoTexInfo;

extern std::mutex gfx_lock;

GLWindow::GLWindow()
{
  bFullScreen = false; // starting fullscreen from the start is broken at the moment, so leave at false and rather toggle dynamically later on

  bVisible = false;

  keyDownHandler = 0;
  keyUpHandler = 0;
  paintHandler = 0;
  resizeHandler = 0;

  clientWidth = VIDEO_WIDTH; // native res
  clientHeight = VIDEO_HEIGHT;
  fullScreenWidth = 1920; // fullscreen res, only used if bFullScreen is set to true in ctor!
  fullScreenHeight = 1080;

  if(!bFullScreen)
  {
    x = 100;
    y = 100;
  }
  else
  {
    x = 0;
    y = 0;
  }

  windowStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_THICKFRAME;
  windowExtendedStyle = WS_EX_APPWINDOW;

  fullScreenWindowStyle = WS_POPUP;
  fullScreenWindowExtendedStyle = WS_EX_APPWINDOW | WS_EX_TOPMOST;

  UpdateRestoreValues();
}

GLWindow::~GLWindow()
{
}

void GLWindow::UpdateRestoreValues()
{
  RECT windowRect = {0, 0, clientWidth, clientHeight};
  restoreX = x;
  restoreY = y;
  AdjustWindowRectEx(&windowRect, windowStyle, 0, windowExtendedStyle);
  restoreWidth = width = windowRect.right - windowRect.left;
  restoreHeight = height = windowRect.bottom - windowRect.top;
}

void GLWindow::OnResize(int _width, int _height)
{
  RECT windowRect;

  GetWindowRect(hWnd, &windowRect);
  x = windowRect.left;
  y = windowRect.top;
  GetClientRect(hWnd, &windowRect);
  clientWidth = windowRect.right - windowRect.left;
  clientHeight = windowRect.bottom - windowRect.top;
  if(!bFullScreen)
  {
    UpdateRestoreValues();
  }
}

void GLWindow::GetNormalGeometry(int& clientW, int& clientH, int& clientX, int& clientY) const
{
  RECT frame = {0, 0, 0, 0};
  AdjustWindowRectEx(&frame, windowStyle, 0, windowExtendedStyle);

  if(bFullScreen)
  {
    // Saved when fullscreen was entered: the window's outer top left and its client size
    clientW = restoreWidth;
    clientH = restoreHeight;
    clientX = restoreX - frame.left;
    clientY = restoreY - frame.top;
    return;
  }

  WINDOWPLACEMENT wp;
  wp.length = sizeof(wp);
  GetWindowPlacement(hWnd, &wp);
  RECT r = wp.rcNormalPosition; // workspace coordinates: relative to the monitor's work area
  MONITORINFO mi;
  mi.cbSize = sizeof(mi);
  if(GetMonitorInfo(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi))
    OffsetRect(&r, mi.rcWork.left - mi.rcMonitor.left, mi.rcWork.top - mi.rcMonitor.top);
  clientW = (r.right - r.left) - (frame.right - frame.left);
  clientH = (r.bottom - r.top) - (frame.bottom - frame.top);
  clientX = r.left - frame.left;
  clientY = r.top - frame.top;
}

void GLWindow::ToggleFullscreen()
{
  PostMessage(hWnd, WM_TOGGLEFULLSCREEN, 0, 0);
}

bool GLWindow::ChangeScreenResolution(int _width, int _height)
{
  DEVMODE dmScreenSettings;
  ZeroMemory(&dmScreenSettings, sizeof(DEVMODE));
  dmScreenSettings.dmSize	= sizeof(DEVMODE);
  dmScreenSettings.dmPelsWidth = _width;
  dmScreenSettings.dmPelsHeight = _height;
  dmScreenSettings.dmBitsPerPel = 32;
  dmScreenSettings.dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT;
  if(ChangeDisplaySettings(&dmScreenSettings, CDS_FULLSCREEN) != DISP_CHANGE_SUCCESSFUL)
    return false;
  return true;
}

bool GLWindow::CreateWindowGL()
{
  uint32 wStyle = windowStyle;
  uint32 wStyleEx = windowExtendedStyle;

  PIXELFORMATDESCRIPTOR pfd;
  pfd.nSize = sizeof(PIXELFORMATDESCRIPTOR);
  pfd.nVersion = 1;
  pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
  pfd.iPixelType = PFD_TYPE_RGBA;
  pfd.cColorBits = 32;
  pfd.cRedBits = pfd.cRedShift = pfd.cGreenBits = pfd.cGreenShift = pfd.cBlueBits = pfd.cBlueShift = 0;
  pfd.cAlphaBits = pfd.cAlphaShift = pfd.cAccumBits = pfd.cAccumRedBits = pfd.cAccumGreenBits = pfd.cAccumBlueBits
                 = pfd.cAccumAlphaBits = 0;
  pfd.cDepthBits = 0;
  pfd.cStencilBits = 0;
  pfd.cAuxBuffers = 0;
  pfd.iLayerType = PFD_MAIN_PLANE;
  pfd.bReserved = 0;
  pfd.dwLayerMask = 0;
  pfd.dwVisibleMask = 0;
  pfd.dwDamageMask = 0;

  if(bLockAspect)
    clientHeight = (clientWidth * 3 + 2) / 4;

  RECT windowRect = {x, y, clientWidth + x, clientHeight + y};

  AdjustWindowRectEx(&windowRect, windowStyle, 0, windowExtendedStyle);
  if(!MonitorFromRect(&windowRect, MONITOR_DEFAULTTONULL))
  {
    // A configured position that is on no monitor (e.g. one that was disconnected)
    x = 100;
    y = 100;
    windowRect = {x, y, clientWidth + x, clientHeight + y};
    AdjustWindowRectEx(&windowRect, windowStyle, 0, windowExtendedStyle);
  }
  restoreX = x;
  restoreY = y;
  restoreWidth = windowRect.right - windowRect.left;
  restoreHeight = windowRect.bottom - windowRect.top;

  if(bFullScreen)
  {
    if(!ChangeScreenResolution(fullScreenWidth, fullScreenHeight))
    {
      // Fullscreen Mode Failed.  Run In Windowed Mode Instead
      MessageBox(HWND_DESKTOP,"Mode Switch Failed.\nRunning In Windowed Mode.", "Error", MB_OK | MB_ICONEXCLAMATION);
      bFullScreen = false;
    }
    else
    {
      // Fullscreen mode switch succeeded
      wStyle = fullScreenWindowStyle;
      wStyleEx = fullScreenWindowExtendedStyle;
      clientWidth = fullScreenWidth;
      clientHeight = fullScreenHeight;
      windowRect.left = 0;
      windowRect.top = 0;
      windowRect.right = fullScreenWidth;
      windowRect.bottom = fullScreenHeight;
      AdjustWindowRectEx(&windowRect, fullScreenWindowStyle, 0, fullScreenWindowExtendedStyle);
      x = windowRect.left;
      y = windowRect.top;
      width = windowRect.right - windowRect.left;
      height = windowRect.bottom - windowRect.top;
    }
  }

  // Create The OpenGL Window
  hWnd = CreateWindowEx(
    wStyleEx,
    "NuanceGLWindow",
    "Nuance (F1 to toggle fullscreen)",
    wStyle,
    windowRect.left, windowRect.top,
    windowRect.right - windowRect.left,
    windowRect.bottom - windowRect.top,
    HWND_DESKTOP,
    0,
    hInstance,
    this);

  if(!hWnd)
  {
    LPVOID lpMsgBuf;
    if (!FormatMessage( 
        FORMAT_MESSAGE_ALLOCATE_BUFFER | 
        FORMAT_MESSAGE_FROM_SYSTEM | 
        FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL,
        GetLastError(),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), // Default language
        (LPTSTR) &lpMsgBuf,
        0,
        NULL ))
    {
      // Handle the error.
      return false;
    }

    // Process any inserts in lpMsgBuf.
    // ...

    // Display the string.
    MessageBox( NULL, (LPCTSTR)lpMsgBuf, "Error", MB_OK | MB_ICONINFORMATION );

    // Free the buffer.
    LocalFree( lpMsgBuf );  

    return false;
  }

  // Spinner: relative mouse X from raw input, so movement keeps counting when
  // the cursor reaches the edge of the screen and pointer acceleration is ignored
  if (nuonEnv.bSpinner)
  {
    RAWINPUTDEVICE rid;
    rid.usUsagePage = 0x01; // generic desktop
    rid.usUsage = 0x02;     // mouse
    rid.dwFlags = 0;        // only while the window has the focus
    rid.hwndTarget = hWnd;
    RegisterRawInputDevices(&rid, 1, sizeof(rid));
  }

  hDC = GetDC(hWnd);

  if(!hDC)
  {
    LPVOID lpMsgBuf;
    if (!FormatMessage( 
        FORMAT_MESSAGE_ALLOCATE_BUFFER | 
        FORMAT_MESSAGE_FROM_SYSTEM | 
        FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL,
        GetLastError(),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), // Default language
        (LPTSTR) &lpMsgBuf,
        0,
        NULL ))
    {
      // Handle the error.
      DestroyWindow(hWnd);
      hWnd = 0;
      return false;
    }

    // Process any inserts in lpMsgBuf.
    // ...

    // Display the string.
    MessageBox( NULL, (LPCTSTR)lpMsgBuf, "Error", MB_OK | MB_ICONINFORMATION );

    // Free the buffer.
    LocalFree( lpMsgBuf );  

    DestroyWindow(hWnd);
    hWnd = 0;
    return false;
  }

  const GLuint PixelFormat = ChoosePixelFormat(hDC, &pfd);
  if(!PixelFormat)
  {
    LPVOID lpMsgBuf;
    if (!FormatMessage( 
        FORMAT_MESSAGE_ALLOCATE_BUFFER | 
        FORMAT_MESSAGE_FROM_SYSTEM | 
        FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL,
        GetLastError(),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), // Default language
        (LPTSTR) &lpMsgBuf,
        0,
        NULL ))
    {
      // Handle the error.
		  ReleaseDC(hWnd, hDC);
		  hDC = 0;
		  DestroyWindow(hWnd);
		  hWnd = 0;
      return false;
    }

    // Process any inserts in lpMsgBuf.
    // ...

    // Display the string.
    MessageBox( NULL, (LPCTSTR)lpMsgBuf, "Error", MB_OK | MB_ICONINFORMATION );

    // Free the buffer.
    LocalFree( lpMsgBuf );
    ReleaseDC(hWnd, hDC);
    hDC = 0;
    DestroyWindow(hWnd);
    hWnd = 0;
    return false;
  }

  if(!SetPixelFormat(hDC, PixelFormat, &pfd))
  {
    LPVOID lpMsgBuf;
    if (!FormatMessage( 
        FORMAT_MESSAGE_ALLOCATE_BUFFER | 
        FORMAT_MESSAGE_FROM_SYSTEM | 
        FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL,
        GetLastError(),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), // Default language
        (LPTSTR) &lpMsgBuf,
        0,
        NULL ))
    {
      // Handle the error.
      ReleaseDC(hWnd, hDC);
      hDC = 0;
      DestroyWindow(hWnd);
      hWnd = 0;
      return false;
    }

    // Process any inserts in lpMsgBuf.
    // ...

    // Display the string.
    MessageBox( NULL, (LPCTSTR)lpMsgBuf, "Error", MB_OK | MB_ICONINFORMATION );

    // Free the buffer.
    LocalFree( lpMsgBuf );  

    ReleaseDC(hWnd, hDC);
    hDC = 0;
    DestroyWindow(hWnd);
    hWnd = 0;
    return false;
  }

  hRC = wglCreateContext(hDC);

  if(!hRC)
  {
    LPVOID lpMsgBuf;
    if (!FormatMessage( 
        FORMAT_MESSAGE_ALLOCATE_BUFFER | 
        FORMAT_MESSAGE_FROM_SYSTEM | 
        FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL,
        GetLastError(),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), // Default language
        (LPTSTR) &lpMsgBuf,
        0,
        NULL ))
    {
      // Handle the error.
      ReleaseDC(hWnd, hDC);
      hDC = 0;
      DestroyWindow(hWnd);
      hWnd = 0;
      return false;
    }

    // Display the string.
    MessageBox( NULL, (LPCTSTR)lpMsgBuf, "Error", MB_OK | MB_ICONINFORMATION );

    // Free the buffer.
    LocalFree( lpMsgBuf );  
    ReleaseDC(hWnd, hDC);
    hDC = 0;
    DestroyWindow(hWnd);
    hWnd = 0;
    return false;
  }

  if(!wglMakeCurrent(hDC, hRC))
  {
    LPVOID lpMsgBuf;
    if (!FormatMessage( 
        FORMAT_MESSAGE_ALLOCATE_BUFFER | 
        FORMAT_MESSAGE_FROM_SYSTEM | 
        FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL,
        GetLastError(),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), // Default language
        (LPTSTR) &lpMsgBuf,
        0,
        NULL ))
    {
      // Handle the error.
      wglDeleteContext(hRC);
      hRC = 0;
      ReleaseDC(hWnd, hDC);
      hDC = 0;
      DestroyWindow(hWnd);
      hWnd = 0;
      return false;
    }

    // Process any inserts in lpMsgBuf.
    // ...

    // Display the string.
    MessageBox( NULL, (LPCTSTR)lpMsgBuf, "Error", MB_OK | MB_ICONINFORMATION );

    // Free the buffer.
    LocalFree( lpMsgBuf );  

    wglDeleteContext(hRC);
    hRC = 0;
    ReleaseDC(hWnd, hDC);
    hDC = 0;
    DestroyWindow(hWnd);
    hWnd = 0;
    return false;
  }

  DescribePixelFormat(hDC,GetPixelFormat(hDC),sizeof(PIXELFORMATDESCRIPTOR),&pfd);
  //const bool bAccelerated = pfd.dwFlags & PFD_GENERIC_ACCELERATED;
  //const bool bGeneric = pfd.dwFlags & PFD_GENERIC_FORMAT;

  ShowWindow(hWnd, SW_NORMAL);
  bVisible = true;
  OnResize(clientWidth, clientHeight);

  return true;
}

void GLWindow::CleanUp()
{
  if(hWnd)
  {
    delete inputManager;
    inputManager = NULL;

    if(bUseSeparateThread) gfx_lock.lock();
    if(hDC)
    {
      wglMakeCurrent(hDC, 0);
      if(hRC)
      {
        wglDeleteContext(hRC);
        hRC = 0;
      }
      ReleaseDC(hWnd, hDC);
      hDC = 0;
    }
    DestroyWindow(hWnd);
    hWnd = 0;
    if(bUseSeparateThread) gfx_lock.unlock();
  }

  if(bFullScreen)
  {
    ChangeDisplaySettings(NULL,0);
    while (ShowCursor(TRUE) < 0) ;
  }

  UnregisterClass("NuanceGLWindow", hInstance);
}

LRESULT CALLBACK GLWindow::GLWindowProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
  GLWindow *window =
#ifndef _WIN64
    (GLWindow *)GetWindowLong(hWnd, GWL_USERDATA);
#else
    (GLWindow *)GetWindowLongPtr(hWnd, GWLP_USERDATA);
#endif

  RECT windowRect;
  PAINTSTRUCT ps;

  switch(uMsg)
  {
    case WM_ACTIVATE:
      if (window->inputManager) window->inputManager->Activate();
      break;

    case WM_SYSCOMMAND:
      {
        switch(wParam)
        {
          case SC_SCREENSAVE:
          case SC_MONITORPOWER:
            return 0;
        }
        break;
      }
    case WM_CREATE:
      {
        const CREATESTRUCT *creation = (CREATESTRUCT *)(lParam);
        window = (GLWindow *)(creation->lpCreateParams);
        SetWindowLongPtr(hWnd, GWLP_USERDATA, (LONG_PTR)(window));
      }
      return 0;

    case WM_CLOSE:
      bQuit = true;
      return 0;

    case WM_DROPFILES:
      {
        HDROP hDrop = (HDROP)wParam;
        char path[MAX_PATH] = {};
        if (DragQueryFileA(hDrop, 0, path, MAX_PATH))
          Load(path);
        DragFinish(hDrop);
      }
      return 0;

    case WM_DESTROY:
      return 0;

    case WM_MOVE:
      if(!window->bFullScreen)
      {
        GetWindowRect(window->hWnd,&windowRect);
        window->x = windowRect.left;
        window->y = windowRect.top;
        window->UpdateRestoreValues();
      }
      break;

    case WM_SIZING:
      if(window && window->bLockAspect && !window->bFullScreen)
      {
        // Keep the client area 4:3: the dragged edge decides the size, the other
        // dimension follows (height follows width when a corner is dragged)
        RECT* const r = (RECT*)lParam;
        RECT frame = {0, 0, 0, 0};
        AdjustWindowRectEx(&frame, window->windowStyle, 0, window->windowExtendedStyle);
        const int frameW = frame.right - frame.left;
        const int frameH = frame.bottom - frame.top;
        int cw = (r->right - r->left) - frameW;
        int ch = (r->bottom - r->top) - frameH;
        if(wParam == WMSZ_TOP || wParam == WMSZ_BOTTOM)
          cw = (ch * 4 + 1) / 3;
        else
          ch = (cw * 3 + 2) / 4;

        if(wParam == WMSZ_LEFT || wParam == WMSZ_TOPLEFT || wParam == WMSZ_BOTTOMLEFT)
          r->left = r->right - (cw + frameW);
        else
          r->right = r->left + (cw + frameW);
        if(wParam == WMSZ_TOP || wParam == WMSZ_TOPLEFT || wParam == WMSZ_TOPRIGHT)
          r->top = r->bottom - (ch + frameH);
        else
          r->bottom = r->top + (ch + frameH);
        return TRUE;
      }
      break;

    case WM_GETMINMAXINFO:
      // Sent before WM_CREATE, so window can still be null here
      if(window && window->bLockAspect)
      {
        // Maximize to the largest 4:3 client area that fits the monitor's work area, centred.
        // The positions are relative to the monitor's top left corner.
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        if(GetMonitorInfo(MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST), &mi))
        {
          MINMAXINFO* const mmi = (MINMAXINFO*)lParam;
          RECT frame = {0, 0, 0, 0};
          AdjustWindowRectEx(&frame, window->windowStyle, 0, window->windowExtendedStyle);
          const int frameW = frame.right - frame.left;
          const int frameH = frame.bottom - frame.top;
          const int workW = mi.rcWork.right - mi.rcWork.left;
          const int workH = mi.rcWork.bottom - mi.rcWork.top;
          int cw = workW - frameW;
          int ch = workH - frameH;
          if(cw > 0 && ch > 0)
          {
            if(cw * 3 > ch * 4)
              cw = (ch * 4 + 1) / 3;
            else
              ch = (cw * 3 + 2) / 4;
            mmi->ptMaxSize.x = cw + frameW;
            mmi->ptMaxSize.y = ch + frameH;
            mmi->ptMaxPosition.x = (mi.rcWork.left - mi.rcMonitor.left) + (workW - mmi->ptMaxSize.x) / 2;
            mmi->ptMaxPosition.y = (mi.rcWork.top - mi.rcMonitor.top) + (workH - mmi->ptMaxSize.y) / 2;
          }
        }
        return 0;
      }
      break;

    case WM_SIZE:
      videoTexInfo.bUpdateDisplayList = true;   // as we need to update the display list (videoTexInfo.windowTexCoords) due to changed resolution
      videoTexInfo.bUpdateTextureStates = true; // as we need to update the uniform that holds the resolution

      switch(wParam)
      {
        case SIZE_MINIMIZED:
          window->bVisible = false;
          return 0;

        case SIZE_MAXIMIZED:
        case SIZE_RESTORED:
          window->bVisible = true;
          window->OnResize(LOWORD(lParam), HIWORD(lParam));
          if(window->resizeHandler)
          {
            window->resizeHandler(LOWORD(lParam),HIWORD(lParam));
          }
          return 0;
      }
      break;

    case WM_KEYDOWN:
      RemoteKey((int)wParam, true);
      if (window->inputManager) window->inputManager->keyDown(window->applyControllerState, (int16)wParam);

      if((int)wParam == VK_F1 || ((int)wParam == VK_ESCAPE && window->bFullScreen))
      {
        window->ToggleFullscreen();
      }
      break;

    case WM_KEYUP:
      RemoteKey((int)wParam, false);
      if (window->inputManager) window->inputManager->keyUp(window->applyControllerState, (int16)wParam);
      break;

    case WM_INPUT:
      {
        RAWINPUT raw;
        UINT size = sizeof(raw);
        if ((GetRawInputData((HRAWINPUT)lParam, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) != (UINT)-1) &&
            (raw.header.dwType == RIM_TYPEMOUSE) && !(raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE))
          SpinnerAddCounts(raw.data.mouse.lLastX);
      }
      break;

    case WM_SETCURSOR:
      if (nuonEnv.bSpinner && (LOWORD(lParam) == HTCLIENT))
      {
        SetCursor(NULL); // the mouse is the spinner, so hide the pointer over the picture
        return TRUE;
      }
      break;

    case WM_PAINT:
      BeginPaint(hWnd,&ps);
      if(window->paintHandler)
      {
        window->paintHandler(wParam,lParam);
      }
      else
      {
        if(bUseSeparateThread) gfx_lock.lock();
        glClear(GL_COLOR_BUFFER_BIT);
        //glFlush();
        SwapBuffers(window->hDC);
        if(bUseSeparateThread) gfx_lock.unlock();
      }
      EndPaint(hWnd,&ps);
      break;

    case WM_ERASEBKGND:
      return 0;

    case WM_TOGGLEFULLSCREEN:
      window->bFullScreen = !window->bFullScreen;
      if(window->bFullScreen)
      {
        window->restoreX = window->x;
        window->restoreY = window->y;
        window->restoreWidth = window->clientWidth;
        window->restoreHeight = window->clientHeight;

        ShowWindow(window->hWnd,SW_HIDE);
        SetWindowLongPtr(window->hWnd, GWL_STYLE, window->fullScreenWindowStyle);
        SetWindowLongPtr(window->hWnd, GWL_EXSTYLE, window->fullScreenWindowExtendedStyle);
        //if(!window->ChangeScreenResolution(window->fullScreenWidth, window->fullScreenHeight))
        //  MessageBox(HWND_DESKTOP, "Mode Switch Failed.\nRunning In Windowed Mode.", "Error", MB_OK | MB_ICONEXCLAMATION);
        // Changing the extended style alone doesn't make the window topmost
        SetWindowPos(window->hWnd, HWND_TOPMOST, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), SWP_SHOWWINDOW); //!! aspect ratio of widescreens wrong for Nuon!
        SetCursorPos(GetSystemMetrics(SM_CXSCREEN)/2, GetSystemMetrics(SM_CYSCREEN));

        while (ShowCursor(FALSE) >= 0) ;

        window->clientWidth = GetSystemMetrics(SM_CXSCREEN);
        window->clientHeight = GetSystemMetrics(SM_CYSCREEN);
        window->width = GetSystemMetrics(SM_CXSCREEN);
        window->height = GetSystemMetrics(SM_CYSCREEN);
        window->x = 0;
        window->y = 0;
      }
      else
      {
        //Switch back to the desktop resolution
        window->x = window->restoreX;
        window->y = window->restoreY;
        window->clientWidth = window->restoreWidth;
        window->clientHeight = window->restoreHeight;

        windowRect.left = 0;
        windowRect.top = 0;
        windowRect.right = window->restoreWidth;
        windowRect.bottom = window->restoreHeight;
        AdjustWindowRectEx(&windowRect, window->windowStyle, 0, window->windowExtendedStyle);
        window->width = windowRect.right - windowRect.left;
        window->height = windowRect.bottom - windowRect.top;

        ShowWindow(window->hWnd,SW_HIDE);
        SetWindowLongPtr(window->hWnd, GWL_STYLE, window->windowStyle);
        SetWindowLongPtr(window->hWnd, GWL_EXSTYLE, window->windowExtendedStyle);
        //window->ChangeScreenResolution(0,0);
        // Fullscreen made the window topmost; changing the extended style alone doesn't undo that
        SetWindowPos(window->hWnd, window->bAlwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST,window->x,window->y,window->width,window->height, SWP_SHOWWINDOW);
        SetCursorPos(window->x + window->width/2, window->y + window->height/2);

        while (ShowCursor(TRUE) < 0) ;
      }
      break;
  }

  return DefWindowProc(hWnd, uMsg, wParam, lParam);
}

bool GLWindow::RegisterWindowClass()
{
  WNDCLASSEX windowClass = {};
  windowClass.cbSize = sizeof (WNDCLASSEX);
  windowClass.style	= CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
  windowClass.lpfnWndProc = (WNDPROC)(GLWindowProc);
  windowClass.hInstance	= hInstance;
  windowClass.hbrBackground	= (HBRUSH)NULL;
  windowClass.hCursor = LoadCursor(NULL, IDC_ARROW);
  windowClass.lpszClassName	= "NuanceGLWindow";

  if(!RegisterClassEx(&windowClass))
  {
    // NOTE: Failure, Should Never Happen
    MessageBox(HWND_DESKTOP, "RegisterClassEx Failed!", "Error", MB_OK | MB_ICONEXCLAMATION);
    return false;
  }

  return true;
}

bool GLWindow::Create()
{
  if(!bUseSeparateThread)
  {
    GLWindowMain(this);
    return true;
  }
  
  threadHandle = _beginthreadex(NULL,0,GLWindow::GLWindowMain,this,0,&threadID);
 
  if(!threadHandle)
  {
    LPVOID lpMsgBuf;
    if (!FormatMessage( 
        FORMAT_MESSAGE_ALLOCATE_BUFFER | 
        FORMAT_MESSAGE_FROM_SYSTEM | 
        FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL,
        GetLastError(),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), // Default language
        (LPTSTR) &lpMsgBuf,
        0,
        NULL ))
    {
      // Handle the error.
      return false;
    }

    // Process any inserts in lpMsgBuf.
    // ...

    // Display the string.
    MessageBox( NULL, (LPCTSTR)lpMsgBuf, "Error", MB_OK | MB_ICONINFORMATION );

    // Free the buffer.
    LocalFree( lpMsgBuf );  
  }

  return threadHandle;
}

void GLWindow::MessagePump()
{
  if (inputManager) inputManager->UpdateState(applyControllerState, NULL, NULL);
  SpinnerUpdate();

  if(!bUseSeparateThread)
  {
    MSG msg;
    while(PeekMessage(&msg, hWnd, 0, 0, PM_REMOVE))
      DispatchMessage(&msg);
  }
}

unsigned WINAPI GLWindow::GLWindowMain(void *param)
{
  GLWindow * const glWindow = (GLWindow *)param;

  if(!glWindow->RegisterWindowClass())
    return 0;

  if(glWindow->CreateWindowGL())
  {
    glWindow->OnResize(glWindow->clientWidth,glWindow->clientHeight);
    
    if(bUseSeparateThread) gfx_lock.lock();
    const GLenum err = glewInit();
    if (err != GLEW_OK)
      MessageBox(NULL, (char*)glewGetErrorString(err), "Error", MB_ICONWARNING);
    if(bUseSeparateThread) gfx_lock.unlock();

    // Failure not currently fatal.
    glWindow->inputManager = InputManager::Create();
    if (!glWindow->inputManager->Init(glWindow->hWnd))
    {
        delete glWindow->inputManager;
        glWindow->inputManager = NULL;
    }

    if(bUseSeparateThread)
    {
      // Success Creating Window.  Check For Window Messages
      MSG msg;
      BOOL bRet;
      while((bRet = GetMessage(&msg, glWindow->hWnd, 0, 0)) != 0)
      {
        if(bRet == -1 || msg.message == WM_QUIT)
          break;

        DispatchMessage(&msg);
      }

      glWindow->CleanUp();
    }
  }
  else
    return 0;

  return 1;
}
