// Copyright 2011-2026 David Robillard <d@drobilla.net>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).

// Our build trims windows.h, but we need the clipboard API and the GMEM_ flags.
#undef NOCLIPBOARD
#undef NOMEMMGR

#include <windows.h>
//
#include <ole2.h>
#include <shellapi.h>
#include <windowsx.h>

#include "base/os/undef_windows_macros.h"
//

#include "windowing_internal.hpp"

using namespace windowing;

class DropTarget;

struct windowing::ViewInternals {
    HWND hwnd;
    HCURSOR cursor;
    PAINTSTRUCT paint;
    DropTarget* drop_target; // null if we're not accepting drops, or if OLE is unavailable
    DWORD drop_target_thread_id;
    HDROP dragged_files; // null if there's no drag, or we couldn't get them
    bool drag_offered; // the handler has been sent an offer, so it needs a DragEnd
    bool drag_accepted;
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

static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param);

static void RemoveKeyboardHook(View& view);

static void RevokeDropTarget(View& view);

// For class names and window titles.
using ScratchArena = ArenaStartingFixed<Kb(1)>;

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

static wchar_t const* WideViewString(View const& view, StringHint key, Arena& arena) {
    return WidenAllocNullTerm(arena, view.strings[ToInt(key)]).Value().data;
}

static bool RegisterWindowClass(View const& view) {
    ScratchArena scratch_arena {Malloc::Instance()};
    auto const name = WideViewString(view, StringHint::ClassName, scratch_arena);
    auto const module = ModuleContainingThisCode();

    WNDCLASSEX window_class {};
    if (GetClassInfoEx(module, name, &window_class)) return true; // Already registered.

    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = WindowProc;
    window_class.cbWndExtra = k_window_extra_size;
    window_class.hInstance = module;
    window_class.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    window_class.hCursor = LoadCursor(nullptr, IDC_ARROW);
    window_class.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    window_class.lpszClassName = name;

    return !!RegisterClassEx(&window_class);
}

static u32 WindowFlags(View const& view) {
    u32 const common_flags = WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    if (view.parent) return common_flags | WS_CHILD;

    u32 const type_flags = WS_POPUPWINDOW | WS_CAPTION | WS_MINIMIZEBOX;

    u32 const size_flags = view.resizable ? (WS_SIZEBOX | WS_MAXIMIZEBOX) : 0u;

    return common_flags | type_flags | size_flags;
}

static u32 WindowExFlags(View const& view) {
    return WS_EX_NOINHERITLAYOUT | (view.parent ? 0u : WS_EX_APPWINDOW);
}

void windowing::InitApplication() {
    auto const user32 = LoadLibraryEx(TEXT("user32.dll"), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!user32) return;

    auto const set_process_dpi_aware =
        (SetProcessDpiAwareFunction)(void*)GetProcAddress(user32, "SetProcessDPIAware");
    if (set_process_dpi_aware) set_process_dpi_aware();

    FreeLibrary(user32);
}

ViewInternals* windowing::InitViewInternals() { return Malloc::Instance().New<ViewInternals>(); }

Status windowing::Realize(View& view) {
    auto& impl = *view.impl;

    if (impl.hwnd) return Status::Failure;

    if (auto const status = PreRealize(view); status != Status::Success) return status;

    if (!RegisterWindowClass(view)) return Status::RegistrationFailed;

    // Configure and create the window.
    if (auto const status = view.graphics->configure(view); status != Status::Success) return status;
    if (auto const status = view.graphics->create(view); status != Status::Success) return status;

    UpdateWindowTitle(view);

    impl.cursor = LoadCursor(nullptr, IDC_ARROW);

    SetWindowLongPtr(impl.hwnd, GWLP_USERDATA, (LONG_PTR)&view);
    SetWindowLongPtr(impl.hwnd, k_window_magic_offset, k_window_magic);

    return DispatchSimpleEvent(view, EventType::Realize);
}

Status windowing::Unrealize(View& view) {
    auto& impl = *view.impl;
    if (!impl.hwnd) return Status::Failure;

    RevokeDropTarget(view);
    if (view.stage >= ViewStage::Realized) DispatchSimpleEvent(view, EventType::Unrealize);

    view.graphics->destroy(view);

    RemoveKeyboardHook(view);
    if (impl.last_focus) SetFocus(impl.last_focus);

    view.last_configure = {};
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

bool windowing::GetVisible(View const& view) { return VisibleWhenLastConfigured(view); }

void windowing::FreeViewInternals(View& view) {
    view.graphics->destroy(view);

    RemoveKeyboardHook(view);
    RevokeDropTarget(view);
    if (view.impl->hwnd) DestroyWindow(view.impl->hwnd);
    Malloc::Instance().Delete(view.impl);

    // This fails harmlessly if other views are still using the class.
    ScratchArena scratch_arena {Malloc::Instance()};
    UnregisterClass(WideViewString(view, StringHint::ClassName, scratch_arena), ModuleContainingThisCode());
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

static void DispatchDragOffer(View& view, POINT position) {
    auto& impl = *view.impl;
    impl.drag_accepted = false;
    impl.drag_offered = true;
    Event const event {
        .offer =
            {
                .type = EventType::DataOffer,
                .flags = 0,
                .time = MessageTimeSeconds(),
                .x = (f64)position.x,
                .y = (f64)position.y,
                .clipboard = Clipboard::Drag,
            },
    };
    DispatchEvent(view, event);
}

static void DispatchDragEndIfNeeded(View& view) {
    if (!view.impl->drag_offered) return;
    view.impl->drag_offered = false;
    DispatchSimpleEvent(view, EventType::DragEnd);
}

static void DispatchDroppedFiles(View& view, POINT position) {
    Event const event {
        .data =
            {
                .type = EventType::Data,
                .flags = 0,
                .time = MessageTimeSeconds(),
                .x = (f64)position.x,
                .y = (f64)position.y,
                .clipboard = Clipboard::Drag,
            },
    };
    DispatchEvent(view, event);
}

// The fallback for when we can't register a DropTarget. It only tells us about the drop.
static void HandleDropFilesMessage(View& view, HDROP drop) {
    view.impl->dragged_files = drop;
    DEFER {
        view.impl->dragged_files = nullptr;
        DragFinish(drop);
    };

    POINT position = {0, 0};
    DragQueryPoint(drop, &position);
    DispatchDroppedFiles(view, position);
}

// OLE calls these on the thread that registered it, while that thread is processing messages. Getting data
// from the source processes messages too, so the view can be unrealized during that: then m_view is null.
class DropTarget final : public IDropTarget {
  public:
    explicit DropTarget(View& view) : m_view(&view) {}

    void Detach() {
        if (m_view) ReleaseFiles();
        m_view = nullptr;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IDropTarget)) {
            *object = (IDropTarget*)this;
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_num_references); }

    ULONG STDMETHODCALLTYPE Release() override {
        auto const num_references = InterlockedDecrement(&m_num_references);
        if (!num_references) Malloc::Instance().Delete(this);
        return (ULONG)num_references;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data_object,
                                        DWORD,
                                        POINTL screen_position,
                                        DWORD* effect) override {
        AddRef();
        DEFER { Release(); };

        if (m_view) ReleaseFiles();
        auto format = k_format;
        m_has_files = data_object && data_object->QueryGetData(&format) == S_OK;
        if (m_has_files) GetFiles(*data_object);
        *effect = Offer(screen_position, *effect);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL screen_position, DWORD* effect) override {
        AddRef();
        DEFER { Release(); };

        *effect = Offer(screen_position, *effect);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override {
        AddRef();
        DEFER { Release(); };

        if (!m_view) return S_OK;
        DispatchDragEndIfNeeded(*m_view);
        if (m_view) ReleaseFiles();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data_object,
                                   DWORD,
                                   POINTL screen_position,
                                   DWORD* effect) override {
        AddRef();
        DEFER { Release(); };

        auto const can_copy = (*effect & DROPEFFECT_COPY) != 0;
        *effect = DROPEFFECT_NONE;
        if (!m_view) return S_OK;

        DispatchDragEndIfNeeded(*m_view);

        // Some sources, such as archive programs, only create the files when they're asked for them after the
        // drop.
        if (m_view && m_has_files && data_object && can_copy && m_view->impl->drag_accepted)
            GetFiles(*data_object);

        if (!m_view) return S_OK;
        if (can_copy && m_view->impl->drag_accepted && m_view->impl->dragged_files) {
            DispatchDroppedFiles(*m_view, ClientPosition(screen_position));
            *effect = DROPEFFECT_COPY;
        }
        if (m_view) ReleaseFiles();
        return S_OK;
    }

  private:
    static constexpr FORMATETC k_format {
        .cfFormat = CF_HDROP,
        .ptd = nullptr,
        .dwAspect = DVASPECT_CONTENT,
        .lindex = -1,
        .tymed = TYMED_HGLOBAL,
    };

    POINT ClientPosition(POINTL screen_position) const {
        POINT position {screen_position.x, screen_position.y};
        ScreenToClient(m_view->impl->hwnd, &position);
        return position;
    }

    DWORD Offer(POINTL screen_position, DWORD allowed_effects) {
        if (!m_view || !m_has_files) return DROPEFFECT_NONE;
        if (!(allowed_effects & DROPEFFECT_COPY)) {
            m_view->impl->drag_accepted = false;
            DispatchDragEndIfNeeded(*m_view);
            return DROPEFFECT_NONE;
        }
        DispatchDragOffer(*m_view, ClientPosition(screen_position));
        return (m_view && m_view->impl->drag_accepted) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    }

    void GetFiles(IDataObject& data_object) {
        auto format = k_format;
        STGMEDIUM medium {};
        if (FAILED(data_object.GetData(&format, &medium))) return;
        if (!m_view || medium.tymed != TYMED_HGLOBAL) {
            ReleaseStgMedium(&medium);
            return;
        }
        ReleaseFiles();
        m_medium = medium;
        m_view->impl->dragged_files = (HDROP)medium.hGlobal;
    }

    void ReleaseFiles() {
        m_view->impl->dragged_files = nullptr;
        if (m_medium.tymed != TYMED_NULL) ReleaseStgMedium(&m_medium);
        m_medium = {};
    }

    LONG m_num_references = 1;
    View* m_view;
    bool m_has_files {};
    STGMEDIUM m_medium {};
};

static bool RegisterDropTarget(View& view) {
    auto& impl = *view.impl;
    ASSERT(!impl.drop_target);

    // This fails if the host has set up this thread to be in COM's multithreaded apartment.
    if (FAILED(OleInitialize(nullptr))) return false;

    auto const target = Malloc::Instance().New<DropTarget>(view);
    if (FAILED(RegisterDragDrop(impl.hwnd, target))) {
        target->Detach();
        target->Release();
        OleUninitialize();
        return false;
    }

    impl.drop_target = target;
    impl.drop_target_thread_id = GetCurrentThreadId();
    return true;
}

static void RevokeDropTarget(View& view) {
    auto& impl = *view.impl;
    if (!impl.drop_target) return;

    DispatchDragEndIfNeeded(view);
    RevokeDragDrop(impl.hwnd);
    impl.drop_target->Detach();
    impl.drop_target->Release();
    impl.drop_target = nullptr;

    // It's per-thread, so if a host closes us on a different thread there's nothing that we can balance.
    if (GetCurrentThreadId() == impl.drop_target_thread_id) OleUninitialize();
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
        case WM_DROPFILES: HandleDropFilesMessage(view, (HDROP)w_param); return 0;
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

Status windowing::StartDisplayTimer(View&, uintptr) { return Status::Unsupported; }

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

Status windowing::UpdateWindowTitle(View& view) {
    if (!view.impl->hwnd) return Status::Success;

    ScratchArena scratch_arena {Malloc::Instance()};
    return StatusFromBool(
        SetWindowText(view.impl->hwnd, WideViewString(view, StringHint::WindowTitle, scratch_arena)));
}

static RECT AdjustedWindowRect(View const& view, long x, long y, long width, long height) {
    auto const flags = WindowFlags(view);
    auto const ex_flags = WindowExFlags(view);

    RECT rect = {x, y, x + width, y + height};
    AdjustWindowRectEx(&rect, flags, FALSE, ex_flags);
    return rect;
}

static Optional<f32> DpiForWindow(HWND hwnd) {
    using GetDpiForWindowFunc = UINT(WINAPI*)(HWND);
    static GetDpiForWindowFunc const get_dpi_for_window = ({
        auto const user32 = GetModuleHandleA("user32.dll");
        user32 ? (GetDpiForWindowFunc)(void*)GetProcAddress(user32, "GetDpiForWindow") : nullptr;
    });
    if (!get_dpi_for_window || !hwnd) return k_nullopt;
    // 0 for an invalid HWND.
    auto const dpi = get_dpi_for_window(hwnd);
    if (!dpi) return k_nullopt;
    return (f32)dpi;
}

static HWND WindowOrForegroundWindow(View const* view, NativeView parent_hint) {
    auto const window = WindowForDisplayQueries(view, parent_hint);
    return window ? (HWND)window : GetForegroundWindow();
}

// The DPI that Windows reports for a window depends on the window's DPI awareness: for a per-monitor aware
// window it's the DPI of the monitor it's on, for a system-aware window it's the system DPI and for an
// unaware window it's always 96. In every case it's the DPI of the pixels that the window's coordinates are
// in.
f32 windowing::GetPixelsPerInch(View const* view, NativeView parent_hint) {
    return DpiForWindow(WindowOrForegroundWindow(view, parent_hint)).ValueOr(USER_DEFAULT_SCREEN_DPI);
}

f64 windowing::GetScaleFactor(View const* view, NativeView parent_hint) {
    return (f64)GetPixelsPerInch(view, parent_hint) / USER_DEFAULT_SCREEN_DPI;
}

// The monitor is measured in the pixels of the window's coordinate space, so sizes of the two can be compared
// whatever the DPI awareness of the process.
Optional<Area> windowing::GetScreenSize(View const* view, NativeView parent_hint) {
    auto const to_area = [](s64 width, s64 height) -> Optional<Area> {
        if (width <= 0 || height <= 0) return k_nullopt;
        if (width > LargestRepresentableValue<u16>() || height > LargestRepresentableValue<u16>())
            return k_nullopt;
        return Area {.width = (u16)width, .height = (u16)height};
    };

    if (auto const hwnd = WindowOrForegroundWindow(view, parent_hint)) {
        auto const monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info {};
        info.cbSize = sizeof(MONITORINFO);
        if (GetMonitorInfoA(monitor, &info)) {
            auto const r = info.rcMonitor;
            if (auto const area = to_area(r.right - r.left, r.bottom - r.top)) return area;
        }
    }

    return to_area(GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
}

f64 windowing::GetDoubleClickTimeMs() {
    auto result = GetDoubleClickTime();
    if (result == 0) result = 300;
    return result;
}

static Status SetWindowSize(View const& view, u32 width, u32 height) {
    if (!view.impl->hwnd) return Status::Success;

    auto const rect =
        AdjustedWindowRect(view, view.last_configure.x, view.last_configure.y, (long)width, (long)height);

    UINT const flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER | SWP_NOMOVE;

    return StatusFromBool(
        SetWindowPos(view.impl->hwnd, HWND_TOP, 0, 0, rect.right - rect.left, rect.bottom - rect.top, flags));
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

    RevokeDropTarget(view);
    auto const use_drop_files_message = accepts_file_drops && !RegisterDropTarget(view);
    DragAcceptFiles(view.impl->hwnd, use_drop_files_message);
    return Status::Success;
}

Status windowing::AcceptOffer(View& view, DataOfferEvent const& offer) {
    switch (offer.clipboard) {
        case Clipboard::General: {
            Event const data_event {
                .data =
                    {
                        .type = EventType::Data,
                        .flags = 0,
                        .time = MessageTimeSeconds(),
                        .x = 0,
                        .y = 0,
                        .clipboard = Clipboard::General,
                    },
            };
            return DispatchEvent(view, data_event);
        }

        case Clipboard::Drag: view.impl->drag_accepted = true; return Status::Success;
    }

    return Status::BadParameter;
}

Optional<Span<String>> windowing::GetDraggedFiles(View& view, Arena& arena) {
    auto const drop = view.impl->dragged_files;
    if (!drop) return k_nullopt;

    auto const paths = arena.Alloc<String>(DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0));
    usize num_paths = 0;
    ArenaStartingFixed<2000> scratch_arena {Malloc::Instance()};
    for (auto const file_index : Range((UINT)paths.size)) {
        scratch_arena.Reset();
        auto const wide_path =
            scratch_arena.Alloc<wchar_t>((usize)DragQueryFileW(drop, file_index, nullptr, 0) + 1);
        auto const size = DragQueryFileW(drop, file_index, wide_path.data, (UINT)wide_path.size);
        if (!size) continue;
        if (auto const path = Narrow(arena, wide_path.SubSpan(0, size))) paths[num_paths++] = *path;
    }
    return paths.SubSpan(0, num_paths);
}

// Other programs can have the clipboard open, so this tries a few times.
static bool TryOpenClipboard(View const& view) {
    constexpr u32 k_max_tries = 16;
    for (auto _ : Range(k_max_tries)) {
        if (OpenClipboard(view.impl->hwnd)) return true;
        Sleep(0);
    }
    return false;
}

MutableString windowing::GetPastedText(View& view, Allocator& allocator) {
    if (!TryOpenClipboard(view)) return {};
    DEFER { CloseClipboard(); };

    auto const global_memory = GetClipboardData(CF_UNICODETEXT);
    if (!global_memory) return {};
    auto const wide_data = (wchar_t const*)GlobalLock(global_memory);
    if (!wide_data) return {};
    DEFER { GlobalUnlock(global_memory); };

    // It should be null-terminated, but that's up to the program that it came from.
    WString wide_text {wide_data, GlobalSize(global_memory) / sizeof(wchar_t)};
    if (auto const terminator = Find(wide_text, L'\0')) wide_text.size = *terminator;

    // Unlike Narrow(), this replaces invalid characters rather than failing.
    auto const size =
        WideCharToMultiByte(CP_UTF8, 0, wide_text.data, (int)wide_text.size, nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    auto const result = allocator.Alloc<char>((usize)size);
    WideCharToMultiByte(CP_UTF8, 0, wide_text.data, (int)wide_text.size, result.data, size, nullptr, nullptr);
    return result;
}

Status windowing::SetClipboardText(View& view, String text) {
    if (!TryOpenClipboard(view)) return Status::UnknownError;
    DEFER { CloseClipboard(); };

    // Removes the previous owner's data in every format and makes us the owner.
    if (!EmptyClipboard()) return Status::UnknownError;

    auto const wide_size = MultiByteToWideChar(CP_UTF8, 0, text.data, (int)text.size, nullptr, 0);

    // The clipboard needs this kind of memory, and the system owns it once SetClipboardData() succeeds.
    auto global_memory = GlobalAlloc(GMEM_MOVEABLE, (usize)(wide_size + 1) * sizeof(wchar_t));
    if (!global_memory) return Status::UnknownError;
    DEFER {
        if (global_memory) GlobalFree(global_memory);
    };

    auto const wide_text = (wchar_t*)GlobalLock(global_memory);
    if (!wide_text) return Status::UnknownError;
    MultiByteToWideChar(CP_UTF8, 0, text.data, (int)text.size, wide_text, wide_size);
    wide_text[wide_size] = 0;
    GlobalUnlock(global_memory);

    if (!SetClipboardData(CF_UNICODETEXT, global_memory)) return Status::UnknownError;
    global_memory = nullptr;
    return Status::Success;
}

Status windowing::Paste(View& view) {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return Status::Success;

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
// Window creation
// =========================================================================================================

Point windowing::GetAncestorCenter(View const&) {
    RECT rect = {0, 0, 0, 0};
    GetWindowRect(GetDesktopWindow(), &rect);

    return {
        .x = (s16)(rect.left + ((rect.right - rect.left) / 2)),
        .y = (s16)(rect.top + ((rect.bottom - rect.top) / 2)),
    };
}

[[nodiscard]] static Status CreateViewWindow(View& view) {
    auto& hwnd = view.impl->hwnd;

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

    ScratchArena scratch_arena {Malloc::Instance()};

    hwnd = CreateWindowEx(window_ex_flags,
                          WideViewString(view, StringHint::ClassName, scratch_arena),
                          TEXT("Floe"),
                          window_flags,
                          window_rect.left,
                          window_rect.top,
                          window_rect.right - window_rect.left,
                          window_rect.bottom - window_rect.top,
                          (HWND)parent,
                          nullptr,
                          ModuleContainingThisCode(),
                          nullptr);
    if (!hwnd) return Status::RealizeFailed;

    SetWindowPos(hwnd,
                 HWND_TOP,
                 window_rect.left,
                 window_rect.top,
                 window_rect.right - window_rect.left,
                 window_rect.bottom - window_rect.top,
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER);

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

    view.impl->keyboard_hook =
        SetWindowsHookEx(WH_GETMESSAGE, KeyboardHookProc, ModuleContainingThisCode(), GetCurrentThreadId());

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
// Graphics context
// =========================================================================================================

GraphicsContextFunctions const* windowing::FunctionsForGraphicsContext(GraphicsContext context) {
    static constexpr GraphicsContextFunctions k_none {
        .configure = CreateViewWindow,
        .create = NoOpCreate,
        .destroy = NoOpDestroy,
        .enter = EnterPaint,
        .leave = LeavePaint,
    };

    switch (context) {
        case GraphicsContext::None: return &k_none;
        case GraphicsContext::OpenGl: return nullptr;
    }
    return nullptr;
}
