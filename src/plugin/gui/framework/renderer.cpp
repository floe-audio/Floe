// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
//
// This file is based on modified code from dear imgui:
// Copyright (c) 2014-2024 Omar Cornut
// SPDX-License-Identifier: MIT

#include "renderer.hpp"

#include "base/foundation/foundation.hpp"

#include "config.h"
#include "renderer_native.hpp"

Optional<Renderer::ScreenshotPixels> Renderer::Screenshot(Span<DrawList*> draw_lists,
                                                          Optional<Rect> region,
                                                          UiSize window_size,
                                                          Allocator& arena) {
    (void)draw_lists;
    (void)region;
    (void)window_size;
    (void)arena;
    return k_nullopt;
}

ErrorCodeOr<ImageID> Renderer::CreateImageID(TexturePixels pixels) {
    auto tex = TRY(CreateTexture(pixels));
    ASSERT(tex != invalid_texture);
    auto const id = ImageID {image_id_counter++, pixels.size};
    Append(textures, IdAndTexture {id, tex});
    return id;
}

void Renderer::DestroyImageID(ImageID& id) {
    auto const index = FindIf(textures, [id](IdAndTexture const& i) { return i.id == id; });
    if (!index) return;
    auto item = textures[*index];
    DestroyTexture(item.texture);
    RemoveSwapLast(textures, *index);
}

void Renderer::DestroyAllTextures() {
    for (auto& i : textures) {
        ASSERT(i.texture != invalid_texture);
        DestroyTexture(i.texture);
    }
    Clear(textures);
}

// Layout rounds rects to the nearest pixel, so we do too.
ScissorRect ScissorForClipRect(f32x4 clip_rect, UiSize framebuffer_size) {
    auto const to_pixel = [](f32 v, u16 max) { return (u16)Clamp(Round(v), 0.0f, (f32)max); };
    auto const left = to_pixel(clip_rect.x, framebuffer_size.width);
    auto const top = to_pixel(clip_rect.y, framebuffer_size.height);
    auto const right = Max(left, to_pixel(clip_rect.z, framebuffer_size.width));
    auto const bottom = Max(top, to_pixel(clip_rect.w, framebuffer_size.height));
    return {.x = left, .y = top, .w = (u16)(right - left), .h = (u16)(bottom - top)};
}

RendererBackend ChooseRendererBackend(bool offscreen) {
    constexpr auto k_legacy_backend = IS_WINDOWS ? RendererBackend::Direct3D9 : RendererBackend::OpenGl;

    if constexpr (FLOE_RENDERER_NATIVE)
        return NativeRendererSupported(offscreen) ? RendererBackend::Native : k_legacy_backend;

    return k_legacy_backend;
}

Renderer* CreateNewRenderer(RendererBackend backend) {
    switch (backend) {
        case RendererBackend::OpenGl: return CreateNewRendererOpenGl();
        case RendererBackend::Direct3D9: return CreateNewRendererDirect3D9();
        case RendererBackend::Native: return CreateNativeRenderer();
        case RendererBackend::Count: PanicIfReached();
    }
    PanicIfReached();
    return nullptr;
}

#if !IS_WINDOWS
Renderer* CreateNewRendererDirect3D9() {
    PanicIfReached();
    return nullptr;
}
#else
Renderer* CreateNewRendererOpenGl() {
    PanicIfReached();
    return nullptr;
}
#endif
