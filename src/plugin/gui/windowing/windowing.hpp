// Copyright 2011-2026 David Robillard <d@drobilla.net>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).
//
// Floe's needs were frequently diverging from upstream, and so the decision was made to pull the library into
// our codebase and fully adapt it for Floe. We no longer need to consider the general use-case of a broader
// library.
// - Sam

#pragma once

#include "base/foundation/foundation.hpp"

// Cross-platform windows, input events and graphics-context setup. All sizes and positions are in physical
// pixels. There is no static data: everything hangs off a View, so independent copies of this code can exist
// in one process (as happens with plugins).
//
// Event handlers run inside OS callbacks, which a panic must not unwind through: the implementation uses
// ASSERT_HOT rather than ASSERT there.

namespace windowing {

// Positions are relative to the top-left of the view's parent, or of the view itself, depending on context.
// They can be negative (multiple screens). For portability keep them between -16000 and 16000.
struct Point {
    s16 x;
    s16 y;
};

// For portability keep each dimension between 1 and 10000.
struct Area {
    u16 width;
    u16 height;
};

enum class StringHint : u8 {
    // A stable identifier for the application such as "MyApp", the same for every instance. On X11 and
    // Windows it's the class name of the windows.
    ClassName,

    // Displayed to the user, in title bars and window switchers for example.
    WindowTitle,

    Count,
};

// =========================================================================================================
// Events
// =========================================================================================================

enum class EventType : u8 {
    Nothing,

    // AnyEvent. Sent when the view is realized, before it's first displayed, with the graphics context
    // entered.
    Realize,

    // AnyEvent. Counterpart to Realize, for freeing what was set up there. The graphics context is entered,
    // unless the window no longer exists (X11 only: a host destroyed the window that we're embedded in).
    Unrealize,

    Configure, // ConfigureEvent.

    // AnyEvent. Sent to the view near the end of a main loop iteration, just before pending exposures are
    // redrawn. Calling ObscureView() here gives an Expose shortly afterwards.
    Update,

    Expose, // ExposeEvent.
    Close, // AnyEvent. The view is to be closed, for example by the user clicking the close button.
    FocusIn, // FocusEvent.
    FocusOut, // FocusEvent.
    KeyPress, // KeyEvent.
    KeyRelease, // KeyEvent.
    Text, // TextEvent.
    PointerIn, // CrossingEvent.
    PointerOut, // CrossingEvent.
    ButtonPress, // ButtonEvent.
    ButtonRelease, // ButtonEvent.
    Motion, // MotionEvent.
    Scroll, // ScrollEvent.
    Client, // ClientEvent.
    Timer, // TimerEvent.

    // AnyEvent. The window system has entered a recursive loop: the main loop is stalled and no Expose
    // events arrive until LoopLeave. A timer can be started here to keep drawing.
    // - macOS: while the window is being live resized.
    // - Windows: while the window is being live resized or a menu is shown.
    // - X11: never.
    LoopEnter,

    LoopLeave, // AnyEvent.
    DataOffer, // DataOfferEvent.
    Data, // DataEvent.

    // AnyEvent. Counterpart to the DataOffer events of a drag: it's no longer over the view because it left,
    // was cancelled or was dropped. An accepted drop is followed by a Data event.
    DragEnd,
};

char const* EventTypeName(EventType type);

using EventFlags = u32;
constexpr EventFlags k_event_flag_is_send_event = 1u << 0; // event is synthetic
constexpr EventFlags k_event_flag_is_hint = 1u << 1; // event is a hint (not direct user input)

enum class CrossingMode : u8 {
    Normal, // due to pointer motion
    Grab,
    Ungrab,
};

// Common header for all event structs.
struct AnyEvent {
    EventType type;
    EventFlags flags;
};

// Special modes and states supported by the window system.
using ViewStyleFlags = u32;
constexpr ViewStyleFlags k_view_style_mapped = 1u << 0; // mapped to a real window and potentially visible
constexpr ViewStyleFlags k_view_style_modal = 1u << 1; // typically a dialog box of its transient parent
constexpr ViewStyleFlags k_view_style_above = 1u << 2; // should be above most others
constexpr ViewStyleFlags k_view_style_below = 1u << 3; // should be below most others
constexpr ViewStyleFlags k_view_style_hidden = 1u << 4; // minimized, shaded, or otherwise invisible
constexpr ViewStyleFlags k_view_style_tall = 1u << 5; // maximized to fill the screen vertically
constexpr ViewStyleFlags k_view_style_wide = 1u << 6; // maximized to fill the screen horizontally
constexpr ViewStyleFlags k_view_style_fullscreen = 1u << 7; // fills the entire screen with no decorations
constexpr ViewStyleFlags k_view_style_resizing = 1u << 8; // being resized
constexpr ViewStyleFlags k_view_style_demanding = 1u << 9; // ready for input or demanding attention

// Sent whenever the view is resized or moved. The graphics context is not entered.
struct ConfigureEvent {
    EventType type;
    EventFlags flags;
    s16 x; // parent-relative
    s16 y;
    u16 width;
    u16 height;
    ViewStyleFlags style;

    bool operator==(ConfigureEvent const& other) const = default;
};

// The graphics context is active, and the view must draw the entire region. The contents of the region are
// undefined: nothing drawn previously is preserved.
struct ExposeEvent {
    EventType type;
    EventFlags flags;
    s16 x; // view-relative top-left of the region
    s16 y;
    u16 width;
    u16 height;
};

// All keys are identified by a Unicode code point. These constants are for special keys that have no standard
// code point, plus a few control characters for convenience. The special keys use values in the Private Use
// Area of the Basic Multilingual Plane (U+E000 to U+F8FF): the mapping is arbitrary and specific to us, so
// these values must not be interpreted beyond key detection.
using Key = u32;
constexpr Key k_key_none = 0;
constexpr Key k_key_backspace = 0x0008;
constexpr Key k_key_tab = 0x0009;
constexpr Key k_key_enter = 0x000D;
constexpr Key k_key_escape = 0x001B;
constexpr Key k_key_delete = 0x007F;
constexpr Key k_key_space = 0x0020;
constexpr Key k_key_f1 = 0xE000;
constexpr Key k_key_f2 = 0xE001;
constexpr Key k_key_f3 = 0xE002;
constexpr Key k_key_f4 = 0xE003;
constexpr Key k_key_f5 = 0xE004;
constexpr Key k_key_f6 = 0xE005;
constexpr Key k_key_f7 = 0xE006;
constexpr Key k_key_f8 = 0xE007;
constexpr Key k_key_f9 = 0xE008;
constexpr Key k_key_f10 = 0xE009;
constexpr Key k_key_f11 = 0xE010;
constexpr Key k_key_f12 = 0xE011;
constexpr Key k_key_page_up = 0xE031;
constexpr Key k_key_page_down = 0xE032;
constexpr Key k_key_end = 0xE033;
constexpr Key k_key_home = 0xE034;
constexpr Key k_key_left = 0xE035;
constexpr Key k_key_up = 0xE036;
constexpr Key k_key_right = 0xE037;
constexpr Key k_key_down = 0xE038;
constexpr Key k_key_print_screen = 0xE041;
constexpr Key k_key_insert = 0xE042;
constexpr Key k_key_pause = 0xE043;
constexpr Key k_key_menu = 0xE044;
constexpr Key k_key_num_lock = 0xE045;
constexpr Key k_key_scroll_lock = 0xE046;
constexpr Key k_key_caps_lock = 0xE047;
constexpr Key k_key_shift_l = 0xE051;
constexpr Key k_key_shift_r = 0xE052;
constexpr Key k_key_ctrl_l = 0xE053;
constexpr Key k_key_ctrl_r = 0xE054;
constexpr Key k_key_alt_l = 0xE055;
constexpr Key k_key_alt_r = 0xE056; // right Alt / AltGr
constexpr Key k_key_super_l = 0xE057;
constexpr Key k_key_super_r = 0xE058;
constexpr Key k_key_pad_0 = 0xE060;
constexpr Key k_key_pad_1 = 0xE061;
constexpr Key k_key_pad_2 = 0xE062;
constexpr Key k_key_pad_3 = 0xE063;
constexpr Key k_key_pad_4 = 0xE064;
constexpr Key k_key_pad_5 = 0xE065;
constexpr Key k_key_pad_6 = 0xE066;
constexpr Key k_key_pad_7 = 0xE067;
constexpr Key k_key_pad_8 = 0xE068;
constexpr Key k_key_pad_9 = 0xE069;
constexpr Key k_key_pad_enter = 0xE070;
constexpr Key k_key_pad_page_up = 0xE071;
constexpr Key k_key_pad_page_down = 0xE072;
constexpr Key k_key_pad_end = 0xE073;
constexpr Key k_key_pad_home = 0xE074;
constexpr Key k_key_pad_left = 0xE075;
constexpr Key k_key_pad_up = 0xE076;
constexpr Key k_key_pad_right = 0xE077;
constexpr Key k_key_pad_down = 0xE078;
constexpr Key k_key_pad_clear = 0xE09D; // keypad Clear/Begin
constexpr Key k_key_pad_insert = 0xE09E;
constexpr Key k_key_pad_delete = 0xE09F;
constexpr Key k_key_pad_equal = 0xE0A0;
constexpr Key k_key_pad_multiply = 0xE0AA;
constexpr Key k_key_pad_add = 0xE0AB;
constexpr Key k_key_pad_separator = 0xE0AC;
constexpr Key k_key_pad_subtract = 0xE0AD;
constexpr Key k_key_pad_decimal = 0xE0AE;
constexpr Key k_key_pad_divide = 0xE0AF;

// Keyboard modifier flags.
using Mods = u32;
constexpr Mods k_mod_shift = 1u << 0;
constexpr Mods k_mod_ctrl = 1u << 1;
constexpr Mods k_mod_alt = 1u << 2; // Alt/Option
constexpr Mods k_mod_super = 1u << 3; // Super/Command/Windows
constexpr Mods k_mod_num_lock = 1u << 4; // enabled, rather than pressed
constexpr Mods k_mod_scroll_lock = 1u << 5;
constexpr Mods k_mod_caps_lock = 1u << 6;

// Sent whenever the view gains or loses the keyboard focus.
struct FocusEvent {
    EventType type;
    EventFlags flags;
    CrossingMode mode;
};

// A low-level key press or release, for things like key bindings. It must not be interpreted as text input.
struct KeyEvent {
    EventType type;
    EventFlags flags;
    f64 time; // seconds
    f64 x; // view-relative
    f64 y;
    f64 x_root; // root-relative
    f64 y_root;
    Mods state;

    // Raw code of the physical key. Not portable: it differs between platforms and hardware.
    u32 keycode;

    // Unicode code point of the key without any modifiers applied, a k_key_ value, or 0. The 'A' key is 'a'
    // (97) regardless of whether shift or control are held.
    Key key;
};

// Text input, usually as the result of a key press. It's generated by the platform's input system, so there's
// not necessarily a direct correspondence with physical key presses: with some input methods a sequence of
// several key presses generates a single character.
struct TextEvent {
    EventType type;
    EventFlags flags;
    f64 time; // seconds
    f64 x; // view-relative
    f64 y;
    f64 x_root; // root-relative
    f64 y_root;
    Mods state;
    u32 keycode;
    u32 character; // Unicode code point
    Array<char, 8> string; // null-terminated UTF-8
};

// The discrete directions are for devices with constrained axes like mouse wheels. Smooth is for those with
// arbitrary scroll direction freedom, like some touchpads.
enum class ScrollDirection : u8 {
    Up,
    Down,
    Left,
    Right,
    Smooth,
};

// The pointer has entered or left the view.
struct CrossingEvent {
    EventType type;
    EventFlags flags;
    f64 time; // seconds
    f64 x; // view-relative
    f64 y;
    f64 x_root; // root-relative
    f64 y_root;
    Mods state;
    CrossingMode mode;
};

struct ButtonEvent {
    EventType type;
    EventFlags flags;
    f64 time; // seconds
    f64 x; // view-relative
    f64 y;
    f64 x_root; // root-relative
    f64 y_root;
    Mods state;

    // Starts from 0, in the order: primary (left), secondary (right), middle. Higher numbers are in the
    // order that the system has them; 3 and 4 are typically "back" and "forward". These can differ from the
    // numbers that the platform uses.
    u32 button;
};

struct MotionEvent {
    EventType type;
    EventFlags flags;
    f64 time; // seconds
    f64 x; // view-relative
    f64 y;
    f64 x_root; // root-relative
    f64 y_root;
    Mods state;
};

// The distance is in "lines", an arbitrary unit that corresponds to a single tick of a detented mouse wheel:
// dy = 1.0 scrolls 1 line up. Some systems and devices give finer resolution, or higher values for fast
// scrolls.
struct ScrollEvent {
    EventType type;
    EventFlags flags;
    f64 time; // seconds
    f64 x; // view-relative
    f64 y;
    f64 x_root; // root-relative
    f64 y_root;
    Mods state;
    ScrollDirection direction;
    f64 dx; // lines
    f64 dy;
};

// A custom message to a view, delivered via the window system and processed in the event loop as usual. Among
// other things this makes it possible to wake up the event loop.
struct ClientEvent {
    EventType type;
    EventFlags flags;
    uintptr data1;
    uintptr data2;
};

// Sent at the interval given to StartTimer().
struct TimerEvent {
    EventType type;
    EventFlags flags;
    uintptr id; // the id given to StartTimer()
};

enum class Clipboard : u8 {
    General, // copy and paste, which is always text
    Drag, // drag and drop, which is always files
};

// A clipboard has data of its kind present. While handling this event, it can be accepted with AcceptOffer().
//
// For a drag, this is sent repeatedly as it moves over the view, and each offer is a new decision: it's
// refused unless it's accepted. GetDraggedFiles() says which files they are. A DragEnd event follows the last
// one.
struct DataOfferEvent {
    EventType type;
    EventFlags flags;
    f64 time; // seconds
    f64 x; // view-relative position of a drag
    f64 y;
    Clipboard clipboard;
};

// Sent after accepting a data offer, when the data is ready. It only lasts as long as this event is being
// handled: get it with GetPastedText() or GetDraggedFiles().
struct DataEvent {
    EventType type;
    EventFlags flags;
    f64 time; // seconds
    f64 x; // view-relative position of a drop
    f64 y;
    Clipboard clipboard;
};

// The type says which member is valid.
//
// The graphics context is active for Realize, Unrealize and Expose events, but only enabled for drawing for
// Expose.
union Event {
    AnyEvent any;
    EventType type;
    ButtonEvent button; // ButtonPress, ButtonRelease
    ConfigureEvent configure;
    ExposeEvent expose;
    KeyEvent key; // KeyPress, KeyRelease
    TextEvent text;
    CrossingEvent crossing; // PointerIn, PointerOut
    MotionEvent motion;
    ScrollEvent scroll;
    FocusEvent focus; // FocusIn, FocusOut
    ClientEvent client;
    TimerEvent timer;
    DataOfferEvent offer;
    DataEvent data;
};

// =========================================================================================================
// Status
// =========================================================================================================

enum class Status : u8 {
    Success,
    Failure, // non-fatal
    UnknownError, // unknown system error
    BadConfiguration, // invalid view configuration
    BadParameter,
    BackendFailed, // no usable way to display graphics
    RegistrationFailed, // class registration failed
    RealizeFailed, // system view realization failed
    SetFormatFailed, // failed to set pixel format
    CreateContextFailed, // failed to create drawing context
    Unsupported, // unsupported operation
};

// =========================================================================================================
// Application
// =========================================================================================================

// Process-wide setup for a program that we own, to be called once before creating any views. Plugins must not
// call this: it's up to the host.
void InitApplication();

// =========================================================================================================
// View
// =========================================================================================================

// A drawable region that receives events. It can be thought of as a window, but it doesn't necessarily
// correspond to a top-level window: it can be embedded in some other window.
struct View;

// What a view's event handler can draw with. Renderers other than OpenGL need nothing from the view except
// its native window: they make their own device and present to it themselves.
enum class GraphicsContext : u8 {
    None,

    // Not available on Windows. An OpenGL 3.3 context is current during the Realize, Unrealize and Expose
    // events, and its buffers are swapped after each Expose. This is here rather than in the renderer because
    // the context dictates how the native window is made.
    OpenGl,
};

// - X11: a Window.
// - macOS: a pointer to an NSView.
// - Windows: a HWND.
using NativeView = uintptr;

// Position hints are suggestions to the system, not hard constraints: any view position should be handled
// gracefully. An unset position has -32768 for both x and y. The origin is usually the top left of the
// display.
enum class PositionHint : u8 {
    // The position during window creation, if no other position is specified. If it's not set, the window is
    // created at a best-effort position (by centering for example) that is platform-specific and subject to
    // change, and for embedded views may no longer make sense if the parent's size is adjusted.
    Default,

    Count,
};

// Size hints are suggestions to the system, not hard constraints: any view size should be handled gracefully.
enum class SizeHint : u8 {
    // The size during window creation, if no other size is specified. Required before Realize().
    Default,

    // The current size of the view, which may be different from the default if the view is resizable.
    // Typically, it overrides the default size.
    Current,

    Min,
    Max,

    // The view's size should be constrained to this aspect ratio.
    FixedAspect,

    Count,
};

using EventFunc = Status (*)(View& view, Event const& event);

// A new view doesn't correspond to a real system view or window. It must first be configured, then the system
// view can be created with Realize(). Returns null on failure, which only happens on X11: when there's no
// display to connect to. Free with FreeView().
View* NewView();
void FreeView(View& view);

// A single iteration of the main loop: processes the view's events from the window system.
//
// - timeout == 0: doesn't block. Plugins should always use this, to avoid blocking the host.
// - timeout > 0: events are processed for that many seconds, starting from when this was called.
// - timeout < 0: blocks indefinitely until an event occurs.
//
// macOS and Windows: if the view isn't embedded, this processes the events of the whole application (on
// Windows, of the calling thread).
Status Update(View& view, f64 timeout);

// X11 only: for waiting for events along with other file descriptors. Each view has its own connection to the
// X server. Events may have already been read from the socket, so check HasPendingEvents() before waiting.
int GetEventFd(View const& view);
bool HasPendingEvents(View& view);

// The handle is opaque user data: it's not interpreted in any way.
void SetHandle(View& view, void* handle);
void* GetHandle(View const& view);

// The default is None. Must be called before Realize(). Returns Unsupported if the platform doesn't have it.
Status SetGraphicsContext(View& view, GraphicsContext context);

void SetEventFunc(View& view, EventFunc event_func);

// Whether the user can resize the window, which is off by default. Only has an effect when called before
// Realize().
void SetResizable(View& view, bool resizable);

// The class name only has an effect when called before Realize(). The value is copied. Returns BadParameter
// if it's longer than k_max_view_string_size or isn't valid UTF-8.
constexpr usize k_max_view_string_size = 128;
Status SetViewString(View& view, StringHint key, String value);

// Should be called before Realize() so that the initial window can be configured correctly. Some hints can
// also be set after the window is realized. Always succeeds if the view is not yet realized.
Status SetPositionHint(View& view, PositionHint hint, int x, int y);
Status SetSizeHint(View& view, SizeHint hint, u32 width, u32 height);

// Embeds the view in an existing window. Must be called before Realize(): reparenting is not supported.
void SetParent(View& view, NativeView parent);

// Returns the parent window that this view is embedded in, or 0.
NativeView GetParent(View const& view);

// Creates the corresponding (initially invisible) system view or window, after which GetNativeView() can be
// used. The view should be fully configured before this is called.
// There's always a Configure event before the first Expose event.
Status Realize(View& view);

// The inverse of Realize(). The view can be realized again later.
Status Unrealize(View& view);

enum class ShowCommand : u8 {
    // Realize and show the window without intentionally raising it. Depending on the platform or system
    // configuration, the window may be raised above some others regardless.
    Passive,

    // Raise the window to the top of the application's stack. This is the normal way to show a window.
    Raise,
};

// Realizes the view first if that's not yet been done.
Status Show(View& view, ShowCommand command);
Status Hide(View& view);
bool GetVisible(View const& view);

// Returns 0 if the view is not realized.
NativeView GetNativeView(View const& view);

// Requests a redisplay of the entire view: an Expose event will be dispatched later. If called from within
// the event handler, the expose should arrive at the end of the current event loop iteration, though this is
// not strictly guaranteed on all platforms. If called elsewhere, it arrives in the next iteration.
Status ObscureView(View& view);

// A portable subset of the mouse cursors that exist on X11, macOS and Windows.
enum class CursorType : u8 {
    Arrow,
    Caret, // I-beam for text entry
    Crosshair,
    Hand, // hand with a pointing finger
    No, // operation not allowed
    LeftRight, // horizontal resize
    UpDown, // vertical resize
    UpLeftDownRight, // diagonal arrow for down/right resize
    UpRightDownLeft, // diagonal arrow for down/left resize
    AllScroll, // omnidirectional "arrow" for scrolling
    Count,
};

// Returns true if the event is wanted. The event is either a Text, KeyPress or KeyRelease.
using KeyboardEventFilter = bool (*)(View& view, Event const& event);

// Tries to ensure that the view receives keyboard events even when they might normally be intercepted or
// consumed by the system or other handlers, such as a plugin host. Use the filter to take only the events
// that are needed, leaving the rest for other handlers on the system.
//
// Fails if the view is not mapped, so it shouldn't be called immediately after Show() for example.
Status SetWantsAllKeyboardEvents(View& view, bool wants_events, KeyboardEventFilter filter_function);

// Requests text from the general copy/paste clipboard. A DataOffer event is sent if there is any. Depending
// on the platform, that can be before this returns.
Status Paste(View& view);

// Sets whether files can be dragged from other programs and dropped on the view, which is off by default. The
// view must be realized. When it's on, DataOffer events are sent for Clipboard::Drag.
//
// While it's off, drags over the view are left for whatever is behind it, such as a plugin host.
//
// X11: a drag goes to the outermost window that supports drag and drop, so an embedded view gets nothing if
// the host's own window supports it.
//
// Windows: if the thread can't use OLE because of how the host set it up, there are no DataOffer events for
// drags, and a Data event is sent for every drop.
Status SetAcceptsFileDrops(View& view, bool accepts_file_drops);

// Must be called while handling a DataOffer event. When the data is available, a Data event is sent: for a
// drag, that's if and when it's dropped. Dropped files are always copied, rather than moved from their
// source.
Status AcceptOffer(View& view, DataOfferEvent const& offer);

// Sets the contents of the general clipboard.
Status SetClipboardText(View& view, String text);

// Must be called while handling a Data event for Clipboard::General. Returns an empty string if it fails.
MutableString GetPastedText(View& view, Allocator& allocator);

// Must be called while handling a DataOffer or Data event for Clipboard::Drag. Returns the paths of the files
// and folders. It's null if they aren't known yet, which is only possible for a DataOffer: on X11 there's
// another offer when they arrive.
Optional<Span<String>> GetDraggedFiles(View& view, Arena& arena);

// Changes the system cursor that is displayed when the pointer is inside the view. Returns BadParameter if
// the cursor is invalid, Unsupported if setting the cursor is not supported on this system, or another error
// if the cursor is known but loading it fails.
Status SetCursor(View& view, CursorType cursor);

// Starts a repeating timer that sends a TimerEvent to the view every timeout seconds. If the timer already
// exists, it is replaced. The frequency of timer events may be limited by how often Update() is called.
//
// id is application-specific and should be a low number. There's a platform-specific limit to the number of
// timers, and overhead associated with each.
//
// timeout is not guaranteed to have a resolution better than 10ms (the maximum timer resolution on Windows)
// and may be rounded up if it is too short. On X11 and macOS, about 1ms can usually be relied on.
//
// Returns Failure if timers are not supported by the system, UnknownError if setting the timer failed.
Status StartTimer(View& view, uintptr id, f64 timeout);

// Like StartTimer(), but the events come once for each refresh of the display that the view is on, and none
// while the view can't be seen. Stop it with StopTimer().
//
// Returns Unsupported if this system can't do this.
Status StartDisplayTimer(View& view, uintptr id);

// Returns Failure if timers are not supported by the system, UnknownError if stopping the timer failed.
Status StopTimer(View& view, uintptr id);

// =========================================================================================================
// Displays
// =========================================================================================================

// These are for the display that a view is on. If the view isn't realized, or is null, it's a best guess at
// the display that it will be on: that of parent_hint if it's not 0, or else of the parent from SetParent().

// Physical pixels per logical pixel. How large UI elements (especially text) should be compared to
// "normal": 2.0 means the UI should be drawn twice as large. "Normal" is loosely a good size on a display of
// around 96 DPI.
//
// It can change while the view is realized, except on X11.
f64 GetScaleFactor(View const* view, NativeView parent_hint = 0);

// In points on macOS, and pixels elsewhere. Returns nullopt if it's not known. X11: null views aren't
// supported, and it's the virtual screen, which spans all of the monitors.
Optional<Area> GetScreenSize(View const* view, NativeView parent_hint = 0);

// In the same units as GetScreenSize(). X11: always 96.
f32 GetPixelsPerInch(View const* view, NativeView parent_hint = 0);

// The system's setting for the longest time between the 2 clicks of a double-click.
f64 GetDoubleClickTimeMs();

// =========================================================================================================
// Sending events
// =========================================================================================================

// Sends an event to a view via the window system, to be delivered via the event loop like other events.
//
// - Client events: X11 and Windows.
// - Close events: all platforms.
// - Expose events: X11. It's similar to calling ObscureView() but always sends a message to the X server,
// even
//   when called in an event handler.
//
// Returns Unsupported if sending events of this type is not supported, UnknownError if sending failed.
Status SendEvent(View& view, Event const& event);

} // namespace windowing
