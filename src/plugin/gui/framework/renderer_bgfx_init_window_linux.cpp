// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "base/foundation/foundation.hpp"

//
#include <X11/Xlib.h>

#include "renderer_bgfx_init_window.hpp"

BgfxPlatformHandles CreateBgfxPlatformHandles() {
    auto* display = XOpenDisplay(nullptr);
    if (!display) return {};

    auto const root = RootWindow(display, DefaultScreen(display));
    auto const window = XCreateSimpleWindow(display, root, -100, -100, 1, 1, 0, 0, 0);
    XSelectInput(display, window, StructureNotifyMask);
    XFlush(display);

    return {.init_window = (void*)window, .display = display, .redraw_display = XOpenDisplay(nullptr)};
}

void DestroyBgfxPlatformHandles(BgfxPlatformHandles& handles) {
    if (handles.display) {
        auto* display = (Display*)handles.display;
        if (handles.init_window) XDestroyWindow(display, (::Window)handles.init_window);
        XCloseDisplay(display);
    }
    if (handles.redraw_display) XCloseDisplay((Display*)handles.redraw_display);
    handles = {};
}

void SyncWindowDisplayForBgfx(void* window_display) {
    ASSERT(window_display);
    XSync((Display*)window_display, False);
}

void RequestWindowRedraw(BgfxPlatformHandles const& handles, void* native_window) {
    auto* display = (Display*)handles.redraw_display;
    if (!display) return;
    XEvent event {};
    event.xexpose.type = Expose;
    event.xexpose.display = display;
    event.xexpose.window = (::Window)native_window;
    event.xexpose.width = 1;
    event.xexpose.height = 1;
    XSendEvent(display, event.xexpose.window, False, 0, &event);
    XFlush(display);
}

// Sending an event to a window that no longer exists is an X11 error, which by default exits the process.
void FinishRedrawRequests(BgfxPlatformHandles const& handles) {
    if (handles.redraw_display) XSync((Display*)handles.redraw_display, False);
}

void SetBgfxQueuedFrameLimit(void*, u32) {}

void* BgfxSwapChainWindowHandle(void* native_window) { return native_window; }
