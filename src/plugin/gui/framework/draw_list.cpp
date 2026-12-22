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
    ClearAndFree(distinct_points);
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
static Span<f32x2 const>
DistinctPoints(MallocArrayList<f32x2>& buffer, Span<f32x2 const> points, bool closed) {
    constexpr f32 k_min_distance_squared = 0.01f * 0.01f;
    auto const coincident = [](f32x2 a, f32x2 b) { return Dot(b - a, b - a) < k_min_distance_squared; };

    ::Clear(buffer);
    Reserve(buffer, points.size);
    for (auto const point : points)
        if (!buffer.size || !coincident(Last(buffer), point)) Append(buffer, point);
    if (closed)
        while (buffer.size > 1 && coincident(Last(buffer), buffer[0]))
            Pop(buffer);
    return buffer;
}

// Scaled so that offsetting a corner by it moves both adjacent edges by 1.
static f32x2 MiterOffset(f32x2 normal_a, f32x2 normal_b, f32 limit) {
    auto const average = (normal_a + normal_b) * 0.5f;
    return average / Max(Dot(average, average), 1.0f / (limit * limit));
}

// A stroke is a ribbon: a sequence of cross-sections, with consecutive sections joined by quads. Each section
// has 4 vertices: transparent edge, solid edge, solid edge, transparent edge. Nothing overlaps, so
// translucent strokes have an even colour.
struct StrokeWriter {
    static constexpr u32 k_vtx_per_section = 4;
    static constexpr u32 k_idx_per_quad_row = 18;

    void Connect(u32 section_a, u32 section_b) {
        for (auto const strip : Range(k_vtx_per_section - 1)) {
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

    // left and right are the directions to the ribbon's edges, in multiples of the half-width.
    void AddSection(f32x2 point, f32x2 left, f32x2 right, u32 section_col) {
        auto const solid = half_width - k_half_fringe;
        auto const outer = half_width + k_half_fringe;
        auto const transparent = section_col & k_alpha_mask_inv;
        vtx[0] = {.pos = point + (left * outer), .uv = uv, .col = transparent};
        vtx[1] = {.pos = point + (left * solid), .uv = uv, .col = section_col};
        vtx[2] = {.pos = point + (right * solid), .uv = uv, .col = section_col};
        vtx[3] = {.pos = point + (right * outer), .uv = uv, .col = transparent};
        vtx += k_vtx_per_section;
        if (num_sections) Connect(next_idx - k_vtx_per_section, next_idx);
        next_idx += k_vtx_per_section;
        ++num_sections;
    }

    // towards_line points from the end into the line.
    void AddCap(f32x2 point, f32x2 towards_line, f32 segment_length, f32x2 left, bool is_start) {
        auto const inside = point + (towards_line * Min(k_half_fringe, segment_length * 0.5f));
        auto const outside = point - (towards_line * k_half_fringe);
        auto const transparent = col & k_alpha_mask_inv;
        if (is_start) AddSection(outside, left, -left, transparent);
        AddSection(inside, left, -left, col);
        if (!is_start) AddSection(outside, left, -left, transparent);
    }

    void AddJoin(f32x2 point, f32x2 direction_in, f32x2 direction_out, f32 shortest_segment) {
        auto const normal_in = LeftNormal(direction_in);
        auto const normal_out = LeftNormal(direction_out);
        if (!NeedsRoundJoin(direction_in, direction_out)) {
            auto const offset = MiterOffset(normal_in, normal_out, k_miter_limit);
            AddSection(point, offset, -offset, col);
            return;
        }

        auto const cos_turn = Clamp(Dot(direction_in, direction_out), -1.0f, 1.0f);
        auto const outside_sign = Cross(direction_in, direction_out) >= 0 ? 1.0f : -1.0f;

        // The edges on the inside of the turn meet at a single point. It can't be further back than the
        // segments themselves.
        auto const inside_direction = direction_out - direction_in;
        auto const length_ratio = shortest_segment / (half_width + k_half_fringe);
        auto const max_inside_length = Sqrt(1.0f + (length_ratio * length_ratio));
        auto const cos_half_turn = Sqrt((1.0f + cos_turn) * 0.5f);
        auto const inside = inside_direction / Length(inside_direction) *
                            Min(1.0f / Max(cos_half_turn, 0.0001f), max_inside_length);

        auto const turn = Acos(cos_turn);
        auto const num_segments =
            Min(NumArcSegments(half_width + k_half_fringe, turn), k_max_round_join_segments);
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
    f32x2 uv;
    u32 col;
    f32 half_width;
    u32 num_sections = 0;
};

void DrawList::AddPolyline(Span<f32x2 const> all_points, u32 col, bool closed, f32 thickness) {
    // Strokes can't be drawn narrower than a pixel, so fade them out instead.
    col = ScaleAlpha(col, Clamp01(thickness));
    if ((col & k_alpha_mask) == 0) return;

    auto const points = DistinctPoints(distinct_points, all_points, closed);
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

    // Each cap needs an extra section.
    auto max_sections = num_points + (closed ? 0 : 2);
    {
        auto previous = segment(closed ? num_segments - 1 : 0);
        for (auto const index : Range(closed ? 0u : 1u, num_segments)) {
            auto const next = segment(index);
            if (StrokeWriter::NeedsRoundJoin(previous.direction, next.direction))
                max_sections += k_max_round_join_segments;
            previous = next;
        }
    }

    auto const max_idx = max_sections * StrokeWriter::k_idx_per_quad_row;
    auto const max_vtx = max_sections * StrokeWriter::k_vtx_per_section;
    PrimReserve(max_idx, max_vtx);
    auto const first_idx = vtx_current_idx;
    StrokeWriter writer {
        .vtx = vtx_write_ptr,
        .idx = idx_write_ptr,
        .next_idx = first_idx,
        .uv = fonts.atlas.tex_uv_white_pixel,
        .col = col,
        .half_width = Max(thickness, 1.0f) * 0.5f,
    };

    auto previous = segment(closed ? num_segments - 1 : 0);
    if (!closed)
        writer.AddCap(points[0], previous.direction, previous.length, LeftNormal(previous.direction), true);
    for (auto const index : Range(closed ? 0u : 1u, num_segments)) {
        auto const next = segment(index);
        writer.AddJoin(points[index], previous.direction, next.direction, Min(previous.length, next.length));
        previous = next;
    }
    if (closed)
        writer.Connect(writer.next_idx - StrokeWriter::k_vtx_per_section, first_idx);
    else
        writer.AddCap(points[num_points - 1],
                      -previous.direction,
                      previous.length,
                      LeftNormal(previous.direction),
                      false);

    PrimUnreserve((u32)((idx_write_ptr + max_idx) - writer.idx),
                  (u32)((vtx_write_ptr + max_vtx) - writer.vtx));
    vtx_write_ptr = writer.vtx;
    idx_write_ptr = writer.idx;
    vtx_current_idx = writer.next_idx;
}

void DrawList::AddConvexPolyFilled(Span<f32x2 const> all_points, u32 col) {
    auto const points = DistinctPoints(distinct_points, all_points, true);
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

    PrimReserve(((num_points - 2) * 3) + (num_points * 6), num_points * 2);
    auto const uv = fonts.atlas.tex_uv_white_pixel;
    auto const solid_idx = [&](u32 index) { return (DrawIdx)(vtx_current_idx + (index * 2)); };
    auto const outer_idx = [&](u32 index) { return (DrawIdx)(vtx_current_idx + (index * 2) + 1); };

    auto const edge_normal = [&](u32 index) {
        auto const delta = points[(index + 1) % num_points] - points[index];
        return LeftNormal(delta) * (outward_sign / Length(delta));
    };

    auto previous_normal = edge_normal(num_points - 1);
    for (auto const index : Range(num_points)) {
        auto const normal = edge_normal(index);
        auto const offset = MiterOffset(previous_normal, normal, 2.0f);
        previous_normal = normal;
        *vtx_write_ptr++ = {.pos = points[index] - (offset * inset), .uv = uv, .col = col};
        *vtx_write_ptr++ = {
            .pos = points[index] + (offset * k_half_fringe),
            .uv = uv,
            .col = col & k_alpha_mask_inv,
        };

        auto const next = (index + 1) % num_points;
        idx_write_ptr[0] = solid_idx(index);
        idx_write_ptr[1] = outer_idx(index);
        idx_write_ptr[2] = outer_idx(next);
        idx_write_ptr[3] = solid_idx(index);
        idx_write_ptr[4] = outer_idx(next);
        idx_write_ptr[5] = solid_idx(next);
        idx_write_ptr += 6;
    }

    for (auto const index : Range(2u, num_points)) {
        idx_write_ptr[0] = solid_idx(0);
        idx_write_ptr[1] = solid_idx(index - 1);
        idx_write_ptr[2] = solid_idx(index);
        idx_write_ptr += 3;
    }
    vtx_current_idx += num_points * 2;
}

void DrawList::AddAreaFilled(Span<f32x2 const> points, f32 baseline_y, u32 col) {
    if ((col & k_alpha_mask) == 0) return;
    if (points.size < 2) return;

    // Where the line crosses the baseline we need a point, otherwise the quad would be self-intersecting.
    auto& top_edge = distinct_points;
    ::Clear(top_edge);
    Reserve(top_edge, points.size * 2);
    for (auto const point : points) {
        if (top_edge.size) {
            auto const previous = Last(top_edge);
            auto const previous_height = previous.y - baseline_y;
            auto const height = point.y - baseline_y;
            if (previous_height * height < 0) {
                auto const t = previous_height / (previous_height - height);
                Append(top_edge, f32x2 {previous.x + ((point.x - previous.x) * t), baseline_y});
            }
        }
        Append(top_edge, point);
    }

    auto const num_points = (u32)top_edge.size;
    auto const uv = fonts.atlas.tex_uv_white_pixel;
    PrimReserve((num_points - 1) * 6, num_points * 2);
    for (auto const index : Range(num_points)) {
        *vtx_write_ptr++ = {.pos = top_edge[index], .uv = uv, .col = col};
        *vtx_write_ptr++ = {.pos = {top_edge[index].x, baseline_y}, .uv = uv, .col = col};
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
    auto const num_segments = NumArcSegments(radius, end_radians - start_radians);
    Reserve(path, path.size + num_segments + 1);
    for (auto const segment_index : Range(num_segments + 1)) {
        auto const angle =
            start_radians + ((end_radians - start_radians) * ((f32)segment_index / (f32)num_segments));
        PathLineTo(centre + (f32x2 {Cos(angle), Sin(angle)} * radius));
    }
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

void DrawList::AddLine(f32x2 a, f32x2 b, u32 col, f32 thickness) {
    AddPolyline(Array {a, b}, col, false, thickness);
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

// Each ring is the rect's outline pushed outwards by a distance, with every corner an arc around a fixed
// centre. The centres are inset by at least half the blur so inner rings can shrink to a point but never
// fold over themselves; a folded ring overdraws and shows up as dark spikes at the corners.
void DrawList::AddDropShadow(f32x2 a,
                             f32x2 b,
                             u32 col,
                             f32 blur_size,
                             f32 rounding,
                             Corners corners_to_round) {
    if ((col & k_alpha_mask) == 0) return;
    ASSERT(blur_size >= 0);

    constexpr u32 k_num_rings = 8;
    constexpr u32 k_segments_per_corner = 8;
    constexpr u32 k_points_per_ring = 4 * (k_segments_per_corner + 1);

    auto const offset = f32x2 {blur_size} / f32x2 {7.0f, 5.0f};
    a += offset;
    b += offset;

    auto const half_blur = blur_size * 0.5f;
    auto const max_inset = Max(Min(b.x - a.x, b.y - a.y) * 0.5f, 0.0f);

    struct Corner {
        f32x2 centre;
        f32 radius_at_edge;
        f32 start_angle;
    };
    auto const corner = [&](f32x2 point, f32x2 inwards, Corners flag, f32 start_angle) {
        auto const corner_rounding = (corners_to_round & flag) ? rounding : 0.0f;
        auto const inset = Min(Max(corner_rounding, half_blur), max_inset);
        return Corner {
            .centre = point + (inwards * inset),
            .radius_at_edge = inset,
            .start_angle = start_angle,
        };
    };
    Corner const corners[] = {
        corner(a, f32x2 {1, 1}, 8, k_pi<>),
        corner(f32x2 {b.x, a.y}, f32x2 {-1, 1}, 4, k_pi<> * 1.5f),
        corner(b, f32x2 {-1, -1}, 2, 0),
        corner(f32x2 {a.x, b.y}, f32x2 {1, -1}, 1, k_pi<> * 0.5f),
    };

    auto const uv = fonts.atlas.tex_uv_white_pixel;

    constexpr u32 k_idx_count = ((k_points_per_ring - 2) * 3) + ((k_num_rings - 1) * k_points_per_ring * 6);
    constexpr u32 k_vtx_count = k_num_rings * k_points_per_ring;

    PushClipRectFullScreen();
    PrimReserve(k_idx_count, k_vtx_count);
    auto const first_vtx_idx = vtx_current_idx;

    for (auto const ring_index : Range(k_num_rings)) {
        auto const t = (f32)ring_index / (f32)(k_num_rings - 1);
        auto const distance_from_edge = ((t * 2.0f) - 1.0f) * half_blur;
        auto const fade = 1.0f - (t * t * (3.0f - (2.0f * t)));
        auto const ring_col = ScaleAlpha(col, fade);

        for (auto const& c : corners) {
            auto const radius = Max(c.radius_at_edge + distance_from_edge, 0.0f);
            for (auto const segment_index : Range(k_segments_per_corner + 1)) {
                auto const angle =
                    c.start_angle + ((f32)segment_index / (f32)k_segments_per_corner * k_pi<> * 0.5f);
                vtx_write_ptr->pos = c.centre + (f32x2 {Cos(angle), Sin(angle)} * radius);
                vtx_write_ptr->uv = uv;
                vtx_write_ptr->col = ring_col;
                ++vtx_write_ptr;
            }
        }
    }

    for (u32 point_index = 2; point_index < k_points_per_ring; ++point_index) {
        idx_write_ptr[0] = (DrawIdx)first_vtx_idx;
        idx_write_ptr[1] = (DrawIdx)(first_vtx_idx + point_index - 1);
        idx_write_ptr[2] = (DrawIdx)(first_vtx_idx + point_index);
        idx_write_ptr += 3;
    }

    for (auto const ring_index : Range(k_num_rings - 1)) {
        auto const inner_ring = first_vtx_idx + (ring_index * k_points_per_ring);
        auto const outer_ring = inner_ring + k_points_per_ring;
        for (auto const point_index : Range(k_points_per_ring)) {
            auto const next_point_index = (point_index + 1) % k_points_per_ring;
            idx_write_ptr[0] = (DrawIdx)(inner_ring + point_index);
            idx_write_ptr[1] = (DrawIdx)(outer_ring + point_index);
            idx_write_ptr[2] = (DrawIdx)(outer_ring + next_point_index);
            idx_write_ptr[3] = (DrawIdx)(inner_ring + point_index);
            idx_write_ptr[4] = (DrawIdx)(outer_ring + next_point_index);
            idx_write_ptr[5] = (DrawIdx)(inner_ring + next_point_index);
            idx_write_ptr += 6;
        }
    }

    vtx_current_idx += k_vtx_count;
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

                    f32 const char_width =
                        (c < args.font->index_x_advance.size ? args.font->index_x_advance[c]
                                                             : args.font->fallback_x_advance) *
                        args.font_scaling;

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

                    f32 const char_width =
                        (c < args.font->index_x_advance.size ? args.font->index_x_advance[c]
                                                             : args.font->fallback_x_advance) *
                        args.font_scaling;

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
    ErrorCodeOr<void> Render(Span<DrawList*>, UiSize, void*) override { return k_success; }
};

struct DrawnGeometry {
    f32 coverage; // Opacity integrated over the area, in pixels.
    f32x2 min;
    f32x2 max;
};

static DrawnGeometry MeasureGeometry(tests::Tester& tester, FunctionRef<void(DrawList&)> draw) {
    NullRenderer renderer;
    Fonts fonts;
    DrawList draw_list {renderer, fonts};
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

    return k_success;
}

TEST_CASE(TestDrawListFills) {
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

            // The transparent side of the fringe is half a pixel outside.
            auto const rounded =
                MeasureGeometry(tester, [&](DrawList& d) { d.AddRect(r, k_test_col, 7, 0b1111, thickness); });
            CHECK_APPROX_EQ(rounded.min.x, r.x - 0.5f, 0.01f);
            CHECK_APPROX_EQ(rounded.max.y, r.Bottom() + 0.5f, 0.01f);
        }
    }

    SUBCASE("pill") {
        auto const pill = MeasureGeometry(tester, [&](DrawList& d) { d.AddRectFilled(r, k_test_col, 100); });
        CHECK_APPROX_EQ(pill.coverage, ((r.w - r.h) * r.h) + (k_pi<> * 7 * 7), 2.0f);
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

TEST_REGISTRATION(RegisterDrawListTests) {
    REGISTER_TEST(TestDrawListStrokes);
    REGISTER_TEST(TestDrawListFills);
    REGISTER_TEST(TestDrawListRects);
}
