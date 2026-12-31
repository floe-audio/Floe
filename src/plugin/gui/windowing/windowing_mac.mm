// Copyright 2011-2026 David Robillard <d@drobilla.net>
// Copyright 2017 Hanspeter Portner <dev@open-music-kontrollers.ch>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).

// This file manages Objective-C object lifetimes by hand: it must be compiled without ARC.

// These names collide with ours.
#define Rect  MacRect
#define Delay MacDelay
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#import <Cocoa/Cocoa.h>
#include <mach/mach_time.h>
#pragma clang diagnostic pop
#undef Rect
#undef Delay

#include <stdlib.h>

#include "base/foundation/foundation.hpp"

#include "windowing_internal.hpp"

using namespace windowing;

// Objective-C classes are global to the process, and several versions of us can be loaded into one host.
#define WINDOW_CLASS          MAKE_UNIQUE_OBJC_NAME(WindowingWindow)
#define WINDOW_DELEGATE_CLASS MAKE_UNIQUE_OBJC_NAME(WindowingWindowDelegate)
#define WRAPPER_VIEW_CLASS    MAKE_UNIQUE_OBJC_NAME(WindowingWrapperView)
#define OPENGL_VIEW_CLASS     MAKE_UNIQUE_OBJC_NAME(WindowingOpenGlView)
#define STUB_VIEW_CLASS       MAKE_UNIQUE_OBJC_NAME(WindowingStubView)

@interface WRAPPER_VIEW_CLASS : NSView <NSTextInputClient>

- (void)dispatchExpose:(NSRect)rect;
- (void)setReshaped;
- (NSPoint)eventLocation:(NSEvent*)event;

@end

@interface WINDOW_CLASS : NSWindow

- (Status)dispatchCurrentConfiguration;

@end

struct windowing::ViewInternals {
    WRAPPER_VIEW_CLASS* wrapper_view;
    NSView* draw_view;
    NSCursor* cursor;
    WINDOW_CLASS* window;
    Mods mods;
    bool mouse_tracked;
    id key_event_monitor;
    KeyboardEventFilter keyboard_event_filter;
    bool drag_accepted;
    Span<u8 const> dropped_uri_list; // only set while handling a drop
};

struct Datatype {
    char const* uti;
    char const* mime_type;
};

constexpr Datatype k_datatypes[] = {
    {"com.apple.pasteboard.promised-file-url", "text/uri-list"},
    {"org.7-zip.7-zip-archive", "application/x-7z-compressed"},
    {"org.gnu.gnu-zip-tar-archive", "application/tar+gzip"},
    {"public.7z-archive", "application/x-7z-compressed"},
    {"public.cpio-archive", "application/x-cpio"},
    {"public.deb-archive", "application/vnd.debian.binary-package"},
    {"public.file-url", "text/uri-list"},
    {"public.html", "text/html"},
    {"public.png", "image/png"},
    {"public.rar-archive", "application/x-rar-compressed"},
    {"public.rpm-archive", "application/x-rpm"},
    {"public.rtf", "text/rtf"},
    {"public.url", "text/uri-list"},
    {"public.utf8-plain-text", "text/plain"},
    {"public.utf8-tab-separated-values-text", "text/tab-separated-values"},
    {"public.xz-archive", "application/x-xz"},
};

static NSString* MimeTypeForUti(NSString* uti) {
    auto const uti_string = [uti UTF8String];

    // Our map comes first, to override types that the system won't convert sensibly.
    for (auto const& datatype : k_datatypes)
        if (NullTermStringsEqual(uti_string, datatype.uti))
            return [NSString stringWithUTF8String:datatype.mime_type];

    return (NSString*)CFBridgingRelease(
        UTTypeCopyPreferredTagWithClass((__bridge CFStringRef)uti, kUTTagClassMIMEType));
}

static NSString* UtiForMimeType(NSString* mime_type) {
    auto const mime_type_string = [mime_type UTF8String];

    // Our map comes first, to override types that the system won't convert sensibly.
    for (auto const& datatype : k_datatypes)
        if (NullTermStringsEqual(mime_type_string, datatype.mime_type))
            return [NSString stringWithUTF8String:datatype.uti];

    auto const uti =
        UTTypeCreatePreferredIdentifierForTag(kUTTagClassMIMEType, (__bridge CFStringRef)mime_type, nullptr);

    // A dynamic UTI (for a MIME type that the system doesn't know) is fine too: MimeTypeForUti() converts it
    // back.
    return uti ? (NSString*)CFBridgingRelease(uti) : nullptr;
}

// Casting a float that's out of the integer's range, or NaN, is undefined behaviour.
static s16 ClampToS16(f64 value) {
    constexpr f64 k_min = SmallestRepresentableValue<s16>();
    constexpr f64 k_max = LargestRepresentableValue<s16>();
    return !(value > k_min) ? (s16)k_min : !(value < k_max) ? (s16)k_max : (s16)value;
}

static u16 ClampToU16(f64 value) {
    constexpr f64 k_max = LargestRepresentableValue<u16>();
    return !(value > 0) ? (u16)0 : !(value < k_max) ? (u16)k_max : (u16)value;
}

// Global coordinates have their origin at the bottom-left of the primary screen, which is always the first
// one. The main screen is something else: the one with the key window.
static f64 PrimaryScreenHeight() { return [[[NSScreen screens] firstObject] frame].size.height; }

static NSRect RectToScreen(NSRect rect) {
    rect.origin.y = PrimaryScreenHeight() - rect.origin.y - rect.size.height;
    return rect;
}

// The maths is the same as RectToScreen() because it's just an inversion of the Y axis based on the screen
// height. It's a separate function so that the direction of each conversion is clear.
static NSRect RectFromScreen(NSRect rect) { return RectToScreen(rect); }

static NSScreen* ViewScreen(View const& view) {
    return view.impl->window                  ? [view.impl->window screen]
           : [view.impl->wrapper_view window] ? [[view.impl->wrapper_view window] screen]
                                              : [NSScreen mainScreen];
}

static NSRect NsRectToPoints(View const& view, NSRect rect) {
    f64 const scale_factor = [ViewScreen(view) backingScaleFactor];

    return NSMakeRect(rect.origin.x / scale_factor,
                      rect.origin.y / scale_factor,
                      rect.size.width / scale_factor,
                      rect.size.height / scale_factor);
}

static NSRect NsRectFromPoints(View const& view, NSRect rect) {
    f64 const scale_factor = [ViewScreen(view) backingScaleFactor];

    return NSMakeRect(rect.origin.x * scale_factor,
                      rect.origin.y * scale_factor,
                      rect.size.width * scale_factor,
                      rect.size.height * scale_factor);
}

static NSPoint NsPointFromPoints(View const& view, NSPoint point) {
    f64 const scale_factor = [ViewScreen(view) backingScaleFactor];

    return NSMakePoint(point.x * scale_factor, point.y * scale_factor);
}

static NSSize SizePoints(View const& view, u16 width, u16 height) {
    f64 const scale_factor = [ViewScreen(view) backingScaleFactor];

    return NSMakeSize(width / scale_factor, height / scale_factor);
}

static ViewStyleFlags CurrentViewStyleFlags(View const& view) {
    auto const is_resizing = view.resizing;

    if (!view.impl->window) return is_resizing ? k_view_style_resizing : 0u;

    auto const style_mask = [view.impl->window styleMask];

    bool const is_fullscreen = (style_mask & NSWindowStyleMaskFullScreen) != 0;
    bool const is_miniaturized = [view.impl->window isMiniaturized];
    bool const is_zoomed = [view.impl->window isZoomed];
    bool const is_visible = [view.impl->window isVisible];

    return (is_visible ? k_view_style_mapped : 0u) | (is_fullscreen ? k_view_style_fullscreen : 0u) |
           (is_miniaturized ? k_view_style_hidden : 0u) |
           (is_zoomed ? (k_view_style_tall | k_view_style_wide) : 0u) |
           (is_resizing ? k_view_style_resizing : 0u);
}

static Status DispatchCurrentChildViewConfiguration(View& view) {
    auto const frame_pt = [view.impl->wrapper_view frame];
    auto const frame_px = NsRectFromPoints(view, frame_pt);

    if (view.stage < ViewStage::Realized) return Status::Success;

    Event const configure_event {
        .configure =
            {
                .type = EventType::Configure,
                .flags = 0,
                .x = ClampToS16(frame_px.origin.x),
                .y = ClampToS16(frame_px.origin.y),
                .width = ClampToU16(frame_px.size.width),
                .height = ClampToU16(frame_px.size.height),
                .style = CurrentViewStyleFlags(view),
            },
    };

    return DispatchEvent(view, configure_event);
}

static Mods GetModifiers(NSEvent* event) {
    auto const modifier_flags = [event modifierFlags];

    return ((modifier_flags & NSShiftKeyMask) ? k_mod_shift : 0u) |
           ((modifier_flags & NSControlKeyMask) ? k_mod_ctrl : 0u) |
           ((modifier_flags & NSAlternateKeyMask) ? k_mod_alt : 0u) |
           ((modifier_flags & NSCommandKeyMask) ? k_mod_super : 0u) |
           ((modifier_flags & (1u << 16u)) ? k_mod_caps_lock : 0u);
}

static Key KeySymToSpecial(NSEvent* event) {
    auto const chars = [event charactersIgnoringModifiers];
    if ([chars length] == 1) {
        auto const sym = [chars characterAtIndex:0];
        // k_key_f11 and k_key_f12 don't follow on from k_key_f10.
        if (sym >= NSF1FunctionKey && sym <= NSF10FunctionKey) return k_key_f1 + (u32)(sym - NSF1FunctionKey);

        switch (sym) {
            case NSF11FunctionKey: return k_key_f11;
            case NSF12FunctionKey: return k_key_f12;
            case NSDeleteCharacter: return k_key_backspace;
            case NSDeleteFunctionKey: return k_key_delete;
            case NSLeftArrowFunctionKey: return k_key_left;
            case NSUpArrowFunctionKey: return k_key_up;
            case NSRightArrowFunctionKey: return k_key_right;
            case NSDownArrowFunctionKey: return k_key_down;
            case NSPageUpFunctionKey: return k_key_page_up;
            case NSPageDownFunctionKey: return k_key_page_down;
            case NSHomeFunctionKey: return k_key_home;
            case NSEndFunctionKey: return k_key_end;
            case NSInsertFunctionKey: return k_key_insert;
            case NSHelpFunctionKey: return k_key_insert; // what the insert key of a PC keyboard sends
            case NSMenuFunctionKey: return k_key_menu;
            case NSScrollLockFunctionKey: return k_key_scroll_lock;
            case NSClearLineFunctionKey: return k_key_num_lock;
            case NSPrintScreenFunctionKey: return k_key_print_screen;
            case NSPauseFunctionKey: return k_key_pause;
        }
        // Shift, ctrl, alt and super are handled in -flagsChanged:.
    }

    switch ([event keyCode]) {
        case 0x41: return k_key_pad_decimal;
        case 0x43: return k_key_pad_multiply;
        case 0x45: return k_key_pad_add;
        case 0x4B: return k_key_pad_divide;
        case 0x4C: return k_key_pad_enter;
        case 0x4E: return k_key_pad_subtract;
        case 0x51: return k_key_pad_equal;
        case 0x52: return k_key_pad_0;
        case 0x53: return k_key_pad_1;
        case 0x54: return k_key_pad_2;
        case 0x55: return k_key_pad_3;
        case 0x56: return k_key_pad_4;
        case 0x57: return k_key_pad_5;
        case 0x58: return k_key_pad_6;
        case 0x59: return k_key_pad_7;
        case 0x5B: return k_key_pad_8;
        case 0x5C: return k_key_pad_9;
    }

    return k_key_none;
}

static u32 UnmodifiedKeyCodePoint(NSEvent* event) {
    // Null if the event has no characters.
    auto const chars_utf8 = [[[event charactersIgnoringModifiers] lowercaseString] UTF8String];
    return chars_utf8 ? DecodeUtf8((u8 const*)chars_utf8) : 0u;
}

static bool FlagDiffers(Mods lhs, Mods rhs, Mods mask) { return (lhs & mask) != (rhs & mask); }

// =========================================================================================================
// Window
// =========================================================================================================

@implementation WINDOW_CLASS {
  @public
    View* windowing_view;
}

- (id)initWithContentRect:(NSRect)content_rect
                styleMask:(NSWindowStyleMask)style
                  backing:(NSBackingStoreType)buffering_type
                    defer:(BOOL)flag {
    NSWindow* result = [super initWithContentRect:content_rect
                                        styleMask:style
                                          backing:buffering_type
                                            defer:NO];

    [result setAcceptsMouseMovedEvents:YES];
    return (WINDOW_CLASS*)result;
}

- (Status)dispatchCurrentConfiguration {
    if (windowing_view->stage < ViewStage::Realized) return Status::Success;

    auto const frame_pt = [self frame];
    auto const content_pt = RectFromScreen([self contentRectForFrameRect:frame_pt]);
    auto const content_px = NsRectFromPoints(*windowing_view, content_pt);

    Event const configure_event {
        .configure =
            {
                .type = EventType::Configure,
                .flags = 0,
                .x = ClampToS16(content_px.origin.x),
                .y = ClampToS16(content_px.origin.y),
                .width = ClampToU16(content_px.size.width),
                .height = ClampToU16(content_px.size.height),
                .style = CurrentViewStyleFlags(*windowing_view),
            },
    };

    return DispatchEvent(*windowing_view, configure_event);
}

- (BOOL)canBecomeKeyWindow {
    return YES;
}

- (BOOL)canBecomeMainWindow {
    return YES;
}

- (void)setIsVisible:(BOOL)flag {
    [super setIsVisible:flag];

    if ((u32)flag != (windowing_view->last_configure.style & k_view_style_mapped))
        [self dispatchCurrentConfiguration];
}

- (void)setIsZoomed:(BOOL)flag {
    [super setIsZoomed:flag];

    bool const was_zoomed =
        (windowing_view->last_configure.style & (k_view_style_tall | k_view_style_wide)) != 0;

    if (flag != was_zoomed) [self dispatchCurrentConfiguration];
}

@end

// =========================================================================================================
// Wrapper view
// =========================================================================================================

@implementation WRAPPER_VIEW_CLASS {
  @public
    View* windowing_view;
    NSTrackingArea* tracking_area;
    NSMutableAttributedString* marked_text;
    NSMutableDictionary* user_timers;
    bool reshaped;
}

- (void)dealloc {
    [tracking_area release];
    [marked_text release];
    [user_timers release];
    [super dealloc];
}

- (void)dispatchExpose:(NSRect)rect {
    f64 const scale_factor = [ViewScreen(*windowing_view) backingScaleFactor];

    if (reshaped) {
        if (windowing_view->impl->window)
            [windowing_view->impl->window dispatchCurrentConfiguration];
        else
            DispatchCurrentChildViewConfiguration(*windowing_view);
        reshaped = false;
    }

    if (![[windowing_view->impl->draw_view window] isVisible]) return;

    f64 const view_y =
        (f64)windowing_view->last_configure.height - ((rect.origin.y + rect.size.height) * scale_factor);

    Event const expose_event {
        .expose =
            {
                .type = EventType::Expose,
                .flags = 0,
                .x = ClampToS16(rect.origin.x * scale_factor),
                .y = ClampToS16(view_y),
                .width = ClampToU16(rect.size.width * scale_factor),
                .height = ClampToU16(rect.size.height * scale_factor),
            },
    };

    DispatchEvent(*windowing_view, expose_event);
}

- (NSSize)intrinsicContentSize {
    auto const default_size = windowing_view->size_hints[ToInt(SizeHint::Default)];

    return IsValidArea(default_size) ? SizePoints(*windowing_view, default_size.width, default_size.height)
                                     : NSMakeSize(NSViewNoInstrinsicMetric, NSViewNoInstrinsicMetric);
}

- (BOOL)isFlipped {
    return YES;
}

- (BOOL)acceptsFirstResponder {
    return YES;
}

- (void)setReshaped {
    reshaped = true;
}

- (void)updateTrackingAreas {
    if (tracking_area != nil) {
        [self removeTrackingArea:tracking_area];
        [tracking_area release];
    }

    NSTrackingAreaOptions const options =
        NSTrackingMouseEnteredAndExited | NSTrackingMouseMoved | NSTrackingActiveAlways;
    tracking_area = [[NSTrackingArea alloc] initWithRect:[self bounds]
                                                 options:options
                                                   owner:self
                                                userInfo:nil];
    [self addTrackingArea:tracking_area];
    [super updateTrackingAreas];
}

- (NSPoint)eventLocation:(NSEvent*)event {
    return NsPointFromPoints(*windowing_view, [self convertPoint:[event locationInWindow] fromView:nil]);
}

static void HandleCrossing(WRAPPER_VIEW_CLASS* wrapper_view, NSEvent* event, EventType type) {
    auto const window_location = [wrapper_view eventLocation:event];
    auto const root_location = [NSEvent mouseLocation];

    Event const crossing_event {
        .crossing =
            {
                .type = type,
                .flags = 0,
                .time = [event timestamp],
                .x = window_location.x,
                .y = window_location.y,
                .x_root = root_location.x,
                .y_root = PrimaryScreenHeight() - root_location.y,
                .state = GetModifiers(event),
                .mode = CrossingMode::Normal,
            },
    };

    DispatchEvent(*wrapper_view->windowing_view, crossing_event);
}

- (void)mouseEntered:(NSEvent*)event {
    HandleCrossing(self, event, EventType::PointerIn);
    [windowing_view->impl->cursor set];
    windowing_view->impl->mouse_tracked = true;
}

- (void)mouseExited:(NSEvent*)event {
    [[NSCursor arrowCursor] set];
    HandleCrossing(self, event, EventType::PointerOut);
    windowing_view->impl->mouse_tracked = false;
}

- (void)cursorUpdate:(NSEvent*)event {
    [windowing_view->impl->cursor set];
}

- (void)mouseMoved:(NSEvent*)event {
    auto const window_location = [self eventLocation:event];
    auto const root_location = [NSEvent mouseLocation];

    Event const motion_event {
        .motion =
            {
                .type = EventType::Motion,
                .flags = 0,
                .time = [event timestamp],
                .x = window_location.x,
                .y = window_location.y,
                .x_root = root_location.x,
                .y_root = PrimaryScreenHeight() - root_location.y,
                .state = GetModifiers(event),
            },
    };

    DispatchEvent(*windowing_view, motion_event);
}

- (void)mouseDragged:(NSEvent*)event {
    [self mouseMoved:event];
}

- (void)rightMouseDragged:(NSEvent*)event {
    [self mouseMoved:event];
}

- (void)otherMouseDragged:(NSEvent*)event {
    [self mouseMoved:event];
}

- (void)mouseDown:(NSEvent*)event {
    auto const window_location = [self eventLocation:event];
    auto const root_location = [NSEvent mouseLocation];

    Event const press_event {
        .button =
            {
                .type = EventType::ButtonPress,
                .flags = 0,
                .time = [event timestamp],
                .x = window_location.x,
                .y = window_location.y,
                .x_root = root_location.x,
                .y_root = PrimaryScreenHeight() - root_location.y,
                .state = GetModifiers(event),
                .button = (u32)[event buttonNumber],
            },
    };

    DispatchEvent(*windowing_view, press_event);
}

- (void)mouseUp:(NSEvent*)event {
    auto const window_location = [self eventLocation:event];
    auto const root_location = [NSEvent mouseLocation];

    Event const release_event {
        .button =
            {
                .type = EventType::ButtonRelease,
                .flags = 0,
                .time = [event timestamp],
                .x = window_location.x,
                .y = window_location.y,
                .x_root = root_location.x,
                .y_root = PrimaryScreenHeight() - root_location.y,
                .state = GetModifiers(event),
                .button = (u32)[event buttonNumber],
            },
    };

    DispatchEvent(*windowing_view, release_event);
}

- (void)rightMouseDown:(NSEvent*)event {
    [self mouseDown:event];
}

- (void)rightMouseUp:(NSEvent*)event {
    [self mouseUp:event];
}

- (void)otherMouseDown:(NSEvent*)event {
    [self mouseDown:event];
}

- (void)otherMouseUp:(NSEvent*)event {
    [self mouseUp:event];
}

- (void)scrollWheel:(NSEvent*)event {
    auto const window_location = [self eventLocation:event];
    auto const root_location = [NSEvent mouseLocation];

    f64 dx = -[event scrollingDeltaX];
    f64 dy = [event scrollingDeltaY];
    if ([event hasPreciseScrollingDeltas]) {
        dx /= 20.0;
        dy /= 20.0;
    }

    auto const direction = (dx == 0.0 && dy > 0.0)   ? ScrollDirection::Up
                           : (dx == 0.0 && dy < 0.0) ? ScrollDirection::Down
                           : (dy == 0.0 && dx > 0.0) ? ScrollDirection::Right
                           : (dy == 0.0 && dx < 0.0) ? ScrollDirection::Left
                                                     : ScrollDirection::Smooth;

    Event const scroll_event {
        .scroll =
            {
                .type = EventType::Scroll,
                .flags = 0,
                .time = [event timestamp],
                .x = window_location.x,
                .y = window_location.y,
                .x_root = root_location.x,
                .y_root = PrimaryScreenHeight() - root_location.y,
                .state = GetModifiers(event),
                .direction = direction,
                .dx = dx,
                .dy = dy,
            },
    };

    DispatchEvent(*windowing_view, scroll_event);
}

- (void)keyDown:(NSEvent*)event {
    // When the local key-event monitor is active it's the sole path for events that we want (it consumes
    // them before they reach here). Anything that reaches the responder chain is something that we did not
    // want, so pass it to the host instead of dispatching/swallowing it here.
    if (windowing_view->impl->keyboard_event_filter) {
        [super keyDown:event];
        return;
    }

    auto const window_location = [self eventLocation:event];
    auto const root_location = [NSEvent mouseLocation];
    auto const special = KeySymToSpecial(event);
    u32 const code = special ? special : UnmodifiedKeyCodePoint(event);

    Event const press_event {
        .key =
            {
                .type = EventType::KeyPress,
                .flags = 0,
                .time = [event timestamp],
                .x = window_location.x,
                .y = window_location.y,
                .x_root = root_location.x,
                .y_root = PrimaryScreenHeight() - root_location.y,
                .state = FilterMods(GetModifiers(event), special),
                .keycode = [event keyCode],
                .key = (code != 0xFFFD) ? code : 0u,
            },
    };

    DispatchEvent(*windowing_view, press_event);

    if (!special) [self interpretKeyEvents:@[ event ]];
}

- (void)keyUp:(NSEvent*)event {
    // Forward to the host while the monitor is active, as in -keyDown:.
    if (windowing_view->impl->keyboard_event_filter) {
        [super keyUp:event];
        return;
    }

    auto const window_location = [self eventLocation:event];
    auto const root_location = [NSEvent mouseLocation];
    auto const special = KeySymToSpecial(event);
    u32 const code = special ? special : UnmodifiedKeyCodePoint(event);

    Event const release_event {
        .key =
            {
                .type = EventType::KeyRelease,
                .flags = 0,
                .time = [event timestamp],
                .x = window_location.x,
                .y = window_location.y,
                .x_root = root_location.x,
                .y_root = PrimaryScreenHeight() - root_location.y,
                .state = FilterMods(GetModifiers(event), special),
                .keycode = [event keyCode],
                .key = (code != 0xFFFD) ? code : 0u,
            },
    };

    DispatchEvent(*windowing_view, release_event);
}

- (BOOL)hasMarkedText {
    return [marked_text length] > 0;
}

- (NSRange)markedRange {
    return ([marked_text length] > 0) ? NSMakeRange(0, [marked_text length]) : NSMakeRange(NSNotFound, 0);
}

- (NSRange)selectedRange {
    return NSMakeRange(NSNotFound, 0);
}

- (void)setMarkedText:(id)string selectedRange:(NSRange)selected replacementRange:(NSRange)replacement {
    [marked_text release];
    marked_text = [(NSObject*)string isKindOfClass:[NSAttributedString class]]
                      ? [[NSMutableAttributedString alloc] initWithAttributedString:string]
                      : [[NSMutableAttributedString alloc] initWithString:string];
}

- (void)unmarkText {
    [[marked_text mutableString] setString:@""];
}

- (NSArray*)validAttributesForMarkedText {
    return @[];
}

- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)range actualRange:(NSRangePointer)actual {
    return nil;
}

- (NSUInteger)characterIndexForPoint:(NSPoint)point {
    return 0;
}

- (NSRect)firstRectForCharacterRange:(NSRange)range actualRange:(NSRangePointer)actual {
    auto const frame = [self bounds];
    return NSMakeRect(frame.origin.x, frame.origin.y, 0.0, 0.0);
}

- (void)doCommandBySelector:(SEL)selector {
}

// Sends a Text event for each Unicode code point of characters.
static void DispatchTextEvents(WRAPPER_VIEW_CLASS* wrapper_view, NSEvent* event, NSString* characters) {
    auto const window_location = [wrapper_view eventLocation:event];
    auto const root_location = [NSEvent mouseLocation];
    auto const num_utf16_units = [characters length];

    for (NSUInteger utf16_index = 0; utf16_index < num_utf16_units;) {
        // A code point outside the basic multilingual plane is a pair of UTF-16 units.
        bool const is_surrogate_pair =
            CFStringIsSurrogateHighCharacter([characters characterAtIndex:utf16_index]) &&
            utf16_index + 1 < num_utf16_units &&
            CFStringIsSurrogateLowCharacter([characters characterAtIndex:utf16_index + 1]);
        auto const code_point_range = NSMakeRange(utf16_index, is_surrogate_pair ? 2 : 1);
        utf16_index += code_point_range.length;

        Event text_event {
            .text =
                {
                    .type = EventType::Text,
                    .flags = 0,
                    .time = [event timestamp],
                    .x = window_location.x,
                    .y = window_location.y,
                    .x_root = root_location.x,
                    .y_root = PrimaryScreenHeight() - root_location.y,
                    .state = GetModifiers(event),
                    .keycode = [event keyCode],
                    .character = 0,
                    .string = {},
                },
        };

        NSUInteger utf8_size = 0;
        [characters getBytes:text_event.text.string.data
                   maxLength:text_event.text.string.size - 1
                  usedLength:&utf8_size
                    encoding:NSUTF8StringEncoding
                     options:0
                       range:code_point_range
              remainingRange:nil];

        // An unpaired surrogate has no UTF-8 encoding.
        if (!utf8_size) continue;

        text_event.text.character = DecodeUtf8((u8 const*)text_event.text.string.data);

        DispatchEvent(*wrapper_view->windowing_view, text_event);
    }
}

- (void)insertText:(id)string replacementRange:(NSRange)replacement {
    auto const event = [NSApp currentEvent];
    auto const characters = [(NSObject*)string isKindOfClass:[NSAttributedString class]]
                                ? [(NSAttributedString*)string string]
                                : (NSString*)string;

    DispatchTextEvents(self, event, characters);
}

- (void)flagsChanged:(NSEvent*)event {
    auto const mods = GetModifiers(event);
    auto special = k_key_none;
    Mods changed_mod = 0;

    u16 const key_code = [event keyCode];
    if (FlagDiffers(mods, windowing_view->impl->mods, k_mod_shift)) {
        changed_mod = k_mod_shift;
        special = (key_code == 0x3C) ? k_key_shift_r : k_key_shift_l;
    } else if (FlagDiffers(mods, windowing_view->impl->mods, k_mod_ctrl)) {
        changed_mod = k_mod_ctrl;
        special = (key_code == 0x3E) ? k_key_ctrl_r : k_key_ctrl_l;
    } else if (FlagDiffers(mods, windowing_view->impl->mods, k_mod_alt)) {
        changed_mod = k_mod_alt;
        special = (key_code == 0x3D) ? k_key_alt_r : k_key_alt_l;
    } else if (FlagDiffers(mods, windowing_view->impl->mods, k_mod_super)) {
        changed_mod = k_mod_super;
        special = k_key_super_l; // left and right command are identical
    } else if (FlagDiffers(mods, windowing_view->impl->mods, k_mod_caps_lock)) {
        changed_mod = k_mod_caps_lock;
        special = k_key_caps_lock;
    }

    if (special != 0) {
        auto const window_location = [self eventLocation:event];
        auto const root_location = [NSEvent mouseLocation];
        bool const release = !(mods & changed_mod);

        Event const key_event {
            .key =
                {
                    .type = release ? EventType::KeyRelease : EventType::KeyPress,
                    .flags = 0,
                    .time = [event timestamp],
                    .x = window_location.x,
                    .y = window_location.y,
                    .x_root = root_location.x,
                    .y_root = PrimaryScreenHeight() - root_location.y,
                    .state = FilterMods(mods, special),
                    .keycode = [event keyCode],
                    .key = special,
                },
        };

        DispatchEvent(*windowing_view, key_event);
    }

    windowing_view->impl->mods = mods;
}

- (BOOL)preservesContentInLiveResize {
    return NO;
}

- (void)viewWillStartLiveResize {
    DispatchSimpleEvent(*windowing_view, EventType::LoopEnter);
}

- (void)viewDidEndLiveResize {
    DispatchSimpleEvent(*windowing_view, EventType::LoopLeave);
}

- (void)viewWillDraw {
    DispatchSimpleEvent(*windowing_view, EventType::Update);
    [super viewWillDraw];
}

- (void)timerTick:(NSTimer*)user_timer {
    NSNumber* const user_info = user_timer.userInfo;

    Event const timer_event {
        .timer =
            {
                .type = EventType::Timer,
                .flags = 0,
                .id = user_info.unsignedLongValue,
            },
    };

    DispatchEvent(*windowing_view, timer_event);
}

- (NSDragOperation)offerDrag:(id<NSDraggingInfo>)sender {
    // We're only a destination after SetAcceptsFileDrops(), and only for files.
    windowing_view->impl->drag_accepted = false;
    if (!([sender draggingSourceOperationMask] & NSDragOperationCopy)) return NSDragOperationNone;

    auto const position =
        NsPointFromPoints(*windowing_view, [self convertPoint:[sender draggingLocation] fromView:nil]);
    Event const offer_event {
        .offer =
            {
                .type = EventType::DataOffer,
                .flags = 0,
                .time = GetTime(),
                .x = position.x,
                .y = position.y,
                .clipboard = Clipboard::Drag,
            },
    };
    DispatchEvent(*windowing_view, offer_event);

    return windowing_view->impl->drag_accepted ? NSDragOperationCopy : NSDragOperationNone;
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    return [self offerDrag:sender];
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender {
    return [self offerDrag:sender];
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    auto& impl = *windowing_view->impl;
    if (!impl.drag_accepted) return NO;
    impl.drag_accepted = false;

    // There's an item on the pasteboard for each file. They can be references to a file by its ID rather than
    // its path, which -filePathURL converts.
    NSArray* const urls =
        [[sender draggingPasteboard] readObjectsForClasses:@[ [NSURL class] ]
                                                   options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    MallocArrayList<char> uri_list {};
    for (NSURL* url in urls)
        if (auto const path = [[[url filePathURL] path] UTF8String])
            AppendFileUri(uri_list, FromNullTerminated(path));
    if (!uri_list.size) return NO;

    impl.dropped_uri_list = uri_list.Items().ToByteSpan();
    DEFER { impl.dropped_uri_list = {}; };

    auto const position =
        NsPointFromPoints(*windowing_view, [self convertPoint:[sender draggingLocation] fromView:nil]);
    Event const data_event {
        .data =
            {
                .type = EventType::Data,
                .flags = 0,
                .time = GetTime(),
                .x = position.x,
                .y = position.y,
                .clipboard = Clipboard::Drag,
                .type_index = 0,
            },
    };
    DispatchEvent(*windowing_view, data_event);
    return YES;
}

@end

// =========================================================================================================
// Window delegate
// =========================================================================================================

@interface WINDOW_DELEGATE_CLASS : NSObject <NSWindowDelegate>

- (instancetype)initWithWindowingWindow:(WINDOW_CLASS*)windowing_window;
- (void)beginLiveResize:(NSNotification*)notification;
- (void)endLiveResize:(NSNotification*)notification;

@end

@implementation WINDOW_DELEGATE_CLASS {
    WINDOW_CLASS* window;
}

- (instancetype)initWithWindowingWindow:(WINDOW_CLASS*)windowing_window {
    if ((self = [super init])) window = windowing_window;

    return self;
}

- (void)beginLiveResize:(NSNotification*)notification {
    window->windowing_view->resizing = true;
    [window dispatchCurrentConfiguration];
}

- (void)endLiveResize:(NSNotification*)notification {
    window->windowing_view->resizing = false;
    [window dispatchCurrentConfiguration];
}

- (BOOL)windowShouldClose:(id)sender {
    DispatchSimpleEvent(*window->windowing_view, EventType::Close);
    return YES;
}

- (void)windowDidMove:(NSNotification*)notification {
    [window dispatchCurrentConfiguration];
}

- (void)windowDidBecomeKey:(NSNotification*)notification {
    Event const focus_event {
        .focus =
            {
                .type = EventType::FocusIn,
                .flags = 0,
                .mode = CrossingMode::Normal,
            },
    };
    DispatchEvent(*window->windowing_view, focus_event);
}

- (void)windowDidResignKey:(NSNotification*)notification {
    Event const focus_event {
        .focus =
            {
                .type = EventType::FocusOut,
                .flags = 0,
                .mode = CrossingMode::Normal,
            },
    };
    DispatchEvent(*window->windowing_view, focus_event);
}

- (void)windowWillStartLiveResize:(NSNotification*)notification {
    [self beginLiveResize:notification];
}

- (void)windowDidEndLiveResize:(NSNotification*)notification {
    [self endLiveResize:notification];
}

- (void)windowWillMiniaturize:(NSNotification*)notification {
    [self beginLiveResize:notification];
}

- (void)windowDidMiniaturize:(NSNotification*)notification {
    [self endLiveResize:notification];
}

- (void)windowWillDeminiaturize:(NSNotification*)notification {
    [self beginLiveResize:notification];
}

- (void)windowDidDeminiaturize:(NSNotification*)notification {
    [self endLiveResize:notification];
}

- (void)windowWillEnterFullScreen:(NSNotification*)notification {
    [self beginLiveResize:notification];
}

- (void)windowDidEnterFullScreen:(NSNotification*)notification {
    [self endLiveResize:notification];
}

- (void)windowWillExitFullScreen:(NSNotification*)notification {
    [self beginLiveResize:notification];
}

- (void)windowDidExitFullScreen:(NSNotification*)notification {
    [self endLiveResize:notification];
}

@end

// =========================================================================================================
// Application
// =========================================================================================================

void windowing::InitApplication() {
    // For anything autoreleased outside of Update(). It lasts as long as the process.
    [NSAutoreleasePool new];

    [[NSApplication sharedApplication] setActivationPolicy:NSApplicationActivationPolicyRegular];
}

void* windowing::GetNativeDisplay(View const&) { return nullptr; }

f64 windowing::GetTime() {
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    f64 const rate = (1.0E9 / base.numer) * base.denom;
    f64 const period = 1.0 / rate;

    return (f64)mach_absolute_time() * period;
}

Status windowing::Update(View& view, f64 timeout) {
    @autoreleasepool {
        // If we're embedded, the application's events are the host's to process.
        if (!view.parent) {
            auto const app = [NSApplication sharedApplication];
            auto date =
                (timeout < 0) ? [NSDate distantFuture] : [NSDate dateWithTimeIntervalSinceNow:timeout];

            while (NSEvent* const event = [app nextEventMatchingMask:NSAnyEventMask
                                                           untilDate:date
                                                              inMode:NSDefaultRunLoopMode
                                                             dequeue:YES]) {
                [app sendEvent:event];

                // Now that we've got an event, mark the date to avoid looping forever.
                if (timeout < 0) date = [NSDate date];
            }
        }

        if ([[view.impl->draw_view window] isVisible]) DispatchSimpleEvent(view, EventType::Update);

        [view.impl->draw_view displayIfNeeded];
    }

    return Status::Success;
}

// =========================================================================================================
// View
// =========================================================================================================

ViewInternals* windowing::InitViewInternals() {
    auto const impl = (ViewInternals*)calloc(1, sizeof(ViewInternals));
    if (!impl) return nullptr;

    impl->cursor = [[NSCursor arrowCursor] retain];

    return impl;
}

static NSLayoutConstraint*
FixedSizeConstraint(id item, NSLayoutAttribute attribute, NSLayoutRelation relation, f32 constant) {
    return [NSLayoutConstraint constraintWithItem:item
                                        attribute:attribute
                                        relatedBy:relation
                                           toItem:nil
                                        attribute:NSLayoutAttributeNotAnAttribute
                                       multiplier:1.0
                                         constant:(CGFloat)constant];
}

static Status UpdateSizeHint(View& view, SizeHint hint) {
    auto const width = view.size_hints[ToInt(hint)].width;
    auto const height = view.size_hints[ToInt(hint)].height;
    if (!IsValidArea(view.size_hints[ToInt(hint)])) return Status::Failure;

    switch (hint) {
        case SizeHint::Default:
        case SizeHint::Current: break;

        case SizeHint::Min: [view.impl->window setContentMinSize:SizePoints(view, width, height)]; break;

        case SizeHint::Max: [view.impl->window setContentMaxSize:SizePoints(view, width, height)]; break;

        case SizeHint::FixedAspect:
            [view.impl->window setContentAspectRatio:SizePoints(view, width, height)];
            break;

        case SizeHint::Count: break;
    }

    return Status::Success;
}

static void UpdateSizeHints(View& view) {
    for (auto const hint_index : Range(ToInt(SizeHint::Count)))
        UpdateSizeHint(view, (SizeHint)hint_index);
}

static void SetWindowTitle(NSWindow* window, char const* title) {
    auto const title_string = [[NSString alloc] initWithBytes:title
                                                       length:NullTerminatedSize(title)
                                                     encoding:NSUTF8StringEncoding];

    // Null if title isn't valid UTF-8, which -setTitle: would throw on.
    if (title_string) [window setTitle:title_string];
    [title_string release];
}

windowing::Point windowing::GetAncestorCenter(View const& view) {
    auto const screen = ViewScreen(view);
    auto const bounds_pt = RectFromScreen([screen frame]);

    auto const bounds_px = NsRectFromPoints(view, bounds_pt);
    return {
        .x = ClampToS16(bounds_px.origin.x + (bounds_px.size.width / 2.0)),
        .y = ClampToS16(bounds_px.origin.y + (bounds_px.size.height / 2.0)),
    };
}

Status windowing::Realize(View& view) {
    auto& impl = *view.impl;

    // Ensure that we're unrealized.
    if (impl.wrapper_view) return Status::Failure;

    if (auto const status = PreRealize(view); status != Status::Success) return status;

    auto const screen = [NSScreen mainScreen];
    f64 const scale_factor = [screen backingScaleFactor];

    auto const size = GetInitialSize(view);
    auto const position = GetInitialPosition(view, size);

    auto const frame_px = NSMakeRect(position.x, position.y, size.width, size.height);
    auto const frame_pt = NSMakeRect(frame_px.origin.x / scale_factor,
                                     frame_px.origin.y / scale_factor,
                                     frame_px.size.width / scale_factor,
                                     frame_px.size.height / scale_factor);

    // The wrapper view handles input.
    impl.wrapper_view = [WRAPPER_VIEW_CLASS alloc];
    impl.wrapper_view->windowing_view = &view;
    impl.wrapper_view->user_timers = [[NSMutableDictionary alloc] init];
    impl.wrapper_view->marked_text = [[NSMutableAttributedString alloc] init];
    [impl.wrapper_view setAutoresizesSubviews:YES];
    [impl.wrapper_view initWithFrame:frame_pt];

    // The hints are in pixels but constraints are in points.
    auto const size_hint_points = [&](SizeHint hint) {
        auto const& hint_px = view.size_hints[ToInt(hint)];
        return NSMakeSize(hint_px.width / scale_factor, hint_px.height / scale_factor);
    };
    auto const min_size_pt = size_hint_points(SizeHint::Min);
    auto const max_size_pt = size_hint_points(SizeHint::Max);

    [impl.wrapper_view addConstraint:FixedSizeConstraint(impl.wrapper_view,
                                                         NSLayoutAttributeWidth,
                                                         NSLayoutRelationGreaterThanOrEqual,
                                                         (f32)min_size_pt.width)];

    [impl.wrapper_view addConstraint:FixedSizeConstraint(impl.wrapper_view,
                                                         NSLayoutAttributeHeight,
                                                         NSLayoutRelationGreaterThanOrEqual,
                                                         (f32)min_size_pt.height)];

    if (IsValidArea(view.size_hints[ToInt(SizeHint::Max)])) {
        [impl.wrapper_view addConstraint:FixedSizeConstraint(impl.wrapper_view,
                                                             NSLayoutAttributeWidth,
                                                             NSLayoutRelationLessThanOrEqual,
                                                             (f32)max_size_pt.width)];

        [impl.wrapper_view addConstraint:FixedSizeConstraint(impl.wrapper_view,
                                                             NSLayoutAttributeHeight,
                                                             NSLayoutRelationLessThanOrEqual,
                                                             (f32)max_size_pt.height)];
    }

    // The backend creates the draw view that is rendered to.
    if (auto const status = view.backend->configure(view); status != Status::Success) return status;
    if (auto const status = view.backend->create(view); status != Status::Success) return status;

    [impl.wrapper_view addSubview:impl.draw_view];
    [impl.wrapper_view setHidden:NO];
    [impl.draw_view setHidden:NO];

    if (view.parent) {
        auto const parent_view = (NSView*)view.parent;
        [parent_view addSubview:impl.wrapper_view];
        [impl.draw_view setHidden:NO];
        [[impl.draw_view window] makeFirstResponder:impl.wrapper_view];
    } else {
        NSWindowStyleMask style = NSClosableWindowMask | NSTitledWindowMask | NSMiniaturizableWindowMask;
        if (view.hints[ToInt(ViewHint::Resizable)]) style |= NSResizableWindowMask;

        // Retained twice: AppKit releases a window when it's closed, and we release it ourselves too.
        auto const window = [[[WINDOW_CLASS alloc] initWithContentRect:RectToScreen(frame_pt)
                                                             styleMask:style
                                                               backing:NSBackingStoreBuffered
                                                                 defer:NO] retain];

        window->windowing_view = &view;
        impl.window = window;
        [window setContentSize:frame_pt.size];

        auto const title = view.strings[ToInt(StringHint::WindowTitle)];
        if (title) SetWindowTitle(window, title);

        ((NSWindow*)window).delegate = [[WINDOW_DELEGATE_CLASS alloc] initWithWindowingWindow:window];

        auto const screen_pt = RectToScreen(frame_pt);
        auto const window_frame = [impl.window frameRectForContentRect:screen_pt];
        [impl.window setFrame:window_frame display:NO];

        // Resize the views and move them to (0, 0).
        NSRect const size_px = {{0, 0}, {frame_px.size.width, frame_px.size.height}};
        auto const size_pt = [impl.draw_view convertRectFromBacking:size_px];
        [impl.wrapper_view setFrame:size_pt];
        [impl.draw_view setFrame:size_pt];

        UpdateSizeHints(view);

        [window setContentView:impl.wrapper_view];
        [[NSApplication sharedApplication] activateIgnoringOtherApps:YES];
        [window makeFirstResponder:impl.wrapper_view];
        [window makeKeyAndOrderFront:window];
        [impl.window setIsVisible:NO];
    }

    [impl.wrapper_view updateTrackingAreas];

    return DispatchSimpleEvent(view, EventType::Realize);
}

// A timer retains its target, so a wrapper view with a running timer would never be freed and would keep
// sending Timer events.
static void StopAllTimers(WRAPPER_VIEW_CLASS* wrapper_view) {
    for (NSTimer* timer in [wrapper_view->user_timers objectEnumerator])
        [timer invalidate];
    [wrapper_view->user_timers removeAllObjects];
}

static void ReleaseWindow(WINDOW_CLASS* window) {
    // A window doesn't retain its delegate, so the one that Realize() made is ours to release.
    auto const window_delegate = [window delegate];
    [window setDelegate:nil];
    [window_delegate release];

    [window release];
}

Status windowing::Unrealize(View& view) {
    auto& impl = *view.impl;
    if (!impl.wrapper_view) return Status::Failure;

    DispatchSimpleEvent(view, EventType::Unrealize);

    if (view.backend) view.backend->destroy(view);

    if (impl.wrapper_view) [impl.wrapper_view removeFromSuperview];

    if (impl.window) [impl.window close];

    if (impl.wrapper_view) {
        StopAllTimers(impl.wrapper_view);
        [impl.wrapper_view release];
        impl.wrapper_view = nullptr;
    }

    if (impl.window) {
        ReleaseWindow(impl.window);
        impl.window = nullptr;
    }

    view.last_configure = {};
    return Status::Success;
}

Status windowing::Show(View& view, ShowCommand command) {
    if (!view.impl->wrapper_view)
        if (auto const status = Realize(view); status != Status::Success) return status;

    auto const window = [view.impl->wrapper_view window];
    if (![window isVisible]) {
        [window setIsVisible:YES];
        [view.impl->draw_view setNeedsDisplay:YES];
    }

    switch (command) {
        case ShowCommand::Passive: break;
        case ShowCommand::Raise: [window orderFront:view.impl->wrapper_view]; break;
    }

    return Status::Success;
}

Status windowing::Hide(View& view) {
    [view.impl->window setIsVisible:NO];
    return Status::Success;
}

void windowing::FreeViewInternals(View& view) {
    if (view.backend) view.backend->destroy(view);

    if (view.impl->key_event_monitor) {
        [NSEvent removeMonitor:view.impl->key_event_monitor];
        [view.impl->key_event_monitor release];
        view.impl->key_event_monitor = nil;
    }

    if (view.impl->wrapper_view) {
        [view.impl->wrapper_view removeFromSuperview];
        view.impl->wrapper_view->windowing_view = nullptr;
    }

    if (view.impl->window) [view.impl->window close];

    if (view.impl->wrapper_view) {
        StopAllTimers(view.impl->wrapper_view);
        [view.impl->wrapper_view release];
    }

    if (view.impl->window) ReleaseWindow(view.impl->window);

    [view.impl->cursor release];

    free(view.impl);
}

// =========================================================================================================
// Keyboard capture
// =========================================================================================================

// Synthesises Text events directly from an NSEvent's characters. AppKit's normal text-input path is
// -interpretKeyEvents: (called from -keyDown:), which routes through NSTextInputContext and replies via
// -insertText:. But we handle wanted key events inside the local event monitor and consume them, so they
// never reach -keyDown:; we therefore produce the text ourselves. This bypasses the input context, so IME
// composition and dead keys are unsupported.
static void DispatchMonitoredText(WRAPPER_VIEW_CLASS* wrapper_view, NSEvent* event) {
    // Command-modified keys are shortcuts, not text input.
    if (GetModifiers(event) & k_mod_super) return;

    auto const characters = [event characters];
    if ([characters length] == 0) return;

    // Skip AppKit's private-use range for function/arrow keys and the DEL control character; these are not
    // text to insert.
    if ([characters length] == 1) {
        auto const character = [characters characterAtIndex:0];
        if ((character >= NSUpArrowFunctionKey && character <= 0xF8FF) || character == 0x7F) return;
    }

    DispatchTextEvents(wrapper_view, event, characters);
}

static NSEvent* HandleMonitoredKeyEvent(View& view, NSEvent* event) {
    auto const wrapper_view = view.impl->wrapper_view;
    auto const filter = view.impl->keyboard_event_filter;
    if (!wrapper_view || !filter) return event;

    bool const is_down = [event type] == NSEventTypeKeyDown;
    auto const special = KeySymToSpecial(event);
    u32 const code = special ? special : UnmodifiedKeyCodePoint(event);

    auto const window_location = [wrapper_view eventLocation:event];
    auto const root_location = [NSEvent mouseLocation];

    Event const key_event {
        .key =
            {
                .type = is_down ? EventType::KeyPress : EventType::KeyRelease,
                .flags = 0,
                .time = [event timestamp],
                .x = window_location.x,
                .y = window_location.y,
                .x_root = root_location.x,
                .y_root = PrimaryScreenHeight() - root_location.y,
                .state = FilterMods(GetModifiers(event), special),
                .keycode = [event keyCode],
                .key = (code != 0xFFFD) ? code : 0u,
            },
    };

    // Ask whether this event is wanted. If not, return it so that it flows on through the responder chain to
    // the host (transport shortcuts etc.).
    if (!filter(view, key_event)) return event;

    DispatchEvent(view, key_event);

    // Only generate text while our window is key, i.e. the user is typing into us rather than into another
    // window in the host process.
    if (is_down && !special) {
        auto const window = [wrapper_view window];
        if (window && [window isKeyWindow]) DispatchMonitoredText(wrapper_view, event);
    }

    return nil; // Consume: the host must not also see this event.
}

Status
windowing::SetWantsAllKeyboardEvents(View& view, bool wants_events, KeyboardEventFilter filter_function) {
    // Captures keyboard input for a plugin window without stealing it from the host. Two mechanisms combine
    // (technique adapted from CPLUG, link below):
    //
    // 1. Make our view the first responder. This is what causes the host to route key events to our window
    //    at all; without it, in hosts like Logic Pro the local monitor below never fires because the events
    //    never reach us. We do NOT call makeKeyWindow - that is what steals the host's transport shortcuts
    //    (spacebar play/stop etc.).
    //
    // 2. Install a process-wide local NSEvent monitor. For each key event we synthesise an Event and ask the
    //    filter whether it's wanted. If so we dispatch it and consume it (return nil); if not we return it
    //    so that it flows on through the responder chain.
    //
    // Because the monitor consumes every event that is wanted, the only key events reaching
    // -keyDown:/-keyUp: are ones that were not wanted; those forward to the host (via super) so its
    // shortcuts keep working.
    //
    // https://github.com/Tremus/CPLUG/blob/master/src/cplug_extensions/window_osx.m
    auto& impl = *view.impl;

    if (impl.key_event_monitor) {
        [NSEvent removeMonitor:impl.key_event_monitor];
        [impl.key_event_monitor release];
        impl.key_event_monitor = nil;
    }

    auto const window = [impl.wrapper_view window];

    if (!wants_events || !filter_function) {
        impl.keyboard_event_filter = nullptr;
        if (window && [window firstResponder] == impl.wrapper_view) [window makeFirstResponder:nil];
        return Status::Success;
    }

    impl.keyboard_event_filter = filter_function;

    if (window && [window firstResponder] != impl.wrapper_view) [window makeFirstResponder:impl.wrapper_view];

    NSEventMask const mask = NSEventMaskKeyDown | NSEventMaskKeyUp;
    id monitor = [NSEvent addLocalMonitorForEventsMatchingMask:mask
                                                       handler:^NSEvent*(NSEvent* event) {
                                                         return HandleMonitoredKeyEvent(view, event);
                                                       }];

    impl.key_event_monitor = [monitor retain];
    return Status::Success;
}

// =========================================================================================================
// Timers and events
// =========================================================================================================

Status windowing::StartTimer(View& view, uintptr timer_id, f64 timeout) {
    if (!view.impl->wrapper_view) return Status::UnknownError;

    StopTimer(view, timer_id);

    auto const id_number = [NSNumber numberWithUnsignedLong:timer_id];

    auto const timer = [NSTimer timerWithTimeInterval:timeout
                                               target:view.impl->wrapper_view
                                             selector:@selector(timerTick:)
                                             userInfo:id_number
                                              repeats:YES];

    [[NSRunLoop currentRunLoop] addTimer:timer forMode:NSRunLoopCommonModes];

    view.impl->wrapper_view->user_timers[id_number] = timer;

    return Status::Success;
}

Status windowing::StopTimer(View& view, uintptr timer_id) {
    if (!view.impl->wrapper_view) return Status::UnknownError;

    auto const id_number = [NSNumber numberWithUnsignedLong:timer_id];
    NSTimer* const timer = view.impl->wrapper_view->user_timers[id_number];

    if (timer) {
        [timer invalidate];
        [view.impl->wrapper_view->user_timers removeObjectForKey:id_number];
        return Status::Success;
    }

    return Status::UnknownError;
}

Status windowing::SendEvent(View& view, Event const& event) {
    switch (event.type) {
        case EventType::Client: {
            auto const copied_event = event;

            auto const observer =
                CFRunLoopObserverCreateWithHandler(nullptr,
                                                   kCFRunLoopBeforeSources,
                                                   false,
                                                   0,
                                                   ^(CFRunLoopObserverRef, CFRunLoopActivity) {
                                                     DispatchEvent(view, copied_event);
                                                   });

            CFRunLoopAddObserver(CFRunLoopGetMain(), observer, kCFRunLoopCommonModes);
            CFRelease(observer);
            return Status::Success;
        }

        case EventType::Close: [view.impl->window close]; return Status::Success;

        case EventType::Nothing:
        case EventType::Realize:
        case EventType::Unrealize:
        case EventType::Configure:
        case EventType::Update:
        case EventType::Expose:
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

    return Status::Unsupported;
}

// =========================================================================================================
// View properties
// =========================================================================================================

Status windowing::ObscureView(View& view) {
    [view.impl->draw_view setNeedsDisplay:YES];
    return Status::Success;
}

NativeView windowing::GetNativeView(View const& view) { return (NativeView)view.impl->wrapper_view; }

Status windowing::ViewStringChanged(View& view, StringHint key, char const* value) {
    if (!view.impl->window) return Status::Success;

    switch (key) {
        case StringHint::ClassName: return Status::Unsupported;

        case StringHint::WindowTitle:
            // An empty string is stored as null.
            SetWindowTitle(view.impl->window, value ? value : "");
            break;

        case StringHint::Count: break;
    }

    return Status::Success;
}

f64 windowing::GetScaleFactor(View const& view) { return [ViewScreen(view) backingScaleFactor]; }

static Status SetWindowSize(View& view, u32 width, u32 height) {
    auto& impl = *view.impl;

    f64 const scale_factor = [ViewScreen(view) backingScaleFactor];
    CGSize const frame_size_pt = {width / scale_factor, height / scale_factor};
    [impl.wrapper_view setFrameSize:frame_size_pt];

    auto const draw_px = NSMakeRect(0, 0, width, height);
    auto const draw_pt = [impl.draw_view convertRectFromBacking:draw_px];
    [impl.draw_view setFrameSize:draw_pt.size];

    if (impl.window) {
        auto const frame_px = NSMakeRect(view.last_configure.x, view.last_configure.y, width, height);
        auto const frame_pt = NsRectToPoints(view, frame_px);
        auto const screen_pt = RectToScreen(frame_pt);

        // Resize the window to fit the new content rect.
        auto const window_frame = [impl.window frameRectForContentRect:screen_pt];
        [impl.window setFrame:window_frame display:NO];
        [impl.window dispatchCurrentConfiguration];
    }

    auto const status = DispatchCurrentChildViewConfiguration(view);

    // The wrapper is sized using the screen's scale factor but the draw view using its own backing scale.
    // When those disagree (the view isn't in a window yet, or its window is between displays) the draw view
    // would be a different size to the wrapper: the GUI is drawn zoomed-in and cropped, or shrunk into a
    // corner, and autoresizing then preserves the difference. The draw view should always fill the wrapper.
    if (impl.wrapper_view && impl.draw_view &&
        !NSEqualRects([impl.draw_view frame], [impl.wrapper_view bounds]))
        [impl.draw_view setFrame:[impl.wrapper_view bounds]];

    return status;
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
    if (auto const status = StoreSizeHint(view, hint, width, height); status != Status::Success)
        return status;

    return (hint == SizeHint::Current) ? SetWindowSize(view, width, height) : UpdateSizeHint(view, hint);
}

static NSCursor* ExtendedCursor(SEL cursor_selector) {
    if (cursor_selector && [NSCursor respondsToSelector:cursor_selector]) {
        id const object = [NSCursor performSelector:cursor_selector];
        if ([object isKindOfClass:[NSCursor class]]) return (NSCursor*)object;
    }

    return nullptr;
}

static NSCursor* NsCursorForType(CursorType cursor) {
    switch (cursor) {
        case CursorType::Arrow: return [NSCursor arrowCursor];
        case CursorType::Caret: return [NSCursor IBeamCursor];
        case CursorType::Crosshair: return [NSCursor crosshairCursor];
        case CursorType::Hand: return [NSCursor pointingHandCursor];
        case CursorType::No: return [NSCursor operationNotAllowedCursor];
        case CursorType::LeftRight: return [NSCursor resizeLeftRightCursor];
        case CursorType::UpDown: return [NSCursor resizeUpDownCursor];
        case CursorType::UpLeftDownRight:
            return ExtendedCursor(@selector(_windowResizeNorthWestSouthEastCursor));
        case CursorType::UpRightDownLeft:
            return ExtendedCursor(@selector(_windowResizeNorthEastSouthWestCursor));
        case CursorType::AllScroll: return [NSCursor closedHandCursor];
        case CursorType::Count: break;
    }

    return nullptr;
}

Status windowing::SetCursor(View& view, CursorType cursor) {
    auto& impl = *view.impl;
    auto const ns_cursor = NsCursorForType(cursor);
    if (!ns_cursor) return Status::Failure;

    [ns_cursor retain];
    [impl.cursor release];
    impl.cursor = ns_cursor;

    if (impl.mouse_tracked) [ns_cursor set];

    return Status::Success;
}

// =========================================================================================================
// Clipboard
// =========================================================================================================

Status windowing::Paste(View& view) {
    Event const offer_event {
        .offer =
            {
                .type = EventType::DataOffer,
                .flags = 0,
                .time = GetTime(),
                .x = 0,
                .y = 0,
                .clipboard = Clipboard::General,
            },
    };

    DispatchEvent(view, offer_event);
    return Status::Success;
}

Status windowing::SetAcceptsFileDrops(View& view, bool accepts_file_drops) {
    auto const wrapper_view = view.impl->wrapper_view;
    if (!wrapper_view) return Status::Failure;

    if (accepts_file_drops)
        [wrapper_view registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
    else
        [wrapper_view unregisterDraggedTypes];
    return Status::Success;
}

u32 windowing::GetNumClipboardTypes(View const&, Clipboard clipboard) {
    if (clipboard == Clipboard::Drag) return 1;

    auto const pasteboard = [NSPasteboard generalPasteboard];

    return pasteboard ? (u32)[[pasteboard types] count] : 0;
}

char const* windowing::GetClipboardType(View const&, Clipboard clipboard, u32 type_index) {
    if (clipboard == Clipboard::Drag) return type_index == 0 ? "text/uri-list" : nullptr;

    auto const pasteboard = [NSPasteboard generalPasteboard];
    if (!pasteboard) return nullptr;

    auto const types = [pasteboard types];
    if (type_index >= [types count]) return nullptr;

    NSString* const uti = [types objectAtIndex:type_index];
    auto const mime_type = MimeTypeForUti(uti);

    // The string only lives as long as the current autorelease pool.
    return mime_type ? [mime_type UTF8String] : [uti UTF8String];
}

Status windowing::AcceptOffer(View& view, DataOfferEvent const& offer, u32 type_index) {
    // The data is sent when it's dropped.
    if (offer.clipboard == Clipboard::Drag) {
        if (type_index != 0) return Status::BadParameter;
        view.impl->drag_accepted = true;
        return Status::Success;
    }

    auto const pasteboard = [NSPasteboard generalPasteboard];
    if (!pasteboard) return Status::BadParameter;

    auto const types = [pasteboard types];
    if (type_index >= [types count]) return Status::BadParameter;

    Event const data_event {
        .data =
            {
                .type = EventType::Data,
                .flags = 0,
                .time = GetTime(),
                .x = 0,
                .y = 0,
                .clipboard = Clipboard::General,
                .type_index = type_index,
            },
    };

    DispatchEvent(view, data_event);
    return Status::Success;
}

Span<u8 const> windowing::GetClipboard(View& view, Clipboard clipboard, u32 type_index) {
    if (clipboard == Clipboard::Drag)
        return type_index == 0 ? view.impl->dropped_uri_list : Span<u8 const> {};

    auto const pasteboard = [NSPasteboard generalPasteboard];
    if (!pasteboard) return {};

    auto const types = [pasteboard types];
    if (type_index >= [types count]) return {};

    NSString* const uti = [types objectAtIndex:type_index];
    auto const data = [pasteboard dataForType:uti];

    return {(u8 const*)[data bytes], [data length]};
}

Status windowing::SetClipboard(View&, char const* type, Span<u8 const> data) {
    auto const pasteboard = [NSPasteboard generalPasteboard];
    auto const mime_type = [NSString stringWithUTF8String:type ? type : "text/plain"];
    if (!mime_type) return Status::BadParameter;

    auto const uti = UtiForMimeType(mime_type);
    if (!uti) return Status::Unsupported;

    auto const blob = [NSData dataWithBytes:data.data length:data.size];

    [pasteboard declareTypes:[NSArray arrayWithObjects:uti, nil] owner:nil];

    if ([pasteboard setData:blob forType:uti]) return Status::Success;

    return Status::Failure;
}

// =========================================================================================================
// OpenGL backend
// =========================================================================================================

static void EnsureHint(View& view, ViewHint hint, int value) {
    if (view.hints[ToInt(hint)] == k_hint_dont_care) view.hints[ToInt(hint)] = value;
}

@interface OPENGL_VIEW_CLASS : NSOpenGLView
@end

@implementation OPENGL_VIEW_CLASS {
  @public
    View* windowing_view;
}

- (id)initWithFrame:(NSRect)frame {
    bool const compat =
        windowing_view->hints[ToInt(ViewHint::ContextProfile)] == k_hint_opengl_compatibility_profile;

    auto const samples = (u32)windowing_view->hints[ToInt(ViewHint::Samples)];
    auto const major = windowing_view->hints[ToInt(ViewHint::ContextVersionMajor)];
    auto const profile =
        (NSOpenGLPixelFormatAttribute)((compat || major < 3) ? NSOpenGLProfileVersionLegacy
                                                             : (major >= 4 ? NSOpenGLProfileVersion4_1Core
                                                                           : NSOpenGLProfileVersion3_2Core));

    // Unset attributes get a default: there's no GLX_DONT_CARE equivalent on macOS.
    EnsureHint(*windowing_view, ViewHint::DepthBits, 0);
    EnsureHint(*windowing_view, ViewHint::StencilBits, 0);
    EnsureHint(*windowing_view, ViewHint::Samples, 1);
    EnsureHint(*windowing_view, ViewHint::SampleBuffers, windowing_view->hints[ToInt(ViewHint::Samples)] > 0);
    EnsureHint(*windowing_view, ViewHint::DoubleBuffer, 1);
    EnsureHint(*windowing_view, ViewHint::SwapInterval, 1);

    auto const color_size = (u32)(windowing_view->hints[ToInt(ViewHint::RedBits)] +
                                  windowing_view->hints[ToInt(ViewHint::BlueBits)] +
                                  windowing_view->hints[ToInt(ViewHint::GreenBits)] +
                                  windowing_view->hints[ToInt(ViewHint::AlphaBits)]);

    // clang-format off
    NSOpenGLPixelFormatAttribute pixel_attribs[17] = {
        NSOpenGLPFADoubleBuffer,
        NSOpenGLPFAAccelerated,
        NSOpenGLPFAOpenGLProfile, profile,
        NSOpenGLPFAColorSize,     color_size,
        NSOpenGLPFADepthSize,     (u32)windowing_view->hints[ToInt(ViewHint::DepthBits)],
        NSOpenGLPFAStencilSize,   (u32)windowing_view->hints[ToInt(ViewHint::StencilBits)],
        NSOpenGLPFAMultisample,   samples ? 1u : 0u,
        NSOpenGLPFASampleBuffers, samples ? 1u : 0u,
        NSOpenGLPFASamples,       samples,
        0};
    // clang-format on

    auto const pixel_format = [[NSOpenGLPixelFormat alloc] initWithAttributes:pixel_attribs];

    if (pixel_format) {
        self = [super initWithFrame:frame pixelFormat:pixel_format];
        [pixel_format release];
    } else {
        self = [super initWithFrame:frame];
    }

    [self setWantsBestResolutionOpenGLSurface:YES];

    if (self) {
        [[self openGLContext] makeCurrentContext];
        [self reshape];
        [NSOpenGLContext clearCurrentContext];
    }
    return self;
}

// So that a click on an inactive window isn't used up by making it active.
- (BOOL)acceptsFirstMouse:(NSEvent*)event {
    return YES;
}

- (void)reshape {
    auto const wrapper_view = (WRAPPER_VIEW_CLASS*)[self superview];

    [super reshape];
    [wrapper_view setReshaped];
}

- (void)drawRect:(NSRect)rect {
    auto const wrapper_view = (WRAPPER_VIEW_CLASS*)[self superview];
    [wrapper_view dispatchExpose:rect];
}

@end

static Status GlCreate(View& view) {
    auto& impl = *view.impl;

    // The ivar is set before the view is initialised because -initWithFrame: reads it.
    auto const draw_view = [OPENGL_VIEW_CLASS alloc];
    draw_view->windowing_view = &view;
    [draw_view initWithFrame:[impl.wrapper_view bounds]];
    if (view.hints[ToInt(ViewHint::Resizable)])
        [draw_view setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
    else
        [draw_view setAutoresizingMask:NSViewNotSizable];

    impl.draw_view = draw_view;
    return Status::Success;
}

static void GlDestroy(View& view) {
    auto const draw_view = (OPENGL_VIEW_CLASS*)view.impl->draw_view;

    [draw_view removeFromSuperview];
    [draw_view release];

    view.impl->draw_view = nil;
}

static Status GlEnter(View& view, ExposeEvent const*) {
    auto const draw_view = (OPENGL_VIEW_CLASS*)view.impl->draw_view;
    if (!draw_view) return Status::Failure;

    [[draw_view openGLContext] makeCurrentContext];
    return Status::Success;
}

static Status GlLeave(View& view, ExposeEvent const* expose) {
    auto const draw_view = (OPENGL_VIEW_CLASS*)view.impl->draw_view;

    if (expose) [[draw_view openGLContext] flushBuffer];

    [NSOpenGLContext clearCurrentContext];

    return Status::Success;
}

Backend const& windowing::GlBackend() {
    static constexpr Backend k_backend {
        .configure = StubConfigure,
        .create = GlCreate,
        .destroy = GlDestroy,
        .enter = GlEnter,
        .leave = GlLeave,
    };

    return k_backend;
}

// =========================================================================================================
// Stub backend
// =========================================================================================================

@interface STUB_VIEW_CLASS : NSView
@end

@implementation STUB_VIEW_CLASS {
  @public
    View* windowing_view;
}

// So that a click on an inactive window isn't used up by making it active.
- (BOOL)acceptsFirstMouse:(NSEvent*)event {
    return YES;
}

- (void)resizeWithOldSuperviewSize:(NSSize)old_size {
    auto const wrapper_view = (WRAPPER_VIEW_CLASS*)[self superview];

    [super resizeWithOldSuperviewSize:old_size];
    [wrapper_view setReshaped];
}

- (void)drawRect:(NSRect)rect {
    auto const wrapper_view = (WRAPPER_VIEW_CLASS*)[self superview];

    [wrapper_view dispatchExpose:rect];
}

@end

static Status StubViewCreate(View& view) {
    auto& impl = *view.impl;
    auto const draw_view = [STUB_VIEW_CLASS alloc];

    draw_view->windowing_view = &view;
    [draw_view initWithFrame:NSMakeRect(0, 0, view.last_configure.width, view.last_configure.height)];

    if (view.hints[ToInt(ViewHint::Resizable)])
        [draw_view setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
    else
        [draw_view setAutoresizingMask:NSViewNotSizable];

    impl.draw_view = draw_view;
    return Status::Success;
}

static void StubViewDestroy(View& view) {
    auto const draw_view = (STUB_VIEW_CLASS*)view.impl->draw_view;

    [draw_view removeFromSuperview];
    [draw_view release];

    view.impl->draw_view = nil;
}

Backend const& windowing::StubBackend() {
    static constexpr Backend k_backend {
        .configure = StubConfigure,
        .create = StubViewCreate,
        .destroy = StubViewDestroy,
        .enter = StubEnter,
        .leave = StubLeave,
    };

    return k_backend;
}
