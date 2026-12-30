// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
//
// This file is based on modified code from dear imgui:
// Copyright (c) 2014-2024 Omar Cornut
// SPDX-License-Identifier: MIT

#include "fonts.hpp"

#include <string.h> // stb_truetype calls memcpy directly in places

#include "base/threading/thread_pool.hpp"

#include "colours.hpp"
#include "draw_list.hpp"

void Fonts::Push(Font* font) {
    ASSERT(font != nullptr);
    Append(font_stack, font);
}

void Fonts::Pop() { ::Pop(font_stack); }

#define STBTT_ifloor(x)    ((int)Floor(x))
#define STBTT_iceil(x)     ((int)Ceil(x))
#define STBTT_sqrt(x)      Sqrt(x)
#define STBTT_pow(x, y)    Pow(x, y)
#define STBTT_fabs(x)      Fabs(x)
#define STBTT_fmod(x, y)   Fmod(x, y)
#define STBTT_cos(x)       Cos(x)
#define STBTT_acos(x)      Acos(x)
#define STBTT_fabs(x)      Fabs(x)
#define STBTT_malloc(x, u) ((void)(u), GlobalAllocOversizeAllowed({(usize)x}).data)
#define STBTT_free(x, u)   ((void)(u), GlobalFreeNoSize(x))
#define STBTT_assert(x)    ASSERT(x)
#define STBTT_strlen(x)    NullTerminatedSize(x)
#define STBTT_memcpy       CopyMemory
#define STBTT_memset       FillMemory

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wconversion"
#pragma clang diagnostic ignored "-Wimplicit-fallthrough"
#pragma clang diagnostic ignored "-Wdouble-promotion"
#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>
#pragma clang diagnostic pop

void FontAtlas::ClearTexData() {
    if (tex_pixels_alpha8) GlobalFreeNoSize(tex_pixels_alpha8);
    if (tex_pixels_rgb_a32) GlobalFreeNoSize(tex_pixels_rgb_a32);
    tex_pixels_alpha8 = nullptr;
    tex_pixels_rgb_a32 = nullptr;
}

void FontAtlas::Clear() {
    ClearTexData();
    ClearAndFree(fonts, arena);
    ClearAndFree(config_data, arena);
    arena.Reset();
}

void FontAtlas::GetTexDataAsAlpha8(unsigned char** out_pixels,
                                   int* out_width,
                                   int* out_height,
                                   int* out_bytes_per_pixel) {
    // Build atlas on demand
    if (tex_pixels_alpha8 == nullptr) {
        auto const built = Build();
        ASSERT(built);
    }

    *out_pixels = tex_pixels_alpha8;
    if (out_width) *out_width = tex_width;
    if (out_height) *out_height = tex_height;
    if (out_bytes_per_pixel) *out_bytes_per_pixel = 1;
}

void FontAtlas::GetTexDataAsRGBA32(unsigned char** out_pixels,
                                   int* out_width,
                                   int* out_height,
                                   int* out_bytes_per_pixel) {
    // Convert to RGBA32 format on demand
    // Although it is likely to be the most commonly used format, our font rendering is 1 channel / 8 bpp
    if (!tex_pixels_rgb_a32) {
        unsigned char* pixels;
        GetTexDataAsAlpha8(&pixels, nullptr, nullptr);
        tex_pixels_rgb_a32 =
            (unsigned int*)GlobalAllocOversizeAllowed({(usize)(tex_width * tex_height * 4)}).data;
        unsigned char const* src = pixels;
        unsigned int* dst = tex_pixels_rgb_a32;
        for (int n = tex_width * tex_height; n > 0; n--)
            *dst++ = Rgba(255, 255, 255, (u8)(*src++) / 255.0f);
    }

    *out_pixels = (unsigned char*)tex_pixels_rgb_a32;
    if (out_width) *out_width = tex_width;
    if (out_height) *out_height = tex_height;
    if (out_bytes_per_pixel) *out_bytes_per_pixel = 4;
}

Font* FontAtlas::AddFont(FontConfig const& font_cfg) {
    ASSERT(font_cfg.font_data != nullptr && font_cfg.font_data_size > 0);
    ASSERT(font_cfg.size_pixels > 0.0f);

    // Create new font
    if (!font_cfg.merge_mode) Append(fonts, arena, arena.New<Font>());

    Append(config_data, arena, font_cfg);
    FontConfig& new_font_cfg = Last(config_data);
    if (!new_font_cfg.dst_font) new_font_cfg.dst_font = Last(fonts);
    if (!new_font_cfg.font_data_reference_only)
        new_font_cfg.font_data =
            arena.Clone(Span<u8 const> {(u8 const*)font_cfg.font_data, font_cfg.font_data_size}).data;

    // Invalidate texture
    ClearTexData();
    return new_font_cfg.dst_font;
}

Font* FontAtlas::AddFontFromMemoryTTF(void* ttf_data,
                                      usize ttf_size,
                                      f32 size_pixels,
                                      FontConfig const& font_cfg_arg,
                                      Span<GlyphRange const> glyph_ranges) {
    FontConfig font_cfg = font_cfg_arg;
    ASSERT(font_cfg.font_data == nullptr);
    font_cfg.font_data = ttf_data;
    font_cfg.font_data_size = ttf_size;
    font_cfg.size_pixels = size_pixels;
    if (glyph_ranges.size) font_cfg.glyph_ranges = glyph_ranges;
    return AddFont(font_cfg);
}

// Custom texture data: white texels at the top left, sampled by filled shapes, then the blur curves below.
// Empty texels separate the parts so that filtering doesn't mix them.
constexpr int k_white_texels_size = 2;
constexpr int k_blur_curve_width = 64;
constexpr int k_blurred_line_rows = 16;
constexpr int k_blurred_edge_row = k_white_texels_size + 1;
constexpr int k_blurred_first_line_row = k_blurred_edge_row + 2;

static void RenderCustomTexData(FontAtlas& atlas, stbrp_rect const& rect);

struct PackedSize {
    int width;
    int height;
};

// Based on mapbox/potpack (ISC). Places rects tallest-first into the free spaces of a roughly square area.
// Empty rects are marked packed without taking space: stb_truetype gives them to repeated missing glyphs.
static PackedSize PackRects(Span<stbrp_rect> rects, Arena& scratch_arena) {
    int area = 0;
    int max_rect_width = 0;
    usize num_non_empty = 0;
    for (auto& rect : rects) {
        ASSERT(rect.w >= 0 && rect.h >= 0);
        if (rect.w == 0 || rect.h == 0) {
            rect.x = 0;
            rect.y = 0;
            rect.was_packed = 1;
            continue;
        }
        area += rect.w * rect.h;
        max_rect_width = Max(max_rect_width, rect.w);
        ++num_non_empty;
    }
    ASSERT(num_non_empty > 0);

    auto const tallest_first = scratch_arena.NewMultiple<stbrp_rect*>(num_non_empty);
    usize num_sorted = 0;
    for (auto& rect : rects)
        if (rect.w != 0 && rect.h != 0) tallest_first[num_sorted++] = &rect;
    Sort(tallest_first, [](stbrp_rect const* a, stbrp_rect const* b) { return a->h > b->h; });

    struct Space {
        int x, y, w, h;
    };
    // Each placement adds at most one space.
    auto const spaces = scratch_arena.NewMultiple<Space>(num_non_empty + 1);
    usize num_spaces = 1;
    spaces[0] = {
        .x = 0,
        .y = 0,
        .w = Max((int)Ceil(Sqrt((f32)area / 0.95f)), max_rect_width),
        .h = LargestRepresentableValue<int>(),
    };

    PackedSize size {};
    for (auto rect : tallest_first) {
        rect->was_packed = 0;
        for (auto space_index = (int)num_spaces - 1; space_index >= 0; --space_index) {
            auto& space = spaces[(usize)space_index];
            if (rect->w > space.w || rect->h > space.h) continue;

            rect->x = space.x;
            rect->y = space.y;
            rect->was_packed = 1;
            size.width = Max(size.width, rect->x + rect->w);
            size.height = Max(size.height, rect->y + rect->h);

            if (rect->w == space.w && rect->h == space.h) {
                space = spaces[--num_spaces];
            } else if (rect->h == space.h) {
                space.x += rect->w;
                space.w -= rect->w;
            } else if (rect->w == space.w) {
                space.y += rect->h;
                space.h -= rect->h;
            } else {
                spaces[num_spaces++] = {
                    .x = space.x + rect->w,
                    .y = space.y,
                    .w = space.w - rect->w,
                    .h = rect->h,
                };
                space.y += rect->h;
                space.h -= rect->h;
            }
            break;
        }
        // The first space is infinitely tall and at least as wide as any rect.
        ASSERT(rect->was_packed);
    }
    return size;
}

struct GlyphsToRender {
    stbtt_fontinfo const* font_info;
    stbtt_pack_range range;
    stbrp_rect* rects;
};

// Thread-safe for different glyphs: each is drawn only inside its own rect of the shared texture.
static void RenderGlyphs(stbtt_pack_context const& shared_context, GlyphsToRender& glyphs) {
    auto context = shared_context; // stb_truetype modifies it while rendering.
    stbtt_PackFontRangesRenderIntoRects(&context, glyphs.font_info, &glyphs.range, 1, glyphs.rects);
}

// Only the first missing glyph of a font is drawn. stb_truetype copies it to the others, but not when it's
// rendered separately from them.
static void CopyMissingGlyphToRepeats(stbtt_fontinfo const& font_info, stbtt_pack_range const& range) {
    stbtt_packedchar const* missing_glyph = nullptr;
    for (auto const char_index : Range(range.num_chars)) {
        if (stbtt_FindGlyphIndex(&font_info, range.array_of_unicode_codepoints[char_index]) != 0) continue;
        auto& packed_char = range.chardata_for_range[char_index];
        if (missing_glyph)
            packed_char = *missing_glyph;
        else
            missing_glyph = &packed_char;
    }
}

bool FontAtlas::Build(ThreadPool* thread_pool) {
    ZoneScoped;
    ASSERT(config_data.size > 0);

    tex_width = tex_height = 0;
    tex_uv_white_pixel = f32x2 {0, 0};
    blur_curve_uvs = {};
    ClearTexData();

    struct FontTempBuildData {
        stbtt_fontinfo font_info;
        stbrp_rect* rects;
        // A single range per font: stb_truetype maps missing codepoints to the missing glyph by index
        // within whichever range it found it, so with multiple ranges it reads out of bounds.
        stbtt_pack_range range;
    };
    Arena scratch_arena {PageAllocator::Instance()};
    auto const tmp_array = scratch_arena.NewMultiple<FontTempBuildData>(config_data.size);

    // Initialize font information early (so we can error without any cleanup) + count glyphs
    u32 total_glyph_count = 0;
    for (u32 input_i = 0; input_i < config_data.size; input_i++) {
        FontConfig& cfg = config_data[input_i];
        FontTempBuildData& tmp = tmp_array[input_i];

        ASSERT(cfg.dst_font && (!cfg.dst_font->IsLoaded() || cfg.dst_font->container_atlas == this));
        int const font_offset = stbtt_GetFontOffsetForIndex((unsigned char*)cfg.font_data, cfg.font_no);
        ASSERT(font_offset >= 0);
        if (!stbtt_InitFont(&tmp.font_info, (unsigned char*)cfg.font_data, font_offset)) return false;

        // Count glyphs
        if (!cfg.glyph_ranges.size) cfg.glyph_ranges = GetGlyphRangesDefault();
        for (auto const& glyph_range : cfg.glyph_ranges)
            total_glyph_count += (glyph_range.end - glyph_range.start) + 1;
    }

    // We don't use stbtt_PackBegin because we do our own packing, so there's no width to give it up front.
    stbtt_pack_context spc {};
    spc.padding = 1;

    u32 buf_packedchars_n = 0;
    u32 buf_rects_n = 0;
    u32 buf_codepoints_n = 0;
    auto const buf_packedchars = scratch_arena.NewMultiple<stbtt_packedchar>(total_glyph_count);
    auto const buf_rects = scratch_arena.NewMultiple<stbrp_rect>(total_glyph_count + 1);
    auto const buf_codepoints = scratch_arena.NewMultiple<int>(total_glyph_count);

    auto& custom_data_rect = Last(buf_rects);
    custom_data_rect = {};
    custom_data_rect.w = k_blur_curve_width + 1;
    custom_data_rect.h = k_blurred_first_line_row + k_blurred_line_rows + 1;

    // First font pass: gather the glyph rectangles.
    for (u32 input_i = 0; input_i < config_data.size; input_i++) {
        FontConfig const& cfg = config_data[input_i];
        FontTempBuildData& tmp = tmp_array[input_i];

        // Setup range
        auto* const codepoints = buf_codepoints.data + buf_codepoints_n;
        u32 glyph_count = 0;
        for (auto const& glyph_range : cfg.glyph_ranges)
            for (auto codepoint = (int)glyph_range.start; codepoint <= (int)glyph_range.end; ++codepoint)
                codepoints[glyph_count++] = codepoint;
        buf_codepoints_n += glyph_count;

        tmp.range = {};
        tmp.range.font_size = cfg.size_pixels;
        tmp.range.array_of_unicode_codepoints = codepoints;
        tmp.range.num_chars = (int)glyph_count;
        tmp.range.chardata_for_range = buf_packedchars.data + buf_packedchars_n;
        buf_packedchars_n += glyph_count;

        tmp.rects = buf_rects.data + buf_rects_n;
        buf_rects_n += glyph_count;
        stbtt_PackSetOversampling(&spc, (unsigned)cfg.oversample_h, (unsigned)cfg.oversample_v);
        int const n = stbtt_PackFontRangesGatherRects(&spc, &tmp.font_info, &tmp.range, 1, tmp.rects);
        ASSERT_EQ((u32)n, glyph_count);
    }
    ASSERT_EQ(buf_rects_n, total_glyph_count);
    ASSERT_EQ(buf_packedchars_n, total_glyph_count);
    ASSERT_EQ(buf_codepoints_n, total_glyph_count);

    auto const packed_size = PackRects(buf_rects, scratch_arena);
    tex_width = packed_size.width;
    tex_height = packed_size.height;

    // Create texture
    tex_pixels_alpha8 = (unsigned char*)GlobalAllocOversizeAllowed({(usize)(tex_width * tex_height)}).data;
    ZeroMemory(tex_pixels_alpha8, (usize)(tex_width * tex_height));
    spc.pixels = tex_pixels_alpha8;
    spc.width = tex_width;
    spc.height = tex_height;
    spc.stride_in_bytes = tex_width;

    // Second pass: render characters. This is nearly all of the work, so it's shared between threads, in
    // batches small enough that none are left waiting long for the last one.
    constexpr int k_glyphs_per_batch = 8;
    auto const batches = scratch_arena.NewMultiple<GlyphsToRender>((total_glyph_count / k_glyphs_per_batch) +
                                                                   config_data.size);
    u32 num_batches = 0;
    for (auto const& tmp : tmp_array) {
        for (int first_char = 0; first_char < tmp.range.num_chars; first_char += k_glyphs_per_batch) {
            auto& batch = batches[num_batches++];
            batch = {.font_info = &tmp.font_info, .range = tmp.range, .rects = tmp.rects + first_char};
            batch.range.array_of_unicode_codepoints += first_char;
            batch.range.chardata_for_range += first_char;
            batch.range.num_chars = Min(k_glyphs_per_batch, tmp.range.num_chars - first_char);
        }
    }
    auto const render_batch = [&](u32 batch_index) { RenderGlyphs(spc, batches[batch_index]); };
    if (thread_pool) {
        // More than this gains little: the parts of the build that aren't shared begin to dominate.
        constexpr u32 k_max_helpers = 7;
        thread_pool->ParallelFor({.num_items = num_batches, .max_helpers = k_max_helpers}, render_batch);
    } else {
        for (auto const batch_index : Range(num_batches))
            render_batch(batch_index);
    }
    for (auto const& tmp : tmp_array)
        CopyMissingGlyphToRepeats(tmp.font_info, tmp.range);

    // Third pass: setup Font and glyphs for runtime
    for (u32 input_i = 0; input_i < config_data.size; input_i++) {
        FontConfig& cfg = config_data[input_i];
        FontTempBuildData const& tmp = tmp_array[input_i];
        Font* dst_font = cfg.dst_font;

        f32 const font_scale = stbtt_ScaleForPixelHeight(&tmp.font_info, cfg.size_pixels);
        int unscaled_ascent;
        int unscaled_descent;
        int unscaled_line_gap;
        stbtt_GetFontVMetrics(&tmp.font_info, &unscaled_ascent, &unscaled_descent, &unscaled_line_gap);

        f32 const ascent = (f32)unscaled_ascent * font_scale;
        f32 const descent = (f32)unscaled_descent * font_scale;
        if (!cfg.merge_mode) {
            dst_font->container_atlas = this;
            dst_font->font_size = cfg.size_pixels;
            dst_font->ascent = ascent;
            dst_font->descent = descent;
            ::Clear(dst_font->glyphs);
        }
        f32 const off_y =
            (cfg.merge_mode && cfg.merge_glyph_center_v) ? (ascent - dst_font->ascent) * 0.5f : 0.0f;

        auto const num_glyphs_from_previous_configs = dst_font->glyphs.size;
        stbtt_pack_range const& range = tmp.range;
        Reserve(dst_font->glyphs, arena, dst_font->glyphs.size + (usize)range.num_chars + 1); // +1 for tab
        for (int char_idx = 0; char_idx < range.num_chars; char_idx += 1) {
            stbtt_packedchar const& pc = range.chardata_for_range[char_idx];
            if (!pc.x0 && !pc.x1 && !pc.y0 && !pc.y1) continue;

            int const codepoint = range.array_of_unicode_codepoints[char_idx];
            if (FindIf(dst_font->glyphs.Items().SubSpan(0, num_glyphs_from_previous_configs),
                       [&](Font::Glyph const& g) { return g.codepoint == codepoint; }))
                continue;

            stbtt_aligned_quad q;
            f32 dummy_x = 0.0f;
            f32 dummy_y = 0.0f;
            stbtt_GetPackedQuad(range.chardata_for_range,
                                tex_width,
                                tex_height,
                                char_idx,
                                &dummy_x,
                                &dummy_y,
                                &q,
                                0);

            Resize(dst_font->glyphs, arena, dst_font->glyphs.size + 1);
            Font::Glyph& glyph = Last(dst_font->glyphs);
            glyph.codepoint = (Char16)codepoint;
            glyph.x0 = q.x0;
            glyph.y0 = q.y0;
            glyph.x1 = q.x1;
            glyph.y1 = q.y1;
            glyph.u0 = q.s0;
            glyph.v0 = q.t0;
            glyph.u1 = q.s1;
            glyph.v1 = q.t1;
            glyph.y0 += (f32)(int)(dst_font->ascent + off_y + 0.5f);
            glyph.y1 += (f32)(int)(dst_font->ascent + off_y + 0.5f);
            glyph.x_advance = (pc.xadvance + cfg.glyph_extra_spacing.x); // Bake spacing into XAdvance
            if (cfg.pixel_snap_h) glyph.x_advance = (f32)(int)(glyph.x_advance + 0.5f);
        }
    }

    for (auto font : fonts)
        font->BuildLookupTable(arena);

    // Render into our custom data block
    RenderCustomTexData(*this, custom_data_rect);

    return true;
}

// Abramowitz and Stegun 7.1.26, accurate to 1.5e-7.
static f32 Erf(f32 x) {
    auto const sign = x < 0 ? -1.0f : 1.0f;
    x = Fabs(x);
    auto const t = 1.0f / (1.0f + (0.3275911f * x));
    auto const polynomial =
        t * (0.254829592f +
             (t * (-0.284496736f + (t * (1.421413741f + (t * (-1.453152027f + (t * 1.061405429f))))))));
    return sign * (1.0f - (polynomial * Exp(-x * x)));
}

static f32 NormalCdf(f32 x) { return 0.5f * (1.0f + Erf(x * 0.70710678f)); }

// The curves are rescaled so that they reach exactly 0 at position 1, rather than the Gaussian's tiny tail.
f32 BlurredEdgeCurve(f32 position) {
    auto const tail = NormalCdf(-3);
    return Clamp01((NormalCdf(3 - (6 * position)) - tail) / (1 - (2 * tail)));
}

f32 BlurredLineCurve(f32 position, f32 core_fraction) {
    core_fraction = Clamp(core_fraction, 0.0f, k_max_blurred_line_core_fraction);
    auto const sigma = (1 - core_fraction) / 3;
    auto const unscaled = [&](f32 p) {
        if (core_fraction == 0) return Exp(-0.5f * (p / sigma) * (p / sigma));
        return NormalCdf((p + core_fraction) / sigma) - NormalCdf((p - core_fraction) / sigma);
    };
    auto const peak = unscaled(0);
    auto const tail = unscaled(1);
    return Clamp01((unscaled(position) - tail) / (peak - tail));
}

static void RenderCustomTexData(FontAtlas& atlas, stbrp_rect const& r) {
    auto const tex_width = atlas.tex_width;
    auto const pixels = atlas.tex_pixels_alpha8;

    for (auto const y : Range(k_white_texels_size))
        for (auto const x : Range(k_white_texels_size))
            pixels[r.x + x + ((r.y + y) * tex_width)] = 0xFF;

    auto const write_curve_row = [&](int row, auto curve) {
        for (auto const column : Range(k_blur_curve_width)) {
            auto const value = curve((f32)column / (f32)(k_blur_curve_width - 1));
            pixels[r.x + column + ((r.y + row) * tex_width)] = (unsigned char)((value * 255.0f) + 0.5f);
        }
    };
    write_curve_row(k_blurred_edge_row, BlurredEdgeCurve);
    for (auto const line_index : Range(k_blurred_line_rows)) {
        auto const core_fraction =
            k_max_blurred_line_core_fraction * (f32)line_index / (f32)(k_blurred_line_rows - 1);
        write_curve_row(k_blurred_first_line_row + line_index,
                        [&](f32 position) { return BlurredLineCurve(position, core_fraction); });
    }

    f32x2 const tex_uv_scale {1.0f / (f32)tex_width, 1.0f / (f32)atlas.tex_height};
    atlas.tex_uv_white_pixel = f32x2 {((f32)r.x + 0.5f) * tex_uv_scale.x, ((f32)r.y + 0.5f) * tex_uv_scale.y};
    auto const row_v = [&](int row) { return ((f32)r.y + (f32)row + 0.5f) * tex_uv_scale.y; };
    atlas.blur_curve_uvs = {
        .u_start = ((f32)r.x + 0.5f) * tex_uv_scale.x,
        .u_end = ((f32)r.x + (f32)k_blur_curve_width - 0.5f) * tex_uv_scale.x,
        .edge_v = row_v(k_blurred_edge_row),
        .first_line_v = row_v(k_blurred_first_line_row),
        .last_line_v = row_v(k_blurred_first_line_row + k_blurred_line_rows - 1),
    };
}

Span<GlyphRange const> FontAtlas::GetGlyphRangesDefaultAudioPlugin() {
    static constexpr auto k_ranges = Array {
        GlyphRange {0x0020, 0x00FF}, // Basic Latin + Latin Supplement
        GlyphRange {0x221E, 0x221E}, // Infinity
        GlyphRange {0x2019, 0x2019}, // Apostrophe
        GlyphRange {0x2026, 0x2026}, // Ellipsis
        GlyphRange {0x203A, 0x203A}, // Single Right-Pointing Angle Quotation Mark
        GlyphRange {0x2013, 0x2014}, // En Dash, Em Dash
    };
    return k_ranges;
}

// Retrieve list of range (2 int per range, values are inclusive)
Span<GlyphRange const> FontAtlas::GetGlyphRangesDefault() {
    static constexpr auto k_ranges = Array {
        GlyphRange {0x0020, 0x00FF}, // Basic Latin + Latin Supplement
    };
    return k_ranges;
}

//-----------------------------------------------------------------------------
// Font
//-----------------------------------------------------------------------------

void Font::BuildLookupTable(Arena& arena) {
    auto const glyph_index = [&](Char16 codepoint) {
        return FindIf(glyphs, [&](Glyph const& glyph) { return glyph.codepoint == codepoint; });
    };

    // FIXME: Needs proper TAB handling but it needs to be contextualized (or we could arbitrary say that each
    // string starts at "column 0" ?)
    if (auto const space_index = glyph_index(' ')) {
        auto tab_glyph = glyphs[*space_index];
        tab_glyph.codepoint = '\t';
        tab_glyph.x_advance *= 4;
        Append(glyphs, arena, tab_glyph);
    }

    // Fonts without the fallback character get an empty glyph for it: zero width, and draws nothing.
    if (!glyph_index(k_fallback_char)) Append(glyphs, arena, Glyph {.codepoint = k_fallback_char});

    Sort(glyphs, [](Glyph const& a, Glyph const& b) { return a.codepoint < b.codepoint; });

    ASSERT(glyphs.size <= LargestRepresentableValue<u16>());
    auto const fallback_index = *glyph_index(k_fallback_char);
    Fill(direct_x_advances, glyphs[fallback_index].x_advance);
    Fill(direct_glyph_indexes, (u16)fallback_index);
    for (auto const [index, glyph] : Enumerate<u16>(glyphs)) {
        if (glyph.codepoint >= k_num_direct_codepoints) break;
        direct_x_advances[glyph.codepoint] = glyph.x_advance;
        direct_glyph_indexes[glyph.codepoint] = index;
    }
}

Font::Glyph const& Font::SearchForGlyph(Char16 c) const {
    auto const index =
        FindBinarySearch(glyphs, [&](Glyph const& glyph) { return (int)glyph.codepoint - (int)c; });
    return glyphs[index ? *index : direct_glyph_indexes[k_fallback_char]];
}

char const*
Font::CalcWordWrapPositionA(f32 scale, char const* text, char const* text_end, f32 wrap_width) const {
    // Simple word-wrapping for English, not full-featured.
    // FIXME: Much possible improvements (don't cut things like "word !", "word!!!" but cut within "word,,,,",
    // more sensible support for punctuations, support for Unicode punctuations, etc.)

    // For references, possible wrap point marked with ^
    //  "aaa bbb, ccc,ddd. eee   fff. ggg!"
    //      ^    ^    ^   ^   ^__    ^    ^

    // List of hardcoded separators: .,;!?'"

    // Skip extra blanks after a line returns (that includes not counting them in width computation)
    // e.g. "Hello    world" --> "Hello" "World"

    // Cut words that cannot possibly fit within one line.
    // e.g.: "The tropical fish" with ~5 characters worth of width --> "The tr" "opical" "fish"

    f32 line_width = 0.0f;
    f32 word_width = 0.0f;
    f32 blank_width = 0.0f;

    char const* word_end = text;
    char const* prev_word_end = nullptr;
    bool inside_word = true;
    bool after_wrap_punctuation = false;

    char const* s = text;
    while (s < text_end) {
        auto c = (unsigned int)*s;
        char const* next_s;
        if (c < 0x80)
            next_s = s + 1;
        else
            next_s = s + Utf8CharacterToUtf32(&c, s, text_end, k_max_u16_codepoint);
        if (c == 0) break;

        if (c < 32) {
            if (c == '\n') {
                line_width = word_width = blank_width = 0.0f;
                inside_word = true;
                s = next_s;
                continue;
            }
            if (c == '\r') {
                s = next_s;
                continue;
            }
        }

        f32 const char_width = GetCharAdvance((Char16)c) * scale;
        if (IsSpaceU32(c)) {
            if (inside_word) {
                line_width += blank_width;
                blank_width = 0.0f;
            }
            blank_width += char_width;
            inside_word = false;
            after_wrap_punctuation = false;
        } else {
            bool const is_wrap_punctuation =
                c == '.' || c == ',' || c == ';' || c == '!' || c == '?' || c == '\"';
            word_width += char_width;
            // Punctuation runs like "..." or "\"." stay together so a line never starts with punctuation.
            if (inside_word || (is_wrap_punctuation && after_wrap_punctuation)) {
                word_end = next_s;
            } else {
                prev_word_end = word_end;
                line_width += word_width + blank_width;
                word_width = blank_width = 0.0f;
            }

            // Allow wrapping after punctuation.
            inside_word = !is_wrap_punctuation;
            after_wrap_punctuation = is_wrap_punctuation;
        }

        // We ignore blank width at the end of the line (they can be skipped)
        if (line_width + word_width >= wrap_width) {
            // Words that cannot possibly fit within an entire line will be cut anywhere.
            if (word_width < wrap_width) s = prev_word_end ? prev_word_end : word_end;
            break;
        }

        s = next_s;
    }

    return s;
}

f32x2 Font::CalcTextSize(String str, TextSizeOptions const& options) const {
    auto text_begin = str.data;
    auto text_end = End(str);

    auto size = options.font_size == 0 ? font_size : options.font_size;

    f32 const line_height = size;
    f32 const scale = size / font_size;

    auto text_size = f32x2 {0, 0};
    f32 line_width = 0.0f;

    bool const word_wrap_enabled = (options.wrap_width > 0.0f);
    char const* word_wrap_eol = nullptr;

    char const* s = text_begin;
    while (s < text_end) {
        if (word_wrap_enabled) {
            // Calculate how far we can render. Requires two passes on the string data but keeps the code
            // simple and not intrusive for what's essentially an uncommon feature.
            if (!word_wrap_eol) {
                word_wrap_eol = CalcWordWrapPositionA(scale, s, text_end, options.wrap_width - line_width);
                if (word_wrap_eol == s) // Wrap_width is too small to fit anything. Force displaying 1
                                        // character to minimize the height discontinuity.
                    word_wrap_eol++; // +1 may not be a character start point in UTF-8 but it's ok because we
                                     // use s >= word_wrap_eol below
            }

            if (s >= word_wrap_eol) {
                if (text_size.x < line_width) text_size.x = line_width;
                text_size.y += line_height;
                line_width = 0.0f;
                word_wrap_eol = nullptr;

                // Wrapping skips upcoming blanks
                while (s < text_end) {
                    char const c = *s;
                    if (IsSpaceU32((unsigned)c)) {
                        s++;
                    } else if (c == '\n') {
                        s++;
                        break;
                    } else {
                        break;
                    }
                }
                continue;
            }
        }

        // Decode and advance source
        char const* prev_s = s;
        auto c = (unsigned int)*s;
        if (c < 0x80) {
            s += 1;
        } else {
            s += Utf8CharacterToUtf32(&c, s, text_end, k_max_u16_codepoint);
            if (c == 0) break;
        }

        if (c < 32) {
            if (c == '\n') {
                text_size.x = Max(text_size.x, line_width);
                text_size.y += line_height;
                line_width = 0.0f;
                continue;
            }
            if (c == '\r') continue;
        }

        f32 const char_width = GetCharAdvance((Char16)c) * scale;
        if (line_width + char_width >= options.max_width) {
            s = prev_s;
            break;
        }

        line_width += char_width;
    }

    if (text_size.x < line_width) text_size.x = line_width;

    if (line_width > 0 || text_size.y == 0.0f) text_size.y += line_height;

    if (options.remaining) *options.remaining = s;

    return text_size;
}

f32 Font::LargestStringWidth(f32 pad, void* items, int num, String (*GetStr)(void* items, int index)) const {
    f32 result = 0;
    for (auto const i : Range(num)) {
        auto str = GetStr(items, i);
        auto len = CalcTextSize(str, {.font_size = font_size}).x;
        if (len > result) result = len;
    }
    return (f32)(int)(result + (pad * 2));
}

f32 Font::LargestStringWidth(f32 pad, Span<String const> strs) const {
    auto str_get = [](void* items, int index) -> String {
        auto strs = (String const*)items;
        return strs[index];
    };

    return LargestStringWidth(pad, (void*)strs.data, (int)strs.size, str_get);
}

void Font::RenderChar(DrawList* draw_list, f32 size, f32x2 pos, u32 col, Char16 c) const {
    if (c == ' ' || c == '\t' || c == '\n' ||
        c == '\r') // Match behavior of RenderText(), those 4 codepoints are hard-coded.
        return;
    auto const& glyph = FindGlyph(c);
    f32 const scale = (size >= 0.0f) ? (size / font_size) : 1.0f;
    pos.x = Floor(pos.x + 0.5f) + display_offset.x;
    pos.y = Floor(pos.y + 0.5f) + display_offset.y;
    f32x2 const pos_tl {pos.x + (glyph.x0 * scale), pos.y + (glyph.y0 * scale)};
    f32x2 const pos_br {pos.x + (glyph.x1 * scale), pos.y + (glyph.y1 * scale)};
    draw_list->PrimReserve(6, 4);
    draw_list->PrimRectUV(pos_tl, pos_br, f32x2 {glyph.u0, glyph.v0}, f32x2 {glyph.u1, glyph.v1}, col);
}

static f32 LineAlignmentOffset(MultilineTextAlignment alignment, f32 wrap_width, f32 line_width) {
    switch (alignment) {
        case MultilineTextAlignment::Left: return 0;
        case MultilineTextAlignment::Centre: return (wrap_width - line_width) * 0.5f;
        case MultilineTextAlignment::Right: return wrap_width - line_width;
    }
    return 0;
}

static f32 CalcLineWidth(Font const& font, f32 scale, char const* s, char const* text_end, f32 wrap_width) {
    f32 line_width = 0;
    bool const word_wrap_enabled = (wrap_width > 0.0f);
    char const* word_wrap_eol = nullptr;

    while (s < text_end) {
        if (word_wrap_enabled) {
            if (!word_wrap_eol) {
                word_wrap_eol = font.CalcWordWrapPositionA(scale, s, text_end, wrap_width - line_width);
                if (word_wrap_eol == s) word_wrap_eol++;
            }
            if (s >= word_wrap_eol) break;
        }

        auto c = (unsigned int)*s;
        if (c < 0x80)
            s += 1;
        else {
            s += Utf8CharacterToUtf32(&c, s, text_end, k_max_u16_codepoint);
            if (c == 0) break;
        }

        if (c == '\n') break;
        if (c < 32) continue;

        line_width += font.GetCharAdvance((Char16)c) * scale;
    }
    return line_width;
}

void Font::RenderText(DrawList* draw_list,
                      f32 size,
                      f32x2 pos,
                      u32 col,
                      f32x4 const& clip_rect,
                      String text,
                      f32 wrap_width,
                      bool cpu_fine_clip,
                      MultilineTextAlignment multiline_alignment,
                      f32 multiline_alignment_width) const {
    // Align to be pixel perfect
    pos.x = Floor(pos.x + 0.5f) + display_offset.x;
    pos.y = Floor(pos.y + 0.5f) + display_offset.y;
    f32 x = pos.x;
    f32 y = pos.y;
    if (y > clip_rect.w) return;

    f32 const scale = size / font_size;
    f32 const line_height = font_size * scale;
    bool const word_wrap_enabled = (wrap_width > 0.0f);
    char const* word_wrap_eol = nullptr;
    // Alignment width defaults to wrap_width but can be overridden (e.g. to the box rect width)
    // so that per-line centering is relative to the actual box, not the wrap boundary.
    f32 const align_width = multiline_alignment_width > 0 ? multiline_alignment_width : wrap_width;
    bool const needs_line_alignment = multiline_alignment != MultilineTextAlignment::Left && align_width > 0;

    // Skip non-visible lines
    auto s = text.data;
    auto text_end = text.data + text.size;
    if (!word_wrap_enabled && y + line_height < clip_rect.y)
        while (s < text_end && *s != '\n') // Fast-forward to next line
            s++;

    f32 line_x_offset = 0;
    if (needs_line_alignment) {
        line_x_offset = LineAlignmentOffset(multiline_alignment,
                                            align_width,
                                            CalcLineWidth(*this, scale, s, text_end, wrap_width));
        x += line_x_offset;
    }

    // Reserve vertices for remaining worse case (over-reserving is useful and easily amortized)
    auto const vtx_count_max = (u32)(text_end - s) * 4;
    auto const idx_count_max = (u32)(text_end - s) * 6;
    auto const idx_expected_size = draw_list->idx_buffer.size + idx_count_max;
    draw_list->PrimReserve(idx_count_max, vtx_count_max);

    DrawVert* vtx_write = draw_list->vtx_write_ptr;
    DrawIdx* idx_write = draw_list->idx_write_ptr;
    unsigned int vtx_current_idx = draw_list->vtx_current_idx;

    while (s < text_end) {
        if (word_wrap_enabled) {
            // Calculate how far we can render. Requires two passes on the string data but keeps the code
            // simple and not intrusive for what's essentially an uncommon feature.
            if (!word_wrap_eol) {
                word_wrap_eol =
                    CalcWordWrapPositionA(scale, s, text_end, wrap_width - (x - pos.x - line_x_offset));
                if (word_wrap_eol == s) // Wrap_width is too small to fit anything. Force displaying 1
                                        // character to minimize the height discontinuity.
                    word_wrap_eol++; // +1 may not be a character start point in UTF-8 but it's ok because we
                                     // use s >= word_wrap_eol below
            }

            if (s >= word_wrap_eol) {
                x = pos.x;
                y += line_height;
                word_wrap_eol = nullptr;
                line_x_offset = 0;

                // Wrapping skips upcoming blanks
                while (s < text_end) {
                    char const c = *s;
                    if (IsSpaceU32((unsigned)c)) {
                        s++;
                    } else if (c == '\n') {
                        s++;
                        break;
                    } else {
                        break;
                    }
                }
                if (needs_line_alignment) {
                    line_x_offset = LineAlignmentOffset(multiline_alignment,
                                                        align_width,
                                                        CalcLineWidth(*this, scale, s, text_end, wrap_width));
                    x += line_x_offset;
                }
                continue;
            }
        }

        // Decode and advance source
        auto c = (unsigned int)*s;
        if (c < 0x80) {
            s += 1;
        } else {
            s += Utf8CharacterToUtf32(&c, s, text_end, k_max_u16_codepoint);
            if (c == 0) break;
        }

        if (c < 32) {
            if (c == '\n') {
                x = pos.x;
                y += line_height;
                line_x_offset = 0;

                if (y > clip_rect.w) break;
                if (!word_wrap_enabled && y + line_height < clip_rect.y)
                    while (s < text_end && *s != '\n') // Fast-forward to next line
                        s++;
                if (needs_line_alignment) {
                    line_x_offset = LineAlignmentOffset(multiline_alignment,
                                                        align_width,
                                                        CalcLineWidth(*this, scale, s, text_end, wrap_width));
                    x += line_x_offset;
                }
                continue;
            }
            if (c == '\r') continue;
        }

        auto const& glyph = FindGlyph((Char16)c);
        auto const char_width = glyph.x_advance * scale;

        // Arbitrarily assume that both space and tabs are empty glyphs as an optimization
        if (c != ' ' && c != '\t') {
            // We don't do a second finer clipping test on the Y axis as we've already skipped anything
            // before clip_rect.y and exit once we pass clip_rect.w
            f32 x1 = x + (glyph.x0 * scale);
            f32 x2 = x + (glyph.x1 * scale);
            f32 y1 = y + (glyph.y0 * scale);
            f32 y2 = y + (glyph.y1 * scale);
            if (x1 <= clip_rect.z && x2 >= clip_rect.x) {
                // Render a character
                f32 u1 = glyph.u0;
                f32 v1 = glyph.v0;
                f32 u2 = glyph.u1;
                f32 v2 = glyph.v1;

                // CPU side clipping used to fit text in their frame when the frame is too small. Only
                // does clipping for axis aligned quads.
                if (cpu_fine_clip) {
                    if (x1 < clip_rect.x) {
                        u1 = u1 + ((1.0f - ((x2 - clip_rect.x) / (x2 - x1))) * (u2 - u1));
                        x1 = clip_rect.x;
                    }
                    if (y1 < clip_rect.y) {
                        v1 = v1 + ((1.0f - ((y2 - clip_rect.y) / (y2 - y1))) * (v2 - v1));
                        y1 = clip_rect.y;
                    }
                    if (x2 > clip_rect.z) {
                        u2 = u1 + (((clip_rect.z - x1) / (x2 - x1)) * (u2 - u1));
                        x2 = clip_rect.z;
                    }
                    if (y2 > clip_rect.w) {
                        v2 = v1 + (((clip_rect.w - y1) / (y2 - y1)) * (v2 - v1));
                        y2 = clip_rect.w;
                    }
                    if (y1 >= y2) {
                        x += char_width;
                        continue;
                    }
                }

                // We are NOT calling PrimRectUV() here because non-inlined causes too much overhead in a
                // debug build. Inlined here:
                {
                    idx_write[0] = (DrawIdx)vtx_current_idx;
                    idx_write[1] = (DrawIdx)(vtx_current_idx + 1);
                    idx_write[2] = (DrawIdx)(vtx_current_idx + 2);
                    idx_write[3] = (DrawIdx)vtx_current_idx;
                    idx_write[4] = (DrawIdx)(vtx_current_idx + 2);
                    idx_write[5] = (DrawIdx)(vtx_current_idx + 3);
                    vtx_write[0].pos.x = x1;
                    vtx_write[0].pos.y = y1;
                    vtx_write[0].col = col;
                    vtx_write[0].uv.x = u1;
                    vtx_write[0].uv.y = v1;
                    vtx_write[1].pos.x = x2;
                    vtx_write[1].pos.y = y1;
                    vtx_write[1].col = col;
                    vtx_write[1].uv.x = u2;
                    vtx_write[1].uv.y = v1;
                    vtx_write[2].pos.x = x2;
                    vtx_write[2].pos.y = y2;
                    vtx_write[2].col = col;
                    vtx_write[2].uv.x = u2;
                    vtx_write[2].uv.y = v2;
                    vtx_write[3].pos.x = x1;
                    vtx_write[3].pos.y = y2;
                    vtx_write[3].col = col;
                    vtx_write[3].uv.x = u1;
                    vtx_write[3].uv.y = v2;
                    vtx_write += 4;
                    vtx_current_idx += 4;
                    idx_write += 6;
                }
            }
        }

        x += char_width;
    }

    // Give back unused vertices
    Resize(draw_list->vtx_buffer, (u32)(vtx_write - draw_list->vtx_buffer.data));
    Resize(draw_list->idx_buffer, (u32)(idx_write - draw_list->idx_buffer.data));
    draw_list->cmd_buffer[draw_list->cmd_buffer.size - 1].elem_count -=
        (unsigned)(idx_expected_size - draw_list->idx_buffer.size);
    draw_list->vtx_write_ptr = vtx_write;
    draw_list->idx_write_ptr = idx_write;
    draw_list->vtx_current_idx = (unsigned int)draw_list->vtx_buffer.size;
}

// Tests
// ============================================================

#include "base/testing/test_framework.hpp"

#include "build_resources/embedded_files.h"

TEST_CASE(TestFontAtlasThreadedBuild) {
    ThreadPool pool;
    pool.Init("test", 3u);

    // The missing codepoints are spread out so that they're rendered in different batches.
    static constexpr auto k_ranges = Array {
        GlyphRange {0x20, 0xFF},
        GlyphRange {0xE000, 0xE001},
        GlyphRange {0x2013, 0x2026},
        GlyphRange {0xE010, 0xE030},
    };
    static constexpr auto k_icon_ranges = Array {GlyphRange {0xF000, 0xF040}};

    auto const add_fonts = [](FontAtlas& atlas, f32 size) {
        auto const add =
            [&](BinaryData ttf, f32 font_size, FontConfig config, Span<GlyphRange const> ranges) {
                config.font_data_reference_only = true;
                atlas.AddFontFromMemoryTTF((void*)ttf.data, ttf.size, font_size, config, ranges);
            };
        add(EmbeddedRoboto(), size, {}, k_ranges);
        add(EmbeddedFontAwesome(), size, {.merge_mode = true}, k_icon_ranges);
        add(EmbeddedRobotoItalic(), size * 0.8f, {.oversample_h = 1}, k_ranges);
        add(EmbeddedOutfitSemiBold(), size * 2, {.oversample_h = 2, .oversample_v = 2}, k_ranges);
    };

    for (auto const size : Array {7.3f, 16.0f, 33.3f}) {
        FontAtlas serial;
        add_fonts(serial, size);
        REQUIRE(serial.Build());

        for (auto const _ : Range(5)) {
            FontAtlas threaded;
            add_fonts(threaded, size);
            REQUIRE(threaded.Build(&pool));

            REQUIRE_EQ(threaded.tex_width, serial.tex_width);
            REQUIRE_EQ(threaded.tex_height, serial.tex_height);
            auto const num_pixels = (usize)(serial.tex_width * serial.tex_height);
            CHECK(MemoryIsEqual(threaded.tex_pixels_alpha8, serial.tex_pixels_alpha8, num_pixels));

            REQUIRE_EQ(threaded.fonts.size, serial.fonts.size);
            for (auto const font_index : Range(serial.fonts.size)) {
                auto const& a = *threaded.fonts[font_index];
                auto const& b = *serial.fonts[font_index];
                REQUIRE_EQ(a.glyphs.size, b.glyphs.size);
                for (auto const glyph_index : Range(b.glyphs.size)) {
                    auto const& glyph_a = a.glyphs[glyph_index];
                    auto const& glyph_b = b.glyphs[glyph_index];
                    REQUIRE_EQ(glyph_a.codepoint, glyph_b.codepoint);
                    REQUIRE_EQ(glyph_a.x_advance, glyph_b.x_advance);
                    REQUIRE(All(f32x4 {glyph_a.x0, glyph_a.y0, glyph_a.x1, glyph_a.y1} ==
                                f32x4 {glyph_b.x0, glyph_b.y0, glyph_b.x1, glyph_b.y1}));
                    REQUIRE(All(f32x4 {glyph_a.u0, glyph_a.v0, glyph_a.u1, glyph_a.v1} ==
                                f32x4 {glyph_b.u0, glyph_b.v0, glyph_b.u1, glyph_b.v1}));
                }
            }

            // Repeated missing glyphs all look like the first one.
            auto const& first_missing = serial.fonts[0]->FindGlyph(0xE000);
            auto const& last_missing = serial.fonts[0]->FindGlyph(0xE030);
            REQUIRE_EQ(first_missing.codepoint, 0xE000);
            REQUIRE_EQ(last_missing.codepoint, 0xE030);
            CHECK_EQ(last_missing.u0, first_missing.u0);
            CHECK_EQ(last_missing.v1, first_missing.v1);
        }
    }

    return k_success;
}

TEST_CASE(TestFontAtlas) {
    FontAtlas atlas;

    // The atlas is rebuilt at a new size whenever the window is resized.
    for (auto const size : Array {16.0f, 40.0f, 12.0f}) {
        atlas.Clear();
        CHECK_EQ(atlas.fonts.size, 0u);

        auto const add_font = [&](FontConfig const& config, Span<GlyphRange const> ranges) {
            auto const ttf = EmbeddedRoboto();
            return atlas.AddFontFromMemoryTTF((void*)ttf.data, ttf.size, size, config, ranges);
        };

        constexpr auto k_letters = Array {GlyphRange {' ', 'Z'}};
        constexpr auto k_extra = Array {GlyphRange {'Y', 'z'}, GlyphRange {0x2026, 0x2026}};
        auto const merged = add_font({.font_data_reference_only = true}, k_letters);
        CHECK(add_font({.font_data_reference_only = true, .merge_mode = true}, k_extra) == merged);
        auto const copied = add_font({}, k_letters);
        REQUIRE_EQ(atlas.fonts.size, 2u);

        unsigned char* pixels {};
        int width {};
        int height {};
        atlas.GetTexDataAsRGBA32(&pixels, &width, &height);
        CHECK(pixels != nullptr);
        CHECK(width > 0 && height > 0);
        atlas.ClearTexData();

        for (auto const codepoint : Array {(Char16)'A', (Char16)'Z', (Char16)'z', (Char16)0x2026}) {
            auto const& glyph = merged->FindGlyph(codepoint);
            CHECK_EQ(glyph.codepoint, codepoint);
            CHECK_EQ(merged->GetCharAdvance(codepoint), glyph.x_advance);
        }
        CHECK_EQ(merged->GetCharAdvance('\t'), merged->GetCharAdvance(' ') * 4);

        // Both configs have these, but only the first one's glyphs are used.
        for (auto const codepoint : Array {(Char16)'Y', (Char16)'Z'})
            CHECK_EQ(CountIf(merged->glyphs, [&](Font::Glyph const& g) { return g.codepoint == codepoint; }),
                     1u);

        CHECK_EQ(copied->GetCharAdvance('A'), merged->GetCharAdvance('A'));
        CHECK_EQ(copied->FindGlyph('z').codepoint, Font::k_fallback_char);
    }

    return k_success;
}

TEST_CASE(TestFontGlyphLookup) {
    constexpr auto k_codepoints = Array<Char16, 8> {' ', 'A', 0xFF, 0x100, 0x221E, 0xE000, 0xF8FF, 0xFFFF};

    for (auto const has_fallback : Array {true, false}) {
        CAPTURE(has_fallback);
        Font font {};
        for (auto const codepoint : k_codepoints)
            Append(font.glyphs, tester.scratch_arena, {.codepoint = codepoint, .x_advance = (f32)codepoint});
        if (has_fallback)
            Append(font.glyphs, tester.scratch_arena, {.codepoint = Font::k_fallback_char, .x_advance = 5});
        font.BuildLookupTable(tester.scratch_arena);

        for (auto const codepoint : Range<u32>(k_max_u16_codepoint + 1)) {
            auto const& glyph = font.FindGlyph((Char16)codepoint);
            if (codepoint == '\t') {
                REQUIRE_EQ(glyph.x_advance, 4.0f * ' ');
            } else if (Contains(k_codepoints, (Char16)codepoint)) {
                REQUIRE_EQ(glyph.codepoint, codepoint);
                REQUIRE_EQ(glyph.x_advance, (f32)codepoint);
            } else {
                REQUIRE_EQ(glyph.codepoint, Font::k_fallback_char);
                REQUIRE_EQ(glyph.x_advance, has_fallback ? 5.0f : 0.0f);
            }
        }
    }

    return k_success;
}

TEST_CASE(TestPackRects) {
    Arena arena {PageAllocator::Instance()};
    u64 seed = 1234;

    for (auto const num_rects : Array {1u, 2u, 50u, 1500u}) {
        auto const rects = arena.NewMultiple<stbrp_rect>(num_rects);
        for (auto& rect : rects) {
            rect = {};
            // Like glyphs: many sharing a height, with some outliers.
            rect.w = RandomIntInRange(seed, 1, 60);
            rect.h = RandomIntInRange(seed, 0, 3) == 0 ? RandomIntInRange(seed, 1, 80) : 20;
        }
        // Repeated missing glyphs.
        if (num_rects > 2) rects[1] = rects[num_rects - 1] = {};
        int area = 0;
        for (auto const& rect : rects)
            area += rect.w * rect.h;

        auto const size = PackRects(rects, arena);
        CHECK_GTE(size.width * size.height, area);

        for (auto const index : Range(num_rects)) {
            auto const& a = rects[index];
            REQUIRE(a.was_packed);
            if (a.w == 0) continue;
            CHECK(a.x >= 0 && a.y >= 0);
            CHECK_LTE(a.x + a.w, size.width);
            CHECK_LTE(a.y + a.h, size.height);
            for (auto const other_index : Range(index + 1, num_rects)) {
                auto const& b = rects[other_index];
                auto const overlaps =
                    a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
                REQUIRE(!overlaps);
            }
        }

        if (num_rects >= 1000) CHECK_GT((f32)area / (f32)(size.width * size.height), 0.9f);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterFontsTests) {
    REGISTER_TEST(TestFontAtlas);
    REGISTER_TEST(TestFontAtlasThreadedBuild);
    REGISTER_TEST(TestFontGlyphLookup);
    REGISTER_TEST(TestPackRects);
}

// Benchmarks
// ============================================================

#include "base/testing/benchmark_framework.hpp"

constexpr String k_benchmark_text =
    "Floe is a sample library platform. Load instruments from different libraries, layer them together, and "
    "transform them with effects. Caf\u00e9, na\u00efve \u2013 it\u2019s all 100% customisable: attack, decay, "
    "sustain & release\u2026"_s;

BENCHMARK_FN void BenchmarkCalcTextSize(f32 wrap_width) {
    FontAtlas atlas;
    auto const ttf = EmbeddedRoboto();
    auto const font = atlas.AddFontFromMemoryTTF((void*)ttf.data,
                                                 ttf.size,
                                                 16,
                                                 {.font_data_reference_only = true},
                                                 FontAtlas::GetGlyphRangesDefaultAudioPlugin());
    auto const built = atlas.Build();
    ASSERT(built);
    for (auto const _ : Range(1'000'000)) {
        auto size = font->CalcTextSize(k_benchmark_text, {.wrap_width = wrap_width});
        benchmarks::DoNotOptimise(size);
    }
}

BENCHMARK_REGISTRATION(RegisterFontsBenchmarks) {
    REGISTER_BENCHMARK_NAMED([]() { BenchmarkCalcTextSize(0); }, "CalcTextSize/SingleLine");
    REGISTER_BENCHMARK_NAMED([]() { BenchmarkCalcTextSize(300); }, "CalcTextSize/Wrapped");
}
