// Copyright 2011-2012 Ben Loftis, Harrison Consoles
// Copyright 2012-2021 David Robillard <d@drobilla.net>
// Copyright 2012-2022 David Robillard <d@drobilla.net>
// Copyright 2012-2023 David Robillard <d@drobilla.net>
// Copyright 2013 Robin Gareus <robin@gareus.org>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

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
    Atom text_uri_list;
};

struct X11Timer {
    XID alarm;
    View* view;
    uintptr id;
};

struct X11Clipboard {
    Atom selection;
    Atom property;
    Window source;
    Atom* formats;
    char** format_strings;
    unsigned long num_formats;
    u32 accepted_format_index;
    Atom accepted_format;
    Blob data;
};

struct windowing::WorldInternals {
    Display* display;
    X11Atoms atoms;
    XIM xim;
    f64 scale_factor;
    X11Timer* timers;
    usize num_timers;
    XID server_time_counter;
    int sync_event_base;
    bool sync_supported;
    bool dispatching_events;
};

struct windowing::ViewInternals {
    XVisualInfo* visual_info;
    Window window;
    Colormap colormap;
    XIC xic;
    Surface* surface;
    Event pending_configure;
    Event pending_expose;
    X11Clipboard clipboard;
    int screen;
    char const* cursor_name;
    bool mapped;
};

struct GlxSurface {
    GLXFBConfig fb_config;
    GLXContext context;
};

constexpr u32 k_no_accepted_format = LargestRepresentableValue<u32>();

constexpr char const* k_cursor_names[ToInt(CursorType::Count)] = {
    "default", // Arrow
    "text", // Caret
    "crosshair", // Crosshair
    "pointer", // Hand
    "not-allowed", // No
    "sb_h_double_arrow", // LeftRight
    "sb_v_double_arrow", // UpDown
    "size_fdiag", // UpLeftDownRight
    "size_bdiag", // UpRightDownLeft
    "all-scroll", // AllScroll
};

// Careful, Xlib returns are wildly inconsistent, often undocumented, and sometimes even use misleading types
// (for example, a Status that is actually used as a boolean). The only way to know for a given function is to
// read the source. For the most part, though, being a remote display protocol, errors are handled
// asynchronously and return values mean nothing.
static Status StatusFromXlibReturnCode(int return_code) {
    return return_code ? Status::Success : Status::UnknownError;
}

static bool InitXSync(WorldInternals* impl) {
    auto sync_major = 0;
    auto sync_minor = 0;
    auto error_base = 0;
    XSyncSystemCounter* counters = nullptr;
    auto num_counters = 0;

    if (XSyncQueryExtension(impl->display, &impl->sync_event_base, &error_base) &&
        XSyncInitialize(impl->display, &sync_major, &sync_minor) &&
        (counters = XSyncListSystemCounters(impl->display, &num_counters))) {
        for (auto const counter_index : Range(num_counters)) {
            if (!strcmp(counters[counter_index].name, "SERVERTIME")) {
                impl->server_time_counter = counters[counter_index].counter;
                impl->sync_supported = true;
                break;
            }
        }

        XSyncFreeSystemCounterList(counters);
    }

    return false;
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
                if (!type || !strcmp(type, "String")) {
                    char* end = nullptr;
                    auto const xft_dpi = strtod(value.addr, &end);
                    if (xft_dpi > 0.0 && xft_dpi < HUGE_VAL) dpi = xft_dpi;
                }
            }

            XrmDestroyDatabase(database);
        }
    }

    return dpi / 96.0;
}

WorldInternals* windowing::InitWorldInternals(WorldType type, WorldFlags flags) {
    if (type == WorldType::Program && (flags & k_world_flag_threads)) XInitThreads();

    auto const display = XOpenDisplay(nullptr);
    if (!display) return nullptr;

    auto const impl = (WorldInternals*)calloc(1, sizeof(WorldInternals));
    if (!impl) {
        XCloseDisplay(display);
        return nullptr;
    }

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
    impl->atoms.text_uri_list = XInternAtom(display, "text/uri-list", False);

    // Open the input method.
    XSetLocaleModifiers("");
    if (!(impl->xim = XOpenIM(display, nullptr, nullptr, nullptr))) {
        XSetLocaleModifiers("@im=");
        impl->xim = XOpenIM(display, nullptr, nullptr, nullptr);
    }

    XrmInitialize();
    InitXSync(impl);
    XFlush(display);

    return impl;
}

void* windowing::GetNativeWorld(World* world) { return world->impl->display; }

ViewInternals* windowing::InitViewInternals(World* world) {
    auto const impl = (ViewInternals*)calloc(1, sizeof(ViewInternals));
    if (!impl) return nullptr;

    impl->clipboard.selection = world->impl->atoms.clipboard;
    impl->clipboard.property = XA_PRIMARY;

    impl->cursor_name = k_cursor_names[ToInt(CursorType::Arrow)];

    return impl;
}

static Status PollX11Socket(World* world, f64 timeout) {
    if (XPending(world->impl->display) > 0) return Status::Success;

    auto const fd = ConnectionNumber(world->impl->display);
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

static View* FindView(World* world, Window window) {
    for (auto const view_index : Range(world->num_views))
        if (world->views[view_index]->impl->window == window) return world->views[view_index];

    return nullptr;
}

static Status UpdateSizeHints(View const* view) {
    if (!view->impl->window) return Status::Success;

    auto const display = view->world->impl->display;
    XSizeHints size_hints {};

    if (!view->hints[ToInt(ViewHint::Resizable)]) {
        auto size = view->size_hints[ToInt(SizeHint::Current)];
        if (view->last_configure.type == EventType::Configure) {
            size.width = view->last_configure.width;
            size.height = view->last_configure.height;
        }
        if (!IsValidSize(size.width, size.height)) size = view->size_hints[ToInt(SizeHint::Default)];

        size_hints.flags = PBaseSize | PMinSize | PMaxSize;
        size_hints.base_width = (int)size.width;
        size_hints.base_height = (int)size.height;
        size_hints.min_width = (int)size.width;
        size_hints.min_height = (int)size.height;
        size_hints.max_width = (int)size.width;
        size_hints.max_height = (int)size.height;
    } else {
        // Avoid setting PBaseSize for top level views to avoid window manager bugs.
        auto const default_size = view->size_hints[ToInt(SizeHint::Default)];
        if (IsValidArea(default_size) && view->parent) {
            size_hints.flags |= PBaseSize;
            size_hints.base_width = default_size.width;
            size_hints.base_height = default_size.height;
        }

        auto const min_size = view->size_hints[ToInt(SizeHint::Min)];
        if (IsValidArea(min_size)) {
            size_hints.flags |= PMinSize;
            size_hints.min_width = min_size.width;
            size_hints.min_height = min_size.height;
        }

        auto const max_size = view->size_hints[ToInt(SizeHint::Max)];
        if (IsValidArea(max_size)) {
            size_hints.flags |= PMaxSize;
            size_hints.max_width = max_size.width;
            size_hints.max_height = max_size.height;
        }

        auto const fixed_aspect = view->size_hints[ToInt(SizeHint::FixedAspect)];
        if (IsValidArea(fixed_aspect)) {
            size_hints.flags |= PAspect;
            size_hints.min_aspect.x = fixed_aspect.width;
            size_hints.min_aspect.y = fixed_aspect.height;
            size_hints.max_aspect.x = fixed_aspect.width;
            size_hints.max_aspect.y = fixed_aspect.height;
        }
    }

    XSetWMNormalHints(display, view->impl->window, &size_hints);
    return Status::Success;
}

static Status DefineCursorName(View* view, char const* name) {
    auto const impl = view->impl;
    auto const display = view->world->impl->display;

    auto theme = (char const*)XcursorGetTheme(display);
    // If that fails (like on Linux Mint 21.1), "default" usually works.
    if (!theme) theme = "default";

    auto const size = XcursorGetDefaultSize(display);
    auto const image = XcursorLibraryLoadImage(name, theme, size);
    if (!image) return Status::BadParameter;

    auto const cursor = XcursorImageLoadCursor(display, image);
    XcursorImageDestroy(image);
    if (!cursor) return Status::UnknownError;

    XDefineCursor(display, impl->window, cursor);
    XFreeCursor(display, cursor);
    return Status::Success;
}

static void ClearClipboard(X11Clipboard* board) {
    for (auto const format_index : Range(board->num_formats)) {
        free(board->format_strings[format_index]);
        board->format_strings[format_index] = nullptr;
    }

    board->source = k_x11_none;
    board->num_formats = 0;
    board->accepted_format_index = k_no_accepted_format;
    board->accepted_format = k_x11_none;
    board->data.len = 0;
}

Point windowing::GetAncestorCenter(View const* view) {
    auto const display = view->world->impl->display;
    auto const screen = view->impl->screen;
    XWindowAttributes ancestor_attributes {};
    XGetWindowAttributes(display, RootWindow(display, screen), &ancestor_attributes);

    return {
        .x = (s16)(ancestor_attributes.x + (ancestor_attributes.width / 2)),
        .y = (s16)(ancestor_attributes.y + (ancestor_attributes.height / 2)),
    };
}

Status windowing::Realize(View* view) {
    auto const impl = view->impl;
    auto const world = view->world;
    auto const atoms = &view->world->impl->atoms;
    auto const display = world->impl->display;
    auto const screen = DefaultScreen(display);
    auto const root = RootWindow(display, screen);
    auto const parent = view->parent ? (Window)view->parent : root;
    XSetWindowAttributes attributes {};
    auto status = Status::Success;

    // Ensure that we're unrealized.
    if (impl->window) return Status::Failure;

    if ((status = PreRealize(view)) != Status::Success) return status;

    // Configure the backend to get the visual info.
    impl->screen = screen;
    if ((status = view->backend->configure(view)) != Status::Success || !impl->visual_info) {
        view->backend->destroy(view);
        return status != Status::Success ? status : Status::BackendFailed;
    }

    impl->colormap = XCreateColormap(display, parent, impl->visual_info->visual, AllocNone);
    attributes.colormap = impl->colormap;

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

    impl->window = XCreateWindow(display,
                                 parent,
                                 initial_position.x,
                                 initial_position.y,
                                 initial_size.width,
                                 initial_size.height,
                                 0,
                                 impl->visual_info->depth,
                                 InputOutput,
                                 impl->visual_info->visual,
                                 CWColormap | CWEventMask,
                                 &attributes);

    // Create the backend drawing context/surface.
    if ((status = view->backend->create(view)) != Status::Success) {
        view->backend->destroy(view);
        XDestroyWindow(display, impl->window);
        impl->window = k_x11_none;
        XFreeColormap(display, impl->colormap);
        impl->colormap = k_x11_none;
        XFree(impl->visual_info);
        impl->visual_info = nullptr;
        return status;
    }

    auto const window_type = atoms->net_wm_window_type_normal;
    XChangeProperty(display,
                    impl->window,
                    atoms->net_wm_window_type,
                    XA_ATOM,
                    32,
                    PropModeReplace,
                    (unsigned char const*)&window_type,
                    1);

    auto const class_name = world->strings[ToInt(StringHint::ClassName)];
    XClassHint class_hint {.res_name = class_name, .res_class = class_name};
    XSetClassHint(display, impl->window, &class_hint);
    SetViewString(view, StringHint::WindowTitle, view->strings[ToInt(StringHint::WindowTitle)]);
    UpdateSizeHints(view);

    // Set PID and hostname so the window manager can access our process.
    char hostname[256] = {};
    auto const pid = (long)getpid();
    if (pid > 0 && !gethostname(hostname, sizeof(hostname))) {
        hostname[sizeof(hostname) - 1] = '\0';
        XChangeProperty(display,
                        impl->window,
                        atoms->wm_client_machine,
                        XA_STRING,
                        8,
                        PropModeReplace,
                        (u8 const*)hostname,
                        (int)strlen(hostname));

        XChangeProperty(display,
                        impl->window,
                        atoms->net_wm_pid,
                        XA_CARDINAL,
                        32,
                        PropModeReplace,
                        (u8 const*)&pid,
                        1);
    }

    // Embedded views don't take WM_DELETE_WINDOW.
    Atom protocols[] = {atoms->net_wm_ping, atoms->wm_delete_window};
    XSetWMProtocols(display, impl->window, protocols, (parent == root) ? 2 : 1);

    // Create the input context.
    if (world->impl->xim) {
        impl->xic = XCreateIC(world->impl->xim,
                              XNInputStyle,
                              XIMPreeditNothing | XIMStatusNothing,
                              XNClientWindow,
                              impl->window,
                              XNFocusWindow,
                              impl->window,
                              (XIM) nullptr);
    }

    status = DispatchSimpleEvent(view, EventType::Realize);

    // Arrow is the recorded cursor from creation, but it has to be applied to the new window.
    DefineCursorName(view, impl->cursor_name);

    // CLAP hosts embed us using the XEMBED protocol.
    if (view->parent) {
        constexpr long k_xembed_protocol_version = 0;
        constexpr long k_xembed_flags = 0;
        long const embed_info[] = {k_xembed_protocol_version, k_xembed_flags};
        XChangeProperty(display,
                        impl->window,
                        atoms->xembed_info,
                        atoms->xembed_info,
                        32,
                        PropModeReplace,
                        (u8 const*)embed_info,
                        2);
    }

    // Flush before returning for two reasons: so that hints are available to the view's parent via the X
    // server during embedding, and so that the X server has a chance to create the window (and make its
    // actual position and size known) before any children are created. Potential bugs aside, this increases
    // the chances that an application will be cleanly configured once on startup with the correct position
    // and size.
    XFlush(display);
    return status;
}

Status windowing::Unrealize(View* view) {
    auto const impl = view->impl;
    if (!impl || !impl->window) return Status::Failure;

    DispatchSimpleEvent(view, EventType::Unrealize);
    ClearClipboard(&impl->clipboard);

    if (impl->xic) {
        XDestroyIC(impl->xic);
        impl->xic = nullptr;
    }

    if (view->backend) view->backend->destroy(view);

    if (view->world->impl->display && impl->window) {
        XDestroyWindow(view->world->impl->display, impl->window);
        impl->window = k_x11_none;
        XFreeColormap(view->world->impl->display, impl->colormap);
        impl->colormap = k_x11_none;
    }

    XFree(impl->visual_info);
    impl->visual_info = nullptr;

    memset(&view->last_configure, 0, sizeof(ConfigureEvent));
    memset(&view->impl->pending_configure, 0, sizeof(Event));
    memset(&view->impl->pending_expose, 0, sizeof(Event));

    if (impl->mapped) view->impl->pending_configure.configure.style |= k_view_style_mapped;

    return Status::Success;
}

Status windowing::Show(View* view, ShowCommand command) {
    auto status = view->impl->window ? Status::Success : Realize(view);

    if (status == Status::Success) {
        switch (command) {
            case ShowCommand::Passive: XMapWindow(view->world->impl->display, view->impl->window); break;
            case ShowCommand::Raise: XMapRaised(view->world->impl->display, view->impl->window); break;
        }

        if (view->stage == ViewStage::Configured) status = ObscureView(view);
    }

    return status;
}

Status windowing::Hide(View* view) {
    XUnmapWindow(view->world->impl->display, view->impl->window);
    return Status::Success;
}

void windowing::FreeViewInternals(View* view) {
    if (view && view->impl) {
        Unrealize(view);
        free(view->impl->clipboard.data.data);
        free(view->impl->clipboard.formats);
        free(view->impl->clipboard.format_strings);
        free(view->impl);
    }
}

void windowing::FreeWorldInternals(World* world) {
    if (world->impl->xim) XCloseIM(world->impl->xim);
    XCloseDisplay(world->impl->display);
    free(world->impl->timers);
    free(world->impl);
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

static int LookupString(XIC xic, XEvent* xevent, char* str, KeySym* sym) {
    auto status = 0;

#ifdef X_HAVE_UTF8_STRING
    auto const num_bytes = Xutf8LookupString(xic, &xevent->xkey, str, 7, sym, &status);
#else
    auto const num_bytes = XmbLookupString(xic, &xevent->xkey, str, 7, sym, &status);
#endif

    return status == XBufferOverflow ? 0 : num_bytes;
}

static void TranslateKey(View* view, XEvent* xevent, Event* event) {
    auto const state = xevent->xkey.state;
    bool const filter = XFilterEvent(xevent, k_x11_none);

    event->key.keycode = xevent->xkey.keycode;

    // Mask off the control and shift bits to get the lowercase "main" symbol.
    xevent->xkey.state = xevent->xkey.state & ~(unsigned)(ControlMask | ShiftMask);

    // Lookup the unshifted key.
    char unshifted_string[8] = {};
    KeySym sym = 0;
    auto const unshifted_found = XLookupString(&xevent->xkey, unshifted_string, 8, &sym, nullptr);
    auto const special = KeySymToSpecialKey(sym);
    if (special) {
        event->key.state = FilterMods(event->key.state, special);
        event->key.key = special;
    } else if (unshifted_found > 0) {
        event->key.key = (Key)DecodeUtf8((u8 const*)unshifted_string);
    }

    if (xevent->type == k_x11_key_press && !filter && !(special && unshifted_found <= 0) && view->impl->xic) {
        // Lookup the shifted key for a possible text event.
        xevent->xkey.state = state;

        char shifted_string[8] = {};
        auto const shifted_found = LookupString(view->impl->xic, xevent, shifted_string, &sym);
        if (shifted_found > 0) {
            // Dispatch the key event now, and "return" a text event in its place.
            DispatchEvent(view, event);

            event->text.type = EventType::Text;
            event->text.character = DecodeUtf8((u8 const*)shifted_string);
            memcpy(event->text.string, shifted_string, sizeof(shifted_string));
        }
    }
}

static Mods TranslateModifiers(unsigned x_state) {
    return ((x_state & ShiftMask) ? k_mod_shift : 0u) | ((x_state & ControlMask) ? k_mod_ctrl : 0u) |
           ((x_state & Mod1Mask) ? k_mod_alt : 0u) | ((x_state & Mod4Mask) ? k_mod_super : 0u) |
           ((x_state & Mod2Mask) ? k_mod_num_lock : 0u) | ((x_state & Mod3Mask) ? k_mod_scroll_lock : 0u) |
           ((x_state & LockMask) ? k_mod_caps_lock : 0u);
}

static Status
GetAtomProperty(View* view, Window window, Atom property, unsigned long* num_values, Atom** values) {
    Atom actual_type = 0;
    auto actual_format = 0;
    unsigned long bytes_after = 0;

    return (XGetWindowProperty(view->world->impl->display,
                               window,
                               property,
                               0,
                               LONG_MAX,
                               False,
                               XA_ATOM,
                               &actual_type,
                               &actual_format,
                               num_values,
                               &bytes_after,
                               (unsigned char**)values) == k_x11_success)
               ? Status::Success
               : Status::Failure;
}

static X11Clipboard* SelectionClipboard(View* view, Atom selection) {
    return (selection == view->world->impl->atoms.clipboard) ? &view->impl->clipboard : nullptr;
}

static Status
SetClipboardFormats(View* view, X11Clipboard* board, unsigned long num_formats, Atom const* formats) {
    for (auto const format_index : Range(board->num_formats)) {
        free(board->format_strings[format_index]);
        board->format_strings[format_index] = nullptr;
    }

    board->num_formats = 0;

    // realloc() to a size of zero frees the block and returns null.
    if (!num_formats) return Status::Success;

    auto const new_formats = (Atom*)realloc(board->formats, num_formats * sizeof(Atom));
    if (!new_formats) return Status::NoMemory;

    board->formats = new_formats;

    auto const new_format_strings = (char**)realloc(board->format_strings, num_formats * sizeof(char*));
    if (!new_format_strings) return Status::NoMemory;

    board->format_strings = new_format_strings;

    // Both UTF8_STRING and a bare "text/plain" target are exposed as "text/plain", but sources like GTK
    // serve the bare target as ASCII (with \uXXXX escapes), so drop it when the UTF-8 one is available.
    auto has_utf8_string = false;
    for (auto const format_index : Range(num_formats))
        if (formats[format_index] == view->world->impl->atoms.utf8_string) has_utf8_string = true;

    for (auto const format_index : Range(num_formats)) {
        if (formats[format_index]) {
            auto const name = XGetAtomName(view->world->impl->display, formats[format_index]);
            if (!name) continue;

            char const* type = nullptr;

            if (has_utf8_string && !strcmp(name, "text/plain")) {
                type = nullptr;
            } else if (strchr(name, '/')) {
                // MIME type (hopefully).
                type = name;
            } else if (!strcmp(name, "UTF8_STRING")) {
                type = "text/plain";
            }

            if (type) {
                auto const type_len = strlen(type);
                auto const format_string = (char*)calloc(type_len + 1, 1);
                if (!format_string) {
                    XFree(name);
                    return Status::NoMemory;
                }

                memcpy(format_string, type, type_len + 1);

                board->formats[board->num_formats] = formats[format_index];
                board->format_strings[board->num_formats] = format_string;
                ++board->num_formats;
            }

            XFree(name);
        }
    }

    return Status::Success;
}

static Event TranslateClientMessage(View* view, XClientMessageEvent message) {
    auto const display = view->world->impl->display;
    auto const atoms = &view->world->impl->atoms;
    Event event {.any = {.type = EventType::Nothing, .flags = 0}};

    if (message.message_type == atoms->wm_protocols) {
        auto const protocol = (Atom)message.data.l[0];
        if (protocol == atoms->wm_delete_window) {
            event.type = EventType::Close;
        } else if (protocol == atoms->net_wm_ping) {
            auto const root = RootWindow(display, view->impl->screen);
            XEvent reply {.type = ClientMessage};
            reply.xclient = message;
            reply.xclient.window = root;
            XSendEvent(display, root, False, SubstructureNotifyMask | SubstructureRedirectMask, &reply);
        }
    } else if (message.message_type == atoms->client_msg) {
        event.type = EventType::Client;
        event.client.data1 = (uintptr)message.data.l[0];
        event.client.data2 = (uintptr)message.data.l[1];
    }

    return event;
}

static ViewStyleFlags CurrentViewStyleFlags(View* view) {
    auto const atoms = &view->world->impl->atoms;

    unsigned long num_hints = 0;
    Atom* hints = nullptr;
    ViewStyleFlags state = 0;
    if (GetAtomProperty(view, view->impl->window, atoms->net_wm_state, &num_hints, &hints) ==
        Status::Success) {
        for (auto const hint_index : Range(num_hints)) {
            auto const hint = hints[hint_index];
            if (hint == atoms->net_wm_state_maximized_vert)
                state |= k_view_style_tall;
            else if (hint == atoms->net_wm_state_maximized_horz)
                state |= k_view_style_wide;
            else if (hint == atoms->net_wm_state_hidden)
                state |= k_view_style_hidden;
            else if (hint == atoms->net_wm_state_fullscreen)
                state |= k_view_style_fullscreen;
            else if (hint == atoms->net_wm_state_modal)
                state |= k_view_style_modal;
            else if (hint == atoms->net_wm_state_above)
                state |= k_view_style_above;
            else if (hint == atoms->net_wm_state_below)
                state |= k_view_style_below;
            else if (hint == atoms->net_wm_state_demands_attention)
                state |= k_view_style_demanding;
        }
    }

    XFree(hints);

    if (view->impl->mapped) state |= k_view_style_mapped;

    return state;
}

static Event CurrentConfiguration(View* view) {
    auto const display = view->world->impl->display;

    XWindowAttributes attributes;
    XGetWindowAttributes(display, view->impl->window, &attributes);

    // The position is relative to the root window if the view is not a child.
    Window ignored_child = 0;
    auto x = attributes.x;
    auto y = attributes.y;
    if (!view->parent)
        XTranslateCoordinates(display, view->impl->window, attributes.root, 0, 0, &x, &y, &ignored_child);

    Event configure_event {.any = {.type = EventType::Configure, .flags = 0}};
    configure_event.configure.x = (s16)x;
    configure_event.configure.y = (s16)y;
    configure_event.configure.width = (u16)attributes.width;
    configure_event.configure.height = (u16)attributes.height;
    configure_event.configure.style = CurrentViewStyleFlags(view);

    return configure_event;
}

static Event MakeConfigureEvent(View* view) {
    auto event = view->impl->pending_configure;

    if (event.type != EventType::Configure)
        event = CurrentConfiguration(view);
    else if (view->impl->mapped)
        event.configure.style |= k_view_style_mapped;
    else
        event.configure.style &= ~k_view_style_mapped;

    return event;
}

static Event TranslatePropertyNotify(View* view, XPropertyEvent message) {
    auto const atoms = &view->world->impl->atoms;
    Event event {.any = {.type = EventType::Nothing, .flags = 0}};

    if (message.atom == atoms->net_wm_state) {
        // Make a configure event based on the current configuration to update.
        event = MakeConfigureEvent(view);
        event.configure.style = CurrentViewStyleFlags(view); // FIXME: necessary?
    }

    return event;
}

static Event TranslateEvent(View* view, XEvent xevent) {
    Event event {.any = {.type = EventType::Nothing, .flags = 0}};
    event.any.flags = xevent.xany.send_event ? k_event_flag_is_send_event : 0;

    switch (xevent.type) {
        case ClientMessage: event = TranslateClientMessage(view, xevent.xclient); break;
        case PropertyNotify: event = TranslatePropertyNotify(view, xevent.xproperty); break;
        case VisibilityNotify: event = MakeConfigureEvent(view); break;
        case MapNotify:
            view->impl->mapped = true;
            event = MakeConfigureEvent(view);
            break;
        case UnmapNotify:
            view->impl->mapped = false;
            event = MakeConfigureEvent(view);
            break;
        case ConfigureNotify:
            event = MakeConfigureEvent(view);
            event.configure.width = (u16)xevent.xconfigure.width;
            event.configure.height = (u16)xevent.xconfigure.height;
            if (view->parent) {
                // Use the window position relative to the parent.
                event.configure.x = (s16)xevent.xconfigure.x;
                event.configure.y = (s16)xevent.xconfigure.y;
            } else {
                // Get the window position relative to the root.
                auto const display = view->world->impl->display;
                auto const window = view->impl->window;
                auto const root = RootWindow(display, view->impl->screen);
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
            TranslateKey(view, &xevent, &event);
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

static Status GrabFocus(View* view) {
    auto const impl = view->impl;
    auto const display = view->world->impl->display;
    XWindowAttributes attributes {};

    if (!impl->window || !XGetWindowAttributes(display, impl->window, &attributes))
        return Status::UnknownError;

    if (attributes.map_state != IsViewable) return Status::Failure;

    XSetInputFocus(display, impl->window, (int)k_x11_none, CurrentTime);
    return Status::Success;
}

static bool HasFocus(View const* view) {
    auto revert_to = 0;
    Window focused_window = 0;
    XGetInputFocus(view->world->impl->display, &focused_window, &revert_to);
    return focused_window == view->impl->window;
}

Status windowing::SetWantsAllKeyboardEvents(View* view, bool wants_events, KeyboardEventFilter) {
    if (wants_events)
        if (!HasFocus(view)) GrabFocus(view);

    return Status::Success;
}

Status windowing::StartTimer(View* view, uintptr id, f64 timeout) {
    if (view->world->impl->sync_supported) {
        XSyncValue value;
        XSyncIntToValue(&value, (int)floor(timeout * 1000.0));

        auto const world_impl = view->world->impl;
        auto const display = world_impl->display;
        XSyncTrigger const trigger {
            .counter = world_impl->server_time_counter,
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
        auto const alarm = XSyncCreateAlarm(display, 0x17, &attributes);
        X11Timer const timer {.alarm = alarm, .view = view, .id = id};

        if (alarm != k_x11_none) {
            for (auto const timer_index : Range(world_impl->num_timers)) {
                auto& existing_timer = world_impl->timers[timer_index];
                if (existing_timer.view == view && existing_timer.id == id) {
                    XSyncDestroyAlarm(world_impl->display, existing_timer.alarm);
                    existing_timer = timer;
                    return Status::Success;
                }
            }

            auto const size = (world_impl->num_timers + 1) * sizeof(timer);
            auto const new_timers = (X11Timer*)realloc(world_impl->timers, size);
            if (new_timers) {
                world_impl->timers = new_timers;
                world_impl->timers[world_impl->num_timers++] = timer;
                return Status::Success;
            }

            XSyncDestroyAlarm(display, alarm);
        }
    }

    return Status::Failure;
}

Status windowing::StopTimer(View* view, uintptr id) {
    auto const world_impl = view->world->impl;

    for (auto const timer_index : Range(world_impl->num_timers)) {
        if (world_impl->timers[timer_index].view == view && world_impl->timers[timer_index].id == id) {
            XSyncDestroyAlarm(world_impl->display, world_impl->timers[timer_index].alarm);

            if (timer_index != world_impl->num_timers - 1) {
                memmove(world_impl->timers + timer_index,
                        world_impl->timers + timer_index + 1,
                        sizeof(X11Timer) * (world_impl->num_timers - timer_index - 1));
            }

            memset(&world_impl->timers[world_impl->num_timers - 1], 0, sizeof(X11Timer));

            --world_impl->num_timers;
            return Status::Success;
        }
    }

    return Status::Failure;
}

static XEvent EventToXEvent(View* view, Event const* event) {
    XEvent xevent {};
    xevent.xany.send_event = True;

    switch (event->type) {
        case EventType::Expose: {
            auto const x = floor((f64)event->expose.x);
            auto const y = floor((f64)event->expose.y);
            auto const width = ceil((f64)(event->expose.x + event->expose.width)) - x;
            auto const height = ceil((f64)(event->expose.y + event->expose.height)) - y;

            xevent.xexpose.type = k_x11_expose;
            xevent.xexpose.serial = 0;
            xevent.xexpose.display = view->world->impl->display;
            xevent.xexpose.window = view->impl->window;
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
            xevent.xclient.display = view->world->impl->display;
            xevent.xclient.window = view->impl->window;
            xevent.xclient.message_type = view->world->impl->atoms.client_msg;
            xevent.xclient.format = 32;
            xevent.xclient.data.l[0] = (long)event->client.data1;
            xevent.xclient.data.l[1] = (long)event->client.data2;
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

Status windowing::SendEvent(View* view, Event const* event) {
    auto const impl = view->impl;
    auto const display = view->world->impl->display;
    XEvent xevent {};
    if (!impl->window) return Status::Failure;

    if (event->type == EventType::Close) {
        xevent.xclient.type = ClientMessage;
        xevent.xclient.serial = 0;
        xevent.xclient.send_event = True;
        xevent.xclient.display = display;
        xevent.xclient.window = impl->window;
        xevent.xclient.message_type = view->world->impl->atoms.net_close_window;
        xevent.xclient.format = 32;
        xevent.xclient.data.l[0] = CurrentTime;
        xevent.xclient.data.l[1] = 1;

        return StatusFromXlibReturnCode(XSendEvent(display,
                                                   RootWindow(display, impl->screen),
                                                   False,
                                                   SubstructureNotifyMask | SubstructureRedirectMask,
                                                   &xevent));
    }

    xevent = EventToXEvent(view, event);
    if (xevent.type) return StatusFromXlibReturnCode(XSendEvent(display, impl->window, False, 0, &xevent));

    return Status::Unsupported;
}

static void MergeExposeEvents(ExposeEvent* dst, ExposeEvent const* src) {
    if (dst->type == EventType::Nothing) {
        if (src->width && src->height) *dst = *src;
    } else {
        auto const dst_right = dst->x + dst->width;
        auto const src_right = src->x + src->width;
        auto const max_x = Max(dst_right, src_right);
        auto const dst_bottom = dst->y + dst->height;
        auto const src_bottom = src->y + src->height;
        auto const max_y = Max(dst_bottom, src_bottom);

        dst->x = Min(dst->x, src->x);
        dst->y = Min(dst->y, src->y);
        dst->width = (u16)(max_x - dst->x);
        dst->height = (u16)(max_y - dst->y);
    }
}

static Status RetrieveSelection(World const* world, View* view, Atom property, Atom type, Blob* result) {
    unsigned char* value = nullptr;
    Atom actual_type = 0;
    auto actual_format = 0;
    unsigned long actual_num_items = 0;
    unsigned long bytes_after = 0;

    if (XGetWindowProperty(world->impl->display,
                           view->impl->window,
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

    if (value && actual_format == 8 && bytes_after == 0) SetBlob(result, value, actual_num_items);

    XFree(value);
    return Status::Success;
}

static Status HandleSelectionNotify(World const* world, View* view, XSelectionEvent const* selection_event) {
    auto const atoms = &world->impl->atoms;

    auto const display = view->world->impl->display;
    auto const selection = selection_event->selection;
    auto const board = SelectionClipboard(view, selection);
    Event event {.any = {.type = EventType::Nothing, .flags = 0}};

    if (!board || selection_event->property == k_x11_none) return Status::Success;

    if (selection_event->target == atoms->targets) {
        // Notification of the available datatypes.
        unsigned long num_formats = 0;
        Atom* formats = nullptr;
        if (GetAtomProperty(view,
                            selection_event->requestor,
                            selection_event->property,
                            &num_formats,
                            &formats) == Status::Success &&
            SetClipboardFormats(view, board, num_formats, formats) == Status::Success) {
            event.offer = {
                .type = EventType::DataOffer,
                .flags = 0,
                .time = (f64)selection_event->time / 1e3,
            };
            board->accepted_format_index = k_no_accepted_format;
            board->accepted_format = k_x11_none;
        }

        XFree(formats);
    } else if (selection_event->selection == atoms->clipboard && selection_event->property == XA_PRIMARY &&
               board->accepted_format_index < board->num_formats) {
        // Notification of data from the clipboard.
        if (RetrieveSelection(world,
                              view,
                              selection_event->property,
                              selection_event->target,
                              &board->data) == Status::Success) {
            board->source = XGetSelectionOwner(display, board->selection);

            event.data = {
                .type = EventType::Data,
                .flags = 0,
                .time = (f64)selection_event->time / 1e3,
                .type_index = board->accepted_format_index,
            };
        }
    }

    return DispatchEvent(view, &event);
}

static bool ClipboardHasFormat(X11Clipboard const* board, Atom format) {
    for (auto const format_index : Range(board->num_formats))
        if (board->formats[format_index] == format) return true;

    return false;
}

static Status HandleSelectionRequest(World const* world, View* view, XSelectionRequestEvent const* request) {
    auto const display = world->impl->display;
    auto const atoms = &world->impl->atoms;

    auto const board = SelectionClipboard(view, request->selection);

    // Obsolete clients give no property, and are answered on the property named after the target.
    auto property = request->property != k_x11_none ? request->property : request->target;

    if (!board) {
        // A property of None tells the requestor that the request was refused.
        property = k_x11_none;
    } else if (request->target == atoms->targets) {
        XChangeProperty(world->impl->display,
                        request->requestor,
                        property,
                        XA_ATOM,
                        32,
                        PropModeReplace,
                        (u8 const*)board->formats,
                        (int)board->num_formats);
    } else if (ClipboardHasFormat(board, request->target)) {
        XChangeProperty(world->impl->display,
                        request->requestor,
                        property,
                        request->target,
                        8,
                        PropModeReplace,
                        (u8 const*)board->data.data,
                        (int)board->data.len);
    } else {
        property = k_x11_none;
    }

    XSelectionEvent note {
        .type = SelectionNotify,
        .serial = request->serial,
        .send_event = False,
        .display = display,
        .requestor = request->requestor,
        .selection = request->selection,
        .target = request->target,
        .property = property,
        .time = request->time,
    };

    return StatusFromXlibReturnCode(
        XSendEvent(world->impl->display, note.requestor, True, 0, (XEvent*)&note));
}

// Flushes the pending configure and expose events of all views.
[[nodiscard]] static Status FlushExposures(World* world) {
    auto enter_status = Status::Success;
    auto expose_status = Status::Success;
    auto leave_status = Status::Success;

    // Handlers can add and remove views, so the count is read on every iteration.
    for (usize view_index = 0; view_index < world->num_views; ++view_index) {
        auto const view = world->views[view_index];

        // Send an update event so the application can trigger redraws.
        if (GetVisible(view)) DispatchSimpleEvent(view, EventType::Update);

        // Copy and reset the pending events (in case their handlers write new ones).
        auto const configure = view->impl->pending_configure;
        auto const expose = view->impl->pending_expose;

        view->impl->pending_configure.type = EventType::Nothing;
        view->impl->pending_expose.type = EventType::Nothing;

        if (expose.type != EventType::Nothing || configure.type != EventType::Nothing) {
            auto const expose_event = expose.type != EventType::Nothing ? &expose.expose : nullptr;

            if ((enter_status = view->backend->enter(view, expose_event)) == Status::Success) {
                if (configure.type != EventType::Nothing) enter_status = Configure(view, &configure);

                if (expose.type != EventType::Nothing) expose_status = view->event_func(view, &expose);
            }

            leave_status = view->backend->leave(view, expose_event);
        }
    }

    return enter_status != Status::Success    ? enter_status
           : expose_status != Status::Success ? expose_status
                                              : leave_status;
}

static bool HandleTimerEvent(World* world, XEvent xevent) {
    if (xevent.type == world->impl->sync_event_base + XSyncAlarmNotify) {
        auto const notify = (XSyncAlarmNotifyEvent const*)&xevent;

        // Handlers can start and stop timers, so the count is read on every iteration.
        for (usize timer_index = 0; timer_index < world->impl->num_timers; ++timer_index) {
            if (world->impl->timers[timer_index].alarm == notify->alarm) {
                Event event {.any = {.type = EventType::Timer, .flags = 0}};
                event.timer.id = world->impl->timers[timer_index].id;
                DispatchEvent(world->impl->timers[timer_index].view, &event);
            }
        }

        return true;
    }

    return false;
}

static Status DispatchX11Events(World* world) {
    auto status = Status::Success;

    // Flush output to the server once at the start.
    auto const display = world->impl->display;
    XFlush(display);

    // Process all queued events (without further flushing).
    while (XEventsQueued(display, QueuedAfterReading) > 0) {
        XEvent xevent;
        XNextEvent(display, &xevent);

        if (HandleTimerEvent(world, xevent)) continue;

        auto const view = FindView(world, xevent.xany.window);
        if (!view) continue;

        if (xevent.type == SelectionClear) {
            auto const board = SelectionClipboard(view, xevent.xselectionclear.selection);
            if (board) ClearClipboard(board);
        } else if (xevent.type == SelectionNotify) {
            status = HandleSelectionNotify(world, view, &xevent.xselection);
        } else if (xevent.type == SelectionRequest) {
            status = HandleSelectionRequest(world, view, &xevent.xselectionrequest);
        }

        if (status != Status::Success) break;

        auto const event = TranslateEvent(view, xevent);

        switch (event.type) {
            case EventType::Configure:
                // Update the configure event to be dispatched after the loop.
                view->impl->pending_configure = event;
                break;
            case EventType::Expose:
                // Expand the expose event to be dispatched after the loop.
                MergeExposeEvents(&view->impl->pending_expose.expose, &event.expose);
                break;
            case EventType::FocusIn:
                if (view->impl->xic) XSetICFocus(view->impl->xic);
                status = DispatchEvent(view, &event);
                break;
            case EventType::FocusOut:
                if (view->impl->xic) XUnsetICFocus(view->impl->xic);
                status = DispatchEvent(view, &event);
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
                status = DispatchEvent(view, &event);
                break;
        }
    }

    return status;
}

Status windowing::Update(World* world, f64 timeout) {
    auto const start_time = GetTime(world);
    auto dispatch_status = Status::Success;
    auto flush_status = Status::Success;

    world->impl->dispatching_events = true;

    if (timeout < 0.0) {
        if ((dispatch_status = PollX11Socket(world, timeout)) == Status::Success)
            dispatch_status = DispatchX11Events(world);
    } else if (timeout <= 0.001) {
        dispatch_status = DispatchX11Events(world);
    } else {
        auto const end_time = start_time + timeout - 0.001;
        auto time = start_time;
        while (dispatch_status == Status::Success && time < end_time) {
            if ((dispatch_status = PollX11Socket(world, end_time - time)) == Status::Success)
                dispatch_status = DispatchX11Events(world);

            time = GetTime(world);
        }
    }

    flush_status = FlushExposures(world);

    world->impl->dispatching_events = false;

    return dispatch_status != Status::Success ? dispatch_status : flush_status;
}

f64 windowing::GetTime(World const* world) {
    timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) return 0.0;

    return ((f64)ts.tv_sec + (f64)ts.tv_nsec / 1000000000.0) - world->start_time;
}

static Status ObscureRegion(View* view, int x, int y, u32 width, u32 height) {
    if (!IsValidPosition(x, y) || !IsValidSize(width, height)) return Status::BadParameter;

    auto const clamped_x = Max((s16)0, (s16)x);
    auto const clamped_y = Max((s16)0, (s16)y);
    auto const clamped_width = Min(view->last_configure.width, (u16)width);
    auto const clamped_height = Min(view->last_configure.height, (u16)height);

    ExposeEvent const event {
        .type = EventType::Expose,
        .flags = 0,
        .x = clamped_x,
        .y = clamped_y,
        .width = clamped_width,
        .height = clamped_height,
    };

    if (view->world->impl->dispatching_events) {
        // Currently dispatching events: add/expand the expose for the end of the loop.
        MergeExposeEvents(&view->impl->pending_expose.expose, &event);
    } else if (view->impl->window) {
        // Not dispatching events: send an X expose so we wake up next time.
        Event expose_event {.any = {.type = EventType::Expose, .flags = 0}};
        expose_event.expose = event;
        return SendEvent(view, &expose_event);
    }

    return Status::Success;
}

Status windowing::ObscureView(View* view) {
    return ObscureRegion(view, 0, 0, view->last_configure.width, view->last_configure.height);
}

NativeView windowing::GetNativeView(View* view) { return (NativeView)view->impl->window; }

Status windowing::ViewStringChanged(View* view, StringHint key, char const* value) {
    auto const display = view->world->impl->display;
    auto const atoms = &view->world->impl->atoms;

    if (!view->impl->window) return Status::Success;

    switch (key) {
        case StringHint::Count:
        case StringHint::ClassName: break;

        case StringHint::WindowTitle:
            if (value) {
                XStoreName(display, view->impl->window, value);
                XChangeProperty(display,
                                view->impl->window,
                                atoms->net_wm_name,
                                atoms->utf8_string,
                                8,
                                PropModeReplace,
                                (u8 const*)value,
                                (int)strlen(value));
            }
            break;
    }

    return Status::Success;
}

f64 windowing::GetScaleFactor(View const* view) { return view->world->impl->scale_factor; }

static Status SetWindowSize(View* view, u32 width, u32 height) {
    return !view->impl->window
               ? Status::Success
               : StatusFromXlibReturnCode(
                     XResizeWindow(view->world->impl->display, view->impl->window, width, height));
}

Status windowing::SetPositionHint(View* view, PositionHint hint, int x, int y) {
    constexpr int k_s16_min = SmallestRepresentableValue<s16>();
    constexpr int k_s16_max = LargestRepresentableValue<s16>();
    if (x <= k_s16_min || x > k_s16_max || y <= k_s16_min || y > k_s16_max) return Status::BadParameter;

    view->position_hints[ToInt(hint)].x = (s16)x;
    view->position_hints[ToInt(hint)].y = (s16)y;

    return Status::Success;
}

Status windowing::SetSizeHint(View* view, SizeHint hint, u32 width, u32 height) {
    auto const status = StoreSizeHint(view, hint, width, height);
    if (status != Status::Success) return status;

    return (hint == SizeHint::Current) ? SetWindowSize(view, width, height) : UpdateSizeHints(view);
}

void const* windowing::GetClipboard(View* view, u32 type_index, usize* len) {
    auto const display = view->world->impl->display;
    auto const board = &view->impl->clipboard;

    *len = 0;

    if (type_index != board->accepted_format_index) return nullptr;

    auto const owner = XGetSelectionOwner(display, board->selection);
    if (!owner || owner != board->source) return nullptr;

    *len = board->data.len;
    return board->data.data;
}

Status windowing::AcceptOffer(View* view, DataOfferEvent const*, u32 type_index) {
    auto const impl = view->impl;
    auto const display = view->world->impl->display;
    auto const board = &view->impl->clipboard;

    if (type_index >= board->num_formats) return Status::BadParameter;

    board->accepted_format_index = type_index;
    board->accepted_format = board->formats[type_index];

    // Request the data in the specified type from the general clipboard.
    XConvertSelection(display,
                      board->selection,
                      board->accepted_format,
                      board->property,
                      impl->window,
                      CurrentTime);

    return Status::Success;
}

Status windowing::Paste(View* view) {
    auto const display = view->world->impl->display;
    auto const atoms = &view->world->impl->atoms;
    auto const board = &view->impl->clipboard;

    // Request a SelectionNotify for TARGETS (the available datatypes).
    XConvertSelection(display,
                      board->selection,
                      atoms->targets,
                      board->property,
                      view->impl->window,
                      CurrentTime);

    return Status::Success;
}

u32 windowing::GetNumClipboardTypes(View const* view) { return (u32)view->impl->clipboard.num_formats; }

char const* windowing::GetClipboardType(View const* view, u32 type_index) {
    auto const board = &view->impl->clipboard;

    return type_index < board->num_formats ? board->format_strings[type_index] : nullptr;
}

Status windowing::SetClipboard(View* view, char const* type, void const* data, usize len) {
    auto const impl = view->impl;
    auto const display = view->world->impl->display;
    auto const board = &view->impl->clipboard;
    auto status = SetBlob(&board->data, data, len);

    if (status == Status::Success) {
        auto const mime_type = type ? type : "text/plain";

        // Wayland clients behind an X11 bridge (like xwayland-satellite) only see the advertised target
        // names as MIME types, while X11 clients expect UTF8_STRING, so advertise text under both
        // conventions.
        if (!strcmp(mime_type, "UTF8_STRING") || !strcmp(mime_type, "text/plain") ||
            !strcmp(mime_type, "text/plain;charset=utf-8")) {
            Atom const formats[] = {
                view->world->impl->atoms.utf8_string,
                XInternAtom(display, "text/plain;charset=utf-8", False),
                XInternAtom(display, "text/plain", False),
            };

            status = SetClipboardFormats(view, board, sizeof(formats) / sizeof(formats[0]), formats);
        } else {
            Atom const format = {XInternAtom(display, mime_type, False)};

            status = SetClipboardFormats(view, board, 1, &format);
        }

        XSetSelectionOwner(display, board->selection, impl->window, CurrentTime);

        board->source = impl->window;
    }

    return status;
}

Status windowing::SetCursor(View* view, CursorType cursor) {
    auto const impl = view->impl;
    auto const index = (u32)cursor;
    auto const count = (u32)(sizeof(k_cursor_names) / sizeof(k_cursor_names[0]));
    if (index >= count) return Status::BadParameter;

    auto const name = k_cursor_names[index];
    if (!impl->window || impl->cursor_name == name) return Status::Success;

    impl->cursor_name = k_cursor_names[index];

    return DefineCursorName(view, impl->cursor_name);
}

// =========================================================================================================
// Stub backend
// =========================================================================================================

[[nodiscard]] static Status StubBackendConfigure(View* view) {
    auto const impl = view->impl;
    auto const display = view->world->impl->display;
    XVisualInfo pattern {};
    auto num_visuals = 0;

    pattern.screen = impl->screen;
    if (!(impl->visual_info = XGetVisualInfo(display, VisualScreenMask, &pattern, &num_visuals)))
        return Status::BadConfiguration;

    view->hints[ToInt(ViewHint::RedBits)] = impl->visual_info->bits_per_rgb;
    view->hints[ToInt(ViewHint::GreenBits)] = impl->visual_info->bits_per_rgb;
    view->hints[ToInt(ViewHint::BlueBits)] = impl->visual_info->bits_per_rgb;
    view->hints[ToInt(ViewHint::AlphaBits)] = 0;

    return Status::Success;
}

Backend const* windowing::StubBackend() {
    static Backend const backend {
        .configure = StubBackendConfigure,
        .create = StubCreate,
        .destroy = StubDestroy,
        .enter = StubEnter,
        .leave = StubLeave,
    };

    return &backend;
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

static Status GlxConfigure(View* view) {
    auto const impl = view->impl;
    auto const screen = impl->screen;
    auto const display = view->world->impl->display;

    auto const surface = (GlxSurface*)calloc(1, sizeof(GlxSurface));
    if (!surface) return Status::NoMemory;
    impl->surface = surface;

    int const attributes[] = {
        GLX_X_RENDERABLE,   True,
        GLX_X_VISUAL_TYPE,  GLX_TRUE_COLOR,
        GLX_DRAWABLE_TYPE,  GLX_WINDOW_BIT,
        GLX_RENDER_TYPE,    GLX_RGBA_BIT,
        GLX_SAMPLE_BUFFERS, GlxHintValue(view->hints[ToInt(ViewHint::SampleBuffers)]),
        GLX_SAMPLES,        GlxHintValue(view->hints[ToInt(ViewHint::Samples)]),
        GLX_RED_SIZE,       GlxHintValue(view->hints[ToInt(ViewHint::RedBits)]),
        GLX_GREEN_SIZE,     GlxHintValue(view->hints[ToInt(ViewHint::GreenBits)]),
        GLX_BLUE_SIZE,      GlxHintValue(view->hints[ToInt(ViewHint::BlueBits)]),
        GLX_ALPHA_SIZE,     GlxHintValue(view->hints[ToInt(ViewHint::AlphaBits)]),
        GLX_DEPTH_SIZE,     GlxHintValue(view->hints[ToInt(ViewHint::DepthBits)]),
        GLX_STENCIL_SIZE,   GlxHintValue(view->hints[ToInt(ViewHint::StencilBits)]),
        GLX_DOUBLEBUFFER,   GlxHintValue(view->hints[ToInt(ViewHint::DoubleBuffer)]),
        k_x11_none,
    };

    auto num_fb_configs = 0;
    auto const fb_configs = glXChooseFBConfig(display, screen, attributes, &num_fb_configs);
    if (num_fb_configs <= 0) return Status::CreateContextFailed;

    surface->fb_config = fb_configs[0];
    impl->visual_info = glXGetVisualFromFBConfig(display, fb_configs[0]);

    view->hints[ToInt(ViewHint::RedBits)] = GlxFbConfigAttribute(display, fb_configs[0], GLX_RED_SIZE);
    view->hints[ToInt(ViewHint::GreenBits)] = GlxFbConfigAttribute(display, fb_configs[0], GLX_GREEN_SIZE);
    view->hints[ToInt(ViewHint::BlueBits)] = GlxFbConfigAttribute(display, fb_configs[0], GLX_BLUE_SIZE);
    view->hints[ToInt(ViewHint::AlphaBits)] = GlxFbConfigAttribute(display, fb_configs[0], GLX_ALPHA_SIZE);
    view->hints[ToInt(ViewHint::DepthBits)] = GlxFbConfigAttribute(display, fb_configs[0], GLX_DEPTH_SIZE);
    view->hints[ToInt(ViewHint::StencilBits)] =
        GlxFbConfigAttribute(display, fb_configs[0], GLX_STENCIL_SIZE);
    view->hints[ToInt(ViewHint::SampleBuffers)] =
        GlxFbConfigAttribute(display, fb_configs[0], GLX_SAMPLE_BUFFERS);
    view->hints[ToInt(ViewHint::Samples)] = GlxFbConfigAttribute(display, fb_configs[0], GLX_SAMPLES);
    view->hints[ToInt(ViewHint::DoubleBuffer)] =
        GlxFbConfigAttribute(display, fb_configs[0], GLX_DOUBLEBUFFER);

    XFree(fb_configs);

    return Status::Success;
}

[[nodiscard]] static Status GlxEnter(View* view, ExposeEvent const*) {
    auto const surface = (GlxSurface*)view->impl->surface;
    auto const display = view->world->impl->display;
    if (!surface || !surface->context) return Status::Failure;

    return glXMakeCurrent(display, view->impl->window, surface->context) ? Status::Success : Status::Failure;
}

[[nodiscard]] static Status GlxLeave(View* view, ExposeEvent const* expose) {
    auto const display = view->world->impl->display;

    if (expose && view->hints[ToInt(ViewHint::DoubleBuffer)]) glXSwapBuffers(display, view->impl->window);

    return glXMakeCurrent(display, k_x11_none, nullptr) ? Status::Success : Status::Failure;
}

static Status GlxCreate(View* view) {
    auto const impl = view->impl;
    auto const surface = (GlxSurface*)impl->surface;
    auto const display = view->world->impl->display;
    auto const fb_config = surface->fb_config;
    auto status = Status::Success;

    int const context_attributes[] = {
        GLX_CONTEXT_MAJOR_VERSION_ARB,
        view->hints[ToInt(ViewHint::ContextVersionMajor)],

        GLX_CONTEXT_MINOR_VERSION_ARB,
        view->hints[ToInt(ViewHint::ContextVersionMinor)],

        GLX_CONTEXT_FLAGS_ARB,
        view->hints[ToInt(ViewHint::ContextDebug)] ? GLX_CONTEXT_DEBUG_BIT_ARB : 0,

        GLX_CONTEXT_PROFILE_MASK_ARB,
        view->hints[ToInt(ViewHint::ContextApi)] == k_hint_opengl_es_api
            ? GLX_CONTEXT_ES2_PROFILE_BIT_EXT
            : (view->hints[ToInt(ViewHint::ContextProfile)] == k_hint_opengl_compatibility_profile
                   ? GLX_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB
                   : GLX_CONTEXT_CORE_PROFILE_BIT_ARB),
        0,
    };

    auto const extensions = glXQueryExtensionsString(display, view->impl->screen);

    // Try to create a modern context.
    if (!!strstr(extensions, "GLX_ARB_create_context")) {
        auto const create_context_attribs =
            (PFNGLXCREATECONTEXTATTRIBSARBPROC)glXGetProcAddress((u8 const*)"glXCreateContextAttribsARB");

        surface->context = create_context_attribs(display, fb_config, nullptr, True, context_attributes);
    }

    // If that failed, fall back to the legacy API.
    if (!surface->context)
        surface->context = glXCreateNewContext(display, fb_config, GLX_RGBA_TYPE, nullptr, True);

    if (!surface->context) return Status::CreateContextFailed;

    if (!!strstr(extensions, "GLX_EXT_swap_control")) {
        auto const swap_interval_ext =
            (PFNGLXSWAPINTERVALEXTPROC)glXGetProcAddress((u8 const*)"glXSwapIntervalEXT");

        // Some drivers (NVidia) require the context to be entered here.
        if ((status = GlxEnter(view, nullptr)) != Status::Success) return status;

        // Set the swap interval if a specific value was requested.
        if (view->hints[ToInt(ViewHint::SwapInterval)] != k_hint_dont_care)
            swap_interval_ext(display, impl->window, view->hints[ToInt(ViewHint::SwapInterval)]);

        // Get the actual current swap interval.
        glXQueryDrawable(display,
                         impl->window,
                         GLX_SWAP_INTERVAL_EXT,
                         (unsigned int*)&view->hints[ToInt(ViewHint::SwapInterval)]);

        if ((status = GlxLeave(view, nullptr)) != Status::Success) return status;
    }

    return !glXGetConfig(display,
                         impl->visual_info,
                         GLX_DOUBLEBUFFER,
                         &view->hints[ToInt(ViewHint::DoubleBuffer)])
               ? Status::Success
               : Status::UnknownError;
}

static void GlxDestroy(View* view) {
    auto const surface = (GlxSurface*)view->impl->surface;
    if (surface) {
        if (surface->context) glXDestroyContext(view->world->impl->display, surface->context);
        free(surface);
        view->impl->surface = nullptr;
    }
}

Backend const* windowing::GlBackend() {
    static Backend const backend {
        .configure = GlxConfigure,
        .create = GlxCreate,
        .destroy = GlxDestroy,
        .enter = GlxEnter,
        .leave = GlxLeave,
    };

    return &backend;
}
