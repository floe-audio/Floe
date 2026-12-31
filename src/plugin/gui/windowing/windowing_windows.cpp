// Copyright 2011-2026 David Robillard <d@drobilla.net>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).

// Our build trims windows.h, but we need the clipboard API and the GMEM_ flags.
#undef NOCLIPBOARD
#undef NOMEMMGR

#include <windows.h>
//
#include <shellapi.h>
#include <stdlib.h>
#include <windowsx.h>

#include "base/os/undef_windows_macros.h"
//

#include "windowing_internal.hpp"

using namespace windowing;

struct windowing::ViewInternals {
    PIXELFORMATDESCRIPTOR pixel_format_descriptor;
    int pixel_format_id;
    HWND hwnd;
    HCURSOR cursor;
    HDC hdc;
    PAINTSTRUCT paint;
    Span<u8> clipboard; // allocated with malloc
    Span<u8 const> dropped_uri_list; // only set while handling a drop
    bool drop_accepted;
    f64 scale_factor;
    bool mapped;
    bool mouse_tracked;
    bool minimized;
    bool maximized;
    HWND last_focus;
    wchar_t pending_high_surrogate;
    HHOOK keyboard_hook;
    bool wants_all_keyboard_events;
    KeyboardEventFilter keyboard_event_filter;
};

constexpr UINT k_local_close_message = WM_USER + 50;
constexpr UINT k_local_mark_message = WM_USER + 51;
constexpr UINT k_local_client_message = WM_USER + 52;
constexpr UINT_PTR k_user_timer_min = 9470;

// Stored in the extra window bytes so that the keyboard hook can tell which windows are ours.
// The version is mixed in because another version of Floe in the same process has a different View.
constexpr LONG_PTR k_window_magic = (LONG_PTR)(0x464C4F45u ^ (u32)FLOE_VERSION_HASH); // "FLOE" in ASCII
constexpr int k_window_magic_offset = 0;
constexpr int k_window_extra_size = (int)sizeof(LONG_PTR);

using SetProcessDpiAwareFunction = BOOL(WINAPI*)();
using GetProcessDpiAwarenessFunction = HRESULT(WINAPI*)(HANDLE, DWORD*);
using GetScaleFactorForMonitorFunction = HRESULT(WINAPI*)(HMONITOR, DWORD*);

static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param);

static void RemoveKeyboardHook(View& view);

static wchar_t* NewArgString(char const* utf8) {
    auto const len = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (len > 0) {
        auto const result = (wchar_t*)calloc((usize)len, sizeof(wchar_t));
        MultiByteToWideChar(CP_UTF8, 0, utf8, -1, result, len);
        return result;
    }

    return nullptr;
}

static void FreeArgString(wchar_t* arg_string) { free(arg_string); }

// The result is allocated with malloc. It's null-terminated, but the size doesn't include the terminator.
static MutableString WideCharToUtf8(wchar_t const* wide_string) {
    auto const num_bytes = WideCharToMultiByte(CP_UTF8, 0, wide_string, -1, nullptr, 0, nullptr, nullptr);
    if (num_bytes > 0) {
        auto const result = (char*)calloc((usize)num_bytes, sizeof(char));
        if (!result) return {};
        WideCharToMultiByte(CP_UTF8, 0, wide_string, -1, result, num_bytes, nullptr, nullptr);
        return {result, (usize)num_bytes - 1};
    }

    return {};
}

static Status StatusFromBool(BOOL success) { return success ? Status::Success : Status::UnknownError; }

// A plugin is a DLL, so this isn't necessarily the module of the process.
static HMODULE ModuleContainingThisCode() {
    HMODULE module = nullptr;
    if (!GetModuleHandleEx(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCTSTR)(void*)ModuleContainingThisCode,
                           &module)) {
        module = GetModuleHandle(nullptr);
    }
    return module;
}

static bool RegisterWindowClass(char const* name) {
    auto const name_arg = NewArgString(name);

    auto const module = ModuleContainingThisCode();

    WNDCLASSEX window_class {};
    if (GetClassInfoEx(module, name_arg, &window_class)) {
        FreeArgString(name_arg);
        return true; // Already registered.
    }

    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_OWNDC;
    window_class.lpfnWndProc = WindowProc;
    window_class.cbWndExtra = k_window_extra_size;
    window_class.hInstance = module;
    window_class.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    window_class.hCursor = LoadCursor(nullptr, IDC_ARROW);
    window_class.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    window_class.lpszClassName = name_arg;

    auto const success = !!RegisterClassEx(&window_class);
    FreeArgString(name_arg);
    return success;
}

static u32 WindowFlags(View const& view) {
    u32 const common_flags = WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    if (view.parent) return common_flags | WS_CHILD;

    u32 const type_flags = WS_POPUPWINDOW | WS_CAPTION | WS_MINIMIZEBOX;

    auto const resizable = !!view.hints[ToInt(ViewHint::Resizable)];
    u32 const size_flags = resizable ? (WS_SIZEBOX | WS_MAXIMIZEBOX) : 0u;

    return common_flags | type_flags | size_flags;
}

static u32 WindowExFlags(View const& view) {
    return WS_EX_NOINHERITLAYOUT | (view.parent ? 0u : WS_EX_APPWINDOW);
}

static HWND WindowOrParent(View const& view) {
    return view.impl->hwnd ? view.impl->hwnd : view.parent ? (HWND)view.parent : nullptr;
}

static HMONITOR Monitor(View const& view) {
    auto const hwnd = WindowOrParent(view);
    if (hwnd) return MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);

    POINT const point = {(long)view.last_configure.x, (long)view.last_configure.y};
    return MonitorFromPoint(point, MONITOR_DEFAULTTOPRIMARY);
}

static f64 ViewScaleFactor(View const& view) {
    auto const shcore = LoadLibraryEx(TEXT("Shcore.dll"), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!shcore) return 1.0;

    auto const get_process_dpi_awareness =
        (GetProcessDpiAwarenessFunction)(void*)GetProcAddress(shcore, "GetProcessDpiAwareness");

    auto const get_scale_factor_for_monitor =
        (GetScaleFactorForMonitorFunction)(void*)GetProcAddress(shcore, "GetScaleFactorForMonitor");

    DWORD dpi_aware = 0;
    DWORD scale_factor = 100;
    if (get_process_dpi_awareness && get_scale_factor_for_monitor &&
        !get_process_dpi_awareness(nullptr, &dpi_aware) && dpi_aware) {
        get_scale_factor_for_monitor(Monitor(view), &scale_factor);
    }

    FreeLibrary(shcore);
    return (f64)scale_factor / 100.0;
}

void windowing::InitApplication() {
    auto const user32 = LoadLibraryEx(TEXT("user32.dll"), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!user32) return;

    auto const set_process_dpi_aware =
        (SetProcessDpiAwareFunction)(void*)GetProcAddress(user32, "SetProcessDPIAware");
    if (set_process_dpi_aware) set_process_dpi_aware();

    FreeLibrary(user32);
}

void* windowing::GetNativeDisplay(View const&) { return nullptr; }

ViewInternals* windowing::InitViewInternals() { return (ViewInternals*)calloc(1, sizeof(ViewInternals)); }

Status windowing::Realize(View& view) {
    auto& impl = *view.impl;

    if (impl.hwnd) return Status::Failure;

    if (auto const status = PreRealize(view); status != Status::Success) return status;

    if (!RegisterWindowClass(view.strings[ToInt(StringHint::ClassName)])) return Status::RegistrationFailed;

    // Configure and create the window.
    if (auto const status = view.backend->configure(view); status != Status::Success) return status;
    if (auto const status = view.backend->create(view); status != Status::Success) return status;

    SetViewString(view, StringHint::WindowTitle, view.strings[ToInt(StringHint::WindowTitle)]);

    impl.scale_factor = ViewScaleFactor(view);
    impl.cursor = LoadCursor(nullptr, IDC_ARROW);

    SetWindowLongPtr(impl.hwnd, GWLP_USERDATA, (LONG_PTR)&view);
    SetWindowLongPtr(impl.hwnd, k_window_magic_offset, k_window_magic);

    return DispatchSimpleEvent(view, EventType::Realize);
}

Status windowing::Unrealize(View& view) {
    auto& impl = *view.impl;
    if (!impl.hwnd) return Status::Failure;

    DispatchSimpleEvent(view, EventType::Unrealize);

    if (view.backend) view.backend->destroy(view);

    RemoveKeyboardHook(view);
    if (impl.last_focus) SetFocus(impl.last_focus);

    view.last_configure = {};
    ReleaseDC(impl.hwnd, impl.hdc);
    impl.hdc = nullptr;

    auto const status = StatusFromBool(DestroyWindow(impl.hwnd));
    impl.hwnd = nullptr;
    return status;
}

Status windowing::Show(View& view, ShowCommand command) {
    auto& impl = *view.impl;
    if (!impl.hwnd)
        if (auto const status = Realize(view); status != Status::Success) return status;

    switch (command) {
        case ShowCommand::Passive: ShowWindow(impl.hwnd, SW_SHOWNOACTIVATE); break;
        case ShowCommand::Raise:
            ShowWindow(impl.hwnd, SW_SHOWNORMAL);
            SetActiveWindow(impl.hwnd);
            break;
    }

    return Status::Success;
}

Status windowing::Hide(View& view) {
    if (!view.impl->hwnd) return Status::Success;
    ShowWindow(view.impl->hwnd, SW_HIDE);
    return Status::Success;
}

void windowing::FreeViewInternals(View& view) {
    if (view.backend) view.backend->destroy(view);

    RemoveKeyboardHook(view);
    if (view.impl->hwnd) {
        ReleaseDC(view.impl->hwnd, view.impl->hdc);
        DestroyWindow(view.impl->hwnd);
    }
    free(view.impl->clipboard.data);
    free(view.impl);

    // This fails harmlessly if other views are still using the class.
    auto const class_name_arg = NewArgString(view.strings[ToInt(StringHint::ClassName)]);
    UnregisterClass(class_name_arg, ModuleContainingThisCode());
    FreeArgString(class_name_arg);
}

// =========================================================================================================
// Events
// =========================================================================================================

static Key KeyInRange(WPARAM virtual_key, WPARAM range_min, WPARAM range_max, Key key_for_range_min) {
    return (virtual_key >= range_min && virtual_key <= range_max)
               ? (Key)((WPARAM)key_for_range_min + (virtual_key - range_min))
               : k_key_none;
}

static Key SpecialKeyFromVirtualKey(WPARAM virtual_key, bool extended) {
    auto key = k_key_none;
    if ((key = KeyInRange(virtual_key, VK_F1, VK_F12, k_key_f1)) ||
        (key = KeyInRange(virtual_key, VK_PRIOR, VK_DOWN, extended ? k_key_page_up : k_key_pad_page_up)) ||
        (key = KeyInRange(virtual_key, VK_NUMPAD0, VK_NUMPAD9, k_key_pad_0)) ||
        (key = KeyInRange(virtual_key, VK_MULTIPLY, VK_DIVIDE, k_key_pad_multiply)) ||
        (key = KeyInRange(virtual_key, VK_LSHIFT, VK_RMENU, k_key_shift_l))) {
        return key;
    }

    switch (virtual_key) {
        case VK_BACK: return k_key_backspace;
        case VK_CLEAR: return k_key_pad_clear;
        case VK_LWIN: return k_key_super_l;
        case VK_RWIN: return k_key_super_r;
        case VK_CAPITAL: return k_key_caps_lock;
        case VK_SCROLL: return k_key_scroll_lock;
        case VK_NUMLOCK: return k_key_num_lock;
        case VK_SNAPSHOT: return k_key_print_screen;
        case VK_PAUSE: return k_key_pause;
    }

    if (extended) {
        switch (virtual_key) {
            case VK_RETURN: return k_key_pad_enter;
            case VK_INSERT: return k_key_insert;
            case VK_DELETE: return k_key_delete;
            case VK_SHIFT: return k_key_shift_r;
            case VK_CONTROL: return k_key_ctrl_r;
            case VK_MENU: return k_key_alt_r;
        }
    } else {
        switch (virtual_key) {
            case VK_INSERT: return k_key_pad_insert;
            case VK_DELETE: return k_key_pad_delete;
            case VK_SHIFT: return k_key_shift_l;
            case VK_CONTROL: return k_key_ctrl_l;
            case VK_MENU: return k_key_alt_l;
        }
    }

    return k_key_none;
}

static bool IsToggled(int virtual_key) { return (u32)GetKeyState(virtual_key) & 1u; }

static Mods CurrentMods() {
    return ((GetKeyState(VK_SHIFT) < 0) ? k_mod_shift : 0) |
           ((GetKeyState(VK_CONTROL) < 0) ? k_mod_ctrl : 0) | ((GetKeyState(VK_MENU) < 0) ? k_mod_alt : 0) |
           ((GetKeyState(VK_LWIN) < 0) ? k_mod_super : 0) | ((GetKeyState(VK_RWIN) < 0) ? k_mod_super : 0) |
           (IsToggled(VK_NUMLOCK) ? k_mod_num_lock : 0) | (IsToggled(VK_SCROLL) ? k_mod_scroll_lock : 0) |
           (IsToggled(VK_CAPITAL) ? k_mod_caps_lock : 0);
}

static f64 MessageTimeSeconds() { return (f64)GetMessageTime() / 1e3; }

static void InitMouseEvent(Event& event, View const& view, u32 button, bool press, LPARAM l_param) {
    POINT root_position = {GET_X_LPARAM(l_param), GET_Y_LPARAM(l_param)};
    ClientToScreen(view.impl->hwnd, &root_position);

    if (press)
        SetCapture(view.impl->hwnd);
    else
        ReleaseCapture();

    event.button.time = MessageTimeSeconds();
    event.button.type = press ? EventType::ButtonPress : EventType::ButtonRelease;
    event.button.x = GET_X_LPARAM(l_param);
    event.button.y = GET_Y_LPARAM(l_param);
    event.button.x_root = root_position.x;
    event.button.y_root = root_position.y;
    event.button.state = CurrentMods();
    event.button.button = button;
}

static void InitScrollEvent(Event& event, View const& view, LPARAM l_param) {
    POINT position = {GET_X_LPARAM(l_param), GET_Y_LPARAM(l_param)};
    ScreenToClient(view.impl->hwnd, &position);

    event.scroll.time = MessageTimeSeconds();
    event.scroll.type = EventType::Scroll;
    event.scroll.x = position.x;
    event.scroll.y = position.y;
    event.scroll.x_root = GET_X_LPARAM(l_param);
    event.scroll.y_root = GET_Y_LPARAM(l_param);
    event.scroll.state = CurrentMods();
    event.scroll.dx = 0;
    event.scroll.dy = 0;
}

// Returns the code point for buf, or the replacement character on error.
static u32 DecodeUtf16(wchar_t const* buf, int len) {
    constexpr u32 k_replacement_character = 0xFFFD;

    u32 const first_unit = buf[0];
    if (first_unit >= 0xD800u && first_unit < 0xDC00u) {
        if (len < 2) return k_replacement_character; // Surrogate, but length is only 1.

        u32 const second_unit = buf[1];
        if (second_unit >= 0xDC00u && second_unit <= 0xDFFFu)
            return ((first_unit & 0x03FFu) << 10u) + (second_unit & 0x03FFu) + 0x10000u;

        return k_replacement_character; // Unpaired surrogates.
    }

    if (first_unit >= 0xDC00u && first_unit <= 0xDFFFu) return k_replacement_character;

    return first_unit;
}

static void InitKeyEvent(KeyEvent& event, View const& view, bool press, WPARAM w_param, LPARAM l_param) {
    POINT client_position = {0, 0};
    GetCursorPos(&client_position);

    POINT const screen_position = {client_position.x, client_position.y};
    ScreenToClient(view.impl->hwnd, &client_position);

    auto const scan_code = (u32)((l_param & 0xFF0000) >> 16);
    auto const virtual_key =
        (w_param == VK_SHIFT) ? MapVirtualKey(scan_code, MAPVK_VSC_TO_VK_EX) : (u32)w_param;

    auto const virtual_scan_code = MapVirtualKey(virtual_key, MAPVK_VK_TO_VSC);
    auto const key_char = MapVirtualKey(virtual_key, MAPVK_VK_TO_CHAR);
    auto const dead = ((key_char >> ((sizeof(UINT) * 8u) - 1u)) & 1u) != 0;
    auto const extended = (l_param & 0x01000000) != 0;

    event.type = press ? EventType::KeyPress : EventType::KeyRelease;
    event.time = MessageTimeSeconds();
    event.state = CurrentMods();
    event.x = client_position.x;
    event.y = client_position.y;
    event.x_root = screen_position.x;
    event.y_root = screen_position.y;
    event.keycode = (u32)((l_param & 0xFF0000) >> 16);
    event.key = 0;

    auto const special = SpecialKeyFromVirtualKey(virtual_key, extended);
    if (special) {
        event.key = special;
        event.state = FilterMods(event.state, special);
    } else if (!dead) {
        // Translate the unshifted key.
        BYTE keyboard_state[256] = {};
        wchar_t buf[5] = {};

        event.key =
            DecodeUtf16(buf, ToUnicode(virtual_key, virtual_scan_code, keyboard_state, buf, 4, 1 << 2));
    }
}

// A character outside the BMP arrives as two messages, one for each half of its surrogate pair. Returns
// false for the first half: the event is made when the second half arrives. The caller clears
// pending_high_surrogate once it has dispatched the event.
static bool InitCharEvent(Event& event, View& view, WPARAM w_param, LPARAM l_param) {
    auto const unit = (wchar_t)(w_param & 0xFFFFu);
    if (unit >= 0xD800u && unit < 0xDC00u) {
        view.impl->pending_high_surrogate = unit;
        return false;
    }

    auto const pending_high_surrogate = view.impl->pending_high_surrogate;
    auto const completes_pair = pending_high_surrogate && unit >= 0xDC00u && unit <= 0xDFFFu;
    wchar_t const utf16[2] = {completes_pair ? pending_high_surrogate : unit, completes_pair ? unit : L'\0'};

    InitKeyEvent(event.key, view, true, w_param, l_param);
    event.type = EventType::Text;
    event.text.character = DecodeUtf16(utf16, 2);

    event.text.string = {};
    WideCharToMultiByte(CP_UTF8,
                        0,
                        utf16,
                        completes_pair ? 2 : 1,
                        event.text.string.data,
                        (int)event.text.string.size - 1,
                        nullptr,
                        nullptr);
    return true;
}

static RECT HandleConfigure(View const& view, Event& event) {
    RECT rect;
    GetClientRect(view.impl->hwnd, &rect);
    MapWindowPoints(view.impl->hwnd, view.parent ? (HWND)view.parent : HWND_DESKTOP, (LPPOINT)&rect, 2);

    auto const width = rect.right - rect.left;
    auto const height = rect.bottom - rect.top;

    event.configure.type = EventType::Configure;
    event.configure.x = (s16)rect.left;
    event.configure.y = (s16)rect.top;
    event.configure.width = (u16)width;
    event.configure.height = (u16)height;

    event.configure.style = (view.impl->mapped ? k_view_style_mapped : 0u) |
                            (view.resizing ? k_view_style_resizing : 0u) |
                            (view.impl->minimized ? k_view_style_hidden : 0u) |
                            (view.impl->maximized ? (k_view_style_tall | k_view_style_wide) : 0u);

    return rect;
}

static void HandleCrossing(View& view, EventType type, POINT position) {
    auto root_position = position;
    ClientToScreen(view.impl->hwnd, &root_position);

    Event const crossing_event {
        .crossing =
            {
                .type = type,
                .flags = 0,
                .time = MessageTimeSeconds(),
                .x = (f64)position.x,
                .y = (f64)position.y,
                .x_root = (f64)root_position.x,
                .y_root = (f64)root_position.y,
                .state = CurrentMods(),
                .mode = CrossingMode::Normal,
            },
    };
    DispatchEvent(view, crossing_event);
}

static void HandleDroppedFiles(View& view, HDROP drop) {
    auto& impl = *view.impl;

    MallocArrayList<char> uri_list {};
    MallocArrayList<wchar_t> wide_path {};
    for (auto const file_index : Range(DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0))) {
        Resize(wide_path, (usize)DragQueryFileW(drop, file_index, nullptr, 0) + 1);
        if (!DragQueryFileW(drop, file_index, wide_path.data, (UINT)wide_path.size)) continue;

        auto const path = WideCharToUtf8(wide_path.data);
        if (path.size) AppendFileUri(uri_list, path);
        free(path.data);
    }

    POINT position = {0, 0};
    DragQueryPoint(drop, &position);
    DragFinish(drop);
    if (!uri_list.size) return;

    impl.dropped_uri_list = uri_list.Items().ToByteSpan();
    impl.drop_accepted = false;
    DEFER { impl.dropped_uri_list = {}; };

    Event event {};
    event.offer = {
        .type = EventType::DataOffer,
        .flags = 0,
        .time = MessageTimeSeconds(),
        .x = (f64)position.x,
        .y = (f64)position.y,
        .clipboard = Clipboard::Drag,
    };
    DispatchEvent(view, event);
    if (!impl.drop_accepted) return;

    event.data = {
        .type = EventType::Data,
        .flags = 0,
        .time = MessageTimeSeconds(),
        .x = (f64)position.x,
        .y = (f64)position.y,
        .clipboard = Clipboard::Drag,
        .type_index = 0,
    };
    DispatchEvent(view, event);
}

static LRESULT HandleMessage(View& view, UINT message, WPARAM w_param, LPARAM l_param) {
    auto& impl = *view.impl;
    Event event {.any = {.type = EventType::Nothing, .flags = 0}};

    if (InSendMessageEx(nullptr)) event.any.flags |= k_event_flag_is_send_event;

    switch (message) {
        case WM_SETCURSOR:
            if (LOWORD(l_param) == HTCLIENT)
                ::SetCursor(impl.cursor);
            else
                return DefWindowProc(impl.hwnd, message, w_param, l_param);
            break;
        case WM_SHOWWINDOW:
            if (w_param)
                RedrawWindow(impl.hwnd,
                             nullptr,
                             nullptr,
                             RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_INTERNALPAINT);

            impl.mapped = w_param != 0;
            HandleConfigure(view, event);
            break;
        case WM_DISPLAYCHANGE: impl.scale_factor = ViewScaleFactor(view); break;
        case WM_WINDOWPOSCHANGED: {
            impl.minimized = false;
            impl.maximized = false;
            WINDOWPLACEMENT placement {};
            placement.length = sizeof(WINDOWPLACEMENT);
            if (GetWindowPlacement(impl.hwnd, &placement)) {
                if (placement.showCmd == SW_SHOWMINIMIZED)
                    impl.minimized = true;
                else if (placement.showCmd == SW_SHOWMAXIMIZED)
                    impl.maximized = true;
            }
            HandleConfigure(view, event);
            break;
        }
        case WM_SIZING: break;
        case WM_ENTERSIZEMOVE:
            view.resizing = true;
            DispatchSimpleEvent(view, EventType::LoopEnter);
            HandleConfigure(view, event);
            break;
        case WM_ENTERMENULOOP: DispatchSimpleEvent(view, EventType::LoopEnter); break;
        case WM_TIMER:
            if (w_param >= k_user_timer_min) {
                Event const timer_event {
                    .timer = {.type = EventType::Timer, .flags = 0, .id = w_param - k_user_timer_min},
                };
                DispatchEvent(view, timer_event);
            }
            break;
        case WM_EXITSIZEMOVE:
            view.resizing = false;
            DispatchSimpleEvent(view, EventType::LoopLeave);
            HandleConfigure(view, event);
            break;
        case WM_EXITMENULOOP: DispatchSimpleEvent(view, EventType::LoopLeave); break;
        case WM_GETMINMAXINFO: {
            auto const min_max_info = (MINMAXINFO*)l_param;
            min_max_info->ptMinTrackSize.x = view.size_hints[ToInt(SizeHint::Min)].width;
            min_max_info->ptMinTrackSize.y = view.size_hints[ToInt(SizeHint::Min)].height;
            if (IsValidArea(view.size_hints[ToInt(SizeHint::Max)])) {
                min_max_info->ptMaxTrackSize.x = view.size_hints[ToInt(SizeHint::Max)].width;
                min_max_info->ptMaxTrackSize.y = view.size_hints[ToInt(SizeHint::Max)].height;
            }
            break;
        }
        case WM_PAINT: {
            RECT rect = {0, 0, 0, 0};
            GetUpdateRect(impl.hwnd, &rect, FALSE);
            event.expose.type = EventType::Expose;
            event.expose.x = (s16)rect.left;
            event.expose.y = (s16)rect.top;
            event.expose.width = (u16)(rect.right - rect.left);
            event.expose.height = (u16)(rect.bottom - rect.top);
            break;
        }
        case WM_ERASEBKGND: return TRUE;
        case WM_DROPFILES: HandleDroppedFiles(view, (HDROP)w_param); return 0;
        case WM_MOUSEMOVE: {
            POINT position = {GET_X_LPARAM(l_param), GET_Y_LPARAM(l_param)};

            if (!impl.mouse_tracked) {
                TRACKMOUSEEVENT track_mouse_event {};

                track_mouse_event.cbSize = sizeof(track_mouse_event);
                track_mouse_event.dwFlags = TME_LEAVE;
                track_mouse_event.hwndTrack = impl.hwnd;
                TrackMouseEvent(&track_mouse_event);

                HandleCrossing(view, EventType::PointerIn, position);
                impl.mouse_tracked = true;
            }

            ClientToScreen(impl.hwnd, &position);
            event.motion.type = EventType::Motion;
            event.motion.time = MessageTimeSeconds();
            event.motion.x = GET_X_LPARAM(l_param);
            event.motion.y = GET_Y_LPARAM(l_param);
            event.motion.x_root = position.x;
            event.motion.y_root = position.y;
            event.motion.state = CurrentMods();
            break;
        }
        case WM_MOUSELEAVE: {
            POINT position = {0, 0};
            GetCursorPos(&position);
            ScreenToClient(impl.hwnd, &position);
            HandleCrossing(view, EventType::PointerOut, position);
            impl.mouse_tracked = false;
            break;
        }
        case WM_LBUTTONDOWN: InitMouseEvent(event, view, 0, true, l_param); break;
        case WM_MBUTTONDOWN: InitMouseEvent(event, view, 2, true, l_param); break;
        case WM_RBUTTONDOWN: InitMouseEvent(event, view, 1, true, l_param); break;
        case WM_XBUTTONDOWN:
            if (GET_XBUTTON_WPARAM(w_param) == XBUTTON1)
                InitMouseEvent(event, view, 3, true, l_param);
            else
                InitMouseEvent(event, view, 4, true, l_param);
            break;
        case WM_LBUTTONUP: InitMouseEvent(event, view, 0, false, l_param); break;
        case WM_MBUTTONUP: InitMouseEvent(event, view, 2, false, l_param); break;
        case WM_RBUTTONUP: InitMouseEvent(event, view, 1, false, l_param); break;
        case WM_XBUTTONUP:
            if (GET_XBUTTON_WPARAM(w_param) == XBUTTON1)
                InitMouseEvent(event, view, 3, false, l_param);
            else
                InitMouseEvent(event, view, 4, false, l_param);
            break;
        case WM_MOUSEWHEEL:
            InitScrollEvent(event, view, l_param);
            event.scroll.dy = GET_WHEEL_DELTA_WPARAM(w_param) / (f64)WHEEL_DELTA;
            event.scroll.direction = event.scroll.dy > 0 ? ScrollDirection::Up : ScrollDirection::Down;
            break;
        case WM_MOUSEHWHEEL:
            InitScrollEvent(event, view, l_param);
            event.scroll.dx = GET_WHEEL_DELTA_WPARAM(w_param) / (f64)WHEEL_DELTA;
            event.scroll.direction = event.scroll.dx > 0 ? ScrollDirection::Right : ScrollDirection::Left;
            break;
        case WM_KEYDOWN: InitKeyEvent(event.key, view, true, w_param, l_param); break;
        case WM_KEYUP: InitKeyEvent(event.key, view, false, w_param, l_param); break;
        case WM_CHAR:
            if (!InitCharEvent(event, view, w_param, l_param)) return 0;
            impl.pending_high_surrogate = 0;
            break;
        case WM_SETFOCUS: event.type = EventType::FocusIn; break;
        case WM_KILLFOCUS:
            event.type = EventType::FocusOut;
            if (impl.keyboard_hook) RemoveKeyboardHook(view);
            break;
        case WM_SYSKEYDOWN: InitKeyEvent(event.key, view, true, w_param, l_param); break;
        case WM_SYSKEYUP: InitKeyEvent(event.key, view, false, w_param, l_param); break;
        case WM_SYSCHAR: return TRUE;
        case k_local_client_message:
            event.client.type = EventType::Client;
            event.client.data1 = (uintptr)w_param;
            event.client.data2 = (uintptr)l_param;
            break;
        case WM_QUIT:
        case k_local_close_message: event.any.type = EventType::Close; break;
        default: return DefWindowProc(impl.hwnd, message, w_param, l_param);
    }

    DispatchEvent(view, event);

    return 0;
}

Status windowing::StartTimer(View& view, uintptr id, f64 timeout) {
    // Without a window, this would make a timer that we can't stop.
    if (!view.impl->hwnd) return Status::Failure;

    auto const milliseconds = (UINT)Floor(timeout * 1000.0);

    SetTimer(view.impl->hwnd, k_user_timer_min + id, milliseconds, nullptr);
    return Status::Success;
}

Status windowing::StopTimer(View& view, uintptr id) {
    if (!view.impl->hwnd) return Status::Failure;
    return StatusFromBool(KillTimer(view.impl->hwnd, k_user_timer_min + id));
}

Status windowing::SendEvent(View& view, Event const& event) {
    // Without a window, this would post to the thread.
    if (!view.impl->hwnd) return Status::Failure;

    if (event.type == EventType::Close) return StatusFromBool(PostMessage(view.impl->hwnd, WM_CLOSE, 0, 0));

    if (event.type == EventType::Client) {
        return StatusFromBool(PostMessage(view.impl->hwnd,
                                          k_local_client_message,
                                          (WPARAM)event.client.data1,
                                          (LPARAM)event.client.data2));
    }

    return Status::Unsupported;
}

static Status DispatchViewEvents(View& view) {
    // Windows has no facility to process only currently queued messages, which causes the event loop to run
    // forever in cases like mouse movement where the queue is constantly being filled with new messages. To
    // work around this, we post a message to ourselves before starting, record its time when it is received,
    // then break the loop on the first message that was created afterwards.

    auto const hwnd = view.impl->hwnd;
    PostMessage(hwnd, k_local_mark_message, 0, 0);

    // If we're not embedded, we're the message loop for every window of this thread, including those that
    // other things make, such as input methods and COM. If we're embedded, those are the host's to process.
    auto const hwnd_filter = view.parent ? hwnd : nullptr;

    LONG mark_time = 0;
    MSG message;
    while (PeekMessage(&message, hwnd_filter, 0, 0, PM_REMOVE)) {
        if (message.hwnd == hwnd && message.message == k_local_mark_message) {
            mark_time = GetMessageTime();
        } else {
            TranslateMessage(&message);
            DispatchMessage(&message);
            if (mark_time != 0 && GetMessageTime() > mark_time) break;
        }
    }

    return Status::Success;
}

Status windowing::Update(View& view, f64 timeout) {
    constexpr f64 k_min_wait_seconds = 0.002;
    if (!view.impl->hwnd) return Status::Failure;

    auto const start_time = GetTime();
    auto status = Status::Success;

    if (timeout < 0.0) {
        WaitMessage();
        status = DispatchViewEvents(view);
    } else if (timeout < k_min_wait_seconds) {
        status = DispatchViewEvents(view);
    } else {
        auto const end_time = start_time + timeout - k_min_wait_seconds;
        auto current_time = start_time;
        while (status == Status::Success && current_time < end_time) {
            auto const timeout_milliseconds = (DWORD)((end_time - current_time) * 1e3);
            MsgWaitForMultipleObjects(0, nullptr, FALSE, timeout_milliseconds, QS_ALLEVENTS);
            status = DispatchViewEvents(view);
            current_time = GetTime();
        }
    }

    if (GetVisible(view)) DispatchSimpleEvent(view, EventType::Update);
    UpdateWindow(view.impl->hwnd);

    return status;
}

static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param) {
    auto const view = (View*)GetWindowLongPtr(hwnd, GWLP_USERDATA);

    switch (message) {
        case WM_CREATE: PostMessage(hwnd, WM_SHOWWINDOW, TRUE, 0); return 0;
        case WM_CLOSE: PostMessage(hwnd, k_local_close_message, w_param, l_param); return 0;
        case WM_DESTROY: return 0;
        default:
            if (view && hwnd == view->impl->hwnd) return HandleMessage(*view, message, w_param, l_param);
            return DefWindowProc(hwnd, message, w_param, l_param);
    }
}

f64 windowing::GetTime() {
    LARGE_INTEGER frequency;
    LARGE_INTEGER count;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&count);
    return (f64)count.QuadPart / (f64)frequency.QuadPart;
}

Status windowing::ObscureView(View& view) {
    // Without a window, this would redraw every window on the screen.
    if (!view.impl->hwnd) return Status::Failure;

    return StatusFromBool(InvalidateRect(view.impl->hwnd, nullptr, FALSE));
}

NativeView windowing::GetNativeView(View const& view) { return (NativeView)view.impl->hwnd; }

Status windowing::ViewStringChanged(View& view, StringHint key, char const* value) {
    if (!view.impl->hwnd) return Status::Success;

    switch (key) {
        case StringHint::WindowTitle: {
            auto const title_arg = NewArgString(value);
            auto const status = StatusFromBool(SetWindowText(view.impl->hwnd, title_arg));
            FreeArgString(title_arg);
            return status;
        }
        case StringHint::ClassName:
        case StringHint::Count: break;
    }

    return Status::Success;
}

static RECT AdjustedWindowRect(View const& view, long x, long y, long width, long height) {
    auto const flags = WindowFlags(view);
    auto const ex_flags = WindowExFlags(view);

    RECT rect = {x, y, x + width, y + height};
    AdjustWindowRectEx(&rect, flags, FALSE, ex_flags);
    return rect;
}

f64 windowing::GetScaleFactor(View const& view) {
    return view.impl->scale_factor > 0.0 ? view.impl->scale_factor : ViewScaleFactor(view);
}

static Status SetWindowSize(View const& view, u32 width, u32 height) {
    if (!view.impl->hwnd) return Status::Success;

    auto const rect =
        AdjustedWindowRect(view, view.last_configure.x, view.last_configure.y, (long)width, (long)height);

    UINT const flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER | SWP_NOMOVE;

    return StatusFromBool(
        SetWindowPos(view.impl->hwnd, HWND_TOP, 0, 0, rect.right - rect.left, rect.bottom - rect.top, flags));
}

Status windowing::SetPositionHint(View& view, PositionHint hint, int x, int y) {
    constexpr int k_s16_min = SmallestRepresentableValue<s16>();
    constexpr int k_s16_max = LargestRepresentableValue<s16>();
    if (x <= k_s16_min || x > k_s16_max || y <= k_s16_min || y > k_s16_max) return Status::BadParameter;

    view.position_hints[ToInt(hint)].x = (s16)x;
    view.position_hints[ToInt(hint)].y = (s16)y;

    return Status::Success;
}

Status windowing::SetSizeHint(View& view, SizeHint hint, u32 width, u32 height) {
    auto const status = StoreSizeHint(view, hint, width, height);

    return (status == Status::Success && hint == SizeHint::Current) ? SetWindowSize(view, width, height)
                                                                    : status;
}

// =========================================================================================================
// Clipboard
// =========================================================================================================

Status windowing::SetAcceptsFileDrops(View& view, bool accepts_file_drops) {
    if (!view.impl->hwnd) return Status::Failure;

    DragAcceptFiles(view.impl->hwnd, accepts_file_drops);
    return Status::Success;
}

u32 windowing::GetNumClipboardTypes(View const& view, Clipboard clipboard) {
    return GetClipboardType(view, clipboard, 0) ? 1u : 0u;
}

char const* windowing::GetClipboardType(View const& view, Clipboard clipboard, u32 type_index) {
    if (type_index != 0) return nullptr;

    switch (clipboard) {
        case Clipboard::General: return IsClipboardFormatAvailable(CF_UNICODETEXT) ? "text/plain" : nullptr;
        case Clipboard::Drag: return view.impl->dropped_uri_list.size ? "text/uri-list" : nullptr;
    }

    return nullptr;
}

Status windowing::AcceptOffer(View& view, DataOfferEvent const& offer, u32 type_index) {
    if (type_index != 0) return Status::Unsupported;

    // The data is sent when the offer has been handled.
    if (offer.clipboard == Clipboard::Drag) {
        view.impl->drop_accepted = true;
        return Status::Success;
    }

    Event data_event;
    data_event.data = {
        .type = EventType::Data,
        .flags = 0,
        .time = MessageTimeSeconds(),
        .x = 0,
        .y = 0,
        .clipboard = Clipboard::General,
        .type_index = 0,
    };
    return DispatchEvent(view, data_event);
}

Span<u8 const> windowing::GetClipboard(View& view, Clipboard clipboard, u32 type_index) {
    auto& impl = *view.impl;

    if (clipboard == Clipboard::Drag) return type_index == 0 ? impl.dropped_uri_list : Span<u8 const> {};

    if (type_index > 0u || !IsClipboardFormatAvailable(CF_UNICODETEXT)) return {};

    // Try to open the clipboard several times since others may have locked it.
    constexpr u32 k_max_tries = 16;
    auto opened = false;
    for (auto _ : Range(k_max_tries)) {
        opened = !!OpenClipboard(impl.hwnd);
        if (opened) break;
        Sleep(0);
    }

    if (!opened) return {};

    auto const global_memory = GetClipboardData(CF_UNICODETEXT);
    auto const wide_string = global_memory ? (wchar_t*)GlobalLock(global_memory) : nullptr;
    if (!wide_string) {
        CloseClipboard();
        return {};
    }

    free(impl.clipboard.data);
    impl.clipboard = WideCharToUtf8(wide_string).ToByteSpan();

    GlobalUnlock(global_memory);
    CloseClipboard();

    return impl.clipboard;
}

Status windowing::SetClipboard(View& view, char const* type, Span<u8 const> data) {
    auto& impl = *view.impl;

    if (type && !NullTermStringsEqual(type, "text/plain")) return Status::Unsupported;

    if (auto const status = SetBlob(impl.clipboard, data); status != Status::Success) return status;

    if (!OpenClipboard(impl.hwnd)) return Status::UnknownError;

    // Removes the previous owner's data in every format and makes us the owner.
    if (!EmptyClipboard()) {
        CloseClipboard();
        return Status::UnknownError;
    }

    // Measure the string and allocate global memory for the clipboard.
    auto const string = (char const*)data.data;
    auto const wide_len = MultiByteToWideChar(CP_UTF8, 0, string, (int)data.size, nullptr, 0);
    auto const global_memory = GlobalAlloc(GMEM_MOVEABLE, (usize)(wide_len + 1) * sizeof(wchar_t));
    if (!global_memory) {
        CloseClipboard();
        return Status::UnknownError;
    }

    auto const wide_string = (wchar_t*)GlobalLock(global_memory);
    if (!wide_string) {
        GlobalFree(global_memory);
        CloseClipboard();
        return Status::UnknownError;
    }

    // Convert the string into the global memory and set it as the clipboard data.
    MultiByteToWideChar(CP_UTF8, 0, string, (int)data.size, wide_string, wide_len);
    wide_string[wide_len] = 0;
    GlobalUnlock(global_memory);

    // The system owns the memory only if this succeeds.
    auto const status = StatusFromBool(!!SetClipboardData(CF_UNICODETEXT, global_memory));
    if (status != Status::Success) GlobalFree(global_memory);
    CloseClipboard();
    return status;
}

Status windowing::Paste(View& view) {
    Event offer_event;
    offer_event.offer = {
        .type = EventType::DataOffer,
        .flags = 0,
        .time = MessageTimeSeconds(),
        .x = 0,
        .y = 0,
        .clipboard = Clipboard::General,
    };
    return DispatchEvent(view, offer_event);
}

// =========================================================================================================
// Cursor
// =========================================================================================================

Status windowing::SetCursor(View& view, CursorType cursor) {
    auto& impl = *view.impl;

    auto const cursor_id = ({
        TCHAR const* id = nullptr;
        switch (cursor) {
            case CursorType::Arrow: id = IDC_ARROW; break;
            case CursorType::Caret: id = IDC_IBEAM; break;
            case CursorType::Crosshair: id = IDC_CROSS; break;
            case CursorType::Hand: id = IDC_HAND; break;
            case CursorType::No: id = IDC_NO; break;
            case CursorType::LeftRight: id = IDC_SIZEWE; break;
            case CursorType::UpDown: id = IDC_SIZENS; break;
            case CursorType::UpLeftDownRight: id = IDC_SIZENWSE; break;
            case CursorType::UpRightDownLeft: id = IDC_SIZENESW; break;
            case CursorType::AllScroll: id = IDC_SIZEALL; break;
            case CursorType::Count: break;
        }
        id;
    });
    if (!cursor_id) return Status::BadParameter;

    auto const cursor_handle = LoadCursor(nullptr, cursor_id);
    if (!cursor_handle) return Status::Failure;

    impl.cursor = cursor_handle;
    if (impl.mouse_tracked) ::SetCursor(cursor_handle);

    return Status::Success;
}

// =========================================================================================================
// Window creation, used by the backends
// =========================================================================================================

static PIXELFORMATDESCRIPTOR PixelFormatDescriptor(Hints const& hints) {
    auto const rgb_bits = hints[ToInt(ViewHint::RedBits)] + hints[ToInt(ViewHint::GreenBits)] +
                          hints[ToInt(ViewHint::BlueBits)];

    DWORD const double_buffer_flags = hints[ToInt(ViewHint::DoubleBuffer)] ? PFD_DOUBLEBUFFER : 0u;

    PIXELFORMATDESCRIPTOR descriptor {};
    descriptor.nSize = sizeof(descriptor);
    descriptor.nVersion = 1;
    descriptor.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | double_buffer_flags;
    descriptor.iPixelType = PFD_TYPE_RGBA;
    descriptor.cColorBits = (BYTE)rgb_bits;
    descriptor.cRedBits = (BYTE)hints[ToInt(ViewHint::RedBits)];
    descriptor.cGreenBits = (BYTE)hints[ToInt(ViewHint::GreenBits)];
    descriptor.cBlueBits = (BYTE)hints[ToInt(ViewHint::BlueBits)];
    descriptor.cAlphaBits = (BYTE)hints[ToInt(ViewHint::AlphaBits)];
    descriptor.cDepthBits = (BYTE)hints[ToInt(ViewHint::DepthBits)];
    descriptor.cStencilBits = (BYTE)hints[ToInt(ViewHint::StencilBits)];
    descriptor.iLayerType = PFD_MAIN_PLANE;
    return descriptor;
}

Point windowing::GetAncestorCenter(View const&) {
    RECT rect = {0, 0, 0, 0};
    GetWindowRect(GetDesktopWindow(), &rect);

    return {
        .x = (s16)(rect.left + ((rect.right - rect.left) / 2)),
        .y = (s16)(rect.top + ((rect.bottom - rect.top) / 2)),
    };
}

[[nodiscard]] static Status CreateViewWindow(View& view, char const* title, HWND& hwnd, HDC& hdc) {
    auto const class_name = view.strings[ToInt(StringHint::ClassName)];

    // The meaning of "parent" depends on the window type (WS_CHILD).
    auto const parent = view.parent;

    // Calculate the initial window rectangle.
    auto const window_flags = WindowFlags(view);
    auto const window_ex_flags = WindowExFlags(view);
    auto const size = GetInitialSize(view);
    auto const position = GetInitialPosition(view, size);
    RECT window_rect = {
        (long)position.x,
        (long)position.y,
        (long)position.x + size.width,
        (long)position.y + size.height,
    };
    AdjustWindowRectEx(&window_rect, window_flags, FALSE, window_ex_flags);

    auto const class_name_arg = NewArgString(class_name);
    auto const title_arg = NewArgString(title);

    // Create the window and get the drawing context.
    hwnd = CreateWindowEx(window_ex_flags,
                          class_name_arg,
                          title_arg,
                          window_flags,
                          window_rect.left,
                          window_rect.top,
                          window_rect.right - window_rect.left,
                          window_rect.bottom - window_rect.top,
                          (HWND)parent,
                          nullptr,
                          ModuleContainingThisCode(),
                          nullptr);
    FreeArgString(title_arg);
    FreeArgString(class_name_arg);
    if (!hwnd) return Status::RealizeFailed;

    SetWindowPos(view.impl->hwnd,
                 HWND_TOP,
                 window_rect.left,
                 window_rect.top,
                 window_rect.right - window_rect.left,
                 window_rect.bottom - window_rect.top,
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER);

    if (!(hdc = GetDC(hwnd))) {
        DestroyWindow(hwnd);
        hwnd = nullptr;
        return Status::RealizeFailed;
    }

    return Status::Success;
}

[[nodiscard]] static Status ConfigureViewWindow(View& view) {
    auto& impl = *view.impl;
    if (auto const status = CreateViewWindow(view, "Floe", impl.hwnd, impl.hdc); status != Status::Success)
        return status;

    impl.pixel_format_descriptor = PixelFormatDescriptor(view.hints);
    impl.pixel_format_id = ChoosePixelFormat(impl.hdc, &impl.pixel_format_descriptor);

    if (!SetPixelFormat(impl.hdc, impl.pixel_format_id, &impl.pixel_format_descriptor)) {
        ReleaseDC(impl.hwnd, impl.hdc);
        DestroyWindow(impl.hwnd);
        impl.hwnd = nullptr;
        impl.hdc = nullptr;
        return Status::SetFormatFailed;
    }

    return Status::Success;
}

[[nodiscard]] static Status EnterPaint(View& view, ExposeEvent const* expose) {
    return expose ? StatusFromBool(!!BeginPaint(view.impl->hwnd, &view.impl->paint)) : Status::Success;
}

[[nodiscard]] static Status LeavePaint(View& view, ExposeEvent const* expose) {
    if (expose) EndPaint(view.impl->hwnd, &view.impl->paint);

    return Status::Success;
}

// =========================================================================================================
// Keyboard hook, which makes keyboard input work inside plugin hosts
// =========================================================================================================

static bool PassesKeyboardEventFilter(View& view, Event const& event) {
    auto const filter = view.impl->keyboard_event_filter;
    return !filter || filter(view, event);
}

// Returns true if the message was consumed.
static bool HandleHookMessage(View& view, MSG const& message, int code, WPARAM w_param) {
    if (code != HC_ACTION || w_param != PM_REMOVE || !message.hwnd) return false;

    Event event {};

    switch (message.message) {
        case WM_CHAR:
        case WM_SYSCHAR:
            // The first half of a surrogate pair is left for the window procedure, which ignores it too.
            if (!InitCharEvent(event, view, message.wParam, message.lParam)) return false;
            if (PassesKeyboardEventFilter(view, event)) {
                view.impl->pending_high_surrogate = 0;
                DispatchEvent(view, event);
                return true;
            }
            return false;

        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP: {
            auto used = false;

            // TODO: can we get the real CHAR event here rather than a made-up example
            event.type = EventType::Text;
            event.text.character = 'a';
            event.text.string[0] = 'a';
            if (PassesKeyboardEventFilter(view, event)) {
                // Adds a WM_CHAR message to the queue if the key produces text.
                TranslateMessage(&message);

                // We check if text was produced (removing the events as we do the check).
                MSG peeked {};
                if (PeekMessage(&peeked, message.hwnd, WM_CHAR, WM_DEADCHAR, PM_REMOVE) ||
                    PeekMessage(&peeked, message.hwnd, WM_SYSCHAR, WM_SYSDEADCHAR, PM_REMOVE)) {
                    used = true;
                }
            }

            InitKeyEvent(event.key,
                         view,
                         message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN,
                         message.wParam,
                         message.lParam);
            if (PassesKeyboardEventFilter(view, event)) {
                DispatchEvent(view, event);
                return true;
            }

            return used;
        }
    }

    return false;
}

static LRESULT CALLBACK KeyboardHookProc(int code, WPARAM w_param, LPARAM l_param) {
    auto const message = (MSG*)l_param;

    // Check that the window is actually one of ours.
    if (GetClassLongPtr(message->hwnd, GCL_CBWNDEXTRA) == (ULONG_PTR)k_window_extra_size &&
        GetWindowLongPtr(message->hwnd, k_window_magic_offset) == k_window_magic) {
        auto const view = (View*)GetWindowLongPtr(message->hwnd, GWLP_USERDATA);
        if (view && view->impl->wants_all_keyboard_events) {
            if (HandleHookMessage(*view, *message, code, w_param)) {
                // Scrub the message so no one else gets it.
                *message = {};
                message->message = WM_USER;
                return 0;
            }
        }
    }

    return CallNextHookEx(nullptr, code, w_param, l_param);
}

static void RemoveKeyboardHook(View& view) {
    if (view.impl->keyboard_hook) {
        UnhookWindowsHookEx(view.impl->keyboard_hook);
        view.impl->keyboard_hook = nullptr;
    }
}

static Status InstallKeyboardHook(View& view) {
    if (view.impl->keyboard_hook) return Status::Success;

    HMODULE module = nullptr;
    if (!GetModuleHandleEx(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCTSTR)(void*)KeyboardHookProc,
                           &module)) {
        module = GetModuleHandle(nullptr);
    }

    if (!module) return Status::Failure;

    view.impl->keyboard_hook =
        SetWindowsHookEx(WH_GETMESSAGE, KeyboardHookProc, module, GetCurrentThreadId());

    return view.impl->keyboard_hook ? Status::Success : Status::Failure;
}

Status
windowing::SetWantsAllKeyboardEvents(View& view, bool wants_events, KeyboardEventFilter filter_function) {
    view.impl->wants_all_keyboard_events = wants_events;
    view.impl->keyboard_event_filter = filter_function;

    if (wants_events) {
        auto const hwnd = view.impl->hwnd;
        if (GetFocus() != hwnd) view.impl->last_focus = SetFocus(hwnd);
        return InstallKeyboardHook(view);
    }

    // Restore the previous focus.
    if (view.impl->last_focus) {
        SetFocus(view.impl->last_focus);
        view.impl->last_focus = nullptr;
    }
    RemoveKeyboardHook(view);
    return Status::Success;
}

// =========================================================================================================
// Stub backend
// =========================================================================================================

static Status StubBackendConfigure(View& view) { return ConfigureViewWindow(view); }

static Status StubBackendEnter(View& view, ExposeEvent const* expose) { return EnterPaint(view, expose); }

static Status StubBackendLeave(View& view, ExposeEvent const* expose) { return LeavePaint(view, expose); }

Backend const& windowing::StubBackend() {
    static constexpr Backend k_backend {
        .configure = StubBackendConfigure,
        .create = StubCreate,
        .destroy = StubDestroy,
        .enter = StubBackendEnter,
        .leave = StubBackendLeave,
    };

    return k_backend;
}
