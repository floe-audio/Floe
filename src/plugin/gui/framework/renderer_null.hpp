// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "renderer.hpp"

// Draws nothing, for tests and benchmarks.
struct NullRenderer : public Renderer {
    NullRenderer() : Renderer((TextureHandle)0) {}
    ErrorCodeOr<void> Init(UiSize, void*, void*) override { return k_success; }
    void Deinit() override {}
    void OnResize(UiSize, void*) override {}
    ErrorCodeOr<void> CreateFontTexture(FontAtlas&) override { return k_success; }
    void DestroyFontTexture() override {}
    ErrorCodeOr<TextureHandle> CreateTexture(TexturePixels pixels) override {
        pixels.release(pixels.data, nullptr);
        return (TextureHandle)1;
    }
    void DestroyTexture(TextureHandle&) override {}
    ErrorCodeOr<void> Render(Span<DrawList*>, UiSize, void*, bool) override { return k_success; }
};
