// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_limiter_display.hpp"

#include "shared/descriptors/param_descriptors.hpp"
#include "shared/state/macros.hpp"

#include "engine/engine.hpp"
#include "gui/controls/gui_compressor_display.hpp"
#include "gui/controls/gui_graph_handle.hpp"
#include "gui/core/gui_state.hpp"
#include "processor/effect_limiter.hpp"
#include "processor/processor.hpp"

void DoLimiterDisplay(GuiState& g, Rect viewport_r, bool greyed_out) {
    constexpr f32 k_min_db = -30;
    constexpr f32 k_max_db = 6;

    auto& processor = g.engine.processor;
    auto& params = processor.main_params;
    auto const& macro_dests = processor.main_macro_destinations;

    auto const gain_param = params.DescribedValue(ParamIndex::LimiterGain);
    auto const ceiling_param = params.DescribedValue(ParamIndex::LimiterCeiling);

    auto const projected_value = [&](DescribedParamValue const& param, GraphHandleValues values) {
        auto linear = param.LinearValue();
        switch (values) {
            case GraphHandleValues::Set: break;
            case GraphHandleValues::MacroAdjusted:
                linear = AdjustedLinearValue(params.values, macro_dests, linear, param.info.index);
                break;
        }
        return param.info.ProjectValue(linear);
    };

    auto const gain_db = projected_value(gain_param, GraphHandleValues::MacroAdjusted);
    auto const ceiling_db = projected_value(ceiling_param, GraphHandleValues::MacroAdjusted);

    auto const input_levels = processor.limiter.limiter_dsp.input_peak_meter.GetSnapshot().levels;

    DoLevelCurveDisplay(
        g,
        viewport_r,
        {
            .id_name = "limiter_display"_s,
            .tooltip =
                "How the limiter changes level: input level runs left to right, output level bottom to top. Nothing gets above the ceiling line; the dashed line is the level with no limiting or gain, and the white dot follows the incoming signal."_s,
            .min_db = k_min_db,
            .max_db = k_max_db,
            .grid_step_db = 6,
            .knee_input_db = ceiling_db - gain_db,
            .offset_db = gain_db,
            .slope_above_knee = 0,
            .ceiling_line_db = ceiling_db,
            .live_input_amp = Max(input_levels.x, input_levels.y),
            .greyed_out = greyed_out,
        });

    auto const window_r = g.imgui.ViewportRectToWindowRect(viewport_r);
    auto const pixels_per_db = window_r.size / (k_max_db - k_min_db);

    // Two handles, each moving in one direction only: one where the curve meets the ceiling, which slides
    // along it for the gain, and one at the end of the ceiling line that raises and lowers it. They can sit
    // close together, so each is only grabbed close to.
    constexpr f32 k_grab_radius = 8.0f;

    DoGraphHandle(
        g,
        {
            .id = g.imgui.MakeId("limiter_ceiling_handle"),
            .display_window_r = window_r,
            .grab_radius = k_grab_radius,
            .handle_pos =
                [&](GraphHandleValues values) {
                    auto const handle_ceiling_db = projected_value(ceiling_param, values);
                    return LevelCurveDisplayPos(window_r, k_min_db, k_max_db, k_max_db, handle_ceiling_db);
                },
            .visibility = GraphHandleVisibility::Always,
            .params = Array {ceiling_param},
            .vertical_name = ceiling_param.info.name,
            .double_click_param = ParamIndex::LimiterCeiling,
            .on_param = ParamIndex::LimiterOn,
            .drag_name = "Limiter ceiling handle"_s,
            .tooltip =
                "The ceiling that nothing gets above. Movement here is just another way to move the Ceiling knob."_s,
            .greyed_out = greyed_out,
            .cursor = CursorType::VerticalArrows,
            .on_drag =
                [&](GraphHandleDrag const& drag) {
                    auto const ceiling_range = ceiling_param.info.ProjectionRange();
                    auto const new_ceiling_db =
                        Clamp(ceiling_param.info.ProjectValue(drag.linear_values_at_click[0]) -
                                  (drag.movement.y / pixels_per_db.y),
                              ceiling_range.min,
                              ceiling_range.max);
                    SetParameterValue(processor,
                                      ParamIndex::LimiterCeiling,
                                      *ceiling_param.info.LineariseValue(new_ceiling_db, true),
                                      {});
                },
        });

    DoGraphHandle(
        g,
        {
            .id = g.imgui.MakeId("limiter_gain_handle"),
            .display_window_r = window_r,
            .grab_radius = k_grab_radius,
            .handle_pos =
                [&](GraphHandleValues values) {
                    auto const handle_ceiling_db = projected_value(ceiling_param, values);
                    auto const pos =
                        LevelCurveDisplayPos(window_r,
                                             k_min_db,
                                             k_max_db,
                                             handle_ceiling_db - projected_value(gain_param, values),
                                             handle_ceiling_db);
                    return Clamp(pos, window_r.Min(), window_r.Max());
                },
            .visibility = GraphHandleVisibility::Always,
            .params = Array {gain_param},
            .horizontal_name = gain_param.info.name,
            .double_click_param = ParamIndex::LimiterGain,
            .on_param = ParamIndex::LimiterOn,
            .drag_name = "Limiter gain handle"_s,
            .tooltip =
                "The level where limiting starts: more Gain pushes quieter sound up to the ceiling. Movement here is just another way to move the Gain knob."_s,
            .greyed_out = greyed_out,
            .cursor = CursorType::HorizontalArrows,
            .on_drag =
                [&](GraphHandleDrag const& drag) {
                    // The handle sits at the input level that Gain lifts up to the ceiling.
                    auto const current_ceiling_db = ceiling_param.ProjectedValue();
                    auto const input_db_at_click =
                        current_ceiling_db - gain_param.info.ProjectValue(drag.linear_values_at_click[0]);
                    auto const new_input_db = input_db_at_click + (drag.movement.x / pixels_per_db.x);
                    SetParameterValue(
                        processor,
                        ParamIndex::LimiterGain,
                        *gain_param.info.LineariseValue(current_ceiling_db - new_input_db, true),
                        {});
                },
        });
}
