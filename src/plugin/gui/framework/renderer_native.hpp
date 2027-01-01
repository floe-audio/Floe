// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// Our own GPU renderer: Direct3D 11 on Windows, Metal on macOS and Vulkan on Linux. This is what those three
// share. Select it with -Drenderer=native.
//
// - The device and pipelines are shared by every window in the process. Everything else belongs to a window,
// so
//   windows never wait for each other.
// - The calling thread is the host's main thread, so Render() mustn't wait. ReadyForFrame() says when a
// window's
//   previous frame is finished, and frames are skipped until then.

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/misc.hpp"

#include "draw_list.hpp"
#include "renderer.hpp"

// Upper bound for the rare waits that can't be avoided: resizing, closing and screenshots.
constexpr u32 k_max_renderer_wait_ms = 1000;

constexpr f64 k_retry_delay_seconds = 0.25;

constexpr Array k_window_clear_colour {48 / 255.0f, 48 / 255.0f, 48 / 255.0f, 1.0f};

// code is whatever the graphics API gave us.
ErrorCode GraphicsError(char const* debug_msg, s64 code = 0);

struct PixelRegion {
    u32 x, y, w, h;
};

struct NativeRenderer : public Renderer {
    NativeRenderer() : Renderer((TextureHandle)0) {}

    bool ReadyForFrame() final;
    bool FrameWasLost() final;
    ErrorCodeOr<void>
    Render(Span<DrawList*> draw_lists, UiSize window_size, void* native_window, bool wants_next_frame) final;
    Optional<ScreenshotPixels>
    Screenshot(Span<DrawList*> draw_lists, Optional<Rect> region, UiSize window_size, Allocator& arena) final;

    ErrorCodeOr<void> CreateFontTexture(FontAtlas& atlas) final;
    void DestroyFontTexture() final;
    ErrorCodeOr<TextureHandle> CreateTexture(TexturePixels pixels) final;

    // RenderFrame() notices the new size.
    void OnResize(UiSize, void*) final {}

    // Lets go of the device if it's lost, and gets another.
    virtual ErrorCodeOr<void> RecoverDevice() = 0;
    virtual bool DeviceIsLost() const = 0; // Or there isn't one.
    virtual void MarkDeviceLost() = 0; // For tests.

    // Finds out what happened to the previous frame, without waiting. False if that isn't known yet.
    virtual bool CollectPreviousFrame() = 0;
    // Whether RenderFrame() could start without waiting. The previous frame has been collected.
    virtual bool CanStartFrame() = 0;
    virtual ErrorCodeOr<void>
    RenderFrame(Span<DrawList*> draw_lists, UiSize window_size, bool wants_next_frame) = 0;

    // Tightly packed RGBA8. draw_lists are what the last RenderFrame() drew.
    virtual ErrorCodeOr<Span<u8 const>>
    ReadBack(Span<DrawList*> draw_lists, PixelRegion region, Allocator& arena) = 0;

    virtual u32 MaxTextureSize() const = 0; // 0 if there's no device.

    enum class PixelFormat : u8 { R8, Rgba8 };
    // Copies the pixels before returning.
    virtual ErrorCodeOr<TextureHandle>
    CreateGpuTexture(u8 const* pixels, UiSize size, PixelFormat format) = 0;

    bool frame_lost {}; // The last frame never reached the window.
    TimePoint retry_time {}; // After a failure, so that a persistent one isn't retried constantly.
};

// One draw call's worth of the draw lists.
struct DrawBatch {
    ScissorRect scissor;
    TextureHandle texture;
    bool is_image; // Otherwise it uses the font atlas, which has its own shader.
    u32 num_indices;
    u32 first_index;
    u32 first_vertex;
};

struct DrawBatchOptions {
    Span<DrawList*> draw_lists;
    UiSize framebuffer_size;
    Renderer const& renderer;
};

void ForEachDrawBatch(DrawBatchOptions const& options, FunctionRef<void(DrawBatch const&)> function);

struct GeometrySize {
    usize vertices;
    usize indices;
};

GeometrySize GeometrySizeInBytes(Span<DrawList*> draw_lists);

// Indices are relative to the vertices of their own draw list, see DrawBatch::first_vertex.
void WriteGeometry(Span<DrawList*> draw_lists, u8* vertices, u8* indices);

// The shaders' ViewConstants.
f32x2 PixelsToClip(UiSize window_size);

void SwapRedAndBlue(Span<u8> rgba);

// False if this machine should use the OpenGL backend instead.
bool NativeRendererSupported(bool offscreen);

NativeRenderer* CreateNativeRenderer();
