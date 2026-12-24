// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_chorus_display.hpp"

#include "shared/descriptors/param_descriptors.hpp"
#include "shared/state/macros.hpp"

#include "engine/engine.hpp"
#include "gui/controls/gui_graph_handle.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "processor/processor.hpp"

// The chorus is 2 delay lines swept by the same sine LFO, in phase with each other. These mirror the values
// in the effect: each voice's longest delay, its level, and how much of that delay Depth sweeps away.
struct ChorusVoice {
    f32 delay_ms;
    f32 level;
};
constexpr Array k_voices {ChorusVoice {2.0f, 1.0f}, ChorusVoice {5.0f, 0.5f}};
constexpr f32 k_max_swept_fraction = 0.96f;

// A fixed time window can't show the whole Rate range: it is either a flat line at the slow end or a solid
// block at the fast end. So the number of cycles drawn follows the rate logarithmically instead.
constexpr f32 k_min_cycles = 0.75f;
constexpr f32 k_max_cycles = 7.0f;

static Span<f32 const> LfoSweep(ChorusDisplayState& state, f32 rate_hz) {
    if (state.valid && state.rate_hz == rate_hz) return state.lfo_values;
    if (!state.valid) state.lfo.SetWaveform(LFO::Waveform::Sine);

    auto const cycles = ({
        auto const range = k_param_descriptors[ToInt(ParamIndex::ChorusRate)].ProjectionRange();
        auto const rate01 = Clamp(Log2(rate_hz / range.min) / Log2(range.max / range.min), 0.0f, 1.0f);
        k_min_cycles* Pow(k_max_cycles / k_min_cycles, rate01);
    });

    for (auto const point_index : Range(ChorusDisplayState::k_curve_points)) {
        auto const turns = cycles * ((f32)point_index / (f32)(ChorusDisplayState::k_curve_points - 1));
        auto const table_pos = (turns - Floor(turns)) * 256.0f;
        auto const table_index = Min((u32)table_pos, 255u);
        state.lfo_values[point_index] = LinearInterpolate(table_pos - (f32)table_index,
                                                          state.lfo.table[table_index],
                                                          state.lfo.table[table_index + 1]);
    }

    state.rate_hz = rate_hz;
    state.valid = true;
    return state.lfo_values;
}

void DoChorusDisplay(GuiState& g, Rect viewport_r, bool greyed_out) {
    auto& imgui = g.imgui;
    auto& params = g.engine.processor.main_params;
    auto const& macro_dests = g.engine.processor.main_macro_destinations;

    auto const audible_projected_value = [&](ParamIndex index) {
        auto const param = params.DescribedValue(index);
        return param.info.ProjectValue(
            AdjustedLinearValue(params.values, macro_dests, param.LinearValue(), index));
    };

    auto const lfo_values = LfoSweep(g.chorus_display_state, audible_projected_value(ParamIndex::ChorusRate));
    auto const depth01 = Clamp(audible_projected_value(ParamIndex::ChorusDepth), 0.0f, 1.0f);

    auto const window_r = imgui.ViewportRectToWindowRect(viewport_r);
    constexpr String k_tooltip =
        "The chorus voices drifting either side of the dry signal, which is the dashed line. Rate sets how quickly they swing and Depth how far."_s;
    {
        auto const id = imgui.MakeId("chorus_display");
        imgui.RegisterRectForMouseTracking(window_r, false);
        imgui.SetHot(window_r, id);
        Tooltip(g, id, window_r, {.tooltip = k_tooltip});
    }

    imgui.draw_list->AddRectFilled(window_r, ToU32(k_graph_back_col), WwToPixels(k_corner_rounding));

    auto const centre_y = Floor(window_r.y + (window_r.h * 0.5f)) + 0.5f;
    {
        auto const dash_w = WwToPixels(4.0f);
        for (auto x = window_r.x; x < window_r.Right(); x += dash_w * 2)
            imgui.draw_list->AddHorizontalLine(x,
                                               Min(x + dash_w, window_r.Right()),
                                               centre_y,
                                               ToU32(k_graph_grid_zero_col),
                                               HairlineThickness());
    }

    // Each voice swings by the real amount its delay is swept, relative to the widest. Depth is drawn on a
    // square-root scale because the small amounts that are typical would otherwise be a pixel or two high.
    auto const longest_delay_ms = k_voices[k_voices.size - 1].delay_ms;
    auto const full_swing_px = window_r.h * 0.5f * 0.86f;
    auto const voice_points = [&](ChorusVoice const& voice) {
        auto const swing_px =
            full_swing_px * (voice.delay_ms / longest_delay_ms) * Sqrt(depth01 * k_max_swept_fraction);
        BoundedArray<f32x2, ChorusDisplayState::k_curve_points> points;
        for (auto const point_index : Range(ChorusDisplayState::k_curve_points)) {
            auto const t = (f32)point_index / (f32)(ChorusDisplayState::k_curve_points - 1);
            Append(points,
                   f32x2 {window_r.x + (t * window_r.w), centre_y - (lfo_values[point_index] * swing_px)});
        }
        return points;
    };

    auto const line_col = ToU32(greyed_out ? k_graph_highlight_greyed_out_col : k_graph_highlight_col);

    {
        imgui.draw_list->PushClipRect(window_r.Min(), window_r.Max(), true);
        DEFER { imgui.draw_list->PopClipRect(); };

        for (auto const voice_index : Range(1uz, k_voices.size)) {
            auto const& voice = k_voices[voice_index];
            auto dim_col = FromU32(line_col);
            dim_col.a = (u8)((f32)dim_col.a * voice.level * 0.8f);
            imgui.draw_list->AddPolyline(voice_points(voice),
                                         ToU32(dim_col),
                                         false,
                                         CurveLineThickness(1.0f));
        }

        auto const main_points = voice_points(k_voices[0]);
        imgui.draw_list->AddAreaFilled(main_points, centre_y, ToU32(k_graph_area_col));
        imgui.draw_list->AddPolyline(main_points, line_col, false, CurveLineThickness(1.5f));
    }

    DoGraphXyPad(g,
                 {
                     .id = imgui.MakeId("chorus_xy_pad"),
                     .viewport_r = viewport_r,
                     .x_param = params.DescribedValue(ParamIndex::ChorusRate),
                     .y_param = params.DescribedValue(ParamIndex::ChorusDepth),
                     .on_param = ParamIndex::ChorusOn,
                     .drag_name = "Chorus display"_s,
                     .tooltip = k_tooltip,
                     .greyed_out = greyed_out,
                 });
}
