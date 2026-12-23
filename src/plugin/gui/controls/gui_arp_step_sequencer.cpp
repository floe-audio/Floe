// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_arp_step_sequencer.hpp"

#include <IconsFontAwesome6.h>

#include "shared/audio/audio_utils.hpp"
#include "shared/descriptors/constants.hpp"

#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/elements/gui_modal.hpp"
#include "gui/elements/gui_param_elements.hpp"
#include "gui/elements/gui_popup_menu.hpp"

// ArpStep is a small atomic; user edits are Load/modify/Store so we don't lose neighbouring fields.
static void ModifyStep(ArpeggiatorState& s, u32 i, auto&& mutate) {
    auto step = s.steps[i].Load(LoadMemoryOrder::Relaxed);
    mutate(step);
    s.steps[i].Store(step, StoreMemoryOrder::Relaxed);
}

ArpStepSequencerAreas DoArpStepSequencer(GuiState& g,
                                         ArpeggiatorState& arp_state,
                                         Rect rect,
                                         ArpGuiSnapshot const& snapshot,
                                         u32 playing_step,
                                         bool& show_all) {
    auto& imgui = g.imgui;

    imgui.PushId((uintptr)&arp_state);
    DEFER { imgui.PopId(); };

    auto const& edit = snapshot.edit;
    auto const active_steps = snapshot.length;
    auto const arp_type = snapshot.type;

    // Global "dim" for visuals. True when the arp is off so step controls read as inactive.
    auto const dim = [&](u32 col) -> u32 { return snapshot.on ? col : ChangeAlpha(col, 0.4f); };

    auto const uses_fractional_velocity =
        g.engine.processor.uses_fractional_velocity_values.Load(LoadMemoryOrder::Relaxed);
    auto const velocity_string = [&](f32 velocity_01) -> String {
        return uses_fractional_velocity
                   ? Format(g.scratch_arena, "{.1}%", velocity_01 * 100.0f)
                   : Format(g.scratch_arena, "{}", 1 + RoundPositiveFloat(velocity_01 * 126.0f));
    };

    // Background drawn on the parent viewport, so corner rounding covers the whole widget.
    DrawGraphBackground(imgui, rect);

    constexpr f32 k_gap = 2.0f;
    auto const k_default_visible_steps =
        snapshot.activation == ArpGuiSnapshot::Activation::ForcedBySlicing ? 16u : 12u;
    bool const needs_show_all = active_steps > k_default_visible_steps;
    if (!needs_show_all) show_all = false;

    // The row names sit in a gutter beside the steps, so they stay put while the steps scroll.
    auto const gutter_width = WwToPixels(30.0f);
    Rect const steps_rect {.x = rect.x + gutter_width, .y = rect.y, .w = rect.w - gutter_width, .h = rect.h};

    auto const step_width = show_all ? (steps_rect.w - (k_gap * ((f32)active_steps - 1))) / (f32)active_steps
                                     : (steps_rect.w - (k_gap * ((f32)k_default_visible_steps - 1))) /
                                           (f32)k_default_visible_steps;
    auto const step_stride = step_width + k_gap;

    auto const tie_root = [&](u32 step_index) {
        while (step_index > 0 && snapshot.StepAt(step_index).tie)
            --step_index;
        return step_index;
    };
    auto const num_steps_tied_after = [&](u32 root_step_index) {
        u32 num_tied = 0;
        for (auto step_index = root_step_index + 1; step_index < active_steps; ++step_index) {
            if (!snapshot.StepAt(step_index).tie) break;
            ++num_tied;
        }
        return num_tied;
    };
    auto const tie_chain_width = [&](u32 root_step_index) {
        return step_width + ((f32)num_steps_tied_after(root_step_index) * step_stride);
    };

    // Open a horizontally scrolling viewport. Steps beyond those that fit in `rect.w` overflow and scroll.
    imgui.BeginViewport(
        {
            .positioning = imgui::ViewportPositioning::WindowAbsolute,
            .draw_scrollbars = DrawGlassScrollbars,
            .scrollbar_width = WwToPixels(8.0f),
            .scroll_line_size = step_stride,
            .scroll_button_size = WwToPixels(6.0f),
            .scrollbar_visibility = {show_all ? imgui::ViewportScrollbarVisibility::Never
                                              : imgui::ViewportScrollbarVisibility::Auto,
                                     imgui::ViewportScrollbarVisibility::Never},
        },
        steps_rect,
        "arp-steps");

    auto& draw_list = *imgui.draw_list;

    auto const label_pad = WwToPixels(2.0f);
    auto const row_height = WwToPixels(10.0f) + (label_pad * 2);
    auto const gate_control_height = WwToPixels(12.0f);
    auto const content_h = imgui.CurrentVpHeight();

    f32 bar_area_height;
    if (show_all) {
        bar_area_height = content_h - row_height;
    } else {
        constexpr f32 k_row_gap = 1;
        u32 num_footer_rows = 1;
        if (edit.step_note) num_footer_rows++;
        if (edit.step_tie) num_footer_rows++;
        auto const footer_rows_height = row_height * (f32)num_footer_rows;
        auto const num_gaps = num_footer_rows + 1;
        auto const footer_height =
            footer_rows_height + gate_control_height + (label_pad * 2) + (k_row_gap * (f32)num_gaps);
        bar_area_height = content_h - footer_height;
    }

    auto const total_content_w = (step_stride * (f32)active_steps) - k_gap;

    // Auto-scroll to keep the currently playing/recording step in view. While recording, audio updates
    // current_step_for_gui together with its internal current_step (see ProcessLayerChanges).
    {
        auto const current_step = arp_state.recording.Load(LoadMemoryOrder::Relaxed)
                                      ? arp_state.current_step_for_gui.Load(LoadMemoryOrder::Relaxed)
                                      : playing_step;
        if (current_step < active_steps)
            imgui.ScrollViewportToShowRectangle(
                {.x = (f32)current_step * step_stride, .y = 0, .w = step_width, .h = content_h});
    }

    // Left-click drag sets velocity (walks back to root for tied steps). The registration here also
    // tells the viewport about the full content width so it can show a scrollbar when needed.
    auto const bar_rect =
        imgui.RegisterAndConvertRect(Rect {.x = 0, .y = 0, .w = total_content_w, .h = bar_area_height});
    auto const bar_id = imgui.MakeId(SourceLocationHash());

    // Per-step popup ids for the right-click step context menu. XORed from bar_id + a fixed salt so
    // the right-click handler and the per-step render loop agree on the id without any PushId dance.
    auto const step_popup_id_for = [&](u32 step) -> imgui::Id {
        return bar_id ^ SourceLocationHash() ^ (imgui::Id)step;
    };

    // Right-click anywhere on the bar strip opens a per-step context menu.
    if (imgui.ButtonBehaviour(bar_rect,
                              bar_id,
                              {
                                  .mouse_button = MouseButton::Right,
                                  .event = MouseButtonEvent::Up,
                              })) {
        auto const& io = GuiIo().in;
        auto const clicked_step =
            (u32)Clamp((io.cursor_pos.x - bar_rect.x) / step_stride, 0.0f, (f32)active_steps - 1.0f);
        imgui.OpenPopupMenu(step_popup_id_for(clicked_step), bar_id);
    }

    // Velocity drag + tooltip. Always interactive — edit.step_velocity only controls visual dimming
    // via anything_editable, not interactivity.
    {
        auto const& io = GuiIo().in;
        auto const pos_to_step = [&](f32 x) {
            return Clamp((x - bar_rect.x) / step_stride, 0.0f, (f32)active_steps - 1.0f);
        };

        // fired captures the mouse-down on the same frame; IsActive only goes true the frame after.
        auto const fired = imgui.ButtonBehaviour(bar_rect,
                                                 bar_id,
                                                 {
                                                     .mouse_button = MouseButton::Left,
                                                     .event = MouseButtonEvent::Down,
                                                 });

        if (fired) BeginUndoableStep(g.engine, "Arp step velocity"_s);
        if (imgui.WasJustDeactivated(bar_id, MouseButton::Left)) EndUndoableStep(g.engine);

        if (fired || imgui.IsActive(bar_id, MouseButton::Left)) {
            // Holding the modifier resets rather than following the cursor, so you can also sweep it
            // across a range of steps to reset them all.
            auto const y_to_vel = [&](f32 y) {
                if (io.modifiers.Get(ModifierKey::Modifier)) return ArpStep {}.Velocity01();
                return Clamp(1.0f - ((y - bar_rect.y) / bar_area_height), 0.0f, 1.0f);
            };
            auto const set_vel_at = [&](u32 step_index, f32 vel) {
                ModifyStep(arp_state, tie_root(step_index), [vel](ArpStep& s) {
                    s.velocity = ArpStep::From01(vel);
                });
            };

            auto const curr_sf = pos_to_step(io.cursor_pos.x);

            if (fired) {
                set_vel_at((u32)curr_sf, y_to_vel(io.cursor_pos.y));
            } else {
                auto const prev_sf = pos_to_step(io.cursor_pos_prev.x);
                auto const lo_sf = Min(prev_sf, curr_sf);
                auto const hi_sf = Max(prev_sf, curr_sf);
                auto const lo_y = (prev_sf <= curr_sf) ? io.cursor_pos_prev.y : io.cursor_pos.y;
                auto const hi_y = (prev_sf <= curr_sf) ? io.cursor_pos.y : io.cursor_pos_prev.y;
                auto const lo = (u32)lo_sf;
                auto const hi = (u32)hi_sf;
                auto const span = hi_sf - lo_sf;

                for (u32 s = lo; s <= hi; ++s) {
                    auto const t = span > 0.0f ? Clamp(((f32)s - lo_sf) / span, 0.0f, 1.0f) : 1.0f;
                    set_vel_at(s, y_to_vel(lo_y + (t * (hi_y - lo_y))));
                }
            }
        }

        // Value readout for the step under the cursor. Read live from arp_state so a drag doesn't lag a
        // frame behind.
        auto const cursor_step = tie_root((u32)pos_to_step(io.cursor_pos.x));
        auto const cursor_step_rect = imgui.ViewportRectToWindowRect({
            .x = (f32)cursor_step * step_stride,
            .y = 0,
            .w = step_width,
            .h = bar_area_height,
        });

        Tooltip(
            g,
            bar_id,
            cursor_step_rect,
            {
                .value_popup = FunctionRef<String()> {[&]() -> String {
                    return Format(
                        g.scratch_arena,
                        "Step {} velocity: {}",
                        cursor_step + 1,
                        velocity_string(
                            arp_state.steps[cursor_step].Load(LoadMemoryOrder::Relaxed).Velocity01()));
                }},
                .tooltip =
                    "The height of each bar is that step's velocity. How velocity translates to volume is shaped by the curve on the CONFIG tab. In Played Notes mode, how hard you play the note that triggers the sequence (typically MIDI velocity) also scales the step velocities — at the softest playing (e.g. MIDI velocity 1) the step velocities are 50% as intense, while at the hardest (velocity 127) they reach their full intensity.\n\nTip: drag sideways across the bars to draw in a whole pattern in one go."_s,
                .tooltip_footer = "Click and drag to set. " MODIFIER_KEY_NAME
                                  "-click to reset. Right-click for more options."_s,
                .avoid_r = rect,
            });
    }

    // Right-click context menu for step draggers (note and gate). Must be called while the dragger's
    // PushId scope is active so MakeId(SourceLocationHash()) gives a unique popup id per step/control.
    auto const do_step_dragger_context_menu = [&](imgui::Id dragger_id,
                                                  Rect dragger_rect,
                                                  String display_text,
                                                  String reset_tooltip,
                                                  String reset_all_tooltip,
                                                  auto&& on_reset,
                                                  auto&& on_apply_to_all,
                                                  auto&& on_reset_all) {
        auto const popup_id = imgui.MakeId(SourceLocationHash());

        DoRightClickMenu(g,
                         {
                             .button_id = dragger_id,
                             .popup_id = popup_id,
                             .interaction_r = dragger_rect,
                             .do_menu_items =
                                 [&](Box root) {
                                     if (MenuItem(g.builder,
                                                  root,
                                                  {
                                                      .text = "Enter Value"_s,
                                                      .tooltip = "Open a text input to enter a value"_s,
                                                      .no_icon_gap = true,
                                                  })
                                             .button_fired)
                                         imgui.SetTextInputFocus(dragger_id, display_text, false);

                                     if (MenuItem(g.builder,
                                                  root,
                                                  {
                                                      .text = "Reset Value to Default"_s,
                                                      .tooltip = reset_tooltip,
                                                      .no_icon_gap = true,
                                                  })
                                             .button_fired)
                                         on_reset();

                                     MenuDivider(g.builder, root);

                                     if (MenuItem(g.builder,
                                                  root,
                                                  {
                                                      .text = "Apply to All Steps"_s,
                                                      .tooltip = "Set every other step to this same value"_s,
                                                      .no_icon_gap = true,
                                                  })
                                             .button_fired)
                                         on_apply_to_all();

                                     if (MenuItem(g.builder,
                                                  root,
                                                  {
                                                      .text = "Reset All Steps to Default"_s,
                                                      .tooltip = reset_all_tooltip,
                                                      .no_icon_gap = true,
                                                  })
                                             .button_fired)
                                         on_reset_all();
                                 },
                         });
    };

    auto const is_recording = arp_state.recording.Load(LoadMemoryOrder::Relaxed);
    auto const recording_step =
        is_recording ? arp_state.current_step_for_gui.Load(LoadMemoryOrder::Relaxed) : k_arp_max_steps;
    auto const lit_root_step =
        (!is_recording && playing_step < active_steps) ? tie_root(playing_step) : k_arp_max_steps;

    // Everything that sits behind the bars. A tie chain gets a single lane spanning it, covering the gaps
    // between its steps so that it reads as continuous.
    {
        for (auto const step_index : Range(active_steps)) {
            auto const step = snapshot.StepAt(step_index);
            if (step.tie && step_index > 0) continue;
            auto const in_alternate_group_of_four = ((step_index / 4) % 2) == 1;
            draw_list.AddRectFilled(imgui.ViewportRectToWindowRect({
                                        .x = (f32)step_index * step_stride,
                                        .y = 0,
                                        .w = tie_chain_width(step_index),
                                        .h = bar_area_height,
                                    }),
                                    dim(WebHex(0x000000,
                                               !step.on                     ? 15
                                               : in_alternate_group_of_four ? 60
                                                                            : k_graph_shade_col.alpha)));
        }

        // Steps beyond the sequence's length, so that it's clear where it ends.
        if (!show_all) {
            for (auto const step_index : Range(k_default_visible_steps)) {
                if (step_index < active_steps) continue;
                auto const x_vp = (f32)step_index * step_stride;
                draw_list.AddRectFilled(imgui.ViewportRectToWindowRect({
                                            .x = x_vp,
                                            .y = 0,
                                            .w = step_width,
                                            .h = bar_area_height,
                                        }),
                                        dim(WebHex(0x000000, 15)));
                draw_list.AddTextInRect(imgui.ViewportRectToWindowRect({
                                            .x = x_vp,
                                            .y = bar_area_height + 1,
                                            .w = step_width,
                                            .h = row_height + label_pad,
                                        }),
                                        dim(WithAlphaU8(ToU32(k_glass_text_dimmed_col), 50)),
                                        Format(g.scratch_arena, "{}", step_index + 1),
                                        {
                                            .justification = TextJustification::Centred,
                                            .font_scaling = 0.85f,
                                        });
            }
        }

        for (auto const height_01 : Array {0.25f, 0.5f, 0.75f}) {
            auto const grid_col = ToU32(k_graph_grid_col);
            draw_list.AddHorizontalLine(bar_rect.x,
                                        bar_rect.Right(),
                                        bar_rect.y + Round(bar_area_height * height_01),
                                        dim(height_01 == 0.5f ? grid_col : ChangeAlpha(grid_col, 0.55f)),
                                        HairlineThickness());
        }

        auto const highlighted_step = is_recording ? recording_step : playing_step;
        if (highlighted_step < active_steps)
            draw_list.AddRectFilled(
                imgui.ViewportRectToWindowRect({
                    .x = (f32)highlighted_step * step_stride,
                    .y = 0,
                    .w = step_width,
                    .h = bar_area_height,
                }),
                dim(is_recording ? ToU32(Col {.c = Col::Coral, .alpha = 40}) : WebHex(0xffffff, 18)));
    }

    u32 last_overview_label = 0;
    for (u32 i = 0; i < k_arp_max_steps; ++i) {
        if (i >= active_steps) continue;

        auto const x_vp = (f32)i * step_stride;
        auto const step = snapshot.StepAt(i);
        auto const recording = i == recording_step;
        auto const step_off = !step.on;
        auto const is_tied = step.tie && i > 0;
        auto const lit = i == lit_root_step && !step_off;

        // Velocity is read from the bar's cap; the playing step's bar lights up. A tie chain shares one bar.
        if (!is_tied) {
            auto const bar_height = step.Velocity01() * bar_area_height;
            auto const bar_r = imgui.ViewportRectToWindowRect({
                .x = x_vp,
                .y = bar_area_height - bar_height,
                .w = tie_chain_width(i) * step.Gate01(),
                .h = bar_height,
            });
            auto const cap_thickness = Max(1.0f, Round(WwToPixels(1.5f)));
            Rect const cap_r {
                .x = bar_r.x,
                .y = Min(bar_r.y, bar_r.Bottom() - cap_thickness),
                .w = bar_r.w,
                .h = cap_thickness,
            };

            struct BarColours {
                u32 top;
                u32 bottom;
                u32 cap;
                u32 glow;
            };
            auto const colours = ({
                BarColours c;
                if (step_off)
                    c = {WebHex(0xffffff, 28), WebHex(0xffffff, 13), WebHex(0xffffff, 76), 0};
                else if (lit)
                    c = {
                        ToU32(Col {.c = Col::Highlight100, .alpha = 245}),
                        ToU32(Col {.c = Col::Highlight200, .alpha = 184}),
                        ToU32(Col {.c = Col::Highlight50}),
                        ToU32(Col {.c = Col::Highlight200, .alpha = 128}),
                    };
                else
                    c = {
                        WithAlphaU8(ToU32(k_graph_highlight_col), 148),
                        WithAlphaU8(ToU32(k_graph_highlight_col), 66),
                        ToU32(k_graph_highlight_col),
                        WithAlphaU8(ToU32(k_graph_highlight_col), 76),
                    };
                c;
            });

            if (bar_r.h > 0)
                draw_list.AddRectFilled(bar_r,
                                        Brush::Vertical(bar_r, {dim(colours.top), dim(colours.bottom)}));
            if (colours.glow) draw_list.AddGlowRect(cap_r, dim(colours.glow), WwToPixels(lit ? 6.0f : 4.0f));
            draw_list.AddRectFilled(cap_r, dim(colours.cap));
        }

        // Per-step right-click context menu (opened from the global bar right-click handler above).
        {
            auto const step_popup_id = step_popup_id_for(i);
            if (imgui.IsPopupMenuOpen(step_popup_id)) {
                auto const step_window_rect = imgui.ViewportRectToWindowRect({
                    .x = x_vp,
                    .y = 0,
                    .w = step_width,
                    .h = bar_area_height,
                });
                DoBoxViewport(
                    g.builder,
                    {
                        .run =
                            [&](GuiBuilder&) {
                                auto const root = DoBox(g.builder,
                                                        {
                                                            .direction = Direction::Column,
                                                        });

                                MenuItem(g.builder,
                                         root,
                                         {
                                             .text = Format(g.scratch_arena, "Step {}", i + 1),
                                             .mode = MenuItemOptions::Mode::Disabled,
                                             .no_icon_gap = true,
                                         });

                                if (MenuItem(g.builder,
                                             root,
                                             {
                                                 .text = "Reset Step"_s,
                                                 .tooltip = "Reset all values of this step to defaults"_s,
                                                 .no_icon_gap = true,
                                             })
                                        .button_fired) {
                                    ModifyStep(arp_state, i, [](ArpStep& s) { s = {}; });
                                    RecordUndoableStep(g.engine, "Reset arp step"_s);
                                }

                                if (MenuItem(
                                        g.builder,
                                        root,
                                        {
                                            .text = "Apply Step to All Steps"_s,
                                            .tooltip =
                                                "Copy every value of this step to all other steps (except tie)"_s,
                                            .no_icon_gap = true,
                                        })
                                        .button_fired) {
                                    auto const this_step = snapshot.StepAt(i);
                                    for (u32 j = 0; j < active_steps; ++j) {
                                        if (j == i) continue;
                                        ModifyStep(arp_state, j, [this_step](ArpStep& s) {
                                            s.velocity = this_step.velocity;
                                            s.gate = this_step.gate;
                                            s.on = this_step.on;
                                            s.interval = this_step.interval;
                                            s.note = this_step.note;
                                        });
                                    }
                                    RecordUndoableStep(g.engine, "Apply arp step to all"_s);
                                }

                                if (MenuItem(g.builder,
                                             root,
                                             {
                                                 .text = "Reset All Steps"_s,
                                                 .tooltip = "Reset every step to its defaults"_s,
                                                 .no_icon_gap = true,
                                             })
                                        .button_fired) {
                                    for (u32 j = 0; j < active_steps; ++j)
                                        ModifyStep(arp_state, j, [](ArpStep& s) { s = {}; });
                                    RecordUndoableStep(g.engine, "Reset all arp steps"_s);
                                }

                                auto const rotate_steps = [&](bool forwards) {
                                    Array<ArpStep, k_arp_max_steps> snap;
                                    for (u32 j = 0; j < active_steps; ++j)
                                        snap[j] = arp_state.steps[j].Load(LoadMemoryOrder::Relaxed);
                                    for (u32 j = 0; j < active_steps; ++j) {
                                        auto const src = forwards ? (j + active_steps - 1) % active_steps
                                                                  : (j + 1) % active_steps;
                                        arp_state.steps[j].Store(snap[src], StoreMemoryOrder::Relaxed);
                                    }
                                };

                                if (MenuItem(
                                        g.builder,
                                        root,
                                        {
                                            .text = "Rotate Steps Forwards"_s,
                                            .tooltip =
                                                "Shift every step's data one position forwards; the last step wraps to the first"_s,
                                            .no_icon_gap = true,
                                        })
                                        .button_fired) {
                                    rotate_steps(true);
                                    RecordUndoableStep(g.engine, "Rotate arp steps forwards"_s);
                                }

                                if (MenuItem(
                                        g.builder,
                                        root,
                                        {
                                            .text = "Rotate Steps Backwards"_s,
                                            .tooltip =
                                                "Shift every step's data one position backwards; the first step wraps to the last"_s,
                                            .no_icon_gap = true,
                                        })
                                        .button_fired) {
                                    rotate_steps(false);
                                    RecordUndoableStep(g.engine, "Rotate arp steps backwards"_s);
                                }
                            },
                        .bounds = step_window_rect,
                        .imgui_id = step_popup_id,
                        .viewport_config = k_default_popup_menu_viewport,
                    });
            }
        }

        if (show_all) {
            // Overview mode: same step number row as edit mode but without interaction,
            // only at non-tied steps spaced at least 4 apart, plus always the last step.
            auto const is_last = i == active_steps - 1;
            // Last label is right-anchored to its step and given extra width on the left
            // so multi-digit numbers don't clip when step_width is tiny (e.g. 64 steps).
            auto const min_label_w = WwToPixels(12.0f);
            auto const last_label_w = Max(step_width, min_label_w);
            // When step count is high the steps are narrow enough that any label within a few
            // steps of the last would overlap the right-anchored last label - skip them.
            auto const skip_preceding = active_steps >= 56 && !is_last && (active_steps - 1 - i) < 4;
            if (!skip_preceding && ((!is_tied && (i == 0 || (i - last_overview_label) >= 4)) || is_last)) {
                last_overview_label = i;
                auto const label_w = is_last ? last_label_w : step_width;
                auto const label_x = is_last ? (x_vp + step_width - label_w) : x_vp;
                auto const label_rect = imgui.ViewportRectToWindowRect({
                    .x = label_x,
                    .y = bar_area_height + label_pad,
                    .w = label_w,
                    .h = row_height - (label_pad * 2),
                });
                auto const text_col = dim(step_off ? WithAlphaU8(ToU32(k_glass_text_dimmed_col), 60)
                                                   : ToU32(k_glass_text_dimmed_col));
                draw_list.AddTextInRect(label_rect,
                                        text_col,
                                        Format(g.scratch_arena, "{}", i + 1),
                                        {
                                            .justification = is_last ? TextJustification::CentredRight
                                                                     : TextJustification::Centred,
                                            .font_scaling = 0.85f,
                                        });
            }
            continue;
        }

        constexpr f32 k_row_gap = 1;
        auto const footer_y_vp = bar_area_height + k_row_gap;
        f32 row_y_vp = footer_y_vp;

        // Row: Step number + on/off toggle (always shown, spans tie chain)
        if (!is_tied) {
            auto const num_tied_following = num_steps_tied_after(i);
            auto const chain_width = tie_chain_width(i);
            auto const btn_height = row_height + label_pad;

            auto const label_click_rect =
                imgui.RegisterAndConvertRect({.x = x_vp, .y = row_y_vp, .w = chain_width, .h = btn_height});
            auto const label_rect = imgui.ViewportRectToWindowRect({
                .x = x_vp,
                .y = row_y_vp,
                .w = chain_width,
                .h = btn_height,
            });

            bool label_hot = false;
            {
                imgui.PushId((u64)i);
                auto const toggle_id = imgui.MakeId(SourceLocationHash());
                if (imgui.ButtonBehaviour(label_click_rect, toggle_id, {})) {
                    if (GuiIo().in.modifiers.Get(ModifierKey::Modifier))
                        ModifyStep(arp_state, i, [](ArpStep& s) { s.on = ArpStep {}.on; });
                    else
                        ModifyStep(arp_state, i, [](ArpStep& s) { s.on = !s.on; });
                    RecordUndoableStep(g.engine, "Arp step on/off"_s);
                }
                label_hot = imgui.IsHot(toggle_id);
                Tooltip(
                    g,
                    toggle_id,
                    label_click_rect,
                    {
                        .value_popup = FunctionRef<String()> {[&]() -> String {
                            return Format(g.scratch_arena,
                                          "Step {} enabled: {}",
                                          i + 1,
                                          arp_state.steps[i].Load(LoadMemoryOrder::Relaxed).on ? "Yes"_s
                                                                                               : "No"_s);
                        }},
                        .tooltip =
                            "Enable or disable this step. When disabled, nothing is played for this step."_s,
                        .tooltip_footer = "Click to toggle. " MODIFIER_KEY_NAME
                                          "-click to reset. Right-click for more options."_s,
                        .avoid_r = rect,
                    });

                auto const popup_id = imgui.MakeId(SourceLocationHash());
                DoRightClickMenu(
                    g,
                    {
                        .button_id = toggle_id,
                        .popup_id = popup_id,
                        .interaction_r = label_click_rect,
                        .do_menu_items =
                            [&](Box root) {
                                if (MenuItem(g.builder,
                                             root,
                                             {
                                                 .text = "Reset All Steps"_s,
                                                 .tooltip = "Enable every step"_s,
                                                 .no_icon_gap = true,
                                             })
                                        .button_fired) {
                                    for (u32 j = 0; j < active_steps; ++j)
                                        ModifyStep(arp_state, j, [](ArpStep& s) { s.on = true; });
                                    RecordUndoableStep(g.engine, "Reset all arp steps"_s);
                                }
                            },
                    });

                imgui.PopId();
            }

            // A pad: tinted and outlined when the step is on, sunk when it's off, lit while it plays. The
            // outline is reserved for the on/off state so that hovering can never imitate it; hot is shown
            // by the fill instead.
            auto const pad_rounding = WwToPixels(2.0f);
            if (lit) {
                draw_list.AddGlowRect(label_rect,
                                      dim(WithAlphaU8(ToU32(k_graph_highlight_col), 90)),
                                      WwToPixels(4.0f),
                                      pad_rounding);
                draw_list.AddRectFilled(label_rect, dim(ToU32(k_graph_highlight_col)), pad_rounding);
            } else if (step_off) {
                draw_list.AddRectFilled(label_rect, dim(WebHex(0x000000, 51)), pad_rounding);
            } else {
                draw_list.AddRectFilled(label_rect,
                                        dim(WithAlphaU8(ToU32(k_graph_highlight_col), 33)),
                                        pad_rounding);
                draw_list.AddRect(label_rect,
                                  dim(WithAlphaU8(ToU32(k_graph_highlight_col), 107)),
                                  pad_rounding);
            }
            if (label_hot)
                draw_list.AddRectFilled(label_rect,
                                        WithAlphaU8(ToU32(k_glass_text_hot_col), 30),
                                        pad_rounding);

            auto const text_rect = imgui.ViewportRectToWindowRect({
                .x = x_vp,
                .y = row_y_vp,
                .w = step_width,
                .h = btn_height,
            });
            auto const text_col = dim(lit         ? WebHex(0x2b2718)
                                      : label_hot ? ToU32(k_glass_text_hot_col)
                                      : step_off  ? WithAlphaU8(ToU32(k_glass_text_dimmed_col), 110)
                                                  : ToU32(k_glass_text_on_col));
            draw_list.AddTextInRect(text_rect,
                                    text_col,
                                    Format(g.scratch_arena, "{}", i + 1),
                                    {
                                        .justification = TextJustification::Centred,
                                        .font_scaling = 0.85f,
                                    });

            if (num_tied_following > 0) {
                auto const last_step_index = i + num_tied_following;
                auto const last_text_rect = imgui.ViewportRectToWindowRect({
                    .x = (f32)last_step_index * step_stride,
                    .y = row_y_vp,
                    .w = step_width,
                    .h = btn_height,
                });
                auto const last_text_col = ChangeAlpha(text_col, 0.7f);
                draw_list.AddTextInRect(last_text_rect,
                                        last_text_col,
                                        Format(g.scratch_arena, "{}", last_step_index + 1),
                                        {
                                            .justification = TextJustification::Centred,
                                            .font_scaling = 0.85f,
                                        });
            }
        }
        row_y_vp += row_height + k_row_gap;

        // Row: Note/interval display + drag to edit
        if (edit.step_note && !is_tied) {
            auto const note_click_rect = imgui.RegisterAndConvertRect({
                .x = x_vp,
                .y = row_y_vp,
                .w = step_width,
                .h = row_height,
            });
            auto const note_rect = imgui.ViewportRectToWindowRect({
                .x = x_vp,
                .y = row_y_vp + label_pad,
                .w = step_width,
                .h = row_height - (label_pad * 2),
            });

            imgui.PushId((u64)(i + k_arp_max_steps));
            DEFER { imgui.PopId(); };

            auto const note_id = imgui.MakeId(SourceLocationHash());
            auto const is_fixed = arp_type == param_values::ArpMode::Fixed;

            String note_str;
            if (is_fixed)
                note_str = NoteName(step.note);
            else if (step.interval == 0)
                note_str = "0"_s;
            else if (step.interval > 0)
                note_str = Format(g.scratch_arena, "+{}", step.interval);
            else
                note_str = Format(g.scratch_arena, "{}", step.interval);

            constexpr f32 k_px_per_increment = 10.0f;
            auto val = is_fixed ? (f32)step.note : (f32)step.interval;
            auto const dragger_result = imgui.DraggerBehaviour({
                .rect_in_window_coords = note_click_rect,
                .id = note_id,
                .text = note_str,
                .min = is_fixed ? 0.0f : -48.0f,
                .max = is_fixed ? 127.0f : 48.0f,
                .value = val,
                .default_value = is_fixed ? 60.0f : 0.0f,
                .text_input_button_cfg {
                    .mouse_button = MouseButton::Left,
                    .event = MouseButtonEvent::DoubleClick,
                },
                .text_input_cfg {
                    .chars_decimal = !is_fixed,
                    .chars_note_names = is_fixed,
                    .centre_align = true,
                    .escape_unfocuses = true,
                    .select_all_when_opening = true,
                },
                .slider_cfg {
                    .sensitivity = k_px_per_increment,
                    .slower_with_shift = true,
                    .default_on_modifer = true,
                },
            });

            do_step_dragger_context_menu(
                note_id,
                note_click_rect,
                note_str,
                is_fixed ? "Reset this note to C3 (60)"_s : "Reset this pitch offset to 0"_s,
                is_fixed ? "Reset every step's note to C3 (60)"_s : "Reset every step's pitch offset to 0"_s,
                [&]() {
                    if (is_fixed)
                        ModifyStep(arp_state, i, [](ArpStep& s) { s.note = 60; });
                    else
                        ModifyStep(arp_state, i, [](ArpStep& s) { s.interval = 0; });
                    RecordUndoableStep(g.engine, "Reset arp step note"_s);
                },
                [&]() {
                    auto const this_step = snapshot.StepAt(i);
                    for (u32 j = 0; j < active_steps; ++j) {
                        if (j == i) continue;
                        if (is_fixed)
                            ModifyStep(arp_state, j, [n = this_step.note](ArpStep& s) { s.note = n; });
                        else
                            ModifyStep(arp_state, j, [iv = this_step.interval](ArpStep& s) {
                                s.interval = iv;
                            });
                    }
                    RecordUndoableStep(g.engine, "Apply arp step note to all"_s);
                },
                [&]() {
                    for (u32 j = 0; j < active_steps; ++j)
                        if (is_fixed)
                            ModifyStep(arp_state, j, [](ArpStep& s) { s.note = 60; });
                        else
                            ModifyStep(arp_state, j, [](ArpStep& s) { s.interval = 0; });
                    RecordUndoableStep(g.engine, "Reset all arp step notes"_s);
                });

            if (imgui.WasJustActivated(note_id, MouseButton::Left))
                BeginUndoableStep(g.engine, "Arp step note"_s);
            if (imgui.WasJustDeactivated(note_id, MouseButton::Left)) EndUndoableStep(g.engine);

            if (dragger_result.value_changed) {
                if (is_fixed)
                    ModifyStep(arp_state, i, [val](ArpStep& s) {
                        s.note = (u7)Clamp((int)(val + 0.5f), 0, 127);
                    });
                else
                    ModifyStep(arp_state, i, [val](ArpStep& s) {
                        s.interval = (s8)Clamp((int)Round(val), -48, 48);
                    });
            }
            if (dragger_result.new_string_value) {
                if (is_fixed) {
                    if (auto const midi_note = MidiNoteFromName(*dragger_result.new_string_value))
                        ModifyStep(arp_state, i, [n = *midi_note](ArpStep& s) { s.note = n; });
                } else {
                    if (auto const o = ParseInt(*dragger_result.new_string_value, ParseIntBase::Decimal))
                        ModifyStep(arp_state,
                                   i,
                                   [v = (s8)Clamp((s64)o.Value(), (s64)-48, (s64)48)](ArpStep& s) {
                                       s.interval = v;
                                   });
                }
                RecordUndoableStep(g.engine, "Arp step note"_s);
            }

            auto note_hot = imgui.IsHot(note_id);

            Tooltip(
                g,
                note_id,
                note_click_rect,
                {
                    .value_popup = FunctionRef<String()> {[&]() -> String {
                        auto const live = arp_state.steps[i].Load(LoadMemoryOrder::Relaxed);
                        if (is_fixed)
                            return Format(g.scratch_arena, "Step {} note: {}", i + 1, NoteName(live.note));
                        return Format(g.scratch_arena,
                                      "Step {} pitch offset: {}{} {}",
                                      i + 1,
                                      live.interval > 0 ? "+"_s : ""_s,
                                      live.interval,
                                      Abs((int)live.interval) == 1 ? "semitone"_s : "semitones"_s);
                    }},
                    .tooltip =
                        is_fixed
                            ? "The note played at this step."_s
                            : "How far this step is pitched from the note you play, in semitones. The whole pattern follows whatever you play on your keyboard."_s,
                    .tooltip_footer = k_dragger_tooltip_footer,
                    .avoid_r = rect,
                });

            // A sunk field, so the value reads as editable. The step waiting for a recorded note is ringed.
            auto const field_rounding = WwToPixels(2.0f);
            if (recording) {
                auto const ring_col = ToU32(Col {.c = Col::Coral});
                draw_list.AddRectFilled(note_rect, dim(WithAlphaU8(ring_col, 50)), field_rounding);
                draw_list.AddRect(note_rect, dim(ring_col), field_rounding);
            } else {
                draw_list.AddRectFilled(note_rect, dim(WebHex(0x000000, 36)), field_rounding);
            }

            // An offset of zero is the default, so it's dimmed to let the steps that transpose stand out.
            auto const is_default_offset = !is_fixed && step.interval == 0;
            auto const note_col = dim(note_hot            ? ToU32(k_glass_text_hot_col)
                                      : step_off          ? WithAlphaU8(ToU32(k_glass_text_dimmed_col), 100)
                                      : is_default_offset ? ToU32(k_glass_text_dimmed_col)
                                                          : ToU32(k_glass_text_col));
            draw_list.AddTextInRect(note_rect,
                                    note_col,
                                    note_str,
                                    {
                                        .justification = TextJustification::Centred,
                                        .font_scaling = 0.85f,
                                    });

            if (dragger_result.text_input_result)
                DrawParameterTextInput(imgui, note_click_rect, *dragger_result.text_input_result);
        }
        if (edit.step_note) row_y_vp += row_height + k_row_gap;

        // Row: Tie toggle (hidden when show_tie_row is false, not on first step). It's centred on the
        // boundary between this step and the previous one, since those are the two steps it joins.
        if (edit.step_tie && i > 0) {
            auto const tie_click_rect = imgui.RegisterAndConvertRect({
                .x = x_vp - (k_gap / 2) - (step_stride / 2),
                .y = row_y_vp,
                .w = step_stride,
                .h = row_height,
            });

            bool tie_hot = false;
            if (edit.step_tie) {
                imgui.PushId((u64)(i + (k_arp_max_steps * 2)));
                auto const tie_id = imgui.MakeId(SourceLocationHash());
                if (imgui.ButtonBehaviour(tie_click_rect, tie_id, {})) {
                    if (GuiIo().in.modifiers.Get(ModifierKey::Modifier))
                        ModifyStep(arp_state, i, [](ArpStep& s) { s.tie = ArpStep {}.tie; });
                    else
                        ModifyStep(arp_state, i, [](ArpStep& s) { s.tie = !s.tie; });
                    RecordUndoableStep(g.engine, "Arp step tie"_s);
                }
                tie_hot = imgui.IsHot(tie_id);
                Tooltip(
                    g,
                    tie_id,
                    tie_click_rect,
                    {
                        .value_popup = FunctionRef<String()> {[&]() -> String {
                            return Format(g.scratch_arena,
                                          "Step {} tied to previous: {}",
                                          i + 1,
                                          arp_state.steps[i].Load(LoadMemoryOrder::Relaxed).tie ? "Yes"_s
                                                                                                : "No"_s);
                        }},
                        .tooltip =
                            "Tie this step to the previous one so they play as a single, longer note. Use ties to give a pattern some long notes among the short ones."_s,
                        .tooltip_footer = "Click to toggle. " MODIFIER_KEY_NAME "-click to reset."_s,
                        .avoid_r = rect,
                    });
                imgui.PopId();
            }

            // Drawn like a tie in sheet music: a curve from one step to the next. When off, it's a short
            // faint curve marking where a tie could go.
            auto const tie_col = dim(tie_hot    ? ToU32(k_glass_text_hot_col)
                                     : step.tie ? ToU32(k_glass_text_on_col)
                                                : WithAlphaU8(ToU32(k_glass_text_dimmed_col), 76));
            auto const curve_half_width =
                step.tie ? step_stride * 0.42f : Min(WwToPixels(4.0f), step_stride * 0.3f);
            auto const curve_top_y = tie_click_rect.y + WwToPixels(step.tie ? 3.5f : 5.0f);
            auto const curve_sag = WwToPixels(step.tie ? 5.0f : 2.5f);
            Array<f32x2, 13> curve_points;
            for (auto const point_index : Range(curve_points.size)) {
                auto const pos_bipolar = (((f32)point_index / (f32)(curve_points.size - 1)) * 2) - 1;
                curve_points[point_index] = {
                    tie_click_rect.CentreX() + (pos_bipolar * curve_half_width),
                    curve_top_y + (curve_sag * (1 - (pos_bipolar * pos_bipolar))),
                };
            }
            draw_list.AddPolyline(curve_points,
                                  tie_col,
                                  false,
                                  CurveLineThickness(step.tie ? 1.75f : 1.25f),
                                  LineCap::Round);
        }
        if (edit.step_tie) row_y_vp += row_height + k_row_gap;

        // Row: Gate bar (always shown, skipped for tied steps). It spans the same width as the step's
        // velocity bar could, so its end lines up with the end of that bar.
        if (!is_tied) {
            auto const gate_rect = imgui.RegisterAndConvertRect({
                .x = x_vp,
                .y = row_y_vp,
                .w = tie_chain_width(i),
                .h = gate_control_height + (label_pad * 2),
            });

            bool gate_hot = false;
            Optional<imgui::TextInputResult> gate_text_input_result {};
            {
                imgui.PushId((u64)(i + (k_arp_max_steps * 3)));
                auto const gate_id = imgui.MakeId(SourceLocationHash());

                auto gate_pct = step.Gate01() * 100.0f;
                auto const gate_str = Format(g.scratch_arena, "{}%", (int)Round(gate_pct));

                auto const dragger_result = imgui.DraggerBehaviour({
                    .rect_in_window_coords = gate_rect,
                    .id = gate_id,
                    .text = gate_str,
                    .min = 5.0f,
                    .max = 100.0f,
                    .value = gate_pct,
                    .default_value = 100.0f,
                    .text_input_button_cfg {
                        .mouse_button = MouseButton::Left,
                        .event = MouseButtonEvent::DoubleClick,
                    },
                    .text_input_cfg {
                        .chars_decimal = true,
                        .centre_align = true,
                        .escape_unfocuses = true,
                        .select_all_when_opening = true,
                    },
                    .slider_cfg {
                        .sensitivity = 200.0f / 95.0f,
                        .slower_with_shift = true,
                        .default_on_modifer = true,
                    },
                });

                do_step_dragger_context_menu(
                    gate_id,
                    gate_rect,
                    gate_str,
                    "Reset gate to 100%"_s,
                    "Reset every step's gate to 100%"_s,
                    [&]() {
                        ModifyStep(arp_state, i, [](ArpStep& s) { s.gate = ArpStep::From01(1.0f); });
                        RecordUndoableStep(g.engine, "Reset arp step gate"_s);
                    },
                    [&]() {
                        auto const this_gate = snapshot.StepAt(i).gate;
                        for (u32 j = 0; j < active_steps; ++j) {
                            if (j == i) continue;
                            ModifyStep(arp_state, j, [g = this_gate](ArpStep& s) { s.gate = g; });
                        }
                        RecordUndoableStep(g.engine, "Apply arp step gate to all"_s);
                    },
                    [&]() {
                        for (u32 j = 0; j < active_steps; ++j)
                            ModifyStep(arp_state, j, [](ArpStep& s) { s.gate = ArpStep::From01(1.0f); });
                        RecordUndoableStep(g.engine, "Reset all arp step gates"_s);
                    });

                if (imgui.WasJustActivated(gate_id, MouseButton::Left))
                    BeginUndoableStep(g.engine, "Arp step gate"_s);
                if (imgui.WasJustDeactivated(gate_id, MouseButton::Left)) EndUndoableStep(g.engine);

                if (dragger_result.value_changed) {
                    auto const new_gate = Clamp(gate_pct / 100.0f, 0.05f, 1.0f);
                    ModifyStep(arp_state, i, [new_gate](ArpStep& s) { s.gate = ArpStep::From01(new_gate); });
                }
                if (dragger_result.new_string_value) {
                    if (auto const o = ParseInt(*dragger_result.new_string_value, ParseIntBase::Decimal)) {
                        auto const new_gate = Clamp((f32)o.Value() / 100.0f, 0.05f, 1.0f);
                        ModifyStep(arp_state, i, [new_gate](ArpStep& s) {
                            s.gate = ArpStep::From01(new_gate);
                        });
                    }
                    RecordUndoableStep(g.engine, "Arp step gate"_s);
                }
                gate_text_input_result = dragger_result.text_input_result;

                gate_hot = imgui.IsHotOrActive(gate_id, MouseButton::Left);

                Tooltip(
                    g,
                    gate_id,
                    gate_rect,
                    {
                        .value_popup = FunctionRef<String()> {[&]() -> String {
                            return Format(g.scratch_arena, "Step {} gate: {}%", i + 1, (int)Round(gate_pct));
                        }},
                        .tooltip =
                            "Note length as a percentage of the step. 100% is legato, lower values are staccato.\n\nGate decides when the volume envelope's release is triggered, so with a long release the steps will bleed into each other however short you set it."_s,
                        .tooltip_footer = k_dragger_tooltip_footer,
                        .avoid_r = rect,
                    });
                imgui.PopId();
            }

            auto const track_height = Round(WwToPixels(5.0f));
            Rect const track_r {
                .x = gate_rect.x,
                .y = Round(gate_rect.y + ((gate_rect.h - track_height) / 2)),
                .w = gate_rect.w,
                .h = track_height,
            };
            Rect const fill_r {
                .x = track_r.x,
                .y = track_r.y,
                .w = track_r.w * step.Gate01(),
                .h = track_r.h,
            };
            auto const track_rounding = WwToPixels(1.5f);
            draw_list.AddRectFilled(track_r, dim(WebHex(0x000000, 82)), track_rounding);

            auto const fill_col = gate_hot   ? ToU32(k_glass_text_hot_col)
                                  : step_off ? WebHex(0xffffff, 60)
                                             : ToU32(k_graph_highlight_col);
            draw_list.AddRectFilled(
                fill_r,
                Brush::Vertical(fill_r,
                                {dim(ChangeAlpha(fill_col, 0.7f)), dim(ChangeAlpha(fill_col, 0.45f))}),
                Min(track_rounding, fill_r.w / 2));

            auto const handle_width = Max(1.0f, Round(WwToPixels(1.5f)));
            auto const handle_height = track_height + (Round(WwToPixels(1.25f)) * 2);
            draw_list.AddRectFilled(
                Rect {
                    .x = Max(fill_r.Right() - handle_width, track_r.x),
                    .y = track_r.y - ((handle_height - track_height) / 2),
                    .w = handle_width,
                    .h = handle_height,
                },
                dim(gate_hot   ? ToU32(Col {.c = Col::Highlight50})
                    : step_off ? WebHex(0xffffff, 115)
                               : ToU32(k_glass_text_hot_col)),
                handle_width / 2);

            if (gate_text_input_result) DrawParameterTextInput(imgui, gate_rect, *gate_text_input_result);
        }
    }

    // Floating expand/compress toggle inside the viewport but positioned relative to the visible
    // bounds so it doesn't scroll. Uses is_non_viewport_content so SetHot checks hovered_viewport
    // (which includes scrollbar/padding area) rather than hovered_viewport_content.
    if (needs_show_all) {
        auto const btn_margin = WwToPixels(3.0f);
        auto const btn_h = WwToPixels(14.0f);
        auto const icon_size = WwToPixels(k_font_icons_size * 0.75f);
        auto const gap = WwToPixels(2.0f);

        g.fonts.Push(g.fonts.atlas[ToInt(FontType::Heading3)]);
        auto const text_w = g.fonts.CalcTextSize("OVERVIEW"_s, {}).x;
        g.fonts.Pop();
        auto const btn_pad_x = WwToPixels(4.0f);
        auto const btn_w = btn_pad_x + icon_size + gap + text_w + btn_pad_x;

        auto const visible = imgui.curr_viewport->visible_bounds;
        auto const btn_rect = Rect {
            .x = visible.Right() - btn_w - btn_margin,
            .y = visible.y + btn_margin,
            .w = btn_w,
            .h = btn_h,
        };

        auto const btn_id = imgui.MakeId(SourceLocationHash());
        if (imgui.ButtonBehaviour(btn_rect,
                                  btn_id,
                                  {
                                      .is_non_viewport_content = true,
                                  }))
            show_all = !show_all;

        auto const btn_hot = imgui.IsHot(btn_id);
        auto const btn_active = imgui.IsActive(btn_id, MouseButton::Left);

        Tooltip(
            g,
            btn_id,
            btn_rect,
            {.tooltip =
                 show_all
                     ? "Return to the full view, where you can edit each step's note, tie and gate as well as its velocity."_s
                     : "Squeeze every step on screen at once so you can see the shape of the whole pattern. You can still draw velocities, but the other per-step controls are hidden."_s});

        // Subtle dark background so the button is visible over the step bars.
        draw_list.AddRectFilled(btn_rect, ToU32(k_graph_back_col), WwToPixels(k_corner_rounding));

        // Toggle icon (same style as DoToggleIcon / DoButtonParameter).
        auto const icon_col = show_all     ? ToU32(k_glass_text_on_col)
                              : btn_hot    ? ToU32(k_glass_text_hot_col)
                              : btn_active ? ToU32(k_glass_text_on_col)
                                           : ToU32(k_glass_icon_col);
        auto const icon_rect =
            Rect {.x = btn_rect.x + btn_pad_x, .y = btn_rect.y, .w = icon_size, .h = btn_h};
        g.fonts.Push(g.fonts.atlas[ToInt(FontType::Icons)]);
        draw_list.AddTextInRect(icon_rect,
                                icon_col,
                                show_all ? ICON_FA_TOGGLE_ON : ICON_FA_TOGGLE_OFF,
                                {
                                    .justification = TextJustification::Centred,
                                    .font_scaling = 0.75f,
                                });
        g.fonts.Pop();

        // Text label.
        auto const text_col = btn_hot      ? ToU32(k_glass_text_hot_col)
                              : btn_active ? ToU32(k_glass_text_hot_col)
                                           : ToU32(k_glass_text_col);
        auto const text_rect =
            Rect {.x = btn_rect.x + btn_pad_x + icon_size + gap, .y = btn_rect.y, .w = text_w, .h = btn_h};
        g.fonts.Push(g.fonts.atlas[ToInt(FontType::Heading3)]);
        draw_list.AddTextInRect(text_rect,
                                text_col,
                                "OVERVIEW"_s,
                                {
                                    .justification = TextJustification::CentredLeft,
                                });
        g.fonts.Pop();
    }

    imgui.EndViewport();

    auto const visible_x = Max(bar_rect.x, steps_rect.x);
    auto const visible_w = Max(Min(bar_rect.Right(), steps_rect.Right()) - visible_x, 0.0f);
    ArpStepSequencerAreas areas {
        .velocity_bars = {.xywh {visible_x, bar_rect.y, visible_w, bar_rect.h}},
        .step_rows = {.xywh {visible_x, bar_rect.Bottom(), visible_w, rect.Bottom() - bar_rect.Bottom()}},
    };
    if (!show_all) {
        // Mirrors the row layout in the step loop.
        constexpr f32 k_row_gap = 1;
        auto row_y = bar_rect.Bottom() + k_row_gap;
        auto const row_rect = [&](f32 h) { return Rect {.xywh {visible_x, row_y, visible_w, h}}; };
        areas.step_number_row = row_rect(row_height + label_pad);
        row_y += row_height + k_row_gap;
        if (edit.step_note) {
            areas.pitch_row = row_rect(row_height);
            row_y += row_height + k_row_gap;
        }
        if (edit.step_tie) {
            areas.tie_row = row_rect(row_height);
            row_y += row_height + k_row_gap;
        }
        areas.gate_row = row_rect(gate_control_height + (label_pad * 2));
    }

    {
        g.fonts.Push(g.fonts.atlas[ToInt(FontType::Heading3)]);
        DEFER { g.fonts.Pop(); };
        auto const draw_row_name = [&](Rect row, String name) {
            auto const pad_left = WwToPixels(3.5f);
            imgui.draw_list->AddTextInRect(
                {.x = rect.x + pad_left, .y = row.y, .w = gutter_width - pad_left, .h = row.h},
                WithAlphaU8(ToU32(k_glass_text_dimmed_col), snapshot.on ? 130 : 90),
                name,
                {
                    .justification = TextJustification::CentredLeft,
                    .font_scaling = 0.8f,
                });
        };
        draw_row_name(areas.velocity_bars, "VEL"_s);
        if (areas.step_number_row) draw_row_name(*areas.step_number_row, "ON"_s);
        if (areas.pitch_row)
            draw_row_name(*areas.pitch_row, arp_type == param_values::ArpMode::Fixed ? "NOTE"_s : "PITCH"_s);
        if (areas.tie_row) draw_row_name(*areas.tie_row, "TIE"_s);
        if (areas.gate_row) draw_row_name(*areas.gate_row, "GATE"_s);
    }

    return areas;
}
