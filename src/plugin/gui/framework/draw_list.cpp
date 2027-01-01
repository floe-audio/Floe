// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
//
// This file is based on modified code from dear imgui:
// Copyright (c) 2014-2024 Omar Cornut
// SPDX-License-Identifier: MIT

#include "draw_list.hpp"

#include "fonts.hpp"
#include "gui/framework/colours.hpp"

constexpr f32x4 k_null_clip_rect {-8192.0f, -8192.0f, +8192.0f, +8192.0f};

void DrawList::Clear() {
    ::Clear(cmd_buffer);
    ::Clear(idx_buffer);
    ::Clear(vtx_buffer);
    vtx_current_idx = 0;
    vtx_write_ptr = nullptr;
    idx_write_ptr = nullptr;
    ::Clear(clip_rect_stack);
    ::Clear(texture_id_stack);
    ::Clear(path);
}

void DrawList::ClearFreeMemory() {
    ClearAndFree(cmd_buffer);
    ClearAndFree(idx_buffer);
    ClearAndFree(vtx_buffer);
    vtx_current_idx = 0;
    vtx_write_ptr = nullptr;
    idx_write_ptr = nullptr;
    ClearAndFree(clip_rect_stack);
    ClearAndFree(texture_id_stack);
    ClearAndFree(path);
}

ALWAYS_INLINE f32x4 GetCurrentClipRect(DrawList const& l) {
    return l.clip_rect_stack.size ? l.clip_rect_stack.data[l.clip_rect_stack.size - 1] : k_null_clip_rect;
}

ALWAYS_INLINE TextureHandle GetCurrentTextureId(DrawList const& l) {
    return l.texture_id_stack.size ? l.texture_id_stack.data[l.texture_id_stack.size - 1]
                                   : l.renderer.invalid_texture;
}

void DrawList::AddDrawCmd() {
    DrawCmd draw_cmd;
    draw_cmd.clip_rect = GetCurrentClipRect(*this);
    draw_cmd.texture_id = GetCurrentTextureId(*this);

    ASSERT(draw_cmd.clip_rect.x <= draw_cmd.clip_rect.z && draw_cmd.clip_rect.y <= draw_cmd.clip_rect.w);
    Append(cmd_buffer, draw_cmd);
}

// Our scheme may appears a bit unusual, basically we want the most-common calls AddLine AddRect etc. to not
// have to perform any check so we always have a command ready in the stack. The cost of figuring out if a new
// command has to be added or if we can merge is paid in those Update** functions only.
void DrawList::UpdateClipRect() {
    // If current command is used with different settings we need to add a new command
    f32x4 const curr_clip_rect = GetCurrentClipRect(*this);
    DrawCmd* curr_cmd = cmd_buffer.size > 0 ? &cmd_buffer.data[cmd_buffer.size - 1] : nullptr;
    if (!curr_cmd ||
        (curr_cmd->elem_count != 0 && !MemoryIsEqual(&curr_cmd->clip_rect, &curr_clip_rect, sizeof(f32x4)))) {
        AddDrawCmd();
        return;
    }

    // Try to merge with previous command if it matches, else use current command
    DrawCmd* prev_cmd = cmd_buffer.size > 1 ? curr_cmd - 1 : nullptr;
    if (curr_cmd->elem_count == 0 && prev_cmd &&
        MemoryIsEqual(&prev_cmd->clip_rect, &curr_clip_rect, sizeof(f32x4)) &&
        prev_cmd->texture_id == GetCurrentTextureId(*this))
        Pop(cmd_buffer);
    else
        curr_cmd->clip_rect = curr_clip_rect;
}

void DrawList::UpdateTexturePtr() {
    // If current command is used with different settings we need to add a new command
    TextureHandle const curr_texture_id = GetCurrentTextureId(*this);
    DrawCmd* curr_cmd = cmd_buffer.size ? &Last(cmd_buffer) : nullptr;
    if (!curr_cmd || (curr_cmd->elem_count != 0 && curr_cmd->texture_id != curr_texture_id)) {
        AddDrawCmd();
        return;
    }

    // Try to merge with previous command if it matches, else use current command
    DrawCmd* prev_cmd = cmd_buffer.size > 1 ? curr_cmd - 1 : nullptr;
    auto const curr_clip_rect = GetCurrentClipRect(*this);
    if (prev_cmd && prev_cmd->texture_id == curr_texture_id &&
        MemoryIsEqual(&prev_cmd->clip_rect, &curr_clip_rect, sizeof(f32x4)))
        Pop(cmd_buffer);
    else
        curr_cmd->texture_id = curr_texture_id;
}

// Render-level scissoring. This is passed down to your render function but not used for CPU-side coarse
// clipping. Prefer using higher-level Gui::PushClipRect() to affect logic (hit-testing and widget culling)
void DrawList::PushClipRect(f32x2 cr_min, f32x2 cr_max, bool intersect_with_current_clip_rect) {
    f32x4 cr {cr_min.x, cr_min.y, cr_max.x, cr_max.y};
    if (intersect_with_current_clip_rect && clip_rect_stack.size) {
        f32x4 const current = clip_rect_stack.data[clip_rect_stack.size - 1];
        if (cr.x < current.x) cr.x = current.x;
        if (cr.y < current.y) cr.y = current.y;
        if (cr.z > current.z) cr.z = current.z;
        if (cr.w > current.w) cr.w = current.w;
    }
    cr.z = Max(cr.x, cr.z);
    cr.w = Max(cr.y, cr.w);

    Append(clip_rect_stack, cr);
    UpdateClipRect();
}

void DrawList::SetClipRect(f32x2 cr_min, f32x2 cr_max) {
    f32x4 cr {cr_min.x, cr_min.y, cr_max.x, cr_max.y};
    cr.z = Max(cr.x, cr.z);
    cr.w = Max(cr.y, cr.w);

    auto& rect = Last(clip_rect_stack);
    rect = cr;
    UpdateClipRect();
}

void DrawList::SetClipRectFullscreen() {
    SetClipRect(f32x2 {k_null_clip_rect.x, k_null_clip_rect.y},
                f32x2 {k_null_clip_rect.z, k_null_clip_rect.w});
}

void DrawList::PushClipRectFullScreen() {
    PushClipRect(f32x2 {k_null_clip_rect.x, k_null_clip_rect.y},
                 f32x2 {k_null_clip_rect.z, k_null_clip_rect.w});
}

void DrawList::PopClipRect() {
    ASSERT(clip_rect_stack.size > 0);
    Pop(clip_rect_stack);
    UpdateClipRect();
}

void DrawList::PushTextureHandle(TextureHandle const& texture_id) {
    Append(texture_id_stack, texture_id);
    UpdateTexturePtr();
}

void DrawList::PopTextureHandle() {
    ASSERT(texture_id_stack.size > 0);
    Pop(texture_id_stack);
    UpdateTexturePtr();
}

void DrawList::PrimReserve(u32 idx_count, u32 vtx_count) {
    auto& draw_cmd = cmd_buffer.data[cmd_buffer.size - 1];
    draw_cmd.elem_count += (unsigned)idx_count;

    // Not Resize: that would zero the new elements, and the caller writes all of them.
    auto const vtx_buffer_size = vtx_buffer.size;
    Reserve(vtx_buffer, vtx_buffer_size + vtx_count);
    vtx_buffer.size = vtx_buffer_size + vtx_count;
    vtx_write_ptr = vtx_buffer.data + vtx_buffer_size;

    auto const idx_buffer_size = idx_buffer.size;
    Reserve(idx_buffer, idx_buffer_size + idx_count);
    idx_buffer.size = idx_buffer_size + idx_count;
    idx_write_ptr = idx_buffer.data + idx_buffer_size;
}

// Callers that can't cheaply know their exact size reserve the most they could need and then hand back the
// rest.
void DrawList::PrimUnreserve(u32 idx_count, u32 vtx_count) {
    ASSERT(Last(cmd_buffer).elem_count >= idx_count);
    Last(cmd_buffer).elem_count -= idx_count;
    idx_buffer.size -= idx_count;
    vtx_buffer.size -= vtx_count;
}

struct QuadCorners {
    DrawVert top_left;
    DrawVert top_right;
    DrawVert bottom_right;
    DrawVert bottom_left;
};

static void PrimQuad(DrawList& draw_list, QuadCorners const& quad) {
    auto const first_idx = (DrawIdx)draw_list.vtx_current_idx;
    auto* idx = draw_list.idx_write_ptr;
    idx[0] = first_idx;
    idx[1] = (DrawIdx)(first_idx + 1);
    idx[2] = (DrawIdx)(first_idx + 2);
    idx[3] = first_idx;
    idx[4] = (DrawIdx)(first_idx + 2);
    idx[5] = (DrawIdx)(first_idx + 3);
    auto* vtx = draw_list.vtx_write_ptr;
    vtx[0] = quad.top_left;
    vtx[1] = quad.top_right;
    vtx[2] = quad.bottom_right;
    vtx[3] = quad.bottom_left;
    draw_list.idx_write_ptr += 6;
    draw_list.vtx_write_ptr += 4;
    draw_list.vtx_current_idx += 4;
}

void DrawList::PrimRect(f32x2 a, f32x2 c, u32 col) {
    auto const uv = fonts.atlas.tex_uv_white_pixel;
    PrimRectUV(a, c, uv, uv, col);
}

void DrawList::PrimRectUV(f32x2 a, f32x2 c, f32x2 uv_a, f32x2 uv_c, u32 col) {
    PrimQuad(*this,
             {
                 .top_left = {.pos = a, .uv = uv_a, .col = col},
                 .top_right = {.pos = {c.x, a.y}, .uv = {uv_c.x, uv_a.y}, .col = col},
                 .bottom_right = {.pos = c, .uv = uv_c, .col = col},
                 .bottom_left = {.pos = {a.x, c.y}, .uv = {uv_a.x, uv_c.y}, .col = col},
             });
}

//
// Anti-aliasing
//
// Anti-aliasing is geometry rather than MSAA or shaders: edges fade from opaque to transparent over a 1px
// ramp centred on the true edge. For an axis-aligned edge that gives the exact pixel coverage, so shapes on
// whole pixels stay perfectly crisp. A shape's opacity integrated over its area should equal its true area;
// the tests check this.
//

constexpr f32 k_half_fringe = 0.5f;

// The furthest that the straight segments of a curve can be from the true curve.
constexpr f32 k_curve_tolerance_px = 0.1f;

// Corners whose miter would extend further than this multiple of the half-width are rounded instead. It's
// above Sqrt(2) so that right-angles are square.
constexpr f32 k_miter_limit = 1.5f;

constexpr u32 k_max_round_join_segments = 16;

static f32 Dot(f32x2 a, f32x2 b) { return (a.x * b.x) + (a.y * b.y); }
static f32 Cross(f32x2 a, f32x2 b) { return (a.x * b.y) - (a.y * b.x); }
static f32 Length(f32x2 v) { return Sqrt(Dot(v, v)); }
static f32x2 LeftNormal(f32x2 direction) { return {direction.y, -direction.x}; }

static u32 ScaleAlpha(u32 col, f32 scale) {
    auto const alpha = (f32)((col >> k_alpha_shift) & 0xFF);
    return (col & k_alpha_mask_inv) | ((u32)((alpha * scale) + 0.5f) << k_alpha_shift);
}

static u32 NumArcSegments(f32 radius, f32 radians) {
    // Rearranged from the small-angle form of a chord's sagitta: radius * angle^2 / 8.
    auto const max_angle = Sqrt(8.0f * k_curve_tolerance_px / Max(radius, k_curve_tolerance_px));
    return Max(1u, (u32)Ceil(Abs(radians) / max_angle));
}

// Zero-length segments have no direction, which would corrupt the joins on either side of them.
static Span<f32x2 const> DistinctPoints(Arena& scratch_arena, Span<f32x2 const> points, bool closed) {
    constexpr f32 k_min_distance_squared = 0.01f * 0.01f;
    auto const coincident = [](f32x2 a, f32x2 b) { return Dot(b - a, b - a) < k_min_distance_squared; };

    ArrayList<f32x2> result {};
    Reserve(result, scratch_arena, points.size);
    for (auto const point : points)
        if (!result.size || !coincident(Last(result), point)) AppendAssumeCapacity(result, point);
    if (closed)
        while (result.size > 1 && coincident(Last(result), result[0]))
            Pop(result);
    return result.items;
}

// Scaled so that offsetting a corner by it moves both adjacent edges by 1.
static f32x2 MiterOffset(f32x2 normal_a, f32x2 normal_b, f32 limit) {
    auto const average = (normal_a + normal_b) * 0.5f;
    return average / Max(Dot(average, average), 1.0f / (limit * limit));
}

//
// Brushes
//
// The GPU interpolates vertex colours linearly, so a brush is exact wherever its colour is linear across each
// triangle. A linear gradient is linear between consecutive stops, so shapes are cut along the line of each
// stop. A radial gradient isn't linear anywhere, so shapes are cut into narrow sectors around the centre, and
// each sector is cut by a straight chord at each stop's radius. Across a sector, the distance from the centre
// is then very nearly linear.
//

Gradient::Gradient(Span<GradientStop const> stops_in) : num_stops((u8)stops_in.size) {
    ASSERT(stops_in.size > 0 && stops_in.size <= k_max_stops);
    for (auto const index : Range(stops_in.size)) {
        ASSERT(index == 0 || stops_in[index].position >= stops_in[index - 1].position);
        stops[index] = stops_in[index];
    }
}

Gradient Gradient::Even(Span<u32 const> colours) {
    ASSERT(colours.size > 0 && colours.size <= k_max_stops);
    Array<GradientStop, k_max_stops> stops {};
    for (auto const index : Range(colours.size))
        stops[index] = {
            .position = colours.size == 1 ? 0.0f : (f32)index / (f32)(colours.size - 1),
            .colour = colours[index],
        };
    return Gradient {Span<GradientStop const> {stops.data, colours.size}};
}

u32 Gradient::Sample(f32 position) const {
    ASSERT_HOT(num_stops > 0);
    if (position <= stops[0].position) return stops[0].colour;
    for (auto const index : Range(1u, (u32)num_stops)) {
        auto const& to = stops[index];
        if (position < to.position) {
            auto const& from = stops[index - 1];
            return LerpColours(from.colour,
                               to.colour,
                               (position - from.position) / (to.position - from.position));
        }
    }
    return stops[num_stops - 1].colour;
}

u32 Brush::ColourAt(f32x2 pos) const {
    switch (type) {
        case Type::Solid: return gradient.stops[0].colour;
        case Type::Linear: {
            auto const axis = point_b - point_a;
            auto const length_squared = Dot(axis, axis);
            return gradient.Sample(length_squared > 0 ? Dot(pos - point_a, axis) / length_squared : 0.0f);
        }
        case Type::Radial: return gradient.Sample(radius > 0 ? Length(pos - point_a) / radius : 1.0f);
    }
    PanicIfReached();
    return 0;
}

constexpr u32 k_radial_sectors = 32;

// The points where Dot(point, normal) equals offset.
struct CutLine {
    f32x2 normal;
    f32 offset;
};

struct CutLines {
    void Add(f32x2 normal, f32 offset) { items[size++] = {normal, offset}; }
    Array<CutLine, Max<usize>(Gradient::k_max_stops, k_radial_sectors / 2)> items;
    u32 size;
};

static f32x2 RadialSectorEdge(u32 edge_index) {
    auto const angle = k_tau<> * (f32)edge_index / (f32)k_radial_sectors;
    return {Cos(angle), Sin(angle)};
}

// Lines through the centre that divide it into sectors.
static CutLines RadialSectorLines(Brush const& brush) {
    CutLines result {};
    for (auto const edge_index : Range(k_radial_sectors / 2)) {
        auto const normal = LeftNormal(RadialSectorEdge(edge_index));
        result.Add(normal, Dot(brush.point_a, normal));
    }
    return result;
}

static u32 RadialSectorOf(Brush const& brush, f32x2 point) {
    auto const from_centre = point - brush.point_a;
    for (auto const sector : Range(k_radial_sectors))
        if (Cross(RadialSectorEdge(sector), from_centre) >= 0 &&
            Cross(RadialSectorEdge(sector + 1), from_centre) < 0)
            return sector;
    return 0;
}

// Parallel chords across the sector, one for each stop. Their ends are exactly on the stop's circle, so they
// meet the neighbouring sectors' chords.
static CutLines RadialSectorChords(Brush const& brush, u32 sector) {
    auto const half_angle = k_pi<> / (f32)k_radial_sectors;
    auto const middle_angle = (k_tau<> * (f32)sector / (f32)k_radial_sectors) + half_angle;
    f32x2 const normal {Cos(middle_angle), Sin(middle_angle)};
    auto const centre_offset = Dot(brush.point_a, normal);
    CutLines result {};
    for (auto const index : Range((u32)brush.gradient.num_stops))
        result.Add(normal,
                   centre_offset + (brush.radius * brush.gradient.stops[index].position * Cos(half_angle)));
    return result;
}

// Lines across which a linear gradient changes slope.
static CutLines LinearStopLines(Brush const& brush) {
    CutLines result {};
    auto const axis = brush.point_b - brush.point_a;
    auto const length_squared = Dot(axis, axis);
    if (length_squared <= 0) return result;
    auto const normal = axis / length_squared;
    auto const offset_at_from = Dot(brush.point_a, normal);
    for (auto const index : Range((u32)brush.gradient.num_stops))
        result.Add(normal, offset_at_from + brush.gradient.stops[index].position);
    return result;
}

static bool BrushNeedsCuts(Brush const& brush) {
    switch (brush.type) {
        case Brush::Type::Solid: return false;
        case Brush::Type::Linear: return true;
        case Brush::Type::Radial: return brush.radius > 0;
    }
    PanicIfReached();
    return false;
}

static Span<f32x2 const> InsertLineCrossings(Arena& scratch_arena,
                                             Span<f32x2 const> points,
                                             bool closed,
                                             f32 min_distance_from_points,
                                             FunctionRef<CutLines(f32x2 edge_middle)> lines_for_edge) {
    if (!points.size) return {};
    ArrayList<f32x2> out {};
    Reserve(out, scratch_arena, points.size * 2);
    auto const num_edges = closed ? points.size : points.size - 1;
    for (auto const edge_index : Range(num_edges)) {
        auto const from = points[edge_index];
        auto const to = points[(edge_index + 1) % points.size];
        Append(out, scratch_arena, from);

        auto const lines = lines_for_edge((from + to) * 0.5f);
        auto const min_along = min_distance_from_points / Length(to - from);
        Array<f32, lines.items.size> crossings;
        u32 num_crossings = 0;
        for (auto const line_index : Range(lines.size)) {
            auto const& line = lines.items[line_index];
            auto const from_offset = Dot(from, line.normal);
            auto const delta = Dot(to, line.normal) - from_offset;
            if (delta == 0) continue;
            auto const along = (line.offset - from_offset) / delta;
            if (along > min_along && along < 1 - min_along) crossings[num_crossings++] = along;
        }
        Sort(crossings.data, num_crossings, [](f32 a, f32 b) { return a < b; });
        for (auto const crossing_index : Range(num_crossings))
            Append(out, scratch_arena, from + ((to - from) * crossings[crossing_index]));
    }
    if (!closed) Append(out, scratch_arena, Last(points));
    return out.items;
}

// Adds a point wherever an edge crosses a cut, so that an outline's colour is right along its length.
//
// Points aren't added within ribbon_reach of an existing point. A ribbon's miter at a corner reaches back
// along the edge, and a section added closer than that would fold the ribbon over itself, drawing those
// pixels twice. The existing point's own colour is close enough there.
// The result is either the given points or allocated in the scratch arena.
static Span<f32x2 const> InsertCutPoints(Arena& scratch_arena,
                                         Span<f32x2 const> points,
                                         Brush const& brush,
                                         bool closed,
                                         f32 ribbon_half_width) {
    auto const ribbon_reach = ribbon_half_width * Max(k_miter_limit, 2.0f);
    switch (brush.type) {
        case Brush::Type::Solid: return points;
        case Brush::Type::Linear: {
            auto const lines = LinearStopLines(brush);
            return InsertLineCrossings(scratch_arena, points, closed, ribbon_reach, [&](f32x2) {
                return lines;
            });
        }
        case Brush::Type::Radial: {
            if (!BrushNeedsCuts(brush)) return points;
            auto const sector_lines = RadialSectorLines(brush);
            auto const split_into_sectors =
                InsertLineCrossings(scratch_arena, points, closed, ribbon_reach, [&](f32x2) {
                    return sector_lines;
                });
            return InsertLineCrossings(scratch_arena,
                                       split_into_sectors,
                                       closed,
                                       ribbon_reach,
                                       [&](f32x2 edge_middle) {
                                           return RadialSectorChords(brush,
                                                                     RadialSectorOf(brush, edge_middle));
                                       });
        }
    }
    PanicIfReached();
    return {};
}

// Points exactly on the line go into both halves.
static void SplitConvexPolygon(Arena& scratch_arena,
                               Span<f32x2 const> polygon,
                               f32x2 normal,
                               f32 offset,
                               ArrayList<f32x2>& below,
                               ArrayList<f32x2>& above) {
    ::Clear(below);
    ::Clear(above);
    for (auto const index : Range(polygon.size)) {
        auto const from = polygon[index];
        auto const to = polygon[(index + 1) % polygon.size];
        auto const from_distance = Dot(from, normal) - offset;
        auto const to_distance = Dot(to, normal) - offset;
        if (from_distance <= 0) Append(below, scratch_arena, from);
        if (from_distance >= 0) Append(above, scratch_arena, from);
        if ((from_distance < 0 && to_distance > 0) || (from_distance > 0 && to_distance < 0)) {
            auto const crossing = from + ((to - from) * (from_distance / (from_distance - to_distance)));
            Append(below, scratch_arena, crossing);
            Append(above, scratch_arena, crossing);
        }
    }
}

static void AddPolygonFan(DrawList& draw_list, Span<f32x2 const> polygon, u32 col) {
    if (polygon.size < 3) return;
    auto const num_points = (u32)polygon.size;
    draw_list.PrimReserve((num_points - 2) * 3, num_points);
    auto const uv = draw_list.fonts.atlas.tex_uv_white_pixel;
    auto const first_idx = draw_list.vtx_current_idx;
    for (auto const point : polygon)
        *draw_list.vtx_write_ptr++ = {.pos = point, .uv = uv, .col = col};
    for (auto const index : Range(2u, num_points)) {
        draw_list.idx_write_ptr[0] = (DrawIdx)first_idx;
        draw_list.idx_write_ptr[1] = (DrawIdx)(first_idx + index - 1);
        draw_list.idx_write_ptr[2] = (DrawIdx)(first_idx + index);
        draw_list.idx_write_ptr += 3;
    }
    draw_list.vtx_current_idx += num_points;
}

// Keeps the part where Dot(point, normal) <= offset.
static void ClipConvexPolygon(Arena& scratch_arena,
                              Span<f32x2 const> polygon,
                              f32x2 normal,
                              f32 offset,
                              ArrayList<f32x2>& out) {
    ::Clear(out);
    for (auto const index : Range(polygon.size)) {
        auto const from = polygon[index];
        auto const to = polygon[(index + 1) % polygon.size];
        auto const from_distance = Dot(from, normal) - offset;
        auto const to_distance = Dot(to, normal) - offset;
        if (from_distance <= 0) Append(out, scratch_arena, from);
        if ((from_distance < 0 && to_distance > 0) || (from_distance > 0 && to_distance < 0))
            Append(out,
                   scratch_arena,
                   from + ((to - from) * (from_distance / (from_distance - to_distance))));
    }
}

// Fills a convex polygon as separate pieces, one between each of the parallel lines, which must be in
// ascending order of offset.
static void AddSlicedPolygon(DrawList& draw_list, Span<f32x2 const> polygon, CutLines const& lines, u32 col) {
    auto& scratch_arena = draw_list.scratch_arena;
    auto const scratch_cursor = scratch_arena.TotalUsed();
    DEFER { scratch_arena.RewindTo(scratch_cursor); };

    // Each cut of a convex polygon adds at most 1 point to a piece, or 2 if points are exactly on the line.
    // Rounding errors could add more, so these can still grow.
    auto const expected_max_points = polygon.size + (lines.size * 2);
    ArrayList<f32x2> piece {};
    Reserve(piece, scratch_arena, expected_max_points);
    ArrayList<f32x2> buffers[2] {};
    for (auto& buffer : buffers)
        Reserve(buffer, scratch_arena, expected_max_points);
    auto* remaining = &buffers[0];
    auto* next_remaining = &buffers[1];
    Assign(*remaining, scratch_arena, polygon);
    for (auto const line_index : Range(lines.size)) {
        if (remaining->size < 3) return;
        auto const& line = lines.items[line_index];
        SplitConvexPolygon(scratch_arena, *remaining, line.normal, line.offset, piece, *next_remaining);
        AddPolygonFan(draw_list, piece, col);
        Swap(remaining, next_remaining);
    }
    AddPolygonFan(draw_list, *remaining, col);
}

static void AddBrushCutPolygon(DrawList& draw_list, Span<f32x2 const> polygon, Brush const& brush, u32 col) {
    switch (brush.type) {
        case Brush::Type::Solid: AddPolygonFan(draw_list, polygon, col); break;
        case Brush::Type::Linear: AddSlicedPolygon(draw_list, polygon, LinearStopLines(brush), col); break;
        case Brush::Type::Radial: {
            if (!BrushNeedsCuts(brush)) {
                AddPolygonFan(draw_list, polygon, col);
                break;
            }
            auto& scratch_arena = draw_list.scratch_arena;
            auto const scratch_cursor = scratch_arena.TotalUsed();
            DEFER { scratch_arena.RewindTo(scratch_cursor); };

            ArrayList<f32x2> sector_half {};
            Reserve(sector_half, scratch_arena, polygon.size + 2);
            ArrayList<f32x2> sector_polygon {};
            Reserve(sector_polygon, scratch_arena, polygon.size + 4);
            for (auto const sector : Range(k_radial_sectors)) {
                // Inside the sector is left of its first edge and right of its second.
                auto const first_edge_normal = LeftNormal(RadialSectorEdge(sector));
                auto const second_edge_normal = -LeftNormal(RadialSectorEdge(sector + 1));
                ClipConvexPolygon(scratch_arena,
                                  polygon,
                                  first_edge_normal,
                                  Dot(brush.point_a, first_edge_normal),
                                  sector_half);
                ClipConvexPolygon(scratch_arena,
                                  sector_half,
                                  second_edge_normal,
                                  Dot(brush.point_a, second_edge_normal),
                                  sector_polygon);
                if (sector_polygon.size < 3) continue;
                AddSlicedPolygon(draw_list, sector_polygon, RadialSectorChords(brush, sector), col);
            }
            break;
        }
    }
}

// An anti-aliased stroke fades over a 1px ramp centred on its true edge, using vertex alpha. A blurred stroke
// fades from its centre to its outer edge using a blur curve from the texture, and always has round ends.
struct StrokeProfile {
    f32 solid_half_width;
    f32 outer_half_width;
    f32x2 solid_uv;
    f32x2 outer_uv;
    bool blurred;
    bool round_caps;
};

// How much of the ribbon's half-width each side of a section reaches, from 0 to 1.
struct SideReach {
    f32 left;
    f32 right;
};

// On the inside of a curve that's tighter than the ribbon is wide, the ribbon would reach past the curve's
// centre and fold back over itself, blending twice where it overlaps. Round joins limit their inside
// themselves.
static SideReach
JoinReach(StrokeProfile const& profile, f32x2 direction_in, f32x2 direction_out, f32 shortest_segment) {
    auto const cos_turn = Clamp(Dot(direction_in, direction_out), -1.0f, 1.0f);
    auto const tan_half_turn = Sqrt((1 - cos_turn) / (1 + cos_turn));
    auto const distance_to_centre = shortest_segment * 0.5f / Max(tan_half_turn, 1e-6f);
    auto const inside_reach = Min(1.0f, distance_to_centre / profile.outer_half_width);
    if (Cross(direction_in, direction_out) >= 0) return {.left = 1, .right = inside_reach};
    return {.left = inside_reach, .right = 1};
}

// A stroke is a ribbon: a sequence of cross-sections, with consecutive sections joined by quads. Each section
// has 4 vertices: transparent edge, solid edge, solid edge, transparent edge. Nothing overlaps, so
// translucent strokes have an even colour. Without a solid part, both solid edges are the centre line, so
// they share a vertex.
struct StrokeWriter {
    static u32 VtxPerSection(StrokeProfile const& profile) { return profile.solid_half_width > 0 ? 4 : 3; }

    void Connect(u32 section_a, u32 section_b) {
        for (auto const strip : Range(vtx_per_section - 1)) {
            auto const a = section_a + strip;
            auto const b = section_b + strip;
            idx[0] = (DrawIdx)a;
            idx[1] = (DrawIdx)b;
            idx[2] = (DrawIdx)(b + 1);
            idx[3] = (DrawIdx)a;
            idx[4] = (DrawIdx)(b + 1);
            idx[5] = (DrawIdx)(a + 1);
            idx += 6;
        }
    }

    // left and right are the directions to the ribbon's edges, scaled by the miter. A side whose reach is
    // less than 1 stops short of the ribbon's full width; its texture coordinate stops short to match.
    void AddSection(f32x2 point,
                    f32x2 left,
                    f32x2 right,
                    u32 section_col,
                    f32 left_reach = 1,
                    f32 right_reach = 1) {
        auto const solid = profile.solid_half_width;
        auto const outer = profile.outer_half_width;
        auto const outer_col = profile.blurred ? section_col : section_col & k_alpha_mask_inv;
        auto const edge = [&](f32x2 direction, f32 reach) {
            auto const distance = Max(outer * reach, solid);
            auto const uv_fraction = (distance - solid) / (outer - solid);
            return DrawVert {
                .pos = point + (direction * distance),
                .uv = profile.solid_uv + ((profile.outer_uv - profile.solid_uv) * uv_fraction),
                .col = outer_col,
            };
        };
        *vtx++ = edge(left, left_reach);
        *vtx++ = {.pos = point + (left * solid), .uv = profile.solid_uv, .col = section_col};
        if (vtx_per_section == 4)
            *vtx++ = {.pos = point + (right * solid), .uv = profile.solid_uv, .col = section_col};
        *vtx++ = edge(right, right_reach);
        if (num_sections) Connect(next_idx - vtx_per_section, next_idx);
        next_idx += vtx_per_section;
        ++num_sections;
    }

    // towards_line points from the end into the line.
    // reach is the neighbouring join's, so that the end lines up with it.
    void
    AddCap(f32x2 point, f32x2 towards_line, f32 segment_length, f32x2 left, bool is_start, SideReach reach) {
        if (profile.round_caps) {
            AddRoundCap(point, towards_line, left, is_start, reach);
            return;
        }
        auto const inside = point + (towards_line * Min(k_half_fringe, segment_length * 0.5f));
        auto const outside = point - (towards_line * k_half_fringe);
        auto const transparent = col & k_alpha_mask_inv;
        if (is_start) AddSection(outside, left, -left, transparent, reach.left, reach.right);
        AddSection(inside, left, -left, col, reach.left, reach.right);
        if (!is_start) AddSection(outside, left, -left, transparent, reach.left, reach.right);
    }

    // A half-turn around the end: the sections swing round until both sides of the ribbon meet behind it.
    void AddRoundCap(f32x2 point, f32x2 towards_line, f32x2 left, bool is_start, SideReach reach) {
        auto const num_segments = NumRoundCapSegments(profile);
        for (auto const segment_index : Range(num_segments + 1)) {
            auto const fraction = (f32)segment_index / (f32)num_segments;
            auto const angle = (is_start ? 1 - fraction : fraction) * k_pi<> * 0.5f;
            auto const behind = towards_line * -Sin(angle);
            AddSection(point,
                       (left * Cos(angle)) + behind,
                       (-left * Cos(angle)) + behind,
                       col,
                       reach.left,
                       reach.right);
        }
    }

    static u32 NumRoundCapSegments(StrokeProfile const& profile) {
        return Clamp(NumArcSegments(profile.outer_half_width, k_pi<> * 0.5f), 2u, k_max_round_join_segments);
    }

    void AddJoin(f32x2 point, f32x2 direction_in, f32x2 direction_out, f32 shortest_segment) {
        auto const normal_in = LeftNormal(direction_in);
        auto const normal_out = LeftNormal(direction_out);
        if (!NeedsRoundJoin(direction_in, direction_out)) {
            auto const offset = MiterOffset(normal_in, normal_out, k_miter_limit);
            auto const reach = JoinReach(profile, direction_in, direction_out, shortest_segment);
            AddSection(point, offset, -offset, col, reach.left, reach.right);
            return;
        }

        auto const cos_turn = Clamp(Dot(direction_in, direction_out), -1.0f, 1.0f);
        auto const outside_sign = Cross(direction_in, direction_out) >= 0 ? 1.0f : -1.0f;

        // The edges on the inside of the turn meet at a single point. It can't be further back than the
        // segments themselves.
        auto const inside_direction = direction_out - direction_in;
        auto const length_ratio = shortest_segment / profile.outer_half_width;
        auto const max_inside_length = Sqrt(1.0f + (length_ratio * length_ratio));
        auto const cos_half_turn = Sqrt((1.0f + cos_turn) * 0.5f);
        auto const inside = inside_direction / Length(inside_direction) *
                            Min(1.0f / Max(cos_half_turn, 0.0001f), max_inside_length);

        auto const turn = Acos(cos_turn);
        auto const num_segments =
            Min(NumArcSegments(profile.outer_half_width, turn), k_max_round_join_segments);
        for (auto const segment_index : Range(num_segments + 1)) {
            auto const angle = outside_sign * turn * ((f32)segment_index / (f32)num_segments);
            auto const cos = Cos(angle);
            auto const sin = Sin(angle);
            auto const from = normal_in * outside_sign;
            f32x2 const outside {(from.x * cos) - (from.y * sin), (from.x * sin) + (from.y * cos)};
            if (outside_sign > 0)
                AddSection(point, outside, inside, col);
            else
                AddSection(point, inside, outside, col);
        }
    }

    static bool NeedsRoundJoin(f32x2 direction_in, f32x2 direction_out) {
        // The miter length is 1 / cos(turn / 2).
        constexpr auto k_min_cos_turn = (2.0f / (k_miter_limit * k_miter_limit)) - 1.0f;
        return Dot(direction_in, direction_out) < k_min_cos_turn;
    }

    DrawVert* vtx;
    DrawIdx* idx;
    u32 next_idx;
    u32 col;
    StrokeProfile profile;
    u32 vtx_per_section;
    u32 num_sections = 0;
};

static void AddStroke(DrawList& draw_list,
                      Span<f32x2 const> all_points,
                      u32 col,
                      bool closed,
                      StrokeProfile const& profile) {
    if ((col & k_alpha_mask) == 0) return;

    auto const scratch_cursor = draw_list.scratch_arena.TotalUsed();
    DEFER { draw_list.scratch_arena.RewindTo(scratch_cursor); };
    auto const points = DistinctPoints(draw_list.scratch_arena, all_points, closed);
    if (points.size < 2) return;
    if (points.size == 2) closed = false;

    auto const num_points = (u32)points.size;
    auto const num_segments = closed ? num_points : num_points - 1;

    struct Segment {
        f32x2 direction;
        f32 length;
    };
    auto const segment = [&](u32 index) -> Segment {
        auto const delta = points[(index + 1) % num_points] - points[index];
        auto const length = Length(delta);
        return {.direction = delta / length, .length = length};
    };

    // Each cap replaces its point's section.
    auto max_sections =
        num_points + (closed ? 0 : 2 * (profile.round_caps ? StrokeWriter::NumRoundCapSegments(profile) : 1));
    {
        auto previous = segment(closed ? num_segments - 1 : 0);
        for (auto const index : Range(closed ? 0u : 1u, num_segments)) {
            auto const next = segment(index);
            if (StrokeWriter::NeedsRoundJoin(previous.direction, next.direction))
                max_sections += k_max_round_join_segments;
            previous = next;
        }
    }

    auto const vtx_per_section = StrokeWriter::VtxPerSection(profile);
    auto const max_idx = max_sections * (vtx_per_section - 1) * 6;
    auto const max_vtx = max_sections * vtx_per_section;
    draw_list.PrimReserve(max_idx, max_vtx);
    auto const first_idx = draw_list.vtx_current_idx;
    StrokeWriter writer {
        .vtx = draw_list.vtx_write_ptr,
        .idx = draw_list.idx_write_ptr,
        .next_idx = first_idx,
        .col = col,
        .profile = profile,
        .vtx_per_section = vtx_per_section,
    };

    // Caps take the reach of the join next to them, or none if that's a round join.
    auto const neighbouring_reach = [&](u32 join_index) -> SideReach {
        if (num_points < 3) return {1, 1};
        auto const in = segment(join_index - 1);
        auto const out = segment(join_index);
        if (StrokeWriter::NeedsRoundJoin(in.direction, out.direction)) return {1, 1};
        return JoinReach(profile, in.direction, out.direction, Min(in.length, out.length));
    };

    auto previous = segment(closed ? num_segments - 1 : 0);
    if (!closed)
        writer.AddCap(points[0],
                      previous.direction,
                      previous.length,
                      LeftNormal(previous.direction),
                      true,
                      neighbouring_reach(1));
    for (auto const index : Range(closed ? 0u : 1u, num_segments)) {
        auto const next = segment(index);
        writer.AddJoin(points[index], previous.direction, next.direction, Min(previous.length, next.length));
        previous = next;
    }
    if (closed)
        writer.Connect(writer.next_idx - vtx_per_section, first_idx);
    else
        writer.AddCap(points[num_points - 1],
                      -previous.direction,
                      previous.length,
                      LeftNormal(previous.direction),
                      false,
                      neighbouring_reach(num_points - 2));

    draw_list.PrimUnreserve((u32)((draw_list.idx_write_ptr + max_idx) - writer.idx),
                            (u32)((draw_list.vtx_write_ptr + max_vtx) - writer.vtx));
    draw_list.vtx_write_ptr = writer.vtx;
    draw_list.idx_write_ptr = writer.idx;
    draw_list.vtx_current_idx = writer.next_idx;
}

void DrawList::AddPolyline(Span<f32x2 const> points, u32 col, bool closed, f32 thickness, LineCap cap) {
    // Strokes can't be drawn narrower than a pixel, so fade them out instead.
    col = ScaleAlpha(col, Clamp01(thickness));
    auto const half_width = Max(thickness, 1.0f) * 0.5f;
    AddStroke(*this,
              points,
              col,
              closed,
              {
                  .solid_half_width = half_width - k_half_fringe,
                  .outer_half_width = half_width + k_half_fringe,
                  .solid_uv = fonts.atlas.tex_uv_white_pixel,
                  .outer_uv = fonts.atlas.tex_uv_white_pixel,
                  .blurred = false,
                  .round_caps = cap == LineCap::Round,
              });
}

// Without a brush, the inside is a single fan. With one, it's cut into pieces so that the brush can colour
// it.
static void AddConvexFill(DrawList& draw_list, Span<f32x2 const> all_points, u32 col, Brush const* brush) {
    auto const scratch_cursor = draw_list.scratch_arena.TotalUsed();
    DEFER { draw_list.scratch_arena.RewindTo(scratch_cursor); };
    auto const points = DistinctPoints(draw_list.scratch_arena, all_points, true);
    if (points.size < 3) return;
    auto const num_points = (u32)points.size;

    auto twice_signed_area = 0.0f;
    auto perimeter = 0.0f;
    for (auto const index : Range(num_points)) {
        auto const next = points[(index + 1) % num_points];
        twice_signed_area += Cross(points[index] - points[0], next - points[0]);
        perimeter += Length(next - points[index]);
    }
    auto const outward_sign = twice_signed_area >= 0 ? 1.0f : -1.0f;

    // Shapes thinner than a pixel don't have room for the solid part of the ramp. This is half the width of a
    // long thin shape, and is only smaller than the fringe when the shape is tiny. The alpha is reduced so
    // that the total coverage is still right.
    auto const inset = Min(k_half_fringe, Abs(twice_signed_area) * 0.5f / perimeter);
    col = ScaleAlpha(col, 4.0f * inset / (1.0f + (2.0f * inset)));
    if ((col & k_alpha_mask) == 0) return;

    auto const num_fan_indices = brush ? 0 : (num_points - 2) * 3;
    draw_list.PrimReserve(num_fan_indices + (num_points * 6), num_points * 2);
    auto const uv = draw_list.fonts.atlas.tex_uv_white_pixel;
    auto const first_idx = draw_list.vtx_current_idx;
    auto const solid_idx = [&](u32 index) { return (DrawIdx)(first_idx + (index * 2)); };
    auto const outer_idx = [&](u32 index) { return (DrawIdx)(first_idx + (index * 2) + 1); };

    auto const edge_normal = [&](u32 index) {
        auto const delta = points[(index + 1) % num_points] - points[index];
        return LeftNormal(delta) * (outward_sign / Length(delta));
    };

    auto const solid_points = brush ? draw_list.scratch_arena.Alloc<f32x2>(num_points) : Span<f32x2> {};

    auto& vtx = draw_list.vtx_write_ptr;
    auto& idx = draw_list.idx_write_ptr;
    auto previous_normal = edge_normal(num_points - 1);
    for (auto const index : Range(num_points)) {
        auto const normal = edge_normal(index);
        auto const offset = MiterOffset(previous_normal, normal, 2.0f);
        previous_normal = normal;
        auto const solid_point = points[index] - (offset * inset);
        if (brush) solid_points[index] = solid_point;
        *vtx++ = {.pos = solid_point, .uv = uv, .col = col};
        *vtx++ = {
            .pos = points[index] + (offset * k_half_fringe),
            .uv = uv,
            .col = col & k_alpha_mask_inv,
        };

        auto const next = (index + 1) % num_points;
        idx[0] = solid_idx(index);
        idx[1] = outer_idx(index);
        idx[2] = outer_idx(next);
        idx[3] = solid_idx(index);
        idx[4] = outer_idx(next);
        idx[5] = solid_idx(next);
        idx += 6;
    }

    if (!brush) {
        for (auto const index : Range(2u, num_points)) {
            idx[0] = solid_idx(0);
            idx[1] = solid_idx(index - 1);
            idx[2] = solid_idx(index);
            idx += 3;
        }
    }
    draw_list.vtx_current_idx += num_points * 2;

    if (brush) AddBrushCutPolygon(draw_list, solid_points, *brush, col);
}

void DrawList::AddConvexPolyFilled(Span<f32x2 const> points, u32 col) {
    AddConvexFill(*this, points, col, nullptr);
}

void DrawList::AddAreaFilled(Span<f32x2 const> points, f32 baseline_y, u32 col, u32 baseline_col) {
    if ((col & k_alpha_mask) == 0 && (baseline_col & k_alpha_mask) == 0) return;
    if (points.size < 2) return;

    // Where the line crosses the baseline we need a point, otherwise the quad would be self-intersecting.
    auto const scratch_cursor = scratch_arena.TotalUsed();
    DEFER { scratch_arena.RewindTo(scratch_cursor); };
    ArrayList<f32x2> top_edge {};
    Reserve(top_edge, scratch_arena, points.size * 2);
    for (auto const point : points) {
        if (top_edge.size) {
            auto const previous = Last(top_edge);
            auto const previous_height = previous.y - baseline_y;
            auto const height = point.y - baseline_y;
            if (previous_height * height < 0) {
                auto const t = previous_height / (previous_height - height);
                AppendAssumeCapacity(top_edge, f32x2 {previous.x + ((point.x - previous.x) * t), baseline_y});
            }
        }
        AppendAssumeCapacity(top_edge, point);
    }

    auto const num_points = (u32)top_edge.size;
    auto const uv = fonts.atlas.tex_uv_white_pixel;
    PrimReserve((num_points - 1) * 6, num_points * 2);
    for (auto const index : Range(num_points)) {
        auto const on_baseline = top_edge[index].y == baseline_y;
        *vtx_write_ptr++ = {.pos = top_edge[index], .uv = uv, .col = on_baseline ? baseline_col : col};
        *vtx_write_ptr++ = {.pos = {top_edge[index].x, baseline_y}, .uv = uv, .col = baseline_col};
        if (index == num_points - 1) break;

        auto const first_idx = vtx_current_idx + (index * 2);
        idx_write_ptr[0] = (DrawIdx)first_idx;
        idx_write_ptr[1] = (DrawIdx)(first_idx + 2);
        idx_write_ptr[2] = (DrawIdx)(first_idx + 3);
        idx_write_ptr[3] = (DrawIdx)first_idx;
        idx_write_ptr[4] = (DrawIdx)(first_idx + 3);
        idx_write_ptr[5] = (DrawIdx)(first_idx + 1);
        idx_write_ptr += 6;
    }
    vtx_current_idx += num_points * 2;
}

void DrawList::PathArcTo(f32x2 centre, f32 radius, f32 start_radians, f32 end_radians) {
    if (radius <= 0) {
        PathLineTo(centre);
        return;
    }
    auto const sweep = end_radians - start_radians;
    auto const point_at = [&](f32 fraction, f32 distance) {
        auto const angle = start_radians + (sweep * fraction);
        return centre + (f32x2 {Cos(angle), Sin(angle)} * distance);
    };
    auto const num_segments = NumArcSegments(radius, sweep);

    // Points placed outside the arc let each chord pass as far inside the arc as its ends are outside it, so
    // the same tolerance allows chords that turn through sqrt(2) times the angle. The arc's own ends stay on
    // it so that it joins up with whatever comes next; the chords beside them turn through half the angle to
    // stay within the tolerance.
    auto const num_straddling_points = NumArcSegments(radius * 0.5f, sweep);
    if (num_straddling_points + 1 >= num_segments) {
        Reserve(path, path.size + num_segments + 1);
        for (auto const segment_index : Range(num_segments + 1))
            PathLineTo(point_at((f32)segment_index / (f32)num_segments, radius));
        return;
    }

    auto const half_step = Abs(sweep) / (f32)num_straddling_points * 0.5f;
    auto const outside_radius = radius * 2.0f / (1.0f + Cos(half_step));
    Reserve(path, path.size + num_straddling_points + 2);
    PathLineTo(point_at(0, radius));
    for (auto const point_index : Range(num_straddling_points))
        PathLineTo(point_at(((f32)point_index + 0.5f) / (f32)num_straddling_points, outside_radius));
    PathLineTo(point_at(1, radius));
}

struct CornerGeometry {
    f32x2 inwards; // Direction from the corner to the centre of its arc, for each axis.
    f32 start_radians; // The arc is a clockwise quarter-turn from here.
};

static CornerGeometry GeometryForCorner(Corners corner) {
    switch ((u8)corner) {
        case 0b1000: return {.inwards = {1, 1}, .start_radians = k_pi<>};
        case 0b0100: return {.inwards = {-1, 1}, .start_radians = k_pi<> * 1.5f};
        case 0b0010: return {.inwards = {-1, -1}, .start_radians = 0};
        case 0b0001: return {.inwards = {1, -1}, .start_radians = k_pi<> * 0.5f};
        default: PanicIfReached();
    }
    return {};
}

void DrawList::PathCornerTo(f32x2 point, f32 radius, Corners corner) {
    if (radius <= 0) {
        PathLineTo(point);
        return;
    }
    auto const geometry = GeometryForCorner(corner);
    PathArcTo(point + (geometry.inwards * radius),
              radius,
              geometry.start_radians,
              geometry.start_radians + (k_pi<> * 0.5f));
}

void DrawList::PathRect(f32x2 a, f32x2 b, f32 rounding, Corners corners_to_round) {
    auto const has_both = [&](u8 corners) { return ((u8)corners_to_round & corners) == corners; };
    auto const size = b - a;
    // Two rounded corners on the same side have to share its length.
    auto const max_x = size.x * ((has_both(0b1100) || has_both(0b0011)) ? 0.5f : 1.0f);
    auto const max_y = size.y * ((has_both(0b1001) || has_both(0b0110)) ? 0.5f : 1.0f);
    auto const radius = Min(rounding, max_x, max_y);
    auto const corner = [&](f32x2 point, Corners flag) {
        PathCornerTo(point, (corners_to_round & flag) ? radius : 0.0f, flag);
    };
    corner(a, 0b1000);
    corner(f32x2 {b.x, a.y}, 0b0100);
    corner(b, 0b0010);
    corner(f32x2 {a.x, b.y}, 0b0001);
}

void DrawList::AddLine(f32x2 a, f32x2 b, u32 col, f32 thickness, LineCap cap) {
    AddPolyline(Array {a, b}, col, false, thickness, cap);
}

// Fractional borders and gridlines would be smeared across an extra row of pixels.
static f32 WholePixelThickness(f32 thickness) { return Max(1.0f, Round(thickness)); }

void DrawList::AddHorizontalLine(f32 x0, f32 x1, f32 y, u32 col, f32 thickness) {
    auto const height = WholePixelThickness(thickness);
    auto const top = Floor(y - ((height - 1) * 0.5f));
    AddRectFilled(f32x2 {x0, top}, f32x2 {x1, top + height}, col);
}

void DrawList::AddVerticalLine(f32 x, f32 y0, f32 y1, u32 col, f32 thickness) {
    auto const width = WholePixelThickness(thickness);
    auto const left = Floor(x - ((width - 1) * 0.5f));
    AddRectFilled(f32x2 {left, y0}, f32x2 {left + width, y1}, col);
}

void DrawList::AddBorderEdges(Rect r, u32 col, Edges edges, f32 thickness) {
    auto const min = Round(r.Min());
    auto const max = Round(r.Max());
    auto const size = Min(WholePixelThickness(thickness), max.x - min.x, max.y - min.y);
    if (size <= 0) return;

    // The top and bottom own the corners so that translucent colours don't overlap.
    auto const left_right_top = min.y + ((edges & 0b1000) ? size : 0);
    auto const left_right_bottom = Max(left_right_top, max.y - ((edges & 0b0010) ? size : 0));
    if (edges & 0b1000) AddRectFilled(min, f32x2 {max.x, min.y + size}, col);
    if (edges & 0b0010) AddRectFilled(f32x2 {min.x, max.y - size}, max, col);
    if (edges & 0b0001)
        AddRectFilled(f32x2 {min.x, left_right_top}, f32x2 {min.x + size, left_right_bottom}, col);
    if (edges & 0b0100)
        AddRectFilled(f32x2 {max.x - size, left_right_top}, f32x2 {max.x, left_right_bottom}, col);
}

void DrawList::AddRect(f32x2 a, f32x2 b, u32 col, f32 rounding, Corners corners_to_round, f32 thickness) {
    if ((col & k_alpha_mask) == 0) return;
    if (rounding <= 0 || corners_to_round == 0) {
        AddBorderEdges(Rect::FromMinMax(a, b), col, 0b1111, thickness);
        return;
    }

    auto const stroke_width = WholePixelThickness(thickness);
    if (Min(b.x - a.x, b.y - a.y) <= stroke_width * 2) {
        AddRectFilled(a, b, col, rounding, corners_to_round);
        return;
    }

    // The path is the centre of the stroke, so its corners are tighter than the outside edge's.
    auto const inset = stroke_width * 0.5f;
    PathRect(a + inset, b - inset, rounding - inset, corners_to_round);
    PathStroke(col, true, stroke_width);
}

void DrawList::AddRectFilled(f32x2 a, f32x2 b, u32 col, f32 rounding, Corners corners_to_round) {
    if ((col & k_alpha_mask) == 0) return;
    if (rounding > 0 && corners_to_round != 0) {
        PathRect(a, b, rounding, corners_to_round);
        PathFill(col);
    } else {
        PrimReserve(6, 4);
        PrimRect(a, b, col);
    }
}

void DrawList::AddRectFilledMultiColor(f32x2 a,
                                       f32x2 c,
                                       u32 col_top_left,
                                       u32 col_top_right,
                                       u32 col_bot_right,
                                       u32 col_bot_left) {
    AddQuadFilledMultiColor(a,
                            f32x2 {c.x, a.y},
                            c,
                            f32x2 {a.x, c.y},
                            col_top_left,
                            col_top_right,
                            col_bot_right,
                            col_bot_left);
}

void DrawList::AddQuadFilledMultiColor(f32x2 top_left,
                                       f32x2 top_right,
                                       f32x2 bot_right,
                                       f32x2 bot_left,
                                       u32 col_top_left,
                                       u32 col_top_right,
                                       u32 col_bot_right,
                                       u32 col_bot_left) {
    if (((col_top_left | col_top_right | col_bot_right | col_bot_left) & k_alpha_mask) == 0) return;

    auto const uv = fonts.atlas.tex_uv_white_pixel;
    PrimReserve(6, 4);
    PrimQuad(*this,
             {
                 .top_left = {.pos = top_left, .uv = uv, .col = col_top_left},
                 .top_right = {.pos = top_right, .uv = uv, .col = col_top_right},
                 .bottom_right = {.pos = bot_right, .uv = uv, .col = col_bot_right},
                 .bottom_left = {.pos = bot_left, .uv = uv, .col = col_bot_left},
             });
}

static f32x2 BlurCurveUv(FontAtlas const& atlas, f32 position, f32 v) {
    auto const& uvs = atlas.blur_curve_uvs;
    return {LinearInterpolate(Clamp01(position), uvs.u_start, uvs.u_end), v};
}

// A rounded rect blurred with a Gaussian. blur_extent is how far the blur spreads either side of the edge (3
// standard deviations).
//
// There are 2 rings: the outline pushed inwards by blur_extent and outwards by blur_extent, and the texture's
// blur curve is stretched between them, so every pixel's opacity comes from its distance to the edge. Each
// corner is an arc around a fixed centre, inset by at least blur_extent so the inner ring can shrink to a
// point but never fold over itself. Small shapes can't fit the inner ring, so it stops short and the middle
// is less than opaque, as a real blur would be.
static void AddBlurredRect(DrawList& draw_list,
                           f32x2 a,
                           f32x2 b,
                           u32 col,
                           f32 blur_extent,
                           f32 rounding,
                           Corners corners_to_round) {
    if ((col & k_alpha_mask) == 0) return;
    ASSERT(blur_extent >= 0);
    if (blur_extent < 0.01f) {
        draw_list.AddRectFilled(a, b, col, rounding, corners_to_round);
        return;
    }

    auto const max_inset = Max(Min(b.x - a.x, b.y - a.y) * 0.5f, 0.0f);

    struct Corner {
        f32x2 centre;
        f32 inset; // Also the radius of the arc at the edge.
        f32 start_angle;
        u32 num_segments;
    };
    auto const corner = [&](f32x2 point, f32x2 inwards, Corners flag, f32 start_angle) {
        auto const corner_rounding = (corners_to_round & flag) ? rounding : 0.0f;
        auto const inset = Min(Max(corner_rounding, blur_extent), max_inset);
        return Corner {
            .centre = point + (inwards * inset),
            .inset = inset,
            .start_angle = start_angle,
            .num_segments = Clamp(NumArcSegments(inset + blur_extent, k_pi<> * 0.5f), 2u, 16u),
        };
    };
    Array const corners {
        corner(a, f32x2 {1, 1}, 0b1000, k_pi<>),
        corner(f32x2 {b.x, a.y}, f32x2 {-1, 1}, 0b0100, k_pi<> * 1.5f),
        corner(b, f32x2 {-1, -1}, 0b0010, 0),
        corner(f32x2 {a.x, b.y}, f32x2 {1, -1}, 0b0001, k_pi<> * 0.5f),
    };

    auto inner_distance = -blur_extent;
    u32 points_per_ring = 0;
    for (auto const& c : corners) {
        inner_distance = Max(inner_distance, -c.inset);
        points_per_ring += c.num_segments + 1;
    }

    auto const& atlas = draw_list.fonts.atlas;
    auto const edge_v = atlas.blur_curve_uvs.edge_v;
    auto const ring_uv = [&](f32 distance_from_edge) {
        return BlurCurveUv(atlas, (distance_from_edge + blur_extent) / (2 * blur_extent), edge_v);
    };

    draw_list.PrimReserve(((points_per_ring - 2) * 3) + (points_per_ring * 6), points_per_ring * 2);
    auto const first_vtx_idx = draw_list.vtx_current_idx;
    auto& vtx = draw_list.vtx_write_ptr;
    auto& idx = draw_list.idx_write_ptr;

    for (auto const distance_from_edge : Array {inner_distance, blur_extent}) {
        auto const uv = ring_uv(distance_from_edge);
        for (auto const& c : corners) {
            auto const radius = Max(c.inset + distance_from_edge, 0.0f);
            for (auto const segment_index : Range(c.num_segments + 1)) {
                auto const angle = c.start_angle + ((f32)segment_index / (f32)c.num_segments * k_pi<> * 0.5f);
                *vtx++ = {.pos = c.centre + (f32x2 {Cos(angle), Sin(angle)} * radius), .uv = uv, .col = col};
            }
        }
    }

    for (auto const point_index : Range(2u, points_per_ring)) {
        idx[0] = (DrawIdx)first_vtx_idx;
        idx[1] = (DrawIdx)(first_vtx_idx + point_index - 1);
        idx[2] = (DrawIdx)(first_vtx_idx + point_index);
        idx += 3;
    }

    auto const inner_ring = first_vtx_idx;
    auto const outer_ring = first_vtx_idx + points_per_ring;
    for (auto const point_index : Range(points_per_ring)) {
        auto const next_point_index = (point_index + 1) % points_per_ring;
        idx[0] = (DrawIdx)(inner_ring + point_index);
        idx[1] = (DrawIdx)(outer_ring + point_index);
        idx[2] = (DrawIdx)(outer_ring + next_point_index);
        idx[3] = (DrawIdx)(inner_ring + point_index);
        idx[4] = (DrawIdx)(outer_ring + next_point_index);
        idx[5] = (DrawIdx)(inner_ring + next_point_index);
        idx += 6;
    }

    draw_list.vtx_current_idx += points_per_ring * 2;
}

void DrawList::AddDropShadow(f32x2 a,
                             f32x2 b,
                             u32 col,
                             f32 blur_size,
                             f32 rounding,
                             Corners corners_to_round) {
    if ((col & k_alpha_mask) == 0) return;
    auto const offset = f32x2 {blur_size} / f32x2 {7.0f, 5.0f};
    PushClipRectFullScreen();
    AddBlurredRect(*this, a + offset, b + offset, col, blur_size * 0.5f, rounding, corners_to_round);
    PopClipRect();
}

void DrawList::AddVignetteRect(Rect r, u32 colour, f32 inner_radius_fraction, u32 subdivisions) {
    if ((colour & k_alpha_mask) == 0) return;
    if (subdivisions == 0) return;

    auto const base_alpha = (f32)((colour >> k_alpha_shift) & 0xFF);
    auto const colour_no_alpha = colour & k_alpha_mask_inv;

    // Compute vignette alpha for a point based on its elliptical distance from centre
    auto const inv_range = 1.0f / Max(1.0f - inner_radius_fraction, 0.001f);
    auto vignette_colour = [&](f32 nx, f32 ny) -> u32 {
        // Elliptical distance normalised to 0-1 (0 = centre, 1 = edge)
        auto const dist = Sqrt((nx * nx) + (ny * ny));
        // Smoothstep falloff
        auto t = Clamp((dist - inner_radius_fraction) * inv_range, 0.0f, 1.0f);
        t = t * t * (3.0f - (2.0f * t));
        auto const a = (u8)(base_alpha * t);
        return colour_no_alpha | ((u32)a << k_alpha_shift);
    };

    // Build a grid of positions and colours. Each vertex gets alpha based on its actual
    // distance from centre, so there are no seam artifacts at diagonals.
    auto const n = subdivisions + 1;
    auto const total_verts = n * n;
    auto* cols = (u32*)__builtin_alloca(total_verts * sizeof(u32));
    auto* positions = (f32x2*)__builtin_alloca(total_verts * sizeof(f32x2));

    for (u32 yi = 0; yi < n; ++yi) {
        auto const fy = (f32)yi / (f32)(n - 1);
        auto const ny = (fy * 2.0f) - 1.0f; // -1 to 1
        auto const py = r.y + (r.h * fy);

        for (u32 xi = 0; xi < n; ++xi) {
            auto const fx = (f32)xi / (f32)(n - 1);
            auto const nx = (fx * 2.0f) - 1.0f; // -1 to 1
            auto const idx = (yi * n) + xi;
            positions[idx] = {r.x + (r.w * fx), py};
            cols[idx] = vignette_colour(nx, ny);
        }
    }

    // Draw quads between grid points
    for (u32 yi = 0; yi < subdivisions; ++yi) {
        for (u32 xi = 0; xi < subdivisions; ++xi) {
            auto const tl = (yi * n) + xi;
            auto const tr = tl + 1;
            auto const bl = tl + n;
            auto const br = bl + 1;

            // Skip fully transparent quads
            if (((cols[tl] | cols[tr] | cols[bl] | cols[br]) & k_alpha_mask) == 0) continue;

            AddQuadFilledMultiColor(positions[tl],
                                    positions[tr],
                                    positions[br],
                                    positions[bl],
                                    cols[tl],
                                    cols[tr],
                                    cols[br],
                                    cols[bl]);
        }
    }
}

void DrawList::AddCircleFilled(f32x2 centre, f32 radius, u32 col) {
    if ((col & k_alpha_mask) == 0) return;
    if (radius <= 0) return;
    PathArcTo(centre, radius, 0, k_tau<>);
    PathFill(col);
}

static f32x2 CalcTextPosition(Font* font,
                              f32 font_size,
                              f32x2 r_min,
                              f32x2 r_max,
                              TextJustification justification,
                              String text,
                              f32x2* calculated_size) {
    f32x2 pos = r_min;
    if (justification != TextJustification::TopLeft) {
        Optional<f32x2> size = {};
        auto const height = font_size;
        if (justification & TextJustification::Left) {
            pos.x = r_min.x;
        } else {
            auto const width = font->CalcTextSize(text, {.font_size = font_size}).x;
            size = f32x2 {width, height};
            if (justification & TextJustification::Right)
                pos.x = r_max.x - width;
            else if (justification & TextJustification::HorizontallyCentred)
                pos.x = r_min.x + ((r_max.x - r_min.x) / 2) - (width / 2);
        }

        if (justification & TextJustification::Baseline)
            pos.y = r_max.y - height + (-font->descent);
        else if (justification & TextJustification::Top)
            pos.y = r_min.y;
        else if (justification & TextJustification::Bottom)
            pos.y = r_max.y - height;
        else if (justification & TextJustification::VerticallyCentred)
            pos.y = r_min.y + ((r_max.y - r_min.y) / 2) - (height / 2);
        if (calculated_size && size) *calculated_size = *size;
    }
    return pos;
}

String OverflowText(OverflowTextArgs const& args) {
    String constexpr k_dots {".."};
    auto constexpr k_epsilon = 1.0f;

    if (args.overflow_type != TextOverflowType::AllowOverflow) {
        auto const text_width = args.text_size
                                    ? args.text_size->x
                                    : args.font->CalcTextSize(args.str, {.font_size = args.font_size}).x;
        if (text_width > (args.r.w + k_epsilon)) {
            f32 const dots_size = args.font->CalcTextSize(k_dots, {.font_size = args.font_size}).x;
            f32 line_width = 0;

            if (args.overflow_type == TextOverflowType::ShowDotsOnRight) {
                char const* s = args.str.data;
                auto const end = End(args.str);
                while (s < end) {
                    auto prev_s = s;
                    auto c = (u32)*s;
                    if (c < 0x80) {
                        s += 1;
                    } else {
                        s += Utf8CharacterToUtf32(&c, s, end, k_max_u16_codepoint);
                        if (c == 0) break;
                    }

                    if (c < 32) {
                        if (c == '\n' || c == '\r') continue;
                    }

                    f32 const char_width = args.font->GetCharAdvance((Char16)c) * args.font_scaling;

                    line_width += char_width;

                    if ((line_width + dots_size) > args.r.w) {
                        AllocatingWriter buffer {args.allocator};
                        buffer.Append(args.str.SubSpan(0, (usize)(prev_s - args.str.data)));
                        buffer.Append(k_dots);
                        args.text_pos.x = args.r.x;
                        return buffer.ToOwnedString();
                    }
                }
            } else if (args.overflow_type == TextOverflowType::ShowDotsOnLeft) {
                auto get_char_previous_to_end = [](char const* start, char const* end) {
                    char const* prev_s = start;
                    for (auto s = start; s < end && *s != '\0';) {
                        s = IncrementUTF8Characters(s, 1);
                        if (s >= end) return prev_s;
                        prev_s = s;
                    }
                    return start;
                };

                char const* start = args.str.data;
                char const* end = End(args.str);
                char const* s = get_char_previous_to_end(start, end);
                while (s > start) {
                    auto prev_s = s;
                    auto c = (u32)*s;
                    if (c < 0x80) {
                    } else {
                        Utf8CharacterToUtf32(&c, s, end, k_max_u16_codepoint);
                        if (c == 0) break;
                    }

                    if (c < 32) {
                        if (c == '\n' || c == '\r') continue;
                    }

                    f32 const char_width = args.font->GetCharAdvance((Char16)c) * args.font_scaling;

                    line_width += char_width;

                    if ((line_width + dots_size) > args.r.w) {
                        AllocatingWriter buffer {args.allocator};
                        buffer.Append(k_dots);
                        buffer.Append(String(prev_s, (usize)(end - prev_s)));
                        args.text_pos.x = args.r.Right() - (line_width + dots_size);
                        return buffer.ToOwnedString();
                    }

                    s = get_char_previous_to_end(start, s);
                }
            }
        }
    }

    return args.str;
}

void DrawList::AddTextInRect(Rect r, u32 col, String str, AddTextInRectOptions const& options) {
    auto const font = fonts.Current();
    auto const font_size =
        (options.font_size != 0 ? options.font_size : font->font_size) * options.font_scaling;

    ArenaStartingFixed<1000> temp_allocator {Malloc::Instance()};

    f32x2 text_size {-1, -1};
    auto text_pos =
        CalcTextPosition(font, font_size, r.Min(), r.Max(), options.justification, str, &text_size);

    f32 wrap_width = options.wrap_width;

    if (options.overflow_type != TextOverflowType::AllowOverflow) {
        wrap_width = 0;
        str = OverflowText({
            .font = font,
            .font_size = font_size,
            .r = r,
            .str = str,
            .overflow_type = options.overflow_type,
            .font_scaling = options.font_scaling,
            .text_size = (text_size.x != -1) ? Optional<f32x2> {text_size} : k_nullopt,
            .allocator = temp_allocator,
            .text_pos = text_pos,
        });
    }

    font->RenderText(this, font_size, text_pos, col, Last(clip_rect_stack), str, wrap_width, false);
}

void DrawList::AddText(f32x2 pos, u32 col, String str, AddTextOptions const& options) {
    if ((col & k_alpha_mask) == 0) return;
    if (str.size == 0) return;

    auto const clip_rect = Last(clip_rect_stack);
    auto const font = fonts.Current();
    auto const font_size =
        (options.font_size != 0 ? options.font_size : font->font_size) * options.font_scaling;
    font->RenderText(this,
                     font_size,
                     pos,
                     col,
                     clip_rect,
                     str,
                     options.wrap_width,
                     false,
                     options.multiline_alignment,
                     options.multiline_alignment_width);
}

static void ShadeVertsLinearUV(DrawList* draw_list,
                               u32 vert_start_idx,
                               u32 vert_end_idx,
                               f32x2 a,
                               f32x2 b,
                               f32x2 uv_a,
                               f32x2 uv_b,
                               bool clamp) {
    f32x2 const size = b - a;
    f32x2 const uv_size = uv_b - uv_a;
    auto const scale =
        f32x2 {size.x != 0.0f ? (uv_size.x / size.x) : 0.0f, size.y != 0.0f ? (uv_size.y / size.y) : 0.0f};

    DrawVert* vert_start = draw_list->vtx_buffer.data + vert_start_idx;
    DrawVert* vert_end = draw_list->vtx_buffer.data + vert_end_idx;
    if (clamp) {
        f32x2 const min = Min(uv_a, uv_b);
        f32x2 const max = Max(uv_a, uv_b);
        for (DrawVert* vertex = vert_start; vertex < vert_end; ++vertex)
            vertex->uv = Clamp(uv_a + ((vertex->pos - a) * scale), min, max);
    } else {
        for (DrawVert* vertex = vert_start; vertex < vert_end; ++vertex)
            vertex->uv = uv_a + ((vertex->pos - a) * scale);
    }
}

void DrawList::AddImage(TextureHandle user_texture_id, f32x2 a, f32x2 b, f32x2 uv0, f32x2 uv1, u32 col) {
    if ((col & k_alpha_mask) == 0) return;
    if (user_texture_id == renderer.invalid_texture) return;

    // FIXME-OPT: This is wasting draw calls.
    bool const push_texture_id = !texture_id_stack.size || user_texture_id != Last(texture_id_stack);
    if (push_texture_id) PushTextureHandle(user_texture_id);

    PrimReserve(6, 4);
    PrimRectUV(a, b, uv0, uv1, col);

    if (push_texture_id) PopTextureHandle();
}

void DrawList::AddImageRounded(TextureHandle user_texture_id,
                               f32x2 p_min,
                               f32x2 p_max,
                               f32x2 uv_min,
                               f32x2 uv_max,
                               u32 col,
                               f32 rounding,
                               u4 rounding_corners) {
    if ((col & k_alpha_mask) == 0) return;
    if (user_texture_id == renderer.invalid_texture) return;

    if (rounding <= 0.0f || (u8)rounding_corners == 0) {
        AddImage(user_texture_id, p_min, p_max, uv_min, uv_max, col);
        return;
    }

    bool const push_texture_id = !texture_id_stack.size || user_texture_id != Last(texture_id_stack);
    if (push_texture_id) PushTextureHandle(user_texture_id);

    auto const vert_start_idx = (u32)vtx_buffer.size;
    PathRect(p_min, p_max, rounding, rounding_corners);
    PathFill(col);
    auto const vert_end_idx = (u32)vtx_buffer.size;
    ShadeVertsLinearUV(this, vert_start_idx, vert_end_idx, p_min, p_max, uv_min, uv_max, true);

    if (push_texture_id) PopTextureHandle();
}

//
// Brushes and glows
//

constexpr u32 k_brush_mask_col = 0xffffffff;

void DrawList::ApplyBrush(u32 first_vtx_index, Brush const& brush) {
    ASSERT(first_vtx_index <= vtx_buffer.size);
    for (auto* vertex = vtx_buffer.data + first_vtx_index; vertex != vtx_buffer.data + vtx_buffer.size;
         ++vertex) {
        auto const mask_alpha = (f32)(vertex->col >> k_alpha_shift) / 255.0f;
        vertex->col = ScaleAlpha(brush.ColourAt(vertex->pos), mask_alpha);
    }
}

void DrawList::AddConvexPolyFilled(Span<f32x2 const> points, Brush const& brush) {
    if (brush.type == Brush::Type::Solid) {
        AddConvexPolyFilled(points, brush.gradient.stops[0].colour);
        return;
    }
    auto const first_vtx_index = (u32)vtx_buffer.size;
    auto const scratch_cursor = scratch_arena.TotalUsed();
    DEFER { scratch_arena.RewindTo(scratch_cursor); };
    AddConvexFill(*this,
                  InsertCutPoints(scratch_arena, points, brush, true, k_half_fringe),
                  k_brush_mask_col,
                  &brush);
    ApplyBrush(first_vtx_index, brush);
}

void DrawList::AddPolyline(Span<f32x2 const> points,
                           Brush const& brush,
                           bool closed,
                           f32 thickness,
                           LineCap cap) {
    if (brush.type == Brush::Type::Solid) {
        AddPolyline(points, brush.gradient.stops[0].colour, closed, thickness, cap);
        return;
    }
    auto const first_vtx_index = (u32)vtx_buffer.size;
    auto const scratch_cursor = scratch_arena.TotalUsed();
    DEFER { scratch_arena.RewindTo(scratch_cursor); };
    AddPolyline(
        InsertCutPoints(scratch_arena, points, brush, closed, (Max(thickness, 1.0f) * 0.5f) + k_half_fringe),
        k_brush_mask_col,
        closed,
        thickness,
        cap);
    ApplyBrush(first_vtx_index, brush);
}

void DrawList::AddRectFilled(Rect r, Brush const& brush, f32 rounding, Corners corners_to_round) {
    if (brush.type == Brush::Type::Solid) {
        AddRectFilled(r, brush.gradient.stops[0].colour, rounding, corners_to_round);
        return;
    }
    PathRect(r.Min(), r.Max(), rounding, corners_to_round);
    PathFill(brush);
}

void DrawList::AddRect(Rect r, Brush const& brush, f32 rounding, Corners corners_to_round, f32 thickness) {
    if (brush.type == Brush::Type::Solid) {
        AddRect(r, brush.gradient.stops[0].colour, rounding, corners_to_round, thickness);
        return;
    }
    auto const stroke_width = WholePixelThickness(thickness);
    auto const inset = stroke_width * 0.5f;
    PathRect(r.Min() + inset, r.Max() - inset, rounding - inset, corners_to_round);
    PathStroke(brush, true, stroke_width);
}

void DrawList::AddCircleFilled(f32x2 centre, f32 radius, Brush const& brush) {
    if (radius <= 0) return;
    PathArcTo(centre, radius, 0, k_tau<>);
    PathFill(brush);
}

void DrawList::AddText(f32x2 pos, Brush const& brush, String str, AddTextOptions const& options) {
    auto const first_vtx_index = (u32)vtx_buffer.size;
    AddText(pos, k_brush_mask_col, str, options);
    ApplyBrush(first_vtx_index, brush);
}

void DrawList::AddGlowRect(Rect r,
                           Brush const& brush,
                           f32 glow_radius,
                           f32 rounding,
                           Corners corners_to_round) {
    ASSERT(glow_radius >= 0);
    auto const first_vtx_index = (u32)vtx_buffer.size;
    AddBlurredRect(*this, r.Min(), r.Max(), k_brush_mask_col, glow_radius, rounding, corners_to_round);
    ApplyBrush(first_vtx_index, brush);
}

void DrawList::AddGlowCircle(f32x2 centre, f32 radius, Brush const& brush, f32 glow_radius) {
    AddGlowRect(Rect::FromMinMax(centre - radius, centre + radius), brush, glow_radius, radius);
}

void DrawList::AddPolylineGlow(Span<f32x2 const> points,
                               Brush const& brush,
                               bool closed,
                               f32 thickness,
                               f32 glow_radius) {
    ASSERT(glow_radius >= 0);
    auto const half_width = Max(thickness, 0.0f) * 0.5f;
    auto const outer_half_width = half_width + glow_radius;
    if (outer_half_width <= 0) return;

    // The ribbon goes from the centre line outwards, and the curve for this ratio of line to blur is picked
    // from the texture's rows.
    auto const core_fraction = half_width / outer_half_width;
    auto const& uvs = fonts.atlas.blur_curve_uvs;
    auto const v = LinearInterpolate(Clamp01(core_fraction / k_max_blurred_line_core_fraction),
                                     uvs.first_line_v,
                                     uvs.last_line_v);

    auto const first_vtx_index = (u32)vtx_buffer.size;
    auto const scratch_cursor = scratch_arena.TotalUsed();
    DEFER { scratch_arena.RewindTo(scratch_cursor); };
    AddStroke(*this,
              InsertCutPoints(scratch_arena, points, brush, closed, outer_half_width),
              k_brush_mask_col,
              closed,
              {
                  .solid_half_width = 0,
                  .outer_half_width = outer_half_width,
                  .solid_uv = BlurCurveUv(fonts.atlas, 0, v),
                  .outer_uv = BlurCurveUv(fonts.atlas, 1, v),
                  .blurred = true,
                  .round_caps = true,
              });
    ApplyBrush(first_vtx_index, brush);
}

// Tests
// ============================================================

#include "base/testing/test_framework.hpp"

struct NullRenderer : public Renderer {
    NullRenderer() : Renderer((TextureHandle)0) {}
    ErrorCodeOr<void> Init(UiSize, void*, void*) override { return k_success; }
    void Deinit() override {}
    void OnResize(UiSize, void*) override {}
    ErrorCodeOr<void> CreateFontTexture(FontAtlas&) override { return k_success; }
    void DestroyFontTexture() override {}
    ErrorCodeOr<TextureHandle> CreateTexture(TexturePixels pixels) override {
        pixels.release(pixels.data, nullptr);
        return invalid_texture;
    }
    void DestroyTexture(TextureHandle&) override {}
    ErrorCodeOr<void> Render(Span<DrawList*>, UiSize, void*, bool) override { return k_success; }
};

struct DrawnGeometry {
    f32 coverage; // Opacity integrated over the area, in pixels.
    f32x2 min;
    f32x2 max;
};

static DrawnGeometry MeasureGeometry(tests::Tester& tester, FunctionRef<void(DrawList&)> draw) {
    NullRenderer renderer;
    Fonts fonts;
    DrawList draw_list {renderer, fonts, tester.scratch_arena};
    draw_list.BeginDraw();
    draw(draw_list);
    draw_list.EndDraw();

    u32 num_command_indices = 0;
    for (auto const& cmd : draw_list.cmd_buffer)
        num_command_indices += cmd.elem_count;
    CHECK_EQ(num_command_indices, (u32)draw_list.idx_buffer.size);
    CHECK_EQ(draw_list.vtx_current_idx, (u32)draw_list.vtx_buffer.size);

    DrawnGeometry result {.coverage = 0, .min = 99999, .max = -99999};
    for (auto const& vertex : draw_list.vtx_buffer) {
        CHECK(!__builtin_isnan(vertex.pos.x) && !__builtin_isnan(vertex.pos.y));
        result.min = Min(result.min, vertex.pos);
        result.max = Max(result.max, vertex.pos);
    }
    for (u32 idx = 0; idx < draw_list.idx_buffer.size; idx += 3) {
        DrawVert corners[3];
        f32 alpha_sum = 0;
        for (auto const corner_index : Range(3u)) {
            auto const vtx_index = draw_list.idx_buffer[idx + corner_index];
            REQUIRE(vtx_index < draw_list.vtx_buffer.size);
            corners[corner_index] = draw_list.vtx_buffer[vtx_index];
            alpha_sum += (f32)(corners[corner_index].col >> k_alpha_shift) / 255.0f;
        }
        auto const area = Abs(Cross(corners[1].pos - corners[0].pos, corners[2].pos - corners[0].pos)) * 0.5f;
        result.coverage += area * alpha_sum / 3.0f;
    }
    return result;
}

constexpr u32 k_test_col = 0xffffffff;

// Circles are drawn as chords, which cut inside the true edge by up to the curve tolerance.
static f32 MaxCircleAreaError(f32 radius) { return k_tau<> * radius * k_curve_tolerance_px; }

TEST_CASE(TestDrawListStrokes) {
    auto const stroke_coverage = [&](Span<f32x2 const> points, bool closed, f32 thickness) {
        return MeasureGeometry(tester,
                               [&](DrawList& d) { d.AddPolyline(points, k_test_col, closed, thickness); })
            .coverage;
    };

    SUBCASE("coverage is length times thickness") {
        for (auto const thickness : Array {0.5f, 1.0f, 1.5f, 2.0f, 7.3f}) {
            CAPTURE(thickness);
            CHECK_APPROX_EQ(stroke_coverage(Array {f32x2 {10, 10}, f32x2 {60, 10}}, false, thickness),
                            50 * thickness,
                            0.5f);
            CHECK_APPROX_EQ(stroke_coverage(Array {f32x2 {10, 10}, f32x2 {40, 50}}, false, thickness),
                            50 * thickness,
                            0.5f);
        }
    }

    SUBCASE("repeated points change nothing") {
        auto const without = stroke_coverage(Array {f32x2 {0, 0}, f32x2 {20, 0}, f32x2 {20, 20}}, false, 2);
        auto const with = stroke_coverage(
            Array {f32x2 {0, 0}, f32x2 {0, 0}, f32x2 {20, 0}, f32x2 {20, 0}, f32x2 {20, 20}, f32x2 {20, 20}},
            false,
            2);
        CHECK_APPROX_EQ(with, without, 0.001f);
        CHECK_EQ(stroke_coverage(Array {f32x2 {5, 5}, f32x2 {5, 5}}, false, 2), 0.0f);
    }

    SUBCASE("sharp turns don't spike") {
        for (auto const tip_x : Array {48.0f, 50.0f, 50.01f, 55.0f}) {
            CAPTURE(tip_x);
            auto const geometry = MeasureGeometry(tester, [&](DrawList& d) {
                d.AddPolyline(Array {f32x2 {50, 100}, f32x2 {tip_x, 50}, f32x2 {50, 100.5f}},
                              k_test_col,
                              false,
                              4);
            });
            CHECK(geometry.min.y >= 50 - 2.5f - 0.01f);
        }
    }

    SUBCASE("round caps add a circle's worth of coverage and reach past the ends") {
        for (auto const thickness : Array {1.0f, 3.0f, 8.0f}) {
            CAPTURE(thickness);
            auto const geometry = MeasureGeometry(tester, [&](DrawList& d) {
                d.AddLine(f32x2 {20, 30}, f32x2 {70, 30}, k_test_col, thickness, LineCap::Round);
            });
            auto const radius = thickness * 0.5f;
            CHECK_APPROX_EQ(geometry.coverage,
                            (50 * thickness) + (k_pi<> * radius * radius),
                            MaxCircleAreaError(radius));
            CHECK_APPROX_EQ(geometry.min.x, 20 - radius - k_half_fringe, 0.01f);
            CHECK_APPROX_EQ(geometry.max.x, 70 + radius + k_half_fringe, 0.01f);
        }
    }

    SUBCASE("strokes without a solid part share their centre vertices") {
        auto const num_vertices = [&](f32 thickness) {
            usize result = 0;
            MeasureGeometry(tester, [&](DrawList& d) {
                d.AddLine(f32x2 {10, 10}, f32x2 {60, 10}, k_test_col, thickness);
                result = d.vtx_buffer.size;
            });
            return result;
        };
        CHECK_EQ(num_vertices(1.0f) * 4, num_vertices(2.0f) * 3);
    }

    return k_success;
}

TEST_CASE(TestDrawListFills) {
    SUBCASE("arcs stay within the curve tolerance and end on the arc") {
        for (auto const radius : Array {0.5f, 2.0f, 6.0f, 14.0f, 50.0f, 400.0f}) {
            for (auto const sweep : Array {0.3f, k_pi<> * 0.5f, -k_pi<> * 1.5f, k_tau<>}) {
                CAPTURE(radius);
                CAPTURE(sweep);
                MeasureGeometry(tester, [&](DrawList& d) {
                    f32x2 const centre {300, 300};
                    d.PathArcTo(centre, radius, 1.0f, 1.0f + sweep);
                    auto const points = d.path.Items();
                    auto const distance = [&](f32x2 point) { return Length(point - centre); };
                    auto const tolerance = k_curve_tolerance_px * 1.1f;
                    CHECK_APPROX_EQ(distance(points[0]), radius, 0.001f);
                    CHECK_APPROX_EQ(distance(Last(points)), radius, 0.001f);
                    for (auto const index : Range(points.size - 1)) {
                        CHECK(distance(points[index]) <= radius + tolerance);
                        CHECK(distance((points[index] + points[index + 1]) * 0.5f) >= radius - tolerance);
                    }
                    d.PathClear();
                });
            }
        }
    }

    SUBCASE("circles have the right area at any size") {
        for (auto const radius : Array {1.0f, 3.65f, 10.0f, 50.0f, 200.0f}) {
            CAPTURE(radius);
            auto const geometry = MeasureGeometry(tester, [&](DrawList& d) {
                d.AddCircleFilled(f32x2 {300, 300}, radius, k_test_col);
            });
            auto const area = k_pi<> * radius * radius;
            CHECK(geometry.coverage > area * 0.9f);
            CHECK(geometry.coverage < area * 1.1f);
            CHECK_APPROX_EQ(geometry.max.x, 300 + radius + 0.5f, 0.15f);
        }
    }

    SUBCASE("winding doesn't matter") {
        for (auto const& points : Array {
                 Array {f32x2 {0, 0}, f32x2 {10, 0}, f32x2 {10, 10}, f32x2 {0, 10}},
                 Array {f32x2 {0, 0}, f32x2 {0, 10}, f32x2 {10, 10}, f32x2 {10, 0}},
             }) {
            auto const geometry =
                MeasureGeometry(tester, [&](DrawList& d) { d.AddConvexPolyFilled(points, k_test_col); });
            CHECK_APPROX_EQ(geometry.coverage, 100.0f, 0.5f);
            CHECK_APPROX_EQ(geometry.min.x, -0.5f, 0.001f);
        }
    }

    SUBCASE("sub-pixel shapes fade") {
        auto const geometry = MeasureGeometry(tester, [&](DrawList& d) {
            d.AddConvexPolyFilled(Array {f32x2 {0, 0}, f32x2 {100, 0}, f32x2 {100, 0.25f}, f32x2 {0, 0.25f}},
                                  k_test_col);
        });
        CHECK_APPROX_EQ(geometry.coverage, 25.0f, 2.0f);
    }

    SUBCASE("area crossing the baseline") {
        auto const geometry = MeasureGeometry(tester, [&](DrawList& d) {
            d.AddAreaFilled(Array {f32x2 {0, -10}, f32x2 {20, 10}}, 0, k_test_col);
        });
        CHECK_APPROX_EQ(geometry.coverage, 100.0f, 0.01f);
    }

    SUBCASE("shaded areas fade to the baseline colour, including where they cross it") {
        NullRenderer renderer;
        Fonts fonts;
        DrawList d {renderer, fonts, tester.scratch_arena};
        d.BeginDraw();
        auto const baseline_col = k_test_col & k_alpha_mask_inv;
        d.AddAreaFilled(Array {f32x2 {0, -10}, f32x2 {20, 10}}, 0, k_test_col, baseline_col);
        d.EndDraw();
        REQUIRE(d.vtx_buffer.size == 6);
        for (auto const& vertex : d.vtx_buffer)
            CHECK(vertex.col == (vertex.pos.y == 0 ? baseline_col : k_test_col));
    }

    return k_success;
}

TEST_CASE(TestDrawListRects) {
    Rect const r {.xywh = {10, 20, 60, 14}};

    SUBCASE("borders are inside the rect") {
        for (auto const thickness : Array {1.0f, 1.5f, 2.0f, 3.0f}) {
            CAPTURE(thickness);
            auto const square =
                MeasureGeometry(tester, [&](DrawList& d) { d.AddRect(r, k_test_col, 0, 0b1111, thickness); });
            CHECK(All(square.min == r.Min()));
            CHECK(All(square.max == r.Max()));
            auto const width = Round(thickness);
            CHECK_APPROX_EQ(square.coverage,
                            (r.w * r.h) - ((r.w - (width * 2)) * (r.h - (width * 2))),
                            0.01f);

            // The transparent side of the fringe is half a pixel outside, and slightly more where the
            // straight edge meets the first chord of a corner.
            auto const rounded =
                MeasureGeometry(tester, [&](DrawList& d) { d.AddRect(r, k_test_col, 7, 0b1111, thickness); });
            CHECK_APPROX_EQ(rounded.min.x, r.x - 0.5f, 0.02f);
            CHECK_APPROX_EQ(rounded.max.y, r.Bottom() + 0.5f, 0.02f);
        }
    }

    SUBCASE("pill") {
        auto const pill = MeasureGeometry(tester, [&](DrawList& d) { d.AddRectFilled(r, k_test_col, 100); });
        CHECK_APPROX_EQ(pill.coverage, ((r.w - r.h) * r.h) + (k_pi<> * 7 * 7), MaxCircleAreaError(7));
    }

    SUBCASE("gridlines are whole pixels") {
        for (auto const y : Array {10.0f, 10.3f, 10.5f, 10.9f}) {
            auto const line =
                MeasureGeometry(tester, [&](DrawList& d) { d.AddHorizontalLine(0, 10, y, k_test_col, 1); });
            CHECK_EQ(line.min.y, 10.0f);
            CHECK_EQ(line.max.y, 11.0f);
        }
    }

    return k_success;
}

// The colour the GPU would interpolate at point, from the first triangle that contains it.
static Optional<ColChannels> InterpolatedColourAt(DrawList const& draw_list, f32x2 point) {
    for (u32 idx = 0; idx < draw_list.idx_buffer.size; idx += 3) {
        auto const& v0 = draw_list.vtx_buffer[draw_list.idx_buffer[idx]];
        auto const& v1 = draw_list.vtx_buffer[draw_list.idx_buffer[idx + 1]];
        auto const& v2 = draw_list.vtx_buffer[draw_list.idx_buffer[idx + 2]];
        auto const twice_area = Cross(v1.pos - v0.pos, v2.pos - v0.pos);
        if (Abs(twice_area) < 0.0001f) continue;
        auto const w0 = Cross(v1.pos - point, v2.pos - point) / twice_area;
        auto const w1 = Cross(v2.pos - point, v0.pos - point) / twice_area;
        auto const w2 = 1 - w0 - w1;
        if (w0 < -0.0001f || w1 < -0.0001f || w2 < -0.0001f) continue;
        auto const c0 = FromU32(v0.col);
        auto const c1 = FromU32(v1.col);
        auto const c2 = FromU32(v2.col);
        auto const mix = [&](u8 a, u8 b, u8 c) {
            return (u8)(((f32)a * w0) + ((f32)b * w1) + ((f32)c * w2) + 0.5f);
        };
        return ColChannels {
            .a = mix(c0.a, c1.a, c2.a),
            .b = mix(c0.b, c1.b, c2.b),
            .g = mix(c0.g, c1.g, c2.g),
            .r = mix(c0.r, c1.r, c2.r),
        };
    }
    return k_nullopt;
}

static void CheckBrushColours(tests::Tester& tester,
                              Rect area,
                              Brush const& brush,
                              u8 tolerance,
                              FunctionRef<void(DrawList&)> draw) {
    NullRenderer renderer;
    Fonts fonts;
    DrawList draw_list {renderer, fonts, tester.scratch_arena};
    draw_list.BeginDraw();
    draw(draw_list);
    draw_list.EndDraw();

    for (auto const y_index : Range(1, 20)) {
        for (auto const x_index : Range(1, 20)) {
            auto const point = area.Min() + (area.size * f32x2 {(f32)x_index, (f32)y_index} / 20.0f);
            CAPTURE(point.x);
            CAPTURE(point.y);
            auto const drawn = InterpolatedColourAt(draw_list, point);
            REQUIRE(drawn.HasValue());
            auto const expected = FromU32(brush.ColourAt(point));
            CHECK_LTE(Abs((int)drawn->r - (int)expected.r), (int)tolerance);
            CHECK_LTE(Abs((int)drawn->g - (int)expected.g), (int)tolerance);
            CHECK_LTE(Abs((int)drawn->b - (int)expected.b), (int)tolerance);
            CHECK_LTE(Abs((int)drawn->a - (int)expected.a), (int)tolerance);
        }
    }
}

TEST_CASE(TestDrawListBrushes) {
    auto const red = Rgb(255, 0, 0);
    auto const green = Rgb(0, 255, 0);
    auto const blue = Rgb(0, 0, 255);

    SUBCASE("gradient sampling") {
        auto const gradient = Gradient::Even(Array {red, green, blue});
        CHECK_EQ(gradient.Sample(-1), red);
        CHECK_EQ(gradient.Sample(0), red);
        CHECK_EQ(gradient.Sample(0.5f), green);
        CHECK_EQ(gradient.Sample(2), blue);
        CHECK_EQ(FromU32(gradient.Sample(0.25f)).r, 127);
        CHECK_EQ(FromU32(gradient.Sample(0.25f)).g, 127);
    }

    Rect const r {.xywh = {10, 20, 200, 120}};
    Rect const inner {.xywh = {60, 50, 100, 60}};

    SUBCASE("linear gradients are exact") {
        auto const brush = Brush::Linear(f32x2 {40, 30},
                                         f32x2 {150, 100},
                                         Gradient {Array {
                                             GradientStop {0, red},
                                             GradientStop {0.3f, green},
                                             GradientStop {0.4f, blue & k_alpha_mask_inv},
                                             GradientStop {1, red},
                                         }});
        CheckBrushColours(tester, inner, brush, 1, [&](DrawList& d) { d.AddRectFilled(r, brush, 30); });
    }

    SUBCASE("radial gradients are close") {
        auto const brush = Brush::Radial(r.Centre(), 80, Gradient::Even(Array {red, green, blue}));
        CheckBrushColours(tester, inner, brush, 2, [&](DrawList& d) {
            d.AddCircleFilled(r.Centre(), 70, brush);
        });
    }

    SUBCASE("brushes work after an odd number of vertices") {
        auto const brush = Brush::Radial(r.Centre(), 80, Gradient {red, green});
        CheckBrushColours(tester, inner, brush, 2, [&](DrawList& d) {
            // Cut polygons can have any number of vertices.
            AddPolygonFan(d, Array {f32x2 {0, 0}, f32x2 {5, 0}, f32x2 {0, 5}}, red);
            ASSERT(d.vtx_current_idx % 2 == 1);
            d.AddRectFilled(r, brush, 30);
        });
    }

    SUBCASE("brushes don't change coverage") {
        auto const brush = Brush::Radial(r.Centre(), 50, Gradient {red, green});
        auto const plain = MeasureGeometry(tester, [&](DrawList& d) { d.AddRectFilled(r, k_test_col, 9); });
        auto const brushed = MeasureGeometry(tester, [&](DrawList& d) { d.AddRectFilled(r, brush, 9); });
        CHECK_APPROX_EQ(brushed.coverage, plain.coverage, 0.5f);

        auto const points = Array {f32x2 {10, 10}, f32x2 {200, 10}, f32x2 {200, 100}};
        auto const plain_line =
            MeasureGeometry(tester, [&](DrawList& d) { d.AddPolyline(points, k_test_col, false, 3); });
        auto const brushed_line =
            MeasureGeometry(tester, [&](DrawList& d) { d.AddPolyline(points, brush, false, 3); });
        CHECK_APPROX_EQ(brushed_line.coverage, plain_line.coverage, 0.5f);
    }

    return k_success;
}

TEST_CASE(TestDrawListGlows) {
    SUBCASE("blur curves") {
        CHECK_APPROX_EQ(BlurredEdgeCurve(0), 1.0f, 0.0001f);
        CHECK_APPROX_EQ(BlurredEdgeCurve(0.5f), 0.5f, 0.0001f);
        CHECK_APPROX_EQ(BlurredEdgeCurve(1), 0.0f, 0.0001f);
        for (auto const core_fraction : Array {0.0f, 0.3f, k_max_blurred_line_core_fraction}) {
            CAPTURE(core_fraction);
            CHECK_APPROX_EQ(BlurredLineCurve(0, core_fraction), 1.0f, 0.0001f);
            CHECK_APPROX_EQ(BlurredLineCurve(1, core_fraction), 0.0f, 0.0001f);
            auto previous = 1.0f;
            for (auto const step : Range(1, 65)) {
                auto const value = BlurredLineCurve((f32)step / 64, core_fraction);
                CHECK(value <= previous);
                previous = value;
            }
        }
        // A blurred line with no thickness is a Gaussian: at 1 standard deviation it's about 0.6.
        CHECK_APPROX_EQ(BlurredLineCurve(1.0f / 3, 0), 0.6f, 0.01f);
    }

    SUBCASE("rect glow reaches the glow radius") {
        Rect const r {.xywh = {50, 50, 40, 20}};
        for (auto const rounding : Array {0.0f, 6.0f}) {
            auto const glow =
                MeasureGeometry(tester, [&](DrawList& d) { d.AddGlowRect(r, k_test_col, 10, rounding); });
            CHECK_APPROX_EQ(glow.min.x, r.x - 10, 0.01f);
            CHECK_APPROX_EQ(glow.max.y, r.Bottom() + 10, 0.01f);
        }
    }

    SUBCASE("brushed glows don't fold over themselves") {
        // A fold shows up as triangles wound the opposite way to the rest of the ribbon.
        for (auto const end_angle : Array {4.0f, 4.37f, 5.1f, 6.9f}) {
            CAPTURE(end_angle);
            NullRenderer renderer;
            Fonts fonts;
            DrawList d {renderer, fonts, tester.scratch_arena};
            d.BeginDraw();
            f32x2 const centre {100, 100};
            d.PathArcTo(centre, 25, 2.35f, end_angle);
            auto const tip = centre + (f32x2 {Cos(end_angle), Sin(end_angle)} * 25);
            d.AddPolylineGlow(d.path,
                              Brush::Radial(tip, 40, {k_test_col, k_test_col & k_alpha_mask_inv}),
                              false,
                              3,
                              12);
            d.EndDraw();

            u32 num_clockwise = 0;
            u32 num_anticlockwise = 0;
            for (u32 idx = 0; idx < d.idx_buffer.size; idx += 3) {
                auto const p0 = d.vtx_buffer[d.idx_buffer[idx]].pos;
                auto const p1 = d.vtx_buffer[d.idx_buffer[idx + 1]].pos;
                auto const p2 = d.vtx_buffer[d.idx_buffer[idx + 2]].pos;
                auto const twice_area = Cross(p1 - p0, p2 - p0);
                if (twice_area > 0.001f) ++num_clockwise;
                if (twice_area < -0.001f) ++num_anticlockwise;
            }
            CHECK(num_clockwise == 0 || num_anticlockwise == 0);
        }
    }

    SUBCASE("glows wider than their curve don't fold past its centre") {
        // A fold shows up as triangles wound the opposite way to the rest of the ribbon.
        for (auto const glow_radius : Array {10.0f, 16.0f, 22.0f, 40.0f}) {
            CAPTURE(glow_radius);
            NullRenderer renderer;
            Fonts fonts;
            DrawList d {renderer, fonts, tester.scratch_arena};
            d.BeginDraw();
            d.PathArcTo(f32x2 {100, 100}, 20.9f, 2.35f, 4.9f);
            d.AddPolylineGlow(d.path, k_test_col, false, 5, glow_radius);
            d.EndDraw();

            u32 num_clockwise = 0;
            u32 num_anticlockwise = 0;
            for (u32 idx = 0; idx < d.idx_buffer.size; idx += 3) {
                auto const p0 = d.vtx_buffer[d.idx_buffer[idx]].pos;
                auto const p1 = d.vtx_buffer[d.idx_buffer[idx + 1]].pos;
                auto const p2 = d.vtx_buffer[d.idx_buffer[idx + 2]].pos;
                auto const twice_area = Cross(p1 - p0, p2 - p0);
                if (twice_area > 0.001f) ++num_clockwise;
                if (twice_area < -0.001f) ++num_anticlockwise;
            }
            CHECK(num_clockwise == 0 || num_anticlockwise == 0);
        }
    }

    SUBCASE("line glow reaches the glow radius, with round ends") {
        auto const glow = MeasureGeometry(tester, [&](DrawList& d) {
            d.AddPolylineGlow(Array {f32x2 {10, 10}, f32x2 {110, 10}}, k_test_col, false, 2, 8);
        });
        CHECK_APPROX_EQ(glow.min.y, 1.0f, 0.01f);
        CHECK_APPROX_EQ(glow.max.y, 19.0f, 0.01f);
        CHECK_APPROX_EQ(glow.min.x, 1.0f, 0.01f);
        CHECK_APPROX_EQ(glow.max.x, 119.0f, 0.01f);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterDrawListTests) {
    REGISTER_TEST(TestDrawListStrokes);
    REGISTER_TEST(TestDrawListFills);
    REGISTER_TEST(TestDrawListRects);
    REGISTER_TEST(TestDrawListBrushes);
    REGISTER_TEST(TestDrawListGlows);
}

// Benchmarks
// ============================================================

#include "base/testing/benchmark_framework.hpp"

#include "build_resources/embedded_files.h"

static void DrawFramesForBenchmark(u32 num_frames, FunctionRef<void(DrawList&)> draw_frame) {
    NullRenderer renderer;
    Fonts fonts;
    DrawListAllocator allocator;
    DEFER { allocator.Clear(); };
    auto& draw_list = *allocator.Allocate(renderer, fonts);
    for (auto const _ : Range(num_frames)) {
        draw_list.BeginDraw();
        draw_frame(draw_list);
        draw_list.EndDraw();
        benchmarks::DoNotOptimise(*draw_list.vtx_buffer.data);
    }
}

BENCHMARK_FN void BenchmarkDrawListSolidShapes() {
    Array<f32x2, 200> curve;
    for (auto const index : Range(curve.size))
        curve[index] = {(f32)index * 2, 100 + (Sin((f32)index * 0.1f) * 50)};

    DrawFramesForBenchmark(5000, [&](DrawList& d) {
        for (auto const index : Range(100u)) {
            auto const pos = f32x2 {(f32)(index % 10), (f32)(u32)(index / 10)} * 40;
            d.AddRectFilled(pos, pos + 30, k_test_col, 5);
            d.AddRect(pos, pos + 30, k_test_col, 5);
            d.AddLine(pos, pos + f32x2 {30, 17}, k_test_col, 1.5f);
        }
        d.AddAreaFilled(curve, 100, k_test_col);
        d.AddPolyline(curve, k_test_col, false, 2);
    });
}

BENCHMARK_FN void BenchmarkDrawListBrushes() {
    auto const faded_col = k_test_col & k_alpha_mask_inv;
    auto const gradient = Gradient::Even(Array {k_test_col, faded_col, k_test_col});
    DrawFramesForBenchmark(4000, [&](DrawList& d) {
        for (auto const index : Range(20u)) {
            auto const pos = f32x2 {(f32)(index % 5), (f32)(u32)(index / 5)} * 40;
            Rect const r {.pos = pos, .size = 30};
            d.AddRectFilled(r, Brush::Linear(pos, pos + 30, gradient), 5);
            d.AddCircleFilled(r.Centre(), 15, Brush::Radial(r.Centre(), 15, {k_test_col, faded_col}));
            d.AddRect(r, Brush::Radial(pos, 30, {k_test_col, faded_col}), 5);
        }
    });
}

BENCHMARK_FN void BenchmarkDrawListText() {
    FontAtlas atlas;
    auto const ttf = EmbeddedRoboto();
    auto const font =
        atlas.AddFontFromMemoryTTF((void*)ttf.data, ttf.size, 16, {.font_data_reference_only = true});
    auto const built = atlas.Build();
    ASSERT(built);
    DrawFramesForBenchmark(20000, [&](DrawList& d) {
        for (auto const line_index : Range(50u))
            font->RenderText(&d,
                             font->font_size,
                             {0, (f32)line_index * 16},
                             k_test_col,
                             {0, 0, 10000, 10000},
                             "Load instruments from different libraries, and layer them with 100% control"_s);
    });
}

BENCHMARK_REGISTRATION(RegisterDrawListBenchmarks) {
    REGISTER_BENCHMARK(BenchmarkDrawListText);
    REGISTER_BENCHMARK(BenchmarkDrawListSolidShapes);
    REGISTER_BENCHMARK(BenchmarkDrawListBrushes);
}
