// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_delay_display.hpp"

#include "shared/descriptors/param_descriptors.hpp"
#include "shared/state/macros.hpp"

#include "dsp/synced_timings.hpp"
#include "engine/engine.hpp"
#include "gui/controls/gui_graph_handle.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "processor/processor.hpp"

// The GUI has no thread-safe view of the host's tempo, so synced times are drawn at this tempo.
constexpr f64 k_reference_bpm = 120.0;

// The delay DSP's buffer length (vitfx's wrapper.cpp); longer times are clamped to it.
constexpr f32 k_max_delay_line_seconds = 4.0f;

// Time is linear across the display so an even rhythm draws evenly, but the length of the window follows the
// pattern's cycle length: a window that grows slower than the cycle does. Long times therefore still show a
// couple of repeats and short times don't collapse into a solid block, while the spacing keeps widening as
// the times get longer.
constexpr f32 k_reference_cycle_seconds = 0.5f;
constexpr f32 k_window_seconds_at_reference_cycle = 2.6f;
constexpr f32 k_window_growth_exponent = 0.7f;

constexpr f32 k_min_visible_level = 0.02f;

using Channel = DelayDisplayState::Channel;

// One feedback path through the delay DSP. Each repeat feeds the next: either back into its own channel or,
// when the path alternates, across to the other one.
struct RepeatChain {
    Channel first_channel;
    bool alternates_channels;
    Array<f32, 2> line_seconds; // Indexed by the channel that the repeat sounds on.
    Array<f32, 2> gain_after; // Applied to a repeat sounding on the indexed channel as it's fed onwards.
};

static void AppendChain(DelayDisplayState& state, RepeatChain const& chain) {
    auto channel = chain.first_channel;
    auto seconds = chain.line_seconds[ToInt(channel)];
    f32 level = 1;
    for (auto _ : Range(DelayDisplayState::k_max_repeats_per_chain)) {
        if (seconds > state.window_seconds || level < k_min_visible_level) break;
        Append(state.repeats,
               DelayDisplayState::Repeat {.seconds = seconds, .level01 = level, .channel = channel});
        level *= chain.gain_after[ToInt(channel)];
        if (chain.alternates_channels) channel = channel == Channel::Left ? Channel::Right : Channel::Left;
        seconds += chain.line_seconds[ToInt(channel)];
    }
}

static void UpdateRepeats(DelayDisplayState& state, DelayDisplayState::Inputs const& inputs) {
    if (state.valid && state.inputs == inputs) return;

    auto const time_l = Min(inputs.time_l_seconds, k_max_delay_line_seconds);
    auto const time_r = Min(inputs.time_r_seconds, k_max_delay_line_seconds);
    auto const feedback = Clamp01(inputs.feedback01);

    auto const cycle_seconds = ({
        f32 seconds = 0;
        switch (inputs.mode) {
            case param_values::DelayMode::Mono: seconds = time_l; break;
            case param_values::DelayMode::Stereo: seconds = Max(time_l, time_r); break;
            case param_values::DelayMode::PingPong:
            case param_values::DelayMode::MidPingPong: seconds = time_l + time_r; break;
            case param_values::DelayMode::Count: PanicIfReached();
        }
        seconds;
    });
    state.window_seconds = k_window_seconds_at_reference_cycle *
                           Pow(cycle_seconds / k_reference_cycle_seconds, k_window_growth_exponent);

    Clear(state.repeats);
    switch (inputs.mode) {
        case param_values::DelayMode::Mono:
        case param_values::DelayMode::Stereo: {
            auto const right_seconds = inputs.mode == param_values::DelayMode::Mono ? time_l : time_r;
            for (auto const channel : ArrayT<Channel>({Channel::Left, Channel::Right})) {
                AppendChain(state,
                            {
                                .first_channel = channel,
                                .alternates_channels = false,
                                .line_seconds = {time_l, right_seconds},
                                .gain_after = {feedback, feedback},
                            });
            }
            break;
        }
        // The hit is summed into the right line. What leaves the right line crosses to the left at full
        // level, and what leaves the left crosses back scaled by the feedback, so each left/right pair
        // shares a level.
        case param_values::DelayMode::PingPong:
            AppendChain(state,
                        {
                            .first_channel = Channel::Right,
                            .alternates_channels = true,
                            .line_seconds = {time_l, time_r},
                            .gain_after = {feedback, 1.0f},
                        });
            break;
        // Each side of the hit goes into the opposite line and then bounces, and the left line is as long
        // as both times together. A centred hit therefore starts a bounce from each side.
        case param_values::DelayMode::MidPingPong: {
            auto const left_seconds = Min(time_l + time_r, k_max_delay_line_seconds);
            for (auto const channel : ArrayT<Channel>({Channel::Right, Channel::Left})) {
                AppendChain(state,
                            {
                                .first_channel = channel,
                                .alternates_channels = true,
                                .line_seconds = {left_seconds, time_r},
                                .gain_after = {feedback, feedback},
                            });
            }
            break;
        }
        case param_values::DelayMode::Count: PanicIfReached();
    }

    state.inputs = inputs;
    state.valid = true;
}

// The first repeat whose level is the feedback amount, following the same routing as the repeats above.
struct FedBackRepeat {
    f32 seconds;
    Channel channel;
};

static FedBackRepeat FirstFedBackRepeat(DelayDisplayState::Inputs const& inputs) {
    auto const time_l = Min(inputs.time_l_seconds, k_max_delay_line_seconds);
    auto const time_r = Min(inputs.time_r_seconds, k_max_delay_line_seconds);
    switch (inputs.mode) {
        case param_values::DelayMode::Mono:
        case param_values::DelayMode::Stereo: return {.seconds = time_l * 2, .channel = Channel::Left};
        case param_values::DelayMode::PingPong:
            return {.seconds = time_l + (time_r * 2), .channel = Channel::Right};
        case param_values::DelayMode::MidPingPong:
            return {.seconds = time_r + Min(time_l + time_r, k_max_delay_line_seconds),
                    .channel = Channel::Left};
        case param_values::DelayMode::Count: break;
    }
    PanicIfReached();
}

void DoDelayDisplay(GuiState& g, Rect viewport_r, bool greyed_out) {
    auto& imgui = g.imgui;
    auto& processor = g.engine.processor;
    auto& params = processor.main_params;
    auto const& macro_dests = processor.main_macro_destinations;

    auto const synced = params.BoolValue(ParamIndex::DelayTimeSyncSwitch);
    auto const mode = params.IntValue<param_values::DelayMode>(ParamIndex::DelayMode);

    auto const inputs_for = [&](GraphHandleValues values) {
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
        auto const time_seconds = [&](ParamIndex synced_index, ParamIndex free_index) {
            if (!synced) return projected_value(free_index) / 1000.0f;
            auto const synced_time =
                Delay::ToSyncedTime(params.IntValueLegacyAware<param_values::DelaySyncedTime>(synced_index));
            return (f32)(SyncedTimeToMs(k_reference_bpm, synced_time) / 1000.0);
        };
        return DelayDisplayState::Inputs {
            .mode = mode,
            .time_l_seconds = time_seconds(ParamIndex::DelayTimeSyncedL, ParamIndex::DelayTimeLMs),
            .time_r_seconds = time_seconds(ParamIndex::DelayTimeSyncedR, ParamIndex::DelayTimeRMs),
            .feedback01 = projected_value(ParamIndex::DelayFeedback),
        };
    };

    auto& state = g.delay_display_state;
    UpdateRepeats(state, inputs_for(GraphHandleValues::MacroAdjusted));

    auto const window_r = imgui.ViewportRectToWindowRect(viewport_r);
    {
        auto const id = imgui.MakeId("delay_display");
        imgui.RegisterRectForMouseTracking(window_r, false);
        imgui.SetHot(window_r, id);
        Tooltip(
            g,
            id,
            window_r,
            {
                .tooltip =
                    "The repeats that follow a single hit: the left channel above the line and the right channel below, with each bar's height showing how loud that repeat is."_s,
            });
    }

    imgui.draw_list->AddRectFilled(window_r, ToU32(k_graph_back_col), WwToPixels(k_corner_rounding));

    auto const centre_y = Floor(window_r.y + (window_r.h * 0.5f));
    auto const half_h = window_r.h * 0.5f;
    auto const hit_x = Floor(window_r.x + WwToPixels(14.0f));
    auto const time_axis_w = window_r.Right() - WwToPixels(3.0f) - hit_x;
    auto const full_level_bar_h = half_h * 0.75f;

    imgui.draw_list->AddHorizontalLine(window_r.x,
                                       window_r.Right(),
                                       centre_y + 0.5f,
                                       ToU32(k_graph_grid_zero_col),
                                       HairlineThickness());

    {
        auto const label_col = ToU32(k_glass_text_dimmed_col);
        auto const label_r = Rect {.xywh = {window_r.x, window_r.y, WwToPixels(12.0f), half_h}};
        imgui.draw_list->AddTextInRect(label_r,
                                       label_col,
                                       "L"_s,
                                       {.justification = TextJustification::Centred, .font_scaling = 0.8f});
        imgui.draw_list->AddTextInRect(label_r.WithY(window_r.y + half_h),
                                       label_col,
                                       "R"_s,
                                       {.justification = TextJustification::Centred, .font_scaling = 0.8f});
    }

    auto const line_col = ToU32(greyed_out ? k_graph_highlight_greyed_out_col : k_graph_highlight_col);

    imgui.draw_list->AddVerticalLine(hit_x,
                                     centre_y - (half_h * 0.9f),
                                     centre_y + (half_h * 0.9f),
                                     line_col,
                                     HairlineThickness());

    // Bars sit on whole pixels. One landing on the same pixel column as the bar before it in its channel is
    // skipped, so a dense pattern costs no more to draw than the display is wide.
    auto const bar_w = Max(2.0f, Round(WwToPixels(2.0f)));
    Array<f32, 2> last_bar_x {-1, -1};
    for (auto const& repeat : state.repeats) {
        auto const x = Floor(hit_x + ((repeat.seconds / state.window_seconds) * time_axis_w));
        auto& last_x = last_bar_x[ToInt(repeat.channel)];
        if (x == last_x) continue;
        last_x = x;
        auto const bar_h = Max(1.0f, Round(repeat.level01 * full_level_bar_h));
        auto const y = repeat.channel == Channel::Left ? centre_y - bar_h : centre_y + 1;
        imgui.draw_list->AddRectFilled(Rect {.xywh = {x, y, bar_w, bar_h}}, line_col);
    }

    // The handle sits on the tip of the first repeat that the feedback has turned down.
    auto const feedback_param = params.DescribedValue(ParamIndex::DelayFeedback);
    auto const time_l_param =
        params.DescribedValue(synced ? ParamIndex::DelayTimeSyncedL : ParamIndex::DelayTimeLMs);
    auto const time_r_param =
        params.DescribedValue(synced ? ParamIndex::DelayTimeSyncedR : ParamIndex::DelayTimeRMs);
    auto const handle_params = Array {feedback_param, time_l_param, time_r_param};
    auto const num_handle_params = ({
        usize num = handle_params.size;
        switch (mode) {
            case param_values::DelayMode::Mono: num = 2; break; // Time R is unused.
            case param_values::DelayMode::Stereo:
            case param_values::DelayMode::PingPong:
            case param_values::DelayMode::MidPingPong: break;
            case param_values::DelayMode::Count: PanicIfReached();
        }
        num;
    });
    auto const handle_channel = FirstFedBackRepeat(inputs_for(GraphHandleValues::Set)).channel;

    DoGraphHandle(
        g,
        {
            .id = imgui.MakeId("delay_repeat_handle"),
            .display_window_r = window_r,
            .handle_pos =
                [&](GraphHandleValues values) {
                    auto const handle_inputs = inputs_for(values);
                    auto const repeat = FirstFedBackRepeat(handle_inputs);
                    auto const bar_h = Clamp01(handle_inputs.feedback01) * full_level_bar_h;
                    f32 y = 0;
                    switch (repeat.channel) {
                        case Channel::Left: y = centre_y - bar_h; break;
                        case Channel::Right: y = centre_y + 1 + bar_h; break;
                    }
                    return f32x2 {
                        hit_x + (Min(repeat.seconds / state.window_seconds, 1.0f) * time_axis_w),
                        y,
                    };
                },
            .visibility = GraphHandleVisibility::Always,
            .params = Span<DescribedParamValue const> {handle_params.data, num_handle_params},
            .horizontal_name = "Time"_s,
            .vertical_name = feedback_param.info.name,
            .double_click_param = synced ? k_nullopt : Optional<ParamIndex> {ParamIndex::DelayTimeLMs},
            .on_param = ParamIndex::DelayOn,
            .drag_name = "Delay repeat handle"_s,
            .tooltip =
                "A repeat: how far along it sits is the delay time, and its height is the Feedback. Movement here is just another way to move the controls beside it."_s,
            .greyed_out = greyed_out,
            .on_drag =
                [&](GraphHandleDrag const& drag) {
                    f32 feedback_pixels = 0;
                    switch (handle_channel) {
                        case Channel::Left: feedback_pixels = -full_level_bar_h; break;
                        case Channel::Right: feedback_pixels = full_level_bar_h; break;
                    }
                    SetParameterValue(processor,
                                      ParamIndex::DelayFeedback,
                                      DraggedLinearValue(feedback_param.info,
                                                         drag.linear_values_at_click[0],
                                                         drag.movement.y,
                                                         feedback_pixels),
                                      {});

                    for (auto const param_index : Range(1uz, num_handle_params)) {
                        auto const& info = handle_params[param_index].info;
                        auto const value_at_click = drag.linear_values_at_click[param_index];
                        // The synced times are listed longest first.
                        auto const new_value =
                            synced ? Clamp(Round(value_at_click) - Round(drag.movement.x / WwToPixels(10.0f)),
                                           info.linear_range.min,
                                           info.linear_range.max)
                                   : DraggedLinearValue(info, value_at_click, drag.movement.x, time_axis_w);
                        SetParameterValue(processor, info.index, new_value, {});
                    }
                },
        });
}
