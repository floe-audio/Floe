// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include <windows.h> // Must be first

//
#include <d3d11.h>
#include <dxgi.h>

#include "base/foundation/foundation.hpp"

#include "renderer_bgfx_init_window.hpp"

BgfxPlatformHandles CreateBgfxPlatformHandles() { return {}; }

void DestroyBgfxPlatformHandles(BgfxPlatformHandles& handles) { handles = {}; }

void SyncWindowDisplayForBgfx(void*) {}

void RequestWindowRedraw(BgfxPlatformHandles const&, void* native_window) {
    InvalidateRect((HWND)native_window, nullptr, FALSE);
}

void FinishRedrawRequests(BgfxPlatformHandles const&) {}

void SetBgfxQueuedFrameLimit(void* graphics_device, u32 num_frames) {
    if (!graphics_device) return;
    IDXGIDevice1* dxgi_device = nullptr;
    if (FAILED(
            ((ID3D11Device*)graphics_device)->QueryInterface(__uuidof(IDXGIDevice1), (void**)&dxgi_device)))
        return;
    dxgi_device->SetMaximumFrameLatency(num_frames);
    dxgi_device->Release();
}

void* BgfxSwapChainWindowHandle(void* native_window) { return native_window; }
