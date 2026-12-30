// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
//
// This file is based on modified code from dear imgui:
// Copyright (c) 2014-2024 Omar Cornut
// SPDX-License-Identifier: MIT

#pragma once

#include "base/foundation/foundation.hpp"
#include "base/os/misc.hpp"

using Char16 = u16;
constexpr u32 k_max_u16_codepoint = 0xFFFF;

struct DrawList;
struct Font;
struct ThreadPool;
enum class MultilineTextAlignment : u8 { Left, Centre, Right };

struct GlyphRange {
    Char16 start;
    Char16 end; // inclusive
};

struct FontConfig {
    bool font_data_reference_only = false; // If true, font_data must remain valid until Build().
    void* font_data = nullptr;
    usize font_data_size = 0;
    int font_no = 0; // Index of font within TTF file
    f32 size_pixels = 0.0f; // Size in pixels for rasterizer

    // Rasterize at higher quality for sub-pixel positioning. We don't use sub-pixel
    int oversample_h = 3;
    int oversample_v = 1;

    // Align every glyph to pixel boundary. Useful e.g. if you are merging a non-pixel aligned font a pixel
    // font. If enabled, you can set oversample_h/v to 1.
    bool pixel_snap_h = false;
    f32x2 glyph_extra_spacing = {}; // Extra spacing (in pixels) between glyphs.
    Span<GlyphRange const> glyph_ranges = {}; // Must remain valid until Build(). Usually static data.

    // Merge into previous Font, so you can combine multiple inputs font into one Font (e.g. ASCII font +
    // icons + Japanese glyphs).
    bool merge_mode = false;

    // When merging (multiple FontInput for one Font), vertically center new glyphs instead of aligning their
    // baseline
    bool merge_glyph_center_v = false;

    char name[32] {}; // debug only
    Font* dst_font = nullptr;
};

struct FontAtlas {
    ~FontAtlas() { ClearTexData(); }

    Font* AddFont(FontConfig const& font_cfg);

    // Copies ttf_data unless font_data_reference_only is set.
    Font* AddFontFromMemoryTTF(void* ttf_data,
                               usize ttf_size,
                               f32 size_pixels,
                               FontConfig const& font_cfg = {},
                               Span<GlyphRange const> glyph_ranges = {});

    // Clear the CPU-side texture data. Saves RAM once the texture has been copied to graphics memory.
    void ClearTexData();

    // Clear everything, including the fonts.
    void Clear();

    void GetTexDataAsAlpha8(unsigned char** out_pixels,
                            int* out_width,
                            int* out_height,
                            int* out_bytes_per_pixel = nullptr); // 1 byte per-pixel

    void GetTexDataAsRGBA32(unsigned char** out_pixels,
                            int* out_width,
                            int* out_height,
                            int* out_bytes_per_pixel = nullptr); // 4 bytes-per-pixel

    static Span<GlyphRange const> GetGlyphRangesDefault(); // Basic Latin, Extended Latin
    static Span<GlyphRange const> GetGlyphRangesDefaultAudioPlugin();

    ALWAYS_INLINE Font* operator[](u32 i) { return fonts[i]; }
    ALWAYS_INLINE Font const* operator[](u32 i) const { return fonts[i]; }

    unsigned char* tex_pixels_alpha8 = nullptr;
    unsigned int* tex_pixels_rgb_a32 = nullptr;

    int tex_width = 0;
    int tex_height = 0;

    f32x2 tex_uv_white_pixel = {}; // Texture coordinates to a white pixel

    // Gaussian blur curves, sampled per pixel so that blurred edges are smooth rather than linear between
    // vertices. Each row runs from u_start (curve position 0) to u_end (position 1).
    struct BlurCurveUvs {
        f32 u_start;
        f32 u_end;
        f32 edge_v; // BlurredEdgeCurve
        f32 first_line_v; // BlurredLineCurve, core_fraction 0
        f32 last_line_v; // BlurredLineCurve, core_fraction k_max_blurred_line_core_fraction
    };
    BlurCurveUvs blur_curve_uvs = {};

    // Owns the fonts and everything they point to. The texture pixels are separate because they're freed
    // earlier.
    Arena arena {PageAllocator::Instance()};
    ArrayList<Font*> fonts = {};

    ArrayList<FontConfig> config_data = {}; // Private

    // Build pixels data. The GetTexData*** functions call this if it hasn't been done already. If there's a
    // thread pool, its free threads help. The result is identical either way.
    bool Build(ThreadPool* thread_pool = nullptr);
};

// A straight edge blurred with a Gaussian. Position 0 is 3 standard deviations inside the edge (opaque), 0.5
// is on the edge, and 1 is 3 standard deviations outside (transparent).
f32 BlurredEdgeCurve(f32 position);

// A line blurred with a Gaussian, across one side, scaled so the middle is opaque. Position 0 is the centre
// of the line, and 1 is 3 standard deviations beyond its edge. core_fraction is how much of that distance is
// the line itself; at 0 the curve is a Gaussian.
f32 BlurredLineCurve(f32 position, f32 core_fraction);
constexpr f32 k_max_blurred_line_core_fraction = 0.9f;

// Font runtime data and rendering
struct Font {
    struct Glyph {
        Char16 codepoint;
        f32 x_advance;
        f32 x0, y0, x1, y1;
        f32 u0, v0, u1, v1; // Texture coordinates
    };

    // Call once, after adding all glyphs. Everything that measures or draws text needs it.
    void BuildLookupTable(Arena& arena);
    ALWAYS_INLINE Glyph const& FindGlyph(Char16 c) const {
        if (c < k_num_direct_codepoints) [[likely]]
            return glyphs.data[direct_glyph_indexes.data[c]];
        return SearchForGlyph(c);
    }
    ALWAYS_INLINE f32 GetCharAdvance(Char16 c) const {
        if (c < k_num_direct_codepoints) [[likely]]
            return direct_x_advances.data[c];
        return SearchForGlyph(c).x_advance;
    }
    Glyph const& SearchForGlyph(Char16 c) const; // Private
    bool IsLoaded() const { return container_atlas != nullptr; }

    struct TextSizeOptions {
        // 0 means use the font's default size.
        f32 font_size = 0;
        // Stops rendering after a certain width. FLT_MAX to disable.
        f32 max_width = FLT_MAX;
        // Automatic word-wrapping across multiple lines to fit into given width; 0.0f to disable.
        f32 wrap_width = 0;
        //
        char const** remaining = nullptr;
    };
    f32x2 CalcTextSize(String str, TextSizeOptions const& options) const;

    char const*
    CalcWordWrapPositionA(f32 scale, char const* text, char const* text_end, f32 wrap_width) const;

    void RenderChar(DrawList* draw_list, f32 size, f32x2 pos, u32 col, Char16 c) const;

    void RenderText(DrawList* draw_list,
                    f32 size,
                    f32x2 pos,
                    u32 col,
                    f32x4 const& clip_rect,
                    String text,
                    f32 wrap_width = 0.0f,
                    bool cpu_fine_clip = false,
                    MultilineTextAlignment multiline_alignment = MultilineTextAlignment::Left,
                    f32 multiline_alignment_width = 0) const;

    f32 LargestStringWidth(f32 pad, void* items, int num, String (*GetStr)(void* items, int index)) const;
    f32 LargestStringWidth(f32 pad, Span<String const> strs) const;

    static constexpr Char16 k_fallback_char = L'?';

    f32 font_size {};

    f32x2 display_offset {0, 1};
    ArrayList<Glyph> glyphs {}; // Sorted by codepoint

    // Nearly all text is in this first block of codepoints, so it's looked up directly. Others are found by
    // searching the glyphs. Codepoints that the font doesn't have lead to the fallback glyph.
    static constexpr usize k_num_direct_codepoints = 256;
    Array<f32, k_num_direct_codepoints> direct_x_advances {};
    Array<u16, k_num_direct_codepoints> direct_glyph_indexes {};

    FontAtlas* container_atlas {};
    f32 ascent {}; // Ascent: distance from top to bottom of e.g. 'A' [0..font_size]
    f32 descent {};
};

// The user controls what is the 'active font' by pushing/popping fonts to a font stack. This way, all
// draw-list or text size calculation can work on the current active font without having to pass fonts
// everywhere. For example, at the start of a button drawing function, you might:
// fonts.Push(button_font);
// DEFER { fonts.Pop(); };

struct Fonts {
    void Push(Font* font);
    void Push(u32 index) { Push(atlas.fonts[index]); }
    void Pop();

    Font* Current() const {
        if (!font_stack.size) return nullptr;
        return Last(font_stack);
    }

    f32x2 CalcTextSize(String str, Font::TextSizeOptions const& options) const {
        return Current()->CalcTextSize(str, options);
    }

    // Pushed/popped during a frame to change the currently active font, always returning to empty at the end
    // of the frame.
    MallocArrayList<Font*> font_stack {};

    // The atlas that actually owns the font objects.
    FontAtlas atlas {};
};
