// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_curve_map.hpp"

#include "shared/audio/audio_utils.hpp"

#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/elements/gui_modal.hpp"
#include "gui/elements/gui_param_elements.hpp"
#include "gui/elements/gui_popup_menu.hpp"

constexpr usize k_curved_segment_samples = 14;

using CurveScreenPoints =
    BoundedArray<f32x2, ((CurveMap::WorkingPoints::Capacity() - 1) * k_curved_segment_samples) + 1>;

static void AppendCurvedSegment(CurveScreenPoints& points, f32x2 p0, f32x2 p1, float curve_value) {
    if (Abs(curve_value) < 0.01f) {
        // Linear segment
        Append(points, p1);
        return;
    }

    for (usize i = 1; i <= k_curved_segment_samples; ++i) {
        float x_t = (float)i / (f32)k_curved_segment_samples; // Linear progression in X
        float y_t = x_t; // Start with linear, then apply curve

        // Apply the same curve math as your lookup table
        if (curve_value > 0.0f)
            y_t = Pow(y_t, 1.0f + (curve_value * CurveMap::k_curve_exponent_multiplier)); // Exponential
        else if (curve_value < 0.0f)
            y_t = 1.0f - Pow(1.0f - y_t,
                             1.0f - (curve_value * CurveMap::k_curve_exponent_multiplier)); // Logarithmic

        f32x2 curved_point = {p0.x + ((p1.x - p0.x) * x_t), p0.y + ((p1.y - p0.y) * y_t)};
        Append(points, curved_point);
    }
}

static void AddDashedPolyline(DrawList& draw_list,
                              Span<f32x2 const> points,
                              u32 colour,
                              f32 thickness,
                              f32 dash_length,
                              f32 gap_length) {
    auto distance_into_pattern = 0.0f;
    for (auto const point_index : Range(points.size - 1)) {
        auto const line_start = points[point_index];
        auto const delta = points[point_index + 1] - line_start;
        auto const line_length = Sqrt((delta.x * delta.x) + (delta.y * delta.y));
        if (line_length <= 0) continue;

        auto distance_along_line = 0.0f;
        while (distance_along_line < line_length) {
            auto const in_dash = distance_into_pattern < dash_length;
            auto const run_length =
                Min(Max((in_dash ? dash_length : dash_length + gap_length) - distance_into_pattern, 0.01f),
                    line_length - distance_along_line);
            if (in_dash)
                draw_list.AddLine(line_start + (delta * (distance_along_line / line_length)),
                                  line_start + (delta * ((distance_along_line + run_length) / line_length)),
                                  colour,
                                  thickness);
            distance_along_line += run_length;
            distance_into_pattern += run_length;
            if (distance_into_pattern >= dash_length + gap_length) distance_into_pattern = 0;
        }
    }
}

static String CurveVelocityText(GuiState& g, f32 velocity_01) {
    return g.engine.processor.uses_fractional_velocity_values.Load(LoadMemoryOrder::Relaxed)
               ? Format(g.scratch_arena, "{.1}%", velocity_01 * 100.0f)
               : Format(g.scratch_arena, "{}", RoundPositiveFloat(velocity_01 * 127.0f));
}

// The curve's 0-1 output gets squared before being used as an amplitude.
static String CurveVolumeText(GuiState& g, f32 curve_output_01) {
    auto const amp = curve_output_01 * curve_output_01;
    return amp > k_silence_amp_80 ? Format(g.scratch_arena, "{.1} dB", AmpToDb(amp))
                                  : g.scratch_arena.Clone("-∞ dB"_s);
}

void DoCurveMap(GuiState& g,
                CurveMap& curve_map,
                u8 layer_index,
                Rect box_rect,
                Optional<f32> velocity_marker,
                String description) {
    auto& imgui = g.imgui;
    auto const point_radius = WwToPixels(3.65f);
    constexpr f32 k_extra_grabber_scale = 3.0f;
    auto const grabber_radius = point_radius * k_extra_grabber_scale;
    auto const popup_avoid_r = box_rect.Expanded(grabber_radius);

    // The plot is inset so that handles stay inside the box, and to leave room for the axis labels.
    auto const rect = Rect {
        .x = box_rect.x + WwToPixels(22.0f),
        .y = box_rect.y + WwToPixels(6.0f),
        .w = box_rect.w - WwToPixels(28.0f),
        .h = box_rect.h - WwToPixels(18.5f),
    };

    auto& draw_list = *imgui.draw_list;
    DrawGraphBackground(imgui, box_rect);

    for (auto const quarter_index : Range(3)) {
        auto const fraction = (f32)(quarter_index + 1) * 0.25f;
        auto const grid_col = ToU32(Col {.c = Col::White, .alpha = (u8)(quarter_index == 1 ? 30 : 16)});
        draw_list.AddVerticalLine(rect.x + (rect.w * fraction),
                                  rect.y,
                                  rect.Bottom(),
                                  grid_col,
                                  HairlineThickness());
        draw_list.AddHorizontalLine(rect.x,
                                    rect.Right(),
                                    rect.y + (rect.h * fraction),
                                    grid_col,
                                    HairlineThickness());
    }

    // The straight response that modifier-clicking a point snaps it onto.
    AddDashedPolyline(draw_list,
                      Array {f32x2 {rect.x, rect.Bottom()}, f32x2 {rect.Right(), rect.y}},
                      ToU32(Col {.c = Col::White, .alpha = 50}),
                      HairlineThickness(),
                      WwToPixels(1.0f),
                      WwToPixels(3.0f));

    {
        g.fonts.Push(g.fonts.atlas[ToInt(FontType::Heading3)]);
        DEFER { g.fonts.Pop(); };
        auto const label_height = WwToPixels(9.0f);
        auto const draw_label = [&](Rect label_rect, String text, TextJustification justification) {
            draw_list.AddTextInRect(label_rect,
                                    ToU32(k_glass_text_dimmed_col),
                                    text,
                                    {
                                        .justification = justification,
                                        .font_scaling = 0.8f,
                                    });
        };

        // The curve's output is squared to get an amplitude, so half-height is -12 dB.
        auto const draw_volume_label = [&](f32 curve_output_01, String text) {
            draw_label(
                {
                    .x = box_rect.x,
                    .y = rect.Bottom() - (curve_output_01 * rect.h) - (label_height / 2),
                    .w = rect.x - box_rect.x - WwToPixels(3.5f),
                    .h = label_height,
                },
                text,
                TextJustification::CentredRight);
        };
        draw_volume_label(1.0f, "0 dB"_s);
        draw_volume_label(0.5f, "-12"_s);
        draw_volume_label(0.0f, "-∞"_s);

        Rect const velocity_axis_rect = {
            .x = rect.x,
            .y = rect.Bottom() + WwToPixels(3.5f),
            .w = rect.w,
            .h = label_height,
        };
        draw_label(velocity_axis_rect, "SOFT"_s, TextJustification::CentredLeft);
        draw_label(velocity_axis_rect, "VELOCITY"_s, TextJustification::Centred);
        draw_label(velocity_axis_rect, "HARD"_s, TextJustification::CentredRight);
    }

    auto const working = CurveMap::CreateWorkingPoints(curve_map.points);

    {
        CurveScreenPoints curve_points;
        Array<usize, CurveMap::WorkingPoints::Capacity()> segment_starts;
        for (auto const i : Range(working.size - 1)) {
            auto const& p0 = working[i];
            auto const& p1 = working[i + 1];
            f32x2 screen_p0 = {rect.x + (p0.x * rect.w), rect.Bottom() - (p0.y * rect.h)};
            f32x2 screen_p1 = {rect.x + (p1.x * rect.w), rect.Bottom() - (p1.y * rect.h)};

            if (i == 0) Append(curve_points, screen_p0);
            segment_starts[i] = curve_points.size - 1;
            AppendCurvedSegment(curve_points, screen_p0, screen_p1, p0.curve);
        }
        segment_starts[working.size - 1] = curve_points.size - 1;

        Span<f32x2 const> const all_points = curve_points;
        auto const line_thickness = CurveLineThickness(1.5f);
        DrawGraphArea(imgui, all_points, rect.Bottom());
        DrawGraphLineGlow(imgui, all_points, ToU32(k_graph_highlight_col), line_thickness);

        for (auto const i : Range(working.size - 1)) {
            auto const segment_points =
                all_points.SubSpan(segment_starts[i], segment_starts[i + 1] - segment_starts[i] + 1);

            // A stretch running to a corner where there's no point is dashed.
            if (working[i].real_index < 0 || working[i + 1].real_index < 0)
                AddDashedPolyline(draw_list,
                                  segment_points,
                                  ToU32(k_graph_highlight_greyed_out_col),
                                  line_thickness,
                                  WwToPixels(2.5f),
                                  WwToPixels(2.5f));
            else
                draw_list.AddPolyline(segment_points,
                                      ToU32(k_graph_highlight_col),
                                      false,
                                      line_thickness,
                                      LineCap::Round);
        }
    }

    auto const point_color = ToU32(k_graph_highlight_col);
    auto const point_hover_color = ToU32(k_graph_handle_hover_col);

    imgui.PushId((uintptr)&curve_map);
    DEFER { imgui.PopId(); };

    constexpr auto k_remove_all = LargestRepresentableValue<usize>();
    Optional<usize> remove_real_index {};
    Optional<f32x2> new_point_at_window_pos {};

    bool changed_values = false;

    StateSnapshotSection const curve_target_section {VelocityCurveSection {layer_index}};

    auto const append_common_menu_items = [&](Box root) {
        MenuDivider(g.builder, root);

        if (MenuItem(g.builder,
                     root,
                     {
                         .text = "Copy Curve"_s,
                         .tooltip = "Copy this curve's points"_s,
                         .no_icon_gap = true,
                     })
                .button_fired) {
            CopySectionToClipboard(g, curve_target_section);
        }

        auto const can_paste = g.snapshot_clipboard.HasValue() &&
                               g.snapshot_clipboard->section.tag == StateSnapshotSectionKind::VelocityCurve;
        if (MenuItem(g.builder,
                     root,
                     {
                         .text = "Paste Curve"_s,
                         .tooltip = "Overwrite this curve with the previously copied curve"_s,
                         .mode = can_paste ? MenuItemOptions::Mode::Active : MenuItemOptions::Mode::Disabled,
                         .no_icon_gap = true,
                     })
                .button_fired &&
            can_paste) {
            ApplySectionOfState(g.engine,
                                g.snapshot_clipboard->snapshot,
                                g.snapshot_clipboard->section,
                                curve_target_section);
            imgui.ClearActive();
        }

        if (DoResetSectionMenuItems(g, root, curve_target_section, "Curve"_s)) imgui.ClearActive();
    };

    for (auto const working_index : Range(working.size)) {
        auto& working_point = working[working_index];

        imgui.PushId((uintptr)working_point.unique_id);
        DEFER { imgui.PopId(); };

        f32x2 const pos = {rect.x + (working_point.x * rect.w), rect.Bottom() - (working_point.y * rect.h)};

        // Grabber is 2x bigger than the circle
        Rect const grabber_rect = {
            .pos = pos - grabber_radius,
            .size = grabber_radius * 2.0f,
        };

        if (working_point.real_index < 0 && working_index == 0) {
            auto const& next_working_point = working[working_index + 1];
            f32 next_point_left_edge = rect.x + (next_working_point.x * rect.w) -
                                       (grabber_radius * (next_working_point.real_index < 0 ? 0 : 1));

            if (pos.x > next_point_left_edge) continue;

            Rect const region_rect = {
                .x = pos.x,
                .y = rect.y,
                .w = next_point_left_edge - pos.x,
                .h = rect.h,
            };

            auto const imgui_id = imgui.MakeId(SourceLocationHash());

            Tooltip(g,
                    imgui_id,
                    region_rect,
                    {
                        .tooltip = (String)Format(
                            g.scratch_arena,
                            "{}\n\nThis stretch of the line has no point to bend it, so it runs straight.",
                            description),
                        .tooltip_footer = "Double-click to add a point. Right-click for more options."_s,
                        .avoid_r = popup_avoid_r,
                    });

            // Double-click to add point
            if (imgui.ButtonBehaviour(region_rect,
                                      imgui_id,
                                      {
                                          .mouse_button = MouseButton::Left,
                                          .event = MouseButtonEvent::DoubleClick,
                                      })) {
                new_point_at_window_pos = GuiIo().in.Mouse(MouseButton::Left).last_press.point;
            }

            // Right-click menu
            {
                auto const right_click_id = imgui.MakeId(SourceLocationHash());

                if (imgui.ButtonBehaviour(region_rect,
                                          imgui_id,
                                          {
                                              .mouse_button = MouseButton::Right,
                                              .event = MouseButtonEvent::Up,
                                          })) {
                    imgui.OpenPopupMenu(right_click_id, imgui_id);
                    g.curve_map_add_point_click_pos = GuiIo().in.cursor_pos;
                }

                if (g.imgui.IsPopupMenuOpen(right_click_id))
                    DoBoxViewport(
                        g.builder,
                        {
                            .run =
                                [&](GuiBuilder&) {
                                    auto const root = DoBox(g.builder,
                                                            {
                                                                .direction = Direction::Column,
                                                            });
                                    if (MenuItem(
                                            g.builder,
                                            root,
                                            {
                                                .text = "Add Point"_s,
                                                .mode = curve_map.points.size == curve_map.points.Capacity()
                                                            ? MenuItemOptions::Mode::Disabled
                                                            : MenuItemOptions::Mode::Active,
                                                .no_icon_gap = true,
                                            })
                                            .button_fired) {
                                        new_point_at_window_pos = g.curve_map_add_point_click_pos;
                                    }
                                    append_common_menu_items(root);
                                },
                            .bounds = Rect {.pos = g.curve_map_add_point_click_pos}.Expanded(grabber_radius),
                            .imgui_id = right_click_id,
                            .viewport_config = k_default_popup_menu_viewport,
                        });
            }

            continue;
        }

        // Curve shape control
        if (working_index + 1 < working.size) {
            ASSERT(working_point.real_index >= 0);
            auto const imgui_id = imgui.MakeId(SourceLocationHash());

            // We allow the whole rectangle from the grabber to the next grabber to be clicked and dragged.

            auto const this_point_right_edge = grabber_rect.Right();
            auto const& next_working_point = working[working_index + 1];
            auto const next_point_left_edge = rect.x + (next_working_point.x * rect.w) - grabber_radius;

            if (this_point_right_edge < next_point_left_edge) {
                Rect const curve_shaper_rect = {
                    .x = grabber_rect.Right(),
                    .y = rect.y,
                    .w = next_point_left_edge - this_point_right_edge,
                    .h = rect.h,
                };

                auto const inverted = next_working_point.y > working_point.y;

                f32 percent = MapTo01(working_point.curve * (inverted ? -1.0f : 1.0f), -1.0f, 1.0f);

                if (imgui.WasJustActivated(imgui_id, MouseButton::Left))
                    BeginUndoableStep(g.engine, "Curve shape"_s);
                if (imgui.WasJustDeactivated(imgui_id, MouseButton::Left)) EndUndoableStep(g.engine);

                if (imgui.SliderBehaviourFraction({
                        .rect_in_window_coords = curve_shaper_rect,
                        .id = imgui_id,
                        .fraction = percent,
                        .default_fraction = 0.5f,
                        .cfg =
                            {
                                .sensitivity = 500,
                                .slower_with_shift = true,
                                .default_on_modifer = true,
                            },
                    })) {
                    curve_map.points[(usize)working_point.real_index].curve =
                        MapFrom01(percent, -1.0f, 1.0f) * (inverted ? -1.0f : 1.0f);
                    changed_values = true;
                }

                Tooltip(
                    g,
                    imgui_id,
                    curve_shaper_rect,
                    {
                        .tooltip = description,
                        .tooltip_footer =
                            "Drag to change this segment's curve. Shift-drag for fine control. " MODIFIER_KEY_NAME
                            "-click to reset. Double-click to add a point. Right-click for more options."_s,
                        .avoid_r = popup_avoid_r,
                    });

                // Double-click to add point
                if (imgui.ButtonBehaviour(curve_shaper_rect,
                                          imgui_id,
                                          {
                                              .mouse_button = MouseButton::Left,
                                              .event = MouseButtonEvent::DoubleClick,
                                          })) {
                    new_point_at_window_pos = GuiIo().in.Mouse(MouseButton::Left).last_press.point;
                }

                // Right-click
                {
                    auto const right_click_id = imgui.MakeId(SourceLocationHash());

                    if (imgui.ButtonBehaviour(curve_shaper_rect,
                                              imgui_id,
                                              {
                                                  .mouse_button = MouseButton::Right,
                                                  .event = MouseButtonEvent::Up,
                                              })) {
                        imgui.OpenPopupMenu(right_click_id, imgui_id);
                        g.curve_map_add_point_click_pos = GuiIo().in.cursor_pos;
                    }

                    if (g.imgui.IsPopupMenuOpen(right_click_id))
                        DoBoxViewport(
                            g.builder,
                            {
                                .run =
                                    [&](GuiBuilder&) {
                                        auto const root = DoBox(g.builder,
                                                                {
                                                                    .direction = Direction::Column,
                                                                });
                                        if (MenuItem(g.builder,
                                                     root,
                                                     {
                                                         .text = "Add Point"_s,
                                                         .mode = curve_map.points.size ==
                                                                         curve_map.points.Capacity()
                                                                     ? MenuItemOptions::Mode::Disabled
                                                                     : MenuItemOptions::Mode::Active,
                                                         .no_icon_gap = true,
                                                     })
                                                .button_fired) {
                                            new_point_at_window_pos = g.curve_map_add_point_click_pos;
                                        }
                                        append_common_menu_items(root);
                                    },
                                .bounds =
                                    Rect {.pos = g.curve_map_add_point_click_pos}.Expanded(grabber_radius),
                                .imgui_id = right_click_id,
                                .viewport_config = k_default_popup_menu_viewport,
                            });
                }

                auto const shaper_hot = imgui.IsHotOrActive(imgui_id, MouseButton::Left);
                if (shaper_hot) GuiIo().out.wants.cursor_type = CursorType::VerticalArrows;

                // A ring at the middle of the stretch hints that it can be dragged to bend it.
                if ((shaper_hot || curve_shaper_rect.w > WwToPixels(14.0f)) &&
                    next_working_point.y != working_point.y) {
                    auto const middle_x = (working_point.x + next_working_point.x) / 2;
                    f32x2 const ring_pos = {
                        rect.x + (middle_x * rect.w),
                        rect.Bottom() - (CurveMap::ValueAt(working, middle_x) * rect.h),
                    };
                    auto const ring_radius = WwToPixels(1.9f);
                    if (shaper_hot)
                        draw_list.AddGlowCircle(ring_pos,
                                                ring_radius,
                                                ToU32(Col {.c = Col::Highlight200, .alpha = 150}),
                                                WwToPixels(5.0f));
                    draw_list.PathClear();
                    draw_list.PathArcTo(ring_pos, ring_radius, 0, k_tau<f32>);
                    draw_list.PathStroke(
                        ToU32(shaper_hot ? k_graph_handle_hover_col : k_graph_highlight_greyed_out_col),
                        true,
                        CurveLineThickness(shaper_hot ? 1.5f : 1.0f));
                }
            }
        }

        // Point handle
        if (working_point.real_index >= 0) {
            auto const imgui_id = imgui.MakeId(SourceLocationHash());

            // Double-click remove
            if (imgui.ButtonBehaviour(grabber_rect,
                                      imgui_id,
                                      {
                                          .mouse_button = MouseButton::Left,
                                          .event = MouseButtonEvent::DoubleClick,
                                      })) {
                remove_real_index = (usize)working_point.real_index;
            }

            // Right-click menu
            {
                auto const right_click_id = imgui.MakeId(SourceLocationHash());
                DoRightClickMenu(
                    g,
                    {
                        .button_id = imgui_id,
                        .popup_id = right_click_id,
                        .interaction_r = grabber_rect,
                        .do_menu_items =
                            [&](Box root) {
                                if (MenuItem(g.builder, root, {.text = "Remove Point"_s, .no_icon_gap = true})
                                        .button_fired) {
                                    remove_real_index = (usize)working_point.real_index;
                                    imgui.ClearActive();
                                }
                                if (MenuItem(g.builder,
                                             root,
                                             {.text = "Remove All Points"_s, .no_icon_gap = true})
                                        .button_fired) {
                                    remove_real_index = k_remove_all;
                                    imgui.ClearActive();
                                }
                                append_common_menu_items(root);
                            },
                    });
            }

            auto const drag_activation_cfg = ({
                auto cfg = imgui::SliderConfig::k_activation_cfg;
                cfg.cursor_type = CursorType::AllArrows;
                cfg;
            });
            imgui.ButtonBehaviour(grabber_rect, imgui_id, drag_activation_cfg);

            auto& point = curve_map.points[(usize)working_point.real_index];
            auto const& frame_input = GuiIo().in;

            static f32x2 drag_start_cursor_pos;
            static f32x2 point_at_drag_start;

            auto const anchor_drag = [&]() {
                drag_start_cursor_pos = frame_input.cursor_pos;
                point_at_drag_start = {point.x, point.y};
            };

            if (imgui.WasJustActivated(imgui_id, drag_activation_cfg.mouse_button)) {
                BeginUndoableStep(g.engine, "Move curve point"_s);

                // Move the point vertically onto the straight line from bottom-left to top-right.
                if (frame_input.modifiers.Get(ModifierKey::Modifier)) {
                    point.y = point.x;
                    changed_values = true;
                }

                anchor_drag();
            }
            if (imgui.WasJustDeactivated(imgui_id, drag_activation_cfg.mouse_button))
                EndUndoableStep(g.engine);

            if (imgui.IsActive(imgui_id, drag_activation_cfg.mouse_button)) {
                // Re-anchor when fine control is engaged or released so the point doesn't jump.
                if (frame_input.Key(KeyCode::ShiftL).presses.size ||
                    frame_input.Key(KeyCode::ShiftR).presses.size ||
                    frame_input.Key(KeyCode::ShiftL).releases.size ||
                    frame_input.Key(KeyCode::ShiftR).releases.size)
                    anchor_drag();

                if (All(frame_input.cursor_pos != -1)) {
                    auto const slower = frame_input.modifiers.Get(ModifierKey::Shift) ? 4.0f : 1.0f;
                    auto const delta = frame_input.cursor_pos - drag_start_cursor_pos;
                    auto new_pos = f32x2 {
                        point_at_drag_start.x + (delta.x / (rect.w * slower)),
                        point_at_drag_start.y - (delta.y / (rect.h * slower)),
                    };

                    // Don't allow going past the next point.
                    if (working_index + 1 < working.size) {
                        auto const& next_point = working[working_index + 1];
                        if (new_pos.x > next_point.x) new_pos.x = next_point.x;
                    }

                    // Don't allow going past the previous point.
                    if (working_index > 0) {
                        auto const& prev_point = working[working_index - 1];
                        if (new_pos.x < prev_point.x) new_pos.x = prev_point.x;
                    }

                    new_pos = Clamp<f32x2>(new_pos, 0.0f, 1.0f);

                    if (new_pos.x != point.x || new_pos.y != point.y) {
                        point.x = new_pos.x;
                        point.y = new_pos.y;
                        changed_values = true;
                    }
                }
            }

            auto const point_hot = imgui.IsHotOrActive(imgui_id, drag_activation_cfg.mouse_button);
            if (point_hot) {
                auto const guide_col = ToU32(Col {.c = Col::Highlight200, .alpha = 100});
                draw_list.AddHorizontalLine(rect.x, pos.x, pos.y, guide_col, HairlineThickness());
                draw_list.AddVerticalLine(pos.x, pos.y, rect.Bottom(), guide_col, HairlineThickness());
                draw_list.AddGlowCircle(pos,
                                        point_radius,
                                        ToU32(Col {.c = Col::Highlight200, .alpha = 150}),
                                        WwToPixels(5.0f));
            }
            DrawGraphHandle(imgui, pos, point_radius, point_hot ? point_hover_color : point_color);

            Tooltip(g,
                    imgui_id,
                    grabber_rect,
                    {
                        .value_popup = FunctionRef<String()> {[&]() -> String {
                            return Format(g.scratch_arena,
                                          "Velocity: {}\nVolume: {}",
                                          CurveVelocityText(g, point.x),
                                          CurveVolumeText(g, point.y));
                        }},
                        .tooltip = description,
                        .tooltip_footer =
                            "Drag to move the point. Shift-drag for fine control. " MODIFIER_KEY_NAME
                            "-click to reset its height. Double-click to remove it. Right-click for more "
                            "options."_s,
                        .avoid_r = popup_avoid_r,
                    });
        }
    }

    if (remove_real_index) {
        if (*remove_real_index == k_remove_all)
            curve_map.Clear();
        else
            curve_map.RemoveIndex(*remove_real_index);
        RecordUndoableStep(g.engine,
                           *remove_real_index == k_remove_all ? "Remove all curve points"_s
                                                              : "Remove curve point"_s);
    }

    if (new_point_at_window_pos) {
        auto const new_point = Clamp<f32x2>(
            f32x2 {
                (new_point_at_window_pos->x - rect.x) / rect.w,
                1.0f - ((new_point_at_window_pos->y - rect.y) / rect.h),
            },
            0.0f,
            1.0f);

        curve_map.AddPoint({new_point.x, new_point.y, 0});
        RecordUndoableStep(g.engine, "Add curve point"_s);
    }

    if (changed_values) curve_map.RenderCurveToLookupTable();

    if (velocity_marker) {
        auto const value = curve_map.ValueAt(working, *velocity_marker);
        f32x2 const marker_pos = {rect.x + (*velocity_marker * rect.w), rect.y + (rect.h * (1.0f - value))};
        auto const marker_col = ToU32(k_voice_marker_col);

        draw_list.AddHorizontalLine(rect.x,
                                    marker_pos.x,
                                    marker_pos.y,
                                    ChangeAlpha(marker_col, 0.4f),
                                    HairlineThickness());
        DrawVoiceMarkerLine(imgui, marker_pos, rect.h * value, rect.x, k_nullopt, {});
        draw_list.AddGlowCircle(marker_pos,
                                WwToPixels(2.0f),
                                ChangeAlpha(marker_col, 0.6f),
                                WwToPixels(4.0f));
        draw_list.AddCircleFilled(marker_pos, WwToPixels(2.0f), marker_col);
    }
}
