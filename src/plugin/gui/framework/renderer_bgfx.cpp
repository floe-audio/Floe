// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// References:
// - BIGG (unlicense): https://github.com/JoshuaBrookover/bigg
// - bgfx imgui (BSD-2-Clause): https://github.com/bkaradzic/bgfx/blob/master/examples/common/imgui/imgui.cpp

#include <bgfx/bgfx.h>
#include <bgfx/embedded_shader.h>

#include "gui/framework/fonts.hpp"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include <bx/math.h>
#pragma clang diagnostic pop

#include "base/diagnostics/debug.hpp"
#include "base/diagnostics/logger.hpp"
#include "base/diagnostics/tracy_wrapped.hpp"
#include "base/foundation/foundation.hpp"

#include "draw_list.hpp"
#include "gui/shaders/fs_draw_list.bin.h"
#include "gui/shaders/fs_draw_list_atlas.bin.h"
#include "gui/shaders/vs_draw_list.bin.h"
#include "renderer.hpp"
#include "renderer_bgfx_init_window.hpp"

static bgfx::EmbeddedShader const g_embedded_shaders[] = {
    BGFX_EMBEDDED_SHADER(fs_draw_list),
    BGFX_EMBEDDED_SHADER(fs_draw_list_atlas),
    BGFX_EMBEDDED_SHADER(vs_draw_list),
    BGFX_EMBEDDED_SHADER_END(),
};

static constexpr ErrorCodeCategory k_bgfx_error_category = {
    .category_id = "BGFX",
    .message = [](Writer& writer, ErrorCode) -> ErrorCodeOr<void> {
        return writer.WriteChars("bgfx error"_s);
    },
};

static ErrorCode Error(char const* debug_msg) { return ErrorCode(k_bgfx_error_category, 0, debug_msg); }

struct Callback : public bgfx::CallbackI {
    virtual ~Callback() = default;

    virtual void fatal(char const* filePath, u16 line, bgfx::Fatal::Enum code, char const* str) override {
        LogError(ModuleName::Bgfx,
                 "Fatal BGFX error {}, {}. {} ({})",
                 EnumToString(code),
                 str,
                 filePath,
                 line);

        if (bgfx::Fatal::DebugCheck == code)
            __builtin_debugtrap();
        else
            Panic("BGFX fatal error");
    }

    virtual void traceVargs(char const* filepath, u16 line, char const* format, va_list args) override {
        InlineSprintfBuffer buffer;
        buffer.AppendV(format, args);
        if (buffer.AsString().size && EndsWith(buffer.AsString(), '\n')) buffer.size_remaining++;
        LogDebug(ModuleName::Bgfx,
                 "{} ({}): {}",
                 path::Filename(FromNullTerminated(filepath)),
                 line,
                 buffer.AsString());
    }

    virtual void profilerBegin(char const*, u32, char const*, u16) override {}
    virtual void profilerBeginLiteral(char const*, u32, char const*, u16) override {}
    virtual void profilerEnd() override {}

    virtual u32 cacheReadSize(u64) override { return 0; }
    virtual bool cacheRead(u64, void*, u32) override { return false; }
    virtual void cacheWrite(u64, void const*, u32) override {}

    virtual void screenShot(char const* _filePath,
                            u32 _width,
                            u32 _height,
                            u32 _pitch,
                            void const* _data,
                            u32 _size,
                            bool _yflip) override {
        BX_UNUSED(_filePath, _width, _height, _pitch, _data, _size, _yflip);
        TODO();
    }

    virtual void captureBegin(u32, u32, u32, bgfx::TextureFormat::Enum, bool) override {}

    virtual void captureEnd() override {}
    virtual void captureFrame(void const*, u32) override {}
};

constexpr u32 k_reset_flags = BGFX_RESET_VSYNC;

struct SharedRendererState {
    ErrorCodeOr<void> Acquire(bool offscreen) {
        if (num_users) {
            if (windowless && !offscreen) return Error("bgfx was started without a display");
            ++num_users;
            return k_success;
        }

        bool success = false;

        {
            bx::setAssertHandler(
                [](bx::Location const& location, uint32_t skip, char const* format, va_list args) -> bool {
                    InlineSprintfBuffer buffer;
                    buffer.AppendV(format, args);
                    StdPrintF(StdStream::Err,
                              "{} ({}): {}\n",
                              location.filePath,
                              location.line,
                              buffer.AsString());

                    Array<char, 2000> stacktrace_storage;
                    FixedWriter stacktrace {
                        stacktrace_storage.Items().SubSpan(0, stacktrace_storage.size - 1)};
                    auto _ = WriteCurrentStacktrace(stacktrace.writer,
                                                    {.ansi_colours = true},
                                                    StacktraceFrames {skip});
                    stacktrace_storage[stacktrace.writer.buffer_used] = '\0';

                    Panic(stacktrace_storage.data,
                          {
                              .file = location.filePath,
                              .line = (int)location.line,
                          });
                });

            platform_handles = CreateBgfxPlatformHandles();
            // Offscreen rendering only draws into textures, so it can do without a display: given no window,
            // bgfx starts without swap chain support.
            if constexpr (IS_LINUX) {
                if (!platform_handles.display && !offscreen)
                    return Error("failed to open X11 display for bgfx");
                windowless = !platform_handles.display;
            }

            bgfx::Init cfg {};

            cfg.platformData.nwh = platform_handles.init_window;
            cfg.platformData.ndt = platform_handles.display;
            cfg.platformData.type = bgfx::NativeWindowHandleType::Default;

            if constexpr (FLOE_BGFX_API_VULKAN) cfg.type = bgfx::RendererType::Vulkan;
            if constexpr (FLOE_BGFX_API_DIRECT3D11) cfg.type = bgfx::RendererType::Direct3D11;
            if constexpr (FLOE_BGFX_API_METAL) cfg.type = bgfx::RendererType::Metal;
            if (cfg.type == bgfx::RendererType::Count) PanicIfReached();

            cfg.resolution.numBackBuffers = 1;
            cfg.resolution.width = FLOE_BGFX_API_METAL ? 1 : 0;
            cfg.resolution.height = FLOE_BGFX_API_METAL ? 1 : 0;
            cfg.resolution.reset = k_reset_flags;
            cfg.callback = &callbacks;
            cfg.limits.maxTransientIbSize = 4 << 20;

            if (!bgfx::init(cfg)) {
                DestroyBgfxPlatformHandles(platform_handles);
                return Error("bgfx::init failed");
            }
        }
        DEFER {
            if (!success) {
                bgfx::shutdown();
                DestroyBgfxPlatformHandles(platform_handles);
            }
        };

        // bgfx falls back to a renderer that draws nothing when it can't start the one we asked for.
        if (bgfx::getRendererType() == bgfx::RendererType::Noop) {
            if constexpr (FLOE_BGFX_API_VULKAN)
                return Error("no usable Vulkan driver was found (with no GPU, Mesa's lavapipe is one)");
            return Error("no usable graphics driver was found");
        }

        static_assert(offsetof(DrawVert, pos) == 0);
        static_assert(offsetof(DrawVert, uv) == 8);
        static_assert(offsetof(DrawVert, col) == 16);
        vertex_layout.begin()
            .add(bgfx::Attrib::Position, 2, bgfx::AttribType::Float) // f32x2 pos, offset 0
            .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float) // f32x2 uv, offset 8
            .add(bgfx::Attrib::Color0, 4, bgfx::AttribType::Uint8, true) // u32 col, offset 16
            .end();

        LogDebug(ModuleName::Bgfx,
                 "DrawVert size: {}, vertex_layout stride: {}",
                 sizeof(DrawVert),
                 vertex_layout.getStride());

        ASSERT_EQ(vertex_layout.getStride(), sizeof(DrawVert));

        texture_uniform = bgfx::createUniform("s_tex", bgfx::UniformType::Sampler);
        if (!bgfx::isValid(texture_uniform)) return Error("failed to create texture uniform");
        DEFER {
            if (!success) {
                bgfx::destroy(texture_uniform);
                texture_uniform = BGFX_INVALID_HANDLE;
            }
        };

        auto const type = bgfx::getRendererType();

        auto const vs = bgfx::createEmbeddedShader(g_embedded_shaders, type, "vs_draw_list");
        if (!bgfx::isValid(vs)) return Error("failed to create vertex shader");
        DEFER {
            if (!success) bgfx::destroy(vs);
        };

        auto const fs = bgfx::createEmbeddedShader(g_embedded_shaders, type, "fs_draw_list");
        if (!bgfx::isValid(fs)) return Error("failed to create fragment shader");
        DEFER {
            if (!success) bgfx::destroy(fs);
        };

        auto const fs_atlas = bgfx::createEmbeddedShader(g_embedded_shaders, type, "fs_draw_list_atlas");
        if (!bgfx::isValid(fs_atlas)) return Error("failed to create atlas fragment shader");
        DEFER {
            if (!success) bgfx::destroy(fs_atlas);
        };

        // The vertex shader is shared, so the programs don't take ownership of their shaders.
        shader_program = bgfx::createProgram(vs, fs, false);
        if (!bgfx::isValid(shader_program)) return Error("failed to create shader program");
        DEFER {
            if (!success) {
                bgfx::destroy(shader_program);
                shader_program = BGFX_INVALID_HANDLE;
            }
        };

        atlas_shader_program = bgfx::createProgram(vs, fs_atlas, false);
        if (!bgfx::isValid(atlas_shader_program)) return Error("failed to create atlas shader program");

        // Programs keep their own references to the shaders.
        bgfx::destroy(vs);
        bgfx::destroy(fs);
        bgfx::destroy(fs_atlas);

        ASSERT(windowless || (bgfx::getCaps()->supported & BGFX_CAPS_SWAP_CHAIN));
        ASSERT(bgfx::getCaps()->supported & BGFX_CAPS_INDEX32);

        num_users = 1;
        success = true;
        return k_success;
    }

    void Release() {
        ASSERT(num_users);
        if (--num_users) return;

        if (bgfx::isValid(texture_uniform)) {
            bgfx::destroy(texture_uniform);
            texture_uniform = BGFX_INVALID_HANDLE;
        }

        if (bgfx::isValid(shader_program)) {
            bgfx::destroy(shader_program);
            shader_program = BGFX_INVALID_HANDLE;
        }

        if (bgfx::isValid(atlas_shader_program)) {
            bgfx::destroy(atlas_shader_program);
            atlas_shader_program = BGFX_INVALID_HANDLE;
        }

        bgfx::shutdown();
        DestroyBgfxPlatformHandles(platform_handles);
    }

    u32 num_users {};
    bool windowless {};
    BgfxPlatformHandles platform_handles {};
    Callback callbacks {};

    bgfx::VertexLayout vertex_layout {};
    bgfx::UniformHandle texture_uniform = BGFX_INVALID_HANDLE;
    bgfx::ProgramHandle shader_program = BGFX_INVALID_HANDLE; // RGBA images.
    bgfx::ProgramHandle atlas_shader_program = BGFX_INVALID_HANDLE; // Single-channel font atlas.
};

[[clang::no_destroy]] SharedRendererState g_shared_renderer {};

struct ScissorRect {
    bool IsEmpty() const { return w == 0 || h == 0; }
    u16 x, y, w, h;
};

// Layout rounds rects to the nearest pixel, so we do too.
static ScissorRect ScissorForClipRect(f32x4 clip_rect, UiSize window_size) {
    auto const to_pixel = [](f32 v, u16 max) { return (u16)Clamp(Round(v), 0.0f, (f32)max); };
    auto const left = to_pixel(clip_rect.x, window_size.width);
    auto const top = to_pixel(clip_rect.y, window_size.height);
    auto const right = Max(left, to_pixel(clip_rect.z, window_size.width));
    auto const bottom = Max(top, to_pixel(clip_rect.w, window_size.height));
    return {.x = left, .y = top, .w = (u16)(right - left), .h = (u16)(bottom - top)};
}

struct BgfxRenderer : public Renderer {
    BgfxRenderer() : Renderer((TextureHandle)BGFX_INVALID_HANDLE) {}

    ~BgfxRenderer() override { Deinit(); }

    ErrorCodeOr<void> Init(UiSize size, void* native_window, void* native_display) override {
        ZoneScoped;
        Trace(ModuleName::Bgfx);

        offscreen = native_window == nullptr;

        TRY(g_shared_renderer.Acquire(offscreen));
        acquired_shared_renderer = true;

        if (!offscreen) SyncWindowDisplayForBgfx(native_display);

        ASSERT(!bgfx::isValid(window_framebuffer));
        ASSERT(size.width > 0 && size.height > 0);

        LogDebug(ModuleName::Bgfx,
                 "Creating framebuffer for window: {}x{}, nwh={}",
                 size.width,
                 size.height,
                 native_window);

        window_framebuffer = CreateFramebuffer(native_window, size);

        if (!bgfx::isValid(window_framebuffer)) return Error("failed to create window framebuffer");

        last_window_size = size;

        {
            auto const caps = bgfx::getCaps();
            graphics_device_info.size = 0;
            FormatAdvance(graphics_device_info, "Renderer: {}\n", EnumToString(bgfx::getRendererType()));
            FormatAdvance(graphics_device_info, "Vendor ID: 0x{x}\n", caps->vendorId);
            FormatAdvance(graphics_device_info, "Device ID: 0x{x}\n", caps->deviceId);
            FormatAdvance(graphics_device_info, "Max Texture Size: {}\n", caps->limits.maxTextureSize);
        }

        return k_success;
    }

    void Deinit() override {
        ZoneScoped;
        Trace(ModuleName::Bgfx);

        if (!acquired_shared_renderer) return;

        DestroyAllTextures();
        DestroyFontTexture();

        if (bgfx::isValid(window_framebuffer)) {
            LogDebug(ModuleName::Bgfx, "Destroying framebuffer");

            bgfx::destroy(window_framebuffer);
            window_framebuffer.idx = bgfx::kInvalidHandle;

            bgfx::frame();
            bgfx::frame();

            LogDebug(ModuleName::Bgfx, "Framebuffer destroyed and flushed");
        }

        g_shared_renderer.Release();
        acquired_shared_renderer = false;
    }

    // Elsewhere the backbuffer is the hidden 1x1 init window; the real window's framebuffer is recreated in
    // Render.
    void OnResize(UiSize size, void*) override {
        if constexpr (IS_MACOS) bgfx::reset(size.width, size.height, k_reset_flags);
    }

    ErrorCodeOr<void> CreateFontTexture(FontAtlas& atlas) override {
        ZoneScoped;
        Trace(ModuleName::Bgfx);
        ASSERT(font_texture == invalid_texture);
        ASSERT(atlas.fonts.size > 0);

        // Single-channel: the atlas shader treats it as coverage.
        unsigned char* pixels = nullptr;
        int width = 0;
        int height = 0;
        atlas.GetTexDataAsAlpha8(&pixels, &width, &height);
        ASSERT(pixels != nullptr);

        LogDebug(ModuleName::Bgfx, "Creating font texture: {}x{}", width, height);

        if (auto const max_size = (int)bgfx::getCaps()->limits.maxTextureSize;
            width > max_size || height > max_size)
            return Error("font texture is larger than the GPU supports");

        auto const tex = bgfx::createTexture2D((u16)width,
                                               (u16)height,
                                               false,
                                               1,
                                               bgfx::TextureFormat::R8,
                                               BGFX_SAMPLER_UVW_CLAMP,
                                               bgfx::copy(pixels, (u32)(width * height)));

        if (!bgfx::isValid(tex)) return Error("failed to create font texture");

        font_texture = (TextureHandle)tex.idx;

        atlas.ClearTexData();

        LogDebug(ModuleName::Bgfx, "Font texture created successfully");
        return k_success;
    }

    void DestroyFontTexture() override {
        ZoneScoped;
        Trace(ModuleName::Bgfx);

        if (font_texture != invalid_texture) {
            bgfx::TextureHandle const tex {CheckedCast<u16>(font_texture)};
            bgfx::destroy(tex);
            font_texture = invalid_texture;
            LogDebug(ModuleName::Bgfx, "Font texture destroyed");
        }
    }

    ErrorCodeOr<TextureHandle> CreateTexture(TexturePixels pixels) override {
        ZoneScoped;
        auto const [data, size, bytes_per_pixel, release] = pixels;
        Trace(ModuleName::Bgfx);
        ASSERT(bytes_per_pixel == 3 || bytes_per_pixel == 4);
        ASSERT(size.width && size.height);

        auto const format = (bytes_per_pixel == 4) ? bgfx::TextureFormat::RGBA8 : bgfx::TextureFormat::RGB8;

        LogDebug(ModuleName::Bgfx,
                 "Creating texture: {}x{}, bpp={}, format={}",
                 size.width,
                 size.height,
                 bytes_per_pixel,
                 format);

        auto const tex = bgfx::createTexture2D(
            size.width,
            size.height,
            false,
            1,
            format,
            BGFX_SAMPLER_UVW_CLAMP,
            bgfx::makeRef(data, (u32)size.width * size.height * bytes_per_pixel, release));

        if (!bgfx::isValid(tex)) return Error("failed to create texture");
        return TextureHandle {tex.idx};
    }

    void DestroyTexture(TextureHandle& handle) override {
        ZoneScoped;
        Trace(ModuleName::Bgfx);

        bgfx::TextureHandle const tex {CheckedCast<u16>(handle)};
        if (bgfx::isValid(tex)) bgfx::destroy(tex);
        handle = BGFX_INVALID_HANDLE;
    }

    ErrorCodeOr<void> Render(Span<DrawList*> draw_lists, UiSize window_size, void* native_window) override {
        ZoneScoped;
        Trace(ModuleName::Bgfx);

        if (draw_lists.size == 0) return k_success;

        LogDebug(ModuleName::Bgfx,
                 "Render called: window={}x{}, draw_lists={}",
                 window_size.width,
                 window_size.height,
                 draw_lists.size);

        bool const size_changed = last_window_size != window_size;
        bool const needs_recreation = size_changed || !bgfx::isValid(window_framebuffer);

        if (needs_recreation) {
            LogDebug(ModuleName::Bgfx,
                     "Recreating framebuffer: size_changed={}, invalid={}, {}x{} -> {}x{}",
                     size_changed,
                     !bgfx::isValid(window_framebuffer),
                     last_window_size.width,
                     last_window_size.height,
                     window_size.width,
                     window_size.height);

            if (bgfx::isValid(window_framebuffer)) {
                bgfx::destroy(window_framebuffer);
                window_framebuffer.idx = bgfx::kInvalidHandle;
            }

            bgfx::frame();

            window_framebuffer = CreateFramebuffer(native_window, window_size);
            if (!bgfx::isValid(window_framebuffer)) return Error("failed to create window framebuffer");

            last_window_size = window_size;
        }

        bgfx::setViewName(k_view_id, "Floe GUI");
        SubmitDrawLists(k_view_id, window_framebuffer, draw_lists, window_size);

        // Present frame
        bgfx::frame();

        return k_success;
    }

    Optional<ScreenshotPixels> Screenshot(Span<DrawList*> draw_lists,
                                          Optional<Rect> region,
                                          UiSize window_size,
                                          Allocator& arena) override {
        ZoneScoped;
        if (!bgfx::isValid(window_framebuffer)) return k_nullopt;
        ASSERT(window_size == last_window_size);

        auto const caps = bgfx::getCaps();
        ASSERT(!caps->originBottomLeft);
        if (!(caps->supported & BGFX_CAPS_TEXTURE_BLIT) || !(caps->supported & BGFX_CAPS_TEXTURE_READ_BACK)) {
            LogError(ModuleName::Bgfx, "Screenshot needs texture blit and read-back support");
            return k_nullopt;
        }

        int x = 0;
        int y = 0;
        int w = window_size.width;
        int h = window_size.height;
        if (region) {
            x = Max(0, (int)region->x);
            y = Max(0, (int)region->y);
            w = Min((int)region->w, (int)window_size.width - x);
            h = Min((int)region->h, (int)window_size.height - y);
        }
        if (w <= 0 || h <= 0) return k_nullopt;

        auto const read_back_texture = bgfx::createTexture2D((u16)w,
                                                             (u16)h,
                                                             false,
                                                             1,
                                                             bgfx::TextureFormat::RGBA8,
                                                             BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
        if (!bgfx::isValid(read_back_texture)) {
            LogError(ModuleName::Bgfx, "Failed to create screenshot read-back texture");
            return k_nullopt;
        }
        DEFER { bgfx::destroy(read_back_texture); };

        // A window framebuffer is a swap chain which can't be read back, so we render the same draw lists
        // again into a texture. Offscreen, the rendered contents persist in the framebuffer texture because
        // the GUI view isn't touched again until the next Render.
        auto const source_framebuffer = ({
            bgfx::FrameBufferHandle fb = window_framebuffer;
            if (!offscreen) {
                fb = CreateFramebuffer(nullptr, window_size);
                if (!bgfx::isValid(fb)) {
                    LogError(ModuleName::Bgfx, "Failed to create screenshot framebuffer");
                    return k_nullopt;
                }
                bgfx::setViewName(k_screenshot_view_id, "Floe GUI Screenshot");
                SubmitDrawLists(k_screenshot_view_id, fb, draw_lists, window_size);
            }
            fb;
        });
        DEFER {
            if (offscreen) return;
            bgfx::setViewFrameBuffer(k_screenshot_view_id, BGFX_INVALID_HANDLE);
            bgfx::destroy(source_framebuffer);
        };

        bgfx::blit(k_blit_view_id,
                   read_back_texture,
                   0,
                   0,
                   bgfx::getTexture(source_framebuffer),
                   (u16)x,
                   (u16)y,
                   (u16)w,
                   (u16)h);

        auto const rgba = arena.Alloc<u8>((usize)w * (usize)h * 4);
        auto const ready_frame = bgfx::readTexture(read_back_texture, rgba.data);
        while (bgfx::frame() < ready_frame) {
        }

        auto const rgb = arena.Alloc<u8>((usize)w * (usize)h * 3);
        for (auto const pixel_index : Range((usize)w * (usize)h)) {
            rgb[(pixel_index * 3) + 0] = rgba[(pixel_index * 4) + 0];
            rgb[(pixel_index * 3) + 1] = rgba[(pixel_index * 4) + 1];
            rgb[(pixel_index * 3) + 2] = rgba[(pixel_index * 4) + 2];
        }

        return ScreenshotPixels {
            .rgb = rgb,
            .size = {(u16)w, (u16)h},
        };
    }

    void SubmitDrawLists(bgfx::ViewId view_id,
                         bgfx::FrameBufferHandle framebuffer,
                         Span<DrawList*> draw_lists,
                         UiSize window_size) {
        // Setup view
        bgfx::setViewMode(view_id, bgfx::ViewMode::Sequential);
        bgfx::setViewFrameBuffer(view_id, framebuffer);
        bgfx::setViewClear(view_id, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0x303030ff, 1.0f, 0);

        // Setup orthographic projection matrix to transform from pixel coordinates to clip space
        auto const caps = bgfx::getCaps();
        f32 ortho[16];
        bx::mtxOrtho(ortho,
                     0.0f,
                     (f32)window_size.width,
                     (f32)window_size.height,
                     0.0f,
                     0.0f,
                     1000.0f,
                     0.0f,
                     caps->homogeneousDepth);
        bgfx::setViewTransform(view_id, nullptr, ortho);
        bgfx::setViewRect(view_id, 0, 0, window_size.width, window_size.height);

        for (auto const* draw_list : draw_lists) {
            if (draw_list->vtx_buffer.size == 0 || draw_list->idx_buffer.size == 0) continue;

            auto const num_vertices = (u32)draw_list->vtx_buffer.size;
            auto const num_indices = (u32)draw_list->idx_buffer.size;

            if (!bgfx::getAvailTransientVertexBuffer(num_vertices, g_shared_renderer.vertex_layout) ||
                !bgfx::getAvailTransientIndexBuffer(num_indices, sizeof(DrawIdx) == 4)) {
                LogWarning(ModuleName::Bgfx, "Transient buffers not available, skipping draw list");
                break;
            }

            bgfx::TransientVertexBuffer tvb;
            bgfx::TransientIndexBuffer tib;
            bgfx::allocTransientVertexBuffer(&tvb, num_vertices, g_shared_renderer.vertex_layout);
            bgfx::allocTransientIndexBuffer(&tib, num_indices, sizeof(DrawIdx) == 4);

            // Copy index data directly
            CopyMemory(tib.data, draw_list->idx_buffer.data, num_indices * sizeof(DrawIdx));

            // Copy vertex data, conditionally flipping Y coordinates based on backend
            auto* dst_verts = (DrawVert*)tvb.data;
            if (caps->originBottomLeft) {
                for (u32 i = 0; i < num_vertices; i++) {
                    dst_verts[i] = draw_list->vtx_buffer.data[i];
                    dst_verts[i].pos.y = (f32)window_size.height - dst_verts[i].pos.y;
                }
            } else {
                CopyMemory(dst_verts, draw_list->vtx_buffer.data, num_vertices * sizeof(DrawVert));
            }

            // Render each draw command
            u32 offset = 0;
            for (auto const& cmd : draw_list->cmd_buffer) {
                if (cmd.elem_count == 0) continue;

                // Commands use the font atlas unless they name another texture.
                auto const cmd_tex = bgfx::TextureHandle {CheckedCast<u16>(cmd.texture_id)};
                auto const is_image = bgfx::isValid(cmd_tex) && cmd.texture_id != font_texture;
                auto const th = is_image ? cmd_tex : bgfx::TextureHandle {CheckedCast<u16>(font_texture)};

                auto const scissor = ScissorForClipRect(cmd.clip_rect, window_size);
                if (scissor.IsEmpty()) {
                    offset += cmd.elem_count;
                    continue;
                }
                bgfx::setScissor(scissor.x, scissor.y, scissor.w, scissor.h);

                // Alpha accumulates rather than being blended like a colour channel, otherwise drawing
                // something translucent onto the opaque window would make the window itself translucent.
                bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_MSAA |
                               BGFX_STATE_BLEND_FUNC_SEPARATE(BGFX_STATE_BLEND_SRC_ALPHA,
                                                              BGFX_STATE_BLEND_INV_SRC_ALPHA,
                                                              BGFX_STATE_BLEND_ONE,
                                                              BGFX_STATE_BLEND_INV_SRC_ALPHA));
                bgfx::setTexture(0, g_shared_renderer.texture_uniform, th);
                bgfx::setVertexBuffer(0, &tvb, 0, num_vertices);
                bgfx::setIndexBuffer(&tib, offset, cmd.elem_count);
                bgfx::submit(view_id,
                             is_image ? g_shared_renderer.shader_program
                                      : g_shared_renderer.atlas_shader_program);

                offset += cmd.elem_count;
            }
        }
    }

    static bgfx::FrameBufferHandle CreateFramebuffer(void* native_window, UiSize size) {
        if (native_window)
            return bgfx::createFrameBuffer(BgfxSwapChainWindowHandle(native_window), size.width, size.height);
        return bgfx::createFrameBuffer(size.width,
                                       size.height,
                                       bgfx::TextureFormat::RGBA8,
                                       BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP);
    }

    static inline u16 const k_view_id = 200;
    static inline u16 const k_screenshot_view_id = k_view_id + 1;
    static inline u16 const k_blit_view_id = k_view_id + 2;

    bool offscreen {};
    bool acquired_shared_renderer {};
    bgfx::FrameBufferHandle window_framebuffer = BGFX_INVALID_HANDLE;
    UiSize last_window_size {0, 0};
};

Renderer* CreateNewRendererBgfx() { return new BgfxRenderer(); }
