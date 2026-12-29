// Copyright 2024-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "image.hpp"

#include <stb_image.h>
#include <stdlib.h>

#include "base/diagnostics/logger.hpp"
#include "base/foundation/foundation.hpp"
#include "base/os/filesystem.hpp"
#include "base/os/misc.hpp"

#include "shared/app/common_errors.hpp"

#include "gui/framework/renderer.hpp"

Span<u8> ImagePixelsAllocator::DoAlloc(usize size, usize alignment) {
    ASSERT(alignment <= alignof(max_align_t));
    auto const data = (u8*)malloc(size);
    if (!data) return {};
    return {data, size};
}

bool ImagePixelsAllocator::DoTryResizeInPlace(Span<u8> allocation, usize new_size) {
    return new_size < allocation.size;
}

void ImagePixelsAllocator::DoFree(Span<u8> allocation) { stbi_image_free(allocation.data); }

ErrorCodeOr<UiSize> ReadImageSize(Span<u8 const> image_data) {
    if (!image_data.size) return ErrorCode(CommonError::InvalidFileFormat);
    if (image_data.size > (usize)LargestRepresentableValue<int>())
        return ErrorCode(CommonError::InvalidFileFormat);

    int width;
    int height;
    int num_channels;
    if (!stbi_info_from_memory(image_data.data, (int)image_data.size, &width, &height, &num_channels))
        return ErrorCode(CommonError::InvalidFileFormat);
    if (width <= 0 || height <= 0 || width > LargestRepresentableValue<u16>() ||
        height > LargestRepresentableValue<u16>())
        return ErrorCode(CommonError::InvalidFileFormat);

    return UiSize {(u16)width, (u16)height};
}

ErrorCodeOr<ImageBytes> DecodeImage(Span<u8 const> image_data) {
    // Reject dimensions that don't fit ImageBytes before stb allocates the decoded buffer.
    TRY(ReadImageSize(image_data));

    // Always returns rgba because we specify k_rgba_channels as the output channels.
    int actual_number_channels;
    int width;
    int height;
    auto const rgba = stbi_load_from_memory(image_data.data,
                                            (int)image_data.size,
                                            &width,
                                            &height,
                                            &actual_number_channels,
                                            k_rgba_channels);

    if (!rgba) return ErrorCode(CommonError::InvalidFileFormat);

    if (!width || !height) {
        stbi_image_free(rgba);
        return ErrorCode(CommonError::InvalidFileFormat);
    }

    return ImageBytes {
        .rgba = rgba,
        .size = {CheckedCast<u16>(width), CheckedCast<u16>(height)},
    };
}

ErrorCodeOr<ImageBytes> DecodeImageFromFile(String filename, Arena& scratch_arena) {
    auto const file_data = TRY(ReadEntireFile(filename, scratch_arena));
    return DecodeImage(file_data.ToByteSpan());
}

// Resampling
// ============================================================

// The source pixels that make up one destination pixel along one axis. Their weights sum to 1.
struct ResampleSpan {
    u16 first_source_index;
    u16 num_sources;
    u32 first_weight_index;
};

struct AxisResampler {
    Span<ResampleSpan> spans; // One for each destination pixel.
    Span<f32> weights;
};

// Shrinking averages the whole area of the source that each destination pixel covers, so nothing is skipped
// however large the ratio. Enlarging interpolates linearly between the 2 nearest source pixels.
static AxisResampler MakeAxisResampler(u16 source_size, u16 dest_size, Arena& arena) {
    ASSERT(source_size);
    ASSERT(dest_size);

    AxisResampler result {
        .spans = arena.Alloc<ResampleSpan>(dest_size),
        .weights = arena.Alloc<f32>((usize)Max(source_size, dest_size) * 2),
    };
    u32 num_weights = 0;

    if (dest_size <= source_size) {
        // In units where a source pixel is dest_size long and a destination pixel is source_size long, all
        // the pixel edges are integers.
        for (auto const dest_index : Range<u32>(dest_size)) {
            auto const dest_start = dest_index * source_size;
            auto const dest_end = dest_start + source_size;
            auto const first_source_index = dest_start / dest_size;
            auto const last_source_index = (dest_end - 1) / dest_size;

            result.spans[dest_index] = {
                .first_source_index = (u16)first_source_index,
                .num_sources = (u16)(last_source_index - first_source_index + 1),
                .first_weight_index = num_weights,
            };

            for (auto source_index = first_source_index; source_index <= last_source_index; ++source_index) {
                auto const overlap =
                    Min(dest_end, (source_index + 1) * dest_size) - Max(dest_start, source_index * dest_size);
                result.weights[num_weights++] = (f32)overlap / (f32)source_size;
            }
        }
    } else {
        for (auto const dest_index : Range<u32>(dest_size)) {
            auto const source_position =
                Clamp(((((f32)dest_index + 0.5f) * (f32)source_size) / (f32)dest_size) - 0.5f,
                      0.0f,
                      (f32)(source_size - 1));
            auto const first_source_index = (u16)source_position;
            auto const second_weight = source_position - (f32)first_source_index;
            auto const has_second_source = second_weight != 0;
            ASSERT(!has_second_source || first_source_index + 1 < source_size);

            result.spans[dest_index] = {
                .first_source_index = first_source_index,
                .num_sources = (u16)(has_second_source ? 2 : 1),
                .first_weight_index = num_weights,
            };

            result.weights[num_weights++] = 1 - second_weight;
            if (has_second_source) result.weights[num_weights++] = second_weight;
        }
    }

    ASSERT(num_weights <= result.weights.size);
    return result;
}

// Colour is weighted by alpha when pixels are averaged, so that the colour of transparent pixels doesn't
// bleed into visible ones. This tiny extra weight means fully transparent areas still keep their colour.
constexpr f32 k_transparent_pixel_weight = 1.0f / 256.0f;

// The undefined behaviour sanitiser makes these loops several times slower.
NO_UBSAN static void AlphaWeightedPixelsFromBytes(u8 const* rgba, Span<f32x4> out) {
    for (auto const [pixel_index, out_pixel] : Enumerate(out)) {
        auto const pixel =
            ConvertVector(LoadUnalignedToType<u8x4>(rgba + (pixel_index * k_rgba_channels)), f32x4);
        auto const colour_weight = pixel[3] + k_transparent_pixel_weight;
        out_pixel = pixel * f32x4 {colour_weight, colour_weight, colour_weight, 1};
    }
}

NO_UBSAN static void WriteAlphaWeightedPixelsAsBytes(Span<f32x4 const> pixels, u8* out_rgba) {
    for (auto const [pixel_index, weighted_pixel] : Enumerate(pixels)) {
        auto const alpha = weighted_pixel[3];
        auto pixel = weighted_pixel / (alpha + k_transparent_pixel_weight);
        pixel[3] = alpha;
        auto const bytes = ConvertVector(Min<f32x4>(pixel + 0.5f, 255.0f), u8x4);
        StoreToUnaligned(out_rgba + (pixel_index * k_rgba_channels), bytes);
    }
}

NO_UBSAN static void ResampleLine(Span<f32x4 const> source, AxisResampler const& resampler, Span<f32x4> out) {
    ASSERT_EQ(out.size, resampler.spans.size);
    for (auto const [dest_index, span] : Enumerate(resampler.spans)) {
        auto const* source_pixels = source.data + span.first_source_index;
        auto const* weights = resampler.weights.data + span.first_weight_index;
        f32x4 sum = 0;
        for (auto const tap_index : Range(span.num_sources))
            sum += source_pixels[tap_index] * weights[tap_index];
        out[dest_index] = sum;
    }
}

NO_UBSAN static void AddWeighted(Span<f32x4 const> source, f32 weight, Span<f32x4> dest) {
    ASSERT_EQ(source.size, dest.size);
    for (auto const [pixel_index, pixel] : Enumerate(dest))
        pixel += source[pixel_index] * weight;
}

// Channels are treated as linear values: there's no gamma conversion.
static void ResampleImage(ImageBytes source, ImageBytes dest, Arena& scratch_arena) {
    auto const columns = MakeAxisResampler(source.size.width, dest.size.width, scratch_arena);
    auto const rows = MakeAxisResampler(source.size.height, dest.size.height, scratch_arena);

    // Each source row is resized horizontally into a single row buffer, then accumulated into the
    // destination rows it contributes to. Consecutive destination rows share at most their boundary source
    // row when shrinking, so remembering the last one avoids resizing a row twice.
    auto const source_row = scratch_arena.Alloc<f32x4>(source.size.width);
    auto const resized_row = scratch_arena.Alloc<f32x4>(dest.size.width);
    auto const dest_row = scratch_arena.Alloc<f32x4>(dest.size.width);
    Optional<u32> resized_row_source_index {};

    auto const source_stride = (usize)source.size.width * k_rgba_channels;
    auto const dest_stride = (usize)dest.size.width * k_rgba_channels;

    for (auto const [dest_row_index, row_span] : Enumerate(rows.spans)) {
        FillMemory(dest_row.ToByteSpan(), 0);

        for (auto const tap_index : Range<u32>(row_span.num_sources)) {
            auto const source_row_index = row_span.first_source_index + tap_index;
            if (resized_row_source_index != source_row_index) {
                AlphaWeightedPixelsFromBytes(source.rgba + (source_row_index * source_stride), source_row);
                ResampleLine(source_row, columns, resized_row);
                resized_row_source_index = source_row_index;
            }

            AddWeighted(resized_row, rows.weights[row_span.first_weight_index + tap_index], dest_row);
        }

        WriteAlphaWeightedPixelsAsBytes(dest_row, dest.rgba + (dest_row_index * dest_stride));
    }
}

Optional<ImageBytes>
ResizeImage(ImageBytes image, u16 new_width, Allocator& allocator, Arena& scratch_arena) {
    ASSERT(image.size.width && image.size.height);

    UiSize const new_size = {
        new_width,
        CheckedCast<u16>((f32)image.size.height * ((f32)new_width / (f32)image.size.width)),
    };

    if (!new_size.width || !new_size.height) return k_nullopt;

    Stopwatch stopwatch;
    DEFER {
        LogDebug(ModuleName::Gui,
                 "Shrinking image {}x{} to {}x{} took {} ms",
                 image.size.width,
                 image.size.height,
                 new_size.width,
                 new_size.height,
                 stopwatch.MillisecondsElapsed());
    };

    ImageBytes result {
        .rgba = allocator.Alloc<u8>(new_size.width * new_size.height * k_rgba_channels).data,
        .size = new_size,
    };

    ResampleImage(image, result, scratch_arena);

    return result;
}

struct BlurAxisArgs {
    f32x4 const* in_data;
    f32x4* out_data;
    usize data_size;
    u16 radius;
    u16 line_data_stride;
    u16 element_data_stride;
    u16 num_lines;
    u16 num_elements;
};

static inline void BlurAxis(BlurAxisArgs const args) {
    ASSERT(args.in_data);
    ASSERT(args.out_data);
    ASSERT(args.data_size);
    ASSERT(args.radius);
    ASSERT(args.line_data_stride);
    ASSERT(args.element_data_stride);
    ASSERT(args.num_lines);
    ASSERT(args.num_elements);

    u16 const radius_p1 = args.radius + 1;
    u16 const last_element_index = args.num_elements - 1;
    auto const rhs_edge_element_index = CheckedCast<u16>(args.num_elements - radius_p1);
    auto const box_size = (f32)(args.radius + radius_p1);
    for (auto const line_number : Range(args.num_lines)) {
        auto const line_data_offset = line_number * args.line_data_stride;

        auto data_index = [&](u16 element_index) ALWAYS_INLINE {
            return line_data_offset + (element_index * args.element_data_stride);
        };

        // Rather than calculate the average for every pixel, we can just keep a running average. For each
        // pixel we just add to the running average the next pixel in view, and subtract the pixel that went
        // out of view. This means the performance will not be worse for larger radii.
        f32x4 avg = 0;

        // calculate the initial average so that we can do a moving average from here onwards
        for (int element_index = -(int)args.radius; element_index < args.radius; ++element_index)
            avg += args.in_data[data_index((u16)Clamp<int>(element_index, 0, last_element_index))];

        auto write_ptr = args.out_data + data_index(0);

        // So as to avoid doing the Min/Max check for the edges, we break the loop into 3 sections, where
        // the middle section (probably the largest section) does not have to do bounds checks.

        auto write_checked = [&](u16 start, u16 end) {
            for (int element_index = start; element_index < end; ++element_index) {
                *write_ptr = Clamp01<f32x4>(avg / box_size);
                write_ptr += args.element_data_stride;

                auto const lhs = args.in_data[data_index((u16)Max<int>(element_index - args.radius, 0))];
                auto const rhs =
                    args.in_data[data_index((u16)Min<int>(element_index + args.radius, last_element_index))];
                avg += rhs - lhs;
            }
        };

        write_checked(0, args.radius);

        // write_unchecked:
        // We don't have to check the edge cases for this middle section - which works out much faster
        auto lhs_ptr = args.in_data + data_index(0);
        auto rhs_ptr = args.in_data + data_index(args.radius + radius_p1);
        for (u16 element_index = args.radius; element_index < rhs_edge_element_index; ++element_index) {
            *write_ptr = Clamp01<f32x4>(avg / box_size);
            write_ptr += args.element_data_stride;

            avg += *rhs_ptr - *lhs_ptr;
            lhs_ptr += args.element_data_stride;
            rhs_ptr += args.element_data_stride;
        }

        write_checked(rhs_edge_element_index, args.num_elements);
    }
}

static bool BoxBlur(ImageF32 in, f32x4* out, u16 radius) {
    // The moving average writes radius + 1 elements per edge, so the line must be at least 2*radius + 1 long.
    radius = Min<u16>(radius, (in.size.width - 1) / 2, (in.size.height - 1) / 2);
    if (radius == 0) return false;

    Stopwatch stopwatch;
    DEFER {
        LogDebug(ModuleName::Gui,
                 "Box blur {}x{}, radius {} took {} ms",
                 in.size.width,
                 in.size.height,
                 radius,
                 stopwatch.MillisecondsElapsed());
    };

    // You can do a box blur by first blurring in one direction, and then in the other. This is quicker
    // because we only need to work in 1 dimension at a time, and the memory access is probably more
    // sequential and therefore more cache-friendly.

    BlurAxisArgs args {
        .in_data = in.rgba.data,
        .out_data = out,
        .data_size = (usize)(in.size.width * in.size.height),
        .radius = radius,
    };

    // vertical blur, a 'line' is a column
    args.num_lines = in.size.width;
    args.num_elements = in.size.height;
    args.line_data_stride = 1;
    args.element_data_stride = in.size.width;
    BlurAxis(args);

    args.in_data = out;

    // horizontal blur, a 'line' is a row
    args.num_lines = in.size.height;
    args.num_elements = in.size.width;
    args.line_data_stride = in.size.width;
    args.element_data_stride = 1;
    BlurAxis(args);

    return true;
}

static f32x4* CreateBlurredImage(Allocator& arena, ImageF32 original, u16 blur_radius) {
    auto const result = arena.Alloc<f32x4>(original.NumPixels()).data;
    if (!BoxBlur(original, result, blur_radius)) CopyMemory(result, original.rgba.data, original.NumBytes());
    return result;
}

static ImageF32 ImageBytesToImageF32(ImageBytes image, Allocator& arena) {
    auto const result = arena.Alloc<f32x4>(image.NumPixels());
    for (auto [pixel_index, pixel] : Enumerate(result)) {
        auto const bytes = LoadUnalignedToType<u8x4>(image.rgba + (pixel_index * k_rgba_channels));
        pixel = ConvertVector(bytes, f32x4) / 255.0f;
    }
    return {.rgba = result, .size = image.size};
}

static inline f32x4 MakeOpaque(f32x4 pixel) {
    pixel[3] = 1;
    return pixel;
}

// Interleaved gradient noise in [0, 1), matching the dither in fs_draw_list.sc.
static inline f32 DitherNoise(f32 x, f32 y) {
    auto const fract = [](f32 v) { return v - Floor(v); };
    return fract(52.9829189f * fract((x * 0.06711056f) + (y * 0.00583715f)));
}

// Smooth, low-contrast blurs would otherwise quantise into wide flat bands that no amount of GPU-side
// dithering can recover.
static void WriteImageF32AsBytesNoAlpha(ImageF32 image, u8* out) {
    ASSERT(image.size.width);
    for (auto [pixel_index, pixel] : Enumerate(image.rgba)) {
        auto const x = (f32)(pixel_index % image.size.width);
        auto const row = pixel_index / image.size.width;
        auto const y = (f32)row;
        auto const dither = (DitherNoise(x, y) - 0.5f) / 255.0f;
        auto bytes = ConvertVector((MakeOpaque(Clamp01(pixel + dither)) * 255.0f) + 0.5f, u8x4);
        StoreToUnaligned(out + (pixel_index * k_rgba_channels), bytes);
    }
}

static f32 CalculateBrightnessAverage(ImageF32 image) {
    auto const num_pixels = image.NumPixels();
    ASSERT(num_pixels);

    f32x4 brightness_sum {};
    for (auto const& pixel : image.rgba)
        brightness_sum += pixel;

    f32 brightness_average = 0;
    brightness_average += brightness_sum[0];
    brightness_average += brightness_sum[1];
    brightness_average += brightness_sum[2];
    brightness_average /= (f32)num_pixels * 3;

    ASSERT(brightness_average >= 0 && brightness_average <= 1);
    return brightness_average;
}

ImageBytes CreateBlurredLibraryBackground(ImageBytes original,
                                          Allocator& allocator,
                                          Arena& scratch_arena,
                                          BlurredImageBackgroundOptions options) {
    ASSERT(options.downscale_factor > 0 && options.downscale_factor <= 1);
    ASSERT(options.brightness_scaling_exponent >= 0);
    ASSERT(options.overlay_value >= 0 && options.overlay_value <= 1);
    ASSERT(options.overlay_alpha >= 0 && options.overlay_alpha <= 1);
    ASSERT(options.blur2_alpha >= 0 && options.blur2_alpha <= 1);
    ASSERT(options.blur1_radius_percent >= 0 && options.blur1_radius_percent <= 1);
    ASSERT(options.blur2_radius_percent >= 0 && options.blur2_radius_percent <= 1);
    ASSERT(original.size.width);
    ASSERT(original.size.height);

    Stopwatch stopwatch;
    DEFER {
        LogDebug(ModuleName::Gui, "Blurred image generation took {} ms", stopwatch.MillisecondsElapsed());
    };

    // Shrink the image down for better speed. We are about to blur it, we don't need detail.
    auto const shrunk_width = Max(CheckedCast<u16>(original.size.width * options.downscale_factor),
                                  Min((u16)16, original.size.width));
    auto const result = ResizeImage(original, shrunk_width, allocator, scratch_arena).OrElse([&] {
        return original.Clone(allocator);
    });

    // For ease-of-use and performance, we convert the image to f32x4 format
    auto const pixels = ImageBytesToImageF32(result, scratch_arena);

    // Make the blurred image more of a mid-brightness, instead of very light or very dark. We adjust the
    // brightness relative to the average brightness of the image.
    {
        auto const exponent = MapFrom01(1 - CalculateBrightnessAverage(pixels),
                                        -options.brightness_scaling_exponent,
                                        options.brightness_scaling_exponent);
        auto const multiplier = MakeOpaque(Pow(2.0f, exponent));

        for (auto& pixel : pixels.rgba)
            pixel = Clamp01(pixel * multiplier);
    }

    // Blend on top a dark colour to achieve a more consistently dark background.
    {
        f32x4 const overlay_pixel = options.overlay_value;
        f32x4 const overlay_alpha = options.overlay_alpha;

        for (auto& pixel : pixels.rgba)
            pixel = LinearInterpolate(overlay_alpha, pixel, overlay_pixel);
    }

    // Do a pair of blurs with different radii, and blend them together. 2 is enough to get a nice effect with
    // minimal performance cost.
    {
        auto const blur1 = CreateBlurredImage(scratch_arena,
                                              pixels,
                                              (u16)(options.blur1_radius_percent * pixels.size.width));
        auto const blur2 = CreateBlurredImage(scratch_arena,
                                              pixels,
                                              (u16)(options.blur2_radius_percent * pixels.size.width));

        for (auto const pixel_index : Range(pixels.NumPixels()))
            pixels.rgba[pixel_index] =
                LinearInterpolate(options.blur2_alpha, blur1[pixel_index], blur2[pixel_index]);
    }

    // Convert the f32x4 back to bytes
    WriteImageF32AsBytesNoAlpha(pixels, result.rgba);

    return result;
}

ImageID CreateImageIdChecked(Renderer& renderer, ImageBytes px) {
    ASSERT(px.rgba);
    auto const outcome = renderer.CreateImageID({
        .data = px.rgba,
        .size = px.size,
        .bytes_per_pixel = k_rgba_channels,
        .release = [](void* data, void*) { stbi_image_free(data); },
    });
    if (outcome.HasError()) {
        LogError(ModuleName::Gui,
                 "Failed to create a texture (size {}x{}): {}",
                 px.size.width,
                 px.size.height,
                 outcome.Error());
        return {};
    }
    return outcome.Value();
}

f32x2 GetMaxUVToMaintainAspectRatio(ImageID img, f32x2 container_size) {
    if (!img.size.width || !img.size.height) return {1, 1};
    auto const img_w = (f32)img.size.width;
    auto const img_h = (f32)img.size.height;
    auto const window_ratio = container_size.x / container_size.y;
    auto const image_ratio = img_w / img_h;

    f32x2 uv {1, 1};
    if (image_ratio > window_ratio)
        uv.x = window_ratio / image_ratio;
    else
        uv.y = image_ratio / window_ratio;
    return uv;
}

// Tests
// ============================================================

#include "base/testing/test_framework.hpp"

#include "build_resources/embedded_files.h"

TEST_CASE(TestBlurZeroHeight) {
    Arena result_arena {PageAllocator::Instance()};

    constexpr u16 k_width = 100;
    constexpr u16 k_height = 1;
    auto const num_pixels = k_width * k_height;
    auto rgba_data = tester.scratch_arena.Alloc<u8>(num_pixels * k_rgba_channels);

    for (auto const [i, byte] : Enumerate(rgba_data))
        byte = (u8)(i % 256);

    ImageBytes const original {.rgba = rgba_data.data, .size = {k_width, k_height}};

    auto const resized = ResizeImage(original, 50, result_arena, tester.scratch_arena);
    CHECK(!resized.HasValue());

    BlurredImageBackgroundOptions const options {
        .downscale_factor = 0.5f,
        .brightness_scaling_exponent = 1.0f,
        .overlay_value = 0.2f,
        .overlay_alpha = 0.5f,
        .blur1_radius_percent = 0.1f,
        .blur2_radius_percent = 0.2f,
        .blur2_alpha = 0.5f,
    };

    auto const blurred =
        CreateBlurredLibraryBackground(original, result_arena, tester.scratch_arena, options);
    CHECK(blurred.size.width > 0);
    CHECK(blurred.size.height > 0);

    return k_success;
}

TEST_CASE(TestBlurTallNarrowImage) {
    Arena result_arena {PageAllocator::Instance()};

    constexpr u16 k_width = 2;
    constexpr u16 k_height = 100;
    auto const num_pixels = k_width * k_height;
    auto rgba_data = tester.scratch_arena.Alloc<u8>(num_pixels * k_rgba_channels);

    for (auto const [i, byte] : Enumerate(rgba_data))
        byte = (u8)(i % 256);

    ImageBytes const original {.rgba = rgba_data.data, .size = {k_width, k_height}};
    auto const resized = ResizeImage(original, 1, result_arena, tester.scratch_arena);

    CHECK(resized.HasValue());
    if (resized) {
        CHECK(resized->size.width > 0);
        CHECK(resized->size.height > 0);
    }

    return k_success;
}

TEST_CASE(TestBlurExtremeAspectRatio) {
    Arena result_arena {PageAllocator::Instance()};

    constexpr u16 k_width = 20;
    constexpr u16 k_height = 1;
    auto const num_pixels = k_width * k_height;
    auto rgba_data = tester.scratch_arena.Alloc<u8>(num_pixels * k_rgba_channels);

    for (auto const [i, byte] : Enumerate(rgba_data))
        byte = (u8)(((i * 17) + 42) % 256);

    ImageBytes const original {.rgba = rgba_data.data, .size = {k_width, k_height}};

    BlurredImageBackgroundOptions const options {
        .downscale_factor = 0.5f,
        .brightness_scaling_exponent = 1.0f,
        .overlay_value = 0.2f,
        .overlay_alpha = 0.5f,
        .blur1_radius_percent = 0.15f,
        .blur2_radius_percent = 0.3f,
        .blur2_alpha = 0.5f,
    };

    auto const blurred =
        CreateBlurredLibraryBackground(original, result_arena, tester.scratch_arena, options);
    CHECK(blurred.size.width > 0);
    CHECK(blurred.size.height > 0);

    return k_success;
}

TEST_CASE(TestBlurMaxRadius) {
    Arena result_arena {PageAllocator::Instance()};

    constexpr u16 k_width = 64;
    constexpr u16 k_height = 64;
    auto const num_pixels = k_width * k_height;
    auto rgba_data = tester.scratch_arena.Alloc<u8>(num_pixels * k_rgba_channels);

    for (auto const [i, byte] : Enumerate(rgba_data))
        byte = (u8)((i * 7) % 256);

    ImageBytes const original {.rgba = rgba_data.data, .size = {k_width, k_height}};

    BlurredImageBackgroundOptions const options {
        .downscale_factor = 1.0f,
        .brightness_scaling_exponent = 1.0f,
        .overlay_value = 0.5f,
        .overlay_alpha = 0.5f,
        .blur1_radius_percent = 0.5f,
        .blur2_radius_percent = 0.5f,
        .blur2_alpha = 0.5f,
    };

    auto const blurred =
        CreateBlurredLibraryBackground(original, result_arena, tester.scratch_arena, options);
    CHECK(blurred.size.width == k_width);
    CHECK(blurred.size.height == k_height);

    return k_success;
}

TEST_CASE(TestBlurPowerOfTwo) {
    Arena result_arena {PageAllocator::Instance()};

    for (auto const size : Array<u16, 5> {2, 4, 8, 16, 32}) {
        auto const num_pixels = (usize)size * size;
        auto rgba_data = tester.scratch_arena.Alloc<u8>(num_pixels * k_rgba_channels);

        for (auto const [i, byte] : Enumerate(rgba_data))
            byte = (u8)(i % 256);

        ImageBytes const original {.rgba = rgba_data.data, .size = {size, size}};

        BlurredImageBackgroundOptions const options {
            .downscale_factor = 0.7f,
            .brightness_scaling_exponent = 1.0f,
            .overlay_value = 0.2f,
            .overlay_alpha = 0.5f,
            .blur1_radius_percent = 0.2f,
            .blur2_radius_percent = 0.3f,
            .blur2_alpha = 0.5f,
        };

        auto const blurred =
            CreateBlurredLibraryBackground(original, result_arena, tester.scratch_arena, options);
        CHECK(blurred.size.width > 0);
        CHECK(blurred.size.height > 0);
    }

    return k_success;
}

TEST_CASE(TestBlurRealisticSizes) {
    // The narrow sizes cover 4K widths and heights without the cost of 4K images.
    for (auto const size : Array {
             UiSize {640, 480},
             UiSize {1024, 1024},
             UiSize {1920, 1080},
             UiSize {3840, 64},
             UiSize {64, 2160},
         }) {
        CAPTURE(size.width);
        CAPTURE(size.height);
        Arena result_arena {PageAllocator::Instance()};

        // Dark on the left, light on the right.
        auto const row_bytes = (usize)size.width * k_rgba_channels;
        auto rgba_data = tester.scratch_arena.Alloc<u8>(row_bytes * size.height);
        for (auto const byte_index : Range(row_bytes))
            rgba_data[byte_index] = byte_index < row_bytes / 2 ? 50 : 200;
        for (auto const row : Range<usize>(1, size.height))
            CopyMemory(rgba_data.data + (row * row_bytes), rgba_data.data, row_bytes);

        BlurredImageBackgroundOptions const options {
            .downscale_factor = 0.3f,
            .brightness_scaling_exponent = 1.5f,
            .overlay_value = 0.2f,
            .overlay_alpha = 0.6f,
            .blur1_radius_percent = 0.15f,
            .blur2_radius_percent = 0.25f,
            .blur2_alpha = 0.4f,
        };

        auto const blurred = CreateBlurredLibraryBackground({.rgba = rgba_data.data, .size = size},
                                                            result_arena,
                                                            tester.scratch_arena,
                                                            options);
        CHECK_EQ(blurred.size.width, (u16)(size.width * options.downscale_factor));
        auto const unrounded_height = (f32)blurred.size.width * size.height / size.width;
        CHECK_LTE(Abs((f32)blurred.size.height - unrounded_height), 1.0f);

        // Dithering moves values by up to 1.
        constexpr int k_tolerance = 1;
        auto const value_at = [&](usize x, usize y) {
            return (int)blurred.rgba[((y * blurred.size.width) + x) * k_rgba_channels];
        };
        bool rows_match = true;
        bool brightens_rightwards = true;
        for (auto const y : Range<usize>(blurred.size.height)) {
            for (auto const x : Range<usize>(blurred.size.width)) {
                if (Abs(value_at(x, y) - value_at(x, 0)) > k_tolerance) rows_match = false;
                if (x && value_at(x, y) < value_at(x - 1, y) - k_tolerance) brightens_rightwards = false;
            }
        }
        CHECK(rows_match);
        CHECK(brightens_rightwards);
        CHECK_GT(value_at(blurred.size.width - 1uz, 0), value_at(0, 0) + 10);
    }

    return k_success;
}

TEST_CASE(TestDecodeImage) {
    SUBCASE("embedded image") {
        auto const file = EmbeddedDefaultBackground();
        auto const image = TRY(DecodeImage({file.data, file.size}));
        DEFER { image.Free(ImagePixelsAllocator::Instance()); };
        REQUIRE(image.rgba);
        CHECK(image.size.width > 0);
        CHECK(image.size.height > 0);
        CHECK(TRY(ReadImageSize({file.data, file.size})) == image.size);
        CHECK_EQ(image.rgba[3], 255); // JPEGs are always opaque.
        CHECK_EQ(image.rgba[image.NumBytes() - 1], 255);
    }

    SUBCASE("invalid data") {
        CHECK(ReadImageSize({}).HasError());
        CHECK(ReadImageSize("not an image"_s.ToByteSpan()).HasError());
        CHECK(DecodeImage({}).HasError());
        CHECK(DecodeImage("not an image"_s.ToByteSpan()).HasError());
    }

    return k_success;
}

static ImageBytes MakeTestImage(Arena& arena, UiSize size, auto const& pixel_at) {
    ImageBytes const image {
        .rgba = arena.Alloc<u8>((usize)size.width * size.height * k_rgba_channels).data,
        .size = size,
    };
    for (auto const y : Range<u16>(size.height))
        for (auto const x : Range<u16>(size.width))
            StoreToUnaligned(image.rgba + ((((usize)y * size.width) + x) * k_rgba_channels),
                             (u8x4)pixel_at(x, y));
    return image;
}

static u8x4 PixelAt(ImageBytes image, u16 x, u16 y) {
    ASSERT(x < image.size.width && y < image.size.height);
    return LoadUnalignedToType<u8x4>(image.rgba + ((((usize)y * image.size.width) + x) * k_rgba_channels));
}

static bool PixelsEqual(u8x4 a, u8x4 b) { return All(a == b); }

TEST_CASE(TestResizeImage) {
    auto& arena = tester.scratch_arena;

    SUBCASE("solid colour is unchanged") {
        for (auto const colour :
             Array {u8x4 {200, 100, 50, 255}, u8x4 {200, 100, 50, 128}, u8x4 {7, 9, 11, 1}}) {
            auto const image = MakeTestImage(arena, {37, 23}, [&](u16, u16) { return colour; });
            for (auto const new_width : Array<u16, 6> {2, 7, 36, 37, 38, 80}) {
                CAPTURE(new_width);
                auto const resized = ResizeImage(image, new_width, arena, arena);
                REQUIRE(resized);
                CHECK_EQ(resized->size.width, new_width);
                for (auto const y : Range<u16>(resized->size.height))
                    for (auto const x : Range<u16>(resized->size.width))
                        REQUIRE(PixelsEqual(PixelAt(*resized, x, y), colour));
            }
        }
    }

    SUBCASE("halving averages each 2x2 block") {
        auto const image = MakeTestImage(arena, {6, 4}, [](u16 x, u16 y) {
            return u8x4 {(u8)(x * 40), (u8)(y * 60), (u8)(((x * 7) + (y * 13)) * 4), 255};
        });
        auto const resized = ResizeImage(image, 3, arena, arena);
        REQUIRE(resized);
        CHECK(resized->size == UiSize {3, 2});
        for (auto const y : Range<u16>(2)) {
            for (auto const x : Range<u16>(3)) {
                u32 sums[k_rgba_channels] {};
                for (auto const block_y : Range<u16>(2))
                    for (auto const block_x : Range<u16>(2)) {
                        auto const pixel = PixelAt(image, (u16)((x * 2) + block_x), (u16)((y * 2) + block_y));
                        for (auto const channel : Range(k_rgba_channels))
                            sums[channel] += pixel[channel];
                    }
                auto const pixel = PixelAt(*resized, x, y);
                for (auto const channel : Range(k_rgba_channels)) {
                    REQUIRE(sums[channel] % 4 == 0);
                    CHECK_EQ((u32)pixel[channel], sums[channel] / 4);
                }
            }
        }
    }

    SUBCASE("non-integer ratio conserves mean brightness") {
        auto const mean_of_channels = [](ImageBytes image) {
            f64 sums[k_rgba_channels] {};
            for (auto const [byte_index, byte] : Enumerate(image.Bytes()))
                sums[byte_index % k_rgba_channels] += byte;
            Array<f64, k_rgba_channels> means;
            for (auto const channel : Range(k_rgba_channels))
                means[channel] = sums[channel] / (f64)image.NumPixels();
            return means;
        };

        u64 seed = 0x1234;
        auto const image = MakeTestImage(arena, {100, 60}, [&](u16 x, u16 y) {
            auto const noise = RandomU64(seed);
            return u8x4 {(u8)(noise & 0xff), (u8)(x * 2), (u8)((y * 4) ^ ((noise >> 8) & 0x3f)), 255};
        });
        auto const source_means = mean_of_channels(image);

        // The second width also shrinks the height by a ratio that isn't a whole number.
        for (auto const new_width : Array<u16, 3> {37, 55, 93}) {
            CAPTURE(new_width);
            auto const resized = ResizeImage(image, new_width, arena, arena);
            REQUIRE(resized);
            auto const resized_means = mean_of_channels(*resized);
            for (auto const channel : Range(k_rgba_channels))
                CHECK_APPROX_EQ(resized_means[channel], source_means[channel], 1.0);
        }
    }

    SUBCASE("transparent pixels don't bleed their colour") {
        auto const image = MakeTestImage(arena, {2, 2}, [](u16 x, u16) {
            return x == 0 ? u8x4 {255, 0, 0, 255} : u8x4 {0, 255, 0, 0};
        });
        auto const resized = ResizeImage(image, 1, arena, arena);
        REQUIRE(resized);
        CHECK(resized->size == UiSize {1, 1});
        CHECK(PixelsEqual(PixelAt(*resized, 0, 0), u8x4 {255, 0, 0, 128}));
    }

    SUBCASE("fully transparent areas keep their colour") {
        auto const image = MakeTestImage(arena, {4, 4}, [](u16, u16) { return u8x4 {10, 20, 30, 0}; });
        auto const resized = ResizeImage(image, 2, arena, arena);
        REQUIRE(resized);
        CHECK(PixelsEqual(PixelAt(*resized, 1, 1), u8x4 {10, 20, 30, 0}));
    }

    SUBCASE("same size is an exact copy") {
        u64 seed = 0x5678;
        auto const image = MakeTestImage(arena, {31, 17}, [&](u16 x, u16) {
            auto const noise = RandomU64(seed);
            auto const alpha = (u8)(x % 3 == 0 ? 0 : (noise >> 24));
            return u8x4 {(u8)noise, (u8)(noise >> 8), (u8)(noise >> 16), alpha};
        });
        auto const resized = ResizeImage(image, image.size.width, arena, arena);
        REQUIRE(resized);
        CHECK(resized->size == image.size);
        CHECK(resized->rgba != image.rgba);
        CHECK(MemoryIsEqual(resized->rgba, image.rgba, image.NumBytes()));
    }

    SUBCASE("lines one pixel thick") {
        auto const gradient = [](u16 x, u16 y) { return u8x4 {(u8)(x + y), 0, 0, 255}; };

        // 1 wide and tall.
        {
            auto const image = MakeTestImage(arena, {1, 100}, gradient);
            auto const resized = ResizeImage(image, 1, arena, arena);
            REQUIRE(resized);
            CHECK(MemoryIsEqual(resized->rgba, image.rgba, image.NumBytes()));
        }

        // Shrinking a wide image until it's 1 tall.
        {
            auto const image = MakeTestImage(arena, {200, 2}, gradient);
            auto const resized = ResizeImage(image, 100, arena, arena);
            REQUIRE(resized);
            CHECK(resized->size == UiSize {100, 1});
            CHECK(PixelsEqual(PixelAt(*resized, 0, 0), u8x4 {1, 0, 0, 255}));
            CHECK(PixelsEqual(PixelAt(*resized, 99, 0), u8x4 {199, 0, 0, 255}));
        }

        // Shrinking a tall image until it's 1 wide.
        {
            auto const image = MakeTestImage(arena, {2, 100}, gradient);
            auto const resized = ResizeImage(image, 1, arena, arena);
            REQUIRE(resized);
            CHECK(resized->size == UiSize {1, 50});
            CHECK(PixelsEqual(PixelAt(*resized, 0, 49), u8x4 {99, 0, 0, 255}));
        }

        // Too thin to have any pixels left.
        {
            auto const image = MakeTestImage(arena, {100, 1}, gradient);
            CHECK(!ResizeImage(image, 50, arena, arena));
        }

        // Enlarging a single pixel.
        {
            auto const image = MakeTestImage(arena, {1, 1}, [](u16, u16) { return u8x4 {1, 2, 3, 4}; });
            auto const resized = ResizeImage(image, 3, arena, arena);
            REQUIRE(resized);
            CHECK(resized->size == UiSize {3, 3});
            for (auto const y : Range<u16>(3))
                for (auto const x : Range<u16>(3))
                    CHECK(PixelsEqual(PixelAt(*resized, x, y), u8x4 {1, 2, 3, 4}));
        }
    }

    SUBCASE("enlarging interpolates between pixels") {
        auto const image = MakeTestImage(arena, {2, 2}, [](u16 x, u16) {
            return x == 0 ? u8x4 {0, 0, 0, 255} : u8x4 {200, 200, 200, 255};
        });
        auto const resized = ResizeImage(image, 4, arena, arena);
        REQUIRE(resized);
        CHECK(resized->size == UiSize {4, 4});
        for (auto const y : Range<u16>(4)) {
            CHECK(PixelsEqual(PixelAt(*resized, 0, y), u8x4 {0, 0, 0, 255}));
            CHECK(PixelsEqual(PixelAt(*resized, 1, y), u8x4 {50, 50, 50, 255}));
            CHECK(PixelsEqual(PixelAt(*resized, 2, y), u8x4 {150, 150, 150, 255}));
            CHECK(PixelsEqual(PixelAt(*resized, 3, y), u8x4 {200, 200, 200, 255}));
        }
    }

    return k_success;
}

TEST_REGISTRATION(RegisterImageTests) {
    REGISTER_TEST(TestResizeImage);
    REGISTER_TEST(TestDecodeImage);
    REGISTER_TEST(TestBlurZeroHeight);
    REGISTER_TEST(TestBlurTallNarrowImage);
    REGISTER_TEST(TestBlurExtremeAspectRatio);
    REGISTER_TEST(TestBlurMaxRadius);
    REGISTER_TEST(TestBlurPowerOfTwo);
    REGISTER_TEST(TestBlurRealisticSizes);
}
