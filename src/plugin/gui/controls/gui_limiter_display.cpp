// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_limiter_display.hpp"

#include "shared/descriptors/param_descriptors.hpp"
#include "shared/state/macros.hpp"

#include "engine/engine.hpp"
#include "gui/controls/gui_compressor_display.hpp"
#include "gui/core/gui_state.hpp"
#include "processor/effect_limiter.hpp"
#include "processor/processor.hpp"

void DoLimiterDisplay(GuiState& g, Rect viewport_r, bool greyed_out) {
    auto& processor = g.engine.processor;
    auto& params = processor.main_params;
    auto const& macro_dests = processor.main_macro_destinations;

    auto const audible_projected_value = [&](ParamIndex index) {
        auto const param = params.DescribedValue(index);
        return param.info.ProjectValue(
            AdjustedLinearValue(params.values, macro_dests, param.LinearValue(), index));
    };

    auto const gain_db = audible_projected_value(ParamIndex::LimiterGain);
    auto const ceiling_db = audible_projected_value(ParamIndex::LimiterCeiling);

    auto const input_levels = processor.limiter.limiter_dsp.input_peak_meter.GetSnapshot().levels;

    DoLevelCurveDisplay(
        g,
        viewport_r,
        {
            .id_name = "limiter_display"_s,
            .tooltip =
                "How the limiter changes level: input level runs left to right, output level bottom to top. Nothing gets above the ceiling line; the dashed line is the level with no limiting or gain, and the white dot follows the incoming signal."_s,
            .min_db = -30,
            .max_db = 6,
            .grid_step_db = 6,
            .knee_input_db = ceiling_db - gain_db,
            .offset_db = gain_db,
            .slope_above_knee = 0,
            .knee_dot = false,
            .ceiling_line_db = ceiling_db,
            .live_input_amp = Max(input_levels.x, input_levels.y),
            .greyed_out = greyed_out,
        });
}
