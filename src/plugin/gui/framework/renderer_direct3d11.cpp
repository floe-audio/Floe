// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// The Windows part of our own GPU renderer, see renderer_native.hpp.
//
// The window's swap chain queues at most one frame, and has an object that's signalled when there's room for
// another, which is when the display has taken the previous one. We only draw once it's signalled, so
// Present() has nothing to wait for and there's no need for a thread. It's also when we ask the window for
// the next frame of an animation.

#include <windows.h> // Must be first
//
#include <initializer_list>
//
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <dxgi1_3.h>
//
#include "base/os/undef_windows_macros.h"
//
#include "base/diagnostics/logger.hpp"
#include "base/diagnostics/tracy_wrapped.hpp"
#include "base/foundation/foundation.hpp"
#include "base/os/threading.hpp"

#include "renderer_native.hpp"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
static constexpr u8 k_vertex_dxbc[] = {
#embed "../shaders/generated/VertexMain.dxbc"
};
static constexpr u8 k_image_fragment_dxbc[] = {
#embed "../shaders/generated/ImageFragmentMain.dxbc"
};
static constexpr u8 k_atlas_fragment_dxbc[] = {
#embed "../shaders/generated/AtlasFragmentMain.dxbc"
};
#pragma clang diagnostic pop

constexpr UINT k_swap_chain_flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

template <typename Type>
static void ReleaseAndClear(Type*& object) {
    if (!object) return;
    object->Release();
    object = nullptr;
}

// Shared device
// ============================================================

struct D3d11Device {
    u32 num_users;
    bool lost; // Users should release this and acquire a new device.
    bool is_software;
    ID3D11Device* device;
    ID3D11DeviceContext* context;
    IDXGIFactory2* factory;
    ID3D11InfoQueue* messages; // Only when debugging.
    ID3D11VertexShader* vertex_shader;
    ID3D11PixelShader* image_shader;
    ID3D11PixelShader* atlas_shader;
    ID3D11InputLayout* input_layout;
    ID3D11BlendState* blend;
    ID3D11RasterizerState* rasterizer;
    ID3D11SamplerState* sampler;
};

// Only touched by the main thread, as are all GUIs.
static D3d11Device* g_d3d11_device {};

static ErrorCodeOr<void> Check(D3d11Device& device, HRESULT result, char const* debug_msg) {
    if (SUCCEEDED(result)) return k_success;
    if (result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET ||
        result == DXGI_ERROR_DEVICE_HUNG || result == DXGI_ERROR_DRIVER_INTERNAL_ERROR) {
        device.lost = true;
        if (device.device)
            LogWarning(ModuleName::Gui,
                       "Graphics device removed: 0x{x}",
                       (u32)device.device->GetDeviceRemovedReason());
    }
    return GraphicsError(debug_msg, result);
}

static void LogD3d11Messages(D3d11Device& device) {
    if (!device.messages) return;
    ArenaStartingFixed<4096> scratch {PageAllocator::Instance()};
    for (auto const index : Range(device.messages->GetNumStoredMessages())) {
        SIZE_T size = 0;
        device.messages->GetMessage(index, nullptr, &size);
        auto const storage = scratch.Alloc<u64>((size / sizeof(u64)) + 1);
        auto* message = (D3D11_MESSAGE*)(void*)storage.data;
        if (FAILED(device.messages->GetMessage(index, message, &size))) continue;
        if (message->Severity <= D3D11_MESSAGE_SEVERITY_WARNING)
            LogError(ModuleName::Gui, "Direct3D: {}", FromNullTerminated(message->pDescription));
    }
    device.messages->ClearStoredMessages();
}

static void DestroyD3d11Device(D3d11Device* device) {
    // Swap chains are only really destroyed once their context is flushed.
    if (device->context) {
        device->context->ClearState();
        device->context->Flush();
    }
    LogD3d11Messages(*device);
    ReleaseAndClear(device->sampler);
    ReleaseAndClear(device->rasterizer);
    ReleaseAndClear(device->blend);
    ReleaseAndClear(device->input_layout);
    ReleaseAndClear(device->atlas_shader);
    ReleaseAndClear(device->image_shader);
    ReleaseAndClear(device->vertex_shader);
    ReleaseAndClear(device->messages);
    ReleaseAndClear(device->factory);
    ReleaseAndClear(device->context);
    ReleaseAndClear(device->device);
    delete device;
}

static bool D3d11DebuggingWanted() {
    if constexpr (PRODUCTION_BUILD) return false;
    // Needs Windows' optional 'Graphics Tools' feature.
    ArenaStartingFixed<64> scratch {PageAllocator::Instance()};
    return GetEnvironmentVariable("FLOE_D3D11_DEBUG"_s, scratch).HasValue();
}

static ErrorCodeOr<D3d11Device*> CreateD3d11Device() {
    ZoneScoped;
    auto* device_ptr = new D3d11Device {};
    auto& device = *device_ptr;
    bool success = false;
    DEFER {
        if (!success) DestroyD3d11Device(device_ptr);
    };

    {
        constexpr D3D_FEATURE_LEVEL k_levels[] = {
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0,
        };
        UINT const flags = D3d11DebuggingWanted() ? D3D11_CREATE_DEVICE_DEBUG : 0;
        HRESULT result = E_FAIL;
        // WARP is Windows' software renderer.
        for (auto const type : Array {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
            result = D3D11CreateDevice(nullptr,
                                       type,
                                       nullptr,
                                       flags,
                                       k_levels,
                                       (UINT)ArraySize(k_levels),
                                       D3D11_SDK_VERSION,
                                       &device.device,
                                       nullptr,
                                       &device.context);
            device.is_software = type == D3D_DRIVER_TYPE_WARP;
            if (SUCCEEDED(result)) break;
            LogWarning(ModuleName::Gui, "D3D11CreateDevice failed: 0x{x}", (u32)result);
        }
        TRY(Check(device, result, "create device"));
        if (flags) {
            device.device->QueryInterface(IID_PPV_ARGS(&device.messages));
            LogInfo(ModuleName::Gui, "Direct3D debugging is {}", device.messages ? "on"_s : "unavailable"_s);
        }
    }

    {
        IDXGIDevice* dxgi_device {};
        TRY(Check(device, device.device->QueryInterface(IID_PPV_ARGS(&dxgi_device)), "get DXGI device"));
        DEFER { dxgi_device->Release(); };
        IDXGIAdapter* adapter {};
        TRY(Check(device, dxgi_device->GetAdapter(&adapter), "get adapter"));
        DEFER { adapter->Release(); };
        TRY(Check(device, adapter->GetParent(IID_PPV_ARGS(&device.factory)), "get factory"));
    }

    TRY(Check(device,
              device.device
                  ->CreateVertexShader(k_vertex_dxbc, sizeof(k_vertex_dxbc), nullptr, &device.vertex_shader),
              "create vertex shader"));
    TRY(Check(device,
              device.device->CreatePixelShader(k_image_fragment_dxbc,
                                               sizeof(k_image_fragment_dxbc),
                                               nullptr,
                                               &device.image_shader),
              "create image shader"));
    TRY(Check(device,
              device.device->CreatePixelShader(k_atlas_fragment_dxbc,
                                               sizeof(k_atlas_fragment_dxbc),
                                               nullptr,
                                               &device.atlas_shader),
              "create atlas shader"));

    D3D11_INPUT_ELEMENT_DESC const elements[] = {
        {
            .SemanticName = "POSITION",
            .Format = DXGI_FORMAT_R32G32_FLOAT,
            .AlignedByteOffset = offsetof(DrawVert, pos),
        },
        {
            .SemanticName = "TEXCOORD",
            .Format = DXGI_FORMAT_R32G32_FLOAT,
            .AlignedByteOffset = offsetof(DrawVert, uv),
        },
        {
            .SemanticName = "COLOR",
            .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
            .AlignedByteOffset = offsetof(DrawVert, col),
        },
    };
    TRY(Check(device,
              device.device->CreateInputLayout(elements,
                                               (UINT)ArraySize(elements),
                                               k_vertex_dxbc,
                                               sizeof(k_vertex_dxbc),
                                               &device.input_layout),
              "create input layout"));

    // Alpha accumulates rather than being blended like a colour channel, otherwise drawing something
    // translucent onto the opaque window would make the window itself translucent.
    D3D11_BLEND_DESC blend {};
    blend.RenderTarget[0] = {
        .BlendEnable = TRUE,
        .SrcBlend = D3D11_BLEND_SRC_ALPHA,
        .DestBlend = D3D11_BLEND_INV_SRC_ALPHA,
        .BlendOp = D3D11_BLEND_OP_ADD,
        .SrcBlendAlpha = D3D11_BLEND_ONE,
        .DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA,
        .BlendOpAlpha = D3D11_BLEND_OP_ADD,
        .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL,
    };
    TRY(Check(device, device.device->CreateBlendState(&blend, &device.blend), "create blend state"));

    D3D11_RASTERIZER_DESC const rasterizer {
        .FillMode = D3D11_FILL_SOLID,
        .CullMode = D3D11_CULL_NONE,
        .DepthClipEnable = TRUE,
        .ScissorEnable = TRUE,
    };
    TRY(Check(device,
              device.device->CreateRasterizerState(&rasterizer, &device.rasterizer),
              "create rasterizer state"));

    D3D11_SAMPLER_DESC const sampler {
        .Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
        .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
        .MaxAnisotropy = 1,
        .ComparisonFunc = D3D11_COMPARISON_NEVER,
        .MaxLOD = D3D11_FLOAT32_MAX,
    };
    TRY(Check(device, device.device->CreateSamplerState(&sampler, &device.sampler), "create sampler"));

    success = true;
    return device_ptr;
}

static ErrorCodeOr<D3d11Device*> AcquireD3d11Device() {
    // A lost device stays alive until each of its users has moved on.
    if (!g_d3d11_device || g_d3d11_device->lost) g_d3d11_device = TRY(CreateD3d11Device());
    ++g_d3d11_device->num_users;
    return g_d3d11_device;
}

static void ReleaseD3d11Device(D3d11Device* device) {
    ASSERT(device->num_users);
    if (--device->num_users) return;
    if (g_d3d11_device == device) g_d3d11_device = nullptr;
    DestroyD3d11Device(device);
}

// Renderer
// ============================================================

struct D3d11Texture {
    ID3D11Texture2D* texture;
    ID3D11ShaderResourceView* view;
};

struct D3d11RenderTarget {
    ID3D11Texture2D* texture;
    ID3D11RenderTargetView* view;
};

static void ReleaseRenderTarget(D3d11RenderTarget& target) {
    ReleaseAndClear(target.view);
    ReleaseAndClear(target.texture);
}

struct D3d11Buffer {
    ID3D11Buffer* buffer;
    usize size;
};

struct D3d11Renderer : public NativeRenderer {
    ~D3d11Renderer() override { Deinit(); }

    ErrorCodeOr<void> Init(UiSize size, void* native_window, void*) override {
        ZoneScoped;
        Trace(ModuleName::Gui);
        ASSERT(!device);
        ASSERT(size.width && size.height);

        window = (HWND)native_window;
        window_size = size;
        TRY(RecoverDevice());

        graphics_device_info.size = 0;
        FormatAdvance(graphics_device_info, "Renderer: Direct3D 11\n");
        IDXGIDevice* dxgi_device {};
        if (FAILED(device->device->QueryInterface(IID_PPV_ARGS(&dxgi_device)))) return k_success;
        DEFER { dxgi_device->Release(); };
        IDXGIAdapter* adapter {};
        if (FAILED(dxgi_device->GetAdapter(&adapter))) return k_success;
        DEFER { adapter->Release(); };
        DXGI_ADAPTER_DESC description {};
        if (FAILED(adapter->GetDesc(&description))) return k_success;
        ArenaStartingFixed<256> scratch {PageAllocator::Instance()};
        auto const name = Narrow(scratch, FromNullTerminated(description.Description));
        FormatAdvance(graphics_device_info,
                      "Device: {}{}\nVendor ID: 0x{x}\nDevice ID: 0x{x}\nFeature Level: 0x{x}\n",
                      name ? String {*name} : "unknown"_s,
                      device->is_software ? " (software)"_s : ""_s,
                      description.VendorId,
                      description.DeviceId,
                      (u32)device->device->GetFeatureLevel());
        return k_success;
    }

    void Deinit() override {
        ZoneScoped;
        Trace(ModuleName::Gui);
        if (!device) return;

        DestroyAllTextures();
        DestroyFontTexture();
        ReleaseRenderTarget(target);
        if (frame_latency_wait) {
            SetThreadpoolWait(frame_latency_wait, nullptr, nullptr);
            WaitForThreadpoolWaitCallbacks(frame_latency_wait, TRUE);
            CloseThreadpoolWait(frame_latency_wait);
            frame_latency_wait = {};
        }
        if (frame_latency_object) CloseHandle(frame_latency_object);
        frame_latency_object = {};
        ReleaseAndClear(swap_chain);
        ReleaseAndClear(vertices.buffer);
        ReleaseAndClear(indices.buffer);
        ReleaseAndClear(constants.buffer);
        vertices = {};
        indices = {};
        constants = {};
        // A window can only have one swap chain, and this one still exists until its references in the
        // context have gone too.
        device->context->ClearState();
        device->context->Flush();
        LogD3d11Messages(*device);

        ReleaseD3d11Device(device);
        device = nullptr;
    }

    ErrorCodeOr<void> RecoverDevice() override {
        Deinit();
        auto const outcome = [&]() -> ErrorCodeOr<void> {
            device = TRY(AcquireD3d11Device());
            if (window) TRY(CreateSwapChain());
            return CreateTarget();
        }();
        if (outcome.HasError()) Deinit();
        return outcome;
    }

    bool DeviceIsLost() const override { return !device || device->lost; }
    void MarkDeviceLost() override {
        if (device) device->lost = true;
    }
    u32 MaxTextureSize() const override { return D3D10_REQ_TEXTURE2D_U_OR_V_DIMENSION; }

    bool PacesFrames() override { return window && frame_latency_wait; }

    // Failures are reported by Present(), so there's nothing to find out afterwards.
    bool CollectPreviousFrame() override { return true; }

    // If it can't, the frame latency wait asks for a redraw when it can.
    bool CanStartFrame() override {
        if (!frame_latency_wait || can_start_frame.Load(LoadMemoryOrder::Acquire)) return true;
        // Sequentially consistent, paired with the wait's callback: either we see that a frame can start, or
        // it sees that we want a redraw.
        redraw_wanted.Store(1, StoreMemoryOrder::SequentiallyConsistent);
        if (!can_start_frame.Load(LoadMemoryOrder::SequentiallyConsistent)) return false;
        redraw_wanted.Store(0, StoreMemoryOrder::Relaxed);
        return true;
    }

    ErrorCodeOr<void>
    RenderFrame(Span<DrawList*> draw_lists, UiSize new_window_size, bool wants_next_frame) override {
        if (window_size != new_window_size) {
            window_size = new_window_size;
            ReleaseRenderTarget(target);
        }
        if (!target.view) TRY(CreateTarget());
        // Normally CanStartFrame() has already made sure that there's nothing to wait for.
        if (frame_latency_wait && !WaitIfValueIsExpectedStrong(can_start_frame, 0, k_max_renderer_wait_ms)) {
            frame_lost = true;
            return k_success;
        }

        TRY(DrawTo(target, draw_lists));

        if (!window) {
            device->context->Flush();
            LogD3d11Messages(*device);
            return k_success;
        }

        ZoneScopedN("Present");
        // There shouldn't be anything to wait for, but if there is then we'd rather draw it again later.
        // Without a frame latency wait, waiting for the display could block, so we don't.
        auto const result = swap_chain->Present(frame_latency_wait ? 1 : 0, DXGI_PRESENT_DO_NOT_WAIT);
        if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
            frame_lost = true;
            LogD3d11Messages(*device);
            return k_success;
        }
        auto const outcome = Check(*device, result, "present");
        if (outcome.HasError() || !frame_latency_wait) {
            can_start_frame.Store(1, StoreMemoryOrder::Relaxed);
        } else {
            next_frame_wanted.Store(wants_next_frame, StoreMemoryOrder::Release);
            StartFrameLatencyWait();
        }
        if (result == DXGI_STATUS_OCCLUDED) {
            // It wasn't shown, for instance because the computer is locked.
            frame_lost = true;
            retry_time = TimePoint::Now() + k_retry_delay_seconds;
        }
        LogD3d11Messages(*device);
        return outcome;
    }

    ErrorCodeOr<Span<u8 const>>
    ReadBack(Span<DrawList*> draw_lists, PixelRegion region, Allocator& arena) override {
        // A window's contents are gone once they're presented, so we draw them again.
        auto source = target;
        DEFER {
            if (window) ReleaseRenderTarget(source);
        };
        if (window) {
            source = {};
            source = TRY(CreateOffscreenTarget());
            TRY(DrawTo(source, draw_lists));
        }

        D3D11_TEXTURE2D_DESC const staging_desc {
            .Width = region.w,
            .Height = region.h,
            .MipLevels = 1,
            .ArraySize = 1,
            .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
            .SampleDesc = {.Count = 1},
            .Usage = D3D11_USAGE_STAGING,
            .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
        };
        ID3D11Texture2D* staging {};
        TRY(Check(*device,
                  device->device->CreateTexture2D(&staging_desc, nullptr, &staging),
                  "create staging texture"));
        DEFER { staging->Release(); };
        D3D11_BOX const box {
            .left = region.x,
            .top = region.y,
            .front = 0,
            .right = region.x + region.w,
            .bottom = region.y + region.h,
            .back = 1,
        };
        device->context->CopySubresourceRegion(staging, 0, 0, 0, 0, source.texture, 0, &box);

        D3D11_MAPPED_SUBRESOURCE mapped {};
        TRY(Check(*device, device->context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped), "map staging"));
        auto const row_size = (usize)region.w * 4;
        auto const rgba = arena.Alloc<u8>(row_size * region.h);
        for (auto const row : Range((usize)region.h))
            CopyMemory(rgba.data + (row * row_size),
                       (u8 const*)mapped.pData + (row * mapped.RowPitch),
                       row_size);
        device->context->Unmap(staging, 0);
        return Span<u8 const> {rgba};
    }

    ErrorCodeOr<TextureHandle> CreateGpuTexture(u8 const* pixels, UiSize size, PixelFormat format) override {
        if (!device) return GraphicsError("no graphics device");
        D3D11_TEXTURE2D_DESC const desc {
            .Width = size.width,
            .Height = size.height,
            .MipLevels = 1,
            .ArraySize = 1,
            .Format = ({
                DXGI_FORMAT f {};
                switch (format) {
                    case PixelFormat::R8: f = DXGI_FORMAT_R8_UNORM; break;
                    case PixelFormat::Rgba8: f = DXGI_FORMAT_R8G8B8A8_UNORM; break;
                }
                f;
            }),
            .SampleDesc = {.Count = 1},
            .Usage = D3D11_USAGE_IMMUTABLE,
            .BindFlags = D3D11_BIND_SHADER_RESOURCE,
        };
        D3D11_SUBRESOURCE_DATA const data {
            .pSysMem = pixels,
            .SysMemPitch = (UINT)size.width * (format == PixelFormat::R8 ? 1 : 4),
        };
        D3d11Texture texture {};
        TRY(Check(*device,
                  device->device->CreateTexture2D(&desc, &data, &texture.texture),
                  "create texture"));
        if (auto const outcome =
                Check(*device,
                      device->device->CreateShaderResourceView(texture.texture, nullptr, &texture.view),
                      "create texture view");
            outcome.HasError()) {
            texture.texture->Release();
            return outcome.Error();
        }
        return (TextureHandle)(uintptr) new D3d11Texture {texture};
    }

    void DestroyTexture(TextureHandle& handle) override {
        if (handle == invalid_texture) return;
        auto* texture = (D3d11Texture*)(uintptr)handle;
        ReleaseAndClear(texture->view);
        ReleaseAndClear(texture->texture);
        delete texture;
        handle = invalid_texture;
    }

    ErrorCodeOr<void> CreateSwapChain() {
        ZoneScoped;
        DXGI_SWAP_CHAIN_DESC1 const desc {
            .Width = window_size.width,
            .Height = window_size.height,
            .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
            .SampleDesc = {.Count = 1},
            .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
            .BufferCount = 2,
            .Scaling = DXGI_SCALING_STRETCH,
            .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
            .AlphaMode = DXGI_ALPHA_MODE_IGNORE,
            .Flags = k_swap_chain_flags,
        };
        IDXGISwapChain1* swap_chain_1 {};
        TRY(Check(
            *device,
            device->factory
                ->CreateSwapChainForHwnd(device->device, window, &desc, nullptr, nullptr, &swap_chain_1),
            "create swap chain"));
        DEFER { swap_chain_1->Release(); };
        TRY(Check(*device, swap_chain_1->QueryInterface(IID_PPV_ARGS(&swap_chain)), "get swap chain 2"));

        // Otherwise DXGI takes Alt+Enter for itself.
        device->factory->MakeWindowAssociation(window, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);

        // Wine's built-in Direct3D doesn't support this, in which case frames don't wait for the display.
        if (SUCCEEDED(swap_chain->SetMaximumFrameLatency(1)))
            frame_latency_object = swap_chain->GetFrameLatencyWaitableObject();
        if (frame_latency_object) {
            frame_latency_wait = CreateThreadpoolWait(OnFrameLatencyWaitDone, this, nullptr);
            if (!frame_latency_wait) return GraphicsError("create frame latency wait", (s64)GetLastError());
            StartFrameLatencyWait();
        } else {
            can_start_frame.Store(1, StoreMemoryOrder::Relaxed);
        }
        swap_chain_size = window_size;
        return k_success;
    }

    // Each frame that starts must be followed by a present, which starts the next wait. There's no timeout:
    // a window that can't be seen might not finish its frames until it can, and with DXVK (Direct3D on
    // Vulkan, used with Wine), presenting before then blocks.
    void StartFrameLatencyWait() {
        can_start_frame.Store(0, StoreMemoryOrder::Relaxed);
        SetThreadpoolWait(frame_latency_wait, frame_latency_object, nullptr);
    }

    // Runs on a thread pool thread.
    static void CALLBACK OnFrameLatencyWaitDone(PTP_CALLBACK_INSTANCE,
                                                void* context,
                                                PTP_WAIT,
                                                TP_WAIT_RESULT) {
        auto& renderer = *(D3d11Renderer*)context;
        renderer.can_start_frame.Store(1, StoreMemoryOrder::SequentiallyConsistent);
        WakeWaitingThreads(renderer.can_start_frame, NumWaitingThreads::All);
        // The windowing layer draws when Windows asks it to paint.
        auto const next_frame_wanted = renderer.next_frame_wanted.Exchange(0, RmwMemoryOrder::Acquire);
        if (renderer.redraw_wanted.Exchange(0, RmwMemoryOrder::SequentiallyConsistent) || next_frame_wanted)
            InvalidateRect(renderer.window, nullptr, FALSE);
    }

    ErrorCodeOr<D3d11RenderTarget> CreateOffscreenTarget() {
        D3D11_TEXTURE2D_DESC const desc {
            .Width = window_size.width,
            .Height = window_size.height,
            .MipLevels = 1,
            .ArraySize = 1,
            .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
            .SampleDesc = {.Count = 1},
            .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_RENDER_TARGET,
        };
        ID3D11Texture2D* texture {};
        TRY(Check(*device,
                  device->device->CreateTexture2D(&desc, nullptr, &texture),
                  "create offscreen texture"));
        return CreateTargetView(texture);
    }

    // Takes ownership of the texture.
    ErrorCodeOr<D3d11RenderTarget> CreateTargetView(ID3D11Texture2D* texture) {
        D3d11RenderTarget result {.texture = texture};
        if (auto const outcome = Check(*device,
                                       device->device->CreateRenderTargetView(texture, nullptr, &result.view),
                                       "create render target view");
            outcome.HasError()) {
            ReleaseRenderTarget(result);
            return outcome.Error();
        }
        return result;
    }

    ErrorCodeOr<void> CreateTarget() {
        ZoneScoped;
        ASSERT(!target.texture);
        if (!window) {
            target = TRY(CreateOffscreenTarget());
            return k_success;
        }

        if (swap_chain_size != window_size) {
            // This fails if anything still refers to the old buffers.
            device->context->OMSetRenderTargets(0, nullptr, nullptr);
            TRY(Check(*device,
                      swap_chain->ResizeBuffers(0,
                                                window_size.width,
                                                window_size.height,
                                                DXGI_FORMAT_UNKNOWN,
                                                k_swap_chain_flags),
                      "resize swap chain"));
            swap_chain_size = window_size;
        }
        // With Direct3D 11, buffer 0 is always the one to draw to next.
        ID3D11Texture2D* texture {};
        TRY(Check(*device, swap_chain->GetBuffer(0, IID_PPV_ARGS(&texture)), "get swap chain buffer"));
        target = TRY(CreateTargetView(texture));
        return k_success;
    }

    ErrorCodeOr<u8*> MapForWriting(D3d11Buffer& buffer, usize size, D3D11_BIND_FLAG bind_flag) {
        if (buffer.size < size) {
            ReleaseAndClear(buffer.buffer);
            buffer.size = 0;
            auto const new_size = AlignForward(size + (size / 2), (usize)16);
            D3D11_BUFFER_DESC const desc {
                .ByteWidth = (UINT)new_size,
                .Usage = D3D11_USAGE_DYNAMIC,
                .BindFlags = (UINT)bind_flag,
                .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
            };
            TRY(Check(*device,
                      device->device->CreateBuffer(&desc, nullptr, &buffer.buffer),
                      "create buffer"));
            buffer.size = new_size;
        }
        // Discarding gives us fresh memory if the GPU is still reading the previous contents.
        D3D11_MAPPED_SUBRESOURCE mapped {};
        TRY(Check(*device,
                  device->context->Map(buffer.buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped),
                  "map buffer"));
        return (u8*)mapped.pData;
    }

    ErrorCodeOr<void> DrawTo(D3d11RenderTarget const& to, Span<DrawList*> draw_lists) {
        ZoneScoped;
        auto* context = device->context;

        {
            auto const sizes = GeometrySizeInBytes(draw_lists);
            auto* vertices_data =
                TRY(MapForWriting(vertices, Max(sizes.vertices, 1uz), D3D11_BIND_VERTEX_BUFFER));
            DEFER { context->Unmap(vertices.buffer, 0); };
            auto* indices_data =
                TRY(MapForWriting(indices, Max(sizes.indices, 1uz), D3D11_BIND_INDEX_BUFFER));
            DEFER { context->Unmap(indices.buffer, 0); };
            WriteGeometry(draw_lists, vertices_data, indices_data);
        }
        {
            auto const pixels_to_clip = PixelsToClip(window_size);
            auto* data = TRY(MapForWriting(constants, 16, D3D11_BIND_CONSTANT_BUFFER));
            CopyMemory(data, &pixels_to_clip, sizeof(pixels_to_clip));
            context->Unmap(constants.buffer, 0);
        }

        // The context is shared with other windows, so all of its state is set every time.
        context->ClearState();
        context->ClearRenderTargetView(to.view, k_window_clear_colour.data);
        context->OMSetRenderTargets(1, &to.view, nullptr);
        context->OMSetBlendState(device->blend, nullptr, 0xffffffff);
        context->RSSetState(device->rasterizer);
        D3D11_VIEWPORT const viewport {
            .Width = (f32)window_size.width,
            .Height = (f32)window_size.height,
            .MaxDepth = 1,
        };
        context->RSSetViewports(1, &viewport);
        context->IASetInputLayout(device->input_layout);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        constexpr UINT k_stride = sizeof(DrawVert);
        constexpr UINT k_offset = 0;
        context->IASetVertexBuffers(0, 1, &vertices.buffer, &k_stride, &k_offset);
        context->IASetIndexBuffer(indices.buffer, DXGI_FORMAT_R32_UINT, 0);
        context->VSSetShader(device->vertex_shader, nullptr, 0);
        context->VSSetConstantBuffers(0, 1, &constants.buffer);
        context->PSSetSamplers(0, 1, &device->sampler);

        ID3D11PixelShader* bound_shader {};
        auto bound_texture = invalid_texture;
        ForEachDrawBatch(
            {.draw_lists = draw_lists, .framebuffer_size = window_size, .renderer = *this},
            [&](DrawBatch const& batch) {
                auto* shader = batch.is_image ? device->image_shader : device->atlas_shader;
                if (shader != bound_shader) {
                    context->PSSetShader(shader, nullptr, 0);
                    bound_shader = shader;
                }
                if (batch.texture != bound_texture) {
                    context->PSSetShaderResources(0, 1, &((D3d11Texture const*)(uintptr)batch.texture)->view);
                    bound_texture = batch.texture;
                }
                D3D11_RECT const scissor {
                    .left = batch.scissor.x,
                    .top = batch.scissor.y,
                    .right = batch.scissor.x + batch.scissor.w,
                    .bottom = batch.scissor.y + batch.scissor.h,
                };
                context->RSSetScissorRects(1, &scissor);
                context->DrawIndexed(batch.num_indices, batch.first_index, (INT)batch.first_vertex);
            });
        return k_success;
    }

    D3d11Device* device {};
    HWND window {}; // Null when offscreen.
    UiSize window_size {};

    IDXGISwapChain2* swap_chain {};
    UiSize swap_chain_size {};
    HANDLE frame_latency_object {};
    PTP_WAIT frame_latency_wait {};
    Atomic<u32> can_start_frame {}; // Set by the frame latency wait.
    Atomic<u32> redraw_wanted {}; // The window skipped a frame because it couldn't start.
    Atomic<u32> next_frame_wanted {}; // The window is animating.

    D3d11RenderTarget target {}; // The swap chain's buffer, or our own texture when offscreen.
    D3d11Buffer vertices {};
    D3d11Buffer indices {};
    D3d11Buffer constants {};
};

bool NativeRendererSupported(bool) { return true; }

NativeRenderer* CreateNativeRenderer() { return new D3d11Renderer(); }
