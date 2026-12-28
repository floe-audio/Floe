// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/panels/gui_macros.hpp"

#include <IconsFontAwesome6.h>

#include "gui/core/gui_prefs.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/elements/gui_modal.hpp"
#include "gui/elements/gui_param_elements.hpp"
#include "gui/elements/gui_popup_menu.hpp"
#include "gui/framework/gui_builder.hpp"
#include "processor/param_activity.hpp"

static void DrawLinkLine(GuiState& g, f32x2 p1, f32x2 p2) {
    auto const padding_radius_p1 = g.fonts.atlas[ToInt(FontType::Icons)]->font_size * 0.5f;
    auto const padding_radius_p2 = padding_radius_p1;

    // Move points inward by their padding radii
    auto const direction = p2 - p1;
    auto const length = Sqrt((direction.x * direction.x) + (direction.y * direction.y));
    auto const unit_direction = direction / length;
    p1 = p1 + (unit_direction * padding_radius_p1);
    p2 = p2 - (unit_direction * padding_radius_p2);

    g.imgui.overlay_draw_list->AddLine(p1,
                                       p2,
                                       ChangeAlpha(ToU32({.c = Col::Blue}), 0.7f),
                                       Max(1.0f, WwToPixels(2.0f)));
}

static void DoDestinationRangeEditor(GuiState& g, u8 macro_index, u8 destination_index) {
    auto& builder = g.builder;
    auto& processor = g.engine.processor;
    auto& state = g.macros_gui_state;
    auto& dest = processor.main_macro_destinations[macro_index].items[destination_index];
    auto const param_index = *dest.param_index;
    auto const macro_param_index = k_macro_params[macro_index];
    auto const& descriptor = k_param_descriptors[ToInt(param_index)];
    auto const& linear_range = descriptor.linear_range;
    auto const show_cutoff_in_semitones = ShowCutoffInSemitones(g.prefs);
    auto const macro_name = (String)g.engine.macro_names[macro_index];

    auto const value_string = [&](f32 linear_value) -> String {
        return descriptor.LinearValueToString(builder.arena.Alloc<char>(k_max_param_value_string_size),
                                              linear_value,
                                              {.show_cutoff_in_semitones = show_cutoff_in_semitones});
    };

    auto const apply_edit = [&](MacroRangeEditResult const& result) {
        SetParameterValue(processor, param_index, result.base_linear_value, {});
        dest.value = result.destination_value;
        MacroDestinationValueChanged(processor,
                                     {
                                         .value = dest.value,
                                         .macro_index = macro_index,
                                         .destination_index = destination_index,
                                     });
        if (result.macro_value) SetParameterValue(processor, macro_param_index, *result.macro_value, {});
    };

    auto const root = DoBox(builder,
                            {
                                .size = {220, k_hug},
                                .padding = {.lr = k_menu_item_padding_x, .tb = 6},
                                .gap = 8,
                                .direction = Direction::Column,
                                .cross_align = CrossAlign::Start,
                            });

    DoBox(builder,
          root,
          {
              .text = Format(builder.arena,
                             "{} ({}) across {}",
                             descriptor.gui_label,
                             descriptor.ModuleString(" › "_s),
                             macro_name),
              .text_colour = k_dark_text_col,
              .text_overflow = TextOverflow::Wrap,
              .size = {k_fill, k_hug},
          });

    auto const knobs_row = DoBox(builder,
                                 root,
                                 {
                                     .size = {k_fill, k_hug},
                                     .direction = Direction::Row,
                                     .align = Align::Justify,
                                 });

    auto const live_range = UnclampedMacroDestinationRange(processor.main_params.values,
                                                           processor.main_macro_destinations,
                                                           macro_index,
                                                           destination_index);

    for (auto const end : Array {MacroRangeEnd::At0, MacroRangeEnd::At100}) {
        struct EndInfo {
            String percent_text;
            f32 macro_value;
            f32 unclamped_value;
        };
        auto const end_info = ({
            EndInfo info {};
            switch (end) {
                case MacroRangeEnd::At0: info = {"0%"_s, 0.0f, live_range.at_0}; break;
                case MacroRangeEnd::At100: info = {"100%"_s, 1.0f, live_range.at_100}; break;
            }
            info;
        });

        auto const column = DoBox(builder,
                                  knobs_row,
                                  {
                                      .id_extra = ToInt(end),
                                      .size = {95, k_hug},
                                      .gap = 3,
                                      .direction = Direction::Column,
                                      .cross_align = CrossAlign::Middle,
                                  });

        DoBox(builder,
              column,
              {
                  .id_extra = ToInt(end),
                  .text = Format(builder.arena, "Macro at {}", end_info.percent_text),
                  .text_colour = k_dark_text_dimmed_col,
              });

        auto const knob_box = DoBox(builder,
                                    column,
                                    {
                                        .id_extra = ToInt(end),
                                        .size = {k_small_knob_width, k_small_knob_width},
                                    });

        auto value = Clamp(end_info.unclamped_value, linear_range.min, linear_range.max);

        DoBox(builder,
              column,
              {
                  .id_extra = ToInt(end),
                  .text = value_string(value),
                  .text_colour = k_dark_text_col,
                  .text_justify = TextJustification::Centred,
                  .size = {k_fill, k_font_body_size},
              });

        auto const r = BoxRect(builder, knob_box);
        if (!r) continue;
        auto const window_r = builder.imgui.RegisterAndConvertRect(*r);
        auto const id = knob_box.imgui_id;

        if (builder.imgui.WasJustActivated(id, MouseButton::Left)) {
            BeginUndoableStep(g.engine, "Macro destination range"_s);
            ParameterJustStartedMoving(processor, param_index);
            if (state.range_editor_keeps_current_value)
                ParameterJustStartedMoving(processor, macro_param_index);
        }

        auto const dragger_result = builder.imgui.DraggerBehaviour({
            .rect_in_window_coords = window_r,
            .id = id,
            .text = value_string(value),
            .min = linear_range.min,
            .max = linear_range.max,
            .value = value,
            .default_value = value,
            .text_input_button_cfg {
                .mouse_button = MouseButton::Left,
                .event = MouseButtonEvent::DoubleClick,
            },
            .text_input_cfg {
                .x_padding = WwToPixels(4.0f),
                .centre_align = true,
                .escape_unfocuses = true,
                .select_all_when_opening = true,
            },
            .slider_cfg {
                .sensitivity = 256 / linear_range.Delta(),
                .slower_with_shift = true,
            },
        });

        auto const edit = [&](f32 target) -> MacroRangeEdit {
            return {
                .end = end,
                .target_linear_value = target,
                .keep_current_value = state.range_editor_keeps_current_value,
            };
        };

        if (dragger_result.value_changed) {
            if (!state.range_edit_drag_start) {
                state.range_edit_drag_start = MacrosGuiState::RangeEditDragStart {
                    .param_values = processor.main_params.values,
                    .macros = processor.main_macro_destinations,
                };
            }
            apply_edit(EditMacroDestinationRange(state.range_edit_drag_start->param_values,
                                                 state.range_edit_drag_start->macros,
                                                 macro_index,
                                                 destination_index,
                                                 edit(value)));
        }

        if (dragger_result.new_string_value) {
            if (auto const typed = descriptor.StringToLinearValue(*dragger_result.new_string_value,
                                                                  show_cutoff_in_semitones)) {
                BeginUndoableStep(g.engine, "Macro destination range"_s);
                apply_edit(EditMacroDestinationRange(processor.main_params.values,
                                                     processor.main_macro_destinations,
                                                     macro_index,
                                                     destination_index,
                                                     edit(*typed)));
                EndUndoableStep(g.engine);
            }
        }

        if (builder.imgui.WasJustDeactivated(id, MouseButton::Left)) {
            state.range_edit_drag_start.Clear();
            ParameterJustStoppedMoving(processor, param_index);
            if (state.range_editor_keeps_current_value)
                ParameterJustStoppedMoving(processor, macro_param_index);
            EndUndoableStep(g.engine);
        }

        if (builder.imgui.IsActive(id, MouseButton::Left)) {
            state.macro_audition_request = MacroPositionOverride {
                .macro_index = macro_index,
                .value = end_info.macro_value,
            };
        }

        Tooltip(
            g,
            id,
            window_r,
            {
                .tooltip = (String)Format(
                    builder.arena,
                    "The value of {} when {} is at {}. While you hold this knob you hear {} at that position.",
                    descriptor.gui_label,
                    macro_name,
                    end_info.percent_text,
                    macro_name),
                .tooltip_footer = "Double-click to type a value."_s,
            });

        DrawKnob(builder.imgui,
                 id,
                 window_r,
                 MapTo01(value, linear_range.min, linear_range.max),
                 {
                     .highlight_col = ToU32({.c = Col::Blue}),
                     .line_col = ToU32({.c = Col::Blue}),
                 });

        if (dragger_result.text_input_result)
            DrawParameterTextInput(builder.imgui, window_r, *dragger_result.text_input_result);
    }

    DoBox(
        builder,
        root,
        {
            .text = Format(builder.arena,
                           "Now {} with {} at {.0}%",
                           value_string(AdjustedLinearValue(processor.main_params.values,
                                                            processor.main_macro_destinations,
                                                            processor.main_params.values[ToInt(param_index)],
                                                            param_index)),
                           macro_name,
                           processor.main_params.values[ToInt(macro_param_index)] * 100),
            .text_colour = k_dark_text_dimmed_col,
            .text_overflow = TextOverflow::Wrap,
            .size = {k_fill, k_hug},
        });

    if (CheckboxButton(
            builder,
            root,
            Format(builder.arena, "Move {} to keep this value", macro_name),
            state.range_editor_keeps_current_value,
            (String)Format(builder.arena,
                           "When you change either end, Floe moves {} so that {} keeps the value it has "
                           "now. Everything else {} controls moves with it.",
                           macro_name,
                           descriptor.gui_label,
                           macro_name),
            GuiSurface::Dark))
        state.range_editor_keeps_current_value = !state.range_editor_keeps_current_value;
}

ShownMacros ShownMacroIndices(MacroDestinations const& destinations, Optional<u8> also_show) {
    ShownMacros result {};
    for (auto const macro_index : Range<u8>(k_num_macros))
        if (macro_index < k_num_always_shown_macros || destinations[macro_index].Size() != 0 ||
            also_show == macro_index)
            Append(result, macro_index);
    return result;
}

static void DoMacrosEditContents(GuiState& g) {
    auto& builder = g.builder;

    auto const shown_macros = ShownMacroIndices(g.engine.processor.main_macro_destinations,
                                                g.macros_gui_state.revealed_empty_macro);
    // With only the always-shown macros, they spread out across the panel. With more, each takes only the
    // room it needs and the panel scrolls sideways.
    bool const compact = shown_macros.size > k_num_always_shown_macros;

    // Worked out before any destination can be removed below, so that both passes make the same boxes.
    auto const next_hidden_macro = ({
        Optional<u8> result {};
        for (auto const macro_index : Range<u8>(k_num_always_shown_macros, k_num_macros)) {
            if (g.engine.processor.main_macro_destinations[macro_index].Size() != 0) continue;
            if (g.macros_gui_state.revealed_empty_macro == macro_index) continue;
            result = macro_index;
            break;
        }
        result;
    });

    auto const activity_context = CreateParamActivityContext(g.engine.processor);

    auto const initial_active_destination_knob = g.macros_gui_state.active_destination_knob;
    if (g.builder.IsInputAndRenderPass()) g.macros_gui_state.active_destination_knob = {};
    DEFER {
        if (g.builder.IsInputAndRenderPass()) {
            auto const& a = initial_active_destination_knob;
            auto const& b = g.macros_gui_state.active_destination_knob;
            if (a.HasValue() != b.HasValue() || (b.HasValue() && a->dest.param_index != b->dest.param_index))
                GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
        }
    };

    auto const macro_box = DoBox(builder,
                                 {
                                     .size = {compact ? k_hug : k_fill, k_fill},
                                     .padding = {.lr = 8, .tb = 3},
                                     .gap = compact ? 14.0f : 6.0f,
                                     .direction = Direction::Row,
                                     .cross_align = CrossAlign::Middle,
                                 });
    for (auto const macro_index : shown_macros) {
        auto const param_index = k_macro_params[macro_index];
        builder.imgui.PushId(macro_index);
        DEFER { builder.imgui.PopId(); };

        auto& dests = g.engine.processor.main_macro_destinations[macro_index];

        auto const container = DoBox(builder,
                                     macro_box,
                                     {
                                         .id_extra = macro_index,
                                         .size = {compact ? k_hug : k_fill, k_hug},
                                         .gap = 4,
                                         .direction = Direction::Column,
                                         .cross_align = CrossAlign::Start,
                                     });

        constexpr f32 k_text_input_x_padding = 4;

        auto const knobs_box = DoBox(builder,
                                     container,
                                     {
                                         .padding = {.l = k_text_input_x_padding},
                                         .gap = 4,
                                         .direction = Direction::Row,
                                         .align = Align::Middle,
                                         .cross_align = CrossAlign::Middle,
                                     });
        auto const knob = DoKnobParameter(g,
                                          knobs_box,
                                          g.engine.processor.main_params.DescribedValue(param_index),
                                          {
                                              .width = k_small_knob_width,
                                              .label = false,
                                          });

        constexpr f32 k_dest_knob_size = 25;
        constexpr f32 k_dest_knob_gap_x = 1;
        auto const dest_knob_size_px = WwToPixels(k_dest_knob_size);
        auto const dest_knob_gap_x_px = WwToPixels(k_dest_knob_gap_x);

        // When compact, there's only room for the destinations that exist and the button that adds another.
        auto const num_destination_slots = compact
                                               ? (f32)Min<usize>(dests.Size() + 1, k_max_macro_destinations)
                                               : (f32)k_max_macro_destinations;
        auto const destination_box = DoBox(builder,
                                           knobs_box,
                                           {
                                               .size = {(k_dest_knob_size * num_destination_slots) +
                                                            (k_dest_knob_gap_x * (num_destination_slots - 1)),
                                                        k_dest_knob_size},
                                           });

        if (g.macros_gui_state.scroll_to_revealed_macro &&
            g.macros_gui_state.revealed_empty_macro == macro_index) {
            if (auto const r = BoxRect(builder, container)) {
                builder.imgui.ScrollViewportToShowRectangle(*r);
                g.macros_gui_state.scroll_to_revealed_macro = false;
            }
        }

        Optional<u8> remove_destination_index {};
        DEFER {
            if (remove_destination_index) {
                RemoveMacroDestination(g.engine.processor,
                                       {
                                           .macro_index = macro_index,
                                           .destination_index = *remove_destination_index,
                                       });
                RecordUndoableStep(g.engine, "Remove macro destination"_s);

                // Another annoying hack. When the we remove the value we are shifting the memory in the
                // contiguous array. The next time we run this code the IMGUI ID is still active, and because
                // the memory is the same for the next element it incorrectly thinks it's the same element
                // and is still active and needs its value updated; the knob value of the next knob is
                // changed by SliderBehaviour. We work-around this by clearing the active ID.
                builder.imgui.ClearActive();
            }
        };

        struct RemoveButton {
            Rect r;
            imgui::Id id;
            u8 dest_index;
        };
        Optional<RemoveButton> remove_button {};

        if (auto const rel_r = BoxRect(builder, destination_box)) {
            auto const r = builder.imgui.RegisterAndConvertRect(*rel_r);
            builder.imgui.RegisterRectForMouseTracking(r, false);

            if (macro_index == 0 && dests.Size()) {
                auto const num_dests = (f32)dests.Size();
                builder.imgui.RegisterNamedRect(
                    "macros.first-destinations"_s,
                    {.xywh {r.x,
                            r.y,
                            (num_dests * dest_knob_size_px) + ((num_dests - 1) * dest_knob_gap_x_px),
                            dest_knob_size_px}});
            }

            for (auto const dest_knob_index : Range(CheckedCast<u8>(dests.Size()))) {
                auto& dest = dests.items[dest_knob_index];

                auto const knob_r = Rect {
                    .x = r.x + (dest_knob_index * (dest_knob_size_px + dest_knob_gap_x_px)),
                    .y = r.y,
                    .w = dest_knob_size_px,
                    .h = dest_knob_size_px,
                };

                builder.imgui.PushId(dest_knob_index);
                DEFER { builder.imgui.PopId(); };
                auto const imgui_id = builder.imgui.MakeId("destination-knob"_s);
                auto const dest_inactive_reason = ParamInactiveReason(activity_context, *dest.param_index);

                if (builder.imgui.WasJustActivated(imgui_id, MouseButton::Left))
                    BeginUndoableStep(g.engine, "Macro destination amount"_s);
                if (builder.imgui.WasJustDeactivated(imgui_id, MouseButton::Left)) EndUndoableStep(g.engine);

                Optional<f32> new_dest_value {};
                Optional<imgui::TextInputResult> dest_text_input_result {};
                {
                    auto norm_value = MapTo01(dest.value, -1, 1);
                    auto const dragger_result = builder.imgui.DraggerBehaviour({
                        .rect_in_window_coords = knob_r,
                        .id = imgui_id,
                        .text = Format(builder.arena, "{.0}%", dest.ProjectedValue() * 100),
                        .min = 0,
                        .max = 1,
                        .value = norm_value,
                        .default_value = MapTo01(0, -1, 1),
                        .text_input_button_cfg =
                            {
                                .mouse_button = MouseButton::Left,
                                .event = MouseButtonEvent::DoubleClick,
                            },
                        .text_input_cfg =
                            {
                                .chars_decimal = true,
                                .centre_align = true,
                                .escape_unfocuses = true,
                                .select_all_when_opening = true,
                            },
                        .slider_cfg =
                            {
                                .sensitivity = 400,
                                .slower_with_shift = true,
                                .default_on_modifer = true,
                            },
                    });

                    if (dragger_result.value_changed) new_dest_value = MapFrom01(norm_value, -1, 1);
                    if (dragger_result.new_string_value) {
                        if (auto const parsed = ParseFloat(*dragger_result.new_string_value))
                            new_dest_value =
                                MacroDestination::ValueFromProjected(Clamp<f32>((f32)*parsed / 100, -1, 1));
                    }
                    dest_text_input_result = dragger_result.text_input_result;
                }

                if (new_dest_value) {
                    dest.value = *new_dest_value;
                    MacroDestinationValueChanged(g.engine.processor,
                                                 {
                                                     .value = dest.value,
                                                     .macro_index = macro_index,
                                                     .destination_index = dest_knob_index,
                                                 });
                }

                auto const set_dest_value = [&](f32 value, String undo_name) {
                    dest.value = value;
                    MacroDestinationValueChanged(g.engine.processor,
                                                 {
                                                     .value = dest.value,
                                                     .macro_index = macro_index,
                                                     .destination_index = dest_knob_index,
                                                 });
                    RecordUndoableStep(g.engine, undo_name);
                };

                DoRightClickMenu(
                    g,
                    {
                        .button_id = imgui_id,
                        .popup_id = builder.imgui.MakeId("dest-knob-menu"_s),
                        .interaction_r = knob_r,
                        .do_menu_items =
                            [&](Box root) {
                                StateSnapshotSection const target_section {MacroDestinationSection {
                                    .macro_index = macro_index,
                                    .destination_index = dest_knob_index,
                                }};

                                if (MenuItem(builder,
                                             root,
                                             {
                                                 .text = "Copy Value"_s,
                                                 .tooltip = "Copy this destination's amount"_s,
                                                 .no_icon_gap = true,
                                             })
                                        .button_fired) {
                                    CopySectionToClipboard(g, target_section);
                                }

                                auto const can_paste = g.snapshot_clipboard.HasValue() &&
                                                       g.snapshot_clipboard->section.tag ==
                                                           StateSnapshotSectionKind::MacroDestination;

                                if (MenuItem(
                                        builder,
                                        root,
                                        {
                                            .text = "Paste Value"_s,
                                            .tooltip =
                                                "Overwrite this destination's amount with the copied amount"_s,
                                            .mode = can_paste ? MenuItemOptions::Mode::Active
                                                              : MenuItemOptions::Mode::Disabled,
                                            .no_icon_gap = true,
                                        })
                                        .button_fired &&
                                    can_paste) {
                                    ApplySectionOfState(g.engine,
                                                        g.snapshot_clipboard->snapshot,
                                                        g.snapshot_clipboard->section,
                                                        target_section);
                                }

                                MenuDivider(builder, root);

                                if (MenuItem(builder,
                                             root,
                                             {
                                                 .text = "Enter Value"_s,
                                                 .tooltip = "Type an amount for this destination"_s,
                                                 .no_icon_gap = true,
                                             })
                                        .button_fired) {
                                    g.macros_gui_state.destination_text_editor_to_open =
                                        MacrosGuiState::DestinationTextEditor {
                                            .macro_index = macro_index,
                                            .destination_index = dest_knob_index,
                                        };
                                }
                                if (MenuItem(builder,
                                             root,
                                             {
                                                 .text = "Reset Value"_s,
                                                 .tooltip = "Reset this destination's amount to zero"_s,
                                                 .no_icon_gap = true,
                                             })
                                        .button_fired)
                                    set_dest_value(0, "Reset macro destination amount"_s);
                                if (MenuItem(builder,
                                             root,
                                             {
                                                 .text = "Invert"_s,
                                                 .tooltip = "Flip the sign of this destination's amount"_s,
                                                 .no_icon_gap = true,
                                             })
                                        .button_fired)
                                    set_dest_value(-dest.value, "Invert macro destination amount"_s);

                                MenuDivider(builder, root);

                                auto const is_legacy =
                                    k_param_descriptors[ToInt(*dest.param_index)].flags.legacy;
                                if (MenuItem(
                                        builder,
                                        root,
                                        {
                                            .text = "Edit Range…"_s,
                                            .tooltip = "Set the parameter's value at each end of the macro"_s,
                                            .mode = is_legacy ? MenuItemOptions::Mode::Disabled
                                                              : MenuItemOptions::Mode::Active,
                                            .no_icon_gap = true,
                                        })
                                        .button_fired &&
                                    !is_legacy) {
                                    g.macros_gui_state.range_editor_to_open =
                                        MacrosGuiState::DestinationRangeEditor {
                                            .macro_index = macro_index,
                                            .destination_index = dest_knob_index,
                                        };
                                }
                            },
                    });

                {
                    auto const range_popup_id = builder.imgui.MakeId("dest-range-editor"_s);
                    if (g.builder.IsInputAndRenderPass()) {
                        auto& to_open = g.macros_gui_state.range_editor_to_open;
                        if (to_open && to_open->macro_index == macro_index &&
                            to_open->destination_index == dest_knob_index) {
                            to_open.Clear();
                            builder.imgui.OpenPopupMenu(range_popup_id, imgui_id);
                        }
                    }
                    if (builder.imgui.IsPopupMenuOpen(range_popup_id)) {
                        DoBoxViewport(builder,
                                      {
                                          .run =
                                              [&](GuiBuilder&) {
                                                  DoDestinationRangeEditor(g, macro_index, dest_knob_index);
                                              },
                                          .bounds = knob_r,
                                          .imgui_id = range_popup_id,
                                          .viewport_config = k_dark_popup_menu_viewport,
                                      });
                    }
                }

                if (g.builder.IsInputAndRenderPass()) {
                    auto& to_open = g.macros_gui_state.destination_text_editor_to_open;
                    if (to_open && to_open->macro_index == macro_index &&
                        to_open->destination_index == dest_knob_index) {
                        to_open.Clear();
                        builder.imgui.SetTextInputFocus(
                            imgui_id,
                            Format(builder.arena, "{.0}%", dest.ProjectedValue() * 100),
                            false);
                        builder.imgui.TextInputSelectAll();
                    }
                }

                if (builder.imgui.WasJustMadeHot(imgui_id))
                    GuiIo().out.SetTimedWakeup(SourceLocationHash(), GuiIo().in.current_time + 0.5);

                if (builder.imgui.IsActive(imgui_id, MouseButton::Left) ||
                    (builder.imgui.IsHot(imgui_id) && builder.imgui.SecondsSpentHot() > 0.5)) {
                    g.macros_gui_state.active_destination_knob = MacrosGuiState::DestinationKnob {
                        .dest = dest,
                        .r = knob_r,
                    };
                }

                DrawKnob(builder.imgui,
                         imgui_id,
                         knob_r,
                         MapTo01(dest.value, -1, 1),
                         {
                             .highlight_col = ToU32({.c = Col::Blue}),
                             .line_col = ToU32(
                                 {.c = Col::Blue, .alpha = (u8)(dest_inactive_reason.size ? 105 : 255)}),
                             .greyed_out = dest_inactive_reason.size != 0,
                             .bidirectional = true,
                         });

                if (dest_text_input_result)
                    DrawParameterTextInput(builder.imgui, knob_r, *dest_text_input_result);

                Tooltip(
                    g,
                    imgui_id,
                    knob_r,
                    {
                        .value_popup = FunctionRef<String()> {[&]() -> String {
                            auto const dest_param_index = *dest.param_index;
                            auto const& descriptor = k_param_descriptors[ToInt(dest_param_index)];
                            auto const& params = g.engine.processor.main_params;
                            auto const& macro_dests = g.engine.processor.main_macro_destinations;
                            auto const show_cutoff_in_semitones = ShowCutoffInSemitones(g.prefs);
                            auto const base_value = params.values[ToInt(dest_param_index)];

                            auto const adjusted_with_macro_at = [&](f32 macro_value) {
                                auto values = params.values;
                                values[ToInt(k_macro_params[macro_index])] = macro_value;
                                return AdjustedLinearValue(values, macro_dests, base_value, dest_param_index);
                            };
                            auto const to_string = [&](f32 linear_value) {
                                return descriptor.LinearValueToString(
                                    builder.arena.Alloc<char>(k_max_param_value_string_size),
                                    linear_value,
                                    {.show_cutoff_in_semitones = show_cutoff_in_semitones});
                            };

                            return Format(builder.arena,
                                          "{} ({})\n{.0}%\n{} to {} (now {}){}{}{}",
                                          descriptor.gui_label,
                                          descriptor.ModuleString(" › "_s),
                                          dest.ProjectedValue() * 100,
                                          to_string(adjusted_with_macro_at(0)),
                                          to_string(adjusted_with_macro_at(1)),
                                          to_string(AdjustedLinearValue(params.values,
                                                                        macro_dests,
                                                                        base_value,
                                                                        dest_param_index)),
                                          descriptor.flags.legacy ? "\n(legacy parameter)"_s : ""_s,
                                          dest_inactive_reason.size ? "\nInactive: "_s : ""_s,
                                          dest_inactive_reason);
                        }},
                        .tooltip =
                            "This sets how far the macro moves the parameter it's linked to. At 100% the parameter sweeps up by its whole range as you turn the macro up, and negative amounts sweep it down instead.\n\nRest the cursor here for a moment to find the parameter itself: Floe draws a line to it and scrolls it into view."_s,
                        .tooltip_footer = "Double-click to type an amount. Right-click for more options."_s,
                    });

                if (k_param_descriptors[ToInt(*dest.param_index)].flags.legacy) {
                    auto const badge_size = knob_r.w * 0.55f;
                    Rect const badge_r {
                        .x = knob_r.Right() - (badge_size * 0.85f),
                        .y = knob_r.y - (badge_size * 0.15f),
                        .w = badge_size,
                        .h = badge_size,
                    };

                    auto const badge_imgui_id = builder.imgui.MakeId("legacy-dest-badge"_s);
                    Tooltip(
                        g,
                        badge_imgui_id,
                        badge_r,
                        {
                            .tooltip =
                                "Targets a legacy parameter — kept for DAW automation. Macro modulation will only be audible while the legacy override is active."_s,
                        });

                    builder.imgui.overlay_draw_list->AddCircleFilled(
                        badge_r.Centre(),
                        badge_r.w * 0.5f,
                        ToU32(Col {.c = Col::Background0, .dark_mode = true}));

                    builder.fonts.Push(ToInt(FontType::Icons));
                    DEFER { builder.fonts.Pop(); };
                    builder.imgui.overlay_draw_list->AddTextInRect(
                        badge_r,
                        ToU32({.c = Col::Yellow}),
                        ICON_FA_TRIANGLE_EXCLAMATION,
                        {
                            .justification = TextJustification::Centred,
                            .overflow_type = TextOverflowType::AllowOverflow,
                            .font_scaling = 0.7f,
                        });
                }

                {
                    auto const remove_button_id = builder.imgui.MakeId("remove-destination-button"_s);
                    auto const remove_r = Rect {
                        .x = knob_r.x,
                        .y = knob_r.y + knob_r.h,
                        .w = dest_knob_size_px,
                        .h = dest_knob_size_px * 0.6f,
                    };

                    if (builder.imgui.IsHot(imgui_id) ||
                        (builder.imgui.WasJustMadeUnhot(imgui_id) &&
                         remove_r.Contains(GuiIo().in.cursor_pos)) ||
                        builder.imgui.IsHotOrActive(remove_button_id, MouseButton::Left) ||
                        builder.imgui.WasJustDeactivated(remove_button_id, MouseButton::Left)) {
                        remove_button = RemoveButton {
                            .r = remove_r,
                            .id = remove_button_id,
                            .dest_index = dest_knob_index,
                        };
                    }
                }
            }

            if (!knob.is_active && dests.Size() < k_max_macro_destinations) {
                auto const visual_position = dests.Size();

                auto const knob_r = Rect {
                    .x = r.x + (visual_position * (dest_knob_size_px + dest_knob_gap_x_px)),
                    .y = r.y,
                    .w = dest_knob_size_px,
                    .h = dest_knob_size_px,
                };

                auto const imgui_id = builder.imgui.MakeId("add-destination-button"_s);
                if (macro_index == 0) builder.imgui.RegisterNamedRect("macros.first-add-button"_s, knob_r);

                Tooltip(
                    g,
                    imgui_id,
                    knob_r,
                    {
                        .tooltip =
                            "Click to link another parameter to this macro. Floe marks every parameter you can choose with a plus icon; click one to connect it, or press Escape to cancel.\n\nA macro can control up to six parameters at once."_s,
                    });

                if (builder.imgui.ButtonBehaviour(knob_r,
                                                  imgui_id,
                                                  {
                                                      .mouse_button = MouseButton::Left,
                                                      .event = MouseButtonEvent::Up,
                                                  })) {
                    auto& mode = g.macros_gui_state.macro_destination_select_mode;
                    if (!mode || *mode != macro_index)
                        mode = macro_index;
                    else
                        mode.Clear();
                }

                builder.fonts.Push(ToInt(FontType::Icons));
                DEFER { builder.fonts.Pop(); };

                builder.imgui.draw_list->AddTextInRect(
                    knob_r,
                    ({
                        u32 c = ToU32({.c = Col::Blue});
                        if (g.macros_gui_state.macro_destination_select_mode) {
                            if (*g.macros_gui_state.macro_destination_select_mode == macro_index)
                                c = ChangeBrightness(c, 1.3f);
                            else
                                c = ChangeAlpha(c, 0.6f);
                        }
                        if (builder.imgui.IsHotOrActive(imgui_id, MouseButton::Left))
                            c = ChangeBrightness(c, 1.3f);
                        c;
                    }),
                    ICON_FA_CIRCLE_PLUS,
                    {
                        .justification = TextJustification::Centred,
                        .overflow_type = TextOverflowType::AllowOverflow,
                        .font_scaling = 0.9f,
                    });

                if (g.macros_gui_state.hot_destination_param &&
                    g.macros_gui_state.macro_destination_select_mode == macro_index) {
                    auto const hot_param = *g.macros_gui_state.hot_destination_param;
                    AppendOrDrop(
                        g.macros_gui_state.draw_overlays,
                        [hot_param, p2 = knob_r.Centre(), macro_param = param_index](GuiState& g) {
                            DrawLinkLine(g, hot_param.r.Centre(), p2);

                            auto const custom_macro_name =
                                g.engine.macro_names[*g.macros_gui_state.macro_destination_select_mode];

                            AllocatingWriter text {g.scratch_arena};
                            FormatAppend(text,
                                         "Connect {} to {}"_s,
                                         k_param_descriptors[ToInt(hot_param.param_index)].gui_label,
                                         custom_macro_name);
                            if (auto const default_macro_name =
                                    k_param_descriptors[ToInt(macro_param)].gui_label;
                                custom_macro_name != default_macro_name)
                                FormatAppend(text, " ({})", default_macro_name);

                            auto const window_r = g.imgui.ViewportRectToWindowRect(hot_param.r);

                            DrawOverlayTooltipForRect(g.imgui,
                                                      g.fonts,
                                                      {
                                                          .r = window_r,
                                                          .avoid_r = window_r,
                                                          .placement = TooltipPlacement::BelowThenAbove,
                                                          .value_popup = text.WrittenString(),
                                                          .value_popup_opacity = 1,
                                                      });
                        });
                }
            }
        }

        auto const name_input = DoBox(
            builder,
            container,
            {
                .size = {100, k_font_body_size + 6},
                .tooltip =
                    "Rename the macro to say what it does in this preset, such as Brightness or Swell. The name is saved with the preset and labels the macro knob everywhere it appears."_s,
            });

        if (auto const r = BoxRect(builder, name_input)) {
            auto const window_r = builder.imgui.RegisterAndConvertRect(*r);
            if (macro_index == 0) builder.imgui.RegisterNamedRect("macros.first-name"_s, window_r);
            auto const result = builder.imgui.TextInputBehaviour({
                .rect_in_window_coords = window_r,
                .id = name_input.imgui_id,
                .text = g.engine.macro_names[macro_index],
                .input_cfg =
                    {
                        .x_padding = WwToPixels(k_text_input_x_padding),
                        .centre_align = false,
                        .escape_unfocuses = true,
                        .select_all_when_opening = true,
                        .multiline = false,
                    },
                .button_cfg =
                    {
                        .mouse_button = MouseButton::Left,
                        .event = MouseButtonEvent::Down,
                    },
            });

            bool const focused = builder.imgui.TextInputHasFocus(name_input.imgui_id);
            bool const hot = builder.imgui.IsHot(name_input.imgui_id);
            auto const rounding = WwToPixels(k_corner_rounding);

            if (focused) {
                builder.imgui.draw_list->AddRectFilled(window_r,
                                                       ToU32({.c = Col::Background2, .dark_mode = true}),
                                                       rounding);
            }

            auto const border_col = focused ? Col {.c = Col::Overlay2, .dark_mode = true}
                                    : hot   ? Col {.c = Col::Overlay1, .dark_mode = true}
                                            : Col {.c = Col::Surface1, .dark_mode = true};
            builder.imgui.draw_list->AddRect(window_r, ToU32(border_col), rounding);

            DrawTextInput(builder.imgui,
                          result,
                          {
                              .text_col = k_dark_text_col,
                              .cursor_col = k_dark_text_col,
                              .selection_col = {.c = Col::Highlight, .alpha = 128},
                          });

            if (result.enter_pressed || result.buffer_changed)
                AssignTruncating(g.engine.macro_names[macro_index], result.text);

            if (g.imgui.TextInputJustUnfocused(name_input.imgui_id))
                RecordUndoableStep(g.engine, "Macro rename");
        }

        if (remove_button) {
            auto const r = remove_button->r;

            Tooltip(
                g,
                remove_button->id,
                r,
                {
                    .tooltip =
                        "Unlinks this parameter from the macro. The parameter keeps its own setting — it just stops following the macro."_s,
                });

            if (builder.imgui.ButtonBehaviour(remove_button->r,
                                              remove_button->id,
                                              {
                                                  .mouse_button = MouseButton::Left,
                                                  .event = MouseButtonEvent::Up,
                                              })) {
                remove_destination_index = remove_button->dest_index;
            }

            // Draw a dark circle with a circle-minus icon inside it.
            g.fonts.Push(ToInt(FontType::Icons));
            DEFER { g.fonts.Pop(); };
            g.builder.imgui.overlay_draw_list->AddCircleFilled(
                r.Centre(),
                r.w * 0.5f,
                ToU32(Col {.c = Col::Background0, .dark_mode = true}));
            g.builder.imgui.overlay_draw_list->AddTextInRect(
                r,
                ({
                    u32 c = ToU32({.c = Col::Red});
                    if (builder.imgui.IsHot(remove_button->id)) c = ChangeBrightness(c, 1.3f);
                    c;
                }),
                ICON_FA_CIRCLE_MINUS,
                {
                    .justification = TextJustification::Centred,
                    .overflow_type = TextOverflowType::AllowOverflow,
                    .font_scaling = 0.9f,
                });
        }
    }

    // One empty macro at a time: the revealed one has to be given a destination before another is offered.
    if (next_hidden_macro && !g.macros_gui_state.revealed_empty_macro) {
        auto const add_macro_button = DoBox(
            builder,
            macro_box,
            {
                .padding = {.lr = 6, .tb = 4},
                .gap = 4,
                .direction = Direction::Row,
                .cross_align = CrossAlign::Middle,
                .button = true,
                .tooltip =
                    "Bring another macro into use: click, then choose the first parameter for it to control.\n\nThere are sixteen macros. Those after the first four only appear once they control something."_s,
            });
        auto const colours = Colours {ColSet {
            .base = k_dark_text_dimmed_col,
            .hot = k_dark_text_col,
            .active = k_dark_text_col,
        }};
        DoBox(builder,
              add_macro_button,
              {
                  .text = ICON_FA_PLUS ""_s,
                  .font = FontType::Icons,
                  .font_size = k_font_icons_size * 0.7f,
                  .text_colour = colours,
              });
        DoBox(builder,
              add_macro_button,
              {
                  .text = "Macro"_s,
                  .text_colour = colours,
              });

        if (add_macro_button.button_fired) {
            g.macros_gui_state.revealed_empty_macro = next_hidden_macro;
            g.macros_gui_state.scroll_to_revealed_macro = true;
            g.macros_gui_state.macro_destination_select_mode = next_hidden_macro;
        }
    }
}

void DoMacrosEditGui(GuiState& g, Box const& bounds) {
    if (g.macros_gui_state.revealed_empty_macro &&
        g.engine.processor.main_macro_destinations[*g.macros_gui_state.revealed_empty_macro].Size() != 0)
        g.macros_gui_state.revealed_empty_macro.Clear();

    DoBoxViewport(g.builder,
                  {
                      .run = [&g](GuiBuilder&) { DoMacrosEditContents(g); },
                      .bounds = bounds,
                      .imgui_id = g.imgui.MakeId("macros-edit"),
                      .viewport_config = ({
                          auto cfg = k_dark_modal_subviewport;
                          cfg.scrollbar_visibility = {imgui::ViewportScrollbarVisibility::Auto,
                                                      imgui::ViewportScrollbarVisibility::Never};
                          cfg;
                      }),
                      .debug_name = "macros-edit",
                  });
}

// Must be the last call to register hotness (SetHot) on this rect, so that the macro destination
// button takes priority when in destination select mode.
void OverlayMacroDestinationRegion(GuiState& g, Rect window_r, ParamIndex param_index) {
    if (k_param_descriptors[ToInt(param_index)].module_parts[0] == ParameterModule::Macro) return;

    auto const active_dest_knob_linked =
        g.macros_gui_state.active_destination_knob &&
        g.macros_gui_state.active_destination_knob->dest.param_index == param_index;

    if (!g.macros_gui_state.macro_destination_select_mode) {
        if (active_dest_knob_linked) {
            AppendOrDrop(g.macros_gui_state.draw_overlays,
                         [p1 = window_r.Centre(),
                          p2 = g.macros_gui_state.active_destination_knob->r.Centre()](GuiState& g) {
                             DrawLinkLine(g, p1, p2);
                         });

            g.imgui.ScrollViewportToShowRectangle(g.imgui.WindowRectToViewportRect(window_r));
        }

        return;
    }

    auto const imgui_id = (imgui::Id)(SourceLocationHash() + g.imgui.MakeId((usize)param_index));

    // Behaviour.
    {
        if (g.imgui.ButtonBehaviour(window_r,
                                    imgui_id,
                                    {
                                        .mouse_button = MouseButton::Left,
                                        .event = MouseButtonEvent::Up,
                                    })) {
            AppendMacroDestination(g.engine.processor,
                                   {
                                       .param = param_index,
                                       .macro_index = *g.macros_gui_state.macro_destination_select_mode,
                                   });
            RecordUndoableStep(g.engine, "Add macro destination"_s);
            g.macros_gui_state.macro_destination_select_mode.Clear();
        }

        if (g.imgui.IsHot(imgui_id)) {
            g.macros_gui_state.hot_destination_param = MacrosGuiState::HotDestinationParam {
                .r = window_r,
                .param_index = param_index,
            };
        }
    }

    // Draw.
    {
        auto const clip_rect = Last(g.imgui.draw_list->clip_rect_stack);
        g.imgui.overlay_draw_list->PushClipRect(clip_rect.xy, clip_rect.zw);
        DEFER { g.imgui.overlay_draw_list->PopClipRect(); };

        g.fonts.Push(ToInt(FontType::Icons));
        DEFER { g.fonts.Pop(); };

        g.imgui.overlay_draw_list->AddCircleFilled(window_r.Centre(),
                                                   g.fonts.Current()->font_size * 0.4f,
                                                   ToU32(Col {.c = Col::Background0, .dark_mode = true}));

        g.imgui.overlay_draw_list->AddTextInRect(window_r,
                                                 g.imgui.IsHotOrActive(imgui_id, MouseButton::Left)
                                                     ? ChangeBrightness(ToU32({.c = Col::Blue}), 1.3f)
                                                     : ToU32({.c = Col::Blue}),
                                                 ICON_FA_CIRCLE_PLUS,
                                                 {
                                                     .justification = TextJustification::Centred,
                                                     .overflow_type = TextOverflowType::AllowOverflow,
                                                     .font_scaling = 0.9f,
                                                 });
    }
}

void MacroGuiBeginFrame(GuiState& g) {
    g.macros_gui_state.hot_destination_param.Clear();
    Clear(g.macros_gui_state.draw_overlays);
    g.macros_gui_state.macro_audition_request.Clear();
}

void MacroGuiEndFrame(GuiState& g) {
    for (auto const& draw_overlay : g.macros_gui_state.draw_overlays)
        draw_overlay(g);

    SetMacroAudition(g.engine.processor, g.macros_gui_state.macro_audition_request);

    // Check if we should exit macro destination select mode.
    if (g.macros_gui_state.macro_destination_select_mode) {
        GuiIo().out.wants.keyboard_keys.Set(ToInt(KeyCode::Escape));
        auto const& left_mouse = GuiIo().in.Mouse(MouseButton::Left);
        if ((left_mouse.presses.size && !g.imgui.AnItemIsHot()) ||
            GuiIo().in.Key(KeyCode::Escape).presses.size || g.imgui.IsAnyPopupMenuOpen()) {
            g.macros_gui_state.macro_destination_select_mode.Clear();
        }
    }
}
