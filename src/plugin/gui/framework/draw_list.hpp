// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Based on code from dear imgui:
// Copyright (c) 2014-2024 Omar Cornut
// SPDX-License-Identifier: MIT

#pragma once

#include "fonts.hpp"
#include "renderer.hpp"

// We ubiquitously use ABGR format colours stored as u32.

enum class TextOverflowType : u8 { AllowOverflow, ShowDotsOnRight, ShowDotsOnLeft, Count };
enum class TextAlignment : u8 { Left, Centre, Right };

enum class TextJustification : u8 {
    Left = 1,
    Right = 2,
    VerticallyCentred = 4,
    HorizontallyCentred = 8,
    Top = 16,
    Bottom = 32,
    Baseline = 64,
    Centred = VerticallyCentred | HorizontallyCentred,
    CentredLeft = Left | VerticallyCentred,
    CentredRight = Right | VerticallyCentred,
    CentredTop = Top | HorizontallyCentred,
    CentredBottom = Bottom | HorizontallyCentred,
    TopLeft = Top | Left,
    TopRight = Top | Right,
    BottomLeft = Bottom | Left,
    BottomRight = Bottom | Right,
};

BITWISE_OPERATORS(TextJustification)

struct Font;
struct Fonts;

// Corners and Edges are both 4 bits that read clockwise from the top-left when written as 0bXXXX, the same
// order as CSS. Each edge has the same bit as the corner it starts from when going clockwise.
//
// 0b1000 = top-left
// 0b0100 = top-right
// 0b0010 = bottom-right
// 0b0001 = bottom-left
using Corners = u4;

// 0b1000 = top
// 0b0100 = right
// 0b0010 = bottom
// 0b0001 = left
using Edges = u4;

struct AddTextOptions {
    // Wrap to a new line if the text exceeds this width. Works the same as Font's text size calculation
    // wrap_width argument.
    f32 wrap_width = 0.0f;

    // The final font size is the font_size * font_scaling.
    f32 font_scaling = 1;
    f32 font_size = 0; // 0 means use default font size.

    MultilineTextAlignment multiline_alignment = MultilineTextAlignment::Left;
    f32 multiline_alignment_width = 0; // Width to align within. 0 means use wrap_width.
};

// Same as AddTextOptions, but with additional Rect-related options.
struct AddTextInRectOptions {
    TextJustification justification = TextJustification::Left;
    TextOverflowType overflow_type = TextOverflowType::AllowOverflow;
    f32 wrap_width = 0.0f; // ONLY valid if overflow_type is AllowOverflow.
    f32 font_scaling = 1;
    f32 font_size = 0;
};

struct GradientStop {
    f32 position; // 0 to 1, ascending.
    u32 colour;
};

// Colours are interpolated per channel, as the GPU does between vertices. To fade out, end with the same
// colour at zero alpha rather than transparent black.
struct Gradient {
    static constexpr u8 k_max_stops = 8;

    Gradient(u32 colour) : num_stops(1) { stops[0] = {0, colour}; }
    Gradient(u32 from, u32 to) : num_stops(2) {
        stops[0] = {0, from};
        stops[1] = {1, to};
    }
    explicit Gradient(Span<GradientStop const> stops);

    // Colours spread evenly from 0 to 1.
    static Gradient Even(Span<u32 const> colours);

    u32 Sample(f32 position) const;

    Array<GradientStop, k_max_stops> stops {};
    u8 num_stops;
};

// How the ends of an open stroke are drawn. Butt ends stop at the end points, round ends extend past them by
// half the thickness.
enum class LineCap : u8 { Butt, Round };

// Brushes use absolute coordinates, the same as the shapes they colour.
struct Brush {
    enum class Type : u8 { Solid, Linear, Radial };

    Brush(u32 colour) : type(Type::Solid), gradient(colour) {}

    // The gradient goes from 'from' (position 0) to 'to' (position 1), and is constant beyond them.
    static Brush Linear(f32x2 from, f32x2 to, Gradient const& gradient) {
        Brush result {gradient};
        result.type = Type::Linear;
        result.point_a = from;
        result.point_b = to;
        return result;
    }
    static Brush Vertical(Rect r, Gradient const& gradient) {
        return Linear(r.Min(), f32x2 {r.x, r.Bottom()}, gradient);
    }
    static Brush Horizontal(Rect r, Gradient const& gradient) {
        return Linear(r.Min(), f32x2 {r.Right(), r.y}, gradient);
    }

    // Position 0 is the centre, 1 is the radius.
    static Brush Radial(f32x2 centre, f32 radius, Gradient const& gradient) {
        Brush result {gradient};
        result.type = Type::Radial;
        result.point_a = centre;
        result.radius = radius;
        return result;
    }

    u32 ColourAt(f32x2 pos) const;

    Type type;
    Gradient gradient;
    f32x2 point_a {};
    f32x2 point_b {};
    f32 radius {};

  private:
    explicit Brush(Gradient const& g) : type(Type::Solid), gradient(g) {}
};

#pragma pack(push, 1)
struct DrawVert {
    f32x2 pos;
    f32x2 uv;
    u32 col;
};
#pragma pack(pop)

using DrawIdx = u32;

struct DrawCmd {
    f32x4 clip_rect {-8192, -8192, 8192, 8192};
    TextureHandle texture_id {};
    // Number of indices (multiple of 3) to be rendered as triangles. Vertices are stored in the callee
    // DrawList's vtx_buffer[] array, indices in idx_buffer[].
    u32 elem_count = 0;
};

struct DrawList {
    //
    // Shapes
    //

    void AddRect(Rect r,
                 u32 colour,
                 f32 rounding = 0.0f,
                 Corners corners_to_round = 0b1111,
                 f32 thickness = 1.0f) {
        AddRect(r.Min(), r.Max(), colour, rounding, corners_to_round, thickness);
    }

    void AddRect(f32x2 top_left,
                 f32x2 bottom_right,
                 u32 colour,
                 f32 rounding = 0.0f,
                 Corners corners_to_round = 0b1111,
                 f32 thickness = 1.0f);

    void AddRectFilled(Rect const r, u32 colour, f32 rounding = 0.0f, Corners corners_to_round = 0b1111) {
        AddRectFilled(r.Min(), r.Max(), colour, rounding, corners_to_round);
    }

    void AddRectFilled(f32x2 top_left,
                       f32x2 bottom_right,
                       u32 colour,
                       f32 rounding = 0.0f,
                       Corners corner_to_round = 0b1111);

    void AddRectFilledMultiColor(f32x2 top_left,
                                 f32x2 bottom_right,
                                 u32 col_top_left,
                                 u32 col_top_right,
                                 u32 col_bot_right,
                                 u32 col_bot_left);

    void AddQuadFilledMultiColor(f32x2 top_left,
                                 f32x2 top_right,
                                 f32x2 bot_right,
                                 f32x2 bot_left,
                                 u32 col_top_left,
                                 u32 col_top_right,
                                 u32 col_bot_right,
                                 u32 col_bot_left);

    void AddCircleFilled(f32x2 centre, f32 radius, u32 col);

    // Draws a vignette effect: darkening edges that fade toward the centre. colour is the edge colour
    // (typically black with some alpha). inner_radius_fraction: 0-1, how far from centre the darkening
    // starts. subdivisions: grid resolution per axis for smooth radial falloff.
    void AddVignetteRect(Rect r, u32 colour, f32 inner_radius_fraction = 0.3f, u32 subdivisions = 16);

    void AddDropShadow(f32x2 a,
                       f32x2 b,
                       u32 col,
                       f32 blur_size,
                       f32 rounding = 0.0f,
                       Corners corners_to_round = 0b1111);

    // The line is centred exactly on the given points, which suits diagonal or moving lines. For gridlines,
    // dividers and other lines that should be crisp, use AddHorizontalLine or AddVerticalLine.
    void AddLine(f32x2 a, f32x2 b, u32 colour, f32 thickness = 1.0f, LineCap cap = LineCap::Butt);

    // These snap to whole pixels across their thickness, so are always crisp.
    void AddHorizontalLine(f32 x0, f32 x1, f32 y, u32 colour, f32 thickness = 1.0f);
    void AddVerticalLine(f32 x, f32 y0, f32 y1, u32 colour, f32 thickness = 1.0f);

    // Draws inside the rect, snapped to whole pixels.
    void AddBorderEdges(Rect r, u32 colour, Edges edges, f32 thickness = 1.0f);

    void
    AddPolyline(Span<f32x2 const> points, u32 col, bool closed, f32 thickness, LineCap cap = LineCap::Butt);

    void AddConvexPolyFilled(Span<f32x2 const> points, u32 col);

    // Fills between a graph's line and a horizontal baseline. points must be ordered by x. The edge is not
    // anti-aliased; it's expected to be covered by an AddPolyline of the same points.
    void AddAreaFilled(Span<f32x2 const> points, f32 baseline_y, u32 col) {
        AddAreaFilled(points, baseline_y, col, col);
    }
    // Shaded from col along the line to baseline_col at the baseline.
    void AddAreaFilled(Span<f32x2 const> points, f32 baseline_y, u32 col, u32 baseline_col);

    //
    // Brushes
    //

    // These add vertices along the gradient so that its colours are right inside the shape: linear gradients
    // exactly, radial very nearly.
    void AddRectFilled(Rect r, Brush const& brush, f32 rounding = 0.0f, Corners corners_to_round = 0b1111);
    void AddRect(Rect r,
                 Brush const& brush,
                 f32 rounding = 0.0f,
                 Corners corners_to_round = 0b1111,
                 f32 thickness = 1.0f);
    void AddCircleFilled(f32x2 centre, f32 radius, Brush const& brush);
    void AddConvexPolyFilled(Span<f32x2 const> points, Brush const& brush);
    void AddPolyline(Span<f32x2 const> points,
                     Brush const& brush,
                     bool closed,
                     f32 thickness,
                     LineCap cap = LineCap::Butt);
    void AddText(f32x2 pos, Brush const& brush, String str, AddTextOptions const& options = {});

    // Recolours every vertex from first_vtx_index onwards with the brush, keeping each vertex's alpha as a
    // multiplier. Draw something in white, then apply a brush to it. Unlike the brush overloads above, no
    // vertices are added, so gradients are only as smooth as the existing geometry.
    void ApplyBrush(u32 first_vtx_index, Brush const& brush);

    //
    // Glows
    //

    // Glows are the shape blurred with a Gaussian, spreading glow_radius beyond its edge (and fading as far
    // inside it). The blur is drawn per pixel from a curve in the font texture, so it's smooth at any size.
    // Draw them before the shape.
    void AddGlowRect(Rect r,
                     Brush const& brush,
                     f32 glow_radius,
                     f32 rounding = 0.0f,
                     Corners corners_to_round = 0b1111);
    void AddGlowCircle(f32x2 centre, f32 radius, Brush const& brush, f32 glow_radius);

    // A line of thickness (which can be 0) blurred with a Gaussian, scaled so that its centre is the brush's
    // full opacity. It has round ends.
    void AddPolylineGlow(Span<f32x2 const> points,
                         Brush const& brush,
                         bool closed,
                         f32 thickness,
                         f32 glow_radius);

    //
    // Text
    //

    // Render text using the current font. The current font is pushed/popped by the user using the Fonts
    // object. This draw list maintains a const reference to the Fonts.

    void AddText(f32x2 pos, u32 col, String str, AddTextOptions const& options = {});

    void AddTextInRect(Rect r, u32 col, String str, AddTextInRectOptions const& options = {});

    //
    // Images
    //

    void AddImageRect(TextureHandle user_texture_id,
                      Rect r,
                      f32x2 uv0 = f32x2 {0, 0},
                      f32x2 uv1 = f32x2 {1, 1},
                      u32 col = 0xFFFFFFFF) {
        AddImage(user_texture_id, r.Min(), r.Max(), uv0, uv1, col);
    }

    void AddImage(TextureHandle user_texture_id,
                  f32x2 top_left,
                  f32x2 bottom_right,
                  f32x2 uv0 = f32x2 {0, 0},
                  f32x2 uv1 = f32x2 {1, 1},
                  u32 col = 0xFFFFFFFF);

    void AddImageRounded(TextureHandle user_texture_id,
                         f32x2 top_left,
                         f32x2 bottom_right,
                         f32x2 uv_min,
                         f32x2 uv_max,
                         u32 col,
                         f32 rounding,
                         Corners corners_to_rounding = 0b1111);

    //
    // Render-level scissoring.
    //

    // This is passed down to the render function but not used for CPU-side coarse clipping.

    void SetClipRect(f32x2 min, f32x2 max);
    void SetClipRect(Rect r) { SetClipRect(r.Min(), r.Max()); }
    void SetClipRectFullscreen();

    void
    PushClipRect(f32x2 clip_rect_min, f32x2 clip_rect_max, bool intersect_with_current_clip_rect = false);
    void PushClipRect(Rect clip_rect, bool intersect_with_current_clip_rect = false) {
        PushClipRect(clip_rect.Min(), clip_rect.Max(), intersect_with_current_clip_rect);
    }
    void PushClipRectFullScreen();
    void PopClipRect();

    void PushTextureHandle(TextureHandle const& texture_id);
    void PopTextureHandle();

    //
    // Stateful path API
    //

    // Add points then finish with PathFill() or PathStroke().

    void PathClear() { ::Clear(path); }

    void PathLineTo(f32x2 pos) { Append(path, pos); }

    void PathFill(u32 col) {
        AddConvexPolyFilled(path, col);
        PathClear();
    }
    void PathFill(Brush const& brush) {
        AddConvexPolyFilled(path, brush);
        PathClear();
    }

    void PathStroke(u32 col, bool closed, f32 thickness = 1.0f, LineCap cap = LineCap::Butt) {
        AddPolyline(path, col, closed, thickness, cap);
        PathClear();
    }
    void PathStroke(Brush const& brush, bool closed, f32 thickness = 1.0f, LineCap cap = LineCap::Butt) {
        AddPolyline(path, brush, closed, thickness, cap);
        PathClear();
    }

    // Curves are divided into as many segments as their size needs to look smooth.
    void PathArcTo(f32x2 centre, f32 radius, f32 start_radians, f32 end_radians);

    // A clockwise arc that rounds off a rectangle's corner, or just the point if radius is 0. corner must be
    // a single corner.
    void PathCornerTo(f32x2 point, f32 radius, Corners corner);

    void PathRect(f32x2 rect_min, f32x2 rect_max, f32 rounding = 0.0f, Corners corners_to_round = 0b1111);

    //
    // Internal helpers.
    //
    // NOTE: all primitives needs to be reserved via PrimReserve() beforehand.

    // This is useful if you need to forcefully create a new draw call (to allow for dependent
    // rendering/blending). Otherwise, primitives are merged into the same draw-call as much as possible.
    void AddDrawCmd();
    void Clear();
    void ClearFreeMemory();
    void PrimReserve(u32 idx_count, u32 vtx_count);
    void PrimUnreserve(u32 idx_count, u32 vtx_count);
    void PrimRect(f32x2 a, f32x2 b,
                  u32 col); // Axis aligned rectangle (composed of two triangles)
    void PrimRectUV(f32x2 a, f32x2 b, f32x2 uv_a, f32x2 uv_b, u32 col);
    void UpdateClipRect();
    void UpdateTexturePtr();

    //
    // Setup and frames
    //

    DrawList(Renderer& renderer, Fonts const& fonts, Arena& scratch_arena)
        : renderer(renderer)
        , fonts(fonts)
        , scratch_arena(scratch_arena) {
        Clear();
    }
    ~DrawList() { ClearFreeMemory(); }
    void BeginDraw() {
        Clear();
        PushClipRectFullScreen();
        PushTextureHandle(renderer.font_texture);
    }
    void EndDraw() {
        PopTextureHandle();
        PopClipRect();
        ASSERT(vtx_buffer.size <= (usize)LargestRepresentableValue<DrawIdx>() + 1);
    }

    //
    //
    //
    Renderer& renderer;
    Fonts const& fonts;

    // Only used within a call; each call rewinds it to where it was.
    Arena& scratch_arena;

    MallocArrayList<DrawCmd> cmd_buffer;
    MallocArrayList<DrawIdx> idx_buffer;
    MallocArrayList<DrawVert> vtx_buffer;

    unsigned int vtx_current_idx;

    // Helpers to avoid using the Vector<> operators too much
    DrawVert* vtx_write_ptr;
    DrawIdx* idx_write_ptr;

    MallocArrayList<f32x4> clip_rect_stack;
    MallocArrayList<TextureHandle> texture_id_stack;
    MallocArrayList<f32x2> path;
};

struct DrawListAllocator {
    void Clear() {
        lists.Clear();
        arena.FreeAll();
        lists = {}; // Arena is freed, we must not retain pointers into it.
        scratch_arena.FreeAll();
    }

    DrawList* Allocate(Renderer& r, Fonts const& f) { return lists.Prepend(arena, r, f, scratch_arena); }

    Arena arena {PageAllocator::Instance()};
    Arena scratch_arena {PageAllocator::Instance()}; // Shared by all the lists.
    ArenaList<DrawList> lists {};
};

struct OverflowTextArgs {
    Font* font;
    f32 font_size;
    Rect r;
    String str;
    TextOverflowType overflow_type;
    f32 font_scaling;
    Optional<f32x2> text_size;
    Allocator& allocator;
    f32x2& text_pos;
};

String OverflowText(OverflowTextArgs const& args);
