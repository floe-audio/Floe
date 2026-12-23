// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_stereo_widen_display.hpp"

#include "shared/descriptors/param_descriptors.hpp"
#include "shared/state/macros.hpp"

#include "dsp/stereo_widen.hpp"
#include "engine/engine.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "processor/processor.hpp"

constexpr u32 k_arc_segments = 32;

// The angle either side of centre that the image opens to: the balance of side against mid that the effect
// produces from a signal panned hard to one side. Mono is 0, an unchanged image is a quarter of a half-turn.
static f32 FanHalfAngleRadians(param_values::StereoWidenMode mode, f32 width_param) {
    auto const hard_left = ({
        f32x2 out {};
        switch (mode) {
            case param_values::StereoWidenMode::Balanced:
            case param_values::StereoWidenMode::BassMono:
                out = DoStereoWidenConstantPower(width_param + 1.0f, f32x2 {1, 0});
                break;
            case param_values::StereoWidenMode::Legacy:
                out = DoStereoWiden(width_param < 0 ? 1 + width_param : MapFrom01(width_param, 1, 4),
                                    f32x2 {1, 0});
                break;
            case param_values::StereoWidenMode::Count: PanicIfReached();
        }
        out;
    });
    auto const mid = hard_left.x + hard_left.y;
    auto const side = hard_left.x - hard_left.y;
    if (mid <= 0.0001f) return k_pi<> * 0.5f;
    return Atan(Max(side, 0.0f) / mid);
}

void DoStereoWidenDisplay(GuiState& g, Rect viewport_r, bool greyed_out) {
    auto& imgui = g.imgui;
    auto& params = g.engine.processor.main_params;
    auto const& macro_dests = g.engine.processor.main_macro_destinations;

    auto const audible_projected_value = [&](ParamIndex index) {
        auto const param = params.DescribedValue(index);
        return param.info.ProjectValue(
            AdjustedLinearValue(params.values, macro_dests, param.LinearValue(), index));
    };

    auto const mode = params.IntValue<param_values::StereoWidenMode>(ParamIndex::StereoWidenMode);
    auto const half_angle =
        FanHalfAngleRadians(mode, Clamp(audible_projected_value(ParamIndex::StereoWidenWidth), -1.0f, 1.0f));
    auto const unity_half_angle = k_pi<> * 0.25f;

    auto const window_r = imgui.ViewportRectToWindowRect(viewport_r);
    {
        auto const id = imgui.MakeId("stereo_widen_display");
        imgui.RegisterRectForMouseTracking(window_r, false);
        imgui.SetHot(window_r, id);
        Tooltip(
            g,
            id,
            window_r,
            {
                .tooltip =
                    "The spread of the stereo image between left and right. The dashed lines mark the unchanged width. In Bass Mono mode the stem is the low end held in the centre, with the fan opening out above it."_s,
            });
    }

    imgui.draw_list->AddRectFilled(window_r, ToU32(k_graph_back_col), WwToPixels(k_corner_rounding));

    auto const label_w = WwToPixels(16.0f);
    auto const base_y = Floor(window_r.Bottom() - WwToPixels(9.0f)) + 0.5f;
    auto const origin = f32x2 {window_r.x + (window_r.w * 0.5f), base_y};
    auto const radii = ({
        auto const radius_y = Max(base_y - window_r.y - WwToPixels(5.0f), 1.0f);
        f32x2 {Clamp(radius_y * 1.4f, 1.0f, Max((window_r.w * 0.5f) - label_w, 1.0f)), radius_y};
    });
    auto const fan_point = [&](f32 radians_from_centre) {
        return origin + (f32x2 {Sin(radians_from_centre), -Cos(radians_from_centre)} * radii);
    };
    auto const fan_points = [&](f32 fan_half_angle) {
        BoundedArray<f32x2, k_arc_segments + 2> points;
        Append(points, origin);
        for (auto const segment_index : Range(k_arc_segments + 1))
            Append(points,
                   fan_point(fan_half_angle * ((((f32)segment_index / (f32)k_arc_segments) * 2.0f) - 1.0f)));
        return points;
    };

    imgui.draw_list->AddHorizontalLine(origin.x - radii.x,
                                       origin.x + radii.x,
                                       base_y,
                                       ToU32(k_graph_grid_zero_col),
                                       HairlineThickness());
    for (auto const is_right : Array {false, true}) {
        imgui.draw_list->AddTextInRect({.x = is_right ? origin.x + radii.x : origin.x - radii.x - label_w,
                                        .y = base_y - (label_w * 0.5f),
                                        .w = label_w,
                                        .h = label_w},
                                       ToU32(k_glass_text_dimmed_col),
                                       is_right ? "R"_s : "L"_s,
                                       {.justification = TextJustification::Centred});
    }

    auto const line_col = ToU32(greyed_out ? k_graph_highlight_greyed_out_col : k_graph_highlight_col);

    // Distance from the origin stands for frequency, low to high. In Bass Mono mode everything below the
    // crossover is held in the centre, so the fan only opens out beyond that distance.
    auto const mono_radius01 = ({
        f32 radius01 = 0;
        switch (mode) {
            case param_values::StereoWidenMode::BassMono: {
                auto const range =
                    k_param_descriptors[ToInt(ParamIndex::StereoWidenBassMono)].ProjectionRange();
                auto const hz = audible_projected_value(ParamIndex::StereoWidenBassMono);
                radius01 = MapFrom01(Clamp(Log2(hz / range.min) / Log2(range.max / range.min), 0.0f, 1.0f),
                                     0.2f,
                                     0.65f);
                break;
            }
            case param_values::StereoWidenMode::Balanced:
            case param_values::StereoWidenMode::Legacy:
            case param_values::StereoWidenMode::Count: break;
        }
        radius01;
    });

    if (half_angle <= 0.001f) {
        imgui.draw_list->AddLine(origin, fan_point(0), line_col, CurveLineThickness(1.5f));
    } else if (mono_radius01 == 0) {
        auto const points = fan_points(half_angle);
        imgui.draw_list->AddConvexPolyFilled(points, ToU32(k_graph_area_col));
        imgui.draw_list->AddPolyline(points, line_col, true, CurveLineThickness(1.5f));
    } else {
        auto const arc_point = [&](u32 segment_index, f32 radius01) {
            auto const radians = half_angle * ((((f32)segment_index / (f32)k_arc_segments) * 2.0f) - 1.0f);
            return origin + (f32x2 {Sin(radians), -Cos(radians)} * radii * radius01);
        };
        BoundedArray<f32x2, (k_arc_segments + 1) * 2> outline;
        for (auto const segment_index : Range(k_arc_segments + 1))
            Append(outline, arc_point((u32)segment_index, mono_radius01));
        for (auto const segment_index : Range(k_arc_segments + 1))
            Append(outline, arc_point((u32)(k_arc_segments - segment_index), 1));
        for (auto const segment_index : Range(k_arc_segments)) {
            auto const quad = Array {
                arc_point((u32)segment_index, mono_radius01),
                arc_point((u32)segment_index, 1),
                arc_point((u32)segment_index + 1, 1),
                arc_point((u32)segment_index + 1, mono_radius01),
            };
            imgui.draw_list->AddConvexPolyFilled(quad, ToU32(k_graph_area_col));
        }
        imgui.draw_list->AddPolyline(outline, line_col, true, CurveLineThickness(1.5f));
        imgui.draw_list->AddLine(origin,
                                 origin + (f32x2 {0, -1} * radii * mono_radius01),
                                 line_col,
                                 CurveLineThickness(1.5f));
    }

    for (auto const direction : Array {-1.0f, 1.0f}) {
        auto const end = fan_point(unity_half_angle * direction);
        auto const delta = end - origin;
        auto const length = Sqrt((delta.x * delta.x) + (delta.y * delta.y));
        auto const dash_length = WwToPixels(3.0f);
        for (auto distance = 0.0f; distance < length; distance += dash_length * 2) {
            auto const from = origin + (delta * (distance / length));
            auto const to = origin + (delta * (Min(distance + dash_length, length) / length));
            imgui.draw_list->AddLine(from, to, ToU32(k_graph_grid_zero_col), HairlineThickness());
        }
    }
}
