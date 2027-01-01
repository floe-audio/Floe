// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Based on code from dear imgui:
// Copyright (c) 2014-2024 Omar Cornut
// SPDX-License-Identifier: MIT

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/misc.hpp"

struct DrawList;
struct FontAtlas;

struct ImageID {
    bool operator==(ImageID const& other) const = default;
    u64 id;
    UiSize size;
};

constexpr ImageID k_invalid_image_id = {0, {}};

enum class TextureHandle : u64 {};

// Pixels that are handed over to the renderer. The renderer calls release once it's finished with them, even
// if creating the texture fails. This can be after the creating function returns, and on any thread.
struct TexturePixels {
    using ReleaseFunction = void (*)(void* data, void* user_data);
    u8* data;
    UiSize size;
    u16 bytes_per_pixel; // 3 for RGB, 4 for RGBA.
    ReleaseFunction release;
};

// Draws a window's draw lists with the GPU. Floe is a plugin, so a renderer runs on the host's main thread,
// which also runs the host's own GUI and other plugins: it must never wait on the GPU or the display, and
// skips a frame instead. A process can have several Floe windows open at once, and the host can hide any of
// them, so one window must never slow down another. Textures can disappear between frames, for example when
// the window is resized or the graphics device is lost, and the GUI recreates them when it needs them.
struct Renderer {
    Renderer(TextureHandle invalid_texture) : invalid_texture(invalid_texture) {}
    virtual ~Renderer() {}

    // native_window is a windowing::NativeView, or null to draw offscreen.
    virtual ErrorCodeOr<void> Init(UiSize size, void* native_window) = 0;
    virtual void Deinit() = 0;

    // False while the window's previous frame is unfinished, when Render would have to wait for it. Check
    // this before consuming input, so that a skipped frame doesn't lose any and the next one has the latest.
    virtual bool ReadyForFrame() { return true; }

    // True if the last frame never reached the window, in which case it needs drawing again.
    virtual bool FrameWasLost() { return false; }

    virtual void OnResize(UiSize size) = 0;

    // The application must build the font atlas first, and then call this.
    virtual ErrorCodeOr<void> CreateFontTexture(FontAtlas& atlas) = 0;
    virtual void DestroyFontTexture() = 0;

    // Never store a TextureHandle longer than a single frame. It can become invalidated between frames.
    virtual ErrorCodeOr<TextureHandle> CreateTexture(TexturePixels pixels) = 0;
    virtual void DestroyTexture(TextureHandle& id) = 0;

    // wants_next_frame: if PacesFrames(), the renderer asks the window to draw again as soon as the display
    // is ready for another frame.
    virtual ErrorCodeOr<void>
    Render(Span<DrawList*> draw_lists, UiSize window_size, bool wants_next_frame) = 0;

    // Whether Render() can ask for the next frame in time with the display, in which case the application
    // shouldn't use its own timer to animate.
    virtual bool PacesFrames() { return false; }

    struct ScreenshotPixels {
        Span<u8 const> rgb; // tightly packed RGB8, top-left origin
        UiSize size;
    };

    // Capture pixels from the most recently rendered frame. draw_lists must be the ones passed to that
    // Render; backends that can't read back a presented window render them again offscreen. region is in
    // framebuffer pixels (matching window_size used in Render); k_nullopt means the full window. Returns
    // k_nullopt if the backend doesn't support screenshots or if the capture failed (errors are logged
    // internally).
    virtual Optional<ScreenshotPixels>
    Screenshot(Span<DrawList*> draw_lists, Optional<Rect> region, UiSize window_size, Allocator& arena);

    // Texture handles can be invalidated between frames, the application should use this method to check if
    // the ID still has a corresponding texture.
    Optional<TextureHandle> GetTextureFromImage(ImageID id) {
        auto const index = FindIf(textures, [id](IdAndTexture const& i) { return i.id == id; });
        if (!index) return k_nullopt;
        return textures[*index].texture;
    }

    bool ImageIdIsValid(ImageID id) { return GetTextureFromImage(id).HasValue(); }
    bool ImageIdIsValid(Optional<ImageID> id) {
        if (!id) return false;
        return ImageIdIsValid(*id);
    }
    Optional<TextureHandle> GetTextureFromImage(Optional<ImageID> id) {
        if (!id) return k_nullopt;
        return GetTextureFromImage(*id);
    }

    ErrorCodeOr<ImageID> CreateImageID(TexturePixels pixels);

    void DestroyImageID(ImageID& id);

    void DestroyAllTextures();

    TextureHandle const invalid_texture;

    u64 image_id_counter {1};

    struct IdAndTexture {
        ImageID id;
        TextureHandle texture;
    };

    BoundedString<3000> graphics_device_info {};

    TextureHandle font_texture {invalid_texture};

    MallocArrayList<IdAndTexture> textures {};
};

struct ScissorRect {
    bool IsEmpty() const { return w == 0 || h == 0; }
    u16 x, y, w, h;
};

ScissorRect ScissorForClipRect(f32x4 clip_rect, UiSize framebuffer_size);

// Call delete on the result.
Renderer* CreateNewRendererOpenGl();
Renderer* CreateNewRendererDirect3D9();
enum class RendererBackend : u8 { OpenGl, Direct3D9, Native, Count };

// The best backend that this build and this machine support.
RendererBackend ChooseRendererBackend(bool offscreen);
Renderer* CreateNewRenderer(RendererBackend backend);
