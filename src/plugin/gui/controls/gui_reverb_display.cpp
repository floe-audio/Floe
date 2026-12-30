// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_reverb_display.hpp"

#include "shared/descriptors/param_descriptors.hpp"
#include "shared/state/macros.hpp"

#include "engine/engine.hpp"
#include "gui/controls/gui_graph_handle.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "processor/processor.hpp"

// Decay spans a tenth of a second to a minute, so a linear time axis would either squash short tails into
// the left edge or cut long ones off. Time is compressed logarithmically instead: close to linear below the
// knee, where the predelay and build-up live, and progressively squeezed above it. The axis never changes,
// so every knob moves the picture in one consistent direction.
constexpr f32 k_time_axis_knee_seconds = 0.12f;
constexpr f32 k_time_axis_max_seconds = 60.0f;

// These mirror the reverb DSP (vitfx's reverb.cpp). The wet signal first appears once the shortest allpass
// has passed it on, and the network has fully filled once the longest feedback line has returned. Size
// scales the feedback lines by a power of 2; the decay of each line is set so that the tail has dropped by
// 60 dB after the Decay time whatever the Size.
constexpr f32 k_shortest_allpass_seconds = 567.0f / 44100.0f;
constexpr f32 k_longest_feedback_line_seconds = 11328.5f / 44100.0f;
constexpr f32 k_min_decay_seconds = 0.1f;
constexpr f32 k_max_decay_seconds = 100.0f;
static f32 SizeMultiplier(f32 size01) { return Pow(2.0f, (Clamp01(size01) * 4.0f) - 3.0f); }

// A true amplitude scale spends most of the Decay time too close to the centre line to see. Halving the
// decibels puts the end of the visible tail at about the Decay time.
constexpr f32 k_displayed_db_at_decay_time = -30.0f;

constexpr f32 k_tail_height_01 = 0.74f;

// Where the build-up curve multiplied by the displayed decay is at its highest.
static f32 PeakSecondsIntoTail(f32 build_up_seconds, f32 decay_seconds) {
    auto const decay_over_build_up =
        (-k_displayed_db_at_decay_time / 20.0f) * Log(10.0f) * (build_up_seconds / decay_seconds);
    auto const b = 6.0f + (3.0f * decay_over_build_up);
    auto const build_up_01 = 12.0f / (b + Sqrt((b * b) - (48.0f * decay_over_build_up)));
    return build_up_01 * build_up_seconds;
}

static f32 TimeToAxis01(f32 seconds) {
    return Log(1.0f + (seconds / k_time_axis_knee_seconds)) /
           Log(1.0f + (k_time_axis_max_seconds / k_time_axis_knee_seconds));
}

static f32 Axis01ToTime(f32 axis01) {
    return k_time_axis_knee_seconds *
           (Exp(axis01 * Log(1.0f + (k_time_axis_max_seconds / k_time_axis_knee_seconds))) - 1.0f);
}

static f32 WetStartSeconds(ReverbDisplayState::Inputs const& inputs) {
    return inputs.predelay_seconds + k_shortest_allpass_seconds;
}

static Span<ReverbDisplayState::TailPoint const> Tail(ReverbDisplayState& state,
                                                      ReverbDisplayState::Inputs const& inputs) {
    if (state.valid && state.inputs == inputs) return state.tail;

    auto const wet_start_seconds = WetStartSeconds(inputs);
    auto const build_up_seconds = k_longest_feedback_line_seconds * SizeMultiplier(inputs.size01);
    auto const decay_seconds = Clamp(inputs.decay_seconds, k_min_decay_seconds, k_max_decay_seconds);
    auto const first_axis01 = Min(TimeToAxis01(wet_start_seconds), 1.0f);

    f32 peak_height = 0;
    for (auto const point_index : Range(ReverbDisplayState::k_tail_points)) {
        auto const point_01 = (f32)point_index / (f32)(ReverbDisplayState::k_tail_points - 1);
        auto const axis01 = LinearInterpolate(point_01, first_axis01, 1.0f);
        auto const seconds_into_tail = Max(Axis01ToTime(axis01) - wet_start_seconds, 0.0f);
        auto const build_up = ({
            auto const build_up_01 = Clamp01(seconds_into_tail / build_up_seconds);
            build_up_01 * build_up_01 * (3.0f - (2.0f * build_up_01));
        });
        auto const decay = DbToAmp(k_displayed_db_at_decay_time * (seconds_into_tail / decay_seconds));
        auto const height = build_up * decay;
        peak_height = Max(peak_height, height);
        state.tail[point_index] = {.time_axis01 = axis01, .height01 = height};
    }

    // The picture is about shape and timing, not level, so the tail always peaks at full height.
    if (peak_height > 0)
        for (auto& point : state.tail)
            point.height01 /= peak_height;

    state.inputs = inputs;
    state.valid = true;
    return state.tail;
}

void DoReverbDisplay(GuiState& g, Rect viewport_r, bool greyed_out) {
    auto& imgui = g.imgui;
    auto& processor = g.engine.processor;
    auto& params = processor.main_params;
    auto const& macro_dests = processor.main_macro_destinations;

    auto const audible_projected_value = [&](ParamIndex index) {
        auto const linear =
            AdjustedLinearValue(params.values, macro_dests, params.LinearValueLegacyAware(index), index);
        return k_param_descriptors[ToInt(index)].ProjectValue(linear);
    };

    ReverbDisplayState::Inputs const inputs {
        .decay_seconds = audible_projected_value(ParamIndex::ReverbDecayTimeMs) / 1000.0f,
        .predelay_seconds = audible_projected_value(ParamIndex::ReverbDelay) / 1000.0f,
        .size01 = audible_projected_value(ParamIndex::ReverbSize),
    };
    auto const tail = Tail(g.reverb_display_state, inputs);

    auto const window_r = imgui.ViewportRectToWindowRect(viewport_r);
    {
        auto const id = imgui.MakeId("reverb_display");
        imgui.RegisterRectForMouseTracking(window_r, false);
        imgui.SetHot(window_r, id);
        Tooltip(
            g,
            id,
            window_r,
            {
                .tooltip =
                    "The shape of the reverb over time: the dry sound, the Predelay gap, then the tail building up and dying away. Time is squeezed towards the right so that long tails still fit."_s,
            });
    }

    imgui.draw_list->AddRectFilled(window_r, ToU32(k_graph_back_col), WwToPixels(k_corner_rounding));

    auto const centre_y = Floor(window_r.y + (window_r.h * 0.5f)) + 0.5f;
    auto const half_h = window_r.h * 0.5f;
    auto const time_axis_x = WwToPixels(6.0f);
    auto const time_axis_w = window_r.w - time_axis_x;
    auto const x_for_axis01 = [&](f32 axis01) { return window_r.x + time_axis_x + (axis01 * time_axis_w); };

    struct GridLine {
        f32 seconds;
        String label;
    };
    for (auto const& grid_line : ArrayT<GridLine>({{0.1f, "0.1s"_s}, {1.0f, "1s"_s}, {10.0f, "10s"_s}})) {
        auto const x = x_for_axis01(TimeToAxis01(grid_line.seconds));
        imgui.draw_list->AddVerticalLine(x,
                                         window_r.y,
                                         window_r.Bottom(),
                                         ToU32(k_graph_grid_col),
                                         HairlineThickness());
        auto const label_h = WwToPixels(12.0f);
        imgui.draw_list->AddTextInRect(
            {.xywh = {x + WwToPixels(2.5f), window_r.Bottom() - label_h, WwToPixels(30.0f), label_h}},
            ToU32(k_glass_text_dimmed_col),
            grid_line.label,
            {.justification = TextJustification::CentredLeft, .font_scaling = 0.75f});
    }

    imgui.draw_list->AddHorizontalLine(window_r.x,
                                       window_r.Right(),
                                       centre_y,
                                       ToU32(k_graph_grid_zero_col),
                                       HairlineThickness());

    auto const line_col = ToU32(greyed_out ? k_graph_highlight_greyed_out_col : k_graph_highlight_col);

    BoundedArray<f32x2, ReverbDisplayState::k_tail_points> upper_points;
    BoundedArray<f32x2, ReverbDisplayState::k_tail_points> lower_points;
    for (auto const& point : tail) {
        auto const x = x_for_axis01(point.time_axis01);
        auto const height = point.height01 * half_h * k_tail_height_01;
        Append(upper_points, f32x2 {x, centre_y - height});
        Append(lower_points, f32x2 {x, centre_y + height});
    }

    auto const area_col = ToU32(k_graph_area_col);
    imgui.draw_list->AddAreaFilled(upper_points, centre_y, area_col);
    imgui.draw_list->AddAreaFilled(lower_points, centre_y, area_col);
    imgui.draw_list->AddPolyline(upper_points, line_col, false, CurveLineThickness(1.5f));
    imgui.draw_list->AddPolyline(lower_points, line_col, false, CurveLineThickness(1.5f));

    imgui.draw_list->AddVerticalLine(x_for_axis01(0),
                                     centre_y - (half_h * 0.84f),
                                     centre_y + (half_h * 0.84f),
                                     line_col,
                                     CurveLineThickness(1.5f));

    auto const decay_param = params.DescribedValue(ParamIndex::ReverbDecayTimeMs);
    auto const size_param = params.DescribedValue(ParamIndex::ReverbSize);
    auto const predelay_param = params.DescribedValue(ParamIndex::ReverbDelay);

    auto const linear_value = [&](DescribedParamValue const& param, GraphHandleValues values) {
        switch (values) {
            case GraphHandleValues::Set: return param.LinearValue();
            case GraphHandleValues::MacroAdjusted:
                return AdjustedLinearValue(params.values, macro_dests, param.LinearValue(), param.info.index);
        }
        PanicIfReached();
    };
    auto const decay_seconds_for = [&](f32 decay_linear) {
        return Clamp(decay_param.info.ProjectValue(decay_linear) / 1000.0f,
                     k_min_decay_seconds,
                     k_max_decay_seconds);
    };
    auto const wet_start_seconds_for = [&](f32 predelay_linear) {
        return (predelay_param.info.ProjectValue(predelay_linear) / 1000.0f) + k_shortest_allpass_seconds;
    };
    auto const tail_end_axis01 = [&](f32 decay_linear, f32 predelay_linear) {
        return Min(TimeToAxis01(wet_start_seconds_for(predelay_linear) + decay_seconds_for(decay_linear)),
                   1.0f);
    };
    auto const tail_peak_axis01 = [&](f32 size01, f32 decay_linear, f32 predelay_linear) {
        return Min(TimeToAxis01(wet_start_seconds_for(predelay_linear) +
                                PeakSecondsIntoTail(k_longest_feedback_line_seconds * SizeMultiplier(size01),
                                                    decay_seconds_for(decay_linear))),
                   1.0f);
    };
    auto const size01_for = [&](f32 size_linear) {
        return Clamp01(
            MapTo01(size_linear, size_param.info.linear_range.min, size_param.info.linear_range.max));
    };

    // Size sets how long the tail takes to build up, so its handle rides the peak of the tail.
    DoGraphHandle(
        g,
        {
            .id = imgui.MakeId("reverb_size_handle"),
            .display_window_r = window_r,
            .handle_pos =
                [&](GraphHandleValues values) {
                    return f32x2 {
                        x_for_axis01(tail_peak_axis01(size01_for(linear_value(size_param, values)),
                                                      linear_value(decay_param, values),
                                                      linear_value(predelay_param, values))),
                        centre_y - (half_h * k_tail_height_01),
                    };
                },
            .visibility = GraphHandleVisibility::Always,
            .params = Array {size_param},
            .horizontal_name = size_param.info.name,
            .double_click_param = ParamIndex::ReverbSize,
            .on_param = ParamIndex::ReverbOn,
            .drag_name = "Reverb size handle"_s,
            .tooltip =
                "The peak of the reverb's tail: a bigger space takes longer to build up to it. Movement here is just another way to move the Size knob."_s,
            .greyed_out = greyed_out,
            .cursor = CursorType::HorizontalArrows,
            .on_drag =
                [&](GraphHandleDrag const& drag) {
                    auto const decay_linear = decay_param.LinearValue();
                    auto const predelay_linear = predelay_param.LinearValue();
                    auto const target_axis01 = tail_peak_axis01(size01_for(drag.linear_values_at_click[0]),
                                                                decay_linear,
                                                                predelay_linear) +
                                               (drag.movement.x / time_axis_w);

                    // The peak moves later as Size grows, but not along a straight scale.
                    f32 low_size01 = 0;
                    f32 high_size01 = 1;
                    for (auto const _ : Range(16)) {
                        auto const mid_size01 = (low_size01 + high_size01) * 0.5f;
                        if (tail_peak_axis01(mid_size01, decay_linear, predelay_linear) < target_axis01)
                            low_size01 = mid_size01;
                        else
                            high_size01 = mid_size01;
                    }
                    SetParameterValue(processor,
                                      ParamIndex::ReverbSize,
                                      MapFrom01((low_size01 + high_size01) * 0.5f,
                                                size_param.info.linear_range.min,
                                                size_param.info.linear_range.max),
                                      {});
                },
        });

    DoGraphHandle(
        g,
        {
            .id = imgui.MakeId("reverb_decay_handle"),
            .display_window_r = window_r,
            .handle_pos =
                [&](GraphHandleValues values) {
                    return f32x2 {
                        x_for_axis01(tail_end_axis01(linear_value(decay_param, values),
                                                     linear_value(predelay_param, values))),
                        centre_y,
                    };
                },
            .visibility = GraphHandleVisibility::Always,
            .params = Array {decay_param},
            .horizontal_name = decay_param.info.name,
            .double_click_param = ParamIndex::ReverbDecayTimeMs,
            .on_param = ParamIndex::ReverbOn,
            .drag_name = "Reverb decay handle"_s,
            .tooltip =
                "The end of the reverb's tail. Movement here is just another way to move the Decay knob."_s,
            .greyed_out = greyed_out,
            .cursor = CursorType::HorizontalArrows,
            .on_drag =
                [&](GraphHandleDrag const& drag) {
                    auto const predelay_linear = predelay_param.LinearValue();
                    auto const axis01 =
                        Clamp01(tail_end_axis01(drag.linear_values_at_click[0], predelay_linear) +
                                (drag.movement.x / time_axis_w));
                    auto const decay_ms =
                        (Axis01ToTime(axis01) - wet_start_seconds_for(predelay_linear)) * 1000.0f;
                    SetParameterValue(processor,
                                      ParamIndex::ReverbDecayTimeMs,
                                      *decay_param.info.LineariseValue(decay_ms, true),
                                      {});
                },
        });
}
