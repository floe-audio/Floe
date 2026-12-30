// Copyright 2012-2022 David Robillard <d@drobilla.net>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).

#include "windowing_internal.hpp"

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

// X11 defines macros with names that collide with the windowing API, so we keep their values under other names.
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

#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#define MAX(a, b) (((a) > (b)) ? (a) : (b))

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
  Atom CLIPBOARD;
  Atom UTF8_STRING;
  Atom WM_CLIENT_MACHINE;
  Atom WM_PROTOCOLS;
  Atom WM_DELETE_WINDOW;
  Atom PUGL_CLIENT_MSG;
  Atom NET_CLOSE_WINDOW;
  Atom NET_WM_NAME;
  Atom NET_WM_PID;
  Atom NET_WM_PING;
  Atom NET_WM_STATE;
  Atom NET_WM_STATE_ABOVE;
  Atom NET_WM_STATE_BELOW;
  Atom NET_WM_STATE_DEMANDS_ATTENTION;
  Atom NET_WM_STATE_FULLSCREEN;
  Atom NET_WM_STATE_HIDDEN;
  Atom NET_WM_STATE_MAXIMIZED_HORZ;
  Atom NET_WM_STATE_MAXIMIZED_VERT;
  Atom NET_WM_STATE_MODAL;
  Atom NET_WM_WINDOW_TYPE;
  Atom NET_WM_WINDOW_TYPE_NORMAL;
  Atom TARGETS;
  Atom text_uri_list;
} PuglX11Atoms;

typedef struct {
  XID       alarm;
  View* view;
  uintptr_t id;
} PuglTimer;

typedef struct {
  Atom          selection;
  Atom          property;
  Window        source;
  Atom*         formats;
  char**        formatStrings;
  unsigned long numFormats;
  uint32_t      acceptedFormatIndex;
  Atom          acceptedFormat;
  Blob      data;
} PuglX11Clipboard;

struct windowing::WorldInternals {
  Display*     display;
  PuglX11Atoms atoms;
  XIM          xim;
  double       scaleFactor;
  PuglTimer*   timers;
  size_t       numTimers;
  XID          serverTimeCounter;
  int          syncEventBase;
  bool         syncSupported;
  bool         dispatchingEvents;
};

struct windowing::ViewInternals {
  XVisualInfo*     vi;
  Window           win;
  XIC              xic;
  Surface*     surface;
  Event        pendingConfigure;
  Event        pendingExpose;
  PuglX11Clipboard clipboard;
  int              screen;
  const char*      cursorName;
  bool             mapped;
};

[[nodiscard]] Status
puglX11Configure(View* view);


// ===== from pugl x11.c =====

// Copyright 2012-2023 David Robillard <d@drobilla.net>
// Copyright 2013 Robin Gareus <robin@gareus.org>
// Copyright 2011-2012 Ben Loftis, Harrison Consoles
// SPDX-License-Identifier: ISC




#include <sys/select.h>

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __cplusplus
#  define PUGL_INIT_STRUCT \
    {                      \
    }
#else
#  define PUGL_INIT_STRUCT {0}
#endif

static const char* const cursorNames[ToInt(CursorType::Count)] = {
  "default",           // ARROW
  "text",              // CARET
  "crosshair",         // CROSSHAIR
  "pointer",           // HAND
  "not-allowed",       // NO
  "sb_h_double_arrow", // LEFT_RIGHT
  "sb_v_double_arrow", // UP_DOWN
  "size_fdiag",        // UP_LEFT_DOWN_RIGHT
  "size_bdiag",        // UP_RIGHT_DOWN_LEFT
  "all-scroll",        // ALL_SCROLL
};

/**
   Convert a return code from an Xlib function to a Status.

   Careful, Xlib returns are wildly inconsistent, often undocumented, and
   sometimes even use misleading types (for example, a Status that is actually
   used as a boolean).  The only way to know for a given function is to read
   the source.  For the most part, though, being a remote display protocol,
   errors are handled asynchronously and return values mean nothing.
*/
static Status
puglX11Status(const int returnCode)
{
  return returnCode ? Status::Success : Status::UnknownError;
}

static bool
initXSync(WorldInternals* const impl)
{
  int                 syncMajor   = 0;
  int                 syncMinor   = 0;
  int                 errorBase   = 0;
  XSyncSystemCounter* counters    = NULL;
  int                 numCounters = 0;

  if (XSyncQueryExtension(impl->display, &impl->syncEventBase, &errorBase) &&
      XSyncInitialize(impl->display, &syncMajor, &syncMinor) &&
      (counters = XSyncListSystemCounters(impl->display, &numCounters))) {
    for (int n = 0; n < numCounters; ++n) {
      if (!strcmp(counters[n].name, "SERVERTIME")) {
        impl->serverTimeCounter = counters[n].counter;
        impl->syncSupported     = true;
        break;
      }
    }

    XSyncFreeSystemCounterList(counters);
  }

  return false;
}

static double
puglX11GetDisplayScaleFactor(Display* const display)
{
  double            dpi = 96.0;
  const char* const rms = XResourceManagerString(display);
  if (rms) {
    XrmDatabase db = XrmGetStringDatabase(rms);
    if (db) {
      XrmValue value = {0U, NULL};
      char*    type  = NULL;
      if (XrmGetResource(db, "Xft.dpi", "Xft.Dpi", &type, &value)) {
        if (!type || !strcmp(type, "String")) {
          char*        end    = NULL;
          const double xftDpi = strtod(value.addr, &end);
          if (xftDpi > 0.0 && xftDpi < HUGE_VAL) {
            dpi = xftDpi;
          }
        }
      }

      XrmDestroyDatabase(db);
    }
  }

  return dpi / 96.0;
}

WorldInternals*
windowing::InitWorldInternals(const WorldType type, const WorldFlags flags)
{
  if (type == WorldType::Program && (flags & k_world_flag_threads)) {
    XInitThreads();
  }

  Display* display = XOpenDisplay(NULL);
  if (!display) {
    return NULL;
  }

  WorldInternals* impl =
    (WorldInternals*)calloc(1, sizeof(WorldInternals));

  impl->display     = display;
  impl->scaleFactor = puglX11GetDisplayScaleFactor(display);

  // Intern the various atoms we'll need

  impl->atoms.CLIPBOARD         = XInternAtom(display, "CLIPBOARD", 0);
  impl->atoms.UTF8_STRING       = XInternAtom(display, "UTF8_STRING", 0);
  impl->atoms.WM_CLIENT_MACHINE = XInternAtom(display, "WM_CLIENT_MACHINE", 0);
  impl->atoms.WM_PROTOCOLS      = XInternAtom(display, "WM_PROTOCOLS", 0);
  impl->atoms.WM_DELETE_WINDOW  = XInternAtom(display, "WM_DELETE_WINDOW", 0);
  impl->atoms.PUGL_CLIENT_MSG   = XInternAtom(display, "_PUGL_CLIENT_MSG", 0);
  impl->atoms.NET_CLOSE_WINDOW  = XInternAtom(display, "_NET_CLOSE_WINDOW", 0);
  impl->atoms.NET_WM_NAME       = XInternAtom(display, "_NET_WM_NAME", 0);
  impl->atoms.NET_WM_PID        = XInternAtom(display, "_NET_WM_PID", 0);
  impl->atoms.NET_WM_PING       = XInternAtom(display, "_NET_WM_PING", 0);
  impl->atoms.NET_WM_STATE      = XInternAtom(display, "_NET_WM_STATE", 0);

  impl->atoms.NET_WM_STATE_ABOVE =
    XInternAtom(display, "_NET_WM_STATE_ABOVE", 0);
  impl->atoms.NET_WM_STATE_BELOW =
    XInternAtom(display, "_NET_WM_STATE_BELOW", 0);
  impl->atoms.NET_WM_STATE_DEMANDS_ATTENTION =
    XInternAtom(display, "_NET_WM_STATE_DEMANDS_ATTENTION", 0);
  impl->atoms.NET_WM_STATE_FULLSCREEN =
    XInternAtom(display, "_NET_WM_STATE_FULLSCREEN", 0);
  impl->atoms.NET_WM_STATE_HIDDEN =
    XInternAtom(display, "_NET_WM_STATE_HIDDEN", 0);
  impl->atoms.NET_WM_STATE_MAXIMIZED_HORZ =
    XInternAtom(display, "_NET_WM_STATE_MAXIMIZED_HORZ", 0);
  impl->atoms.NET_WM_STATE_MAXIMIZED_VERT =
    XInternAtom(display, "_NET_WM_STATE_MAXIMIZED_VERT", 0);
  impl->atoms.NET_WM_STATE_MODAL =
    XInternAtom(display, "_NET_WM_STATE_MODAL", 0);
  impl->atoms.NET_WM_WINDOW_TYPE =
    XInternAtom(display, "_NET_WM_WINDOW_TYPE", 0);
  impl->atoms.NET_WM_WINDOW_TYPE_NORMAL =
    XInternAtom(display, "_NET_WM_WINDOW_TYPE_NORMAL", 0);

  impl->atoms.TARGETS       = XInternAtom(display, "TARGETS", 0);
  impl->atoms.text_uri_list = XInternAtom(display, "text/uri-list", 0);

  // Open input method
  XSetLocaleModifiers("");
  if (!(impl->xim = XOpenIM(display, NULL, NULL, NULL))) {
    XSetLocaleModifiers("@im=");
    impl->xim = XOpenIM(display, NULL, NULL, NULL);
  }

  XrmInitialize();
  initXSync(impl);
  XFlush(display);

  return impl;
}

void*
windowing::GetNativeWorld(World* const world)
{
  return world->impl->display;
}

ViewInternals*
windowing::InitViewInternals(World* const world)
{
  ViewInternals* impl = (ViewInternals*)calloc(1, sizeof(ViewInternals));

  impl->clipboard.selection = world->impl->atoms.CLIPBOARD;
  impl->clipboard.property  = XA_PRIMARY;

  impl->cursorName = cursorNames[ToInt(CursorType::Arrow)];

  return impl;
}

static Status
pollX11Socket(World* const world, const double timeout)
{
  if (XPending(world->impl->display) > 0) {
    return Status::Success;
  }

  const int fd   = ConnectionNumber(world->impl->display);
  const int nfds = fd + 1;
  int       ret  = 0;
  fd_set    fds;
  FD_ZERO(&fds); // NOLINT
  FD_SET(fd, &fds);

  if (timeout < 0.0) {
    ret = select(nfds, &fds, NULL, NULL, NULL);
  } else {
    const long     sec  = (long)timeout;
    const long     usec = (long)((timeout - (double)sec) * 1e6);
    struct timeval tv   = {sec, usec};
    ret                 = select(nfds, &fds, NULL, NULL, &tv);
  }

  return ret < 0 ? Status::UnknownError : Status::Success;
}

static View*
findView(World* const world, const Window window)
{
  for (size_t i = 0; i < world->num_views; ++i) {
    if (world->views[i]->impl->win == window) {
      return world->views[i];
    }
  }

  return NULL;
}

static Status
updateSizeHints(const View* const view)
{
  if (!view->impl->win) {
    return Status::Success;
  }

  Display*   display   = view->world->impl->display;
  XSizeHints sizeHints = PUGL_INIT_STRUCT;

  if (!view->hints[ToInt(ViewHint::Resizable)]) {
    Area size = view->size_hints[ToInt(SizeHint::Current)];
    if (view->last_configure.type == EventType::Configure) {
      size.width  = view->last_configure.width;
      size.height = view->last_configure.height;
    }
    if (!IsValidSize(size.width, size.height)) {
      size = view->size_hints[ToInt(SizeHint::Default)];
    }

    sizeHints.flags       = PBaseSize | PMinSize | PMaxSize;
    sizeHints.base_width  = (int)size.width;
    sizeHints.base_height = (int)size.height;
    sizeHints.min_width   = (int)size.width;
    sizeHints.min_height  = (int)size.height;
    sizeHints.max_width   = (int)size.width;
    sizeHints.max_height  = (int)size.height;
  } else {
    // Avoid setting PBaseSize for top level views to avoid window manager bugs
    const Area defaultSize = view->size_hints[ToInt(SizeHint::Default)];
    if (IsValidArea(defaultSize) && view->parent) {
      sizeHints.flags |= PBaseSize;
      sizeHints.base_width  = defaultSize.width;
      sizeHints.base_height = defaultSize.height;
    }

    const Area minSize = view->size_hints[ToInt(SizeHint::Min)];
    if (IsValidArea(minSize)) {
      sizeHints.flags |= PMinSize;
      sizeHints.min_width  = minSize.width;
      sizeHints.min_height = minSize.height;
    }

    const Area maxSize = view->size_hints[ToInt(SizeHint::Max)];
    if (IsValidArea(maxSize)) {
      sizeHints.flags |= PMaxSize;
      sizeHints.max_width  = maxSize.width;
      sizeHints.max_height = maxSize.height;
    }

    const Area fixedAspect = view->size_hints[ToInt(SizeHint::FixedAspect)];
    if (IsValidArea(fixedAspect)) {
      sizeHints.flags |= PAspect;
      sizeHints.min_aspect.x = fixedAspect.width;
      sizeHints.min_aspect.y = fixedAspect.height;
      sizeHints.max_aspect.x = fixedAspect.width;
      sizeHints.max_aspect.y = fixedAspect.height;
    }
  }

  XSetWMNormalHints(display, view->impl->win, &sizeHints);
  return Status::Success;
}

static Status
defineCursorName(View* const view, const char* const name)
{
  ViewInternals* const impl    = view->impl;
  World* const     world   = view->world;
  Display* const       display = world->impl->display;

  // Load cursor theme
  const char* theme = XcursorGetTheme(display);
  if (!theme) {
    // If that fails (like on Linux Mint 21.1), "default" usually works
    theme = "default";
  }

  // Get the default size and cursor image from it
  const int           size  = XcursorGetDefaultSize(display);
  XcursorImage* const image = XcursorLibraryLoadImage(name, theme, size);
  if (!image) {
    return Status::BadParameter;
  }

  // Load a cursor from the image
  const Cursor cur = XcursorImageLoadCursor(display, image);
  XcursorImageDestroy(image);
  if (!cur) {
    return Status::UnknownError;
  }

  // Set the view's cursor to the new loaded one
  XDefineCursor(display, impl->win, cur);
  XFreeCursor(display, cur);
  return Status::Success;
}

static void
clearX11Clipboard(PuglX11Clipboard* const board)
{
  for (unsigned long i = 0; i < board->numFormats; ++i) {
    free(board->formatStrings[i]);
    board->formatStrings[i] = NULL;
  }

  board->source              = k_x11_none;
  board->numFormats          = 0;
  board->acceptedFormatIndex = UINT32_MAX;
  board->acceptedFormat      = k_x11_none;
  board->data.len            = 0;
}

Point
windowing::GetAncestorCenter(const View* const view)
{
  Display* const    display       = view->world->impl->display;
  const int         screen        = view->impl->screen;
  XWindowAttributes ancestorAttrs = PUGL_INIT_STRUCT;
  XGetWindowAttributes(display, RootWindow(display, screen), &ancestorAttrs);

  const Point center = {
    (s16)(ancestorAttrs.x + (ancestorAttrs.width / 2)),
    (s16)(ancestorAttrs.y + (ancestorAttrs.height / 2))};
  return center;
}

Status
windowing::Realize(View* const view)
{
  ViewInternals* const impl    = view->impl;
  World* const     world   = view->world;
  PuglX11Atoms* const  atoms   = &view->world->impl->atoms;
  Display* const       display = world->impl->display;
  const int            screen  = DefaultScreen(display);
  const Window         root    = RootWindow(display, screen);
  const Window         parent  = view->parent ? (Window)view->parent : root;
  XSetWindowAttributes attr    = PUGL_INIT_STRUCT;
  Status           st      = Status::Success;

  // Ensure that we're unrealized
  if (impl->win) {
    return Status::Failure;
  }

  // Check that the basic required configuration has been done
  if ((st = PreRealize(view)) != Status::Success) {
    return st;
  }

  // Configure the backend to get the visual info
  impl->screen = screen;
  if ((st = view->backend->configure(view)) != Status::Success || !impl->vi) {
    view->backend->destroy(view);
    return st != Status::Success ? st : Status::BackendFailed;
  }

  // Create a colormap based on the visual info from the backend
  attr.colormap = XCreateColormap(display, parent, impl->vi->visual, AllocNone);

  // Set the event mask to request all of the event types we react to
  attr.event_mask |= ButtonPressMask;
  attr.event_mask |= ButtonReleaseMask;
  attr.event_mask |= EnterWindowMask;
  attr.event_mask |= ExposureMask;
  attr.event_mask |= FocusChangeMask;
  attr.event_mask |= KeyPressMask;
  attr.event_mask |= KeyReleaseMask;
  attr.event_mask |= LeaveWindowMask;
  attr.event_mask |= PointerMotionMask;
  attr.event_mask |= PropertyChangeMask;
  attr.event_mask |= StructureNotifyMask;
  attr.event_mask |= VisibilityChangeMask;

  // Calculate the initial window frame
  const Area  initialSize = GetInitialSize(view);
  const Point initialPos  = GetInitialPosition(view, initialSize);

  // Create the window
  impl->win = XCreateWindow(display,
                            parent,
                            initialPos.x,
                            initialPos.y,
                            initialSize.width,
                            initialSize.height,
                            0,
                            impl->vi->depth,
                            InputOutput,
                            impl->vi->visual,
                            CWColormap | CWEventMask,
                            &attr);

  // Create the backend drawing context/surface
  if ((st = view->backend->create(view)) != Status::Success) {
    return st;
  }

  // Set window type
  const Atom windowType = atoms->NET_WM_WINDOW_TYPE_NORMAL;
  XChangeProperty(display,
                  impl->win,
                  atoms->NET_WM_WINDOW_TYPE,
                  XA_ATOM,
                  32,
                  PropModeReplace,
                  (const unsigned char*)&windowType,
                  1);

  // Set basic window hints and attributes
  char* const className = world->strings[ToInt(StringHint::ClassName)];
  XClassHint  classHint = {className, className};
  XSetClassHint(display, impl->win, &classHint);
  SetViewString(view, StringHint::WindowTitle, view->strings[ToInt(StringHint::WindowTitle)]);
  updateSizeHints(view);

  // Set PID and hostname so the window manager can access our process
  char       hostname[256] = PUGL_INIT_STRUCT;
  const long pid           = (long)getpid();
  if (pid > 0 && !gethostname(hostname, sizeof(hostname))) {
    hostname[sizeof(hostname) - 1] = '\0';
    XChangeProperty(display,
                    impl->win,
                    atoms->WM_CLIENT_MACHINE,
                    XA_STRING,
                    8,
                    PropModeReplace,
                    (const uint8_t*)hostname,
                    (int)strlen(hostname));

    XChangeProperty(display,
                    impl->win,
                    atoms->NET_WM_PID,
                    XA_CARDINAL,
                    32,
                    PropModeReplace,
                    (const uint8_t*)&pid,
                    1);
  }

  // Set supported WM protocols
  Atom protocols[] = {atoms->NET_WM_PING, atoms->WM_DELETE_WINDOW};
  XSetWMProtocols(display, impl->win, protocols, (parent == root) ? 2 : 1);

  // Create input context
  if (world->impl->xim) {
    impl->xic = XCreateIC(world->impl->xim,
                          XNInputStyle,
                          XIMPreeditNothing | XIMStatusNothing,
                          XNClientWindow,
                          impl->win,
                          XNFocusWindow,
                          impl->win,
                          (XIM)0);
  }

  st = DispatchSimpleEvent(view, EventType::Realize);

  /* Flush before returning for two reasons: so that hints are available to the
     view's parent via the X server during embedding, and so that the X server
     has a chance to create the window (and make its actual position and size
     known) before any children are created.  Potential bugs aside, this
     increases the chances that an application will be cleanly configured once
     on startup with the correct position and size. */
  XFlush(display);
  return st;
}

Status
windowing::Unrealize(View* const view)
{
  ViewInternals* const impl = view->impl;
  if (!impl || !impl->win) {
    return Status::Failure;
  }

  DispatchSimpleEvent(view, EventType::Unrealize);
  clearX11Clipboard(&impl->clipboard);

  if (impl->xic) {
    XDestroyIC(impl->xic);
    impl->xic = NULL;
  }

  if (view->backend) {
    view->backend->destroy(view);
  }

  if (view->world->impl->display && impl->win) {
    XDestroyWindow(view->world->impl->display, impl->win);
    impl->win = k_x11_none;
  }

  XFree(impl->vi);
  impl->vi = NULL;

  memset(&view->last_configure, 0, sizeof(ConfigureEvent));
  memset(&view->impl->pendingConfigure, 0, sizeof(Event));
  memset(&view->impl->pendingExpose, 0, sizeof(Event));

  if (impl->mapped) {
    view->impl->pendingConfigure.configure.style |= k_view_style_mapped;
  }

  return Status::Success;
}

Status
windowing::Show(View* const view, const ShowCommand command)
{
  Status st = view->impl->win ? Status::Success : Realize(view);

  if (st == Status::Success) {
    switch (command) {
    case ShowCommand::Passive:
      XMapWindow(view->world->impl->display, view->impl->win);
      break;
    case ShowCommand::Raise:
      XMapRaised(view->world->impl->display, view->impl->win);
      break;
    }

    if (view->stage == ViewStage::Configured) {
      st = ObscureView(view);
    }
  }

  return st;
}

Status
windowing::Hide(View* const view)
{
  XUnmapWindow(view->world->impl->display, view->impl->win);
  return Status::Success;
}

void
windowing::FreeViewInternals(View* const view)
{
  if (view && view->impl) {
    Unrealize(view);
    free(view->impl->clipboard.data.data);
    free(view->impl->clipboard.formats);
    free(view->impl->clipboard.formatStrings);
    free(view->impl);
  }
}

void
windowing::FreeWorldInternals(World* const world)
{
  if (world->impl->xim) {
    XCloseIM(world->impl->xim);
  }
  XCloseDisplay(world->impl->display);
  free(world->impl->timers);
  free(world->impl);
}

static Key
keyInRange(const KeySym  xSym,
           const KeySym  xMin,
           const KeySym  xMax,
           const Key puglMin)
{
  return (xSym >= xMin && xSym <= xMax) ? (Key)(puglMin + (xSym - xMin))
                                        : k_key_none;
}

static Key
keySymToSpecial(const KeySym sym)
{
  Key key = k_key_none;
  if ((key = keyInRange(sym, XK_F1, XK_F12, k_key_f1)) ||
      (key = keyInRange(sym, XK_Page_Up, XK_End, k_key_page_up)) ||
      (key = keyInRange(sym, XK_Home, XK_Down, k_key_home)) ||
      (key = keyInRange(sym, XK_Shift_L, XK_Control_R, k_key_shift_l)) ||
      (key = keyInRange(sym, XK_Alt_L, XK_Super_R, k_key_alt_l)) ||
      (key = keyInRange(sym, XK_KP_Home, XK_KP_Down, k_key_pad_home)) ||
      (key = keyInRange(sym, XK_KP_0, XK_KP_9, k_key_pad_0)) ||
      (key = keyInRange(sym, XK_KP_Begin, XK_KP_Delete, k_key_pad_clear)) ||
      (key = keyInRange(
         sym, XK_KP_Multiply, XK_KP_Divide, k_key_pad_multiply))) {
    return key;
  }

  // clang-format off
  switch (sym) {
  case XK_ISO_Level3_Shift: return k_key_alt_r;
  case XK_Pause:            return k_key_pause;
  case XK_Scroll_Lock:      return k_key_scroll_lock;
  case XK_Print:            return k_key_print_screen;
  case XK_Insert:           return k_key_insert;
  case XK_Menu:             return k_key_menu;
  case XK_Num_Lock:         return k_key_num_lock;
  case XK_KP_Enter:         return k_key_pad_enter;
  case XK_KP_Page_Up:       return k_key_pad_page_up;
  case XK_KP_Page_Down:     return k_key_pad_page_down;
  case XK_KP_End:           return k_key_pad_end;
  case XK_KP_Equal:         return k_key_pad_clear;
  case XK_Caps_Lock:        return k_key_caps_lock;
  default: break;
  }
  // clang-format on

  return k_key_none;
}

static int
lookupString(XIC xic, XEvent* const xevent, char* const str, KeySym* const sym)
{
  int status = 0;

#ifdef X_HAVE_UTF8_STRING
  const int n = Xutf8LookupString(xic, &xevent->xkey, str, 7, sym, &status);
#else
  const int n = XmbLookupString(xic, &xevent->xkey, str, 7, sym, &status);
#endif

  return status == XBufferOverflow ? 0 : n;
}

static void
translateKey(View* const view, XEvent* const xevent, Event* const event)
{
  const unsigned state  = xevent->xkey.state;
  const bool     filter = XFilterEvent(xevent, k_x11_none);

  event->key.keycode = xevent->xkey.keycode;

  // Mask off the control and shift bits to get the lowercase "main" symbol
  xevent->xkey.state =
    xevent->xkey.state & ~(unsigned)(ControlMask | ShiftMask);

  // Lookup unshifted key
  char          ustr[8] = PUGL_INIT_STRUCT;
  KeySym        sym     = 0;
  const int     ufound  = XLookupString(&xevent->xkey, ustr, 8, &sym, NULL);
  const Key special = keySymToSpecial(sym);
  if (special) {
    event->key.state = FilterMods(event->key.state, special);
    event->key.key   = special;
  } else if (ufound > 0) {
    event->key.key = (Key)DecodeUtf8((const uint8_t*)ustr);
  }

  if (xevent->type == k_x11_key_press && !filter && !(special && ufound <= 0) &&
      view->impl->xic) {
    // Lookup shifted key for possible text event
    xevent->xkey.state = state;

    char      sstr[8] = PUGL_INIT_STRUCT;
    const int sfound  = lookupString(view->impl->xic, xevent, sstr, &sym);
    if (sfound > 0) {
      // Dispatch key event now
      DispatchEvent(view, event);

      // "Return" a text event in its place
      event->text.type      = EventType::Text;
      event->text.character = DecodeUtf8((const uint8_t*)sstr);
      memcpy(event->text.string, sstr, sizeof(sstr));
    }
  }
}

static uint32_t
translateModifiers(const unsigned xstate)
{
  return (((xstate & ShiftMask) ? (uint32_t)k_mod_shift : 0U) |
          ((xstate & ControlMask) ? (uint32_t)k_mod_ctrl : 0U) |
          ((xstate & Mod1Mask) ? (uint32_t)k_mod_alt : 0U) |
          ((xstate & Mod4Mask) ? (uint32_t)k_mod_super : 0U) |
          ((xstate & Mod2Mask) ? (uint32_t)k_mod_num_lock : 0U) |
          ((xstate & Mod3Mask) ? (uint32_t)k_mod_scroll_lock : 0U) |
          ((xstate & LockMask) ? (uint32_t)k_mod_caps_lock : 0U));
}

static Status
getAtomProperty(View* const view,
                const Window    window,
                const Atom      property,
                unsigned long*  numValues,
                Atom**          values)
{
  Atom          actualType   = 0;
  int           actualFormat = 0;
  unsigned long bytesAfter   = 0;

  return (XGetWindowProperty(view->world->impl->display,
                             window,
                             property,
                             0,
                             LONG_MAX,
                             False,
                             XA_ATOM,
                             &actualType,
                             &actualFormat,
                             numValues,
                             &bytesAfter,
                             (unsigned char**)values) == k_x11_success)
           ? Status::Success
           : Status::Failure;
}

static PuglX11Clipboard*
getX11SelectionClipboard(View* const view, const Atom selection)
{
  return (selection == view->world->impl->atoms.CLIPBOARD)
           ? &view->impl->clipboard
           : NULL;
}

static Status
setClipboardFormats(View* const         view,
                    PuglX11Clipboard* const board,
                    const unsigned long     numFormats,
                    const Atom* const       formats)
{
  // Clear current board formats
  for (unsigned long i = 0; i < board->numFormats; ++i) {
    free(board->formatStrings[i]);
    board->formatStrings[i] = NULL;
  }

  board->numFormats = 0;

  // Enlarge formats array
  Atom* const newFormats =
    (Atom*)realloc(board->formats, numFormats * sizeof(Atom));
  if (!newFormats) {
    return Status::NoMemory;
  }

  board->formats = newFormats;

  // Enlarge format strings array
  char** const newFormatStrings =
    (char**)realloc(board->formatStrings, numFormats * sizeof(char*));
  if (!newFormatStrings) {
    return Status::NoMemory;
  }

  board->formatStrings = newFormatStrings;

  // Both UTF8_STRING and a bare "text/plain" target are exposed as
  // "text/plain", but sources like GTK serve the bare target as ASCII (with
  // \uXXXX escapes), so drop it when the UTF-8 one is available
  bool hasUtf8String = false;
  for (unsigned long i = 0; i < numFormats; ++i) {
    if (formats[i] == view->world->impl->atoms.UTF8_STRING) {
      hasUtf8String = true;
    }
  }

  for (unsigned long i = 0; i < numFormats; ++i) {
    if (formats[i]) {
      char* const name = XGetAtomName(view->world->impl->display, formats[i]);
      const char* type = NULL;

      if (hasUtf8String && !strcmp(name, "text/plain")) {
        type = NULL;
      } else if (strchr(name, '/')) { // MIME type (hopefully)
        type = name;
      } else if (!strcmp(name, "UTF8_STRING")) { // Plain text
        type = "text/plain";
      }

      if (type) {
        const size_t typeLen      = strlen(type);
        char* const  formatString = (char*)calloc(typeLen + 1, 1);

        memcpy(formatString, type, typeLen + 1);

        board->formats[board->numFormats]       = formats[i];
        board->formatStrings[board->numFormats] = formatString;
        ++board->numFormats;
      }

      XFree(name);
    }
  }

  return Status::Success;
}

static Event
translateClientMessage(View* const view, XClientMessageEvent message)
{
  Display* const            display = view->world->impl->display;
  const PuglX11Atoms* const atoms   = &view->world->impl->atoms;
  Event                 event   = {{EventType::Nothing, 0U}};

  if (message.message_type == atoms->WM_PROTOCOLS) {
    const Atom protocol = (Atom)message.data.l[0];
    if (protocol == atoms->WM_DELETE_WINDOW) {
      event.type = EventType::Close;
    } else if (protocol == atoms->NET_WM_PING) {
      const Window root    = RootWindow(display, view->impl->screen);
      XEvent       reply   = {ClientMessage};
      reply.xclient        = message;
      reply.xclient.window = root;
      XSendEvent(display,
                 root,
                 False,
                 SubstructureNotifyMask | SubstructureRedirectMask,
                 &reply);
    }
  } else if (message.message_type == atoms->PUGL_CLIENT_MSG) {
    event.type         = EventType::Client;
    event.client.data1 = (uintptr_t)message.data.l[0];
    event.client.data2 = (uintptr_t)message.data.l[1];
  }

  return event;
}

static ViewStyleFlags
getCurrentViewStyleFlags(View* const view)
{
  const PuglX11Atoms* const atoms = &view->world->impl->atoms;

  unsigned long      numHints = 0;
  Atom*              hints    = NULL;
  ViewStyleFlags state    = 0U;
  if (getAtomProperty(
        view, view->impl->win, atoms->NET_WM_STATE, &numHints, &hints) == Status::Success) {
    for (unsigned long i = 0; i < numHints; ++i) {
      if (hints[i] == atoms->NET_WM_STATE_MAXIMIZED_VERT) {
        state |= k_view_style_tall;
      } else if (hints[i] == atoms->NET_WM_STATE_MAXIMIZED_HORZ) {
        state |= k_view_style_wide;
      } else if (hints[i] == atoms->NET_WM_STATE_HIDDEN) {
        state |= k_view_style_hidden;
      } else if (hints[i] == atoms->NET_WM_STATE_FULLSCREEN) {
        state |= k_view_style_fullscreen;
      } else if (hints[i] == atoms->NET_WM_STATE_MODAL) {
        state |= k_view_style_modal;
      } else if (hints[i] == atoms->NET_WM_STATE_ABOVE) {
        state |= k_view_style_above;
      } else if (hints[i] == atoms->NET_WM_STATE_BELOW) {
        state |= k_view_style_below;
      } else if (hints[i] == atoms->NET_WM_STATE_DEMANDS_ATTENTION) {
        state |= k_view_style_demanding;
      }
    }
  }

  if (view->impl->mapped) {
    state |= k_view_style_mapped;
  }

  return state;
}

static Event
getCurrentConfiguration(View* const view)
{
  Display* const display = view->world->impl->display;

  // Get window size from attributes
  XWindowAttributes attrs;
  XGetWindowAttributes(display, view->impl->win, &attrs);

  // Get window position (relative to the root window if not a child)
  Window ignoredChild = 0;
  int    x            = attrs.x;
  int    y            = attrs.y;
  if (!view->parent) {
    XTranslateCoordinates(
      display, view->impl->win, attrs.root, 0, 0, &x, &y, &ignoredChild);
  }

  // Build a configure event based on the current window configuration
  Event configureEvent        = {{EventType::Configure, 0U}};
  configureEvent.configure.x      = (s16)x;
  configureEvent.configure.y      = (s16)y;
  configureEvent.configure.width  = (u16)attrs.width;
  configureEvent.configure.height = (u16)attrs.height;
  configureEvent.configure.style  = getCurrentViewStyleFlags(view);

  return configureEvent;
}

static Event
makeConfigureEvent(View* const view)
{
  Event event = view->impl->pendingConfigure;

  if (event.type != EventType::Configure) {
    event = getCurrentConfiguration(view);
  } else if (view->impl->mapped) {
    event.configure.style |= k_view_style_mapped;
  } else {
    event.configure.style &= ~(ViewStyleFlags)k_view_style_mapped;
  }

  return event;
}

static Event
translatePropertyNotify(View* const view, XPropertyEvent message)
{
  const ViewInternals* const impl  = view->impl;
  const PuglX11Atoms* const  atoms = &view->world->impl->atoms;
  Event                  event = {{EventType::Nothing, 0U}};

  if (message.atom == atoms->NET_WM_STATE) {
    // Get all the current states set in the window hints
    unsigned long numHints = 0;
    Atom*         hints    = NULL;
    if (getAtomProperty(view, impl->win, message.atom, &numHints, &hints) != Status::Success) {
      return event;
    }

    // Make a configure event based on the current configuration to update
    event                 = makeConfigureEvent(view);
    event.configure.style = getCurrentViewStyleFlags(view); // FIXME: necessary?

    XFree(hints);
  }

  return event;
}

static Event
translateEvent(View* const view, XEvent xevent)
{
  Event event = {{EventType::Nothing, 0U}};
  event.any.flags = xevent.xany.send_event ? k_event_flag_is_send_event : 0;

  switch (xevent.type) {
  case ClientMessage:
    event = translateClientMessage(view, xevent.xclient);
    break;
  case PropertyNotify:
    event = translatePropertyNotify(view, xevent.xproperty);
    break;
  case VisibilityNotify:
    event = makeConfigureEvent(view);
    break;
  case MapNotify:
    view->impl->mapped = true;
    event              = makeConfigureEvent(view);
    break;
  case UnmapNotify:
    view->impl->mapped = false;
    event              = makeConfigureEvent(view);
    break;
  case ConfigureNotify:
    event                  = makeConfigureEvent(view);
    event.configure.width  = (u16)xevent.xconfigure.width;
    event.configure.height = (u16)xevent.xconfigure.height;
    if (view->parent) {
      // Use window position relative to parent
      event.configure.x = (s16)xevent.xconfigure.x;
      event.configure.y = (s16)xevent.xconfigure.y;
    } else {
      // Get window position relative to the root
      Display* const display = view->world->impl->display;
      const Window   win     = view->impl->win;
      const Window   root    = RootWindow(display, view->impl->screen);
      int            x       = 0;
      int            y       = 0;
      Window         ignored = 0;
      if (XTranslateCoordinates(display, win, root, 0, 0, &x, &y, &ignored)) {
        event.configure.x = (s16)x;
        event.configure.y = (s16)y;
      }
    }
    break;
  case k_x11_expose:
    event.type          = EventType::Expose;
    event.expose.x      = (s16)xevent.xexpose.x;
    event.expose.y      = (s16)xevent.xexpose.y;
    event.expose.width  = (u16)xevent.xexpose.width;
    event.expose.height = (u16)xevent.xexpose.height;
    break;
  case MotionNotify:
    event.type         = EventType::Motion;
    event.motion.time  = (double)xevent.xmotion.time / 1e3;
    event.motion.x     = xevent.xmotion.x;
    event.motion.y     = xevent.xmotion.y;
    event.motion.x_root = xevent.xmotion.x_root;
    event.motion.y_root = xevent.xmotion.y_root;
    event.motion.state = translateModifiers(xevent.xmotion.state);
    if (xevent.xmotion.is_hint == NotifyHint) {
      event.motion.flags |= k_event_flag_is_hint;
    }
    break;
  case k_x11_button_press:
  case k_x11_button_release:
    if (xevent.type == k_x11_button_press && xevent.xbutton.button >= 4 &&
        xevent.xbutton.button <= 7) {
      event.type         = EventType::Scroll;
      event.scroll.time  = (double)xevent.xbutton.time / 1e3;
      event.scroll.x     = xevent.xbutton.x;
      event.scroll.y     = xevent.xbutton.y;
      event.scroll.x_root = xevent.xbutton.x_root;
      event.scroll.y_root = xevent.xbutton.y_root;
      event.scroll.state = translateModifiers(xevent.xbutton.state);
      event.scroll.dx    = 0.0;
      event.scroll.dy    = 0.0;
      switch (xevent.xbutton.button) {
      case 4:
        event.scroll.dy        = 1.0;
        event.scroll.direction = ScrollDirection::Up;
        break;
      case 5:
        event.scroll.dy        = -1.0;
        event.scroll.direction = ScrollDirection::Down;
        break;
      case 6:
        event.scroll.dx        = -1.0;
        event.scroll.direction = ScrollDirection::Left;
        break;
      case 7:
        event.scroll.dx        = 1.0;
        event.scroll.direction = ScrollDirection::Right;
        break;
      }
    } else if (xevent.xbutton.button < 4 || xevent.xbutton.button > 7) {
      event.button.type   = ((xevent.type == k_x11_button_press) ? EventType::ButtonPress
                                                          : EventType::ButtonRelease);
      event.button.time   = (double)xevent.xbutton.time / 1e3;
      event.button.x      = xevent.xbutton.x;
      event.button.y      = xevent.xbutton.y;
      event.button.x_root  = xevent.xbutton.x_root;
      event.button.y_root  = xevent.xbutton.y_root;
      event.button.state  = translateModifiers(xevent.xbutton.state);
      event.button.button = xevent.xbutton.button - 1;
      if (event.button.button == 1) {
        event.button.button = 2;
      } else if (event.button.button == 2) {
        event.button.button = 1;
      } else if (event.button.button >= 7) {
        event.button.button -= 4;
      }
    }
    break;
  case k_x11_key_press:
  case k_x11_key_release:
    event.type =
      ((xevent.type == k_x11_key_press) ? EventType::KeyPress : EventType::KeyRelease);
    event.key.time  = (double)xevent.xkey.time / 1e3;
    event.key.x     = xevent.xkey.x;
    event.key.y     = xevent.xkey.y;
    event.key.x_root = xevent.xkey.x_root;
    event.key.y_root = xevent.xkey.y_root;
    event.key.state = translateModifiers(xevent.xkey.state);
    translateKey(view, &xevent, &event);
    break;
  case EnterNotify:
  case LeaveNotify:
    event.type =
      ((xevent.type == EnterNotify) ? EventType::PointerIn : EventType::PointerOut);
    event.crossing.time  = (double)xevent.xcrossing.time / 1e3;
    event.crossing.x     = xevent.xcrossing.x;
    event.crossing.y     = xevent.xcrossing.y;
    event.crossing.x_root = xevent.xcrossing.x_root;
    event.crossing.y_root = xevent.xcrossing.y_root;
    event.crossing.state = translateModifiers(xevent.xcrossing.state);
    event.crossing.mode  = CrossingMode::Normal;
    if (xevent.xcrossing.mode == NotifyGrab) {
      event.crossing.mode = CrossingMode::Grab;
    } else if (xevent.xcrossing.mode == NotifyUngrab) {
      event.crossing.mode = CrossingMode::Ungrab;
    }
    break;

  case k_x11_focus_in:
  case k_x11_focus_out:
    event.type = (xevent.type == k_x11_focus_in) ? EventType::FocusIn : EventType::FocusOut;
    event.focus.mode = CrossingMode::Normal;
    if (xevent.xfocus.mode == NotifyGrab) {
      event.focus.mode = CrossingMode::Grab;
    } else if (xevent.xfocus.mode == NotifyUngrab) {
      event.focus.mode = CrossingMode::Ungrab;
    }
    break;

  default:
    break;
  }

  return event;
}

static Status
puglGrabFocus(View* const view)
{
  ViewInternals* const impl    = view->impl;
  Display* const       display = view->world->impl->display;
  XWindowAttributes    attrs   = PUGL_INIT_STRUCT;

  if (!impl->win || !XGetWindowAttributes(display, impl->win, &attrs)) {
    return Status::UnknownError;
  }

  if (attrs.map_state != IsViewable) {
    return Status::Failure;
  }

  XSetInputFocus(display, impl->win, (int)k_x11_none, CurrentTime);
  return Status::Success;
}

static bool
puglHasFocus(const View* const view)
{
  int    revertTo      = 0;
  Window focusedWindow = 0;
  XGetInputFocus(view->world->impl->display, &focusedWindow, &revertTo);
  return focusedWindow == view->impl->win;
}

Status
windowing::SetWantsAllKeyboardEvents(View*               view,
                              bool                    wantsEvents,
                              KeyboardEventFilter filterFunction)
{
  (void)filterFunction;

  if (wantsEvents) {
    if (!puglHasFocus(view)) {
      puglGrabFocus(view);
    }
  }

  return Status::Success;
}

Status
windowing::StartTimer(View* const view, const uintptr_t id, const double timeout)
{
  if (view->world->impl->syncSupported) {
    XSyncValue value;
    XSyncIntToValue(&value, (int)floor(timeout * 1000.0));

    WorldInternals*  w       = view->world->impl;
    Display* const       display = w->display;
    const XSyncCounter   counter = w->serverTimeCounter;
    const XSyncTestType  type    = XSyncPositiveTransition;
    const XSyncTrigger   trigger = {counter, XSyncRelative, value, type};
    XSyncAlarmAttributes attr    = {trigger, value, True, XSyncAlarmActive};
    const XSyncAlarm     alarm   = XSyncCreateAlarm(display, 0x17, &attr);
    const PuglTimer      timer   = {alarm, view, id};

    if (alarm != k_x11_none) {
      for (size_t i = 0; i < w->numTimers; ++i) {
        if (w->timers[i].view == view && w->timers[i].id == id) {
          // Replace existing timer
          XSyncDestroyAlarm(w->display, w->timers[i].alarm);
          w->timers[i] = timer;
          return Status::Success;
        }
      }

      // Add new timer
      const size_t     size      = ++w->numTimers * sizeof(timer);
      PuglTimer* const newTimers = (PuglTimer*)realloc(w->timers, size);
      if (newTimers) {
        w->timers                   = newTimers;
        w->timers[w->numTimers - 1] = timer;
        return Status::Success;
      }
    }
  }

  return Status::Failure;
}

Status
windowing::StopTimer(View* const view, const uintptr_t id)
{
  WorldInternals* w = view->world->impl;

  for (size_t i = 0; i < w->numTimers; ++i) {
    if (w->timers[i].view == view && w->timers[i].id == id) {
      XSyncDestroyAlarm(w->display, w->timers[i].alarm);

      if (i != w->numTimers - 1) {
        memmove(w->timers + i,
                w->timers + i + 1,
                sizeof(PuglTimer) * (w->numTimers - i - 1));
      }

      memset(&w->timers[w->numTimers - 1], 0, sizeof(PuglTimer));

      --w->numTimers;
      return Status::Success;
    }
  }

  return Status::Failure;
}

static XEvent
eventToX(View* const view, const Event* const event)
{
  XEvent xev          = PUGL_INIT_STRUCT;
  xev.xany.send_event = True;

  switch (event->type) {
  case EventType::Expose: {
    const double x = floor(event->expose.x);
    const double y = floor(event->expose.y);
    const double w = ceil(event->expose.x + event->expose.width) - x;
    const double h = ceil(event->expose.y + event->expose.height) - y;

    xev.xexpose.type    = k_x11_expose;
    xev.xexpose.serial  = 0;
    xev.xexpose.display = view->world->impl->display;
    xev.xexpose.window  = view->impl->win;
    xev.xexpose.x       = (int)x;
    xev.xexpose.y       = (int)y;
    xev.xexpose.width   = (int)w;
    xev.xexpose.height  = (int)h;
    break;
  }

  case EventType::Client:
    xev.xclient.type         = ClientMessage;
    xev.xclient.serial       = 0;
    xev.xclient.send_event   = True;
    xev.xclient.display      = view->world->impl->display;
    xev.xclient.window       = view->impl->win;
    xev.xclient.message_type = view->world->impl->atoms.PUGL_CLIENT_MSG;
    xev.xclient.format       = 32;
    xev.xclient.data.l[0]    = (long)event->client.data1;
    xev.xclient.data.l[1]    = (long)event->client.data2;
    break;

  default:
    break;
  }

  return xev;
}

Status
windowing::SendEvent(View* const view, const Event* const event)
{
  ViewInternals* const impl    = view->impl;
  Display* const       display = view->world->impl->display;
  XEvent               xev     = PUGL_INIT_STRUCT;
  if (!impl->win) {
    return Status::Failure;
  }

  if (event->type == EventType::Close) {
    xev.xclient.type         = ClientMessage;
    xev.xclient.serial       = 0;
    xev.xclient.send_event   = True;
    xev.xclient.display      = display;
    xev.xclient.window       = impl->win;
    xev.xclient.message_type = view->world->impl->atoms.NET_CLOSE_WINDOW;
    xev.xclient.format       = 32;
    xev.xclient.data.l[0]    = CurrentTime;
    xev.xclient.data.l[1]    = 1;

    return puglX11Status(
      XSendEvent(display,
                 RootWindow(display, impl->screen),
                 False,
                 SubstructureNotifyMask | SubstructureRedirectMask,
                 &xev));
  }

  xev = eventToX(view, event);
  if (xev.type) {
    return puglX11Status(XSendEvent(display, impl->win, False, 0, &xev));
  }

  return Status::Unsupported;
}

static void
mergeExposeEvents(ExposeEvent* const dst, const ExposeEvent* const src)
{
  if (dst->type == EventType::Nothing) {
    if (src->width && src->height) {
      *dst = *src;
    }
  } else {
    const int dst_r = dst->x + dst->width;
    const int src_r = src->x + src->width;
    const int max_x = MAX(dst_r, src_r);
    const int dst_b = dst->y + dst->height;
    const int src_b = src->y + src->height;
    const int max_y = MAX(dst_b, src_b);

    dst->x      = (s16)MIN(dst->x, src->x);
    dst->y      = (s16)MIN(dst->y, src->y);
    dst->width  = (u16)(max_x - dst->x);
    dst->height = (u16)(max_y - dst->y);
  }
}

static Status
retrieveSelection(const World* const world,
                  View* const        view,
                  const Atom             property,
                  const Atom             type,
                  Blob* const        result)
{
  uint8_t*      value          = NULL;
  Atom          actualType     = 0U;
  int           actualFormat   = 0;
  unsigned long actualNumItems = 0U;
  unsigned long bytesAfter     = 0U;

  if (XGetWindowProperty(world->impl->display,
                         view->impl->win,
                         property,
                         0,
                         0x1FFFFFFF,
                         False,
                         type,
                         &actualType,
                         &actualFormat,
                         &actualNumItems,
                         &bytesAfter,
                         &value) != k_x11_success) {
    return Status::Failure;
  }

  if (value && actualFormat == 8 && bytesAfter == 0) {
    SetBlob(result, value, actualNumItems);
  }

  XFree(value);
  return Status::Success;
}

static Status
handleSelectionNotify(const World* const       world,
                      View* const              view,
                      const XSelectionEvent* const event)
{
  const PuglX11Atoms* const atoms = &world->impl->atoms;

  Display* const          display   = view->world->impl->display;
  const Atom              selection = event->selection;
  PuglX11Clipboard* const board     = getX11SelectionClipboard(view, selection);
  Event               puglEvent = {{EventType::Nothing, 0U}};

  if (event->target == atoms->TARGETS) {
    // Notification of available datatypes
    unsigned long numFormats = 0;
    Atom*         formats    = NULL;
    if (getAtomProperty(
          view, event->requestor, event->property, &numFormats, &formats) == Status::Success &&
        setClipboardFormats(view, board, numFormats, formats) == Status::Success) {
      const DataOfferEvent offer = {
        EventType::DataOffer, 0U, (double)event->time / 1e3};

      puglEvent.offer            = offer;
      board->acceptedFormatIndex = UINT32_MAX;
      board->acceptedFormat      = k_x11_none;

      XFree(formats);
    }

  } else if (event->selection == atoms->CLIPBOARD &&
             event->property == XA_PRIMARY &&
             board->acceptedFormatIndex < board->numFormats) {
    // Notification of data from the clipboard
    if (retrieveSelection(
          world, view, event->property, event->target, &board->data) == Status::Success) {
      board->source = XGetSelectionOwner(display, board->selection);

      const DataEvent data = {
        EventType::Data, 0U, (double)event->time / 1e3, board->acceptedFormatIndex};

      puglEvent.data = data;
    }
  }

  return DispatchEvent(view, &puglEvent);
}

static Status
handleSelectionRequest(const World* const              world,
                       View* const                     view,
                       const XSelectionRequestEvent* const request)
{
  Display* const            display = world->impl->display;
  const PuglX11Atoms* const atoms   = &world->impl->atoms;

  PuglX11Clipboard* const board =
    getX11SelectionClipboard(view, request->selection);

  if (!board) {
    return Status::UnknownError;
  }

  if (request->target == atoms->TARGETS) {
    XChangeProperty(world->impl->display,
                    request->requestor,
                    request->property,
                    XA_ATOM,
                    32,
                    PropModeReplace,
                    (const uint8_t*)board->formats,
                    (int)board->numFormats);
  } else {
    XChangeProperty(world->impl->display,
                    request->requestor,
                    request->property,
                    request->target,
                    8,
                    PropModeReplace,
                    (const uint8_t*)board->data.data,
                    (int)board->data.len);
  }

  XSelectionEvent note = {SelectionNotify,
                          request->serial,
                          False,
                          display,
                          request->requestor,
                          request->selection,
                          request->target,
                          request->property,
                          request->time};

  return puglX11Status(
    XSendEvent(world->impl->display, note.requestor, True, 0, (XEvent*)&note));
}

/// Flush pending configure and expose events for all views
[[nodiscard]] static Status
flushExposures(World* const world)
{
  Status st0 = Status::Success;
  Status st1 = Status::Success;
  Status st2 = Status::Success;

  for (size_t i = 0; i < world->num_views; ++i) {
    View* const view = world->views[i];

    // Send update event so the application can trigger redraws
    if (GetVisible(view)) {
      DispatchSimpleEvent(view, EventType::Update);
    }

    // Copy and reset pending events (in case their handlers write new ones)
    const Event configure = view->impl->pendingConfigure;
    const Event expose    = view->impl->pendingExpose;

    view->impl->pendingConfigure.type = EventType::Nothing;
    view->impl->pendingExpose.type    = EventType::Nothing;

    if (expose.type != EventType::Nothing || configure.type != EventType::Nothing) {
      const ExposeEvent* const exposeEvent =
        expose.type != EventType::Nothing ? &expose.expose : NULL;

      if ((st0 = view->backend->enter(view, exposeEvent)) == Status::Success) {
        if (configure.type != EventType::Nothing) {
          st0 = Configure(view, &configure);
        }

        if (expose.type != EventType::Nothing) {
          st1 = view->event_func(view, &expose);
        }
      }

      st2 = view->backend->leave(view, exposeEvent);
    }
  }

  return st0 != Status::Success ? st0 : st1 != Status::Success ? st1 : st2;
}

static bool
handleTimerEvent(World* const world, const XEvent xevent)
{
  if (xevent.type == world->impl->syncEventBase + XSyncAlarmNotify) {
    const XSyncAlarmNotifyEvent* const notify =
      ((const XSyncAlarmNotifyEvent*)&xevent);

    for (size_t i = 0; i < world->impl->numTimers; ++i) {
      if (world->impl->timers[i].alarm == notify->alarm) {
        Event event = {{EventType::Timer, 0U}};
        event.timer.id  = world->impl->timers[i].id;
        DispatchEvent(world->impl->timers[i].view, &event);
      }
    }

    return true;
  }

  return false;
}

static Status
dispatchX11Events(World* const world)
{
  Status st = Status::Success;

  // Flush output to the server once at the start
  Display* display = world->impl->display;
  XFlush(display);

  // Process all queued events (without further flushing)
  while (XEventsQueued(display, QueuedAfterReading) > 0) {
    XEvent xevent;
    XNextEvent(display, &xevent);

    if (handleTimerEvent(world, xevent)) {
      continue;
    }

    View* const view = findView(world, xevent.xany.window);
    if (!view) {
      continue;
    }

    // Handle special events
    if (xevent.type == SelectionClear) {
      PuglX11Clipboard* const board =
        getX11SelectionClipboard(view, xevent.xselectionclear.selection);
      if (board) {
        clearX11Clipboard(board);
      }
    } else if (xevent.type == SelectionNotify) {
      st = handleSelectionNotify(world, view, &xevent.xselection);
    } else if (xevent.type == SelectionRequest) {
      st = handleSelectionRequest(world, view, &xevent.xselectionrequest);
    }

    if (st != Status::Success) {
      break;
    }

    // Translate X11 event to Pugl event
    const Event event = translateEvent(view, xevent);

    switch (event.type) {
    case EventType::Configure:
      // Update configure event to be dispatched after loop
      view->impl->pendingConfigure = event;
      break;
    case EventType::Expose:
      // Expand expose event to be dispatched after loop
      mergeExposeEvents(&view->impl->pendingExpose.expose, &event.expose);
      break;
    case EventType::FocusIn:
      // Set the input context focus
      if (view->impl->xic) {
        XSetICFocus(view->impl->xic);
      }
      break;
    case EventType::FocusOut:
      // Unset the input context focus
      if (view->impl->xic) {
        XUnsetICFocus(view->impl->xic);
      }
      break;
    default:
      // Dispatch event to application immediately
      st = DispatchEvent(view, &event);
      break;
    }
  }

  return st;
}

Status
windowing::Update(World* const world, const double timeout)
{
  const double startTime = GetTime(world);
  Status   st0       = Status::Success;
  Status   st1       = Status::Success;

  world->impl->dispatchingEvents = true;

  if (timeout < 0.0) {
    if ((st0 = pollX11Socket(world, timeout)) == Status::Success) {
      st0 = dispatchX11Events(world);
    }
  } else if (timeout <= 0.001) {
    st0 = dispatchX11Events(world);
  } else {
    const double endTime = startTime + timeout - 0.001;
    double       t       = startTime;
    while (st0 == Status::Success && t < endTime) {
      if ((st0 = pollX11Socket(world, endTime - t)) == Status::Success) {
        st0 = dispatchX11Events(world);
      }

      t = GetTime(world);
    }
  }

  st1 = flushExposures(world);

  world->impl->dispatchingEvents = false;

  return st0 != Status::Success ? st0 : st1;
}

double
windowing::GetTime(const World* const world)
{
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts)) {
    return 0.0;
  }

  return ((double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0) -
         world->start_time;
}

static Status
puglObscureRegion(View* const view,
                  const int       x,
                  const int       y,
                  const unsigned  width,
                  const unsigned  height)
{
  if (!IsValidPosition(x, y) || !IsValidSize(width, height)) {
    return Status::BadParameter;
  }

  const s16 cx = MAX((s16)0, (s16)x);
  const s16 cy = MAX((s16)0, (s16)y);
  const u16  cw = MIN(view->last_configure.width, (u16)width);
  const u16  ch = MIN(view->last_configure.height, (u16)height);

  const ExposeEvent event = {EventType::Expose, 0U, cx, cy, cw, ch};

  if (view->world->impl->dispatchingEvents) {
    // Currently dispatching events, add/expand expose for the loop end
    mergeExposeEvents(&view->impl->pendingExpose.expose, &event);
  } else if (view->impl->win) {
    // Not dispatching events, send an X expose so we wake up next time
    Event exposeEvent = {{EventType::Expose, 0U}};
    exposeEvent.expose    = event;
    return SendEvent(view, &exposeEvent);
  }

  return Status::Success;
}

Status
windowing::ObscureView(View* const view)
{
  return puglObscureRegion(
    view, 0, 0, view->last_configure.width, view->last_configure.height);
}

NativeView
windowing::GetNativeView(View* const view)
{
  return (NativeView)view->impl->win;
}

Status
windowing::ViewStringChanged(View* const      view,
                      const StringHint key,
                      const char* const    value)
{
  Display* const      display = view->world->impl->display;
  const PuglX11Atoms* atoms   = &view->world->impl->atoms;

  if (!view->impl->win) {
    return Status::Success;
  }

  switch (key) {
  case StringHint::Count:
  case StringHint::ClassName:
    break;

  case StringHint::WindowTitle:
    if (value) {
      XStoreName(display, view->impl->win, value);
      XChangeProperty(display,
                      view->impl->win,
                      atoms->NET_WM_NAME,
                      atoms->UTF8_STRING,
                      8,
                      PropModeReplace,
                      (const uint8_t*)value,
                      (int)strlen(value));
    }
    break;
  }

  return Status::Success;
}

double
windowing::GetScaleFactor(const View* const view)
{
  return view->world->impl->scaleFactor;
}

static Status
puglSetWindowSize(View* const view,
                  const unsigned  width,
                  const unsigned  height)
{
  return !view->impl->win
           ? Status::Success
           : puglX11Status(XResizeWindow(
               view->world->impl->display, view->impl->win, width, height));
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

  return st != Status::Success                            ? st
         : (hint == SizeHint::Current) ? puglSetWindowSize(view, width, height)
                                       : updateSizeHints(view);
}

const void*
windowing::GetClipboard(View* const view,
                 const uint32_t  typeIndex,
                 size_t* const   len)
{
  Display* const          display = view->world->impl->display;
  PuglX11Clipboard* const board   = &view->impl->clipboard;

  if (typeIndex != board->acceptedFormatIndex) {
    return NULL;
  }

  const Window owner = XGetSelectionOwner(display, board->selection);
  if (!owner || owner != board->source) {
    *len = 0;
    return NULL;
  }

  *len = board->data.len;
  return board->data.data;
}

Status
windowing::AcceptOffer(View* const                 view,
                const DataOfferEvent* const offer,
                const uint32_t                  typeIndex)
{
  (void)offer;

  ViewInternals* const    impl    = view->impl;
  Display* const          display = view->world->impl->display;
  PuglX11Clipboard* const board   = &view->impl->clipboard;

  board->acceptedFormatIndex = typeIndex;
  board->acceptedFormat      = board->formats[typeIndex];

  // Request the data in the specified type from the general clipboard
  XConvertSelection(display,
                    board->selection,
                    board->acceptedFormat,
                    board->property,
                    impl->win,
                    CurrentTime);

  return Status::Success;
}

Status
windowing::Paste(View* const view)
{
  Display* const          display = view->world->impl->display;
  const PuglX11Atoms*     atoms   = &view->world->impl->atoms;
  const PuglX11Clipboard* board   = &view->impl->clipboard;

  // Request a SelectionNotify for TARGETS (available datatypes)
  XConvertSelection(display,
                    board->selection,
                    atoms->TARGETS,
                    board->property,
                    view->impl->win,
                    CurrentTime);

  return Status::Success;
}

uint32_t
windowing::GetNumClipboardTypes(const View* const view)
{
  return (uint32_t)view->impl->clipboard.numFormats;
}

const char*
windowing::GetClipboardType(const View* const view, const uint32_t typeIndex)
{
  const PuglX11Clipboard* const board = &view->impl->clipboard;

  return typeIndex < board->numFormats ? board->formatStrings[typeIndex] : NULL;
}

Status
windowing::SetClipboard(View* const   view,
                 const char* const type,
                 const void* const data,
                 const size_t      len)
{
  ViewInternals* const    impl    = view->impl;
  Display* const          display = view->world->impl->display;
  PuglX11Clipboard* const board   = &view->impl->clipboard;
  Status              st      = SetBlob(&board->data, data, len);

  if (st == Status::Success) {
    const char* const mimeType = type ? type : "text/plain";

    // Wayland clients behind an X11 bridge (like xwayland-satellite) only see
    // the advertised target names as MIME types, while X11 clients expect
    // UTF8_STRING, so advertise text under both conventions
    if (!strcmp(mimeType, "UTF8_STRING") || !strcmp(mimeType, "text/plain") ||
        !strcmp(mimeType, "text/plain;charset=utf-8")) {
      const Atom formats[] = {
        view->world->impl->atoms.UTF8_STRING,
        XInternAtom(display, "text/plain;charset=utf-8", 0),
        XInternAtom(display, "text/plain", 0),
      };

      st = setClipboardFormats(
        view, board, sizeof(formats) / sizeof(formats[0]), formats);
    } else {
      const Atom format = {XInternAtom(display, mimeType, 0)};

      st = setClipboardFormats(view, board, 1, &format);
    }

    XSetSelectionOwner(display, board->selection, impl->win, CurrentTime);

    board->source = impl->win;
  }

  return st;
}

Status
windowing::SetCursor(View* const view, const CursorType cursor)
{
  ViewInternals* const impl  = view->impl;
  const unsigned       index = (unsigned)cursor;
  const unsigned       count = sizeof(cursorNames) / sizeof(cursorNames[0]);
  if (index >= count) {
    return Status::BadParameter;
  }

  const char* const name = cursorNames[index];
  if (!impl->win || impl->cursorName == name) {
    return Status::Success;
  }

  impl->cursorName = cursorNames[index];

  return defineCursorName(view, impl->cursorName);
}

// Semi-public platform API used by backends

Status
puglX11Configure(View* view)
{
  ViewInternals* const impl    = view->impl;
  Display* const       display = view->world->impl->display;
  XVisualInfo          pat     = PUGL_INIT_STRUCT;
  int                  n       = 0;

  pat.screen = impl->screen;
  if (!(impl->vi = XGetVisualInfo(display, VisualScreenMask, &pat, &n))) {
    return Status::BadConfiguration;
  }

  view->hints[ToInt(ViewHint::RedBits)]   = impl->vi->bits_per_rgb;
  view->hints[ToInt(ViewHint::GreenBits)] = impl->vi->bits_per_rgb;
  view->hints[ToInt(ViewHint::BlueBits)]  = impl->vi->bits_per_rgb;
  view->hints[ToInt(ViewHint::AlphaBits)] = 0;

  return Status::Success;
}

// ===== from pugl x11_gl.c =====

// Copyright 2012-2022 David Robillard <d@drobilla.net>
// SPDX-License-Identifier: ISC



#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  GLXFBConfig fb_config;
  GLXContext  ctx;
} PuglX11GlSurface;

static int
puglX11GlHintValue(const int value)
{
  return value == k_hint_dont_care ? (int)GLX_DONT_CARE : value;
}

static int
puglX11GlGetAttrib(Display* const display,
                   GLXFBConfig    fb_config,
                   const int      attrib)
{
  int value = 0;
  glXGetFBConfigAttrib(display, fb_config, attrib, &value);
  return value;
}

static Status
puglX11GlConfigure(View* view)
{
  ViewInternals* const impl    = view->impl;
  const int            screen  = impl->screen;
  Display* const       display = view->world->impl->display;

  PuglX11GlSurface* const surface =
    (PuglX11GlSurface*)calloc(1, sizeof(PuglX11GlSurface));
  impl->surface = surface;

  // clang-format off
  const int attrs[] = {
    GLX_X_RENDERABLE,   True,
    GLX_X_VISUAL_TYPE,  GLX_TRUE_COLOR,
    GLX_DRAWABLE_TYPE,  GLX_WINDOW_BIT,
    GLX_RENDER_TYPE,    GLX_RGBA_BIT,
    GLX_SAMPLE_BUFFERS, puglX11GlHintValue(view->hints[ToInt(ViewHint::SampleBuffers)]),
    GLX_SAMPLES,        puglX11GlHintValue(view->hints[ToInt(ViewHint::Samples)]),
    GLX_RED_SIZE,       puglX11GlHintValue(view->hints[ToInt(ViewHint::RedBits)]),
    GLX_GREEN_SIZE,     puglX11GlHintValue(view->hints[ToInt(ViewHint::GreenBits)]),
    GLX_BLUE_SIZE,      puglX11GlHintValue(view->hints[ToInt(ViewHint::BlueBits)]),
    GLX_ALPHA_SIZE,     puglX11GlHintValue(view->hints[ToInt(ViewHint::AlphaBits)]),
    GLX_DEPTH_SIZE,     puglX11GlHintValue(view->hints[ToInt(ViewHint::DepthBits)]),
    GLX_STENCIL_SIZE,   puglX11GlHintValue(view->hints[ToInt(ViewHint::StencilBits)]),
    GLX_DOUBLEBUFFER,   puglX11GlHintValue(view->hints[ToInt(ViewHint::DoubleBuffer)]),
    k_x11_none
  };
  // clang-format on

  int          n_fbc = 0;
  GLXFBConfig* fbc   = glXChooseFBConfig(display, screen, attrs, &n_fbc);
  if (n_fbc <= 0) {
    return Status::CreateContextFailed;
  }

  surface->fb_config = fbc[0];
  impl->vi           = glXGetVisualFromFBConfig(display, fbc[0]);

  view->hints[ToInt(ViewHint::RedBits)] =
    puglX11GlGetAttrib(display, fbc[0], GLX_RED_SIZE);
  view->hints[ToInt(ViewHint::GreenBits)] =
    puglX11GlGetAttrib(display, fbc[0], GLX_GREEN_SIZE);
  view->hints[ToInt(ViewHint::BlueBits)] =
    puglX11GlGetAttrib(display, fbc[0], GLX_BLUE_SIZE);
  view->hints[ToInt(ViewHint::AlphaBits)] =
    puglX11GlGetAttrib(display, fbc[0], GLX_ALPHA_SIZE);
  view->hints[ToInt(ViewHint::DepthBits)] =
    puglX11GlGetAttrib(display, fbc[0], GLX_DEPTH_SIZE);
  view->hints[ToInt(ViewHint::StencilBits)] =
    puglX11GlGetAttrib(display, fbc[0], GLX_STENCIL_SIZE);
  view->hints[ToInt(ViewHint::SampleBuffers)] =
    puglX11GlGetAttrib(display, fbc[0], GLX_SAMPLE_BUFFERS);
  view->hints[ToInt(ViewHint::Samples)] = puglX11GlGetAttrib(display, fbc[0], GLX_SAMPLES);
  view->hints[ToInt(ViewHint::DoubleBuffer)] =
    puglX11GlGetAttrib(display, fbc[0], GLX_DOUBLEBUFFER);

  XFree(fbc);

  return Status::Success;
}

[[nodiscard]] static Status
puglX11GlEnter(View* view, const ExposeEvent*)
{
  PuglX11GlSurface* surface = (PuglX11GlSurface*)view->impl->surface;
  Display* const    display = view->world->impl->display;
  if (!surface || !surface->ctx) {
    return Status::Failure;
  }

  return glXMakeCurrent(display, view->impl->win, surface->ctx) ? Status::Success
                                                                : Status::Failure;
}

[[nodiscard]] static Status
puglX11GlLeave(View* view, const ExposeEvent* expose)
{
  Display* const display = view->world->impl->display;

  if (expose && view->hints[ToInt(ViewHint::DoubleBuffer)]) {
    glXSwapBuffers(display, view->impl->win);
  }

  return glXMakeCurrent(display, k_x11_none, NULL) ? Status::Success : Status::Failure;
}

static Status
puglX11GlCreate(View* view)
{
  ViewInternals* const    impl      = view->impl;
  PuglX11GlSurface* const surface   = (PuglX11GlSurface*)impl->surface;
  Display* const          display   = view->world->impl->display;
  GLXFBConfig             fb_config = surface->fb_config;
  Status              st        = Status::Success;

  const int ctx_attrs[] = {
    GLX_CONTEXT_MAJOR_VERSION_ARB,
    view->hints[ToInt(ViewHint::ContextVersionMajor)],

    GLX_CONTEXT_MINOR_VERSION_ARB,
    view->hints[ToInt(ViewHint::ContextVersionMinor)],

    GLX_CONTEXT_FLAGS_ARB,
    (view->hints[ToInt(ViewHint::ContextDebug)] ? GLX_CONTEXT_DEBUG_BIT_ARB : 0),

    GLX_CONTEXT_PROFILE_MASK_ARB,
    (view->hints[ToInt(ViewHint::ContextApi)] == k_hint_opengl_es_api
       ? GLX_CONTEXT_ES2_PROFILE_BIT_EXT
       : (view->hints[ToInt(ViewHint::ContextProfile)] == k_hint_opengl_compatibility_profile
            ? GLX_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB
            : GLX_CONTEXT_CORE_PROFILE_BIT_ARB)),
    0};

  const char* const extensions =
    glXQueryExtensionsString(display, view->impl->screen);

  // Try to create a modern context
  if (!!strstr(extensions, "GLX_ARB_create_context")) {
    PFNGLXCREATECONTEXTATTRIBSARBPROC create_context =
      (PFNGLXCREATECONTEXTATTRIBSARBPROC)glXGetProcAddress(
        (const uint8_t*)"glXCreateContextAttribsARB");

    surface->ctx = create_context(display, fb_config, 0, True, ctx_attrs);
  }

  // If that failed, fall back to the legacy API
  if (!surface->ctx) {
    surface->ctx =
      glXCreateNewContext(display, fb_config, GLX_RGBA_TYPE, 0, True);
  }

  if (!surface->ctx) {
    return Status::CreateContextFailed;
  }

  // Set up the swap interval
  if (!!strstr(extensions, "GLX_EXT_swap_control")) {
    PFNGLXSWAPINTERVALEXTPROC glXSwapIntervalEXT =
      (PFNGLXSWAPINTERVALEXTPROC)glXGetProcAddress(
        (const uint8_t*)"glXSwapIntervalEXT");

    // Note that some drivers (NVidia) require the context to be entered here
    if ((st = puglX11GlEnter(view, NULL)) != Status::Success) {
      return st;
    }

    // Set the swap interval if the user requested a specific value
    if (view->hints[ToInt(ViewHint::SwapInterval)] != k_hint_dont_care) {
      glXSwapIntervalEXT(display, impl->win, view->hints[ToInt(ViewHint::SwapInterval)]);
    }

    // Get the actual current swap interval
    glXQueryDrawable(display,
                     impl->win,
                     GLX_SWAP_INTERVAL_EXT,
                     (unsigned int*)&view->hints[ToInt(ViewHint::SwapInterval)]);

    if ((st = puglX11GlLeave(view, NULL)) != Status::Success) {
      return st;
    }
  }

  return !glXGetConfig(display,
                       impl->vi,
                       GLX_DOUBLEBUFFER,
                       &view->hints[ToInt(ViewHint::DoubleBuffer)])
           ? Status::Success
           : Status::UnknownError;
}

static void
puglX11GlDestroy(View* view)
{
  PuglX11GlSurface* surface = (PuglX11GlSurface*)view->impl->surface;
  if (surface) {
    glXDestroyContext(view->world->impl->display, surface->ctx);
    free(surface);
    view->impl->surface = NULL;
  }
}

const Backend*
windowing::GlBackend()
{
  static const Backend backend = {puglX11GlConfigure,
                                      puglX11GlCreate,
                                      puglX11GlDestroy,
                                      puglX11GlEnter,
                                      puglX11GlLeave};

  return &backend;
}

// ===== from pugl x11_stub.c =====

// Copyright 2012-2021 David Robillard <d@drobilla.net>
// SPDX-License-Identifier: ISC




const Backend*
windowing::StubBackend()
{
  static const Backend backend = {
    puglX11Configure,
    StubCreate,
    StubDestroy,
    StubEnter,
    StubLeave,
  };

  return &backend;
}
