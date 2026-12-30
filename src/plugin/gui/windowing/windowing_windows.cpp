// Copyright 2012-2022 David Robillard <d@drobilla.net>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).

#include "windowing_internal.hpp"

using namespace windowing;




#include <windows.h>

#include <stdbool.h>
#include <stdint.h>

typedef PIXELFORMATDESCRIPTOR PuglWinPFD;

struct windowing::WorldInternals {
  double timerFrequency;
};

struct windowing::ViewInternals {
  PuglWinPFD              pfd;
  int                     pfId;
  HWND                    hwnd;
  HCURSOR                 cursor;
  HDC                     hdc;
  PAINTSTRUCT             paint;
  Blob                clipboard;
  Surface*            surface;
  double                  scaleFactor;
  bool                    mapped;
  bool                    mouseTracked;
  bool                    minimized;
  bool                    maximized;
  HWND                    lastFocus;
  HHOOK                   keyboardHook;
  bool                    wantsAllKeyboardEvents;
  KeyboardEventFilter keyboardEventFilter;
};

PuglWinPFD
puglWinGetPixelFormatDescriptor(const Hints hints);

[[nodiscard]] Status
puglWinCreateWindow(View* view, const char* title, HWND* hwnd, HDC* hdc);

[[nodiscard]] Status
puglWinConfigure(View* view);

[[nodiscard]] Status
puglWinEnter(View* view, const ExposeEvent* expose);

[[nodiscard]] Status
puglWinLeave(View* view, const ExposeEvent* expose);


// ===== from pugl win.c =====

// Copyright 2012-2023 David Robillard <d@drobilla.net>
// SPDX-License-Identifier: ISC




#include <windows.h>
#include <windowsx.h>

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#ifndef WM_MOUSEWHEEL
#  define WM_MOUSEWHEEL 0x020A
#endif
#ifndef WM_MOUSEHWHEEL
#  define WM_MOUSEHWHEEL 0x020E
#endif
#ifndef WHEEL_DELTA
#  define WHEEL_DELTA 120
#endif
#ifndef GWLP_USERDATA
#  define GWLP_USERDATA (-21)
#endif

#define PUGL_LOCAL_CLOSE_MSG (WM_USER + 50)
#define PUGL_LOCAL_MARK_MSG (WM_USER + 51)
#define PUGL_LOCAL_CLIENT_MSG (WM_USER + 52)
#define PUGL_USER_TIMER_MIN 9470

#define PUGL_WINDOW_MAGIC 0x5055474C // "PUGL" in ASCII
#define PUGL_WINDOW_MAGIC_OFFSET 0
#define PUGL_WINDOW_EXTRA_SIZE sizeof(LONG_PTR)

#ifdef __cplusplus
#  define PUGL_INIT_STRUCT \
    {                      \
    }
#else
#  define PUGL_INIT_STRUCT {0}
#endif

typedef BOOL(WINAPI* PFN_SetProcessDPIAware)(void);
typedef HRESULT(WINAPI* PFN_GetProcessDpiAwareness)(HANDLE, DWORD*);
typedef HRESULT(WINAPI* PFN_GetScaleFactorForMonitor)(HMONITOR, DWORD*);

LRESULT CALLBACK
wndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

static void
removeKeyboardHook(View* view);

#ifdef UNICODE

typedef wchar_t ArgStringChar;

static ArgStringChar*
puglArgStringNew(const char* const utf8)
{
  const int len = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
  if (len > 0) {
    wchar_t* result = (wchar_t*)calloc((size_t)len, sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, result, len);
    return result;
  }

  return NULL;
}

static void
puglArgStringFree(ArgStringChar* const utf8)
{
  free(utf8);
}

#else // !defined(UNICODE)

typedef const char ArgStringChar;

static ArgStringChar*
puglArgStringNew(const char* const utf8)
{
  return utf8;
}

static void
puglArgStringFree(ArgStringChar* const utf8)
{
  (void)utf8;
}

#endif

static char*
puglWideCharToUtf8(const wchar_t* const wstr, size_t* len)
{
  int n = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, NULL, 0, NULL, NULL);
  if (n > 0) {
    char* result = (char*)calloc((size_t)n, sizeof(char));
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, result, n, NULL, NULL);
    *len = (size_t)n - 1;
    return result;
  }

  return NULL;
}

static Status
puglWinStatus(const BOOL success)
{
  return success ? Status::Success : Status::UnknownError;
}

static bool
puglRegisterWindowClass(const char* name)
{
  ArgStringChar* const nameArg = puglArgStringNew(name);

  HMODULE module = NULL;
  if (!GetModuleHandleEx(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         (LPCTSTR)puglRegisterWindowClass,
                         &module)) {
    module = GetModuleHandle(NULL);
  }

  WNDCLASSEX wc = PUGL_INIT_STRUCT;
  if (GetClassInfoEx(module, nameArg, &wc)) {
    return true; // Already registered
  }

  wc.cbSize        = sizeof(wc);
  wc.style         = CS_OWNDC;
  wc.lpfnWndProc   = wndProc;
  wc.cbWndExtra    = PUGL_WINDOW_EXTRA_SIZE;
  wc.hInstance     = module;
  wc.hIcon         = LoadIcon(NULL, IDI_APPLICATION);
  wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
  wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
  wc.lpszClassName = nameArg;

  const bool success = !!RegisterClassEx(&wc);
  puglArgStringFree(nameArg);
  return success;
}

static unsigned
puglWinGetWindowFlags(const View* const view)
{
  const unsigned commonFlags = WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
  if (view->parent) {
    return commonFlags | WS_CHILD;
  }

  const unsigned typeFlags = WS_POPUPWINDOW | WS_CAPTION | WS_MINIMIZEBOX;

  const bool     resizable = !!view->hints[ToInt(ViewHint::Resizable)];
  const unsigned sizeFlags = resizable ? (WS_SIZEBOX | WS_MAXIMIZEBOX) : 0U;

  return commonFlags | typeFlags | sizeFlags;
}

static unsigned
puglWinGetWindowExFlags(const View* const view)
{
  return WS_EX_NOINHERITLAYOUT | (view->parent ? 0U : WS_EX_APPWINDOW);
}

static HWND
puglWinGetWindow(const View* const view)
{
  return view->impl->hwnd ? view->impl->hwnd
         : view->parent   ? (HWND)view->parent
                          : NULL;
}

static HMONITOR
puglWinGetMonitor(const View* const view)
{
  const HWND hwnd = puglWinGetWindow(view);
  if (hwnd) {
    return MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
  }

  const POINT point = {(long)view->last_configure.x,
                       (long)view->last_configure.y};
  return MonitorFromPoint(point, MONITOR_DEFAULTTOPRIMARY);
}

static double
puglWinGetViewScaleFactor(const View* const view)
{
  const HMODULE shcore =
    LoadLibraryEx(TEXT("Shcore.dll"), NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!shcore) {
    return 1.0;
  }

  const PFN_GetProcessDpiAwareness GetProcessDpiAwareness =
    (PFN_GetProcessDpiAwareness)GetProcAddress(shcore,
                                               "GetProcessDpiAwareness");

  const PFN_GetScaleFactorForMonitor GetScaleFactorForMonitor =
    (PFN_GetScaleFactorForMonitor)GetProcAddress(shcore,
                                                 "GetScaleFactorForMonitor");

  DWORD dpiAware    = 0;
  DWORD scaleFactor = 100;
  if (GetProcessDpiAwareness && GetScaleFactorForMonitor &&
      !GetProcessDpiAwareness(NULL, &dpiAware) && dpiAware) {
    GetScaleFactorForMonitor(puglWinGetMonitor(view), &scaleFactor);
  }

  FreeLibrary(shcore);
  return (double)scaleFactor / 100.0;
}

WorldInternals*
windowing::InitWorldInternals(WorldType type, WorldFlags)
{
  WorldInternals* impl =
    (WorldInternals*)calloc(1, sizeof(WorldInternals));
  if (!impl) {
    return NULL;
  }

  if (type == WorldType::Program) {
    HMODULE user32 =
      LoadLibraryEx(TEXT("user32.dll"), NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (user32) {
      PFN_SetProcessDPIAware SetProcessDPIAware =
        (PFN_SetProcessDPIAware)GetProcAddress(user32, "SetProcessDPIAware");
      if (SetProcessDPIAware) {
        SetProcessDPIAware();
      }

      FreeLibrary(user32);
    }
  }

  LARGE_INTEGER frequency;
  QueryPerformanceFrequency(&frequency);
  impl->timerFrequency = (double)frequency.QuadPart;

  return impl;
}

void*
windowing::GetNativeWorld(World*)
{
  return GetModuleHandle(NULL);
}

ViewInternals*
windowing::InitViewInternals(World*)
{
  return (ViewInternals*)calloc(1, sizeof(ViewInternals));
}

Status
windowing::Realize(View* view)
{
  ViewInternals* impl = view->impl;
  Status     st   = Status::Success;

  // Ensure that we're unrealized
  if (impl->hwnd) {
    return Status::Failure;
  }

  // Check that the basic required configuration has been done
  if ((st = PreRealize(view)) != Status::Success) {
    return st;
  }

  // Register window class if necessary
  if (!puglRegisterWindowClass(view->world->strings[ToInt(StringHint::ClassName)])) {
    return Status::RegistrationFailed;
  }

  // Configure and create window
  if ((st = view->backend->configure(view)) != Status::Success ||
      (st = view->backend->create(view)) != Status::Success) {
    return st;
  }

  // Set basic window hints and attributes

  SetViewString(view, StringHint::WindowTitle, view->strings[ToInt(StringHint::WindowTitle)]);

  impl->scaleFactor = puglWinGetViewScaleFactor(view);
  impl->cursor      = LoadCursor(NULL, IDC_ARROW);

  SetWindowLongPtr(impl->hwnd, GWLP_USERDATA, (LONG_PTR)view);
  SetWindowLongPtr(impl->hwnd, PUGL_WINDOW_MAGIC_OFFSET, PUGL_WINDOW_MAGIC);

  return DispatchSimpleEvent(view, EventType::Realize);
}

Status
windowing::Unrealize(View* const view)
{
  ViewInternals* const impl = view->impl;
  if (!impl || !impl->hwnd) {
    return Status::Failure;
  }

  DispatchSimpleEvent(view, EventType::Unrealize);

  if (view->backend) {
    view->backend->destroy(view);
  }

  removeKeyboardHook(view);
  if (view->impl->lastFocus) {
    SetFocus(view->impl->lastFocus);
  }

  memset(&view->last_configure, 0, sizeof(ConfigureEvent));
  ReleaseDC(impl->hwnd, impl->hdc);
  impl->hdc = NULL;

  const Status st = puglWinStatus(DestroyWindow(impl->hwnd));
  impl->hwnd          = NULL;
  return st;
}

Status
windowing::Show(View* view, const ShowCommand command)
{
  ViewInternals* impl = view->impl;
  Status     st   = Status::Success;
  if (!impl->hwnd) {
    if ((st = Realize(view)) != Status::Success) {
      return st;
    }
  }

  switch (command) {
  case ShowCommand::Passive:
    ShowWindow(impl->hwnd, SW_SHOWNOACTIVATE);
    break;
  case ShowCommand::Raise:
    ShowWindow(impl->hwnd, SW_SHOWNORMAL);
    SetActiveWindow(impl->hwnd);
    break;
  }

  return st;
}

Status
windowing::Hide(View* view)
{
  ShowWindow(view->impl->hwnd, SW_HIDE);
  return Status::Success;
}

void
windowing::FreeViewInternals(View* view)
{
  if (view) {
    if (view->backend) {
      view->backend->destroy(view);
    }

    ReleaseDC(view->impl->hwnd, view->impl->hdc);
    DestroyWindow(view->impl->hwnd);
    free(view->impl);
  }
}

void
windowing::FreeWorldInternals(World* world)
{
  const char* const    className    = world->strings[ToInt(StringHint::ClassName)];
  ArgStringChar* const classNameArg = puglArgStringNew(className);

  UnregisterClass(classNameArg, NULL);
  puglArgStringFree(classNameArg);
  free(world->impl);
}

static Key
keyInRange(const WPARAM  winSym,
           const WPARAM  winMin,
           const WPARAM  winMax,
           const Key puglMin)
{
  return (winSym >= winMin && winSym <= winMax)
           ? (Key)((WPARAM)puglMin + (winSym - winMin))
           : k_key_none;
}

static Key
keySymToSpecial(const WPARAM sym, const bool ext)
{
  Key key = k_key_none;
  if ((key = keyInRange(sym, VK_F1, VK_F12, k_key_f1)) ||
      (key = keyInRange(sym,
                        VK_PRIOR,
                        VK_DOWN,
                        ext ? k_key_page_up : k_key_pad_page_up)) ||
      (key = keyInRange(sym, VK_NUMPAD0, VK_NUMPAD9, k_key_pad_0)) ||
      (key = keyInRange(sym, VK_MULTIPLY, VK_DIVIDE, k_key_pad_multiply)) ||
      (key = keyInRange(sym, VK_LSHIFT, VK_RMENU, k_key_shift_l))) {
    return key;
  }

  // clang-format off
  switch (sym) {
  case VK_BACK:     return k_key_backspace;
  case VK_CLEAR:    return k_key_pad_clear;
  case VK_LWIN:     return k_key_super_l;
  case VK_RWIN:     return k_key_super_r;
  case VK_CAPITAL:  return k_key_caps_lock;
  case VK_SCROLL:   return k_key_scroll_lock;
  case VK_NUMLOCK:  return k_key_num_lock;
  case VK_SNAPSHOT: return k_key_print_screen;
  case VK_PAUSE:    return k_key_pause;
  }
  // clang-format on

  if (ext) {
    // clang-format off
    switch (sym) {
    case VK_RETURN:  return k_key_pad_enter;
    case VK_INSERT:  return k_key_insert;
    case VK_DELETE:  return k_key_delete;
    case VK_SHIFT:   return k_key_shift_r;
    case VK_CONTROL: return k_key_ctrl_r;
    case VK_MENU:    return k_key_alt_r;
    }
    // clang-format on
  } else {
    // clang-format off
    switch (sym) {
    case VK_INSERT:  return k_key_pad_insert;
    case VK_DELETE:  return k_key_pad_delete;
    case VK_SHIFT:   return k_key_shift_l;
    case VK_CONTROL: return k_key_ctrl_l;
    case VK_MENU:    return k_key_alt_l;
    }
    // clang-format on
  }

  return k_key_none;
}

static bool
is_toggled(int vkey)
{
  return (unsigned)GetKeyState(vkey) & 1U;
}

static uint32_t
getModifiers(void)
{
  return ((uint32_t)(((GetKeyState(VK_SHIFT) < 0) ? k_mod_shift : 0) |
                     ((GetKeyState(VK_CONTROL) < 0) ? k_mod_ctrl : 0) |
                     ((GetKeyState(VK_MENU) < 0) ? k_mod_alt : 0) |
                     ((GetKeyState(VK_LWIN) < 0) ? k_mod_super : 0) |
                     ((GetKeyState(VK_RWIN) < 0) ? k_mod_super : 0) |
                     (is_toggled(VK_NUMLOCK) ? k_mod_num_lock : 0) |
                     (is_toggled(VK_SCROLL) ? k_mod_scroll_lock : 0) |
                     (is_toggled(VK_CAPITAL) ? k_mod_caps_lock : 0)));
}

static void
initMouseEvent(Event* event,
               View*  view,
               int        button,
               bool       press,
               LPARAM     lParam)
{
  POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
  ClientToScreen(view->impl->hwnd, &pt);

  if (press) {
    SetCapture(view->impl->hwnd);
  } else {
    ReleaseCapture();
  }

  event->button.time   = GetMessageTime() / 1e3;
  event->button.type   = press ? EventType::ButtonPress : EventType::ButtonRelease;
  event->button.x      = GET_X_LPARAM(lParam);
  event->button.y      = GET_Y_LPARAM(lParam);
  event->button.x_root  = pt.x;
  event->button.y_root  = pt.y;
  event->button.state  = getModifiers();
  event->button.button = (uint32_t)button;
}

static void
initScrollEvent(Event* event, View* view, LPARAM lParam)
{
  POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
  ScreenToClient(view->impl->hwnd, &pt);

  event->scroll.time  = GetMessageTime() / 1e3;
  event->scroll.type  = EventType::Scroll;
  event->scroll.x     = pt.x;
  event->scroll.y     = pt.y;
  event->scroll.x_root = GET_X_LPARAM(lParam);
  event->scroll.y_root = GET_Y_LPARAM(lParam);
  event->scroll.state = getModifiers();
  event->scroll.dx    = 0;
  event->scroll.dy    = 0;
}

/// Return the code point for buf, or the replacement character on error
static uint32_t
puglDecodeUTF16(const wchar_t* buf, const int len)
{
  const uint32_t c0 = buf[0];
  const uint32_t c1 = buf[0];
  if (c0 >= 0xD800U && c0 < 0xDC00U) {
    if (len < 2) {
      return 0xFFFD; // Surrogate, but length is only 1
    }

    if (c1 >= 0xDC00U && c1 <= 0xDFFFU) {
      return ((c0 & 0x03FFU) << 10U) + (c1 & 0x03FFU) + 0x10000U;
    }

    return 0xFFFD; // Unpaired surrogates
  }

  return c0;
}

static void
initKeyEvent(KeyEvent* event,
             View*     view,
             bool          press,
             WPARAM        wParam,
             LPARAM        lParam)
{
  POINT rpos = {0, 0};
  GetCursorPos(&rpos);

  POINT cpos = {rpos.x, rpos.y};
  ScreenToClient(view->impl->hwnd, &rpos);

  const unsigned scode = (uint32_t)((lParam & 0xFF0000) >> 16);
  const unsigned vkey =
    ((wParam == VK_SHIFT) ? MapVirtualKey(scode, MAPVK_VSC_TO_VK_EX)
                          : (unsigned)wParam);

  const unsigned vcode = MapVirtualKey(vkey, MAPVK_VK_TO_VSC);
  const unsigned kchar = MapVirtualKey(vkey, MAPVK_VK_TO_CHAR);
  const bool     dead  = kchar >> (sizeof(UINT) * 8U - 1U) & 1U;
  const bool     ext   = lParam & 0x01000000;

  event->type    = press ? EventType::KeyPress : EventType::KeyRelease;
  event->time    = GetMessageTime() / 1e3;
  event->state   = getModifiers();
  event->x_root   = rpos.x;
  event->y_root   = rpos.y;
  event->x       = cpos.x;
  event->y       = cpos.y;
  event->keycode = (uint32_t)((lParam & 0xFF0000) >> 16);
  event->key     = 0;

  const Key special = keySymToSpecial(vkey, ext);
  if (special) {
    event->key   = (uint32_t)special;
    event->state = FilterMods(event->state, special);
  } else if (!dead) {
    // Translate unshifted key
    BYTE    keyboardState[256] = PUGL_INIT_STRUCT;
    wchar_t buf[5]             = PUGL_INIT_STRUCT;

    event->key = puglDecodeUTF16(
      buf, ToUnicode(vkey, vcode, keyboardState, buf, 4, 1 << 2));
  }
}

static void
initCharEvent(Event* event, View* view, WPARAM wParam, LPARAM lParam)
{
  const wchar_t utf16[2] = {(wchar_t)(wParam & 0xFFFFU),
                            (wchar_t)((wParam >> 16U) & 0xFFFFU)};

  initKeyEvent(&event->key, view, true, wParam, lParam);
  event->type           = EventType::Text;
  event->text.character = puglDecodeUTF16(utf16, 2);

  if (!WideCharToMultiByte(
        CP_UTF8, 0, utf16, 2, event->text.string, 8, NULL, NULL)) {
    memset(event->text.string, 0, 8);
  }
}

static RECT
handleConfigure(View* view, Event* event)
{
  RECT rect;
  GetClientRect(view->impl->hwnd, &rect);
  MapWindowPoints(view->impl->hwnd,
                  view->parent ? (HWND)view->parent : HWND_DESKTOP,
                  (LPPOINT)&rect,
                  2);

  const LONG width  = rect.right - rect.left;
  const LONG height = rect.bottom - rect.top;

  event->configure.type   = EventType::Configure;
  event->configure.x      = (s16)rect.left;
  event->configure.y      = (s16)rect.top;
  event->configure.width  = (u16)width;
  event->configure.height = (u16)height;

  event->configure.style =
    ((view->impl->mapped ? (unsigned)k_view_style_mapped : 0U) |
     (view->resizing ? (unsigned)k_view_style_resizing : 0U) |
     (view->impl->minimized ? (unsigned)k_view_style_hidden : 0U) |
     (view->impl->maximized
        ? (unsigned)(k_view_style_tall | k_view_style_wide)
        : 0U));

  return rect;
}

static void
handleCrossing(View* view, const EventType type, POINT pos)
{
  POINT root_pos = pos;
  ClientToScreen(view->impl->hwnd, &root_pos);

  const CrossingEvent ev = {
    type,
    0U,
    GetMessageTime() / 1e3,
    (double)pos.x,
    (double)pos.y,
    (double)root_pos.x,
    (double)root_pos.y,
    getModifiers(),
    CrossingMode::Normal,
  };

  Event crossingEvent = {{type, 0U}};
  crossingEvent.crossing  = ev;
  DispatchEvent(view, &crossingEvent);
}

static LRESULT
handleMessage(View* view, UINT message, WPARAM wParam, LPARAM lParam)
{
  Event       event     = {{EventType::Nothing, 0U}};
  RECT            rect      = {0, 0, 0, 0};
  POINT           pt        = {0, 0};
  MINMAXINFO*     mmi       = NULL;
  void*           dummy_ptr = NULL;
  WINDOWPLACEMENT placement = {sizeof(WINDOWPLACEMENT), 0, 0, pt, pt, rect};

  if (InSendMessageEx(dummy_ptr)) {
    event.any.flags |= k_event_flag_is_send_event;
  }

  switch (message) {
  case WM_SETCURSOR:
    if (LOWORD(lParam) == HTCLIENT) {
      SetCursor(view->impl->cursor);
    } else {
      return DefWindowProc(view->impl->hwnd, message, wParam, lParam);
    }
    break;
  case WM_SHOWWINDOW:
    if (wParam) {
      RedrawWindow(view->impl->hwnd,
                   NULL,
                   NULL,
                   RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_INTERNALPAINT);
    }

    view->impl->mapped = wParam;
    handleConfigure(view, &event);
    break;
  case WM_DISPLAYCHANGE:
    view->impl->scaleFactor = puglWinGetViewScaleFactor(view);
    break;
  case WM_WINDOWPOSCHANGED:
    view->impl->minimized = false;
    view->impl->maximized = false;
    if (GetWindowPlacement(view->impl->hwnd, &placement)) {
      if (placement.showCmd == SW_SHOWMINIMIZED) {
        view->impl->minimized = true;
      } else if (placement.showCmd == SW_SHOWMAXIMIZED) {
        view->impl->maximized = true;
      }
    }
    handleConfigure(view, &event);
    break;
  case WM_SIZING:
    break;
  case WM_ENTERSIZEMOVE:
    view->resizing = true;
    DispatchSimpleEvent(view, EventType::LoopEnter);
    handleConfigure(view, &event);
    break;
  case WM_ENTERMENULOOP:
    DispatchSimpleEvent(view, EventType::LoopEnter);
    break;
  case WM_TIMER:
    if (wParam >= PUGL_USER_TIMER_MIN) {
      Event ev = {{EventType::Timer, 0U}};
      ev.timer.id  = wParam - PUGL_USER_TIMER_MIN;
      DispatchEvent(view, &ev);
    }
    break;
  case WM_EXITSIZEMOVE:
    view->resizing = false;
    DispatchSimpleEvent(view, EventType::LoopLeave);
    handleConfigure(view, &event);
    break;
  case WM_EXITMENULOOP:
    DispatchSimpleEvent(view, EventType::LoopLeave);
    break;
  case WM_GETMINMAXINFO:
    mmi                   = (MINMAXINFO*)lParam;
    mmi->ptMinTrackSize.x = view->size_hints[ToInt(SizeHint::Min)].width;
    mmi->ptMinTrackSize.y = view->size_hints[ToInt(SizeHint::Min)].height;
    if (IsValidArea(view->size_hints[ToInt(SizeHint::Max)])) {
      mmi->ptMaxTrackSize.x = view->size_hints[ToInt(SizeHint::Max)].width;
      mmi->ptMaxTrackSize.y = view->size_hints[ToInt(SizeHint::Max)].height;
    }
    break;
  case WM_PAINT:
    GetUpdateRect(view->impl->hwnd, &rect, false);
    event.expose.type   = EventType::Expose;
    event.expose.x      = (s16)rect.left;
    event.expose.y      = (s16)rect.top;
    event.expose.width  = (u16)(rect.right - rect.left);
    event.expose.height = (u16)(rect.bottom - rect.top);
    break;
  case WM_ERASEBKGND:
    return true;
  case WM_MOUSEMOVE:
    pt.x = GET_X_LPARAM(lParam);
    pt.y = GET_Y_LPARAM(lParam);

    if (!view->impl->mouseTracked) {
      TRACKMOUSEEVENT tme = PUGL_INIT_STRUCT;

      tme.cbSize    = sizeof(tme);
      tme.dwFlags   = TME_LEAVE;
      tme.hwndTrack = view->impl->hwnd;
      TrackMouseEvent(&tme);

      handleCrossing(view, EventType::PointerIn, pt);
      view->impl->mouseTracked = true;
    }

    ClientToScreen(view->impl->hwnd, &pt);
    event.motion.type  = EventType::Motion;
    event.motion.time  = GetMessageTime() / 1e3;
    event.motion.x     = GET_X_LPARAM(lParam);
    event.motion.y     = GET_Y_LPARAM(lParam);
    event.motion.x_root = pt.x;
    event.motion.y_root = pt.y;
    event.motion.state = getModifiers();
    break;
  case WM_MOUSELEAVE:
    GetCursorPos(&pt);
    ScreenToClient(view->impl->hwnd, &pt);
    handleCrossing(view, EventType::PointerOut, pt);
    view->impl->mouseTracked = false;
    break;
  case WM_LBUTTONDOWN:
    initMouseEvent(&event, view, 0, true, lParam);
    break;
  case WM_MBUTTONDOWN:
    initMouseEvent(&event, view, 2, true, lParam);
    break;
  case WM_RBUTTONDOWN:
    initMouseEvent(&event, view, 1, true, lParam);
    break;
  case WM_XBUTTONDOWN:
    if (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) {
      initMouseEvent(&event, view, 3, true, lParam);
    } else {
      initMouseEvent(&event, view, 4, true, lParam);
    }
    break;
  case WM_LBUTTONUP:
    initMouseEvent(&event, view, 0, false, lParam);
    break;
  case WM_MBUTTONUP:
    initMouseEvent(&event, view, 2, false, lParam);
    break;
  case WM_RBUTTONUP:
    initMouseEvent(&event, view, 1, false, lParam);
    break;
  case WM_XBUTTONUP:
    if (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) {
      initMouseEvent(&event, view, 3, false, lParam);
    } else {
      initMouseEvent(&event, view, 4, false, lParam);
    }
    break;
  case WM_MOUSEWHEEL:
    initScrollEvent(&event, view, lParam);
    event.scroll.dy = GET_WHEEL_DELTA_WPARAM(wParam) / (double)WHEEL_DELTA;
    event.scroll.direction =
      (event.scroll.dy > 0 ? ScrollDirection::Up : ScrollDirection::Down);
    break;
  case WM_MOUSEHWHEEL:
    initScrollEvent(&event, view, lParam);
    event.scroll.dx = GET_WHEEL_DELTA_WPARAM(wParam) / (double)WHEEL_DELTA;
    event.scroll.direction =
      (event.scroll.dx > 0 ? ScrollDirection::Right : ScrollDirection::Left);
    break;
  case WM_KEYDOWN:
    initKeyEvent(&event.key, view, true, wParam, lParam);
    break;
  case WM_KEYUP:
    initKeyEvent(&event.key, view, false, wParam, lParam);
    break;
  case WM_CHAR:
    initCharEvent(&event, view, wParam, lParam);
    break;
  case WM_SETFOCUS:
    event.type = EventType::FocusIn;
    break;
  case WM_KILLFOCUS:
    event.type = EventType::FocusOut;
    if (view->impl->keyboardHook) {
      removeKeyboardHook(view);
    }
    break;
  case WM_SYSKEYDOWN:
    initKeyEvent(&event.key, view, true, wParam, lParam);
    break;
  case WM_SYSKEYUP:
    initKeyEvent(&event.key, view, false, wParam, lParam);
    break;
  case WM_SYSCHAR:
    return TRUE;
  case PUGL_LOCAL_CLIENT_MSG:
    event.client.type  = EventType::Client;
    event.client.data1 = (uintptr_t)wParam;
    event.client.data2 = (uintptr_t)lParam;
    break;
  case WM_QUIT:
  case PUGL_LOCAL_CLOSE_MSG:
    event.any.type = EventType::Close;
    break;
  default:
    return DefWindowProc(view->impl->hwnd, message, wParam, lParam);
  }

  DispatchEvent(view, &event);

  return 0;
}

Status
windowing::StartTimer(View* view, uintptr_t id, double timeout)
{
  const UINT msec = (UINT)floor(timeout * 1000.0);

  SetTimer(view->impl->hwnd, PUGL_USER_TIMER_MIN + id, msec, NULL);
  return Status::Success;
}

Status
windowing::StopTimer(View* view, uintptr_t id)
{
  return puglWinStatus(KillTimer(view->impl->hwnd, PUGL_USER_TIMER_MIN + id));
}

Status
windowing::SendEvent(View* view, const Event* event)
{
  if (event->type == EventType::Close) {
    return puglWinStatus(PostMessage(view->impl->hwnd, WM_CLOSE, 0, 0));
  }

  if (event->type == EventType::Client) {
    return puglWinStatus(PostMessage(view->impl->hwnd,
                                     PUGL_LOCAL_CLIENT_MSG,
                                     (WPARAM)event->client.data1,
                                     (LPARAM)event->client.data2));
  }

  return Status::Unsupported;
}

static Status
puglDispatchViewEvents(View* view)
{
  /* Windows has no facility to process only currently queued messages, which
     causes the event loop to run forever in cases like mouse movement where
     the queue is constantly being filled with new messages.  To work around
     this, we post a message to ourselves before starting, record its time
     when it is received, then break the loop on the first message that was
     created afterwards. */

  long markTime = 0;
  MSG  msg;
  while (PeekMessage(&msg, view->impl->hwnd, 0, 0, PM_REMOVE)) {
    if (msg.message == PUGL_LOCAL_MARK_MSG) {
      markTime = GetMessageTime();
    } else {
      TranslateMessage(&msg);
      DispatchMessage(&msg);
      if (markTime != 0 && GetMessageTime() > markTime) {
        break;
      }
    }
  }

  return Status::Success;
}

static Status
puglDispatchWinEvents(World* world)
{
  for (size_t i = 0; i < world->num_views; ++i) {
    PostMessage(world->views[i]->impl->hwnd, PUGL_LOCAL_MARK_MSG, 0, 0);
  }

  for (size_t i = 0; i < world->num_views; ++i) {
    puglDispatchViewEvents(world->views[i]);
  }

  return Status::Success;
}

Status
windowing::Update(World* world, double timeout)
{
  static const double minWaitSeconds = 0.002;

  const double startTime = GetTime(world);
  Status   st        = Status::Success;

  if (timeout < 0.0) {
    WaitMessage();
    st = puglDispatchWinEvents(world);
  } else if (timeout < minWaitSeconds) {
    st = puglDispatchWinEvents(world);
  } else {
    const double endTime = startTime + timeout - minWaitSeconds;
    double       t       = startTime;
    while (st == Status::Success && t < endTime) {
      const DWORD timeoutMs = (DWORD)((endTime - t) * 1e3);
      MsgWaitForMultipleObjects(0, NULL, FALSE, timeoutMs, QS_ALLEVENTS);
      st = puglDispatchWinEvents(world);
      t  = GetTime(world);
    }
  }

  for (size_t i = 0; i < world->num_views; ++i) {
    if (GetVisible(world->views[i])) {
      DispatchSimpleEvent(world->views[i], EventType::Update);
    }

    UpdateWindow(world->views[i]->impl->hwnd);
  }

  return st;
}

LRESULT CALLBACK
wndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
  View* view = (View*)GetWindowLongPtr(hwnd, GWLP_USERDATA);

  switch (message) {
  case WM_CREATE:
    PostMessage(hwnd, WM_SHOWWINDOW, TRUE, 0);
    return 0;
  case WM_CLOSE:
    PostMessage(hwnd, PUGL_LOCAL_CLOSE_MSG, wParam, lParam);
    return 0;
  case WM_DESTROY:
    return 0;
  default:
    if (view && hwnd == view->impl->hwnd) {
      return handleMessage(view, message, wParam, lParam);
    } else {
      return DefWindowProc(hwnd, message, wParam, lParam);
    }
  }
}

double
windowing::GetTime(const World* world)
{
  LARGE_INTEGER count;
  QueryPerformanceCounter(&count);
  return ((double)count.QuadPart / world->impl->timerFrequency -
          world->start_time);
}

Status
windowing::ObscureView(View* view)
{
  return puglWinStatus(InvalidateRect(view->impl->hwnd, NULL, false));
}

NativeView
windowing::GetNativeView(View* view)
{
  return (NativeView)view->impl->hwnd;
}

Status
windowing::ViewStringChanged(View* const      view,
                      const StringHint key,
                      const char* const    value)
{
  Status st = Status::Success;
  if (!view->impl->hwnd) {
    return st;
  }

  if (key == StringHint::WindowTitle) {
    ArgStringChar* const titleArg = puglArgStringNew(value);
    st = puglWinStatus(SetWindowText(view->impl->hwnd, titleArg));
    puglArgStringFree(titleArg);
  }

  return st;
}

static RECT
adjustedWindowRect(View* const view,
                   const long      x,
                   const long      y,
                   const long      width,
                   const long      height)
{
  const unsigned flags   = puglWinGetWindowFlags(view);
  const unsigned exFlags = puglWinGetWindowExFlags(view);

  RECT rect = {x, y, x + width, y + height};
  AdjustWindowRectEx(&rect, flags, FALSE, exFlags);
  return rect;
}

double
windowing::GetScaleFactor(const View* const view)
{
  return view->impl->scaleFactor > 0.0 ? view->impl->scaleFactor
                                       : puglWinGetViewScaleFactor(view);
}

static Status
puglSetWindowSize(View* const view,
                  const unsigned  width,
                  const unsigned  height)
{
  const RECT rect = adjustedWindowRect(view,
                                       view->last_configure.x,
                                       view->last_configure.y,
                                       (long)width,
                                       (long)height);

  const UINT flags =
    SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER | SWP_NOMOVE;

  return puglWinStatus(SetWindowPos(view->impl->hwnd,
                                    HWND_TOP,
                                    0,
                                    0,
                                    rect.right - rect.left,
                                    rect.bottom - rect.top,
                                    flags));
}

Status
windowing::SetPositionHint(View* const        view,
                    const PositionHint hint,
                    const int              x,
                    const int              y)
{
  if (x <= INT16_MIN || x > INT16_MAX || y <= INT16_MIN || y > INT16_MAX) {
    return Status::BadParameter;
  }

  view->position_hints[ToInt(hint)].x = (s16)x;
  view->position_hints[ToInt(hint)].y = (s16)y;

  return Status::Success;
}

Status
windowing::SetSizeHint(View* const    view,
                const SizeHint hint,
                const unsigned     width,
                const unsigned     height)
{
  const Status st = StoreSizeHint(view, hint, width, height);

  return (st == Status::Success && hint == SizeHint::Current)
           ? puglSetWindowSize(view, width, height)
           : st;
}

uint32_t
windowing::GetNumClipboardTypes(const View* const)
{
  return IsClipboardFormatAvailable(CF_UNICODETEXT) ? 1U : 0U;
}

const char*
windowing::GetClipboardType(const View* const,
                     const uint32_t        typeIndex)
{
  return (typeIndex == 0 && IsClipboardFormatAvailable(CF_UNICODETEXT))
           ? "text/plain"
           : NULL;
}

Status
windowing::AcceptOffer(View* const                 view,
                const DataOfferEvent* const,
                const uint32_t                  typeIndex)
{
  if (typeIndex != 0) {
    return Status::Unsupported;
  }

  const DataEvent data = {
    EventType::Data,
    0U,
    GetMessageTime() / 1e3,
    0,
  };

  Event dataEvent;
  dataEvent.data = data;
  return DispatchEvent(view, &dataEvent);
}

const void*
windowing::GetClipboard(View* const view,
                 const uint32_t  typeIndex,
                 size_t* const   len)
{
  ViewInternals* const impl = view->impl;

  if (typeIndex > 0U || !IsClipboardFormatAvailable(CF_UNICODETEXT)) {
    return NULL;
  }

  // Try to open the clipboard several times since others may have locked it
  BOOL                  opened    = FALSE;
  static const unsigned max_tries = 16U;
  for (unsigned i = 0U; !opened && i < max_tries; ++i) {
    opened = OpenClipboard(impl->hwnd);
    if (!opened) {
      Sleep(0);
    }
  }

  if (!opened) {
    return NULL;
  }

  HGLOBAL  mem  = GetClipboardData(CF_UNICODETEXT);
  wchar_t* wstr = mem ? (wchar_t*)GlobalLock(mem) : NULL;
  if (!wstr) {
    CloseClipboard();
    return NULL;
  }

  free(impl->clipboard.data);
  impl->clipboard.data = puglWideCharToUtf8(wstr, &impl->clipboard.len);

  GlobalUnlock(mem);
  CloseClipboard();

  *len = impl->clipboard.len;
  return impl->clipboard.data;
}

Status
windowing::SetClipboard(View* const   view,
                 const char* const type,
                 const void* const data,
                 const size_t      len)
{
  ViewInternals* const impl = view->impl;

  Status st = SetBlob(&impl->clipboard, data, len);
  if (st != Status::Success) {
    return st;
  }

  if (!!strcmp(type, "text/plain")) {
    return Status::Unsupported;
  }

  if (!OpenClipboard(impl->hwnd)) {
    return Status::UnknownError;
  }

  // Measure string and allocate global memory for clipboard
  const char* str  = (const char*)data;
  const int   wlen = MultiByteToWideChar(CP_UTF8, 0, str, -1, NULL, 0);
  HGLOBAL     mem =
    GlobalAlloc(GMEM_MOVEABLE, (size_t)(wlen + 1) * sizeof(wchar_t));
  if (!mem) {
    CloseClipboard();
    return Status::UnknownError;
  }

  // Lock global memory
  wchar_t* wstr = (wchar_t*)GlobalLock(mem);
  if (!wstr) {
    GlobalFree(mem);
    CloseClipboard();
    return Status::UnknownError;
  }

  // Convert string into global memory and set it as clipboard data
  MultiByteToWideChar(CP_UTF8, 0, str, (int)len, wstr, wlen);
  wstr[wlen] = 0;
  GlobalUnlock(mem);
  SetClipboardData(CF_UNICODETEXT, mem);
  CloseClipboard();
  return Status::Success;
}

Status
windowing::Paste(View* const view)
{
  const DataOfferEvent offer = {
    EventType::DataOffer,
    0U,
    GetMessageTime() / 1e3,
  };

  Event offerEvent;
  offerEvent.offer = offer;
  return DispatchEvent(view, &offerEvent);
}

static const TCHAR* const cursor_ids[] = {
  IDC_ARROW,    // ARROW
  IDC_IBEAM,    // CARET
  IDC_CROSS,    // CROSSHAIR
  IDC_HAND,     // HAND
  IDC_NO,       // NO
  IDC_SIZEWE,   // LEFT_RIGHT
  IDC_SIZENS,   // UP_DOWN
  IDC_SIZENWSE, // UP_LEFT_DOWN_RIGHT
  IDC_SIZENESW, // UP_RIGHT_DOWN_LEFT
  IDC_SIZEALL,  // ALL_SCROLL
};

Status
windowing::SetCursor(View* view, CursorType cursor)
{
  ViewInternals* const impl  = view->impl;
  const unsigned       index = (unsigned)cursor;
  const unsigned       count = sizeof(cursor_ids) / sizeof(cursor_ids[0]);

  if (index >= count) {
    return Status::BadParameter;
  }

  const HCURSOR cur = LoadCursor(NULL, cursor_ids[index]);
  if (!cur) {
    return Status::Failure;
  }

  impl->cursor = cur;
  if (impl->mouseTracked) {
    ::SetCursor(cur);
  }

  return Status::Success;
}

// Semi-public platform API used by backends

PuglWinPFD
puglWinGetPixelFormatDescriptor(const Hints hints)
{
  const int rgbBits = (hints[ToInt(ViewHint::RedBits)] +   //
                       hints[ToInt(ViewHint::GreenBits)] + //
                       hints[ToInt(ViewHint::BlueBits)]);

  const DWORD dwFlags = hints[ToInt(ViewHint::DoubleBuffer)] ? PFD_DOUBLEBUFFER : 0U;

  PuglWinPFD pfd;
  ZeroMemory(&pfd, sizeof(pfd));
  pfd.nSize        = sizeof(pfd);
  pfd.nVersion     = 1;
  pfd.dwFlags      = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | dwFlags;
  pfd.iPixelType   = PFD_TYPE_RGBA;
  pfd.cColorBits   = (BYTE)rgbBits;
  pfd.cRedBits     = (BYTE)hints[ToInt(ViewHint::RedBits)];
  pfd.cGreenBits   = (BYTE)hints[ToInt(ViewHint::GreenBits)];
  pfd.cBlueBits    = (BYTE)hints[ToInt(ViewHint::BlueBits)];
  pfd.cAlphaBits   = (BYTE)hints[ToInt(ViewHint::AlphaBits)];
  pfd.cDepthBits   = (BYTE)hints[ToInt(ViewHint::DepthBits)];
  pfd.cStencilBits = (BYTE)hints[ToInt(ViewHint::StencilBits)];
  pfd.iLayerType   = PFD_MAIN_PLANE;
  return pfd;
}

Point
windowing::GetAncestorCenter(const View* const)
{
  RECT rect = {0, 0, 0, 0};
  GetWindowRect(GetDesktopWindow(), &rect);

  const Point center = {
    (s16)(rect.left + ((rect.right - rect.left) / 2)),
    (s16)(rect.top + ((rect.bottom - rect.top) / 2))};
  return center;
}

Status
puglWinCreateWindow(View* const   view,
                    const char* const title,
                    HWND* const       hwnd,
                    HDC* const        hdc)
{
  const char* className = (const char*)view->world->strings[ToInt(StringHint::ClassName)];

  // The meaning of "parent" depends on the window type (WS_CHILD)
  NativeView parent = view->parent;

  // Calculate initial window rectangle
  const unsigned  winFlags   = puglWinGetWindowFlags(view);
  const unsigned  winExFlags = puglWinGetWindowExFlags(view);
  const Area  size       = GetInitialSize(view);
  const Point pos        = GetInitialPosition(view, size);
  RECT            wr         = {(long)pos.x,
                                (long)pos.y,
                                (long)pos.x + size.width,
                                (long)pos.y + size.height};
  AdjustWindowRectEx(&wr, winFlags, FALSE, winExFlags);

  ArgStringChar* const classNameArg = puglArgStringNew(className);
  ArgStringChar* const titleArg     = puglArgStringNew(title);

  // Create window and get drawing context
  *hwnd = CreateWindowEx(winExFlags,
                         classNameArg,
                         titleArg,
                         winFlags,
                         wr.left,
                         wr.right,
                         wr.right - wr.left,
                         wr.bottom - wr.top,
                         (HWND)parent,
                         NULL,
                         NULL,
                         NULL);
  puglArgStringFree(titleArg);
  puglArgStringFree(classNameArg);
  if (!*hwnd) {
    return Status::RealizeFailed;
  }

  SetWindowPos(view->impl->hwnd,
               HWND_TOP,
               wr.left,
               wr.top,
               wr.right - wr.left,
               wr.bottom - wr.top,
               SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER);

  if (!(*hdc = GetDC(*hwnd))) {
    DestroyWindow(*hwnd);
    *hwnd = NULL;
    return Status::RealizeFailed;
  }

  return Status::Success;
}

Status
puglWinConfigure(View* view)
{
  ViewInternals* const impl = view->impl;
  Status           st   = Status::Success;
  if ((st = puglWinCreateWindow(view, "Pugl", &impl->hwnd, &impl->hdc)) != Status::Success) {
    return st;
  }

  impl->pfd  = puglWinGetPixelFormatDescriptor(view->hints);
  impl->pfId = ChoosePixelFormat(impl->hdc, &impl->pfd);

  if (!SetPixelFormat(impl->hdc, impl->pfId, &impl->pfd)) {
    ReleaseDC(impl->hwnd, impl->hdc);
    DestroyWindow(impl->hwnd);
    impl->hwnd = NULL;
    impl->hdc  = NULL;
    st         = Status::SetFormatFailed;
  }

  return st;
}

Status
puglWinEnter(View* view, const ExposeEvent* expose)
{
  return expose
           ? puglWinStatus(!!BeginPaint(view->impl->hwnd, &view->impl->paint))
           : Status::Success;
}

Status
puglWinLeave(View* view, const ExposeEvent* expose)
{
  if (expose) {
    EndPaint(view->impl->hwnd, &view->impl->paint);
  }

  return Status::Success;
}

// Returns true if the message was consumed
static bool
handleHookMessage(View* view, const MSG* msg, int code, WPARAM wParam)
{
  if (code != HC_ACTION || wParam != PM_REMOVE || !msg->hwnd) {
    return false;
  }

  Event event = PUGL_INIT_STRUCT;

  switch (msg->message) {
  case WM_CHAR:
  case WM_SYSCHAR:
    initCharEvent(&event, view, msg->wParam, msg->lParam);
    if (!view->impl->keyboardEventFilter ||
        view->impl->keyboardEventFilter(view, &event)) {
      DispatchEvent(view, &event);
      return true;
    }
    return false;

  case WM_KEYDOWN:
  case WM_KEYUP:
  case WM_SYSKEYDOWN:
  case WM_SYSKEYUP: {
    bool used = false;

    // TODO: can we get the real CHAR event here rather than a made-up example
    event.type           = EventType::Text;
    event.text.character = 'a';
    event.text.string[0] = 'a';
    if (!view->impl->keyboardEventFilter ||
        view->impl->keyboardEventFilter(view, &event)) {
      // Adds a WM_CHAR message to the queue if the key produces text
      TranslateMessage(msg);

      // We check if text was produced (removing the events as we do the check)
      MSG peeked = PUGL_INIT_STRUCT;
      if (PeekMessage(&peeked, msg->hwnd, WM_CHAR, WM_DEADCHAR, PM_REMOVE) ||
          PeekMessage(
            &peeked, msg->hwnd, WM_SYSCHAR, WM_SYSDEADCHAR, PM_REMOVE)) {
        used = true;
      }
    }

    initKeyEvent(&event.key,
                 view,
                 msg->message == WM_KEYDOWN || msg->message == WM_SYSKEYDOWN,
                 msg->wParam,
                 msg->lParam);
    if (!view->impl->keyboardEventFilter ||
        view->impl->keyboardEventFilter(view, &event)) {
      DispatchEvent(view, &event);
      return true;
    }

    return used;
  }
  }

  return false;
}

static LRESULT CALLBACK
keyboardHookProc(int code, WPARAM wParam, LPARAM lParam)
{
  MSG* msg = (MSG*)lParam;

  // Check if this window is actually a pugl window
  if (GetClassLongPtr(msg->hwnd, GCL_CBWNDEXTRA) ==
        (LONG_PTR)PUGL_WINDOW_EXTRA_SIZE &&
      GetWindowLongPtr(msg->hwnd, PUGL_WINDOW_MAGIC_OFFSET) ==
        PUGL_WINDOW_MAGIC) {
    View* view = (View*)GetWindowLongPtr(msg->hwnd, GWLP_USERDATA);
    if (view && view->impl && view->impl->wantsAllKeyboardEvents) {
      if (handleHookMessage(view, msg, code, wParam)) {
        // Scrub the message so no one else gets it
        memset(msg, 0, sizeof(MSG));
        msg->message = WM_USER;
        return 0;
      }
    }
  }

  return CallNextHookEx(NULL, code, wParam, lParam);
}

static void
removeKeyboardHook(View* view)
{
  if (view->impl->keyboardHook) {
    UnhookWindowsHookEx(view->impl->keyboardHook);
    view->impl->keyboardHook = NULL;
  }
}

static Status
installKeyboardHook(View* view)
{
  if (view->impl->keyboardHook) {
    return Status::Success;
  }

  HMODULE module = NULL;
  if (!GetModuleHandleEx(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         (LPCTSTR)keyboardHookProc,
                         &module)) {
    module = GetModuleHandle(NULL);
  }

  if (!module) {
    return Status::Failure;
  }

  view->impl->keyboardHook = SetWindowsHookEx(
    WH_GETMESSAGE, keyboardHookProc, module, GetCurrentThreadId());

  return view->impl->keyboardHook ? Status::Success : Status::Failure;
}

Status
windowing::SetWantsAllKeyboardEvents(View*               view,
                              bool                    wantsEvents,
                              KeyboardEventFilter filterFunction)
{
  if (!view || !view->impl) {
    return Status::BadParameter;
  }

  view->impl->wantsAllKeyboardEvents = wantsEvents;
  view->impl->keyboardEventFilter    = filterFunction;

  if (wantsEvents) {
    // Set focus and install hook
    HWND hwnd = view->impl->hwnd;
    if (GetFocus() != hwnd) {
      view->impl->lastFocus = SetFocus(hwnd);
    }
    return installKeyboardHook(view);
  } else {
    // Restore previous focus and remove hook
    if (view->impl->lastFocus) {
      SetFocus(view->impl->lastFocus);
      view->impl->lastFocus = NULL;
    }
    removeKeyboardHook(view);
    return Status::Success;
  }
}

// ===== from pugl win_stub.c =====

// Copyright 2012-2021 David Robillard <d@drobilla.net>
// SPDX-License-Identifier: ISC



static Status
puglWinStubConfigure(View* view)
{
  return puglWinConfigure(view);
}

static Status
puglWinStubEnter(View* view, const ExposeEvent* expose)
{
  return puglWinEnter(view, expose);
}

static Status
puglWinStubLeave(View* view, const ExposeEvent* expose)
{
  return puglWinLeave(view, expose);
}

const Backend*
windowing::StubBackend()
{
  static const Backend backend = {puglWinStubConfigure,
                                      StubCreate,
                                      StubDestroy,
                                      puglWinStubEnter,
                                      puglWinStubLeave};

  return &backend;
}
