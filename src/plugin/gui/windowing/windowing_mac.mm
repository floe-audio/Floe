// Copyright 2012-2020 David Robillard <d@drobilla.net>
// Copyright 2017 Hanspeter Portner <dev@open-music-kontrollers.ch>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).

// These names collide with ours.
#define Rect  MacRect
#define Delay MacDelay
#import <Cocoa/Cocoa.h>
#undef Rect
#undef Delay

#include "windowing_internal.hpp"

using namespace windowing;

#include <mach/mach_time.h>

#include <stdint.h>

@interface PuglWrapperView : NSView<NSTextInputClient>

- (void)dispatchExpose:(NSRect)rect;
- (void)setReshaped;

@end

@interface PuglWindow : NSWindow
@end

struct windowing::WorldInternals {
  NSApplication*            app;
  NSAutoreleasePool*        autoreleasePool;
  struct mach_timebase_info timebaseInfo;
};

struct windowing::ViewInternals {
  NSApplication*          app;
  PuglWrapperView*        wrapperView;
  NSView*                 drawView;
  NSCursor*               cursor;
  PuglWindow*             window;
  uint32_t                mods;
  bool                    mouseTracked;
  id                      keyEventMonitor;
  KeyboardEventFilter keyboardEventFilter;
};


// ===== from pugl mac.m =====

// Copyright 2012-2023 David Robillard <d@drobilla.net>
// Copyright 2017 Hanspeter Portner <dev@open-music-kontrollers.ch>
// SPDX-License-Identifier: ISC

#define GL_SILENCE_DEPRECATION 1




#import <Cocoa/Cocoa.h>

#include <mach/mach_time.h>

#include <stdint.h>
#include <stdlib.h>

#ifndef __MAC_10_10
typedef NSUInteger NSEventModifierFlags;
typedef NSUInteger NSEventSubtype;
#endif

#ifndef __MAC_10_12
typedef NSUInteger NSWindowStyleMask;
#endif

typedef struct {
  const char* uti;
  const char* mimeType;
} Datatype;

#define NUM_DATATYPES 16

static const Datatype datatypes[NUM_DATATYPES + 1] = {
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
  {NULL, NULL},
};

static NSString*
mimeTypeForUti(const NSString* const uti)
{
  const char* const utiString = [uti UTF8String];

  // First try internal map to override types the system won't convert sensibly
  for (const Datatype* datatype = datatypes; datatype->uti; ++datatype) {
    if (!strcmp(utiString, datatype->uti)) {
      return [NSString stringWithUTF8String:datatype->mimeType];
    }
  }

  // Try to get the MIME type from the system
  return (NSString*)CFBridgingRelease(UTTypeCopyPreferredTagWithClass(
    (__bridge CFStringRef)uti, kUTTagClassMIMEType));
}

static NSString*
utiForMimeType(const NSString* const mimeType)
{
  const char* const mimeTypeString = [mimeType UTF8String];

  // First try internal map to override types the system won't convert sensibly
  for (const Datatype* datatype = datatypes; datatype->mimeType; ++datatype) {
    if (!strcmp(mimeTypeString, datatype->mimeType)) {
      return [NSString stringWithUTF8String:datatype->uti];
    }
  }

  // Try to get the UTI from the system
  CFStringRef uti = UTTypeCreatePreferredIdentifierForTag(
    kUTTagClassMIMEType, (__bridge CFStringRef)mimeType, NULL);

  return (uti && UTTypeIsDynamic(uti)) ? (NSString*)CFBridgingRelease(uti)
                                       : NULL;
}

static NSRect
rectToScreen(const NSScreen* screen, NSRect rect)
{
  const double screenHeight = [screen frame].size.height;

  rect.origin.y = screenHeight - rect.origin.y - rect.size.height;
  return rect;
}

static NSRect
rectFromScreen(const NSScreen* screen, NSRect rect)
{
  /* The math happens to work out to the same expression because this is just
     an inversion of the Y axis based on the screen height.  This function is
     preserved to make the code clearer and more future-proof since the use
     cases are distinctly either a "from" or "to" conversion. */

  return rectToScreen(screen, rect);
}

static NSScreen*
viewScreen(const View* view)
{
  return view->impl->window ? [view->impl->window screen]
         : [view->impl->wrapperView window]
           ? [[view->impl->wrapperView window] screen]
           : [NSScreen mainScreen];
}

static NSRect
nsRectToPoints(const View* view, const NSRect rect)
{
  const double scaleFactor = [viewScreen(view) backingScaleFactor];

  return NSMakeRect(rect.origin.x / scaleFactor,
                    rect.origin.y / scaleFactor,
                    rect.size.width / scaleFactor,
                    rect.size.height / scaleFactor);
}

static NSRect
nsRectFromPoints(const View* view, const NSRect rect)
{
  const double scaleFactor = [viewScreen(view) backingScaleFactor];

  return NSMakeRect(rect.origin.x * scaleFactor,
                    rect.origin.y * scaleFactor,
                    rect.size.width * scaleFactor,
                    rect.size.height * scaleFactor);
}

static NSPoint
nsPointFromPoints(const View* view, const NSPoint point)
{
  const double scaleFactor = [viewScreen(view) backingScaleFactor];

  return NSMakePoint(point.x * scaleFactor, point.y * scaleFactor);
}

static NSSize
sizePoints(View* view, const u16 width, const u16 height)
{
  const double scaleFactor = [viewScreen(view) backingScaleFactor];

  return NSMakeSize(width / scaleFactor, height / scaleFactor);
}

static ViewStyleFlags
getCurrentViewStyleFlags(View* const view)
{
  const bool isResizing = view->resizing;

  if (!view->impl->window) {
    return (isResizing ? k_view_style_resizing : 0U);
  }

  const NSWindowStyleMask styleMask = [view->impl->window styleMask];

  const bool isFullScreen   = styleMask & NSWindowStyleMaskFullScreen;
  const bool isMiniaturized = [view->impl->window isMiniaturized];
  const bool isZoomed       = [view->impl->window isZoomed];
  const bool isVisible      = [view->impl->window isVisible];

  return (isVisible ? k_view_style_mapped : 0U) |
         (isFullScreen ? k_view_style_fullscreen : 0U) |
         (isMiniaturized ? k_view_style_hidden : 0U) |
         (isZoomed ? (k_view_style_tall | k_view_style_wide) : 0U) |
         (isResizing ? k_view_style_resizing : 0U);
}

static Status
dispatchCurrentChildViewConfiguration(View* const view)
{
  const NSRect framePt = [view->impl->wrapperView frame];
  const NSRect framePx = nsRectFromPoints(view, framePt);

  if (view->stage < ViewStage::Realized) {
    return Status::Success;
  }

  const ConfigureEvent ev = {
    EventType::Configure,
    0U,
    (s16)framePx.origin.x,
    (s16)framePx.origin.y,
    (u16)framePx.size.width,
    (u16)framePx.size.height,
    getCurrentViewStyleFlags(view),
  };

  Event configureEvent;
  configureEvent.configure = ev;

  return DispatchEvent(view, &configureEvent);
}

@implementation PuglWindow {
@public
  View* puglview;
}

- (id)initWithContentRect:(NSRect)contentRect
                styleMask:(NSWindowStyleMask)aStyle
                  backing:(NSBackingStoreType)bufferingType
                    defer:(BOOL)flag
{
  (void)flag;

  NSWindow* result = [super initWithContentRect:contentRect
                                      styleMask:aStyle
                                        backing:bufferingType
                                          defer:NO];

  [result setAcceptsMouseMovedEvents:YES];
  return (PuglWindow*)result;
}

- (Status)dispatchCurrentConfiguration
{
  if (puglview->stage < ViewStage::Realized) {
    return Status::Success;
  }

  const NSRect screenFramePt = [[NSScreen mainScreen] frame];
  const NSRect screenFramePx = nsRectFromPoints(puglview, screenFramePt);
  const NSRect framePt       = [self frame];
  const NSRect contentPt     = [self contentRectForFrameRect:framePt];
  const NSRect contentPx     = nsRectFromPoints(puglview, contentPt);
  const double screenHeight  = screenFramePx.size.height;

  const ConfigureEvent ev = {
    EventType::Configure,
    0U,
    (s16)contentPx.origin.x,
    (s16)(screenHeight - contentPx.origin.y - contentPx.size.height),
    (u16)contentPx.size.width,
    (u16)contentPx.size.height,
    getCurrentViewStyleFlags(puglview),
  };

  Event configureEvent;
  configureEvent.configure = ev;

  return DispatchEvent(puglview, &configureEvent);
}

- (BOOL)canBecomeKeyWindow
{
  return YES;
}

- (BOOL)canBecomeMainWindow
{
  return YES;
}

- (void)setIsVisible:(BOOL)flag
{
  [super setIsVisible:flag];

  if (flag != (puglview->last_configure.style & k_view_style_mapped)) {
    [self dispatchCurrentConfiguration];
  }
}

- (void)setIsZoomed:(BOOL)flag
{
  [super setIsZoomed:flag];

  const bool wasZoomed = (puglview->last_configure.style &
                          (k_view_style_tall | k_view_style_wide));

  if (flag != wasZoomed) {
    [self dispatchCurrentConfiguration];
  }
}

@end

@implementation PuglWrapperView {
@public
  View*                  puglview;
  NSTrackingArea*            trackingArea;
  NSMutableAttributedString* markedText;
  NSMutableDictionary*       userTimers;
  id<NSDraggingInfo>         dragSource;
  NSDragOperation            dragOperation;
  size_t                     dragTypeIndex;
  NSString*                  droppedUriList;
  bool                       reshaped;
}

- (void)dispatchExpose:(NSRect)rect
{
  const double scaleFactor = [[NSScreen mainScreen] backingScaleFactor];

  if (reshaped) {
    if (puglview->impl->window) {
      [puglview->impl->window dispatchCurrentConfiguration];
    } else {
      dispatchCurrentChildViewConfiguration(puglview);
    }
    reshaped = false;
  }

  if (![[puglview->impl->drawView window] isVisible]) {
    return;
  }

  const double viewY = (double)puglview->last_configure.height -
                       ((rect.origin.y + rect.size.height) * scaleFactor);

  const ExposeEvent ev = {
    EventType::Expose,
    0U,
    (s16)(rect.origin.x * scaleFactor),
    (s16)viewY,
    (u16)(rect.size.width * scaleFactor),
    (u16)(rect.size.height * scaleFactor),
  };

  Event exposeEvent;
  exposeEvent.expose = ev;
  DispatchEvent(puglview, &exposeEvent);
}

- (NSSize)intrinsicContentSize
{
  const Area defaultSize = puglview->size_hints[ToInt(SizeHint::Default)];

  return IsValidArea(defaultSize)
           ? sizePoints(puglview, defaultSize.width, defaultSize.height)
           : NSMakeSize(NSViewNoInstrinsicMetric, NSViewNoInstrinsicMetric);
}

- (BOOL)isFlipped
{
  return YES;
}

- (BOOL)acceptsFirstResponder
{
  return YES;
}

- (void)setReshaped
{
  reshaped = true;
}

static uint32_t
getModifiers(const NSEvent* const ev)
{
  const NSEventModifierFlags modifierFlags = [ev modifierFlags];

  return (((modifierFlags & NSShiftKeyMask) ? k_mod_shift : 0) |
          ((modifierFlags & NSControlKeyMask) ? k_mod_ctrl : 0) |
          ((modifierFlags & NSAlternateKeyMask) ? k_mod_alt : 0) |
          ((modifierFlags & NSCommandKeyMask) ? k_mod_super : 0) |
          ((modifierFlags & (1U << 16U)) ? k_mod_caps_lock : 0));
}

static Key
keySymToSpecial(const NSEvent* const ev)
{
  NSString* chars = [ev charactersIgnoringModifiers];
  if ([chars length] == 1) {
    const unichar sym = [chars characterAtIndex:0];
    if (sym >= NSF1FunctionKey && sym <= NSF12FunctionKey) {
      return (Key)(k_key_f1 + (sym - NSF1FunctionKey));
    }

    switch (sym) {
    case NSDeleteCharacter:
      return k_key_backspace;
    case NSDeleteFunctionKey:
      return k_key_delete;
    case NSLeftArrowFunctionKey:
      return k_key_left;
    case NSUpArrowFunctionKey:
      return k_key_up;
    case NSRightArrowFunctionKey:
      return k_key_right;
    case NSDownArrowFunctionKey:
      return k_key_down;
    case NSPageUpFunctionKey:
      return k_key_page_up;
    case NSPageDownFunctionKey:
      return k_key_page_down;
    case NSHomeFunctionKey:
      return k_key_home;
    case NSEndFunctionKey:
      return k_key_end;
    case NSInsertFunctionKey:
      return k_key_insert;
    case NSMenuFunctionKey:
      return k_key_menu;
    case NSScrollLockFunctionKey:
      return k_key_scroll_lock;
    case NSClearLineFunctionKey:
      return k_key_num_lock;
    case NSPrintScreenFunctionKey:
      return k_key_print_screen;
    case NSPauseFunctionKey:
      return k_key_pause;
    }
    // SHIFT, CTRL, ALT, and SUPER are handled in [flagsChanged]
  }

  switch ([ev keyCode]) {
  case 0x41:
    return k_key_pad_decimal;
  case 0x43:
    return k_key_pad_multiply;
  case 0x45:
    return k_key_pad_add;
  case 0x4B:
    return k_key_pad_divide;
  case 0x4C:
    return k_key_pad_enter;
  case 0x4E:
    return k_key_pad_subtract;
  case 0x51:
    return k_key_pad_equal;
  case 0x52:
    return k_key_pad_0;
  case 0x53:
    return k_key_pad_1;
  case 0x54:
    return k_key_pad_2;
  case 0x55:
    return k_key_pad_3;
  case 0x56:
    return k_key_pad_4;
  case 0x57:
    return k_key_pad_5;
  case 0x58:
    return k_key_pad_6;
  case 0x59:
    return k_key_pad_7;
  case 0x5B:
    return k_key_pad_8;
  case 0x5C:
    return k_key_pad_9;
  }

  return k_key_none;
}

- (void)updateTrackingAreas
{
  if (trackingArea != nil) {
    [self removeTrackingArea:trackingArea];
    [trackingArea release];
  }

  const int opts = (NSTrackingMouseEnteredAndExited | NSTrackingMouseMoved |
                    NSTrackingActiveAlways);
  trackingArea   = [[NSTrackingArea alloc] initWithRect:[self bounds]
                                              options:opts
                                                owner:self
                                             userInfo:nil];
  [self addTrackingArea:trackingArea];
  [super updateTrackingAreas];
}

- (NSPoint)eventLocation:(NSEvent*)event
{
  return nsPointFromPoints(
    puglview, [self convertPoint:[event locationInWindow] fromView:nil]);
}

static void
handleCrossing(PuglWrapperView* view, NSEvent* event, const EventType type)
{
  const NSPoint           wloc = [view eventLocation:event];
  const NSPoint           rloc = [NSEvent mouseLocation];
  const CrossingEvent ev   = {
    type,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    getModifiers(event),
    CrossingMode::Normal,
  };

  Event crossingEvent;
  crossingEvent.crossing = ev;
  DispatchEvent(view->puglview, &crossingEvent);
}

- (void)mouseEntered:(NSEvent*)event
{
  handleCrossing(self, event, EventType::PointerIn);
  [puglview->impl->cursor set];
  puglview->impl->mouseTracked = true;
}

- (void)mouseExited:(NSEvent*)event
{
  [[NSCursor arrowCursor] set];
  handleCrossing(self, event, EventType::PointerOut);
  puglview->impl->mouseTracked = false;
}

- (void)cursorUpdate:(NSEvent*)event
{
  (void)event;
  [puglview->impl->cursor set];
}

- (void)mouseMoved:(NSEvent*)event
{
  const NSPoint         wloc = [self eventLocation:event];
  const NSPoint         rloc = [NSEvent mouseLocation];
  const MotionEvent ev   = {
    EventType::Motion,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    getModifiers(event),
  };

  Event motionEvent;
  motionEvent.motion = ev;
  DispatchEvent(puglview, &motionEvent);
}

- (void)mouseDragged:(NSEvent*)event
{
  [self mouseMoved:event];
}

- (void)rightMouseDragged:(NSEvent*)event
{
  [self mouseMoved:event];
}

- (void)otherMouseDragged:(NSEvent*)event
{
  [self mouseMoved:event];
}

- (void)mouseDown:(NSEvent*)event
{
  const NSPoint         wloc = [self eventLocation:event];
  const NSPoint         rloc = [NSEvent mouseLocation];
  const ButtonEvent ev   = {
    EventType::ButtonPress,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    getModifiers(event),
    (uint32_t)[event buttonNumber],
  };

  Event pressEvent;
  pressEvent.button = ev;
  DispatchEvent(puglview, &pressEvent);
}

- (void)mouseUp:(NSEvent*)event
{
  const NSPoint         wloc = [self eventLocation:event];
  const NSPoint         rloc = [NSEvent mouseLocation];
  const ButtonEvent ev   = {
    EventType::ButtonRelease,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    getModifiers(event),
    (uint32_t)[event buttonNumber],
  };

  Event releaseEvent;
  releaseEvent.button = ev;
  DispatchEvent(puglview, &releaseEvent);
}

- (void)rightMouseDown:(NSEvent*)event
{
  [self mouseDown:event];
}

- (void)rightMouseUp:(NSEvent*)event
{
  [self mouseUp:event];
}

- (void)otherMouseDown:(NSEvent*)event
{
  [self mouseDown:event];
}

- (void)otherMouseUp:(NSEvent*)event
{
  [self mouseUp:event];
}

- (void)scrollWheel:(NSEvent*)event
{
  const NSPoint wloc = [self eventLocation:event];
  const NSPoint rloc = [NSEvent mouseLocation];

  double dx = -[event scrollingDeltaX];
  double dy = [event scrollingDeltaY];
  if ([event hasPreciseScrollingDeltas]) {
    dx /= 20.0;
    dy /= 20.0;
  }

  const ScrollDirection dir =
    ((dx == 0.0 && dy > 0.0)
       ? ScrollDirection::Up
       : ((dx == 0.0 && dy < 0.0)
            ? ScrollDirection::Down
            : ((dy == 0.0 && dx > 0.0)
                 ? ScrollDirection::Right
                 : ((dy == 0.0 && dx < 0.0) ? ScrollDirection::Left
                                            : ScrollDirection::Smooth))));

  const ScrollEvent ev = {
    EventType::Scroll,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    getModifiers(event),
    dir,
    dx,
    dy,
  };

  Event scrollEvent;
  scrollEvent.scroll = ev;
  DispatchEvent(puglview, &scrollEvent);
}

- (void)keyDown:(NSEvent*)event
{
  // When the local key-event monitor is active it is the sole path for events
  // the plugin wants (it consumes them before they reach here). Anything that
  // reaches the responder chain is something the plugin did not want, so pass
  // it to the host instead of dispatching/swallowing it here.
  if (puglview->impl->keyboardEventFilter) {
    [super keyDown:event];
    return;
  }

  const NSPoint   wloc  = [self eventLocation:event];
  const NSPoint   rloc  = [NSEvent mouseLocation];
  const Key   spec  = keySymToSpecial(event);
  const NSString* chars = [event charactersIgnoringModifiers];
  const char*     str   = [[chars lowercaseString] UTF8String];
  const uint32_t  code  = (spec ? spec : DecodeUtf8((const uint8_t*)str));

  const KeyEvent ev = {
    EventType::KeyPress,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    FilterMods(getModifiers(event), spec),
    [event keyCode],
    (code != 0xFFFD) ? code : 0,
  };

  Event pressEvent;
  pressEvent.key = ev;
  DispatchEvent(puglview, &pressEvent);

  if (!spec) {
    [self interpretKeyEvents:@[event]];
  }
}

- (void)keyUp:(NSEvent*)event
{
  // Forward to the host while the monitor is active, as in -keyDown:.
  if (puglview->impl->keyboardEventFilter) {
    [super keyUp:event];
    return;
  }

  const NSPoint   wloc  = [self eventLocation:event];
  const NSPoint   rloc  = [NSEvent mouseLocation];
  const Key   spec  = keySymToSpecial(event);
  const NSString* chars = [event charactersIgnoringModifiers];
  const char*     str   = [[chars lowercaseString] UTF8String];
  const uint32_t  code  = (spec ? spec : DecodeUtf8((const uint8_t*)str));

  const KeyEvent ev = {
    EventType::KeyRelease,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    FilterMods(getModifiers(event), spec),
    [event keyCode],
    (code != 0xFFFD) ? code : 0,
  };

  Event releaseEvent;
  releaseEvent.key = ev;
  DispatchEvent(puglview, &releaseEvent);
}

- (BOOL)hasMarkedText
{
  return [markedText length] > 0;
}

- (NSRange)markedRange
{
  return (([markedText length] > 0) ? NSMakeRange(0, [markedText length] - 1)
                                    : NSMakeRange(NSNotFound, 0));
}

- (NSRange)selectedRange
{
  return NSMakeRange(NSNotFound, 0);
}

- (void)setMarkedText:(id)string
        selectedRange:(NSRange)selected
     replacementRange:(NSRange)replacement
{
  (void)selected;
  (void)replacement;
  [markedText release];
  markedText =
    ([(NSObject*)string isKindOfClass:[NSAttributedString class]]
       ? [[NSMutableAttributedString alloc] initWithAttributedString:string]
       : [[NSMutableAttributedString alloc] initWithString:string]);
}

- (void)unmarkText
{
  [[markedText mutableString] setString:@""];
}

- (NSArray*)validAttributesForMarkedText
{
  return @[];
}

- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)range
                                               actualRange:
                                                 (NSRangePointer)actual
{
  (void)range;
  (void)actual;
  return nil;
}

- (NSUInteger)characterIndexForPoint:(NSPoint)point
{
  (void)point;
  return 0;
}

- (NSRect)firstRectForCharacterRange:(NSRange)range
                         actualRange:(NSRangePointer)actual
{
  (void)range;
  (void)actual;

  const NSRect frame = [self bounds];
  return NSMakeRect(frame.origin.x, frame.origin.y, 0.0, 0.0);
}

- (void)doCommandBySelector:(SEL)selector
{
  (void)selector;
}

- (void)insertText:(id)string replacementRange:(NSRange)replacement
{
  (void)replacement;

  NSEvent* const  event = [NSApp currentEvent];
  NSString* const characters =
    ([(NSObject*)string isKindOfClass:[NSAttributedString class]]
       ? [(NSAttributedString*)string string]
       : (NSString*)string);

  const NSPoint wloc = [self eventLocation:event];
  const NSPoint rloc = [NSEvent mouseLocation];
  for (size_t i = 0; i < [characters length]; ++i) {
    const uint32_t code    = [characters characterAtIndex:i];
    char           utf8[8] = {0};
    NSUInteger     len     = 0;

    [characters getBytes:utf8
               maxLength:sizeof(utf8)
              usedLength:&len
                encoding:NSUTF8StringEncoding
                 options:0
                   range:NSMakeRange(i, i + 1)
          remainingRange:nil];

    TextEvent ev = {
      EventType::Text,
      0U,
      [event timestamp],
      wloc.x,
      wloc.y,
      rloc.x,
      [[NSScreen mainScreen] frame].size.height - rloc.y,
      getModifiers(event),
      [event keyCode],
      code,
      { 0, 0, 0, 0, 0, 0, 0, 0 },
    };

    memcpy(ev.string, utf8, len);

    Event textEvent;
    textEvent.text = ev;
    DispatchEvent(puglview, &textEvent);
  }
}

static bool
flagDiffers(const uint32_t lhs, const uint32_t rhs, const uint32_t mask)
{
  return (lhs & mask) != (rhs & mask);
}

- (void)flagsChanged:(NSEvent*)event
{
  const uint32_t mods    = getModifiers(event);
  Key        special = k_key_none;

  const uint16_t keyCode = [event keyCode];
  if (flagDiffers(mods, puglview->impl->mods, k_mod_shift)) {
    special = (keyCode == 0x3C) ? k_key_shift_r : k_key_shift_l;
  } else if (flagDiffers(mods, puglview->impl->mods, k_mod_ctrl)) {
    special = (keyCode == 0x3E) ? k_key_ctrl_r : k_key_ctrl_l;
  } else if (flagDiffers(mods, puglview->impl->mods, k_mod_alt)) {
    special = (keyCode == 0x3D) ? k_key_alt_r : k_key_alt_l;
  } else if (flagDiffers(mods, puglview->impl->mods, k_mod_super)) {
    special = k_key_super_l; // Left and right command are identical
  } else if (flagDiffers(mods, puglview->impl->mods, k_mod_caps_lock)) {
    special = k_key_caps_lock;
  }

  if (special != 0) {
    const NSPoint wloc    = [self eventLocation:event];
    const NSPoint rloc    = [NSEvent mouseLocation];
    const bool    release = [event type] == NSEventTypeKeyUp;

    const KeyEvent ev = {release ? EventType::KeyRelease : EventType::KeyPress,
                             0U,
                             [event timestamp],
                             wloc.x,
                             wloc.y,
                             rloc.x,
                             [[NSScreen mainScreen] frame].size.height - rloc.y,
                             FilterMods(mods, special),
                             [event keyCode],
                             special};

    Event keyEvent;
    keyEvent.key = ev;
    DispatchEvent(puglview, &keyEvent);
  }

  puglview->impl->mods = mods;
}

- (BOOL)preservesContentInLiveResize
{
  return NO;
}

- (void)viewWillStartLiveResize
{
  DispatchSimpleEvent(puglview, EventType::LoopEnter);
}

- (void)viewDidEndLiveResize
{
  DispatchSimpleEvent(puglview, EventType::LoopLeave);
}

- (void)viewWillDraw
{
  DispatchSimpleEvent(puglview, EventType::Update);
  [super viewWillDraw];
}

- (void)timerTick:(NSTimer*)userTimer
{
  const NSNumber*      userInfo = userTimer.userInfo;
  const TimerEvent ev       = {EventType::Timer, 0U, userInfo.unsignedLongValue};

  Event timerEvent;
  timerEvent.timer = ev;
  DispatchEvent(puglview, &timerEvent);
}

@end

@interface PuglWindowDelegate : NSObject<NSWindowDelegate>

- (instancetype)initWithPuglWindow:(PuglWindow*)window;
- (void)beginLiveResize:(NSNotification*)notification;
- (void)endLiveResize:(NSNotification*)notification;

@end

@implementation PuglWindowDelegate {
  PuglWindow* window;
}

- (instancetype)initWithPuglWindow:(PuglWindow*)puglWindow
{
  if ((self = [super init])) {
    window = puglWindow;
  }

  return self;
}

- (void)beginLiveResize:(NSNotification*)notification
{
  (void)notification;

  window->puglview->resizing = true;
  [window dispatchCurrentConfiguration];
}

- (void)endLiveResize:(NSNotification*)notification
{
  (void)notification;

  window->puglview->resizing = false;
  [window dispatchCurrentConfiguration];
}

- (BOOL)windowShouldClose:(id)sender
{
  (void)sender;

  DispatchSimpleEvent(window->puglview, EventType::Close);
  return YES;
}

- (void)windowDidMove:(NSNotification*)notification
{
  (void)notification;

  [window dispatchCurrentConfiguration];
}

- (void)windowDidBecomeKey:(NSNotification*)notification
{
  (void)notification;

  Event ev  = {{EventType::FocusIn, 0U}};
  ev.focus.mode = CrossingMode::Normal;
  DispatchEvent(window->puglview, &ev);
}

- (void)windowDidResignKey:(NSNotification*)notification
{
  (void)notification;

  Event ev  = {{EventType::FocusOut, 0U}};
  ev.focus.mode = CrossingMode::Normal;
  DispatchEvent(window->puglview, &ev);
}

- (void)windowWillStartLiveResize:(NSNotification*)notification
{
  [self beginLiveResize:notification];
}

- (void)windowDidEndLiveResize:(NSNotification*)notification
{
  [self endLiveResize:notification];
}

- (void)windowWillMiniaturize:(NSNotification*)notification
{
  [self beginLiveResize:notification];
}

- (void)windowDidMiniaturize:(NSNotification*)notification
{
  [self endLiveResize:notification];
}

- (void)windowWillDeminiaturize:(NSNotification*)notification
{
  [self beginLiveResize:notification];
}

- (void)windowDidDeminiaturize:(NSNotification*)notification
{
  [self endLiveResize:notification];
}

- (void)windowWillEnterFullScreen:(NSNotification*)notification
{
  [self beginLiveResize:notification];
}

- (void)windowDidEnterFullScreen:(NSNotification*)notification
{
  [self endLiveResize:notification];
}

- (void)windowWillExitFullScreen:(NSNotification*)notification
{
  [self beginLiveResize:notification];
}

- (void)windowDidExitFullScreen:(NSNotification*)notification
{
  [self endLiveResize:notification];
}

@end

WorldInternals*
windowing::InitWorldInternals(WorldType type, WorldFlags)
{
  WorldInternals* impl =
    (WorldInternals*)calloc(1, sizeof(WorldInternals));

  impl->app = [NSApplication sharedApplication];

  if (mach_timebase_info(&impl->timebaseInfo)) {
    return NULL;
  }

  if (type == WorldType::Program) {
    impl->autoreleasePool = [NSAutoreleasePool new];

    [impl->app setActivationPolicy:NSApplicationActivationPolicyRegular];
  }

  return impl;
}

void
windowing::FreeWorldInternals(World* world)
{
  if (world->impl->autoreleasePool) {
    [world->impl->autoreleasePool drain];
  }

  free(world->impl);
}

void*
windowing::GetNativeWorld(World* world)
{
  return world->impl->app;
}

ViewInternals*
windowing::InitViewInternals(World*)
{
  ViewInternals* impl = (ViewInternals*)calloc(1, sizeof(ViewInternals));

  impl->cursor = [NSCursor arrowCursor];

  return impl;
}

static NSLayoutConstraint*
puglConstraint(const id                item,
               const NSLayoutAttribute attribute,
               const NSLayoutRelation  relation,
               const float             constant)
{
  return [NSLayoutConstraint constraintWithItem:item
                                      attribute:attribute
                                      relatedBy:relation
                                         toItem:nil
                                      attribute:NSLayoutAttributeNotAnAttribute
                                     multiplier:1.0
                                       constant:(CGFloat)constant];
}

static Status
updateSizeHint(View* const view, const SizeHint hint)
{
  const u16 width  = view->size_hints[ToInt(hint)].width;
  const u16 height = view->size_hints[ToInt(hint)].height;
  if (!IsValidArea(view->size_hints[ToInt(hint)])) {
    return Status::Failure;
  }

  switch (hint) {
  case SizeHint::Default:
  case SizeHint::Current:
    break;

  case SizeHint::Min:
    [view->impl->window setContentMinSize:sizePoints(view, width, height)];
    break;

  case SizeHint::Max:
    [view->impl->window setContentMaxSize:sizePoints(view, width, height)];
    break;

  case SizeHint::FixedAspect:
    [view->impl->window setContentAspectRatio:sizePoints(view, width, height)];
    break;

  case SizeHint::Count:
    break;
  }

  return Status::Success;
}

static void
updateSizeHints(View* const view)
{
  for (unsigned i = 0U; i < ToInt(SizeHint::Count); ++i) {
    updateSizeHint(view, (SizeHint)i);
  }
}

windowing::Point
windowing::GetAncestorCenter(const View* const view)
{
  const NSScreen* const screen = viewScreen(view);
  const NSRect          boundsPt =
    rectFromScreen(screen, [screen frame]);

  const NSRect    boundsPx = nsRectFromPoints(view, boundsPt);
  const windowing::Point center = {
    (s16)(boundsPx.origin.x + (boundsPx.size.width / 2.0)),
    (s16)(boundsPx.origin.y + (boundsPx.size.height / 2.0))};
  return center;
}

Status
windowing::Realize(View* view)
{
  ViewInternals* impl = view->impl;
  Status     st   = Status::Success;

  // Ensure that we're unrealized
  if (impl->wrapperView) {
    return Status::Failure;
  }

  // Check that the basic required configuration has been done
  if ((st = PreRealize(view)) != Status::Success) {
    return st;
  }

  const NSScreen* const screen      = [NSScreen mainScreen];
  const double          scaleFactor = [screen backingScaleFactor];

  // Get the initial size and position from the defaults or last configuration
  const Area  size = GetInitialSize(view);
  const windowing::Point pos = GetInitialPosition(view, size);

  // Convert frame to points
  const NSRect framePx = NSMakeRect(pos.x, pos.y, size.width, size.height);
  const NSRect framePt = NSMakeRect(framePx.origin.x / scaleFactor,
                                    framePx.origin.y / scaleFactor,
                                    framePx.size.width / scaleFactor,
                                    framePx.size.height / scaleFactor);

  // Create wrapper view to handle input
  impl->wrapperView             = [PuglWrapperView alloc];
  impl->wrapperView->puglview   = view;
  impl->wrapperView->userTimers = [[NSMutableDictionary alloc] init];
  impl->wrapperView->markedText = [[NSMutableAttributedString alloc] init];
  [impl->wrapperView setAutoresizesSubviews:YES];
  [impl->wrapperView initWithFrame:framePt];

  [impl->wrapperView
    addConstraint:puglConstraint(impl->wrapperView,
                                 NSLayoutAttributeWidth,
                                 NSLayoutRelationGreaterThanOrEqual,
                                 view->size_hints[ToInt(SizeHint::Min)].width)];

  [impl->wrapperView
    addConstraint:puglConstraint(impl->wrapperView,
                                 NSLayoutAttributeHeight,
                                 NSLayoutRelationGreaterThanOrEqual,
                                 view->size_hints[ToInt(SizeHint::Min)].height)];

  if (IsValidArea(view->size_hints[ToInt(SizeHint::Max)])) {
    [impl->wrapperView
      addConstraint:puglConstraint(impl->wrapperView,
                                   NSLayoutAttributeWidth,
                                   NSLayoutRelationLessThanOrEqual,
                                   view->size_hints[ToInt(SizeHint::Max)].width)];

    [impl->wrapperView
      addConstraint:puglConstraint(impl->wrapperView,
                                   NSLayoutAttributeHeight,
                                   NSLayoutRelationLessThanOrEqual,
                                   view->size_hints[ToInt(SizeHint::Max)].height)];
  }

  // Create draw view to be rendered to
  if ((st = view->backend->configure(view)) != Status::Success ||
      (st = view->backend->create(view)) != Status::Success) {
    return st;
  }

  // Add draw view to wrapper view
  [impl->wrapperView addSubview:impl->drawView];
  [impl->wrapperView setHidden:NO];
  [impl->drawView setHidden:NO];

  if (view->parent) {
    NSView* pview = (NSView*)view->parent;
    [pview addSubview:impl->wrapperView];
    [impl->drawView setHidden:NO];
    [[impl->drawView window] makeFirstResponder:impl->wrapperView];
  } else {
    unsigned style =
      (NSClosableWindowMask | NSTitledWindowMask | NSMiniaturizableWindowMask);
    if (view->hints[ToInt(ViewHint::Resizable)]) {
      style |= NSResizableWindowMask;
    }

    PuglWindow* window = [[[PuglWindow alloc]
      initWithContentRect:rectToScreen([NSScreen mainScreen], framePt)
                styleMask:style
                  backing:NSBackingStoreBuffered
                    defer:NO] retain];

    window->puglview = view;
    impl->window     = window;
    [window setContentSize:framePt.size];

    const char* const title = view->strings[ToInt(StringHint::WindowTitle)];
    if (title) {
      NSString* titleString =
        [[NSString alloc] initWithBytes:title
                                 length:strlen(title)
                               encoding:NSUTF8StringEncoding];

      [window setTitle:titleString];
    }

    ((NSWindow*)window).delegate =
      [[PuglWindowDelegate alloc] initWithPuglWindow:window];

    // Set window frame
    const NSRect screenPt = rectToScreen(screen, framePt);
    const NSRect winFrame = [impl->window frameRectForContentRect:screenPt];
    [impl->window setFrame:winFrame display:NO];

    // Resize views and move them to (0, 0)
    const NSRect sizePx = {{0, 0}, {framePx.size.width, framePx.size.height}};
    const NSRect sizePt = [impl->drawView convertRectFromBacking:sizePx];
    [impl->wrapperView setFrame:sizePt];
    [impl->drawView setFrame:sizePt];

    updateSizeHints(view);

    [window setContentView:impl->wrapperView];
    [view->world->impl->app activateIgnoringOtherApps:YES];
    [window makeFirstResponder:impl->wrapperView];
    [window makeKeyAndOrderFront:window];
    [impl->window setIsVisible:NO];
  }

  [impl->wrapperView updateTrackingAreas];

  return DispatchSimpleEvent(view, EventType::Realize);
}

Status
windowing::Unrealize(View* const view)
{
  ViewInternals* const impl = view->impl;
  if (!impl || !impl->wrapperView) {
    return Status::Failure;
  }

  DispatchSimpleEvent(view, EventType::Unrealize);

  if (view->backend) {
    view->backend->destroy(view);
  }

  if (impl->wrapperView) {
    [impl->wrapperView removeFromSuperview];
  }

  if (impl->window) {
    [impl->window close];
  }

  if (impl->wrapperView) {
    [impl->wrapperView release];
    impl->wrapperView = NULL;
  }

  if (impl->window) {
    [impl->window release];
    impl->window = NULL;
  }

  memset(&view->last_configure, 0, sizeof(ConfigureEvent));
  return Status::Success;
}

Status
windowing::Show(View* view, const ShowCommand command)
{
  if (!view->impl->wrapperView) {
    const Status st = Realize(view);
    if (st != Status::Success) {
      return st;
    }
  }

  NSWindow* const window = [view->impl->wrapperView window];
  if (![window isVisible]) {
    [window setIsVisible:YES];
    [view->impl->drawView setNeedsDisplay:YES];
  }

  switch (command) {
  case ShowCommand::Passive:
    break;
  case ShowCommand::Raise:
    [window orderFront:view->impl->wrapperView];
    break;
  }

  return Status::Success;
}

Status
windowing::Hide(View* view)
{
  [view->impl->window setIsVisible:NO];
  return Status::Success;
}

void
windowing::FreeViewInternals(View* view)
{
  if (view) {
    if (view->backend) {
      view->backend->destroy(view);
    }

    if (view->impl) {
      if (view->impl->keyEventMonitor) {
        [NSEvent removeMonitor:view->impl->keyEventMonitor];
        [view->impl->keyEventMonitor release];
        view->impl->keyEventMonitor = nil;
      }

      if (view->impl->wrapperView) {
        [view->impl->wrapperView removeFromSuperview];
        view->impl->wrapperView->puglview = NULL;
      }

      if (view->impl->window) {
        [view->impl->window close];
      }

      if (view->impl->wrapperView) {
        [view->impl->wrapperView release];
      }

      if (view->impl->window) {
        [view->impl->window release];
      }

      free(view->impl);
    }
  }
}

// Synthesise EventType::Text events directly from an NSEvent's characters. AppKit's
// normal text-input path is -interpretKeyEvents: (called from -keyDown:), which
// routes through NSTextInputContext and replies via -insertText:. But we handle
// wanted key events inside the local event monitor and consume them, so they
// never reach -keyDown:; we therefore produce the text ourselves. This bypasses
// the input context, so IME composition and dead keys are unsupported.
static void
dispatchMonitoredText(PuglWrapperView* const wrapperView, NSEvent* const event)
{
  // Command-modified keys are shortcuts, not text input.
  if (getModifiers(event) & k_mod_super) {
    return;
  }

  NSString* const characters = [event characters];
  if ([characters length] == 0) {
    return;
  }

  // Skip AppKit's private-use range for function/arrow keys and the DEL control
  // character; these are not text to insert.
  if ([characters length] == 1) {
    const unichar c = [characters characterAtIndex:0];
    if ((c >= NSUpArrowFunctionKey && c <= 0xF8FF) || c == 0x7F) {
      return;
    }
  }

  const NSPoint wloc = [wrapperView eventLocation:event];
  const NSPoint rloc = [NSEvent mouseLocation];
  for (NSUInteger i = 0; i < [characters length]; ++i) {
    const uint32_t code    = [characters characterAtIndex:i];
    char           utf8[8] = {0};
    NSUInteger     len     = 0;

    [characters getBytes:utf8
               maxLength:sizeof(utf8)
              usedLength:&len
                encoding:NSUTF8StringEncoding
                 options:0
                   range:NSMakeRange(i, i + 1)
          remainingRange:nil];

    TextEvent ev = {
      EventType::Text,
      0U,
      [event timestamp],
      wloc.x,
      wloc.y,
      rloc.x,
      [[NSScreen mainScreen] frame].size.height - rloc.y,
      getModifiers(event),
      [event keyCode],
      code,
      { 0, 0, 0, 0, 0, 0, 0, 0 },
    };
    memcpy(ev.string, utf8, len);

    Event textEvent;
    textEvent.text = ev;
    DispatchEvent(wrapperView->puglview, &textEvent);
  }
}

static NSEvent*
handleMonitoredKeyEvent(View* const view, NSEvent* const event)
{
  PuglWrapperView* const        wrapperView = view->impl->wrapperView;
  KeyboardEventFilter const filter      = view->impl->keyboardEventFilter;
  if (!wrapperView || !filter) {
    return event;
  }

  const bool      isDown = ([event type] == NSEventTypeKeyDown);
  const Key   spec   = keySymToSpecial(event);
  const NSString* chars  = [event charactersIgnoringModifiers];
  const char*     str    = [[chars lowercaseString] UTF8String];
  const uint32_t  code   = (spec ? spec : DecodeUtf8((const uint8_t*)str));

  const NSPoint wloc = [wrapperView eventLocation:event];
  const NSPoint rloc = [NSEvent mouseLocation];

  const KeyEvent ev = {
    isDown ? EventType::KeyPress : EventType::KeyRelease,
    0U,
    [event timestamp],
    wloc.x,
    wloc.y,
    rloc.x,
    [[NSScreen mainScreen] frame].size.height - rloc.y,
    FilterMods(getModifiers(event), spec),
    [event keyCode],
    (code != 0xFFFD) ? code : 0,
  };

  // Ask the plugin whether it wants this event. If not, return it so it flows
  // on through the responder chain to the host (transport shortcuts etc.).
  Event keyEvent;
  keyEvent.key = ev;
  if (!filter(view, &keyEvent)) {
    return event;
  }

  DispatchEvent(view, &keyEvent);

  // Only generate text while our window is key, i.e. the user is typing into us
  // rather than into another window in the host process.
  if (isDown && !spec) {
    NSWindow* const window = [wrapperView window];
    if (window && [window isKeyWindow]) {
      dispatchMonitoredText(wrapperView, event);
    }
  }

  return nil; // Consume: the host must not also see this event.
}

Status
windowing::SetWantsAllKeyboardEvents(View*               view,
                              bool                    wantsEvents,
                              KeyboardEventFilter filterFunction)
{
  // Capture keyboard input for a plugin window without stealing it from the
  // host. Two mechanisms combine (technique adapted from CPLUG, link below):
  //
  // 1. Make our view the first responder. This is what causes the host to route
  //    key events to our window at all; without it, in hosts like Logic Pro the
  //    local monitor below never fires because the events never reach us. We do
  //    NOT call makeKeyWindow - that is what steals the host's transport
  //    shortcuts (spacebar play/stop etc.).
  //
  // 2. Install a process-wide local NSEvent monitor. For each key event we
  //    synthesise a Event and ask the filter whether the plugin wants it.
  //    If so we dispatch it to the plugin and consume it (return nil); if not
  //    we return it so it flows on through the responder chain.
  //
  // Because the monitor consumes every event the plugin wants, the only key
  // events reaching -keyDown:/-keyUp: are ones the plugin did not want; those
  // forward to the host (via super) so its shortcuts keep working.
  //
  // https://github.com/Tremus/CPLUG/blob/master/src/cplug_extensions/window_osx.m
  ViewInternals* const impl = view->impl;

  if (impl->keyEventMonitor) {
    [NSEvent removeMonitor:impl->keyEventMonitor];
    [impl->keyEventMonitor release];
    impl->keyEventMonitor = nil;
  }

  NSWindow* const window = [impl->wrapperView window];

  if (!wantsEvents || !filterFunction) {
    impl->keyboardEventFilter = NULL;
    if (window && [window firstResponder] == impl->wrapperView) {
      [window makeFirstResponder:nil];
    }
    return Status::Success;
  }

  impl->keyboardEventFilter = filterFunction;

  if (window && [window firstResponder] != impl->wrapperView) {
    [window makeFirstResponder:impl->wrapperView];
  }

  const NSEventMask mask    = NSEventMaskKeyDown | NSEventMaskKeyUp;
  id                monitor = [NSEvent
    addLocalMonitorForEventsMatchingMask:mask
                                 handler:^NSEvent*(NSEvent* e) {
                                   return handleMonitoredKeyEvent(view, e);
                                 }];

  impl->keyEventMonitor = [monitor retain];
  return Status::Success;
}

Status
windowing::StartTimer(View* view, uintptr_t id, double timeout)
{
  StopTimer(view, id);

  NSNumber* idNumber = [NSNumber numberWithUnsignedLong:id];

  NSTimer* timer = [NSTimer timerWithTimeInterval:timeout
                                           target:view->impl->wrapperView
                                         selector:@selector(timerTick:)
                                         userInfo:idNumber
                                          repeats:YES];

  [[NSRunLoop currentRunLoop] addTimer:timer forMode:NSRunLoopCommonModes];

  view->impl->wrapperView->userTimers[idNumber] = timer;

  return Status::Success;
}

Status
windowing::StopTimer(View* view, uintptr_t id)
{
  NSNumber* idNumber = [NSNumber numberWithUnsignedLong:id];
  NSTimer*  timer    = view->impl->wrapperView->userTimers[idNumber];

  if (timer) {
    [view->impl->wrapperView->userTimers removeObjectForKey:timer];
    [timer invalidate];
    return Status::Success;
  }

  return Status::UnknownError;
}

Status
windowing::SendEvent(View* view, const Event* event)
{
  if (event->type == EventType::Client) {
    Event copiedEvent = *event;

    CFRunLoopObserverRef observer = CFRunLoopObserverCreateWithHandler(
      NULL,
      kCFRunLoopBeforeSources,
      false,
      0,
      ^(CFRunLoopObserverRef ref, CFRunLoopActivity activity) {
        (void)ref;
        (void)activity;
        DispatchEvent(view, &copiedEvent);
      });

    CFRunLoopAddObserver(CFRunLoopGetMain(), observer, kCFRunLoopCommonModes);
    CFRelease(observer);
    return Status::Success;
  }

  if (event->type == EventType::Close) {
    [view->impl->window close];
    return Status::Success;
  }

  return Status::Unsupported;
}

Status
windowing::Update(World* world, const double timeout)
{
  @autoreleasepool {
    if (world->type == WorldType::Program) {
      NSDate* date =
        ((timeout < 0) ? [NSDate distantFuture]
                       : [NSDate dateWithTimeIntervalSinceNow:timeout]);

      for (NSEvent* ev = NULL;
           (ev = [world->impl->app nextEventMatchingMask:NSAnyEventMask
                                               untilDate:date
                                                  inMode:NSDefaultRunLoopMode
                                                 dequeue:YES]);) {
        [world->impl->app sendEvent:ev];

        if (timeout < 0) {
          // Now that we've got an event, mark the date to avoid looping forever
          date = [NSDate date];
        }
      }
    }

    for (size_t i = 0; i < world->num_views; ++i) {
      View* const view = world->views[i];

      if ([[view->impl->drawView window] isVisible]) {
        DispatchSimpleEvent(view, EventType::Update);
      }

      [view->impl->drawView displayIfNeeded];
    }
  }

  return Status::Success;
}

double
windowing::GetTime(const World* world)
{
  const struct mach_timebase_info base   = world->impl->timebaseInfo;
  const double                    rate   = (1.0E9 / base.numer) * base.denom;
  const double                    period = 1.0 / rate;

  return (double)mach_absolute_time() * period;
}

Status
windowing::ObscureView(View* view)
{
  [view->impl->drawView setNeedsDisplay:YES];
  return Status::Success;
}

NativeView
windowing::GetNativeView(View* view)
{
  return (NativeView)view->impl->wrapperView;
}

Status
windowing::ViewStringChanged(View* const      view,
                      const StringHint key,
                      const char* const    value)
{
  if (!view->impl->window) {
    return Status::Success;
  }

  switch (key) {
  case StringHint::ClassName:
    return Status::Unsupported;

  case StringHint::WindowTitle:
    if (view->impl->window) {
      NSString* const titleString =
        [[NSString alloc] initWithBytes:value
                                 length:strlen(value)
                               encoding:NSUTF8StringEncoding];

      [view->impl->window setTitle:titleString];
    }
    break;

  case StringHint::Count:
    break;
  }

  return Status::Success;
}

double
windowing::GetScaleFactor(const View* const view)
{
  return [viewScreen(view) backingScaleFactor];
}

static Status
puglSetWindowSize(View* const view,
                  const unsigned  width,
                  const unsigned  height)
{
  ViewInternals* const impl = view->impl;

  // Set wrapper view size
  const double scaleFactor = [viewScreen(view) backingScaleFactor];
  const CGSize frameSizePt = {width / scaleFactor, height / scaleFactor};
  [impl->wrapperView setFrameSize:frameSizePt];

  // Set draw view size
  const NSRect drawPx = NSMakeRect(0, 0, width, height);
  const NSRect drawPt = [impl->drawView convertRectFromBacking:drawPx];
  [impl->drawView setFrameSize:drawPt.size];

  if (impl->window) {
    const NSRect framePx =
      NSMakeRect(view->last_configure.x, view->last_configure.y, width, height);
    const NSRect framePt  = nsRectToPoints(view, framePx);
    const NSRect screenPt = rectToScreen(viewScreen(view), framePt);

    // Resize window to fit new content rect
    const NSRect winFrame = [impl->window frameRectForContentRect:screenPt];
    [impl->window setFrame:winFrame display:NO];
    [impl->window dispatchCurrentConfiguration];
  }

  // Dispatch new configuration
  return dispatchCurrentChildViewConfiguration(view);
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
                                       : updateSizeHint(view, hint);
}

Status
windowing::Paste(View* const view)
{
  const DataOfferEvent offer = {
    EventType::DataOffer,
    0U,
    GetTime(view->world),
  };

  Event offerEvent;
  offerEvent.offer = offer;
  DispatchEvent(view, &offerEvent);
  return Status::Success;
}

uint32_t
windowing::GetNumClipboardTypes(const View*)
{
  NSPasteboard* const pasteboard = [NSPasteboard generalPasteboard];

  return pasteboard ? (uint32_t)[[pasteboard types] count] : 0;
}

const char*
windowing::GetClipboardType(const View*,
                     const uint32_t  typeIndex)
{
  NSPasteboard* const pasteboard = [NSPasteboard generalPasteboard];
  if (!pasteboard) {
    return NULL;
  }

  const NSArray<NSPasteboardType>* const types = [pasteboard types];
  if (typeIndex >= [types count]) {
    return NULL;
  }

  NSString* const uti      = [types objectAtIndex:typeIndex];
  NSString* const mimeType = mimeTypeForUti(uti);

  // FIXME: lifetime?
  return mimeType ? [mimeType UTF8String] : [uti UTF8String];
}

Status
windowing::AcceptOffer(View* const                 view,
                const DataOfferEvent* const,
                const uint32_t                  typeIndex)
{
  PuglWrapperView* const wrapper    = view->impl->wrapperView;
  NSPasteboard* const    pasteboard = [NSPasteboard generalPasteboard];
  if (!pasteboard) {
    return Status::BadParameter;
  }

  const NSArray<NSPasteboardType>* const types = [pasteboard types];
  if (typeIndex >= [types count]) {
    return Status::BadParameter;
  }

  wrapper->dragOperation = NSDragOperationCopy;
  wrapper->dragTypeIndex = typeIndex;

  const DataEvent data = {
    EventType::Data, 0U, GetTime(view->world), (uint32_t)typeIndex};

  Event dataEvent;
  dataEvent.data = data;
  DispatchEvent(view, &dataEvent);
  return Status::Success;
}

const void*
windowing::GetClipboard(View* const view,
                 const uint32_t  typeIndex,
                 size_t* const   len)
{
  *len = 0;

  NSPasteboard* const pasteboard = [NSPasteboard generalPasteboard];
  if (!pasteboard) {
    return NULL;
  }

  const NSArray<NSPasteboardType>* const types = [pasteboard types];
  if (typeIndex >= [types count]) {
    return NULL;
  }

  NSString* const uti = [types objectAtIndex:typeIndex];
  if ([uti isEqualToString:@"public.file-url"] ||
      [uti isEqualToString:@"com.apple.pasteboard.promised-file-url"]) {
    *len = [view->impl->wrapperView->droppedUriList length];
    return [view->impl->wrapperView->droppedUriList UTF8String];
  }

  const NSData* const data = [pasteboard dataForType:uti];

  *len = [data length];
  return [data bytes];
}

static NSCursor*
extendedCursor(const SEL cursorSelector)
{
  if (cursorSelector && [NSCursor respondsToSelector:cursorSelector]) {
    const id object = [NSCursor performSelector:cursorSelector];
    if ([object isKindOfClass:[NSCursor class]]) {
      return (NSCursor*)object;
    }
  }

  return NULL;
}

static NSCursor*
puglGetNsCursor(const CursorType cursor)
{
  switch (cursor) {
  case CursorType::Arrow:
    return [NSCursor arrowCursor];
  case CursorType::Caret:
    return [NSCursor IBeamCursor];
  case CursorType::Crosshair:
    return [NSCursor crosshairCursor];
  case CursorType::Hand:
    return [NSCursor pointingHandCursor];
  case CursorType::No:
    return [NSCursor operationNotAllowedCursor];
  case CursorType::LeftRight:
    return [NSCursor resizeLeftRightCursor];
  case CursorType::UpDown:
    return [NSCursor resizeUpDownCursor];
  case CursorType::UpLeftDownRight:
    return extendedCursor(@selector(_windowResizeNorthWestSouthEastCursor));
  case CursorType::UpRightDownLeft:
    return extendedCursor(@selector(_windowResizeNorthEastSouthWestCursor));
  case CursorType::AllScroll:
    return [NSCursor closedHandCursor];
  case CursorType::Count:
    break;
  }

  return NULL;
}

Status
windowing::SetCursor(View* view, CursorType cursor)
{
  ViewInternals* const impl = view->impl;
  NSCursor* const      cur  = puglGetNsCursor(cursor);
  if (!cur) {
    return Status::Failure;
  }

  impl->cursor = cur;

  if (impl->mouseTracked) {
    [cur set];
  }

  return Status::Success;
}

Status
windowing::SetClipboard(View*,
                 const char* const type,
                 const void* const data,
                 const size_t      len)
{
  NSPasteboard* const pasteboard = [NSPasteboard generalPasteboard];
  NSString* const     mimeType   = [NSString stringWithUTF8String:type];
  NSString* const     uti        = utiForMimeType(mimeType);
  NSData* const       blob       = [NSData dataWithBytes:data length:len];

  [pasteboard declareTypes:[NSArray arrayWithObjects:uti, nil] owner:nil];

  if ([pasteboard setData:blob forType:uti]) {
    return Status::Success;
  }

  return Status::Failure;
}

// ===== from pugl mac_gl.m =====

// Copyright 2019-2022 David Robillard <d@drobilla.net>
// SPDX-License-Identifier: ISC



#ifndef __MAC_10_10
#  define NSOpenGLProfileVersion4_1Core NSOpenGLProfileVersion3_2Core
#endif

static void
ensureHint(View* const view, const ViewHint hint, const int value)
{
  if (view->hints[ToInt(hint)] == k_hint_dont_care) {
    view->hints[ToInt(hint)] = value;
  }
}

@interface PuglOpenGLView : NSOpenGLView
@end

@implementation PuglOpenGLView {
@public
  View* puglview;
}

- (id)initWithFrame:(NSRect)frame
{
  const bool compat =
    puglview->hints[ToInt(ViewHint::ContextProfile)] == k_hint_opengl_compatibility_profile;

  const unsigned samples = (unsigned)puglview->hints[ToInt(ViewHint::Samples)];
  const int      major   = puglview->hints[ToInt(ViewHint::ContextVersionMajor)];
  const unsigned profile =
    ((compat || major < 3) ? NSOpenGLProfileVersionLegacy
                           : (major >= 4 ? NSOpenGLProfileVersion4_1Core
                                         : NSOpenGLProfileVersion3_2Core));

  // Set attributes to default if they are unset
  // (There is no GLX_DONT_CARE equivalent on MacOS)
  ensureHint(puglview, ViewHint::DepthBits, 0);
  ensureHint(puglview, ViewHint::StencilBits, 0);
  ensureHint(puglview, ViewHint::Samples, 1);
  ensureHint(puglview, ViewHint::SampleBuffers, puglview->hints[ToInt(ViewHint::Samples)] > 0);
  ensureHint(puglview, ViewHint::DoubleBuffer, 1);
  ensureHint(puglview, ViewHint::SwapInterval, 1);

  const unsigned colorSize = (unsigned)(puglview->hints[ToInt(ViewHint::RedBits)] +
                                        puglview->hints[ToInt(ViewHint::BlueBits)] +
                                        puglview->hints[ToInt(ViewHint::GreenBits)] +
                                        puglview->hints[ToInt(ViewHint::AlphaBits)]);

  // clang-format off
  NSOpenGLPixelFormatAttribute pixelAttribs[17] = {
    NSOpenGLPFADoubleBuffer,
    NSOpenGLPFAAccelerated,
    NSOpenGLPFAOpenGLProfile, profile,
    NSOpenGLPFAColorSize,     colorSize,
    NSOpenGLPFADepthSize,     (unsigned)puglview->hints[ToInt(ViewHint::DepthBits)],
    NSOpenGLPFAStencilSize,   (unsigned)puglview->hints[ToInt(ViewHint::StencilBits)],
    NSOpenGLPFAMultisample,   samples ? 1U : 0U,
    NSOpenGLPFASampleBuffers, samples ? 1U : 0U,
    NSOpenGLPFASamples,       samples,
    0};
  // clang-format on

  NSOpenGLPixelFormat* pixelFormat =
    [[NSOpenGLPixelFormat alloc] initWithAttributes:pixelAttribs];

  if (pixelFormat) {
    self = [super initWithFrame:frame pixelFormat:pixelFormat];
    [pixelFormat release];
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

- (void)reshape
{
  PuglWrapperView* wrapper = (PuglWrapperView*)[self superview];

  [super reshape];
  [wrapper setReshaped];
}

- (void)drawRect:(NSRect)rect
{
  PuglWrapperView* wrapper = (PuglWrapperView*)[self superview];
  [wrapper dispatchExpose:rect];
}

@end

static Status
puglMacGlCreate(View* view)
{
  ViewInternals*  impl     = view->impl;
  PuglOpenGLView* drawView = [PuglOpenGLView alloc];

  drawView->puglview = view;
  [drawView initWithFrame:[impl->wrapperView bounds]];
  if (view->hints[ToInt(ViewHint::Resizable)]) {
    [drawView setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
  } else {
    [drawView setAutoresizingMask:NSViewNotSizable];
  }

  impl->drawView = drawView;
  return Status::Success;
}

static void
puglMacGlDestroy(View* view)
{
  PuglOpenGLView* const drawView = (PuglOpenGLView*)view->impl->drawView;

  [drawView removeFromSuperview];
  [drawView release];

  view->impl->drawView = nil;
}

static Status
puglMacGlEnter(View* view, const ExposeEvent*)
{
  PuglOpenGLView* const drawView = (PuglOpenGLView*)view->impl->drawView;
  if (!drawView) {
    return Status::Failure;
  }

  [[drawView openGLContext] makeCurrentContext];
  return Status::Success;
}

static Status
puglMacGlLeave(View* view, const ExposeEvent* expose)
{
  PuglOpenGLView* const drawView = (PuglOpenGLView*)view->impl->drawView;

  if (expose) {
    [[drawView openGLContext] flushBuffer];
  }

  [NSOpenGLContext clearCurrentContext];

  return Status::Success;
}

const Backend*
windowing::GlBackend()
{
  static const Backend backend = {StubConfigure,
                                      puglMacGlCreate,
                                      puglMacGlDestroy,
                                      puglMacGlEnter,
                                      puglMacGlLeave};

  return &backend;
}

// ===== from pugl mac_stub.m =====

// Copyright 2019-2022 David Robillard <d@drobilla.net>
// SPDX-License-Identifier: ISC



#import <Cocoa/Cocoa.h>

@interface PuglStubView : NSView
@end

@implementation PuglStubView {
@public
  View* puglview;
}

- (void)resizeWithOldSuperviewSize:(NSSize)oldSize
{
  PuglWrapperView* wrapper = (PuglWrapperView*)[self superview];

  [super resizeWithOldSuperviewSize:oldSize];
  [wrapper setReshaped];
}

- (void)drawRect:(NSRect)rect
{
  PuglWrapperView* wrapper = (PuglWrapperView*)[self superview];

  [wrapper dispatchExpose:rect];
}

@end

static Status
puglMacStubCreate(View* view)
{
  ViewInternals* impl     = view->impl;
  PuglStubView*  drawView = [PuglStubView alloc];

  drawView->puglview = view;
  [drawView initWithFrame:NSMakeRect(0,
                                     0,
                                     view->last_configure.width,
                                     view->last_configure.height)];

  if (view->hints[ToInt(ViewHint::Resizable)]) {
    [drawView setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
  } else {
    [drawView setAutoresizingMask:NSViewNotSizable];
  }

  impl->drawView = drawView;
  return Status::Success;
}

static void
puglMacStubDestroy(View* view)
{
  PuglStubView* const drawView = (PuglStubView*)view->impl->drawView;

  [drawView removeFromSuperview];
  [drawView release];

  view->impl->drawView = nil;
}

const Backend*
windowing::StubBackend()
{
  static const Backend backend = {StubConfigure,
                                      puglMacStubCreate,
                                      puglMacStubDestroy,
                                      StubEnter,
                                      StubLeave};

  return &backend;
}
