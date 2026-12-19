// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
//
// This file contains modified code from dear imgui:
// Copyright (c) 2014-2024 Omar Cornut
// SPDX-License-Identifier: MIT

#include "foundation/foundation.hpp"
#include "utils/logger/logger.hpp"

#include "gui_framework/fonts.hpp"

#define GL_GLEXT_PROTOTYPES // Fix missing prototypes for Tracy.

#if __APPLE__
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#else
#include <GL/gl.h>
#include <GL/glext.h>
#endif

#include "utils/debug/tracy_wrapped.hpp"

#include "draw_list.hpp"
#include "renderer.hpp"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wconversion"
#pragma clang diagnostic ignored "-W#warnings"
#include "tracy/TracyOpenGL.hpp"
#pragma clang diagnostic pop

static_assert(!IS_WINDOWS);

static constexpr ErrorCodeCategory k_gl_error_category {
    .category_id = "GL",
    .message = [](Writer& writer, ErrorCode code) -> ErrorCodeOr<void> {
        String str {"unknown GL error"};
        switch (code.code) {
            case GL_NO_ERROR: PanicIfReached(); break;
            case GL_INVALID_ENUM: str = "invalid enum"; break;
            case GL_INVALID_VALUE: str = "invalid value"; break;
            case GL_INVALID_OPERATION: str = "invalid operation"; break;
            case GL_STACK_OVERFLOW: str = "stack overflow"; break;
            case GL_STACK_UNDERFLOW: str = "stack underflow"; break;
            case GL_OUT_OF_MEMORY: str = "out of memory"; break;
            case GL_TABLE_TOO_LARGE: str = "table too large"; break;
            case GL_INVALID_FRAMEBUFFER_OPERATION: str = "invalid framebuffer operation"; break;
        }
        return writer.WriteChars(str);
    },
};

ErrorCodeOr<void> CheckGLError(String function) {
    ErrorCodeOr<void> err {};
    for (auto const _ : Range(20)) {
        auto const gl_err = glGetError();
        if (gl_err == GL_NO_ERROR) break;
        err = ErrorCode(k_gl_error_category, gl_err);
        LogDebug(ModuleName::Gui, "GL Error: {}: {}", function, err.Error());
    }
    if (err.HasError()) return err;
    return k_success;
}

#define CHECKED_GL(call)                                                                                     \
    call;                                                                                                    \
    TRY(CheckGLError(#call));

struct OpenGLRenderer : public Renderer {
    OpenGLRenderer() : Renderer((TextureHandle)0) {}

    ErrorCodeOr<void> Init(UiSize, void* native_window, void* native_display) override {
        Trace(ModuleName::Gui);
        ASSERT(native_window != nullptr);
        (void)native_display;

        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_texture_size);
        if (CheckGLError("get max texture size").HasError()) max_texture_size = 99999;

        {
            graphics_device_info.size = 0;
            if (auto const vendor = (char const*)glGetString(GL_VENDOR); vendor)
                fmt::FormatFittingAndIncrement(graphics_device_info,
                                               "Vendor:   {}\n",
                                               FromNullTerminated(vendor));
            if (auto const renderer = (char const*)glGetString(GL_RENDERER); renderer)
                fmt::FormatFittingAndIncrement(graphics_device_info,
                                               "Renderer: {}\n",
                                               FromNullTerminated(renderer));
            if (auto const version = (char const*)glGetString(GL_VERSION); version)
                fmt::FormatFittingAndIncrement(graphics_device_info,
                                               "Version:  {}\n",
                                               FromNullTerminated(version));
            fmt::FormatFittingAndIncrement(graphics_device_info, "Max Texture Size: {}", max_texture_size);
        }

        return k_success;
    }

    void Deinit() override {
        ZoneScoped;
        TracyGpuZone("Deinit");
        Trace(ModuleName::Gui);
        DestroyAllTextures();
        DestroyFontTexture();
    }

    void OnResize(UiSize, void*) override {}

    ErrorCodeOr<void> CreateFontTexture(FontAtlas& atlas) override {
        ZoneScoped;
        TracyGpuZone("CreateFontTexture");
        ASSERT(font_texture == invalid_texture);
        ASSERT(atlas.fonts.size > 0);
        Trace(ModuleName::Gui);
        bool success = false;

        unsigned char* pixels;
        int width;
        int height;
        atlas.GetTexDataAsRGBA32(&pixels, &width, &height);

        if (width > max_texture_size || height > max_texture_size)
            return ErrorCode(k_gl_error_category, GL_INVALID_VALUE);

        GLint last_texture;
        GLuint tex {};
        CHECKED_GL(glGetIntegerv(GL_TEXTURE_BINDING_2D, &last_texture));
        CHECKED_GL(glGenTextures(1, &tex));
        if (tex == 0) return ErrorCode(k_gl_error_category, GL_INVALID_OPERATION);
        DEFER {
            if (!success) glDeleteTextures(1, &tex);
        };

        CHECKED_GL(glBindTexture(GL_TEXTURE_2D, tex));
        DEFER {
            // Restore previous
            glBindTexture(GL_TEXTURE_2D, (GLuint)last_texture);
        };

        CHECKED_GL(glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR));
        CHECKED_GL(glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR));
        LogDebug(ModuleName::Gui, "Creating font texture: {}x{}", width, height);
        CHECKED_GL(
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels));

        font_texture = (TextureHandle)tex;

        atlas.ClearTexData();

        success = true;
        return k_success;
    }

    void DestroyFontTexture() override {
        ZoneScoped;
        TracyGpuZone("DestroyFontTexture");
        Trace(ModuleName::Gui);
        if (font_texture != invalid_texture) {
            auto tex = (GLuint)font_texture;
            glDeleteTextures(1, &tex);
            font_texture = invalid_texture;

            for (auto const _ : Range(20)) {
                auto const gl_err = glGetError();
                if (gl_err == GL_NO_ERROR) break;
                LogWarning(ModuleName::Gui, "GL Error: DestroyFontTexture: {}", gl_err);
            }
        }
    }

    ErrorCodeOr<void> Render(Span<DrawList*> draw_lists, UiSize window_size, void*) override {
        ZoneScoped;
        TracyGpuZone("Render");
        if (draw_lists.size == 0) return k_success;

        GLint last_texture;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &last_texture);
        GLint last_viewport[4];
        glGetIntegerv(GL_VIEWPORT, last_viewport);
        GLint last_scissor_box[4];
        glGetIntegerv(GL_SCISSOR_BOX, last_scissor_box);
        glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_TRANSFORM_BIT);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDisable(GL_CULL_FACE);
        glDisable(GL_DEPTH_TEST);
        glEnable(GL_SCISSOR_TEST);
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        glEnable(GL_TEXTURE_2D);
        // glHint( GL_POLYGON_SMOOTH_HINT, GL_NICEST );

        // Setup viewport, orthographic projection matrix
        glViewport(0, 0, (GLsizei)(window_size.width), (GLsizei)(window_size.height));
        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadIdentity();
        glOrtho(0.0, window_size.width, window_size.height, 0.0, -1.0, +1.0);
        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadIdentity();

        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);

        for (auto const& draw_list : draw_lists) {
            if (draw_list->idx_buffer.size == 0 || draw_list->idx_buffer.size == 0) continue;
            auto const* vtx_buffer = draw_list->vtx_buffer.data;
            auto const* idx_buffer = draw_list->idx_buffer.data;
            glVertexPointer(2,
                            GL_FLOAT,
                            sizeof(DrawVert),
                            (void*)((char*)vtx_buffer + offsetof(DrawVert, pos)));
            glTexCoordPointer(2,
                              GL_FLOAT,
                              sizeof(DrawVert),
                              (void*)((char*)vtx_buffer + offsetof(DrawVert, uv)));
            glColorPointer(4,
                           GL_UNSIGNED_BYTE,
                           sizeof(DrawVert),
                           (void*)((char*)vtx_buffer + offsetof(DrawVert, col)));

            for (u32 cmd_i = 0; cmd_i < draw_list->cmd_buffer.size; cmd_i++) {
                DrawCmd const* pcmd = &draw_list->cmd_buffer[cmd_i];
                glBindTexture(GL_TEXTURE_2D, (GLuint)(intptr_t)pcmd->texture_id);
                glScissor((int)pcmd->clip_rect.x,
                          (int)((window_size.height) - pcmd->clip_rect.w),
                          (int)(pcmd->clip_rect.z - pcmd->clip_rect.x),
                          (int)(pcmd->clip_rect.w - pcmd->clip_rect.y));
                glDrawElements(GL_TRIANGLES,
                               (GLsizei)pcmd->elem_count,
                               sizeof(DrawIdx) == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT,
                               idx_buffer);
                idx_buffer += pcmd->elem_count;
            }
        }

        // Restore modified state
        glDisableClientState(GL_COLOR_ARRAY);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glDisableClientState(GL_VERTEX_ARRAY);
        glBindTexture(GL_TEXTURE_2D, (GLuint)last_texture);
        glMatrixMode(GL_MODELVIEW);
        glPopMatrix();
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();
        glPopAttrib();
        glViewport(last_viewport[0], last_viewport[1], (GLsizei)last_viewport[2], (GLsizei)last_viewport[3]);
        glScissor(last_scissor_box[0],
                  last_scissor_box[1],
                  (GLsizei)last_scissor_box[2],
                  (GLsizei)last_scissor_box[3]);

        glFlush();

        TRY(CheckGLError("Render"));

        TracyGpuCollect;

        return k_success;
    }

    ErrorCodeOr<TextureHandle> CreateTexture(u8 const* data, UiSize size, u16 bytes_per_pixel) override {
        ZoneScoped;
        TracyGpuZone("CreateTexture");
        Trace(ModuleName::Gui);
        ASSERT(bytes_per_pixel == 3 || bytes_per_pixel == 4);
        ASSERT(size.width && size.height);
        bool success = false;

        // Upload texture to graphics system
        GLint last_texture;
        CHECKED_GL(glGetIntegerv(GL_TEXTURE_BINDING_2D, &last_texture));

        GLuint texture = 0;
        CHECKED_GL(glGenTextures(1, &texture));
        if (texture == 0) return ErrorCode(k_gl_error_category, GL_INVALID_OPERATION);
        DEFER {
            if (!success) glDeleteTextures(1, &texture);
        };

        CHECKED_GL(glBindTexture(GL_TEXTURE_2D, texture));

        // Restore previous
        DEFER { glBindTexture(GL_TEXTURE_2D, (GLuint)last_texture); };

        CHECKED_GL(glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR));
        CHECKED_GL(glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR));

        GLint const format = (bytes_per_pixel == 3) ? GL_RGB : GL_RGBA;
        LogDebug(ModuleName::Gui,
                 "Creating texture: {}x{}, format={}, bpp={}",
                 size.width,
                 size.height,
                 format,
                 bytes_per_pixel);

        CHECKED_GL(glTexImage2D(GL_TEXTURE_2D,
                                0,
                                format,
                                size.width,
                                size.height,
                                0,
                                CheckedCast<GLenum>(format),
                                GL_UNSIGNED_BYTE,
                                data));

        success = true;
        return (TextureHandle)texture;
    }

    Optional<ScreenshotPixels>
    Screenshot(Span<DrawList*>, Optional<Rect> region, UiSize window_size, Allocator& arena) override {
        ZoneScoped;
        TracyGpuZone("Screenshot");

        // Resolve region to integer framebuffer pixels in top-left origin, clipped to the window.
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

        auto data = arena.AllocateExactSizeUninitialised<u8>((usize)w * (usize)h * 3).data;

        GLint last_pack_alignment;
        glGetIntegerv(GL_PACK_ALIGNMENT, &last_pack_alignment);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        DEFER { glPixelStorei(GL_PACK_ALIGNMENT, last_pack_alignment); };

        // OpenGL's origin is bottom-left; convert top-left y to bottom-left y.
        auto const gl_y = window_size.height - (y + h);
        glReadPixels(x, gl_y, w, h, GL_RGB, GL_UNSIGNED_BYTE, data);
        if (CheckGLError("Screenshot glReadPixels").HasError()) return k_nullopt;

        // Flip vertically in place.
        auto const stride = (usize)w * 3;
        auto const row = arena.AllocateExactSizeUninitialised<u8>(stride).data;
        for (auto const i : Range(h / 2)) {
            auto const top = data + ((usize)i * stride);
            auto const bot = data + ((usize)(h - 1 - i) * stride);
            __builtin_memcpy(row, top, stride);
            __builtin_memcpy(top, bot, stride);
            __builtin_memcpy(bot, row, stride);
        }

        return ScreenshotPixels {
            .rgb = {data, (usize)w * (usize)h * 3},
            .size = {(u16)w, (u16)h},
        };
    }

    void DestroyTexture(TextureHandle& texture) override {
        ZoneScoped;
        TracyGpuZone("DestroyTexture");
        if (texture != invalid_texture) {
            auto gluint_tex = (GLuint)texture;
            glDeleteTextures(1, &gluint_tex);
            texture = invalid_texture;
            auto _ = CheckGLError("DestroyTexture");
        }
    }

    GLint max_texture_size = 0;
};

Renderer* CreateNewRendererOpenGl() {
    TracyGpuContext;
    return new OpenGLRenderer();
}
