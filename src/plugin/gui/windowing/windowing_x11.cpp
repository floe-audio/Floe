// Copyright 2011-2012 Ben Loftis, Harrison Consoles
// Copyright 2011-2026 David Robillard <d@drobilla.net>
// Copyright 2013 Robin Gareus <robin@gareus.org>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).

#include <stdlib.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

#include "base/testing/test_framework.hpp"

#include "windowing_internal.hpp"

// Xlib's KeyCode and Font collide with ours.
#define KeyCode XKeyCode
#define Font    XFont
#include <GL/glx.h>
#include <X11/X.h>
#include <X11/Xatom.h>
#include <X11/Xcursor/Xcursor.h>
#include <X11/Xlib.h>
#include <X11/Xresource.h>
#include <X11/Xutil.h>
#include <X11/extensions/sync.h>
#include <X11/extensions/syncconst.h>
#include <X11/keysym.h>
#undef KeyCode
#undef Font

// X11 defines macros with names that collide with the windowing API, so we keep their values under other
// names.
constexpr auto k_x11_none = None;
constexpr auto k_x11_success = Success;
constexpr auto k_x11_expose = Expose;
constexpr auto k_x11_key_press = KeyPress;
constexpr auto k_x11_key_release = KeyRelease;
constexpr auto k_x11_button_press = ButtonPress;
constexpr auto k_x11_button_release = ButtonRelease;
constexpr auto k_x11_focus_in = FocusIn;
constexpr auto k_x11_focus_out = FocusOut;
#include "undef_x11_macros.h"

using namespace windowing;

struct X11Atoms {
    Atom clipboard;
    Atom utf8_string;
    Atom wm_client_machine;
    Atom wm_protocols;
    Atom wm_delete_window;
    Atom xembed_info;
    Atom client_msg;
    Atom net_close_window;
    Atom net_wm_name;
    Atom net_wm_pid;
    Atom net_wm_ping;
    Atom net_wm_state;
    Atom net_wm_state_above;
    Atom net_wm_state_below;
    Atom net_wm_state_demands_attention;
    Atom net_wm_state_fullscreen;
    Atom net_wm_state_hidden;
    Atom net_wm_state_maximized_horz;
    Atom net_wm_state_maximized_vert;
    Atom net_wm_state_modal;
    Atom net_wm_window_type;
    Atom net_wm_window_type_normal;
    Atom targets;
    Atom text_plain;
    Atom text_plain_utf8;
    Atom text_uri_list;
    Atom xdnd_action_copy;
    Atom xdnd_aware;
    Atom xdnd_drop;
    Atom xdnd_enter;
    Atom xdnd_finished;
    Atom xdnd_leave;
    Atom xdnd_position;
    Atom xdnd_selection;
    Atom xdnd_status;
    Atom xdnd_type_list;
};

struct X11Timer {
    XID alarm;
    uintptr id;
};

struct X11Clipboard {
    Atom selection;
    Atom property;
    Window source;
    Atom* formats;
    char** format_strings;
    usize num_formats;
    u32 accepted_format_index;
    Atom accepted_format;
    Span<u8> data; // allocated with malloc
};

struct GlxSurface {
    GLXFBConfig fb_config;
    GLXContext context;
};

struct windowing::ViewInternals {
    Display* display;
    X11Atoms atoms;
    XIM xim;
    f64 scale_factor;
    BoundedArray<X11Timer, 16> timers;
    XID server_time_counter;
    int sync_event_base;
    bool sync_supported;
    bool dispatching_events;
    XVisualInfo* visual_info;
    Window window;
    Colormap colormap;
    XIC xic;
    GlxSurface surface; // only set if it's the backend
    Event pending_configure;
    Event pending_expose;
    X11Clipboard clipboard;
    X11Clipboard drag;
    f64 drag_x; // view-relative
    f64 drag_y;
    int screen;
    CursorType cursor;
    bool mapped;
};

constexpr u32 k_no_accepted_format = LargestRepresentableValue<u32>();

struct CursorNames {
    char const* name;
    char const* traditional_name; // from the original X11 set, for minimal cursor themes
};

constexpr Array<CursorNames, ToInt(CursorType::Count)> k_cursor_names = {
    CursorNames {"default", "left_ptr"}, // Arrow
    CursorNames {"text", "xterm"}, // Caret
    CursorNames {"crosshair", "crosshair"}, // Crosshair
    CursorNames {"pointer", "hand2"}, // Hand
    CursorNames {"not-allowed", "X_cursor"}, // No
    CursorNames {"sb_h_double_arrow", "sb_h_double_arrow"}, // LeftRight
    CursorNames {"sb_v_double_arrow", "sb_v_double_arrow"}, // UpDown
    CursorNames {"size_fdiag", "bottom_right_corner"}, // UpLeftDownRight
    CursorNames {"size_bdiag", "bottom_left_corner"}, // UpRightDownLeft
    CursorNames {"all-scroll", "fleur"}, // AllScroll
};

// Careful, Xlib returns are wildly inconsistent, often undocumented, and sometimes even use misleading types
// (for example, a Status that is actually used as a boolean). The only way to know for a given function is to
// read the source. For the most part, though, being a remote display protocol, errors are handled
// asynchronously and return values mean nothing.
static Status StatusFromXlibReturnCode(int return_code) {
    return return_code ? Status::Success : Status::UnknownError;
}

static void InitXSync(ViewInternals& impl) {
    auto sync_major = 0;
    auto sync_minor = 0;
    auto error_base = 0;
    XSyncSystemCounter* counters = nullptr;
    auto num_counters = 0;

    if (XSyncQueryExtension(impl.display, &impl.sync_event_base, &error_base) &&
        XSyncInitialize(impl.display, &sync_major, &sync_minor) &&
        (counters = XSyncListSystemCounters(impl.display, &num_counters))) {
        for (auto const counter_index : Range(num_counters)) {
            if (NullTermStringsEqual(counters[counter_index].name, "SERVERTIME")) {
                impl.server_time_counter = counters[counter_index].counter;
                impl.sync_supported = true;
                break;
            }
        }

        XSyncFreeSystemCounterList(counters);
    }
}

static f64 DisplayScaleFactor(Display* display) {
    auto dpi = 96.0;
    auto const resource_manager_string = XResourceManagerString(display);
    if (resource_manager_string) {
        auto const database = XrmGetStringDatabase(resource_manager_string);
        if (database) {
            XrmValue value {.size = 0, .addr = nullptr};
            char* type = nullptr;
            if (XrmGetResource(database, "Xft.dpi", "Xft.Dpi", &type, &value)) {
                if (!type || NullTermStringsEqual(type, "String")) {
                    auto const xft_dpi = ParseFloat(FromNullTerminated(value.addr));
                    if (xft_dpi && *xft_dpi > 0.0) dpi = *xft_dpi;
                }
            }

            XrmDestroyDatabase(database);
        }
    }

    return dpi / 96.0;
}

void windowing::InitApplication() {}

ViewInternals* windowing::InitViewInternals() {
    auto const display = XOpenDisplay(nullptr);
    if (!display) return nullptr;

    auto const impl = Malloc::Instance().New<ViewInternals>();
    impl->display = display;
    impl->scale_factor = DisplayScaleFactor(display);

    impl->atoms.clipboard = XInternAtom(display, "CLIPBOARD", False);
    impl->atoms.utf8_string = XInternAtom(display, "UTF8_STRING", False);
    impl->atoms.wm_client_machine = XInternAtom(display, "WM_CLIENT_MACHINE", False);
    impl->atoms.wm_protocols = XInternAtom(display, "WM_PROTOCOLS", False);
    impl->atoms.wm_delete_window = XInternAtom(display, "WM_DELETE_WINDOW", False);
    impl->atoms.xembed_info = XInternAtom(display, "_XEMBED_INFO", False);
    impl->atoms.client_msg = XInternAtom(display, "_FLOE_CLIENT_MSG", False);
    impl->atoms.net_close_window = XInternAtom(display, "_NET_CLOSE_WINDOW", False);
    impl->atoms.net_wm_name = XInternAtom(display, "_NET_WM_NAME", False);
    impl->atoms.net_wm_pid = XInternAtom(display, "_NET_WM_PID", False);
    impl->atoms.net_wm_ping = XInternAtom(display, "_NET_WM_PING", False);
    impl->atoms.net_wm_state = XInternAtom(display, "_NET_WM_STATE", False);
    impl->atoms.net_wm_state_above = XInternAtom(display, "_NET_WM_STATE_ABOVE", False);
    impl->atoms.net_wm_state_below = XInternAtom(display, "_NET_WM_STATE_BELOW", False);
    impl->atoms.net_wm_state_demands_attention =
        XInternAtom(display, "_NET_WM_STATE_DEMANDS_ATTENTION", False);
    impl->atoms.net_wm_state_fullscreen = XInternAtom(display, "_NET_WM_STATE_FULLSCREEN", False);
    impl->atoms.net_wm_state_hidden = XInternAtom(display, "_NET_WM_STATE_HIDDEN", False);
    impl->atoms.net_wm_state_maximized_horz = XInternAtom(display, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
    impl->atoms.net_wm_state_maximized_vert = XInternAtom(display, "_NET_WM_STATE_MAXIMIZED_VERT", False);
    impl->atoms.net_wm_state_modal = XInternAtom(display, "_NET_WM_STATE_MODAL", False);
    impl->atoms.net_wm_window_type = XInternAtom(display, "_NET_WM_WINDOW_TYPE", False);
    impl->atoms.net_wm_window_type_normal = XInternAtom(display, "_NET_WM_WINDOW_TYPE_NORMAL", False);
    impl->atoms.targets = XInternAtom(display, "TARGETS", False);
    impl->atoms.text_plain = XInternAtom(display, "text/plain", False);
    impl->atoms.text_plain_utf8 = XInternAtom(display, "text/plain;charset=utf-8", False);
    impl->atoms.text_uri_list = XInternAtom(display, "text/uri-list", False);
    impl->atoms.xdnd_action_copy = XInternAtom(display, "XdndActionCopy", False);
    impl->atoms.xdnd_aware = XInternAtom(display, "XdndAware", False);
    impl->atoms.xdnd_drop = XInternAtom(display, "XdndDrop", False);
    impl->atoms.xdnd_enter = XInternAtom(display, "XdndEnter", False);
    impl->atoms.xdnd_finished = XInternAtom(display, "XdndFinished", False);
    impl->atoms.xdnd_leave = XInternAtom(display, "XdndLeave", False);
    impl->atoms.xdnd_position = XInternAtom(display, "XdndPosition", False);
    impl->atoms.xdnd_selection = XInternAtom(display, "XdndSelection", False);
    impl->atoms.xdnd_status = XInternAtom(display, "XdndStatus", False);
    impl->atoms.xdnd_type_list = XInternAtom(display, "XdndTypeList", False);

    // Open the input method.
    XSetLocaleModifiers("");
    if (!(impl->xim = XOpenIM(display, nullptr, nullptr, nullptr))) {
        XSetLocaleModifiers("@im=");
        impl->xim = XOpenIM(display, nullptr, nullptr, nullptr);
    }

    XrmInitialize();
    InitXSync(*impl);
    XFlush(display);

    impl->clipboard.selection = impl->atoms.clipboard;
    impl->clipboard.property = XA_PRIMARY;
    impl->drag.selection = impl->atoms.xdnd_selection;
    impl->drag.property = impl->atoms.xdnd_selection;

    impl->cursor = CursorType::Arrow;

    return impl;
}

void* windowing::GetNativeDisplay(View const& view) { return view.impl->display; }

static Status PollX11Socket(View const& view, f64 timeout) {
    if (XPending(view.impl->display) > 0) return Status::Success;

    auto const fd = ConnectionNumber(view.impl->display);
    auto const nfds = fd + 1;
    auto ret = 0;
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(fd, &fds);

    if (timeout < 0.0) {
        ret = select(nfds, &fds, nullptr, nullptr, nullptr);
    } else {
        auto const sec = (long)timeout;
        auto const usec = (long)((timeout - (f64)sec) * 1e6);
        timeval tv {.tv_sec = sec, .tv_usec = usec};
        ret = select(nfds, &fds, nullptr, nullptr, &tv);
    }

    return ret < 0 ? Status::UnknownError : Status::Success;
}

static Status UpdateSizeHints(View const& view) {
    if (!view.impl->window) return Status::Success;

    auto const display = view.impl->display;
    XSizeHints size_hints {};

    if (!view.hints[ToInt(ViewHint::Resizable)]) {
        auto size = view.size_hints[ToInt(SizeHint::Current)];
        if (view.last_configure.type == EventType::Configure) {
            size.width = view.last_configure.width;
            size.height = view.last_configure.height;
        }
        if (!IsValidSize(size.width, size.height)) size = view.size_hints[ToInt(SizeHint::Default)];

        size_hints.flags = PBaseSize | PMinSize | PMaxSize;
        size_hints.base_width = (int)size.width;
        size_hints.base_height = (int)size.height;
        size_hints.min_width = (int)size.width;
        size_hints.min_height = (int)size.height;
        size_hints.max_width = (int)size.width;
        size_hints.max_height = (int)size.height;
    } else {
        // Avoid setting PBaseSize for top level views to avoid window manager bugs.
        auto const default_size = view.size_hints[ToInt(SizeHint::Default)];
        if (IsValidArea(default_size) && view.parent) {
            size_hints.flags |= PBaseSize;
            size_hints.base_width = default_size.width;
            size_hints.base_height = default_size.height;
        }

        auto const min_size = view.size_hints[ToInt(SizeHint::Min)];
        if (IsValidArea(min_size)) {
            size_hints.flags |= PMinSize;
            size_hints.min_width = min_size.width;
            size_hints.min_height = min_size.height;
        }

        auto const max_size = view.size_hints[ToInt(SizeHint::Max)];
        if (IsValidArea(max_size)) {
            size_hints.flags |= PMaxSize;
            size_hints.max_width = max_size.width;
            size_hints.max_height = max_size.height;
        }

        auto const fixed_aspect = view.size_hints[ToInt(SizeHint::FixedAspect)];
        if (IsValidArea(fixed_aspect)) {
            size_hints.flags |= PAspect;
            size_hints.min_aspect.x = fixed_aspect.width;
            size_hints.min_aspect.y = fixed_aspect.height;
            size_hints.max_aspect.x = fixed_aspect.width;
            size_hints.max_aspect.y = fixed_aspect.height;
        }
    }

    XSetWMNormalHints(display, view.impl->window, &size_hints);
    return Status::Success;
}

static Status DefineCursor(View const& view, CursorType cursor_type) {
    auto& impl = *view.impl;
    auto const display = view.impl->display;

    auto theme = (char const*)XcursorGetTheme(display);
    // If that fails (like on Linux Mint 21.1), "default" usually works.
    if (!theme) theme = "default";

    auto const size = XcursorGetDefaultSize(display);
    auto const& names = k_cursor_names[ToInt(cursor_type)];
    auto image = XcursorLibraryLoadImage(names.name, theme, size);
    if (!image) image = XcursorLibraryLoadImage(names.traditional_name, theme, size);
    if (!image) return Status::BadParameter;

    auto const cursor = XcursorImageLoadCursor(display, image);
    XcursorImageDestroy(image);
    if (!cursor) return Status::UnknownError;

    XDefineCursor(display, impl.window, cursor);
    XFreeCursor(display, cursor);
    return Status::Success;
}

static void ClearClipboard(X11Clipboard& board) {
    for (auto const format_index : Range(board.num_formats)) {
        free(board.format_strings[format_index]);
        board.format_strings[format_index] = nullptr;
    }

    board.source = k_x11_none;
    board.num_formats = 0;
    board.accepted_format_index = k_no_accepted_format;
    board.accepted_format = k_x11_none;
    board.data.size = 0;
}

Point windowing::GetAncestorCenter(View const& view) {
    auto const display = view.impl->display;
    auto const screen = view.impl->screen;
    XWindowAttributes ancestor_attributes {};
    XGetWindowAttributes(display, RootWindow(display, screen), &ancestor_attributes);

    return {
        .x = (s16)(ancestor_attributes.x + (ancestor_attributes.width / 2)),
        .y = (s16)(ancestor_attributes.y + (ancestor_attributes.height / 2)),
    };
}

Status windowing::Realize(View& view) {
    auto& impl = *view.impl;
    auto const& atoms = view.impl->atoms;
    auto const display = view.impl->display;
    auto const screen = DefaultScreen(display);
    auto const root = RootWindow(display, screen);
    auto const parent = view.parent ? (Window)view.parent : root;
    XSetWindowAttributes attributes {};

    // Ensure that we're unrealized. If our window was destroyed by someone else, we still need to be.
    if (impl.window || view.stage != ViewStage::Allocated) return Status::Failure;

    if (auto const status = PreRealize(view); status != Status::Success) return status;

    // Configure the backend to get the visual info.
    impl.screen = screen;
    if (auto const status = view.backend->configure(view); status != Status::Success || !impl.visual_info) {
        view.backend->destroy(view);
        return status != Status::Success ? status : Status::BackendFailed;
    }

    impl.colormap = XCreateColormap(display, parent, impl.visual_info->visual, AllocNone);
    attributes.colormap = impl.colormap;

    attributes.event_mask |= ButtonPressMask;
    attributes.event_mask |= ButtonReleaseMask;
    attributes.event_mask |= EnterWindowMask;
    attributes.event_mask |= ExposureMask;
    attributes.event_mask |= FocusChangeMask;
    attributes.event_mask |= KeyPressMask;
    attributes.event_mask |= KeyReleaseMask;
    attributes.event_mask |= LeaveWindowMask;
    attributes.event_mask |= PointerMotionMask;
    attributes.event_mask |= PropertyChangeMask;
    attributes.event_mask |= StructureNotifyMask;
    attributes.event_mask |= VisibilityChangeMask;

    auto const initial_size = GetInitialSize(view);
    auto const initial_position = GetInitialPosition(view, initial_size);

    impl.window = XCreateWindow(display,
                                parent,
                                initial_position.x,
                                initial_position.y,
                                initial_size.width,
                                initial_size.height,
                                0,
                                impl.visual_info->depth,
                                InputOutput,
                                impl.visual_info->visual,
                                CWColormap | CWEventMask,
                                &attributes);

    // Create the backend drawing context/surface.
    if (auto const status = view.backend->create(view); status != Status::Success) {
        view.backend->destroy(view);
        XDestroyWindow(display, impl.window);
        impl.window = k_x11_none;
        XFreeColormap(display, impl.colormap);
        impl.colormap = k_x11_none;
        XFree(impl.visual_info);
        impl.visual_info = nullptr;
        return status;
    }

    auto const window_type = atoms.net_wm_window_type_normal;
    XChangeProperty(display,
                    impl.window,
                    atoms.net_wm_window_type,
                    XA_ATOM,
                    32,
                    PropModeReplace,
                    (u8 const*)&window_type,
                    1);

    ArenaStartingFixed<k_max_view_string_size * 2> scratch_arena {Malloc::Instance()};
    auto const class_name = NullTerminated(view.strings[ToInt(StringHint::ClassName)], scratch_arena);
    XClassHint class_hint {.res_name = class_name, .res_class = class_name};
    XSetClassHint(display, impl.window, &class_hint);
    UpdateWindowTitle(view);
    UpdateSizeHints(view);

    // Set PID and hostname so the window manager can access our process.
    char hostname[256] = {};
    auto const pid = (long)getpid();
    if (pid > 0 && !gethostname(hostname, sizeof(hostname))) {
        hostname[sizeof(hostname) - 1] = '\0';
        XChangeProperty(display,
                        impl.window,
                        atoms.wm_client_machine,
                        XA_STRING,
                        8,
                        PropModeReplace,
                        (u8 const*)hostname,
                        (int)NullTerminatedSize(hostname));

        XChangeProperty(display,
                        impl.window,
                        atoms.net_wm_pid,
                        XA_CARDINAL,
                        32,
                        PropModeReplace,
                        (u8 const*)&pid,
                        1);
    }

    // Embedded views don't take WM_DELETE_WINDOW.
    Atom protocols[] = {atoms.net_wm_ping, atoms.wm_delete_window};
    XSetWMProtocols(display, impl.window, protocols, (parent == root) ? 2 : 1);

    // Create the input context.
    if (view.impl->xim) {
        impl.xic = XCreateIC(view.impl->xim,
                             XNInputStyle,
                             XIMPreeditNothing | XIMStatusNothing,
                             XNClientWindow,
                             impl.window,
                             XNFocusWindow,
                             impl.window,
                             (XIM) nullptr);
    }

    auto const status = DispatchSimpleEvent(view, EventType::Realize);

    // Arrow is the recorded cursor from creation, but it has to be applied to the new window.
    DefineCursor(view, impl.cursor);

    // CLAP hosts embed us using the XEMBED protocol.
    if (view.parent) {
        constexpr long k_xembed_protocol_version = 0;
        constexpr long k_xembed_flags = 0;
        long const embed_info[] = {k_xembed_protocol_version, k_xembed_flags};
        XChangeProperty(display,
                        impl.window,
                        atoms.xembed_info,
                        atoms.xembed_info,
                        32,
                        PropModeReplace,
                        (u8 const*)embed_info,
                        2);
    }

    // Sync before returning for two reasons: so that hints are available to the view's parent via the X
    // server during embedding, and so that the X server has created the window (and made its actual position
    // and size known) before any children are created. A flush isn't enough: children can be created from
    // another connection, and the server doesn't order requests between connections.
    XSync(display, False);
    return status;
}

Status windowing::Unrealize(View& view) {
    auto& impl = *view.impl;

    // The window might have already been destroyed by someone else.
    if (!impl.window && view.stage == ViewStage::Allocated) return Status::Failure;

    DispatchSimpleEvent(view, EventType::Unrealize);
    ClearClipboard(impl.clipboard);
    ClearClipboard(impl.drag);

    if (impl.xic) {
        XDestroyIC(impl.xic);
        impl.xic = nullptr;
    }

    if (view.backend) view.backend->destroy(view);

    if (impl.window) {
        XDestroyWindow(impl.display, impl.window);
        impl.window = k_x11_none;
    }
    XFreeColormap(impl.display, impl.colormap);
    impl.colormap = k_x11_none;
    impl.mapped = false;

    XFree(impl.visual_info);
    impl.visual_info = nullptr;

    view.last_configure = {};
    ZeroMemory(&view.impl->pending_configure, sizeof(Event));
    ZeroMemory(&view.impl->pending_expose, sizeof(Event));

    return Status::Success;
}

Status windowing::Show(View& view, ShowCommand command) {
    auto status = view.impl->window ? Status::Success : Realize(view);

    if (status == Status::Success) {
        switch (command) {
            case ShowCommand::Passive: XMapWindow(view.impl->display, view.impl->window); break;
            case ShowCommand::Raise: XMapRaised(view.impl->display, view.impl->window); break;
        }

        if (view.stage == ViewStage::Configured) status = ObscureView(view);
    }

    return status;
}

Status windowing::Hide(View& view) {
    if (view.impl->window) XUnmapWindow(view.impl->display, view.impl->window);
    return Status::Success;
}

void windowing::FreeViewInternals(View& view) {
    Unrealize(view);
    if (view.impl->xim) XCloseIM(view.impl->xim);
    XCloseDisplay(view.impl->display);
    for (auto const board : Array {&view.impl->clipboard, &view.impl->drag}) {
        free(board->data.data);
        free(board->formats);
        free(board->format_strings);
    }
    Malloc::Instance().Delete(view.impl);
}

static Key KeyInRange(KeySym x_sym, KeySym x_min, KeySym x_max, Key key_min) {
    return (x_sym >= x_min && x_sym <= x_max) ? (Key)(key_min + (x_sym - x_min)) : k_key_none;
}

static Key KeySymToSpecialKey(KeySym sym) {
    auto key = k_key_none;
    if ((key = KeyInRange(sym, XK_F1, XK_F12, k_key_f1)) ||
        (key = KeyInRange(sym, XK_Page_Up, XK_End, k_key_page_up)) ||
        (key = KeyInRange(sym, XK_Home, XK_Down, k_key_home)) ||
        (key = KeyInRange(sym, XK_Shift_L, XK_Control_R, k_key_shift_l)) ||
        (key = KeyInRange(sym, XK_Alt_L, XK_Super_R, k_key_alt_l)) ||
        (key = KeyInRange(sym, XK_KP_Home, XK_KP_Down, k_key_pad_home)) ||
        (key = KeyInRange(sym, XK_KP_0, XK_KP_9, k_key_pad_0)) ||
        (key = KeyInRange(sym, XK_KP_Begin, XK_KP_Delete, k_key_pad_clear)) ||
        (key = KeyInRange(sym, XK_KP_Multiply, XK_KP_Divide, k_key_pad_multiply))) {
        return key;
    }

    switch (sym) {
        case XK_ISO_Level3_Shift: return k_key_alt_r;
        case XK_Pause: return k_key_pause;
        case XK_Scroll_Lock: return k_key_scroll_lock;
        case XK_Print: return k_key_print_screen;
        case XK_Insert: return k_key_insert;
        case XK_Menu: return k_key_menu;
        case XK_Num_Lock: return k_key_num_lock;
        case XK_KP_Enter: return k_key_pad_enter;
        case XK_KP_Page_Up: return k_key_pad_page_up;
        case XK_KP_Page_Down: return k_key_pad_page_down;
        case XK_KP_End: return k_key_pad_end;
        case XK_KP_Equal: return k_key_pad_clear;
        case XK_Caps_Lock: return k_key_caps_lock;
        default: break;
    }

    return k_key_none;
}

static int LookupString(XIC xic, XEvent& xevent, Array<char, 8>& string, KeySym& sym) {
    auto status = 0;

#ifdef X_HAVE_UTF8_STRING
    auto const num_bytes =
        Xutf8LookupString(xic, &xevent.xkey, string.data, (int)string.size - 1, &sym, &status);
#else
    auto const num_bytes =
        XmbLookupString(xic, &xevent.xkey, string.data, (int)string.size - 1, &sym, &status);
#endif

    return status == XBufferOverflow ? 0 : num_bytes;
}

static void TranslateKey(View& view, XEvent& xevent, Event& event) {
    auto const state = xevent.xkey.state;
    bool const filter = XFilterEvent(&xevent, k_x11_none);

    event.key.keycode = xevent.xkey.keycode;

    // Mask off the control and shift bits to get the lowercase "main" symbol.
    xevent.xkey.state = xevent.xkey.state & ~(u32)(ControlMask | ShiftMask);

    // Lookup the unshifted key.
    Array<char, 8> unshifted_string {};
    KeySym sym = 0;
    auto const unshifted_found =
        XLookupString(&xevent.xkey, unshifted_string.data, (int)unshifted_string.size, &sym, nullptr);
    auto const special = KeySymToSpecialKey(sym);
    if (special) {
        event.key.state = FilterMods(event.key.state, special);
        event.key.key = special;
    } else if (sym >= XK_nobreakspace && sym <= XK_ydiaeresis) {
        // XLookupString() gives these as Latin-1 rather than UTF-8, but the keysym is the code point.
        event.key.key = (Key)sym;
    } else if (unshifted_found > 0) {
        event.key.key = (Key)DecodeUtf8((u8 const*)unshifted_string.data);
    }

    if (xevent.type == k_x11_key_press && !filter && !(special && unshifted_found <= 0) && view.impl->xic) {
        // Lookup the shifted key for a possible text event.
        xevent.xkey.state = state;

        Array<char, 8> shifted_string {};
        auto const shifted_found = LookupString(view.impl->xic, xevent, shifted_string, sym);
        if (shifted_found > 0) {
            // Dispatch the key event now, and "return" a text event in its place.
            DispatchEvent(view, event);

            event.text.type = EventType::Text;
            event.text.character = DecodeUtf8((u8 const*)shifted_string.data);
            event.text.string = shifted_string;
        }
    }
}

static Mods TranslateModifiers(u32 x_state) {
    return ((x_state & ShiftMask) ? k_mod_shift : 0u) | ((x_state & ControlMask) ? k_mod_ctrl : 0u) |
           ((x_state & Mod1Mask) ? k_mod_alt : 0u) | ((x_state & Mod4Mask) ? k_mod_super : 0u) |
           ((x_state & Mod2Mask) ? k_mod_num_lock : 0u) | ((x_state & Mod3Mask) ? k_mod_scroll_lock : 0u) |
           ((x_state & LockMask) ? k_mod_caps_lock : 0u);
}

// The result must be freed with XFree().
static Optional<Span<Atom>> GetAtomProperty(View const& view, Window window, Atom property) {
    unsigned char* values = nullptr;
    Atom actual_type = 0;
    auto actual_format = 0;
    unsigned long num_values = 0;
    unsigned long bytes_after = 0;

    if (XGetWindowProperty(view.impl->display,
                           window,
                           property,
                           0,
                           LargestRepresentableValue<long>(),
                           False,
                           XA_ATOM,
                           &actual_type,
                           &actual_format,
                           &num_values,
                           &bytes_after,
                           &values) != k_x11_success) {
        return k_nullopt;
    }

    if (actual_format != 32) num_values = 0;

    return Span<Atom> {(Atom*)(void*)values, num_values};
}

static X11Clipboard* SelectionClipboard(View& view, Atom selection) {
    return (selection == view.impl->atoms.clipboard) ? &view.impl->clipboard : nullptr;
}

static X11Clipboard& ClipboardBoard(View const& view, Clipboard clipboard) {
    switch (clipboard) {
        case Clipboard::General: break;
        case Clipboard::Drag: return view.impl->drag;
    }
    return view.impl->clipboard;
}

static Status SetClipboardFormats(View const& view, X11Clipboard& board, Span<Atom const> formats) {
    for (auto const format_index : Range(board.num_formats)) {
        free(board.format_strings[format_index]);
        board.format_strings[format_index] = nullptr;
    }

    board.num_formats = 0;

    // realloc() to a size of zero frees the block and returns null.
    if (!formats.size) return Status::Success;

    auto const new_formats = (Atom*)realloc(board.formats, formats.size * sizeof(Atom));
    if (!new_formats) return Status::NoMemory;

    board.formats = new_formats;

    auto const new_format_strings = (char**)realloc(board.format_strings, formats.size * sizeof(char*));
    if (!new_format_strings) return Status::NoMemory;

    board.format_strings = new_format_strings;

    // UTF8_STRING, "text/plain;charset=utf-8" and a bare "text/plain" target are all text, but sources like
    // GTK and XWayland serve the bare target as ASCII (with \uXXXX escapes). We expose only the best one that
    // is available, as "text/plain".
    auto const& atoms = view.impl->atoms;
    auto const text_format = ({
        Atom best = k_x11_none;
        for (auto const candidate : Array {atoms.utf8_string, atoms.text_plain_utf8, atoms.text_plain}) {
            if (Contains(formats, candidate)) {
                best = candidate;
                break;
            }
        }
        best;
    });

    for (auto const format : formats) {
        if (format) {
            auto const name = XGetAtomName(view.impl->display, format);
            if (!name) continue;

            char const* type = nullptr;

            if (format == text_format) {
                type = "text/plain";
            } else if (format == atoms.text_plain_utf8 || format == atoms.text_plain) {
                type = nullptr;
            } else if (Contains(FromNullTerminated(name), '/')) {
                // MIME type (hopefully).
                type = name;
            }

            if (type) {
                auto const type_len = NullTerminatedSize(type);
                auto const format_string = (char*)calloc(type_len + 1, 1);
                if (!format_string) {
                    XFree(name);
                    return Status::NoMemory;
                }

                CopyMemory(format_string, type, type_len + 1);

                board.formats[board.num_formats] = format;
                board.format_strings[board.num_formats] = format_string;
                ++board.num_formats;
            }

            XFree(name);
        }
    }

    return Status::Success;
}

static Event TranslateClientMessage(View const& view, XClientMessageEvent message) {
    auto const display = view.impl->display;
    auto const& atoms = view.impl->atoms;
    Event event {.any = {.type = EventType::Nothing, .flags = 0}};

    if (message.message_type == atoms.wm_protocols) {
        auto const protocol = (Atom)message.data.l[0];
        if (protocol == atoms.wm_delete_window) {
            event.type = EventType::Close;
        } else if (protocol == atoms.net_wm_ping) {
            auto const root = RootWindow(display, view.impl->screen);
            XEvent reply {.type = ClientMessage};
            reply.xclient = message;
            reply.xclient.window = root;
            XSendEvent(display, root, False, SubstructureNotifyMask | SubstructureRedirectMask, &reply);
        }
    } else if (message.message_type == atoms.client_msg) {
        event.type = EventType::Client;
        event.client.data1 = (uintptr)message.data.l[0];
        event.client.data2 = (uintptr)message.data.l[1];
    }

    return event;
}

static ViewStyleFlags CurrentViewStyleFlags(View const& view) {
    auto const& atoms = view.impl->atoms;

    ViewStyleFlags state = 0;
    if (auto const hints = GetAtomProperty(view, view.impl->window, atoms.net_wm_state)) {
        for (auto const hint : *hints)
            if (hint == atoms.net_wm_state_maximized_vert)
                state |= k_view_style_tall;
            else if (hint == atoms.net_wm_state_maximized_horz)
                state |= k_view_style_wide;
            else if (hint == atoms.net_wm_state_hidden)
                state |= k_view_style_hidden;
            else if (hint == atoms.net_wm_state_fullscreen)
                state |= k_view_style_fullscreen;
            else if (hint == atoms.net_wm_state_modal)
                state |= k_view_style_modal;
            else if (hint == atoms.net_wm_state_above)
                state |= k_view_style_above;
            else if (hint == atoms.net_wm_state_below)
                state |= k_view_style_below;
            else if (hint == atoms.net_wm_state_demands_attention)
                state |= k_view_style_demanding;

        XFree(hints->data);
    }

    if (view.impl->mapped) state |= k_view_style_mapped;

    return state;
}

static Event CurrentConfiguration(View const& view) {
    auto const display = view.impl->display;

    XWindowAttributes attributes;
    XGetWindowAttributes(display, view.impl->window, &attributes);

    // The position is relative to the root window if the view is not a child.
    Window ignored_child = 0;
    auto x = attributes.x;
    auto y = attributes.y;
    if (!view.parent)
        XTranslateCoordinates(display, view.impl->window, attributes.root, 0, 0, &x, &y, &ignored_child);

    Event configure_event {.any = {.type = EventType::Configure, .flags = 0}};
    configure_event.configure.x = (s16)x;
    configure_event.configure.y = (s16)y;
    configure_event.configure.width = (u16)attributes.width;
    configure_event.configure.height = (u16)attributes.height;
    configure_event.configure.style = CurrentViewStyleFlags(view);

    return configure_event;
}

// Every change is sent to us as an event, so we only need to ask the server if we haven't been configured
// yet. Besides being slow, asking is fatal if the window has been destroyed (by our host destroying its
// window) and we haven't processed the event for that yet: Xlib's default error handler exits the process.
static Event MakeConfigureEvent(View const& view) {
    auto event = view.impl->pending_configure;

    if (event.type != EventType::Configure) {
        if (view.last_configure.type != EventType::Configure) return CurrentConfiguration(view);
        event.configure = view.last_configure;
    }

    if (view.impl->mapped)
        event.configure.style |= k_view_style_mapped;
    else
        event.configure.style &= ~k_view_style_mapped;

    return event;
}

static Event TranslatePropertyNotify(View const& view, XPropertyEvent message) {
    auto const& atoms = view.impl->atoms;
    Event event {.any = {.type = EventType::Nothing, .flags = 0}};

    if (message.atom == atoms.net_wm_state) {
        // Make a configure event based on the current configuration to update.
        event = MakeConfigureEvent(view);
        event.configure.style = CurrentViewStyleFlags(view);
    }

    return event;
}

static Event TranslateEvent(View& view, XEvent xevent) {
    Event event {.any = {.type = EventType::Nothing, .flags = 0}};
    event.any.flags = xevent.xany.send_event ? k_event_flag_is_send_event : 0;

    switch (xevent.type) {
        case ClientMessage: event = TranslateClientMessage(view, xevent.xclient); break;
        case PropertyNotify: event = TranslatePropertyNotify(view, xevent.xproperty); break;
        case VisibilityNotify: event = MakeConfigureEvent(view); break;
        case MapNotify:
            view.impl->mapped = true;
            event = MakeConfigureEvent(view);
            break;
        case UnmapNotify:
            view.impl->mapped = false;
            event = MakeConfigureEvent(view);
            break;
        case ConfigureNotify:
            event = MakeConfigureEvent(view);
            event.configure.width = (u16)xevent.xconfigure.width;
            event.configure.height = (u16)xevent.xconfigure.height;
            if (view.parent) {
                // Use the window position relative to the parent.
                event.configure.x = (s16)xevent.xconfigure.x;
                event.configure.y = (s16)xevent.xconfigure.y;
            } else {
                // Get the window position relative to the root.
                auto const display = view.impl->display;
                auto const window = view.impl->window;
                auto const root = RootWindow(display, view.impl->screen);
                auto x = 0;
                auto y = 0;
                Window ignored_child = 0;
                if (XTranslateCoordinates(display, window, root, 0, 0, &x, &y, &ignored_child)) {
                    event.configure.x = (s16)x;
                    event.configure.y = (s16)y;
                }
            }
            break;
        case k_x11_expose:
            event.type = EventType::Expose;
            event.expose.x = (s16)xevent.xexpose.x;
            event.expose.y = (s16)xevent.xexpose.y;
            event.expose.width = (u16)xevent.xexpose.width;
            event.expose.height = (u16)xevent.xexpose.height;
            break;
        case MotionNotify:
            event.type = EventType::Motion;
            event.motion.time = (f64)xevent.xmotion.time / 1e3;
            event.motion.x = xevent.xmotion.x;
            event.motion.y = xevent.xmotion.y;
            event.motion.x_root = xevent.xmotion.x_root;
            event.motion.y_root = xevent.xmotion.y_root;
            event.motion.state = TranslateModifiers(xevent.xmotion.state);
            if (xevent.xmotion.is_hint == NotifyHint) event.motion.flags |= k_event_flag_is_hint;
            break;
        case k_x11_button_press:
        case k_x11_button_release:
            // Buttons 4 to 7 are the scroll wheel.
            if (xevent.type == k_x11_button_press && xevent.xbutton.button >= 4 &&
                xevent.xbutton.button <= 7) {
                event.type = EventType::Scroll;
                event.scroll.time = (f64)xevent.xbutton.time / 1e3;
                event.scroll.x = xevent.xbutton.x;
                event.scroll.y = xevent.xbutton.y;
                event.scroll.x_root = xevent.xbutton.x_root;
                event.scroll.y_root = xevent.xbutton.y_root;
                event.scroll.state = TranslateModifiers(xevent.xbutton.state);
                event.scroll.dx = 0.0;
                event.scroll.dy = 0.0;
                switch (xevent.xbutton.button) {
                    case 4:
                        event.scroll.dy = 1.0;
                        event.scroll.direction = ScrollDirection::Up;
                        break;
                    case 5:
                        event.scroll.dy = -1.0;
                        event.scroll.direction = ScrollDirection::Down;
                        break;
                    case 6:
                        event.scroll.dx = -1.0;
                        event.scroll.direction = ScrollDirection::Left;
                        break;
                    case 7:
                        event.scroll.dx = 1.0;
                        event.scroll.direction = ScrollDirection::Right;
                        break;
                }
            } else if (xevent.xbutton.button < 4 || xevent.xbutton.button > 7) {
                event.button.type =
                    (xevent.type == k_x11_button_press) ? EventType::ButtonPress : EventType::ButtonRelease;
                event.button.time = (f64)xevent.xbutton.time / 1e3;
                event.button.x = xevent.xbutton.x;
                event.button.y = xevent.xbutton.y;
                event.button.x_root = xevent.xbutton.x_root;
                event.button.y_root = xevent.xbutton.y_root;
                event.button.state = TranslateModifiers(xevent.xbutton.state);
                event.button.button = xevent.xbutton.button - 1;
                if (event.button.button == 1)
                    event.button.button = 2;
                else if (event.button.button == 2)
                    event.button.button = 1;
                else if (event.button.button >= 7)
                    event.button.button -= 4;
            }
            break;
        case k_x11_key_press:
        case k_x11_key_release:
            event.type = (xevent.type == k_x11_key_press) ? EventType::KeyPress : EventType::KeyRelease;
            event.key.time = (f64)xevent.xkey.time / 1e3;
            event.key.x = xevent.xkey.x;
            event.key.y = xevent.xkey.y;
            event.key.x_root = xevent.xkey.x_root;
            event.key.y_root = xevent.xkey.y_root;
            event.key.state = TranslateModifiers(xevent.xkey.state);
            TranslateKey(view, xevent, event);
            break;
        case EnterNotify:
        case LeaveNotify:
            event.type = (xevent.type == EnterNotify) ? EventType::PointerIn : EventType::PointerOut;
            event.crossing.time = (f64)xevent.xcrossing.time / 1e3;
            event.crossing.x = xevent.xcrossing.x;
            event.crossing.y = xevent.xcrossing.y;
            event.crossing.x_root = xevent.xcrossing.x_root;
            event.crossing.y_root = xevent.xcrossing.y_root;
            event.crossing.state = TranslateModifiers(xevent.xcrossing.state);
            event.crossing.mode = CrossingMode::Normal;
            if (xevent.xcrossing.mode == NotifyGrab)
                event.crossing.mode = CrossingMode::Grab;
            else if (xevent.xcrossing.mode == NotifyUngrab)
                event.crossing.mode = CrossingMode::Ungrab;
            break;

        case k_x11_focus_in:
        case k_x11_focus_out:
            event.type = (xevent.type == k_x11_focus_in) ? EventType::FocusIn : EventType::FocusOut;
            event.focus.mode = CrossingMode::Normal;
            if (xevent.xfocus.mode == NotifyGrab)
                event.focus.mode = CrossingMode::Grab;
            else if (xevent.xfocus.mode == NotifyUngrab)
                event.focus.mode = CrossingMode::Ungrab;
            break;

        default: break;
    }

    return event;
}

static Status GrabFocus(View const& view) {
    auto& impl = *view.impl;
    auto const display = view.impl->display;
    XWindowAttributes attributes {};

    if (!impl.window || !XGetWindowAttributes(display, impl.window, &attributes)) return Status::UnknownError;

    if (attributes.map_state != IsViewable) return Status::Failure;

    XSetInputFocus(display, impl.window, (int)k_x11_none, CurrentTime);
    return Status::Success;
}

static bool HasFocus(View const& view) {
    auto revert_to = 0;
    Window focused_window = 0;
    XGetInputFocus(view.impl->display, &focused_window, &revert_to);
    return focused_window == view.impl->window;
}

Status windowing::SetWantsAllKeyboardEvents(View& view, bool wants_events, KeyboardEventFilter) {
    if (wants_events)
        if (!HasFocus(view)) GrabFocus(view);

    return Status::Success;
}

Status windowing::StartTimer(View& view, uintptr id, f64 timeout) {
    auto& impl = *view.impl;
    if (!impl.sync_supported) return Status::Failure;

    StopTimer(view, id);
    if (impl.timers.size == impl.timers.Capacity()) return Status::Failure;

    XSyncValue value;
    XSyncIntToValue(&value, (int)Floor(timeout * 1000.0));
    XSyncTrigger const trigger {
        .counter = impl.server_time_counter,
        .value_type = XSyncRelative,
        .wait_value = value,
        .test_type = XSyncPositiveTransition,
    };
    XSyncAlarmAttributes attributes {
        .trigger = trigger,
        .delta = value,
        .events = True,
        .state = XSyncAlarmActive,
    };
    auto const alarm = XSyncCreateAlarm(impl.display, 0x17, &attributes);
    if (alarm == k_x11_none) return Status::Failure;

    Append(impl.timers, {.alarm = alarm, .id = id});
    return Status::Success;
}

Status windowing::StopTimer(View& view, uintptr id) {
    auto& impl = *view.impl;

    for (auto const timer_index : Range(impl.timers.size)) {
        if (impl.timers[timer_index].id == id) {
            XSyncDestroyAlarm(impl.display, impl.timers[timer_index].alarm);

            RemoveSwapLast(impl.timers, timer_index);
            return Status::Success;
        }
    }

    return Status::Failure;
}

static XEvent EventToXEvent(View const& view, Event const& event) {
    XEvent xevent {};
    xevent.xany.send_event = True;

    switch (event.type) {
        case EventType::Expose: {
            auto const x = Floor((f64)event.expose.x);
            auto const y = Floor((f64)event.expose.y);
            auto const width = Ceil((f64)(event.expose.x + event.expose.width)) - x;
            auto const height = Ceil((f64)(event.expose.y + event.expose.height)) - y;

            xevent.xexpose.type = k_x11_expose;
            xevent.xexpose.serial = 0;
            xevent.xexpose.display = view.impl->display;
            xevent.xexpose.window = view.impl->window;
            xevent.xexpose.x = (int)x;
            xevent.xexpose.y = (int)y;
            xevent.xexpose.width = (int)width;
            xevent.xexpose.height = (int)height;
            break;
        }

        case EventType::Client:
            xevent.xclient.type = ClientMessage;
            xevent.xclient.serial = 0;
            xevent.xclient.send_event = True;
            xevent.xclient.display = view.impl->display;
            xevent.xclient.window = view.impl->window;
            xevent.xclient.message_type = view.impl->atoms.client_msg;
            xevent.xclient.format = 32;
            xevent.xclient.data.l[0] = (long)event.client.data1;
            xevent.xclient.data.l[1] = (long)event.client.data2;
            break;

        case EventType::Nothing:
        case EventType::Realize:
        case EventType::Unrealize:
        case EventType::Configure:
        case EventType::Update:
        case EventType::Close:
        case EventType::FocusIn:
        case EventType::FocusOut:
        case EventType::KeyPress:
        case EventType::KeyRelease:
        case EventType::Text:
        case EventType::PointerIn:
        case EventType::PointerOut:
        case EventType::ButtonPress:
        case EventType::ButtonRelease:
        case EventType::Motion:
        case EventType::Scroll:
        case EventType::Timer:
        case EventType::LoopEnter:
        case EventType::LoopLeave:
        case EventType::DataOffer:
        case EventType::Data: break;
    }

    return xevent;
}

Status windowing::SendEvent(View& view, Event const& event) {
    auto& impl = *view.impl;
    auto const display = view.impl->display;
    if (!impl.window) return Status::Failure;

    if (event.type == EventType::Close) {
        XEvent xevent {};
        xevent.xclient.type = ClientMessage;
        xevent.xclient.serial = 0;
        xevent.xclient.send_event = True;
        xevent.xclient.display = display;
        xevent.xclient.window = impl.window;
        xevent.xclient.message_type = view.impl->atoms.net_close_window;
        xevent.xclient.format = 32;
        xevent.xclient.data.l[0] = CurrentTime;
        xevent.xclient.data.l[1] = 1;

        return StatusFromXlibReturnCode(XSendEvent(display,
                                                   RootWindow(display, impl.screen),
                                                   False,
                                                   SubstructureNotifyMask | SubstructureRedirectMask,
                                                   &xevent));
    }

    auto xevent = EventToXEvent(view, event);
    if (xevent.type) return StatusFromXlibReturnCode(XSendEvent(display, impl.window, False, 0, &xevent));

    return Status::Unsupported;
}

static void MergeExposeEvents(ExposeEvent& dst, ExposeEvent const& src) {
    if (dst.type == EventType::Nothing) {
        if (src.width && src.height) dst = src;
    } else {
        auto const dst_right = dst.x + dst.width;
        auto const src_right = src.x + src.width;
        auto const max_x = Max(dst_right, src_right);
        auto const dst_bottom = dst.y + dst.height;
        auto const src_bottom = src.y + src.height;
        auto const max_y = Max(dst_bottom, src_bottom);

        dst.x = Min(dst.x, src.x);
        dst.y = Min(dst.y, src.y);
        dst.width = (u16)(max_x - dst.x);
        dst.height = (u16)(max_y - dst.y);
    }
}

static Status RetrieveSelection(View const& view, Atom property, Atom type, Span<u8>& result) {
    unsigned char* value = nullptr;
    Atom actual_type = 0;
    auto actual_format = 0;
    unsigned long actual_num_items = 0;
    unsigned long bytes_after = 0;

    if (XGetWindowProperty(view.impl->display,
                           view.impl->window,
                           property,
                           0,
                           0x1FFFFFFF,
                           False,
                           type,
                           &actual_type,
                           &actual_format,
                           &actual_num_items,
                           &bytes_after,
                           &value) != k_x11_success) {
        return Status::Failure;
    }

    // A large selection is sent in chunks (INCR), which we don't support.
    result.size = 0;
    if (value && actual_format == 8 && bytes_after == 0) SetBlob(result, {value, actual_num_items});

    XFree(value);
    return Status::Success;
}

static Status HandleSelectionNotify(View& view, XSelectionEvent const& selection_event) {
    auto const& atoms = view.impl->atoms;

    auto const display = view.impl->display;
    auto const selection = selection_event.selection;
    auto const board = SelectionClipboard(view, selection);
    Event event {.any = {.type = EventType::Nothing, .flags = 0}};

    if (!board || selection_event.property == k_x11_none) return Status::Success;

    if (selection_event.target == atoms.targets) {
        // Notification of the available datatypes.
        if (auto const formats = GetAtomProperty(view, selection_event.requestor, selection_event.property)) {
            if (SetClipboardFormats(view, *board, *formats) == Status::Success) {
                event.offer = {
                    .type = EventType::DataOffer,
                    .flags = 0,
                    .time = (f64)selection_event.time / 1e3,
                    .x = 0,
                    .y = 0,
                    .clipboard = Clipboard::General,
                };
                board->accepted_format_index = k_no_accepted_format;
                board->accepted_format = k_x11_none;
            }

            XFree(formats->data);
        }
    } else if (selection_event.selection == atoms.clipboard && selection_event.property == XA_PRIMARY &&
               board->accepted_format_index < board->num_formats) {
        // Notification of data from the clipboard.
        if (RetrieveSelection(view, selection_event.property, selection_event.target, board->data) ==
            Status::Success) {
            board->source = XGetSelectionOwner(display, board->selection);

            event.data = {
                .type = EventType::Data,
                .flags = 0,
                .time = (f64)selection_event.time / 1e3,
                .x = 0,
                .y = 0,
                .clipboard = Clipboard::General,
                .type_index = board->accepted_format_index,
            };
        }
    }

    return DispatchEvent(view, event);
}

static XEvent MakeClientMessage(View const& view, Window window, Atom message_type, Array<long, 5> data) {
    XEvent xevent {.type = ClientMessage};
    xevent.xclient.display = view.impl->display;
    xevent.xclient.window = window;
    xevent.xclient.message_type = message_type;
    xevent.xclient.format = 32;
    for (auto const data_index : Range(data.size))
        xevent.xclient.data.l[data_index] = data[data_index];
    return xevent;
}

// =========================================================================================================
// Drag and drop, using the XDND protocol: https://www.freedesktop.org/wiki/Specifications/XDND
//
// The source sends us Enter, then Position as the drag moves, each of which we answer with Status. It ends
// with either Leave or Drop. After Drop we retrieve the data like it's a clipboard, then send Finished.
// =========================================================================================================

constexpr long k_xdnd_version = 5;

static void SendXdndFinished(View& view, bool accepted) {
    auto const& atoms = view.impl->atoms;
    auto xevent = MakeClientMessage(view,
                                    view.impl->drag.source,
                                    atoms.xdnd_finished,
                                    {(long)view.impl->window,
                                     accepted ? 1l : 0l,
                                     accepted ? (long)atoms.xdnd_action_copy : (long)k_x11_none,
                                     0l,
                                     0l});
    XSendEvent(view.impl->display, view.impl->drag.source, False, NoEventMask, &xevent);
}

static void HandleXdndEnter(View& view, XClientMessageEvent const& message) {
    auto& drag = view.impl->drag;
    ClearClipboard(drag);
    drag.source = (Window)message.data.l[0];

    bool const has_more_than_3_formats = message.data.l[1] & 1;
    if (has_more_than_3_formats) {
        if (auto const formats = GetAtomProperty(view, drag.source, view.impl->atoms.xdnd_type_list)) {
            SetClipboardFormats(view, drag, *formats);
            XFree(formats->data);
        }
    } else {
        Atom const formats[] = {
            (Atom)message.data.l[2],
            (Atom)message.data.l[3],
            (Atom)message.data.l[4],
        };
        SetClipboardFormats(view, drag, formats);
    }
}

static Status HandleXdndPosition(View& view, XClientMessageEvent const& message) {
    auto& impl = *view.impl;

    auto const x_root = (int)((message.data.l[2] >> 16) & 0xFFFF);
    auto const y_root = (int)(message.data.l[2] & 0xFFFF);
    auto x = 0;
    auto y = 0;
    Window ignored_child = 0;
    XTranslateCoordinates(impl.display,
                          RootWindow(impl.display, impl.screen),
                          impl.window,
                          x_root,
                          y_root,
                          &x,
                          &y,
                          &ignored_child);
    impl.drag_x = x;
    impl.drag_y = y;

    // The handler accepts it with AcceptOffer().
    impl.drag.accepted_format_index = k_no_accepted_format;
    impl.drag.accepted_format = k_x11_none;
    Event const event {
        .offer =
            {
                .type = EventType::DataOffer,
                .flags = 0,
                .time = (f64)message.data.l[3] / 1e3,
                .x = impl.drag_x,
                .y = impl.drag_y,
                .clipboard = Clipboard::Drag,
            },
    };
    auto const status = DispatchEvent(view, event);

    // We leave the rectangle that this answer is valid for empty, so that we're sent every movement.
    auto const accepted = impl.drag.accepted_format != k_x11_none;
    auto xevent = MakeClientMessage(view,
                                    impl.drag.source,
                                    impl.atoms.xdnd_status,
                                    {(long)impl.window,
                                     accepted ? 1l : 0l,
                                     0l,
                                     0l,
                                     accepted ? (long)impl.atoms.xdnd_action_copy : (long)k_x11_none});
    XSendEvent(impl.display, impl.drag.source, False, NoEventMask, &xevent);

    return status;
}

static void HandleXdndDrop(View& view, XClientMessageEvent const& message) {
    auto& impl = *view.impl;

    if (impl.drag.accepted_format == k_x11_none) {
        SendXdndFinished(view, false);
        ClearClipboard(impl.drag);
        return;
    }

    // This is answered with a SelectionNotify.
    XConvertSelection(impl.display,
                      impl.drag.selection,
                      impl.drag.accepted_format,
                      impl.drag.property,
                      impl.window,
                      (Time)message.data.l[2]);
}

static Status HandleXdndSelectionNotify(View& view, XSelectionEvent const& selection_event) {
    auto& impl = *view.impl;
    auto& drag = impl.drag;
    if (drag.source == k_x11_none || drag.accepted_format == k_x11_none) return Status::Success;

    auto status = Status::Success;
    if (selection_event.property != k_x11_none) {
        status = RetrieveSelection(view, selection_event.property, drag.accepted_format, drag.data);
        XDeleteProperty(impl.display, impl.window, selection_event.property);
    }

    auto const has_data = drag.data.size != 0;
    SendXdndFinished(view, has_data);

    if (has_data) {
        Event const event {
            .data =
                {
                    .type = EventType::Data,
                    .flags = 0,
                    .time = (f64)selection_event.time / 1e3,
                    .x = impl.drag_x,
                    .y = impl.drag_y,
                    .clipboard = Clipboard::Drag,
                    .type_index = drag.accepted_format_index,
                },
        };
        status = DispatchEvent(view, event);
    }

    ClearClipboard(drag);
    return status;
}

// Returns null if the message isn't about drag and drop.
static Optional<Status> HandleXdndMessage(View& view, XClientMessageEvent const& message) {
    auto const& atoms = view.impl->atoms;

    if (message.message_type == atoms.xdnd_enter) {
        HandleXdndEnter(view, message);
        return Status::Success;
    }

    if (message.message_type != atoms.xdnd_position && message.message_type != atoms.xdnd_leave &&
        message.message_type != atoms.xdnd_drop)
        return k_nullopt;

    auto& drag = view.impl->drag;
    if (drag.source == k_x11_none || drag.source != (Window)message.data.l[0]) return Status::Success;

    if (message.message_type == atoms.xdnd_position) return HandleXdndPosition(view, message);

    if (message.message_type == atoms.xdnd_drop)
        HandleXdndDrop(view, message);
    else
        ClearClipboard(drag);
    return Status::Success;
}

Status windowing::SetAcceptsFileDrops(View& view, bool accepts_file_drops) {
    auto& impl = *view.impl;
    if (!impl.window) return Status::Failure;

    if (accepts_file_drops) {
        XChangeProperty(impl.display,
                        impl.window,
                        impl.atoms.xdnd_aware,
                        XA_ATOM,
                        32,
                        PropModeReplace,
                        (u8 const*)&k_xdnd_version,
                        1);
    } else {
        XDeleteProperty(impl.display, impl.window, impl.atoms.xdnd_aware);
    }

    return Status::Success;
}

// =========================================================================================================
// Clipboard requests from other programs
// =========================================================================================================

static Status HandleSelectionRequest(View& view, XSelectionRequestEvent const& request) {
    auto const display = view.impl->display;
    auto const& atoms = view.impl->atoms;

    auto const board = SelectionClipboard(view, request.selection);

    // X11 programs expect UTF8_STRING. Wayland programs behind an X11 bridge (like xwayland-satellite) only
    // see the names that are MIME types.
    Array const text_targets {atoms.utf8_string, atoms.text_plain_utf8, atoms.text_plain};

    // Obsolete clients give no property, and are answered on the property named after the target.
    auto property = request.property != k_x11_none ? request.property : request.target;

    if (!board) {
        // A property of None tells the requestor that the request was refused.
        property = k_x11_none;
    } else if (request.target == atoms.targets) {
        XChangeProperty(view.impl->display,
                        request.requestor,
                        property,
                        XA_ATOM,
                        32,
                        PropModeReplace,
                        (u8 const*)text_targets.data,
                        (int)text_targets.size);
    } else if (Contains(text_targets, request.target)) {
        XChangeProperty(view.impl->display,
                        request.requestor,
                        property,
                        request.target,
                        8,
                        PropModeReplace,
                        board->data.data,
                        (int)board->data.size);
    } else {
        property = k_x11_none;
    }

    XSelectionEvent note {
        .type = SelectionNotify,
        .serial = request.serial,
        .send_event = False,
        .display = display,
        .requestor = request.requestor,
        .selection = request.selection,
        .target = request.target,
        .property = property,
        .time = request.time,
    };

    return StatusFromXlibReturnCode(XSendEvent(view.impl->display, note.requestor, True, 0, (XEvent*)&note));
}

// Flushes the pending configure and expose events.
[[nodiscard]] static Status FlushExposures(View& view) {
    auto configure_status = Status::Success;
    auto expose_status = Status::Success;

    // Send an update event so the application can trigger redraws.
    if (GetVisible(view)) DispatchSimpleEvent(view, EventType::Update);

    // Copy and reset the pending events (in case their handlers write new ones).
    auto const configure = view.impl->pending_configure;
    auto const expose = view.impl->pending_expose;

    view.impl->pending_configure.type = EventType::Nothing;
    view.impl->pending_expose.type = EventType::Nothing;

    if (configure.type != EventType::Nothing) configure_status = DispatchEvent(view, configure);

    if (expose.type != EventType::Nothing && view.impl->window && view.stage == ViewStage::Configured)
        expose_status = DispatchEvent(view, expose);

    return configure_status != Status::Success ? configure_status : expose_status;
}

// A window is destroyed along with its parent, so this happens if a host destroys the window that we're
// embedded in before it's finished with us. Using the window after this would be an X11 error, which by
// default exits the process. What we've allocated is still there until Unrealize().
static void HandleWindowDestroyed(View& view) {
    auto& impl = *view.impl;
    impl.window = k_x11_none;
    impl.mapped = false;
    impl.pending_configure.type = EventType::Nothing;
    impl.pending_expose.type = EventType::Nothing;
    view.last_configure.style &= ~k_view_style_mapped;
    ClearClipboard(impl.clipboard);
    ClearClipboard(impl.drag);
}

static bool HandleTimerEvent(View& view, XEvent xevent) {
    auto& impl = *view.impl;
    if (!impl.sync_supported || xevent.type != impl.sync_event_base + XSyncAlarmNotify) return false;

    auto const& notify = *(XSyncAlarmNotifyEvent const*)&xevent;

    for (auto const& timer : impl.timers) {
        if (timer.alarm == notify.alarm) {
            Event const event {.timer = {.type = EventType::Timer, .flags = 0, .id = timer.id}};
            DispatchEvent(view, event);
            break; // the handler can have changed the timers
        }
    }

    return true;
}

static Status DispatchX11Events(View& view) {
    auto status = Status::Success;

    // Flush output to the server once at the start.
    auto const display = view.impl->display;
    XFlush(display);

    // Process all queued events (without further flushing).
    while (XEventsQueued(display, QueuedAfterReading) > 0) {
        XEvent xevent;
        XNextEvent(display, &xevent);

        if (HandleTimerEvent(view, xevent)) continue;

        if (view.impl->window == k_x11_none || xevent.xany.window != view.impl->window) continue;

        if (xevent.type == DestroyNotify) {
            HandleWindowDestroyed(view);
            continue;
        }

        if (xevent.type == ClientMessage) {
            if (auto const xdnd_status = HandleXdndMessage(view, xevent.xclient)) {
                status = *xdnd_status;
                if (status != Status::Success) break;
                continue;
            }
        } else if (xevent.type == SelectionClear) {
            auto const board = SelectionClipboard(view, xevent.xselectionclear.selection);
            if (board) ClearClipboard(*board);
        } else if (xevent.type == SelectionNotify) {
            status = (xevent.xselection.selection == view.impl->atoms.xdnd_selection)
                         ? HandleXdndSelectionNotify(view, xevent.xselection)
                         : HandleSelectionNotify(view, xevent.xselection);
        } else if (xevent.type == SelectionRequest) {
            status = HandleSelectionRequest(view, xevent.xselectionrequest);
        }

        if (status != Status::Success) break;

        auto const event = TranslateEvent(view, xevent);

        switch (event.type) {
            case EventType::Configure:
                // Update the configure event to be dispatched after the loop.
                view.impl->pending_configure = event;
                break;
            case EventType::Expose:
                // Expand the expose event to be dispatched after the loop.
                MergeExposeEvents(view.impl->pending_expose.expose, event.expose);
                break;
            case EventType::FocusIn:
                if (view.impl->xic) XSetICFocus(view.impl->xic);
                status = DispatchEvent(view, event);
                break;
            case EventType::FocusOut:
                if (view.impl->xic) XUnsetICFocus(view.impl->xic);
                status = DispatchEvent(view, event);
                break;
            case EventType::Nothing:
            case EventType::Realize:
            case EventType::Unrealize:
            case EventType::Update:
            case EventType::Close:
            case EventType::KeyPress:
            case EventType::KeyRelease:
            case EventType::Text:
            case EventType::PointerIn:
            case EventType::PointerOut:
            case EventType::ButtonPress:
            case EventType::ButtonRelease:
            case EventType::Motion:
            case EventType::Scroll:
            case EventType::Client:
            case EventType::Timer:
            case EventType::LoopEnter:
            case EventType::LoopLeave:
            case EventType::DataOffer:
            case EventType::Data:
                // Dispatch the event to the application immediately.
                status = DispatchEvent(view, event);
                break;
        }
    }

    return status;
}

Status windowing::Update(View& view, f64 timeout) {
    auto const start_time = GetTime();
    auto dispatch_status = Status::Success;

    view.impl->dispatching_events = true;

    if (timeout < 0.0) {
        if ((dispatch_status = PollX11Socket(view, timeout)) == Status::Success)
            dispatch_status = DispatchX11Events(view);
    } else if (timeout <= 0.001) {
        dispatch_status = DispatchX11Events(view);
    } else {
        auto const end_time = start_time + timeout - 0.001;
        auto time = start_time;
        while (dispatch_status == Status::Success && time < end_time) {
            if ((dispatch_status = PollX11Socket(view, end_time - time)) == Status::Success)
                dispatch_status = DispatchX11Events(view);

            time = GetTime();
        }
    }

    auto const flush_status = FlushExposures(view);

    view.impl->dispatching_events = false;

    // It could be a while until the next update, and other programs might be waiting for our replies.
    XFlush(view.impl->display);

    return dispatch_status != Status::Success ? dispatch_status : flush_status;
}

f64 windowing::GetTime() {
    timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) return 0.0;

    return (f64)ts.tv_sec + ((f64)ts.tv_nsec / 1000000000.0);
}

static Status ObscureRegion(View& view, int x, int y, u32 width, u32 height) {
    if (!IsValidPosition(x, y) || !IsValidSize(width, height)) return Status::BadParameter;

    auto const clamped_x = Max((s16)0, (s16)x);
    auto const clamped_y = Max((s16)0, (s16)y);
    auto const clamped_width = Min(view.last_configure.width, (u16)width);
    auto const clamped_height = Min(view.last_configure.height, (u16)height);

    ExposeEvent const event {
        .type = EventType::Expose,
        .flags = 0,
        .x = clamped_x,
        .y = clamped_y,
        .width = clamped_width,
        .height = clamped_height,
    };

    if (view.impl->dispatching_events) {
        // Currently dispatching events: add/expand the expose for the end of the loop.
        MergeExposeEvents(view.impl->pending_expose.expose, event);
    } else if (view.impl->window) {
        // Not dispatching events: send an X expose so we wake up next time.
        Event expose_event {.any = {.type = EventType::Expose, .flags = 0}};
        expose_event.expose = event;
        return SendEvent(view, expose_event);
    }

    return Status::Success;
}

Status windowing::ObscureView(View& view) {
    return ObscureRegion(view, 0, 0, view.last_configure.width, view.last_configure.height);
}

NativeView windowing::GetNativeView(View const& view) { return (NativeView)view.impl->window; }

Status windowing::UpdateWindowTitle(View& view) {
    auto const& impl = *view.impl;
    if (!impl.window) return Status::Success;

    ArenaStartingFixed<k_max_view_string_size * 2> scratch_arena {Malloc::Instance()};
    auto const title = view.strings[ToInt(StringHint::WindowTitle)].Items();
    XStoreName(impl.display, impl.window, NullTerminated(title, scratch_arena));
    XChangeProperty(impl.display,
                    impl.window,
                    impl.atoms.net_wm_name,
                    impl.atoms.utf8_string,
                    8,
                    PropModeReplace,
                    (u8 const*)title.data,
                    (int)title.size);

    return Status::Success;
}

f64 windowing::GetScaleFactor(View const& view) { return view.impl->scale_factor; }

static Status SetWindowSize(View const& view, u32 width, u32 height) {
    return !view.impl->window ? Status::Success
                              : StatusFromXlibReturnCode(
                                    XResizeWindow(view.impl->display, view.impl->window, width, height));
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
    if (status != Status::Success) return status;

    return (hint == SizeHint::Current) ? SetWindowSize(view, width, height) : UpdateSizeHints(view);
}

Span<u8 const> windowing::GetClipboard(View& view, Clipboard clipboard, u32 type_index) {
    auto const display = view.impl->display;
    auto& board = ClipboardBoard(view, clipboard);

    if (type_index != board.accepted_format_index) return {};
    if (clipboard == Clipboard::Drag) return board.data;

    auto const owner = XGetSelectionOwner(display, board.selection);
    if (!owner || owner != board.source) return {};

    return board.data;
}

Status windowing::AcceptOffer(View& view, DataOfferEvent const& offer, u32 type_index) {
    auto& impl = *view.impl;
    auto const display = view.impl->display;
    auto& board = ClipboardBoard(view, offer.clipboard);

    if (type_index >= board.num_formats) return Status::BadParameter;

    board.accepted_format_index = type_index;
    board.accepted_format = board.formats[type_index];

    // The data is requested when it's dropped.
    if (offer.clipboard == Clipboard::Drag) return Status::Success;

    // Request the data in the specified type from the general clipboard.
    XConvertSelection(display,
                      board.selection,
                      board.accepted_format,
                      board.property,
                      impl.window,
                      CurrentTime);

    return Status::Success;
}

Status windowing::Paste(View& view) {
    auto const display = view.impl->display;
    auto const& atoms = view.impl->atoms;
    auto& board = view.impl->clipboard;
    if (!view.impl->window) return Status::Failure;

    // Request a SelectionNotify for TARGETS (the available datatypes).
    XConvertSelection(display,
                      board.selection,
                      atoms.targets,
                      board.property,
                      view.impl->window,
                      CurrentTime);

    return Status::Success;
}

u32 windowing::GetNumClipboardTypes(View const& view, Clipboard clipboard) {
    return (u32)ClipboardBoard(view, clipboard).num_formats;
}

char const* windowing::GetClipboardType(View const& view, Clipboard clipboard, u32 type_index) {
    auto& board = ClipboardBoard(view, clipboard);

    return type_index < board.num_formats ? board.format_strings[type_index] : nullptr;
}

Status windowing::SetClipboard(View& view, char const* type, Span<u8 const> data) {
    auto& impl = *view.impl;
    auto const display = view.impl->display;
    auto& board = view.impl->clipboard;
    if (!impl.window) return Status::Failure;

    auto status = SetBlob(board.data, data);

    if (status == Status::Success) {
        auto const mime_type = type ? type : "text/plain";

        // Wayland clients behind an X11 bridge (like xwayland-satellite) only see the advertised target
        // names as MIME types, while X11 clients expect UTF8_STRING, so advertise text under both
        // conventions.
        if (NullTermStringsEqual(mime_type, "UTF8_STRING") || NullTermStringsEqual(mime_type, "text/plain") ||
            NullTermStringsEqual(mime_type, "text/plain;charset=utf-8")) {
            Atom const formats[] = {
                view.impl->atoms.utf8_string,
                view.impl->atoms.text_plain_utf8,
                view.impl->atoms.text_plain,
            };

            status = SetClipboardFormats(view, board, formats);
        } else {
            Atom const formats[] = {XInternAtom(display, mime_type, False)};

            status = SetClipboardFormats(view, board, formats);
        }

        XSetSelectionOwner(display, board.selection, impl.window, CurrentTime);

        board.source = impl.window;
    }

    return status;
}

Status windowing::SetCursor(View& view, CursorType cursor) {
    auto& impl = *view.impl;
    if (ToInt(cursor) >= k_cursor_names.size) return Status::BadParameter;

    if (!impl.window || impl.cursor == cursor) return Status::Success;

    impl.cursor = cursor;

    return DefineCursor(view, cursor);
}

// =========================================================================================================
// Stub backend
// =========================================================================================================

[[nodiscard]] static Status StubBackendConfigure(View& view) {
    auto& impl = *view.impl;
    auto const display = view.impl->display;
    XVisualInfo pattern {};
    auto num_visuals = 0;

    pattern.screen = impl.screen;
    if (!(impl.visual_info = XGetVisualInfo(display, VisualScreenMask, &pattern, &num_visuals)))
        return Status::BadConfiguration;

    view.hints[ToInt(ViewHint::RedBits)] = impl.visual_info->bits_per_rgb;
    view.hints[ToInt(ViewHint::GreenBits)] = impl.visual_info->bits_per_rgb;
    view.hints[ToInt(ViewHint::BlueBits)] = impl.visual_info->bits_per_rgb;
    view.hints[ToInt(ViewHint::AlphaBits)] = 0;

    return Status::Success;
}

Backend const& windowing::StubBackend() {
    static constexpr Backend k_backend {
        .configure = StubBackendConfigure,
        .create = StubCreate,
        .destroy = StubDestroy,
        .enter = StubEnter,
        .leave = StubLeave,
    };

    return k_backend;
}

// =========================================================================================================
// OpenGL (GLX) backend
// =========================================================================================================

static int GlxHintValue(int value) { return value == k_hint_dont_care ? (int)GLX_DONT_CARE : value; }

static int GlxFbConfigAttribute(Display* display, GLXFBConfig fb_config, int attribute) {
    auto value = 0;
    glXGetFBConfigAttrib(display, fb_config, attribute, &value);
    return value;
}

static Status GlxConfigure(View& view) {
    auto& impl = *view.impl;
    auto const screen = impl.screen;
    auto const display = view.impl->display;

    int const attributes[] = {
        GLX_X_RENDERABLE,   True,
        GLX_X_VISUAL_TYPE,  GLX_TRUE_COLOR,
        GLX_DRAWABLE_TYPE,  GLX_WINDOW_BIT,
        GLX_RENDER_TYPE,    GLX_RGBA_BIT,
        GLX_SAMPLE_BUFFERS, GlxHintValue(view.hints[ToInt(ViewHint::SampleBuffers)]),
        GLX_SAMPLES,        GlxHintValue(view.hints[ToInt(ViewHint::Samples)]),
        GLX_RED_SIZE,       GlxHintValue(view.hints[ToInt(ViewHint::RedBits)]),
        GLX_GREEN_SIZE,     GlxHintValue(view.hints[ToInt(ViewHint::GreenBits)]),
        GLX_BLUE_SIZE,      GlxHintValue(view.hints[ToInt(ViewHint::BlueBits)]),
        GLX_ALPHA_SIZE,     GlxHintValue(view.hints[ToInt(ViewHint::AlphaBits)]),
        GLX_DEPTH_SIZE,     GlxHintValue(view.hints[ToInt(ViewHint::DepthBits)]),
        GLX_STENCIL_SIZE,   GlxHintValue(view.hints[ToInt(ViewHint::StencilBits)]),
        GLX_DOUBLEBUFFER,   GlxHintValue(view.hints[ToInt(ViewHint::DoubleBuffer)]),
        k_x11_none,
    };

    auto num_fb_configs = 0;
    auto const fb_configs = glXChooseFBConfig(display, screen, attributes, &num_fb_configs);
    DEFER { XFree(fb_configs); };
    if (num_fb_configs <= 0) return Status::SetFormatFailed;

    impl.surface.fb_config = fb_configs[0];
    impl.visual_info = glXGetVisualFromFBConfig(display, fb_configs[0]);

    view.hints[ToInt(ViewHint::RedBits)] = GlxFbConfigAttribute(display, fb_configs[0], GLX_RED_SIZE);
    view.hints[ToInt(ViewHint::GreenBits)] = GlxFbConfigAttribute(display, fb_configs[0], GLX_GREEN_SIZE);
    view.hints[ToInt(ViewHint::BlueBits)] = GlxFbConfigAttribute(display, fb_configs[0], GLX_BLUE_SIZE);
    view.hints[ToInt(ViewHint::AlphaBits)] = GlxFbConfigAttribute(display, fb_configs[0], GLX_ALPHA_SIZE);
    view.hints[ToInt(ViewHint::DepthBits)] = GlxFbConfigAttribute(display, fb_configs[0], GLX_DEPTH_SIZE);
    view.hints[ToInt(ViewHint::StencilBits)] = GlxFbConfigAttribute(display, fb_configs[0], GLX_STENCIL_SIZE);
    view.hints[ToInt(ViewHint::SampleBuffers)] =
        GlxFbConfigAttribute(display, fb_configs[0], GLX_SAMPLE_BUFFERS);
    view.hints[ToInt(ViewHint::Samples)] = GlxFbConfigAttribute(display, fb_configs[0], GLX_SAMPLES);
    view.hints[ToInt(ViewHint::DoubleBuffer)] =
        GlxFbConfigAttribute(display, fb_configs[0], GLX_DOUBLEBUFFER);

    return Status::Success;
}

[[nodiscard]] static Status GlxEnter(View& view, ExposeEvent const*) {
    auto const& surface = view.impl->surface;
    auto const display = view.impl->display;
    if (!surface.context || !view.impl->window) return Status::Failure;

    return glXMakeCurrent(display, view.impl->window, surface.context) ? Status::Success : Status::Failure;
}

[[nodiscard]] static Status GlxLeave(View& view, ExposeEvent const* expose) {
    auto const display = view.impl->display;

    if (expose && view.hints[ToInt(ViewHint::DoubleBuffer)]) glXSwapBuffers(display, view.impl->window);

    return glXMakeCurrent(display, k_x11_none, nullptr) ? Status::Success : Status::Failure;
}

static Status GlxCreate(View& view) {
    auto& impl = *view.impl;
    auto& surface = impl.surface;
    auto const display = view.impl->display;
    auto const fb_config = surface.fb_config;

    int const context_attributes[] = {
        GLX_CONTEXT_MAJOR_VERSION_ARB,
        view.hints[ToInt(ViewHint::ContextVersionMajor)],

        GLX_CONTEXT_MINOR_VERSION_ARB,
        view.hints[ToInt(ViewHint::ContextVersionMinor)],

        GLX_CONTEXT_FLAGS_ARB,
        view.hints[ToInt(ViewHint::ContextDebug)] ? GLX_CONTEXT_DEBUG_BIT_ARB : 0,

        GLX_CONTEXT_PROFILE_MASK_ARB,
        view.hints[ToInt(ViewHint::ContextApi)] == k_hint_opengl_es_api
            ? GLX_CONTEXT_ES2_PROFILE_BIT_EXT
            : (view.hints[ToInt(ViewHint::ContextProfile)] == k_hint_opengl_compatibility_profile
                   ? GLX_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB
                   : GLX_CONTEXT_CORE_PROFILE_BIT_ARB),
        0,
    };

    auto const extensions = FromNullTerminated(glXQueryExtensionsString(display, view.impl->screen));

    // Try to create a modern context.
    if (ContainsSpan(extensions, "GLX_ARB_create_context"_s)) {
        auto const create_context_attribs =
            (PFNGLXCREATECONTEXTATTRIBSARBPROC)glXGetProcAddress((u8 const*)"glXCreateContextAttribsARB");

        surface.context = create_context_attribs(display, fb_config, nullptr, True, context_attributes);
    }

    // If that failed, fall back to the legacy API.
    if (!surface.context)
        surface.context = glXCreateNewContext(display, fb_config, GLX_RGBA_TYPE, nullptr, True);

    if (!surface.context) return Status::CreateContextFailed;

    if (ContainsSpan(extensions, "GLX_EXT_swap_control"_s)) {
        auto const swap_interval_ext =
            (PFNGLXSWAPINTERVALEXTPROC)glXGetProcAddress((u8 const*)"glXSwapIntervalEXT");

        // Some drivers (NVidia) require the context to be entered here.
        if (auto const status = GlxEnter(view, nullptr); status != Status::Success) return status;

        // Set the swap interval if a specific value was requested.
        if (view.hints[ToInt(ViewHint::SwapInterval)] != k_hint_dont_care)
            swap_interval_ext(display, impl.window, view.hints[ToInt(ViewHint::SwapInterval)]);

        // Get the actual current swap interval.
        glXQueryDrawable(display,
                         impl.window,
                         GLX_SWAP_INTERVAL_EXT,
                         (u32*)&view.hints[ToInt(ViewHint::SwapInterval)]);

        if (auto const status = GlxLeave(view, nullptr); status != Status::Success) return status;
    }

    return !glXGetConfig(display,
                         impl.visual_info,
                         GLX_DOUBLEBUFFER,
                         &view.hints[ToInt(ViewHint::DoubleBuffer)])
               ? Status::Success
               : Status::UnknownError;
}

static void GlxDestroy(View& view) {
    auto& surface = view.impl->surface;
    if (surface.context) glXDestroyContext(view.impl->display, surface.context);
    surface = {};
}

Backend const& windowing::GlBackend() {
    static constexpr Backend k_backend {
        .configure = GlxConfigure,
        .create = GlxCreate,
        .destroy = GlxDestroy,
        .enter = GlxEnter,
        .leave = GlxLeave,
    };

    return k_backend;
}

// =========================================================================================================
// Tests
// =========================================================================================================

struct TestDropTarget {
    View* view;
    bool accepts;
    u32 num_offers;
    u32 num_data;
    f64 x;
    f64 y;
    BoundedString<128> uri_list;
    bool unrealized;
};

static Status TestDropTargetEventHandler(View& view, Event const& event) {
    auto& target = *(TestDropTarget*)GetHandle(view);
    if (event.type == EventType::Unrealize) target.unrealized = true;
    if (event.type == EventType::DataOffer && event.offer.clipboard == Clipboard::Drag) {
        ++target.num_offers;
        target.x = event.offer.x;
        target.y = event.offer.y;
        if (target.accepts)
            for (auto const type_index : Range(GetNumClipboardTypes(view, Clipboard::Drag)))
                if (NullTermStringsEqual(GetClipboardType(view, Clipboard::Drag, type_index),
                                         "text/uri-list"))
                    return AcceptOffer(view, event.offer, type_index);
    }
    if (event.type == EventType::Data && event.data.clipboard == Clipboard::Drag) {
        ++target.num_data;
        auto const data = GetClipboard(view, Clipboard::Drag, event.data.type_index);
        AssignTruncating(target.uri_list, String {(char const*)data.data, data.size});
    }
    return Status::Success;
}

// Plays the part of another program: it has its own connection to the display.
struct TestDragSource {
    Display* display;
    Window window;
    Window target;
};

static void SendFromTestSource(TestDragSource const& source, char const* type, Array<long, 5> data) {
    XEvent xevent {.type = ClientMessage};
    xevent.xclient.window = source.target;
    xevent.xclient.message_type = XInternAtom(source.display, type, False);
    xevent.xclient.format = 32;
    for (auto const data_index : Range(data.size))
        xevent.xclient.data.l[data_index] = data[data_index];
    XSendEvent(source.display, source.target, False, NoEventMask, &xevent);
    XSync(source.display, False);
}

// Updates the view until the source gets an event of the type.
static Optional<XEvent> WaitForTestSourceEvent(TestDragSource const& source, View& view, int type) {
    for (auto _ : Range(200)) {
        Update(view, 0.0);
        XSync(source.display, False);
        XEvent xevent;
        if (XCheckTypedWindowEvent(source.display, source.window, type, &xevent)) return xevent;
        SleepThisThread(5);
    }
    return k_nullopt;
}

// Returns null if there isn't one.
static Display* OpenTestDisplay(tests::Tester& tester) {
    if (GetEnvironmentVariable("DISPLAY"_s, tester.scratch_arena)) {
        // Xvfb resets when its last client leaves, which we are at the end of each subcase. It refuses
        // connections until that's done.
        for (auto _ : Range(20)) {
            if (auto const display = XOpenDisplay(nullptr)) return display;
            SleepThisThread(50);
        }
    }
    tester.log.Info("Skipping: there's no X display");
    return nullptr;
}

// The windows are never shown, so this doesn't get in the way of anyone who is using the computer.
TEST_CASE(TestX11Windowing) {
    TestDragSource source {.display = OpenTestDisplay(tester)};
    if (!source.display) return k_success;
    DEFER { XCloseDisplay(source.display); };

    auto const root = DefaultRootWindow(source.display);
    source.window = XCreateSimpleWindow(source.display, root, 0, 0, 10, 10, 0, 0, 0);
    auto const host_window = XCreateSimpleWindow(source.display, root, 30, 40, 200, 200, 0, 0, 0);
    XSync(source.display, False);

    TestDropTarget target {.view = NewView(), .accepts = true};
    REQUIRE(target.view);
    auto& view = *target.view;
    DEFER { FreeView(view); };
    SetHandle(view, &target);
    SetBackend(view, StubBackend());
    SetEventFunc(view, TestDropTargetEventHandler);
    SetViewString(view, StringHint::ClassName, "FloeWindowingTest"_s);
    SetSizeHint(view, SizeHint::Default, 200, 200);
    SetPositionHint(view, PositionHint::Default, 0, 0);
    REQUIRE(SetParent(view, (NativeView)host_window) == Status::Success);
    CHECK(SetAcceptsFileDrops(view, true) == Status::Failure);
    REQUIRE(Realize(view) == Status::Success);
    source.target = (Window)GetNativeView(view);

    SUBCASE("drag and drop") {
        CHECK(SetAcceptsFileDrops(view, true) == Status::Success);
        XSync(view.impl->display, False);

        auto const atom = [&](char const* name) { return (long)XInternAtom(source.display, name, False); };
        auto const enter = [&]() {
            SendFromTestSource(source,
                               "XdndEnter",
                               {(long)source.window, 5l << 24, atom("text/html"), atom("text/uri-list"), 0l});
        };
        auto const move_and_get_status = [&](long x, long y) {
            SendFromTestSource(source,
                               "XdndPosition",
                               {(long)source.window, 0l, (x << 16) | y, 1000l, atom("XdndActionMove")});
            return WaitForTestSourceEvent(source, view, ClientMessage);
        };
        auto const drop = [&]() {
            SendFromTestSource(source, "XdndDrop", {(long)source.window, 0l, (long)CurrentTime, 0l, 0l});
        };

        SUBCASE("accepted") {
            enter();
            auto const status_event = move_and_get_status(35, 47);
            REQUIRE(status_event);
            auto const& status = *status_event;
            CHECK_EQ((long)status.xclient.message_type, atom("XdndStatus"));
            CHECK_EQ((Window)status.xclient.data.l[0], source.target);
            CHECK_EQ(status.xclient.data.l[1] & 1, 1l);
            CHECK_EQ(status.xclient.data.l[4], atom("XdndActionCopy"));
            CHECK_EQ(target.x, 5.0);
            CHECK_EQ(target.y, 7.0);

            // Nothing is sent until it's dropped.
            CHECK_EQ(target.num_offers, 1u);
            CHECK_EQ(target.num_data, 0u);

            constexpr auto k_uris = "file:///a%20b\r\n"_s;
            XSetSelectionOwner(source.display,
                               XInternAtom(source.display, "XdndSelection", False),
                               source.window,
                               CurrentTime);
            drop();
            auto const request_event = WaitForTestSourceEvent(source, view, SelectionRequest);
            REQUIRE(request_event);
            auto const& request = *request_event;
            CHECK_EQ((long)request.xselectionrequest.target, atom("text/uri-list"));

            bool has_data = true;
            SUBCASE("with data") {}
            SUBCASE("source can't convert") { has_data = false; }

            auto const& r = request.xselectionrequest;
            if (has_data)
                XChangeProperty(source.display,
                                r.requestor,
                                r.property,
                                r.target,
                                8,
                                PropModeReplace,
                                (u8 const*)k_uris.data,
                                (int)k_uris.size);
            XEvent reply {.type = SelectionNotify};
            reply.xselection.requestor = r.requestor;
            reply.xselection.selection = r.selection;
            reply.xselection.target = r.target;
            reply.xselection.property = has_data ? r.property : k_x11_none;
            reply.xselection.time = r.time;
            XSendEvent(source.display, r.requestor, False, NoEventMask, &reply);

            auto const finished_event = WaitForTestSourceEvent(source, view, ClientMessage);
            REQUIRE(finished_event);
            auto const& finished = *finished_event;
            CHECK_EQ((long)finished.xclient.message_type, atom("XdndFinished"));
            CHECK_EQ(finished.xclient.data.l[1] & 1, has_data ? 1l : 0l);
            CHECK_EQ(finished.xclient.data.l[2], has_data ? atom("XdndActionCopy") : 0l);
            CHECK_EQ(target.num_data, has_data ? 1u : 0u);
            if (has_data) CHECK_EQ(String {target.uri_list}, k_uris);
        }

        SUBCASE("each position is a new decision, and a refused drop is answered") {
            enter();
            REQUIRE(move_and_get_status(35, 47).HasValue());
            target.accepts = false;
            auto const status_event = move_and_get_status(36, 47);
            REQUIRE(status_event);
            auto const& status = *status_event;
            CHECK_EQ(status.xclient.data.l[1] & 1, 0l);
            CHECK_EQ(status.xclient.data.l[4], 0l);
            drop();
            auto const finished_event = WaitForTestSourceEvent(source, view, ClientMessage);
            REQUIRE(finished_event);
            auto const& finished = *finished_event;
            CHECK_EQ((long)finished.xclient.message_type, atom("XdndFinished"));
            CHECK_EQ(finished.xclient.data.l[1] & 1, 0l);
            CHECK_EQ(target.num_data, 0u);
        }

        SUBCASE("leaving ends the drag") {
            enter();
            REQUIRE(move_and_get_status(35, 47).HasValue());
            SendFromTestSource(source, "XdndLeave", {(long)source.window, 0l, 0l, 0l, 0l});
            Update(view, 0.0);
            CHECK_EQ(GetNumClipboardTypes(view, Clipboard::Drag), 0u);
            CHECK_EQ(target.num_data, 0u);
        }
    }

    SUBCASE("realizing again") {
        for (auto _ : Range(3)) {
            CHECK(Realize(view) == Status::Failure);
            CHECK(Unrealize(view) == Status::Success);
            REQUIRE(Realize(view) == Status::Success);
        }
    }

    SUBCASE("strings") {
        Array<char, k_max_view_string_size + 1> too_long;
        FillMemory(too_long.data, 'a', too_long.size);
        CHECK(SetViewString(view, StringHint::WindowTitle, too_long) == Status::BadParameter);
        CHECK(SetViewString(view, StringHint::WindowTitle, "\xFF"_s) == Status::BadParameter);
        CHECK(SetViewString(view, StringHint::WindowTitle, "caf\xC3\xA9"_s) == Status::Success);
        XSync(view.impl->display, False);

        char* title = nullptr;
        REQUIRE(XFetchName(source.display, source.target, &title));
        DEFER { XFree(title); };
        CHECK_EQ(FromNullTerminated(title), "caf\xC3\xA9"_s);
    }

    SUBCASE("the host destroys its window first") {
        XDestroyWindow(source.display, host_window);
        XSync(source.display, False);
        for (auto _ : Range(200)) {
            Update(view, 0.0);
            if (!GetNativeView(view)) break;
            SleepThisThread(5);
        }
        CHECK(!GetNativeView(view));

        // An X error would exit the process.
        CHECK(Hide(view) == Status::Success);
        SetSizeHint(view, SizeHint::Current, 100, 100);
        SetCursor(view, CursorType::Hand);
        CHECK(SetAcceptsFileDrops(view, true) == Status::Failure);
        Paste(view);
        Update(view, 0.0);
        XSync(view.impl->display, False);
        CHECK(Realize(view) == Status::Failure);

        CHECK(!target.unrealized);
        CHECK(Unrealize(view) == Status::Success);
        CHECK(target.unrealized);
        CHECK(Unrealize(view) == Status::Failure);
        XSync(view.impl->display, False);
    }

    return k_success;
}

struct TestPasteTarget {
    BoundedString<128> text;
    u32 num_data;
};

static Status TestPasteTargetEventHandler(View& view, Event const& event) {
    auto& target = *(TestPasteTarget*)GetHandle(view);
    if (event.type == EventType::DataOffer && event.offer.clipboard == Clipboard::General)
        for (auto const type_index : Range(GetNumClipboardTypes(view, Clipboard::General)))
            if (NullTermStringsEqual(GetClipboardType(view, Clipboard::General, type_index), "text/plain"))
                return AcceptOffer(view, event.offer, type_index);
    if (event.type == EventType::Data && event.data.clipboard == Clipboard::General) {
        ++target.num_data;
        auto const data = GetClipboard(view, Clipboard::General, event.data.type_index);
        AssignTruncating(target.text, String {(char const*)data.data, data.size});
    }
    return Status::Success;
}

TEST_CASE(TestX11Clipboard) {
    TestDragSource other_program {};
    other_program.display = OpenTestDisplay(tester);
    if (!other_program.display) return k_success;
    auto const display = other_program.display;
    DEFER { XCloseDisplay(display); };

    other_program.window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 10, 10, 0, 0, 0);
    XSync(display, False);
    auto const atom = [&](char const* name) { return XInternAtom(display, name, False); };

    auto const view_ptr = NewView();
    REQUIRE(view_ptr);
    auto& view = *view_ptr;
    DEFER { FreeView(view); };
    TestPasteTarget target {};
    SetHandle(view, &target);
    SetBackend(view, StubBackend());
    SetEventFunc(view, TestPasteTargetEventHandler);
    SetSizeHint(view, SizeHint::Default, 200, 200);
    REQUIRE(Realize(view) == Status::Success);

    auto const paste = [&]() {
        target = {};
        Paste(view);
        XSync(view.impl->display, False);
    };

    SUBCASE("copy") {
        constexpr auto k_text = "caf\xC3\xA9"_s;
        REQUIRE(SetClipboard(view, "UTF8_STRING", k_text.ToConstByteSpan()) == Status::Success);
        XSync(view.impl->display, False);

        auto const property = atom("FLOE_TEST");
        auto const request = [&](Atom type) -> Optional<XSelectionEvent> {
            XConvertSelection(display, atom("CLIPBOARD"), type, property, other_program.window, CurrentTime);
            XSync(display, False);
            auto const reply = WaitForTestSourceEvent(other_program, view, SelectionNotify);
            if (!reply) return k_nullopt;
            return reply->xselection;
        };
        auto const received = [&](Atom type, int format) -> String {
            Atom actual_type = 0;
            auto actual_format = 0;
            unsigned long num_items = 0;
            unsigned long bytes_after = 0;
            unsigned char* value = nullptr;
            XGetWindowProperty(display,
                               other_program.window,
                               property,
                               0,
                               1000,
                               True,
                               type,
                               &actual_type,
                               &actual_format,
                               &num_items,
                               &bytes_after,
                               &value);
            DEFER { XFree(value); };
            if (actual_format != format) return {};
            // Xlib gives items of format 32 as longs.
            auto const item_size = format == 32 ? sizeof(long) : sizeof(char);
            return tester.scratch_arena.Clone(String {(char const*)value, num_items * item_size});
        };

        auto const targets_reply = request(atom("TARGETS"));
        REQUIRE(targets_reply);
        REQUIRE(targets_reply->property != k_x11_none);
        auto const target_bytes = received(XA_ATOM, 32);
        Span<Atom const> const targets {(Atom const*)(void const*)target_bytes.data,
                                        target_bytes.size / sizeof(Atom)};

        for (auto const name : Array {"UTF8_STRING", "text/plain;charset=utf-8", "text/plain"}) {
            CAPTURE(name);
            CHECK(Contains(targets, atom(name)));
            auto const reply = request(atom(name));
            REQUIRE(reply);
            CHECK(reply->property != k_x11_none);
            CHECK_EQ(received(atom(name), 8), k_text);
        }

        auto const refused = request(atom("image/png"));
        REQUIRE(refused);
        CHECK(refused->property == k_x11_none);

        // Pasting our own text leaves it there to be pasted again.
        for (auto _ : Range(2)) {
            paste();
            for (auto _ : Range(200)) {
                Update(view, 0.0);
                if (target.num_data) break;
                SleepThisThread(5);
            }
            CHECK_EQ(target.num_data, 1u);
            CHECK_EQ(String {target.text}, k_text);
        }
    }

    SUBCASE("paste from another program") {
        XSetSelectionOwner(display, atom("CLIPBOARD"), other_program.window, CurrentTime);
        XSync(display, False);

        auto const answer = [&](Atom type, int format, void const* data, int num_items) -> bool {
            auto const request_event = WaitForTestSourceEvent(other_program, view, SelectionRequest);
            if (!request_event) return false;
            auto const& request = request_event->xselectionrequest;
            XChangeProperty(display,
                            request.requestor,
                            request.property,
                            type,
                            format,
                            PropModeReplace,
                            (u8 const*)data,
                            num_items);
            XEvent reply {.type = SelectionNotify};
            reply.xselection.requestor = request.requestor;
            reply.xselection.selection = request.selection;
            reply.xselection.target = request.target;
            reply.xselection.property = request.property;
            reply.xselection.time = request.time;
            XSendEvent(display, request.requestor, False, NoEventMask, &reply);
            XSync(display, False);
            return true;
        };
        auto const text_target = atom("UTF8_STRING");

        paste();
        REQUIRE(answer(XA_ATOM, 32, &text_target, 1));
        REQUIRE(answer(text_target, 8, "first", 5));
        Update(view, 0.0);
        CHECK_EQ(String {target.text}, "first"_s);

        // A large copy is sent in chunks, which we don't support. It mustn't paste the previous text.
        paste();
        REQUIRE(answer(XA_ATOM, 32, &text_target, 1));
        long const total_size = 10'000'000;
        REQUIRE(answer(atom("INCR"), 32, &total_size, 1));
        Update(view, 0.0);
        CHECK_EQ(String {target.text}, ""_s);

        // Nothing is asked for if there's no text, or if the list isn't made of atoms.
        auto const image_target = atom("image/png");
        paste();
        REQUIRE(answer(XA_ATOM, 32, &image_target, 1));
        Update(view, 0.0);
        CHECK_EQ(target.num_data, 0u);

        paste();
        REQUIRE(answer(XA_ATOM, 8, "abc", 3));
        Update(view, 0.0);
        CHECK_EQ(target.num_data, 0u);
    }

    return k_success;
}

struct TestTimerCounts {
    Array<u32, 3> num_ticks;
    bool stop_in_handler;
};

TEST_CASE(TestX11Timers) {
    // Keeps the X server from resetting, and tells us if there is one.
    auto const display = OpenTestDisplay(tester);
    if (!display) return k_success;
    DEFER { XCloseDisplay(display); };

    auto const view_ptr = NewView();
    REQUIRE(view_ptr);
    auto& view = *view_ptr;
    DEFER { FreeView(view); };
    if (!view.impl->sync_supported) {
        tester.log.Info("Skipping: the X server has no timers");
        return k_success;
    }

    TestTimerCounts counts {};
    SetHandle(view, &counts);
    SetBackend(view, StubBackend());
    SetEventFunc(view, [](View& event_view, Event const& event) {
        auto& event_counts = *(TestTimerCounts*)GetHandle(event_view);
        if (event.type == EventType::Timer) {
            ++event_counts.num_ticks[event.timer.id];
            if (event_counts.stop_in_handler) StopTimer(event_view, event.timer.id);
        }
        return Status::Success;
    });

    auto const wait_for_ticks = [&](u32 id, u32 num_ticks) {
        for (auto _ : Range(400)) {
            Update(view, 0.0);
            if (counts.num_ticks[id] >= num_ticks) return true;
            SleepThisThread(5);
        }
        return false;
    };

    SUBCASE("starting an existing timer replaces it") {
        CHECK(StartTimer(view, 1, 1000) == Status::Success);
        CHECK(StartTimer(view, 1, 0.01) == Status::Success);
        CHECK_EQ(view.impl->timers.size, 1u);
        CHECK(wait_for_ticks(1, 2));
        CHECK(StopTimer(view, 1) == Status::Success);
        CHECK(StopTimer(view, 1) == Status::Failure);
    }

    SUBCASE("a handler can stop its timer") {
        counts.stop_in_handler = true;
        for (auto const id : Range<uintptr>(3))
            REQUIRE(StartTimer(view, id, 0.01) == Status::Success);
        for (auto const id : Range(3u))
            CHECK(wait_for_ticks(id, 1));
        CHECK_EQ(view.impl->timers.size, 0u);
    }

    SUBCASE("there is a limit") {
        for (auto const id : Range<uintptr>(view.impl->timers.Capacity()))
            REQUIRE(StartTimer(view, id, 1000) == Status::Success);
        CHECK(StartTimer(view, view.impl->timers.Capacity(), 1000) == Status::Failure);
        CHECK(StartTimer(view, 0, 1000) == Status::Success);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterX11WindowingTests) {
    REGISTER_TEST(TestX11Timers);
    REGISTER_TEST(TestX11Windowing);
    REGISTER_TEST(TestX11Clipboard);
}
