// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_compressor_display.hpp"

#include "shared/audio/audio_utils.hpp"
#include "shared/descriptors/param_descriptors.hpp"
#include "shared/state/macros.hpp"

#include "engine/engine.hpp"
#include "gui/controls/gui_graph_handle.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "processor/effect_compressor.hpp"
#include "processor/processor.hpp"

f32x2 LevelCurveDisplayPos(Rect window_r, f32 min_db, f32 max_db, f32 input_db, f32 output_db) {
    auto const db_range = max_db - min_db;
    return {window_r.x + (((input_db - min_db) / db_range) * window_r.w),
            window_r.Bottom() - (((output_db - min_db) / db_range) * window_r.h)};
}

void DoLevelCurveDisplay(GuiState& g, Rect viewport_r, LevelCurveDisplayOptions const& options) {
    ASSERT(options.max_db > options.min_db);
    ASSERT(options.grid_step_db > 0);

    auto& imgui = g.imgui;
    auto const window_r = imgui.ViewportRectToWindowRect(viewport_r);
    {
        auto const id = imgui.MakeId(options.id_name);
        imgui.RegisterRectForMouseTracking(window_r, false);
        imgui.SetHot(window_r, id);
        Tooltip(g, id, window_r, {.tooltip = options.tooltip});
    }

    imgui.draw_list->AddRectFilled(window_r, ToU32(k_graph_back_col), WwToPixels(k_corner_rounding));

    imgui.draw_list->PushClipRect(window_r.Min(), window_r.Max(), true);
    DEFER { imgui.draw_list->PopClipRect(); };

    auto const db_range = options.max_db - options.min_db;
    auto const x_of = [&](f32 input_db) {
        return window_r.x + (((input_db - options.min_db) / db_range) * window_r.w);
    };
    auto const y_of = [&](f32 output_db) {
        return window_r.Bottom() - (((output_db - options.min_db) / db_range) * window_r.h);
    };
    auto const output_db_of = [&](f32 input_db) {
        if (input_db <= options.knee_input_db) return input_db + options.offset_db;
        return options.knee_input_db + options.offset_db +
               (options.slope_above_knee * (input_db - options.knee_input_db));
    };
    auto const curve_pos = [&](f32 input_db) { return f32x2 {x_of(input_db), y_of(output_db_of(input_db))}; };

    {
        auto const grid_col = ToU32(k_graph_grid_col);
        auto const zero_col = ToU32(k_graph_grid_zero_col);
        auto const first_line_index = (s32)Ceil(options.min_db / options.grid_step_db);
        auto const last_line_index = (s32)Floor(options.max_db / options.grid_step_db);
        for (auto const line_index : Range(first_line_index, last_line_index + 1)) {
            auto const db = (f32)line_index * options.grid_step_db;
            if (db <= options.min_db || db >= options.max_db) continue;
            auto const col = line_index == 0 ? zero_col : grid_col;
            imgui.draw_list->AddVerticalLine(x_of(db),
                                             window_r.y,
                                             window_r.Bottom(),
                                             col,
                                             HairlineThickness());
            imgui.draw_list->AddHorizontalLine(window_r.x,
                                               window_r.Right(),
                                               y_of(db),
                                               col,
                                               HairlineThickness());
        }
    }

    if (options.ceiling_line_db)
        imgui.draw_list->AddHorizontalLine(window_r.x,
                                           window_r.Right(),
                                           y_of(*options.ceiling_line_db),
                                           ToU32(k_graph_grid_zero_col),
                                           HairlineThickness());

    // Dashed unity line, only where the curve isn't lying on top of it.
    {
        auto const start_db = Abs(options.offset_db) < 0.05f
                                  ? Clamp(options.knee_input_db, options.min_db, options.max_db)
                                  : options.min_db;
        f32x2 const start {x_of(start_db), y_of(start_db)};
        f32x2 const end {x_of(options.max_db), y_of(options.max_db)};
        auto const delta = end - start;
        auto const length = Sqrt((delta.x * delta.x) + (delta.y * delta.y));
        auto const dash_length = WwToPixels(2.0f);
        if (length > dash_length) {
            auto const direction = delta / length;
            auto const num_dashes = (u32)Ceil(length / (dash_length * 2));
            for (auto const dash_index : Range(num_dashes)) {
                auto const dash_start = (f32)dash_index * dash_length * 2;
                auto const dash_end = Min(dash_start + dash_length, length);
                imgui.draw_list->AddLine(start + (direction * dash_start),
                                         start + (direction * dash_end),
                                         ToU32(k_graph_grid_zero_col),
                                         CurveLineThickness(1.0f));
            }
        }
    }

    auto const knee_is_visible =
        options.knee_input_db > options.min_db && options.knee_input_db < options.max_db;
    auto const line_col =
        ToU32(options.greyed_out ? k_graph_highlight_greyed_out_col : k_graph_highlight_col);

    {
        BoundedArray<f32x2, 3> points;
        Append(points, curve_pos(options.min_db));
        if (knee_is_visible) Append(points, curve_pos(options.knee_input_db));
        Append(points, curve_pos(options.max_db));
        imgui.draw_list->AddAreaFilled(points, window_r.Bottom(), ToU32(k_graph_area_col));
        imgui.draw_list->AddPolyline(points, line_col, false, CurveLineThickness(1.5f));
    }

    if (!options.greyed_out && options.live_input_amp > 0) {
        auto const live_input_db = Min(AmpToDb(options.live_input_amp), options.max_db);
        if (live_input_db > options.min_db)
            imgui.draw_list->AddCircleFilled(curve_pos(live_input_db),
                                             WwToPixels(1.8f),
                                             ToU32(k_graph_point_hover_col));
    }
}

void DoCompressorDisplay(GuiState& g, Rect viewport_r, bool greyed_out) {
    constexpr f32 k_min_db = -60;
    constexpr f32 k_max_db = 6;

    auto& processor = g.engine.processor;
    auto& params = processor.main_params;
    auto const& macro_dests = processor.main_macro_destinations;

    struct Curve {
        f32 knee_input_db;
        f32 offset_db;
        f32 slope_above_knee;
    };
    auto const curve_for = [&](GraphHandleValues values) {
        auto const projected_value = [&](ParamIndex index) {
            auto linear = params.LinearValueLegacyAware(index);
            switch (values) {
                case GraphHandleValues::Set: break;
                case GraphHandleValues::MacroAdjusted:
                    linear = AdjustedLinearValue(params.values, macro_dests, linear, index);
                    break;
            }
            return k_param_descriptors[ToInt(index)].ProjectValue(linear);
        };

        auto const threshold_db = projected_value(ParamIndex::CompressorThreshold);
        auto const ratio = Max(projected_value(ParamIndex::CompressorRatio), 1.0f);
        auto const reduction_per_db_over = 1.0f - (1.0f / ratio);

        Curve curve {
            .knee_input_db = threshold_db,
            .offset_db = projected_value(ParamIndex::CompressorGain),
            .slope_above_knee = 1,
        };
        switch (params.IntValue<param_values::CompressorType>(ParamIndex::CompressorType)) {
            case param_values::CompressorType::Vintage: {
                // The vintage engine scales the level over the threshold by this factor before applying the
                // ratio, so it reduces by about twice what the ratio alone would.
                curve.slope_above_knee = 1.0f - (2.08136898f * reduction_per_db_over);

                StillwellMajorTom makeup {};
                makeup.slider_threshold = threshold_db;
                makeup.slider_ratio = ratio;
                makeup.slider_auto_gain = params.BoolValue(ParamIndex::CompressorAutoGain);
                makeup.Update(48000);
                curve.offset_db += makeup.autogain_db;
                break;
            }
            case param_values::CompressorType::Modern: {
                curve.slope_above_knee = 1.0f - reduction_per_db_over;
                break;
            }
            case param_values::CompressorType::Count: PanicIfReached();
        }
        return curve;
    };

    auto const audible_curve = curve_for(GraphHandleValues::MacroAdjusted);
    auto const input_levels = processor.compressor.input_peak_meter.GetSnapshot().levels;

    DoLevelCurveDisplay(
        g,
        viewport_r,
        {
            .id_name = "compressor_display"_s,
            .tooltip =
                "How the compressor changes level: input level runs left to right, output level bottom to top. The handle marks the threshold, the dashed line is the level with no compression, and the white dot follows the incoming signal."_s,
            .min_db = k_min_db,
            .max_db = k_max_db,
            .grid_step_db = 12,
            .knee_input_db = audible_curve.knee_input_db,
            .offset_db = audible_curve.offset_db,
            .slope_above_knee = audible_curve.slope_above_knee,
            .ceiling_line_db = k_nullopt,
            .live_input_amp = Max(input_levels.x, input_levels.y),
            .greyed_out = greyed_out,
        });

    auto const window_r = g.imgui.ViewportRectToWindowRect(viewport_r);
    auto const threshold_param = params.DescribedValue(ParamIndex::CompressorThreshold);
    auto const ratio_param = params.DescribedValue(ParamIndex::CompressorRatio);

    // Two handles, each moving in one direction only: one at the threshold that slides along the curve, and
    // one at the top end of the curve that raises and lowers it for the ratio. They can sit close together,
    // so each is only grabbed close to.
    constexpr f32 k_grab_radius = 8.0f;

    DoGraphHandle(
        g,
        {
            .id = g.imgui.MakeId("compressor_ratio_handle"),
            .display_window_r = window_r,
            .grab_radius = k_grab_radius,
            .handle_pos =
                [&](GraphHandleValues values) {
                    auto const curve = curve_for(values);
                    auto const output_db = curve.knee_input_db + curve.offset_db +
                                           (curve.slope_above_knee * (k_max_db - curve.knee_input_db));
                    auto const pos = LevelCurveDisplayPos(window_r, k_min_db, k_max_db, k_max_db, output_db);
                    return Clamp(pos, window_r.Min(), window_r.Max());
                },
            .visibility = GraphHandleVisibility::Always,
            .params = Array {ratio_param},
            .vertical_name = ratio_param.info.name,
            .double_click_param = ParamIndex::CompressorRatio,
            .on_param = ParamIndex::CompressorOn,
            .drag_name = "Compressor ratio handle"_s,
            .tooltip =
                "How hard the level is squeezed above the threshold. Movement here is just another way to move the Ratio knob."_s,
            .greyed_out = greyed_out,
            .cursor = CursorType::VerticalArrows,
            .on_drag =
                [&](GraphHandleDrag const& drag) {
                    SetParameterValue(processor,
                                      ParamIndex::CompressorRatio,
                                      DraggedLinearValue(ratio_param.info,
                                                         drag.linear_values_at_click[0],
                                                         drag.movement.y,
                                                         window_r.h),
                                      {});
                },
        });

    DoGraphHandle(
        g,
        {
            .id = g.imgui.MakeId("compressor_threshold_handle"),
            .display_window_r = window_r,
            .grab_radius = k_grab_radius,
            .handle_pos =
                [&](GraphHandleValues values) {
                    auto const curve = curve_for(values);
                    auto const pos = LevelCurveDisplayPos(window_r,
                                                          k_min_db,
                                                          k_max_db,
                                                          curve.knee_input_db,
                                                          curve.knee_input_db + curve.offset_db);
                    return Clamp(pos, window_r.Min(), window_r.Max());
                },
            .visibility = GraphHandleVisibility::Always,
            .params = Array {threshold_param},
            .horizontal_name = threshold_param.info.name,
            .double_click_param = ParamIndex::CompressorThreshold,
            .on_param = ParamIndex::CompressorOn,
            .drag_name = "Compressor threshold handle"_s,
            .tooltip =
                "The threshold, where compression starts. Movement here is just another way to move the Threshold knob."_s,
            .greyed_out = greyed_out,
            .cursor = CursorType::HorizontalArrows,
            .on_drag =
                [&](GraphHandleDrag const& drag) {
                    auto const threshold_pixels =
                        window_r.w * (threshold_param.info.linear_range.Delta() / (k_max_db - k_min_db));
                    SetParameterValue(processor,
                                      ParamIndex::CompressorThreshold,
                                      DraggedLinearValue(threshold_param.info,
                                                         drag.linear_values_at_click[0],
                                                         drag.movement.x,
                                                         threshold_pixels),
                                      {});
                },
        });
}
