// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// bgfx stores the init display and uses it for every swap chain it creates, for as long as bgfx is
// initialised. It must therefore be owned by the renderer, not borrowed from a window that can close first.
struct BgfxPlatformHandles {
    void* init_window;
    void* display;
    void* redraw_display; // Linux only: a connection just for RequestWindowRedraw.
};

BgfxPlatformHandles CreateBgfxPlatformHandles();
void DestroyBgfxPlatformHandles(BgfxPlatformHandles& handles);

// The window was created on the windowing library's own connection; make sure the server knows about it
// before bgfx's connection creates a surface for it.
void SyncWindowDisplayForBgfx(void* window_display);

// Asks for a window to be redrawn, without waiting for its thread. Can be called from any thread, but not at
// the same time as FinishRedrawRequests.
void RequestWindowRedraw(BgfxPlatformHandles const& handles, void* native_window);

// Call before a window closes, having made sure there will be no more redraw requests for it.
void FinishRedrawRequests(BgfxPlatformHandles const& handles);

// Limits how many finished frames can wait to be displayed, across all windows.
void SetBgfxQueuedFrameLimit(void* graphics_device, u32 num_frames);

// The handle to give bgfx::createFrameBuffer for a window.
void* BgfxSwapChainWindowHandle(void* native_window);
