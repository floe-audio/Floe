// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stb_image.h>

#include "base/foundation/foundation.hpp"

#include "gui/framework/renderer.hpp"

constexpr u16 k_rgba_channels = 4;

// Shares a heap with stb_image so that decoded pixels can be used without copying them.
class ImagePixelsAllocator final : public Allocator {
  public:
    Span<u8> DoAlloc(usize size, usize alignment) override;
    bool DoTryResizeInPlace(Span<u8> allocation, usize new_size) override;
    void DoFree(Span<u8> allocation) override;

    static Allocator& Instance() {
        static ImagePixelsAllocator a;
        return a;
    }
};

struct ImageBytes {
    usize NumPixels() const { return (usize)(size.width * size.height); }
    usize NumBytes() const { return NumPixels() * k_rgba_channels; }
    Span<u8> Bytes() const { return {rgba, NumBytes()}; }
    void Free(Allocator& a) const {
        if (rgba) a.Free(Span {rgba, NumBytes()});
    }
    ImageBytes Clone(Allocator& a) const {
        auto const num_bytes = NumBytes();
        auto new_rgba = a.Alloc<u8>(num_bytes).data;
        CopyMemory(new_rgba, rgba, num_bytes);
        return {.rgba = new_rgba, .size = size};
    }
    u8* rgba {};
    UiSize size {};
};

// Frees its pixels unless they've been taken: for pixels that might be dropped without anyone looking at
// them, such as the result of work that's no longer wanted. Allocated with ImagePixelsAllocator.
struct OwnedImageBytes {
    NON_COPYABLE(OwnedImageBytes);
    OwnedImageBytes() = default;
    OwnedImageBytes(ImageBytes bytes) : bytes(bytes) {}
    OwnedImageBytes(OwnedImageBytes&& other) : bytes(other.Take()) {}
    OwnedImageBytes& operator=(OwnedImageBytes&& other) {
        if (this != &other) {
            bytes.Free(ImagePixelsAllocator::Instance());
            bytes = other.Take();
        }
        return *this;
    }
    ~OwnedImageBytes() { bytes.Free(ImagePixelsAllocator::Instance()); }

    explicit operator bool() const { return bytes.rgba != nullptr; }
    ImageBytes Take() { return Exchange(bytes, {}); }

    ImageBytes bytes {};
};

struct ImageF32 {
    usize NumPixels() const { return (usize)(size.width * size.height); }
    usize NumBytes() const { return NumPixels() * sizeof(f32x4); }
    Span<f32x4> rgba;
    UiSize size;
};

// Only reads the header, so it's much cheaper than decoding.
ErrorCodeOr<UiSize> ReadImageSize(Span<u8 const> image_data);

// The result is allocated with ImagePixelsAllocator.
ErrorCodeOr<ImageBytes> DecodeImage(Span<u8 const> image_data);

ErrorCodeOr<ImageBytes> DecodeImageFromFile(String filename, Arena& scratch_arena);

// Keeps the aspect ratio. Returns nullopt if the result would have no pixels.
Optional<ImageBytes> ResizeImage(ImageBytes image, u16 new_width, Allocator& allocator, Arena& scratch_arena);

struct BlurredImageBackgroundOptions {
    f32 downscale_factor; // 0-1, 0.5 is half the size
    f32 brightness_scaling_exponent;
    f32 overlay_value; // 0-1, 0 is black, 1 is white
    f32 overlay_alpha; // 0-1
    f32 blur1_radius_percent; // 0-1
    f32 blur2_radius_percent; // 0-1
    f32 blur2_alpha; // 0-1, blur2 is layered on top of blur1
};

ImageBytes CreateBlurredLibraryBackground(ImageBytes original,
                                          Allocator& allocator,
                                          Arena& scratch_arena,
                                          BlurredImageBackgroundOptions options);

// Takes ownership of the pixels, which must be allocated with ImagePixelsAllocator.
ImageID CreateImageIdChecked(Renderer& renderer, ImageBytes px);

f32x2 GetMaxUVToMaintainAspectRatio(ImageID img, f32x2 container_size);
