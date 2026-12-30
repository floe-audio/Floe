// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_graph_handle.hpp"

#include "shared/descriptors/param_descriptors.hpp"
#include "shared/state/legacy_param_logic.hpp"
#include "shared/state/macros.hpp"

#include "engine/engine.hpp"
#include "gui/controls/gui_filter_graph_draw.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/elements/gui_param_elements.hpp"
#include "processor/processor.hpp"

// One suffices: only one handle can be dragged at a time.
struct GraphHandleDragState {
    f32x2 handle_pos_at_click;
    f32x2 movement;
    Array<f32, k_max_graph_handle_params> linear_values_at_click;
    bool has_moved;
    bool reset_click; // Modifier-click resets the parameters instead of dragging them.
};
static GraphHandleDragState g_graph_handle_drag;

f32 DraggedLinearValue(ParamDescriptor const& info,
                       f32 linear_value_at_click,
                       f32 movement_pixels,
                       f32 pixels_for_full_range) {
    ASSERT(pixels_for_full_range != 0);
    return Clamp(linear_value_at_click +
                     ((movement_pixels / pixels_for_full_range) * info.linear_range.Delta()),
                 info.linear_range.min,
                 info.linear_range.max);
}

static f32 NearestLinearValueOnPath(ParamDescriptor const& info,
                                    f32x2 target_pos,
                                    TrivialFunctionRef<f32x2(f32)> path_pos_for_linear_value) {
    auto const distance_squared = [&](f32 linear_value) {
        auto const delta = path_pos_for_linear_value(linear_value) - target_pos;
        return (delta.x * delta.x) + (delta.y * delta.y);
    };

    // A coarse pass over the whole range, then a fine one either side of the nearest coarse step.
    auto const nearest_in = [&](f32 min, f32 max, u32 num_steps) {
        auto nearest_value = min;
        auto nearest_distance = distance_squared(min);
        for (auto const step_index : Range(1u, num_steps + 1)) {
            auto const value = min + ((max - min) * ((f32)step_index / (f32)num_steps));
            auto const distance = distance_squared(value);
            if (distance < nearest_distance) {
                nearest_distance = distance;
                nearest_value = value;
            }
        }
        return nearest_value;
    };

    constexpr u32 k_coarse_steps = 64;
    auto const range = info.linear_range;
    auto const coarse_step = range.Delta() / k_coarse_steps;
    auto const coarse_value = nearest_in(range.min, range.max, k_coarse_steps);
    return nearest_in(Max(coarse_value - coarse_step, range.min),
                      Min(coarse_value + coarse_step, range.max),
                      32);
}

static String GraphHandleTooltipFooter(Arena& arena, GraphHandleOptions const& options) {
    AllocatingWriter buf {arena};

    if (options.path_pos_for_linear_value)
        FormatAppend(buf, "Drag to change {}. ", options.params[0].info.name);
    else if (options.horizontal_name.size && options.vertical_name.size)
        FormatAppend(buf,
                     "Drag left/right for {}, up/down for {}. ",
                     options.horizontal_name,
                     options.vertical_name);
    else if (options.horizontal_name.size)
        FormatAppend(buf, "Drag left/right for {}. ", options.horizontal_name);
    else if (options.vertical_name.size)
        FormatAppend(buf, "Drag up/down for {}. ", options.vertical_name);
    else
        PanicIfReached();

    if (options.scroll_param) FormatAppend(buf, "Scroll for {}. ", options.scroll_param->info.name);

    buf.Append("Shift-drag for fine control. " MODIFIER_KEY_NAME "-click to reset. "_s);

    if (options.double_click_param)
        FormatAppend(buf,
                     "Double-click to type a {} value. ",
                     k_param_descriptors[ToInt(*options.double_click_param)].name);

    buf.Append("Right-click for more options."_s);

    return buf.ToOwnedString();
}

void DoGraphHandle(GuiState& g, GraphHandleOptions const& options) {
    ASSERT(options.params.size != 0);
    ASSERT(options.params.size <= k_max_graph_handle_params);
    ASSERT(options.path_pos_for_linear_value ? options.params.size == 1 : (bool)options.on_drag);

    auto& imgui = g.imgui;
    auto& processor = g.engine.processor;
    auto const& frame_input = GuiIo().in;

    for (auto const& param : options.params)
        if (IsAnyLegacyOverriding(param.info.index, processor.main_params.values)) return;

    auto const handle_radius = WwToPixels(k_graph_handle_radius);
    auto const grab_window_r = ({
        Rect r;
        if (options.grab_window_r) {
            r = *options.grab_window_r;
        } else {
            auto const grab_radius = WwToPixels(options.grab_radius);
            r = {.pos = options.handle_pos(GraphHandleValues::Set) - grab_radius, .size = grab_radius * 2};
        }
        r;
    });
    imgui.RegisterRectForMouseTracking(grab_window_r, false);

    auto& drag = g_graph_handle_drag;

    if (imgui.ButtonBehaviour(grab_window_r, options.id, imgui::SliderConfig::k_activation_cfg)) {
        drag = {
            .handle_pos_at_click = options.handle_pos(GraphHandleValues::Set),
            .reset_click = frame_input.modifiers.Get(ModifierKey::Modifier),
        };
        for (auto const [param_index, param] : Enumerate(options.params))
            drag.linear_values_at_click[param_index] = param.LinearValue();
    }

    if (options.double_click_param &&
        imgui.ButtonBehaviour(grab_window_r,
                              options.id,
                              {.mouse_button = MouseButton::Left, .event = MouseButtonEvent::DoubleClick}))
        g.param_text_editor_to_open = GuiState::ParamTextEditorRequest {
            .param = *options.double_click_param,
            .widget_id = ParamTextEditorOverlayId(imgui),
        };

    if (imgui.WasJustActivated(options.id, MouseButton::Left)) {
        BeginUndoableStep(g.engine, options.drag_name);
        for (auto const& param : options.params)
            ParameterJustStartedMoving(processor, param.info.index);
        if (drag.reset_click)
            for (auto const& param : options.params)
                SetParameterValue(processor, param.info.index, param.info.default_linear_value, {});
    }

    if (imgui.IsActive(options.id, MouseButton::Left) && !drag.reset_click) {
        auto const cursor_delta = frame_input.cursor_delta;
        drag.movement += frame_input.modifiers.Get(ModifierKey::Shift) ? cursor_delta / 4.0f : cursor_delta;

        if (options.clamp_window_r) {
            auto const& clamp_r = *options.clamp_window_r;
            auto const pos = drag.handle_pos_at_click + drag.movement;
            drag.movement =
                f32x2 {Clamp(pos.x, clamp_r.x, clamp_r.Right()), Clamp(pos.y, clamp_r.y, clamp_r.Bottom())} -
                drag.handle_pos_at_click;
        }

        // A click alone leaves the values exactly as they were.
        if (drag.movement.x != 0 || drag.movement.y != 0) drag.has_moved = true;
        if (drag.has_moved) {
            if (options.path_pos_for_linear_value) {
                auto const& info = options.params[0].info;
                auto const linear_value_at_click = drag.linear_values_at_click[0];
                SetParameterValue(
                    processor,
                    info.index,
                    NearestLinearValueOnPath(info,
                                             options.path_pos_for_linear_value(linear_value_at_click) +
                                                 drag.movement,
                                             options.path_pos_for_linear_value),
                    {});
            } else {
                options.on_drag({
                    .movement = drag.movement,
                    .linear_values_at_click = {drag.linear_values_at_click.data, options.params.size},
                });
            }
        }

        if (options.on_param) TurnOnWhenDragged(g, options.id, *options.on_param);
    }

    if (imgui.WasJustDeactivated(options.id, MouseButton::Left)) {
        for (auto const& param : options.params)
            ParameterJustStoppedMoving(processor, param.info.index);
        EndUndoableStep(g.engine);
    }

    if (options.scroll_param) {
        imgui.ConsumeScrollAtRect(grab_window_r);
        auto const scroll = frame_input.mouse_scroll_delta_in_lines;
        if (imgui.IsHot(options.id) && scroll != 0) {
            auto const& info = options.scroll_param->info;
            SetParameterValue(
                processor,
                info.index,
                Clamp(options.scroll_param->LinearValue() + (scroll * 0.03f * info.linear_range.Delta()),
                      info.linear_range.min,
                      info.linear_range.max),
                {});
        }
    }

    AddParamContextMenuBehaviour(g, grab_window_r, options.id, options.params);

    if (options.double_click_param && g.param_text_editor_to_open) {
        auto const display_r = imgui.WindowRectToViewportRect(options.display_window_r);
        auto const cut = display_r.w / 4;
        HandleShowingTextEditorForParams(
            g,
            {.xywh {display_r.x + cut, display_r.y, display_r.w - (cut * 2), display_r.h}},
            Array {*options.double_click_param});
    }

    BoundedArray<DescribedParamValue const*, k_max_graph_handle_params> popup_params;
    for (auto const& param : options.params)
        Append(popup_params, &param);

    Tooltip(g,
            options.id,
            grab_window_r,
            {
                .value_popup = FunctionRef<String()> {[&]() -> String {
                    auto const values = ParamValuePopupText(g, popup_params, g.scratch_arena);
                    if (!options.value_popup_note.size) return values;
                    return Format(g.scratch_arena, "{}\n{}", values, options.value_popup_note);
                }},
                .tooltip = options.tooltip,
                .tooltip_footer = GraphHandleTooltipFooter(g.scratch_arena, options),
                .avoid_r = options.display_window_r,
            });

    auto const is_active = imgui.IsActive(options.id, MouseButton::Left);
    auto const is_hot_or_active = is_active || imgui.IsHot(options.id);
    if (is_hot_or_active) GuiIo().out.wants.cursor_type = options.cursor;

    // A handle that only appears under the cursor is always hot when it's drawn, so it saves its halo for
    // the drag.
    bool is_visible = false;
    bool draw_haloed_when_hot = false;
    switch (options.visibility) {
        case GraphHandleVisibility::Always:
            is_visible = true;
            draw_haloed_when_hot = true;
            break;
        case GraphHandleVisibility::WhenHovered:
            is_visible = is_hot_or_active;
            draw_haloed_when_hot = is_active;
            break;
    }
    if (!is_visible) return;

    auto const pos = options.handle_pos(GraphHandleValues::Set);
    DrawMacroAdjustedGraphHandle(imgui,
                                 pos,
                                 options.handle_pos(GraphHandleValues::MacroAdjusted),
                                 handle_radius);
    if (draw_haloed_when_hot)
        filter_graph_draw::DrawHandle(imgui, pos, handle_radius, options.id, options.greyed_out);
    else
        DrawGraphHandle(imgui,
                        pos,
                        handle_radius,
                        ToU32(options.greyed_out ? k_graph_highlight_greyed_out_col : k_graph_highlight_col));
}

void DoGraphXyPad(GuiState& g, GraphXyPadOptions const& options) {
    auto& imgui = g.imgui;
    auto& processor = g.engine.processor;

    auto const window_r = imgui.ViewportRectToWindowRect(options.viewport_r);
    auto const pad_r = ({
        auto const inset = WwToPixels(k_graph_handle_radius + 1.5f);
        Rect {.pos = window_r.pos + inset, .size = Max(window_r.size - (inset * 2), f32x2 {1, 1})};
    });

    auto const position_in_range_01 = [&](DescribedParamValue const& param, GraphHandleValues values) {
        f32 linear = param.LinearValue();
        switch (values) {
            case GraphHandleValues::Set: break;
            case GraphHandleValues::MacroAdjusted:
                linear = AdjustedLinearValue(processor.main_params.values,
                                             processor.main_macro_destinations,
                                             linear,
                                             param.info.index);
                break;
        }
        return Clamp01(MapTo01(linear, param.info.linear_range.min, param.info.linear_range.max));
    };

    DoGraphHandle(g,
                  {
                      .id = options.id,
                      .display_window_r = window_r,
                      .grab_window_r = window_r,
                      .clamp_window_r = pad_r,
                      .handle_pos =
                          [&](GraphHandleValues values) {
                              return f32x2 {
                                  pad_r.x + (position_in_range_01(options.x_param, values) * pad_r.w),
                                  pad_r.Bottom() - (position_in_range_01(options.y_param, values) * pad_r.h),
                              };
                          },
                      .visibility = GraphHandleVisibility::WhenHovered,
                      .params = Array {options.x_param, options.y_param},
                      .horizontal_name = options.x_name.size ? options.x_name : options.x_param.info.name,
                      .vertical_name = options.y_name.size ? options.y_name : options.y_param.info.name,
                      .double_click_param = options.x_param.info.value_type == ParamValueType::Float
                                                ? Optional<ParamIndex> {options.x_param.info.index}
                                                : k_nullopt,
                      .on_param = options.on_param,
                      .drag_name = options.drag_name,
                      .tooltip = options.tooltip,
                      .value_popup_note = options.value_popup_note,
                      .greyed_out = options.greyed_out,
                      .on_drag =
                          [&](GraphHandleDrag const& drag) {
                              SetParameterValue(processor,
                                                options.x_param.info.index,
                                                DraggedLinearValue(options.x_param.info,
                                                                   drag.linear_values_at_click[0],
                                                                   drag.movement.x,
                                                                   pad_r.w),
                                                {});
                              SetParameterValue(processor,
                                                options.y_param.info.index,
                                                DraggedLinearValue(options.y_param.info,
                                                                   drag.linear_values_at_click[1],
                                                                   drag.movement.y,
                                                                   -pad_r.h),
                                                {});
                          },
                  });
}
