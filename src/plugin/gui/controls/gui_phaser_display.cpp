// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_phaser_display.hpp"

#include "shared/descriptors/param_descriptors.hpp"
#include "shared/state/macros.hpp"

#include "engine/engine.hpp"
#include "gui/controls/gui_graph_handle.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "processor/processor.hpp"

using SweepPosition = PhaserDisplayState::SweepPosition;

constexpr u32 k_curve_points = PhaserDisplayState::k_curve_points;
constexpr f32 k_sample_rate = 48000.0f;
constexpr f32 k_min_hz = 20.0f;
constexpr f32 k_max_hz = 20000.0f;
constexpr f32 k_min_db = -30.0f;
constexpr f32 k_max_db = 18.0f;

static f32x2 ComplexMultiply(f32x2 a, f32x2 b) {
    return {(a.x * b.x) - (a.y * b.y), (a.x * b.y) + (a.y * b.x)};
}

static f32x2 ComplexDivide(f32x2 a, f32x2 b) {
    auto const denominator = (b.x * b.x) + (b.y * b.y);
    return f32x2 {(a.x * b.x) + (a.y * b.y), (a.y * b.x) - (a.x * b.y)} / denominator;
}

// The phaser's one-pole low-pass, as a transfer function of z^-1.
static f32x2 OnePoleLowPass(f32 coefficient, f32x2 z_inverse) {
    return ComplexDivide((f32x2 {1, 0} + z_inverse) * coefficient,
                         f32x2 {1, 0} - (z_inverse * (1.0f - (2.0f * coefficient))));
}

// Small-signal response of the wet path of the phaser (vitfx's PhaserFilter) with its filters tuned to
// cutoff_hz: three groups of 4 all-pass stages blended by Shape, a band-passed feedback loop around them, and
// the result summed with the input. The feedback loop's saturation is left out.
static f32 PhaserMagnitudeDb(f32 freq_hz, f32 cutoff_hz, PhaserDisplayState::Inputs const& inputs) {
    auto const coefficient = ({
        auto const scaled = Min(cutoff_hz / k_sample_rate, 1.0f) * k_pi<>;
        Tan(Min(0.499f * k_pi<>, scaled / (scaled + 1.0f)));
    });
    auto const z_inverse = ({
        auto const radians = k_tau<> * (freq_hz / k_sample_rate);
        f32x2 {Cos(radians), -Sin(radians)};
    });

    auto const all_pass = f32x2 {1, 0} - (OnePoleLowPass(coefficient, z_inverse) * 2.0f);
    auto const all_pass_2 = ComplexMultiply(all_pass, all_pass);
    auto const all_pass_4 = ComplexMultiply(all_pass_2, all_pass_2);
    auto const all_pass_8 = ComplexMultiply(all_pass_4, all_pass_4);
    auto const all_pass_12 = ComplexMultiply(all_pass_8, all_pass_4);

    auto const peak1_amount = Clamp(1.0f - inputs.blend, 0.0f, 1.0f);
    auto const peak5_amount = Clamp(inputs.blend - 1.0f, 0.0f, 1.0f);
    auto const peak3_amount = 1.0f - peak1_amount - peak5_amount;
    auto const stages =
        (all_pass_4 * peak1_amount) + (all_pass_8 * peak3_amount) + (all_pass_12 * peak5_amount);

    auto const feedback_band = ({
        auto const lows = OnePoleLowPass(Min(coefficient * 20.0f, 0.9f), z_inverse);
        ComplexMultiply(lows, f32x2 {1, 0} - OnePoleLowPass(coefficient / 20.0f, z_inverse));
    });
    auto const resonance = Clamp(inputs.feedback01, 0.0f, 1.0f);
    auto const drive = (resonance * 0.5f) + 1.0f;
    auto const loop = ComplexMultiply(ComplexMultiply(feedback_band, z_inverse), stages) * resonance;

    auto const response = (f32x2 {1, 0} + ComplexDivide(stages * drive, f32x2 {1, 0} - loop)) * 0.5f;
    auto const magnitude = Sqrt((response.x * response.x) + (response.y * response.y));
    return Clamp(20.0f * Log10(Max(magnitude, 1.0e-6f)), k_min_db, k_max_db);
}

static f32 SemitonesToHz(f32 semitones) { return 440.0f * Pow(2.0f, (semitones - 69.0f) / 12.0f); }

static f32 SweepCutoffSemitones(PhaserDisplayState::Inputs const& inputs, SweepPosition position) {
    switch (position) {
        case SweepPosition::Centre: return inputs.centre_semitones;
        case SweepPosition::Lowest: return inputs.centre_semitones - inputs.mod_depth_semitones;
        case SweepPosition::Highest: return inputs.centre_semitones + inputs.mod_depth_semitones;
        case SweepPosition::Count: break;
    }
    PanicIfReached();
}

static f32 HzToX01(f32 hz) { return Log2(hz / k_min_hz) / Log2(k_max_hz / k_min_hz); }

static void UpdateResponses(PhaserDisplayState& state, PhaserDisplayState::Inputs const& inputs) {
    if (state.valid && state.inputs == inputs) return;

    for (auto const position_index : Range(ToInt(SweepPosition::Count))) {
        auto const cutoff_hz = SemitonesToHz(SweepCutoffSemitones(inputs, (SweepPosition)position_index));
        for (auto const point_index : Range(k_curve_points)) {
            auto const x01 = (f32)point_index / (f32)(k_curve_points - 1);
            auto const freq_hz = k_min_hz * Pow(k_max_hz / k_min_hz, x01);
            state.magnitude_db[position_index][point_index] = PhaserMagnitudeDb(freq_hz, cutoff_hz, inputs);
        }
    }

    state.inputs = inputs;
    state.valid = true;
}

void DoPhaserDisplay(GuiState& g, Rect viewport_r, bool greyed_out) {
    auto& imgui = g.imgui;
    auto& processor = g.engine.processor;
    auto& params = processor.main_params;
    auto const& macro_dests = processor.main_macro_destinations;

    auto const inputs_for = [&](GraphHandleValues values) {
        auto const projected_value = [&](ParamIndex index) {
            auto const param = params.DescribedValue(index);
            auto linear = param.LinearValue();
            switch (values) {
                case GraphHandleValues::Set: break;
                case GraphHandleValues::MacroAdjusted:
                    linear = AdjustedLinearValue(params.values, macro_dests, linear, index);
                    break;
            }
            return param.info.ProjectValue(linear);
        };
        return PhaserDisplayState::Inputs {
            .centre_semitones = projected_value(ParamIndex::PhaserCenterSemitones),
            .mod_depth_semitones = projected_value(ParamIndex::PhaserModDepth),
            .feedback01 = projected_value(ParamIndex::PhaserFeedback),
            .blend = projected_value(ParamIndex::PhaserShape) * 2,
        };
    };
    auto const inputs = inputs_for(GraphHandleValues::MacroAdjusted);
    auto& state = g.phaser_display_state;
    UpdateResponses(state, inputs);

    auto const window_r = imgui.ViewportRectToWindowRect(viewport_r);
    {
        auto const id = imgui.MakeId("phaser_display");
        imgui.RegisterRectForMouseTracking(window_r, false);
        imgui.SetHot(window_r, id);
        Tooltip(
            g,
            id,
            window_r,
            {
                .tooltip =
                    "The peaks and notches the phaser carves into the sound, low frequencies on the left. The bright curve is the middle of the sweep; the fainter ones are its two ends."_s,
            });
    }

    imgui.draw_list->AddRectFilled(window_r, ToU32(k_graph_back_col), WwToPixels(k_corner_rounding));

    auto const db_to_y = [&](f32 db) {
        return window_r.Bottom() - (MapTo01(db, k_min_db, k_max_db) * window_r.h);
    };
    auto const zero_y = Floor(db_to_y(0.0f)) + 0.5f;

    for (auto const grid_hz : Array {100.0f, 1000.0f, 10000.0f})
        imgui.draw_list->AddVerticalLine(Floor(window_r.x + (HzToX01(grid_hz) * window_r.w)) + 0.5f,
                                         window_r.y,
                                         window_r.Bottom(),
                                         ToU32(k_graph_grid_col),
                                         HairlineThickness());
    imgui.draw_list->AddHorizontalLine(window_r.x,
                                       window_r.Right(),
                                       zero_y,
                                       ToU32(k_graph_grid_zero_col),
                                       HairlineThickness());

    {
        imgui.draw_list->PushClipRect(window_r.Min(), window_r.Max(), true);
        DEFER { imgui.draw_list->PopClipRect(); };

        auto const curve_points = [&](SweepPosition position) {
            BoundedArray<f32x2, k_curve_points> points;
            for (auto const point_index : Range(k_curve_points)) {
                auto const x01 = (f32)point_index / (f32)(k_curve_points - 1);
                Append(points,
                       f32x2 {window_r.x + (x01 * window_r.w),
                              db_to_y(state.magnitude_db[ToInt(position)][point_index])});
            }
            return points;
        };

        auto const line_col = ToU32(greyed_out ? k_graph_highlight_greyed_out_col : k_graph_highlight_col);

        if (inputs.mod_depth_semitones > 0.0f) {
            auto ghost_col = FromU32(line_col);
            ghost_col.a /= 5;
            for (auto const position : Array {SweepPosition::Lowest, SweepPosition::Highest})
                imgui.draw_list->AddPolyline(curve_points(position),
                                             ToU32(ghost_col),
                                             false,
                                             CurveLineThickness(1.0f));
        }

        auto const centre_points = curve_points(SweepPosition::Centre);
        imgui.draw_list->AddAreaFilled(centre_points, zero_y, ToU32(k_graph_area_col));
        imgui.draw_list->AddPolyline(centre_points, line_col, false, CurveLineThickness(1.5f));
    }

    // The handle sits on the curve at the centre of the sweep.
    auto const centre_param = params.DescribedValue(ParamIndex::PhaserCenterSemitones);
    auto const feedback_param = params.DescribedValue(ParamIndex::PhaserFeedback);
    auto const mod_depth_param = params.DescribedValue(ParamIndex::PhaserModDepth);
    auto const semitones_across_display = 12.0f * Log2(k_max_hz / k_min_hz);

    DoGraphHandle(
        g,
        {
            .id = imgui.MakeId("phaser_centre_handle"),
            .display_window_r = window_r,
            .handle_pos =
                [&](GraphHandleValues values) {
                    auto const handle_inputs = inputs_for(values);
                    auto const centre_hz =
                        Clamp(SemitonesToHz(handle_inputs.centre_semitones), k_min_hz, k_max_hz);
                    return f32x2 {window_r.x + (HzToX01(centre_hz) * window_r.w),
                                  db_to_y(PhaserMagnitudeDb(centre_hz, centre_hz, handle_inputs))};
                },
            .visibility = GraphHandleVisibility::Always,
            .params = Array {centre_param, feedback_param},
            .horizontal_name = centre_param.info.name,
            .vertical_name = feedback_param.info.name,
            .scroll_param = &mod_depth_param,
            .double_click_param = ParamIndex::PhaserCenterSemitones,
            .on_param = ParamIndex::PhaserOn,
            .drag_name = "Phaser handle"_s,
            .tooltip =
                "The centre of the phaser's sweep. Movement here is just another way to move the knobs beside it."_s,
            .greyed_out = greyed_out,
            .on_drag =
                [&](GraphHandleDrag const& drag) {
                    auto const centre_semitones =
                        centre_param.info.ProjectValue(drag.linear_values_at_click[0]) +
                        ((drag.movement.x / window_r.w) * semitones_across_display);
                    SetParameterValue(processor,
                                      ParamIndex::PhaserCenterSemitones,
                                      *centre_param.info.LineariseValue(centre_semitones, true),
                                      {});
                    SetParameterValue(processor,
                                      ParamIndex::PhaserFeedback,
                                      DraggedLinearValue(feedback_param.info,
                                                         drag.linear_values_at_click[1],
                                                         drag.movement.y,
                                                         -window_r.h),
                                      {});
                },
        });
}
