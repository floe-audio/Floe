// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/elements/gui_element_drawing.hpp"

#include <IconsFontAwesome6.h>

#include "base/foundation/foundation.hpp"

#include "gui/elements/gui_constants.hpp"
#include "gui/framework/colours.hpp"
#include "gui/framework/fonts.hpp"
#include "gui/framework/gui_builder.hpp"
#include "gui/framework/gui_imgui.hpp"

void DrawDropShadow(DrawList& draw_list, Rect r, DropShadowOptions const& options) {
    draw_list.AddDropShadow(r.Min(),
                            r.Max(),
                            ChangeAlpha(ToU32({.c = Col::Black, .alpha = 99}), options.opacity),
                            WwToPixels(options.blur_radius_ww),
                            options.rounding.ValueOr(WwToPixels(k_corner_rounding)));
}

// Opaque light colours are only used on GuiSurface::Light. Everything else sits on something dark.
static bool IsLightSurfaceColour(u32 colour) {
    return (colour >> k_alpha_shift) == 0xff && RelativeLuminance(colour) > 0.4f;
}

[[maybe_unused]] static void DrawInsetShade(imgui::Context const& imgui,
                                            Rect r,
                                            f32 rounding,
                                            Corners rounded_corners,
                                            u8 alpha,
                                            f32 height_ww = 6.0f) {
    Rect const shade_r {.xywh = {r.x, r.y, r.w, Min(WwToPixels(height_ww), r.h / 2)}};
    imgui.draw_list->AddRectFilled(shade_r,
                                   Brush::Vertical(shade_r, {WebHex(0x000000, alpha), WebHex(0x000000, 0)}),
                                   rounding,
                                   rounded_corners & 0b1100);
}

// On GuiSurface::Light a control is told apart by its lightness against the panel: lighter is raised and
// pressable, darker is sunk and holds a value. A hairline edge gives it its shape; the rest is only a hint
// of depth.
static void
DrawLightControlSurface(imgui::Context const& imgui, Rect r, ControlSurfaceOptions const& options) {
    auto const sunk = options.inset || options.pressed;
    auto const hairline = HairlineThickness();

    if constexpr (FLOE_GUI_EFFECTS) {
        if (options.pressed)
            imgui.draw_list->AddRectFilled(r,
                                           WebHex(0x000000, 15),
                                           options.rounding,
                                           options.rounded_corners);

        if (sunk)
            DrawInsetShade(imgui, r, options.rounding, options.rounded_corners, 10, 3.0f);
        else
            imgui.draw_list->AddRectFilled(r,
                                           Brush::Vertical(r, {WebHex(0x000000, 0), WebHex(0x000000, 5)}),
                                           options.rounding,
                                           options.rounded_corners);

        // Under the bottom edge: light catching the lip of a sunk control, or the shadow of a raised one.
        imgui.draw_list->AddHorizontalLine(r.x + options.rounding,
                                           r.Right() - options.rounding,
                                           r.Bottom() + (hairline / 2),
                                           sunk ? WebHex(0xffffff, 153)
                                                : WebHex(0x000000, options.emphasised ? 18 : 10),
                                           hairline);
    }

    auto const edge_top_alpha = (u8)(sunk ? (options.emphasised ? 64 : 38) : (options.emphasised ? 64 : 48));
    auto const edge_bottom_alpha =
        (u8)(sunk ? (options.emphasised ? 48 : 31) : (options.emphasised ? 80 : 64));
    if constexpr (FLOE_GUI_EFFECTS) {
        imgui.draw_list->AddRect(
            r,
            Brush::Vertical(r, {WebHex(0x000000, edge_top_alpha), WebHex(0x000000, edge_bottom_alpha)}),
            options.rounding,
            options.rounded_corners,
            hairline);
    } else {
        imgui.draw_list->AddRect(r,
                                 WebHex(0x000000, (u8)((edge_top_alpha + edge_bottom_alpha) / 2)),
                                 options.rounding,
                                 options.rounded_corners,
                                 hairline);
    }
}

void DrawControlSurface(imgui::Context const& imgui,
                        Rect r,
                        u32 colour,
                        ControlSurfaceOptions const& options) {
    imgui.draw_list->AddRectFilled(r, colour, options.rounding, options.rounded_corners);

    if (IsLightSurfaceColour(colour)) {
        DrawLightControlSurface(imgui, r, options);
        return;
    }

    if constexpr (FLOE_GUI_EFFECTS) {
        if (options.inset) {
            DrawInsetShade(imgui, r, options.rounding, options.rounded_corners, 40);
            return;
        }

        // Lit from above: the surface shades a little towards its bottom, and its top edge catches the light,
        // fading to the hint of a border around the rest. At rest it is nearly flat: little more than a faint
        // outline.
        GradientStop const shade_stops[] {
            {0.0f, WebHex(0xffffff, options.emphasised ? 9 : 3)},
            {0.5f, WebHex(0x808080, 0)},
            {1.0f, WebHex(0x000000, options.emphasised ? 16 : 5)},
        };
        imgui.draw_list->AddRectFilled(r,
                                       Brush::Vertical(r, Gradient {shade_stops}),
                                       options.rounding,
                                       options.rounded_corners);
        GradientStop const edge_stops[] {
            {0.0f, WebHex(0xffffff, options.emphasised ? 34 : 9)},
            {0.6f, WebHex(0xffffff, options.emphasised ? 9 : 7)},
            {1.0f, WebHex(0xffffff, options.emphasised ? 9 : 7)},
        };
        imgui.draw_list->AddRect(r,
                                 Brush::Vertical(r, Gradient {edge_stops}),
                                 options.rounding,
                                 options.rounded_corners,
                                 HairlineThickness());
    }
}

void DrawTabTrack(imgui::Context const& imgui, Rect r) {
    if constexpr (FLOE_GUI_EFFECTS) DrawInsetShade(imgui, r, 0, 0, 10, 4.0f);
    auto const hairline = HairlineThickness();
    imgui.draw_list->AddHorizontalLine(r.x,
                                       r.Right(),
                                       r.Bottom() - (hairline / 2),
                                       ToU32({.c = Col::Surface0}),
                                       hairline);
}

void DrawSelectedTabEdge(imgui::Context const& imgui, Rect r) {
    auto const rounding = WwToPixels(k_corner_rounding);
    auto const hairline = HairlineThickness();

    // The tab is open at the bottom, where it joins the panel.
    imgui.draw_list->PushClipRect(r, true);
    imgui.draw_list->AddRect({.xywh = {r.x, r.y, r.w, r.h + rounding + hairline}},
                             ToU32({.c = Col::Surface0}),
                             rounding,
                             0b1100,
                             hairline);
    imgui.draw_list->PopClipRect();

    if constexpr (FLOE_GUI_EFFECTS)
        imgui.draw_list->AddHorizontalLine(r.x + rounding,
                                           r.Right() - rounding,
                                           r.y + (hairline * 1.5f),
                                           WebHex(0xffffff, 255),
                                           hairline);
}

void DrawGraphBackground(imgui::Context const& imgui, Rect window_r, u32 colour) {
    auto const rounding = WwToPixels(k_corner_rounding);
    imgui.draw_list->AddRectFilled(window_r, colour, rounding);

    if constexpr (FLOE_GUI_EFFECTS) {
        // A subtle inset: shade falling from the top edge, and a faint light line along the bottom.
        DrawInsetShade(imgui, window_r, rounding, 0b1111, 40);
        auto const edge_thickness = HairlineThickness();
        imgui.draw_list->AddHorizontalLine(window_r.x + rounding,
                                           window_r.Right() - rounding,
                                           window_r.Bottom() - (edge_thickness / 2),
                                           WebHex(0xffffff, 12),
                                           edge_thickness);
    }
}

void DrawGraphArea(imgui::Context const& imgui, Span<f32x2 const> points, f32 baseline_y, u32 colour) {
    if constexpr (FLOE_GUI_EFFECTS) {
        // Strongest against the curve, fading to the baseline.
        imgui.draw_list->AddAreaFilled(points,
                                       baseline_y,
                                       ChangeAlpha(colour, 1.35f),
                                       ChangeAlpha(colour, 0.4f));
    } else {
        imgui.draw_list->AddAreaFilled(points, baseline_y, colour);
    }
}

void DrawGraphLineGlow(imgui::Context const& imgui,
                       Span<f32x2 const> points,
                       u32 line_colour,
                       f32 line_thickness) {
    if constexpr (FLOE_GUI_EFFECTS) {
        imgui.draw_list->AddPolylineGlow(points,
                                         ChangeAlpha(line_colour, 0.07f),
                                         false,
                                         line_thickness,
                                         WwToPixels(5.0f));
    }
}

void DrawGraphHandle(imgui::Context const& imgui, f32x2 pos, f32 radius, u32 colour) {
    if constexpr (FLOE_GUI_EFFECTS)
        imgui.draw_list->AddCircleFilled(pos, radius + Max(1.0f, radius * 0.25f), WebHex(0x000000, 50));
    imgui.draw_list->AddCircleFilled(pos, radius, colour);
}

void DrawResizeCornerGrip(imgui::Context const& imgui, Rect r, u32 colour) {
    auto const glyph_size = Min(r.w, r.h);
    auto const bottom_right = r.BottomRight();
    for (auto const step : Range(3)) {
        auto const offset = glyph_size * ((f32)step + 1) / 3.5f;
        imgui.draw_list->AddLine(bottom_right - f32x2 {offset, 0},
                                 bottom_right - f32x2 {0, offset},
                                 colour,
                                 WwToPixels(1.0f));
    }
}

void DrawVoiceMarkerLine(imgui::Context const& imgui,
                         f32x2 pos,
                         f32 height,
                         f32 left_min,
                         Optional<Line> upper_line_opt,
                         VoiceMarkerLineOptions const& options) {
    {
        f32 const tail_size = Min(pos.x - left_min, WwToPixels(8.0f));

        if (tail_size > 1) {
            auto const darkened_col = ChangeBrightness(options.col, 0.7f);
            auto const col = ChangeAlpha(darkened_col, options.opacity * 0.25f);
            auto const transparent_col = WithAlphaU8(darkened_col, 0);

            if (upper_line_opt) {
                auto& upper_line = *upper_line_opt;
                auto p0 = upper_line.IntersectionWithVerticalLine(pos.x - tail_size).ValueOr(upper_line.a);
                auto p1 = pos;
                auto p2 = pos + f32x2 {0, height};
                auto p3 = pos + f32x2 {p0.x - pos.x, height};

                imgui.draw_list
                    ->AddQuadFilledMultiColor(p0, p1, p2, p3, transparent_col, col, col, transparent_col);
            } else {
                auto left = Max(left_min, pos.x - tail_size);

                imgui.draw_list->AddRectFilledMultiColor({left, pos.y},
                                                         pos + f32x2 {0, height},
                                                         transparent_col,
                                                         col,
                                                         col,
                                                         transparent_col);
            }
        }
    }

    auto const col = ChangeAlpha(options.col, options.opacity);
    imgui.draw_list->AddVerticalLine(pos.x, pos.y, pos.y + height, col, HairlineThickness());
}

void DrawParameterTextInput(imgui::Context const& imgui,
                            Rect r,
                            imgui::TextInputResult const& result,
                            DrawParameterTextInputOptions const& options) {
    auto const font = imgui.draw_list->fonts.Current();

    auto const text_pos = result.text_pos;
    auto const w = Max(r.w, font->CalcTextSize(result.text, {}).x);
    Rect const background_r {.xywh {r.CentreX() - (w / 2), text_pos.y, w, font->font_size}};
    auto const rounding = WwToPixels(k_corner_rounding);

    auto const dark_mode = NeedsDarkModeColours(options.surface);
    auto const back_col = ToU32(Col {.c = Col::Background2, .dark_mode = dark_mode});
    auto const border_col = ToU32(Col {.c = Col::Overlay1, .dark_mode = dark_mode});
    auto const selection_col = ToU32(Col {.c = Col::Highlight, .alpha = (u8)(dark_mode ? 73 : 128)});
    auto const cursor_col = ToU32(Col {.c = Col::Text, .dark_mode = dark_mode});
    auto const text_col = dark_mode ? ToU32(k_glass_text_col) : ToU32(Col {.c = Col::Text});

    imgui.draw_list->AddRectFilled(background_r, back_col, rounding);
    if (options.draw_border) imgui.draw_list->AddRect(background_r, border_col, rounding);

    if (result.HasSelection()) {
        imgui::TextInputResult::SelectionIterator it {.imgui = imgui};
        while (auto rect = result.NextSelectionRect(it))
            imgui.draw_list->AddRectFilled(*rect, selection_col);
    }

    if (result.cursor_rect) imgui.draw_list->AddRectFilled(*result.cursor_rect, cursor_col);

    imgui.draw_list->AddText(text_pos, text_col, result.text, {});
}

void DrawTextInput(imgui::Context& imgui,
                   imgui::TextInputResult const& result,
                   DrawTextInputConfig const& config) {
    if (result.clip_rect) imgui.PushRectToCurrentScissorStack(*result.clip_rect);
    DEFER {
        if (result.clip_rect) imgui.PopRectFromCurrentScissorStack();
    };

    if (result.HasSelection()) {
        imgui::TextInputResult::SelectionIterator it {imgui};
        auto const selection_col = ToU32(config.selection_col);
        while (auto const r = result.NextSelectionRect(it))
            imgui.draw_list->AddRectFilled(*r, selection_col);
    }

    if (result.cursor_rect) imgui.draw_list->AddRectFilled(*result.cursor_rect, ToU32(config.cursor_col));

    auto const text_col = WithAlphaU8(ToU32(config.text_col), result.is_placeholder ? 140 : 255);
    if (result.visual_rows.size) {
        auto const font_size = imgui.draw_list->fonts.Current()->font_size;
        for (auto const row_index : Range(result.visual_rows.size))
            imgui.draw_list->AddText(result.text_pos + f32x2 {0, (f32)row_index * font_size},
                                     text_col,
                                     result.visual_rows[row_index],
                                     {});
    } else {
        imgui.draw_list->AddText(result.text_pos,
                                 text_col,
                                 result.text,
                                 {.wrap_width = result.multiline_wrap_width});
    }
}

// The width is filled by the knob. The height is not actually used.
void DrawKnob(imgui::Context& imgui, imgui::Id id, Rect r, f32 percent, DrawKnobOptions const& options) {
    auto const c = f32x2 {r.CentreX(), r.y + (r.w / 2)};
    auto const outer_arc_percent = options.outer_arc_percent.ValueOr(percent);
    auto const start_radians = (3 * k_pi<>) / 4;
    auto const end_radians = k_tau<> + (k_pi<> / 4);
    auto const delta = end_radians - start_radians;
    auto const angle = start_radians + ((1 - percent) * delta);
    auto const angle2 = start_radians + (outer_arc_percent * delta);
    ASSERT(percent >= 0 && percent <= 1);
    ASSERT(outer_arc_percent >= 0 && outer_arc_percent <= 1);
    ASSERT(angle >= start_radians && angle <= end_radians);

    auto inner_arc_col = ToU32({.c = Col::White, .alpha = 168});
    auto bright_arc_col = options.highlight_col;
    if (options.greyed_out) {
        bright_arc_col = WithAlphaU8(bright_arc_col, 105);
        inner_arc_col = ToU32({.c = Col::White, .alpha = 40});
    }
    auto line_col = options.line_col;
    auto const is_hot_or_active =
        !options.is_fake && !options.greyed_out && (imgui.IsHot(id) || imgui.IsActive(id, MouseButton::Left));
    if (is_hot_or_active) {
        inner_arc_col = ToU32({.c = Col::White, .alpha = 205});
        line_col = ToU32({.c = Col::White});
    }

    // outer arc
    auto const outer_arc_thickness = WwToPixels(2.6f);
    auto const outer_arc_radius_mid = r.w * 0.5f;
    auto const empty_outer_arc_col = ToU32({.c = Col::White, .alpha = 30});
    if (!options.overload_position) {
        imgui.draw_list->PathArcTo(c,
                                   outer_arc_radius_mid - (outer_arc_thickness / 2),
                                   start_radians,
                                   end_radians);
        imgui.draw_list->PathStroke(empty_outer_arc_col, false, outer_arc_thickness);
    } else {
        auto const overload_radians = start_radians + (delta * *options.overload_position);
        auto const radians_per_px = k_tau<> * r.w / 2;
        auto const desired_px_width = 15;
        auto const overload_radians_end = overload_radians + (desired_px_width / radians_per_px);

        {
            imgui.draw_list->PathArcTo(c,
                                       outer_arc_radius_mid - (outer_arc_thickness / 2),
                                       start_radians,
                                       overload_radians);
            imgui.draw_list->PathStroke(empty_outer_arc_col, false, outer_arc_thickness);
        }

        {
            auto const gain_thickness = outer_arc_thickness;
            imgui.draw_list->PathArcTo(c,
                                       outer_arc_radius_mid - (gain_thickness / 2) +
                                           (gain_thickness - outer_arc_thickness),
                                       overload_radians_end,
                                       end_radians);
            imgui.draw_list->PathStroke(ToU32({.c = Col::White, .alpha = 53}), false, gain_thickness);
        }
    }

    if (!options.is_fake) {
        auto const arc_radius = outer_arc_radius_mid - (outer_arc_thickness / 2);
        if (!options.bidirectional) {
            imgui.draw_list->PathArcTo(c, arc_radius, start_radians, angle2);
        } else {
            auto const mid_radians = start_radians + (delta / 2);
            imgui.draw_list->PathArcTo(c, arc_radius, Min(mid_radians, angle2), Max(mid_radians, angle2));
        }

        if constexpr (FLOE_GUI_EFFECTS) {
            if (!options.greyed_out) {
                // The glow is brightest at the value, fading back along the arc.
                auto const tip = c + (f32x2 {Cos(angle2), Sin(angle2)} * arc_radius);
                auto const glow_col = ChangeAlpha(bright_arc_col, is_hot_or_active ? 0.25f : 0.05f);
                imgui.draw_list->AddPolylineGlow(
                    imgui.draw_list->path,
                    Brush::Radial(tip, r.w * 0.8f, {glow_col, glow_col & k_alpha_mask_inv}),
                    false,
                    outer_arc_thickness,
                    WwToPixels(8.0f));
            }
            imgui.draw_list->AddPolyline(imgui.draw_list->path, bright_arc_col, false, outer_arc_thickness);

            // A thin, lighter line down the middle of the arc.
            imgui.draw_list->PathStroke(WithAlphaU8(LerpColours(bright_arc_col, WebHex(0xffffff), 0.4f),
                                                    (u8)(bright_arc_col >> k_alpha_shift)),
                                        false,
                                        outer_arc_thickness * 0.4f);
        } else {
            imgui.draw_list->PathStroke(bright_arc_col, false, outer_arc_thickness);
        }
    }

    // inner arc
    struct InnerRing {
        f32 inner_radius;
        f32 outer_radius;
    };
    auto const inner_ring = ({
        InnerRing ring;
        if constexpr (FLOE_GUI_EFFECTS) {
            // Proportional to the knob so that it keeps the same shape at every size.
            auto const space_inside_outer_arc = outer_arc_radius_mid - outer_arc_thickness;
            ring.outer_radius = space_inside_outer_arc * 0.8f;
            ring.inner_radius = ring.outer_radius * 0.42f;
        } else {
            auto const mid = outer_arc_radius_mid - WwToPixels(9.2f);
            auto const half_thickness = WwToPixels(5.6f) / 2;
            ring.outer_radius = mid + half_thickness;
            ring.inner_radius = mid - half_thickness;
        }
        ring;
    });
    auto const inner_arc_radius_mid = (inner_ring.inner_radius + inner_ring.outer_radius) / 2;
    auto const inner_arc_thickness = inner_ring.outer_radius - inner_ring.inner_radius;
    imgui.draw_list->PathArcTo(c, inner_arc_radius_mid, start_radians, end_radians);
    if constexpr (FLOE_GUI_EFFECTS) {
        auto const inner_arc_bounds =
            Rect {.xywh = {r.x, c.y - inner_ring.outer_radius, r.w, inner_ring.outer_radius * 2}};
        imgui.draw_list->PathStroke(
            Brush::Vertical(inner_arc_bounds,
                            {ChangeAlpha(inner_arc_col, 0.78f), ChangeAlpha(inner_arc_col, 0.62f)}),
            false,
            inner_arc_thickness);

        // Subtle edges: light catching the top of the ring, and a faint dark line along its inside.
        auto const edge_thickness = Max(1.0f, inner_arc_thickness * 0.1f);
        GradientStop const top_light_stops[] {
            {0.0f, WebHex(0xffffff, 95)},
            {0.45f, WebHex(0xffffff, 0)},
            {1.0f, WebHex(0xffffff, 0)},
        };
        if (!options.greyed_out) {
            imgui.draw_list->PathArcTo(c,
                                       inner_ring.outer_radius - (edge_thickness / 2),
                                       start_radians,
                                       end_radians);
            imgui.draw_list->PathStroke(Brush::Vertical(inner_arc_bounds, Gradient {top_light_stops}),
                                        false,
                                        edge_thickness);
        }
        imgui.draw_list->PathArcTo(c,
                                   inner_ring.inner_radius + (edge_thickness / 2),
                                   start_radians,
                                   end_radians);
        imgui.draw_list->PathStroke(WebHex(0x000000, 40), false, edge_thickness);
    } else {
        imgui.draw_list->PathStroke(inner_arc_col, false, inner_arc_thickness);
    }

    // cursor
    if (!options.is_fake) {
        f32x2 const direction {Sin(angle - (k_pi<> / 2)), Cos(angle - (k_pi<> / 2))};
        if constexpr (FLOE_GUI_EFFECTS) {
            // Sized to the ring, with its rounded ends kept inside the ring.
            auto const line_weight = Max(1.5f, inner_arc_thickness * 0.32f);
            auto const end_inset = line_weight * 0.3f;
            auto const outer_point = c + (direction * (inner_ring.outer_radius - end_inset));
            auto const inner_point = c + (direction * (inner_ring.inner_radius + end_inset));
            imgui.draw_list->AddLine(inner_point,
                                     outer_point,
                                     WebHex(0x000000, 50),
                                     line_weight + Max(1.0f, line_weight * 0.3f),
                                     LineCap::Round);
            imgui.draw_list->AddLine(inner_point, outer_point, line_col, line_weight, LineCap::Round);
        } else {
            auto const outer_point = c + (direction * inner_ring.outer_radius);
            auto const inner_point = c + (direction * inner_ring.inner_radius);
            imgui.draw_list->AddLine(inner_point, outer_point, line_col, WwToPixels(2.3f));
        }
    }

    // voice blips: thin radial ticks across the outer arc, same colour as waveform voice markers
    if (!options.is_fake) {
        auto const blip_col = ToU32(k_voice_marker_col);
        auto const blip_arc_radius = outer_arc_radius_mid - (outer_arc_thickness / 2);
        auto const blip_half_length = outer_arc_thickness / 2;
        for (auto const blip : options.voice_blips_01) {
            auto const blip_angle = start_radians + (Clamp01(blip) * delta);
            f32x2 const direction {Cos(blip_angle), Sin(blip_angle)};
            auto const inner_radius = blip_arc_radius - blip_half_length;
            auto const outer_radius = blip_arc_radius + blip_half_length;
            imgui.draw_list->AddLine(c + (direction * f32x2 {inner_radius, inner_radius}),
                                     c + (direction * f32x2 {outer_radius, outer_radius}),
                                     blip_col,
                                     WwToPixels(1.0f));
        }
    }
}

void DrawVerticalSlider(imgui::Context& imgui,
                        imgui::Id id,
                        Rect r,
                        f32 percent,
                        DrawVerticalSliderOptions const& options) {
    ASSERT(percent >= 0 && percent <= 1);

    auto const rounding = WwToPixels(k_corner_rounding);
    auto const is_interacting =
        !options.is_fake && (imgui.IsHot(id) || imgui.IsActive(id, MouseButton::Left));

    struct SliderGeometry {
        f32 channel_width;
        f32 handle_height;
        f32 handle_pad;
        f32 handle_rounding;
    };
    auto const geometry = ({
        SliderGeometry g;
        if constexpr (FLOE_GUI_EFFECTS) {
            // Proportional to the slider so that it keeps the same shape at every size.
            g.channel_width = r.w * 0.25f;
            g.handle_height = r.w * 0.5f;
            g.handle_pad = r.w * 0.0625f;
            g.handle_rounding = r.w * 0.0625f;
        } else {
            g.channel_width = WwToPixels(4.0f);
            g.handle_height = WwToPixels(8.0f);
            g.handle_pad = WwToPixels(1.0f);
            g.handle_rounding = WwToPixels(1.0f);
        }
        g;
    });

    // Thin channel background (centred within the full rect)
    auto const channel_col = ToU32({.c = Col::Black, .alpha = 80});
    auto const channel_width = geometry.channel_width;
    auto const channel_x = r.x + ((r.w - channel_width) / 2);
    Rect const channel_r {.x = channel_x, .y = r.y, .w = channel_width, .h = r.h};
    imgui.draw_list->AddRectFilled(channel_r, channel_col, rounding);

    // Handle dimensions
    auto const handle_height = geometry.handle_height;
    auto const handle_pad = geometry.handle_pad;
    auto const usable_height = r.h - handle_height;
    auto const handle_y = r.y + ((1 - percent) * usable_height);

    // Highlight fill inside the channel showing the modulated value
    if (!options.is_fake) {
        auto const handle_centre_y = handle_y + (handle_height / 2);
        auto highlight_col = options.highlight_col;
        if (options.greyed_out) highlight_col = WithAlphaU8(highlight_col, 105);

        auto const fill_top = ({
            f32 y;
            if (options.modulation_percent) {
                // Modulation: fill from modulated position to bottom of channel
                auto const mod_percent = Clamp(*options.modulation_percent, 0.0f, 1.0f);
                y = Max(r.y + ((1 - mod_percent) * usable_height) + (handle_height / 2), channel_r.y);
            } else {
                // No modulation: fill from handle to bottom of channel
                y = handle_centre_y;
            }
            y;
        });
        auto const fill_bottom = channel_r.Bottom();
        if (fill_bottom > fill_top) {
            if constexpr (FLOE_GUI_EFFECTS) {
                auto const centre_x = channel_r.CentreX();
                if (!options.greyed_out) {
                    // The glow is brightest at the value, fading down the fill.
                    f32x2 const tip {centre_x, fill_top};
                    auto const glow_col = ChangeAlpha(highlight_col, is_interacting ? 0.25f : 0.05f);
                    f32x2 const glow_line[] {tip, {centre_x, fill_bottom}};
                    imgui.draw_list->AddPolylineGlow(
                        glow_line,
                        Brush::Radial(tip, r.w * 2.5f, {glow_col, glow_col & k_alpha_mask_inv}),
                        false,
                        channel_width,
                        r.w * 0.4f);
                }
            }

            Corners const corners = (options.modulation_percent && fill_top <= channel_r.y) ? 0b1111 : 0b0011;
            imgui.draw_list->AddRectFilled(f32x2 {channel_r.x, fill_top},
                                           f32x2 {channel_r.Right(), fill_bottom},
                                           highlight_col,
                                           rounding,
                                           corners);

            if constexpr (FLOE_GUI_EFFECTS) {
                // A thin, lighter line down the middle of the fill.
                auto const line_width = channel_width * 0.4f;
                auto const inset = line_width / 2;
                if (fill_bottom - fill_top > line_width) {
                    imgui.draw_list->AddLine(f32x2 {channel_r.CentreX(), fill_top + inset},
                                             f32x2 {channel_r.CentreX(), fill_bottom - inset},
                                             WithAlphaU8(LerpColours(highlight_col, WebHex(0xffffff), 0.4f),
                                                         (u8)(highlight_col >> k_alpha_shift)),
                                             line_width,
                                             LineCap::Round);
                }
            }
        }
    }

    // Voice blips: thin horizontal lines across the channel, same colour as waveform voice markers. Drawn
    // before the handle so they pass underneath it. Pixel-snapped filled rects rather than AddLine so that
    // anti-aliasing doesn't feather them past the channel edges.
    if (!options.is_fake) {
        auto const blip_col = ToU32(k_voice_marker_col);
        auto const blip_thickness = Max(1.0f, Round(WwToPixels(1.0f)));
        auto const blip_left = Round(channel_r.x);
        auto const blip_right = Round(channel_r.Right());
        for (auto const blip : options.voice_blips_01) {
            auto const blip_y = Round(r.y + ((1 - Clamp01(blip)) * usable_height) + (handle_height / 2) -
                                      (blip_thickness / 2));
            imgui.draw_list->AddRectFilled(f32x2 {blip_left, blip_y},
                                           f32x2 {blip_right, blip_y + blip_thickness},
                                           blip_col);
        }
    }

    // Handle (wider than the channel)
    if (!options.is_fake) {
        Rect const handle_r {
            .x = r.x + handle_pad,
            .y = handle_y,
            .w = r.w - (handle_pad * 2),
            .h = handle_height,
        };

        auto handle_col = options.line_col;
        if (is_interacting) handle_col = ToU32({.c = Col::White});

        // Handle drop shadow
        auto const handle_rounding = geometry.handle_rounding;
        auto const shadow_offset = WwToPixels(1.0f);
        auto const shadow_col = ToU32({.c = Col::Black, .alpha = 60});
        Rect const shadow_r {
            .x = handle_r.x,
            .y = handle_r.y + shadow_offset,
            .w = handle_r.w,
            .h = handle_r.h,
        };
        imgui.draw_list->AddRectFilled(shadow_r, shadow_col, handle_rounding);

        if constexpr (FLOE_GUI_EFFECTS) {
            imgui.draw_list->AddRectFilled(
                handle_r,
                Brush::Vertical(handle_r, {handle_col, LerpColours(handle_col, WebHex(0x000000), 0.07f)}),
                handle_rounding);

            // Subtle edges: light catching the top of the handle, and a faint dark line along its bottom.
            auto const edge_thickness = Max(1.0f, handle_r.h * 0.1f);
            auto const edge_inset = handle_rounding;
            imgui.draw_list->AddLine(f32x2 {handle_r.x + edge_inset, handle_r.y + (edge_thickness / 2)},
                                     f32x2 {handle_r.Right() - edge_inset, handle_r.y + (edge_thickness / 2)},
                                     WebHex(0xffffff, 95),
                                     edge_thickness);
            imgui.draw_list->AddLine(
                f32x2 {handle_r.x + edge_inset, handle_r.Bottom() - (edge_thickness / 2)},
                f32x2 {handle_r.Right() - edge_inset, handle_r.Bottom() - (edge_thickness / 2)},
                WebHex(0x000000, 40),
                edge_thickness);

            // Centre groove, sized to the handle with its rounded ends kept inside it.
            auto const groove_weight = Max(1.0f, handle_r.h * 0.14f);
            auto const groove_inset = (handle_r.w * 0.16f) + (groove_weight / 2);
            auto const groove_y = handle_r.y + (handle_r.h / 2);
            imgui.draw_list->AddLine(f32x2 {handle_r.x + groove_inset, groove_y},
                                     f32x2 {handle_r.Right() - groove_inset, groove_y},
                                     WithAlphaU8(channel_col, 120),
                                     groove_weight,
                                     LineCap::Round);
        } else {
            // Handle body
            imgui.draw_list->AddRectFilled(handle_r, handle_col, handle_rounding);

            // Centre groove line on the handle
            auto const groove_y = handle_r.y + (handle_r.h / 2);
            auto const groove_inset = WwToPixels(1.5f);
            auto const groove_col = WithAlphaU8(channel_col, 120);
            imgui.draw_list->AddHorizontalLine(handle_r.x + groove_inset,
                                               handle_r.Right() - groove_inset,
                                               groove_y,
                                               groove_col,
                                               WwToPixels(1.0f));
        }
    }
}

static constexpr Col k_meter_back_col {.c = Col::Black, .alpha = 56};
static constexpr Col k_meter_good_col {.c = Col::LimeGreen, .alpha = 201};
static constexpr Col k_meter_warning_col {.c = Col::Yellow};
static constexpr Col k_meter_overload_col {.c = Col::Red};
static constexpr Col k_meter_clipping_col {.c = Col::Error};

// Meter channels are narrow, so their rounding is scaled down to suit.
static f32 MeterChannelRounding(s32 channel_width) {
    auto const rounding_full = WwToPixels(k_corner_rounding);
    if constexpr (FLOE_GUI_EFFECTS) return Min(rounding_full, (f32)channel_width * 0.3f);
    return channel_width < (s32)(rounding_full * 2) ? 0.0f : rounding_full;
}

void DrawPeakMeter(imgui::Context& imgui,
                   Rect r,
                   StereoPeakMeter const* level,
                   DrawPeakMeterOptions const& options) {
    ASSERT(level);

    // Snap origin to pixel boundary. All positions below are origin + integer offset.
    auto const origin_x = Round(r.x);
    auto const origin_y = Round(r.y);
    auto const total_w = (s32)Round(r.w);
    auto const total_h = (s32)Round(r.h);

    auto const k_max_db = options.max_db;
    auto const k_min_db = options.min_db;

    // All layout values as integer pixel offsets.
    auto const marker_w = (s32)WwToPixels(5.7f);
    auto const marker_pad = (s32)WwToPixels(1.8f);
    auto const pad_left = options.show_db_markers ? marker_w : 0;
    auto const pad_right = options.show_db_markers ? marker_w : 0;
    auto const meter_w = total_w - pad_left - pad_right;
    auto const gap = options.gap_px;
    constexpr auto k_num_channels = 2;

    auto const chan_w = (meter_w - gap) / 2;
    s32 const chan_xs[2] = {pad_left, pad_left + chan_w + gap};

    auto const rounding = MeterChannelRounding(chan_w);

    // Segment boundaries as integer y-offsets from origin.
    auto const top_seg_y = (s32)((1 - MapTo01(0.0f, k_min_db, k_max_db)) * (f32)total_h);
    auto const mid_seg_y =
        (s32)((1 - MapTo01(options.yellow_zone_min_db, k_min_db, k_max_db)) * (f32)total_h);

    // Background channels. The region above 0dB gets a subtly brighter background to hint at the overload
    // range. The two regions are drawn adjacent (not overlaid) so the translucent background isn't
    // double-blended.
    auto const back_col = ToU32(k_meter_back_col);
    if (options.show_warning_zones) {
        // The region above 0dB gets a subtly brighter background to hint at the overload range. The two
        // regions are drawn adjacent (not overlaid) so the translucent background isn't double-blended.
        auto const top_back_col = ToU32({.c = Col::Black, .alpha = 44});
        auto const split_y = Clamp(top_seg_y, 0, total_h);
        for (auto const chan_index : Range(k_num_channels)) {
            auto const cx = chan_xs[chan_index];
            auto const x0 = origin_x + (f32)cx;
            auto const x1 = origin_x + (f32)(cx + chan_w);

            // Above 0dB (rounded top corners).
            if (split_y > 0)
                imgui.draw_list->AddRectFilled(f32x2 {x0, origin_y},
                                               f32x2 {x1, origin_y + (f32)split_y},
                                               top_back_col,
                                               rounding,
                                               0b1100);
            // Below 0dB (rounded bottom corners).
            if (split_y < total_h)
                imgui.draw_list->AddRectFilled(f32x2 {x0, origin_y + (f32)split_y},
                                               f32x2 {x1, origin_y + (f32)total_h},
                                               back_col,
                                               rounding,
                                               0b0011);
        }
    } else {
        for (auto const chan_index : Range(k_num_channels)) {
            auto const cx = chan_xs[chan_index];
            auto const x0 = origin_x + (f32)cx;
            auto const x1 = origin_x + (f32)(cx + chan_w);
            imgui.draw_list->AddRectFilled(f32x2 {x0, origin_y},
                                           f32x2 {x1, origin_y + (f32)total_h},
                                           back_col,
                                           rounding,
                                           0b1111);
        }
    }

    // dB markers.
    if (options.show_db_markers) {
        auto draw_marker = [&](f32 db, bool bold) {
            auto const y = (s32)((1 - MapTo01(db, k_min_db, k_max_db)) * (f32)total_h);
            auto const col = ToU32({.c = Col::White, .alpha = (u8)(bold ? 84 : 36)});
            imgui.draw_list->AddHorizontalLine(origin_x,
                                               origin_x + (f32)(marker_w - marker_pad),
                                               origin_y + (f32)y,
                                               col,
                                               HairlineThickness());
            imgui.draw_list->AddHorizontalLine(origin_x + (f32)(total_w - (marker_w - marker_pad)),
                                               origin_x + (f32)total_w,
                                               origin_y + (f32)y,
                                               col,
                                               HairlineThickness());
        };

        for (f32 db = 0; db > k_min_db; db -= options.marker_interval_db)
            draw_marker(db, db == 0);

        if (options.show_min_max_markers) {
            draw_marker(k_max_db, false);
            draw_marker(k_min_db, false);
        }
    }

    auto const snapshot = level->GetSnapshot();
    auto const v = snapshot.levels;
    auto const did_clip = options.flash_when_clipping && level->DidClipRecently();

    constexpr f32 k_peak_min_db = -60;
    constexpr f32 k_min_amp = constexpr_math::Powf(10, k_peak_min_db / 20);

    // The processor stops notifying us when it goes silent, so keep animating while there's anything to
    // show; that way we pick up the meter being zeroed instead of leaving a stale level on screen.
    if (Any(v > k_min_amp) || Any(snapshot.hold_levels > k_min_amp))
        GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::Animate);

    // Level positions as integer y-offsets from origin.
    auto const clamped_v = Max(v, f32x2(k_min_amp));
    auto const v_db = 20 * Log10(clamped_v);
    auto const v_perceived = Clamp<f32x2>(MapTo01Unchecked<f32x2>(v_db, k_min_db, k_max_db), 0, 1);
    auto level_y_l = total_h - (s32)(v_perceived[0] * (f32)total_h);
    auto level_y_r = total_h - (s32)(v_perceived[1] * (f32)total_h);

    if (options.low_signal_threshold_db) {
        auto const threshold = *options.low_signal_threshold_db;
        auto const sliver_y = Max(0, total_h - 1);
        if (v_db[0] > threshold) level_y_l = Min(level_y_l, sliver_y);
        if (v_db[1] > threshold) level_y_r = Min(level_y_r, sliver_y);
    }

    // Draw level segments for each channel.
    s32 const level_ys[] = {level_y_l, level_y_r};
    for (s32 i = 0; i < 2; i++) {
        s32 const cx = chan_xs[i];
        s32 const ly = level_ys[i];
        if (ly >= total_h) continue;

        auto const x0 = origin_x + (f32)cx;
        auto const x1 = origin_x + (f32)(cx + chan_w);

        if (!options.show_warning_zones) {
            auto col = ToU32(k_meter_good_col);
            if (did_clip) col = ToU32(k_meter_clipping_col);
            imgui.draw_list->AddRectFilled(f32x2 {x0, origin_y + ly},
                                           f32x2 {x1, origin_y + (f32)total_h},
                                           col,
                                           rounding,
                                           0b0011);
            continue;
        }

        // Top segment (above 0dB line).
        if (ly < top_seg_y) {
            auto col = ToU32(k_meter_overload_col);
            if (did_clip) col = ToU32(k_meter_clipping_col);
            s32 const bottom = Min(total_h, top_seg_y);
            imgui.draw_list->AddRectFilled(f32x2 {x0, origin_y + ly}, f32x2 {x1, origin_y + bottom}, col);
        }

        // Middle segment (0dB to -12dB).
        if (ly < mid_seg_y && total_h > top_seg_y) {
            auto col = ToU32(k_meter_warning_col);
            if (did_clip) col = ToU32(k_meter_clipping_col);
            s32 const top = Max(ly, top_seg_y);
            s32 const bottom = Min(total_h, mid_seg_y);
            imgui.draw_list->AddRectFilled(f32x2 {x0, origin_y + top}, f32x2 {x1, origin_y + bottom}, col);
        }

        // Bottom segment (below -12dB).
        if (total_h > mid_seg_y) {
            auto col = ToU32(k_meter_good_col);
            if (did_clip) col = ToU32(k_meter_clipping_col);
            s32 const top = Max(ly, mid_seg_y);
            imgui.draw_list->AddRectFilled(f32x2 {x0, origin_y + top},
                                           f32x2 {x1, origin_y + total_h},
                                           col,
                                           rounding,
                                           0b0011);
        }
    }

    if constexpr (FLOE_GUI_EFFECTS) {
        // The bars deepen towards the bottom. The gradient spans the whole meter, so the shade at any height
        // stays put as the level moves, and the warning colours at the top are left untouched.
        Rect const meter_r {.xywh = {origin_x, origin_y, (f32)total_w, (f32)total_h}};
        for (auto const chan_index : Range(k_num_channels)) {
            auto const level_y = level_ys[chan_index];
            if (level_y >= total_h) continue;
            auto const chan_x = chan_xs[chan_index];
            imgui.draw_list->AddRectFilled(
                Rect::FromMinMax({origin_x + (f32)chan_x, origin_y + (f32)level_y},
                                 {origin_x + (f32)(chan_x + chan_w), origin_y + (f32)total_h}),
                Brush::Vertical(meter_r, {WebHex(0x000000, 0), WebHex(0x000000, 60)}),
                rounding,
                0b0011);
        }
    }

    // Peak-hold lines. Positioned with the same rounding as the level bars so a line sits exactly at the
    // top edge of where the level actually reached, never above it, and coloured to match the segment it
    // falls in.
    auto const hold_line_h = Max(1.0f, Round(WwToPixels(1.0f)));
    if ((f32)total_h > hold_line_h) {
        auto const hold_db = 20 * Log10(Max(snapshot.hold_levels, f32x2(k_min_amp)));
        for (auto const chan_index : Range(k_num_channels)) {
            if (hold_db[chan_index] <= k_min_db) continue;
            auto const hold_01 = Clamp01(MapTo01(hold_db[chan_index], k_min_db, k_max_db));
            auto const hold_y = total_h - (s32)(hold_01 * (f32)total_h);
            auto const y = Clamp((f32)hold_y, 0.0f, (f32)total_h - hold_line_h);

            auto col = ToU32(k_meter_good_col);
            if (options.show_warning_zones) {
                if (hold_y < top_seg_y)
                    col = ToU32(k_meter_overload_col);
                else if (hold_y < mid_seg_y)
                    col = ToU32(k_meter_warning_col);
            }
            if (did_clip) col = ToU32(k_meter_clipping_col);

            auto const cx = chan_xs[chan_index];
            imgui.draw_list->AddRectFilled(f32x2 {origin_x + (f32)cx, origin_y + y},
                                           f32x2 {origin_x + (f32)(cx + chan_w), origin_y + y + hold_line_h},
                                           col);
        }
    }

    if (options.marker_db) {
        auto const marker_y =
            (s32)((1 - MapTo01(Clamp(*options.marker_db, k_min_db, k_max_db), k_min_db, k_max_db)) *
                  (f32)total_h);
        auto const col = options.marker_col ? options.marker_col : ToU32(k_meter_warning_col);
        imgui.draw_list->AddHorizontalLine(origin_x + (f32)chan_xs[0],
                                           origin_x + (f32)(chan_xs[1] + chan_w),
                                           origin_y + (f32)marker_y,
                                           col,
                                           WwToPixels(1.0f));
    }
}

void DrawGainReductionMeter(imgui::Context& imgui, Rect r, DrawGainReductionMeterOptions const& options) {
    auto const origin_x = Round(r.x);
    auto const origin_y = Round(r.y);
    auto const total_w = (s32)Round(r.w);
    auto const total_h = (s32)Round(r.h);

    auto const meter_w = total_w;
    constexpr auto k_channel_gap = 2; // matches DrawPeakMeterOptions::gap_px default
    auto const chan_w = (meter_w - k_channel_gap) / 2;
    auto const bar_inset = (meter_w - chan_w) / 2;
    auto const bar_x0 = origin_x + (f32)bar_inset;
    auto const bar_x1 = bar_x0 + (f32)chan_w;

    auto const rounding = MeterChannelRounding(chan_w);

    imgui.draw_list->AddRectFilled(f32x2 {bar_x0, origin_y},
                                   f32x2 {bar_x1, origin_y + (f32)total_h},
                                   ToU32(k_meter_back_col),
                                   rounding);

    auto const reduction_y =
        (s32)(Clamp(options.gain_reduction_db / options.max_reduction_db, 0.0f, 1.0f) * (f32)total_h);
    if (reduction_y > 0)
        imgui.draw_list->AddRectFilled(f32x2 {bar_x0, origin_y},
                                       f32x2 {bar_x1, origin_y + (f32)reduction_y},
                                       options.col,
                                       rounding,
                                       0b1100);
}

void DrawLoudnessMeter(imgui::Context& imgui, Rect r, DrawLoudnessMeterOptions const& options) {
    auto const origin_x = Round(r.x);
    auto const origin_y = Round(r.y);
    auto const total_w = (s32)Round(r.w);
    auto const total_h = (s32)Round(r.h);

    constexpr auto k_channel_gap = 2; // matches DrawPeakMeterOptions::gap_px default
    auto const bar_w = (total_w - k_channel_gap) / 2;
    auto const bar_inset = (total_w - bar_w) / 2;
    auto const bar_x0 = origin_x + (f32)bar_inset;
    auto const bar_x1 = bar_x0 + (f32)bar_w;

    auto const rounding = MeterChannelRounding(bar_w);

    auto const clamp_lufs = [&](f32 lufs) { return Clamp(lufs, options.min_lufs, options.max_lufs); };
    auto const y_for_lufs = [&](f32 lufs) {
        return origin_y +
               (f32)(s32)((1 - MapTo01(clamp_lufs(lufs), options.min_lufs, options.max_lufs)) * (f32)total_h);
    };
    auto const good_col = ToU32(k_meter_good_col);
    auto const col_for_lufs = [&](f32 lufs) {
        if (lufs < options.target_min_lufs)
            return LerpColours(good_col,
                               ToU32({.c = Col::SkyBlue}),
                               Clamp01((options.target_min_lufs - lufs) / options.fade_lu));
        if (lufs > options.target_max_lufs)
            return LerpColours(good_col,
                               ToU32(k_meter_overload_col),
                               Clamp01((lufs - options.target_max_lufs) / options.fade_lu));
        return good_col;
    };

    imgui.draw_list->AddRectFilled(f32x2 {bar_x0, origin_y},
                                   f32x2 {bar_x1, origin_y + (f32)total_h},
                                   ToU32(k_meter_back_col),
                                   rounding);

    // The fill colour is piecewise-linear in LUFS, so a vertical gradient between each pair of breakpoints
    // reproduces it exactly.
    auto const fill_top_lufs = clamp_lufs(options.short_term_lufs);
    f32 const breakpoints_lufs[] = {
        options.min_lufs,
        clamp_lufs(options.target_min_lufs - options.fade_lu),
        clamp_lufs(options.target_min_lufs),
        clamp_lufs(options.target_max_lufs),
        clamp_lufs(options.target_max_lufs + options.fade_lu),
        options.max_lufs,
    };
    for (auto const segment_index : Range(ArraySize(breakpoints_lufs) - 1)) {
        auto const lo_lufs = breakpoints_lufs[segment_index];
        auto const hi_lufs = Min(breakpoints_lufs[segment_index + 1], fill_top_lufs);
        if (hi_lufs <= lo_lufs) break;
        auto const lo_y = y_for_lufs(lo_lufs);
        auto const hi_y = y_for_lufs(hi_lufs);
        if (hi_y >= lo_y) continue;
        auto const lo_col = col_for_lufs(lo_lufs);
        auto const hi_col = col_for_lufs(hi_lufs);
        imgui.draw_list->AddRectFilledMultiColor(f32x2 {bar_x0, hi_y},
                                                 f32x2 {bar_x1, lo_y},
                                                 hi_col,
                                                 hi_col,
                                                 lo_col,
                                                 lo_col);
    }

    if (options.momentary_lufs > options.min_lufs) {
        auto const marker_y = y_for_lufs(options.momentary_lufs);
        imgui.draw_list->AddHorizontalLine(bar_x0,
                                           bar_x1,
                                           marker_y,
                                           ToU32({.c = Col::White, .alpha = 200}),
                                           WwToPixels(1.0f));
    }
}

struct ScrollbarColours {
    u32 channel;
    u32 handle;
    u32 handle_viewport_hovered;
    u32 handle_hot;
    u32 arrow;
    u32 arrow_hot;
    u32 button_back_hot;
    bool handle_is_control_surface;
};

static void DrawScrollbar(imgui::Context const& imgui,
                          imgui::ViewportScrollbar const& bar,
                          usize bar_index,
                          ScrollbarColours const& colours) {
    auto const inset = Max(1.0f, Round(WwToPixels(1.0f)));
    auto const rounding = (Min(bar.handle.w, bar.handle.h) / 2) - inset;

    // Channel.
    {
        auto channel = bar.strip;
        if (bar.buttons)
            channel = Rect::FromMinMax(Min(channel.Min(), (*bar.buttons)[0].rect.Min()),
                                       Max(channel.Max(), (*bar.buttons)[1].rect.Max()));
        imgui.draw_list->AddRectFilled(channel, colours.channel, rounding + inset);
    }

    // Buttons.
    if (bar.buttons) {
        auto const is_vertical = bar_index == 1;
        auto const* font = imgui.draw_list->fonts.atlas[ToInt(FontType::Icons)];
        for (auto const button_index : Range(2uz)) {
            auto const& button = (*bar.buttons)[button_index];
            auto const hot = imgui.IsHotOrActive(button.id, MouseButton::Left);
            if (hot)
                imgui.draw_list->AddRectFilled(button.rect.Reduced(inset), colours.button_back_hot, rounding);

            String const icon = is_vertical ? (button_index == 0 ? ICON_FA_CARET_UP : ICON_FA_CARET_DOWN)
                                            : (button_index == 0 ? ICON_FA_CARET_LEFT : ICON_FA_CARET_RIGHT);
            auto const font_size = Min(button.rect.w, button.rect.h) * 0.8f;
            auto const text_size = font->CalcTextSize(icon, {.font_size = font_size});
            font->RenderText(imgui.draw_list,
                             font_size,
                             button.rect.Centre() - (text_size / 2),
                             hot ? colours.arrow_hot : colours.arrow,
                             Last(imgui.draw_list->clip_rect_stack),
                             icon);
        }
    }

    // Handle.
    {
        auto const hot = imgui.IsHotOrActive(bar.id, MouseButton::Left);
        auto handle_col = colours.handle;
        if (hot)
            handle_col = colours.handle_hot;
        else if (imgui.IsViewportHovered(imgui.curr_viewport))
            handle_col = colours.handle_viewport_hovered;
        if (colours.handle_is_control_surface && hot)
            DrawControlSurface(imgui,
                               bar.handle.Reduced(inset),
                               handle_col,
                               {.rounding = rounding, .emphasised = true});
        else
            imgui.draw_list->AddRectFilled(bar.handle.Reduced(inset), handle_col, rounding);
    }
}

void DrawGlassScrollbars(imgui::Context const& imgui, imgui::ViewportScrollbars const& bars) {
    ScrollbarColours const colours {
        .channel = ToU32(k_graph_back_col),
        .handle = ToU32({.c = Col::White, .alpha = 70}),
        .handle_viewport_hovered = ToU32({.c = Col::White, .alpha = 90}),
        .handle_hot = ToU32({.c = Col::White, .alpha = 130}),
        .arrow = ToU32({.c = Col::White, .alpha = 70}),
        .arrow_hot = ToU32({.c = Col::White, .alpha = 130}),
        .button_back_hot = ToU32({.c = Col::White, .alpha = 30}),
        .handle_is_control_surface = true,
    };
    for (auto const bar_index : Range(bars.size))
        if (auto const& b = bars[bar_index]) DrawScrollbar(imgui, *b, bar_index, colours);
}

static void
DrawOpaqueScrollbars(imgui::Context const& imgui, imgui::ViewportScrollbars const& bars, bool dark_mode) {
    auto const colours = dark_mode ? ScrollbarColours {
        .channel = ToU32({.c = Col::Surface0, .dark_mode = true}),
        .handle = ToU32({.c = Col::Overlay0, .dark_mode = true}),
        .handle_viewport_hovered = ToU32({.c = Col::Overlay1, .dark_mode = true}),
        .handle_hot = ToU32({.c = Col::Overlay2, .dark_mode = true}),
        .arrow = ToU32({.c = Col::Overlay1, .dark_mode = true}),
        .arrow_hot = ToU32({.c = Col::Text, .dark_mode = true}),
        .button_back_hot = ToU32({.c = Col::Surface2, .dark_mode = true}),
        .handle_is_control_surface = false,
    } : ScrollbarColours {
        .channel = ToU32({.c = Col::Background1}),
        .handle = ToU32({.c = Col::Surface2}),
        .handle_viewport_hovered = ToU32({.c = Col::Overlay0}),
        .handle_hot = ToU32({.c = Col::Overlay1}),
        .arrow = ToU32({.c = Col::Overlay0}),
        .arrow_hot = ToU32({.c = Col::Text}),
        .button_back_hot = ToU32({.c = Col::Background2}),
        .handle_is_control_surface = false,
    };
    for (auto const bar_index : Range(bars.size))
        if (auto const& b = bars[bar_index]) DrawScrollbar(imgui, *b, bar_index, colours);
}

void DrawLightScrollbars(imgui::Context const& imgui, imgui::ViewportScrollbars const& bars) {
    DrawOpaqueScrollbars(imgui, bars, false);
}

void DrawDarkScrollbars(imgui::Context const& imgui, imgui::ViewportScrollbars const& bars) {
    DrawOpaqueScrollbars(imgui, bars, true);
}

void DrawFullscreenDim(imgui::Context const& imgui) {
    imgui.draw_list->PushClipRectFullScreen();
    imgui.draw_list->AddRectFilled(0, GuiIo().in.window_size.ToFloat2(), 0x6c0f0d0d);
    imgui.draw_list->PopClipRect();
}

void DrawFloatingPanelDim(imgui::Context const& imgui) {
    imgui.draw_list->PushClipRectFullScreen();
    imgui.draw_list->AddRectFilled(0, GuiIo().in.window_size.ToFloat2(), 0x3c0f0d0d);
    imgui.draw_list->PopClipRect();
}

void DrawFloatingPanelOutline(imgui::Context const& imgui, Rect r, f32 rounding) {
    imgui.draw_list->PushClipRectFullScreen();
    imgui.draw_list->AddRect(r.Expanded(1.0f), ToU32(k_floating_panel_outline_edge_col), rounding + 1.0f);
    imgui.draw_list->AddRect(r, ToU32(k_floating_panel_outline_highlight_col), rounding);
    imgui.draw_list->PopClipRect();
}

static void DrawLightPanelBackground(imgui::Context const& imgui, Col fill = {.c = Col::Background0}) {
    auto const rounding = WwToPixels(k_panel_rounding);
    auto const r = imgui.curr_viewport->unpadded_bounds;
    DrawDropShadow(*imgui.draw_list, r, {.rounding = rounding});
    imgui.draw_list->AddRectFilled(r, ToU32(fill), rounding);
    imgui.draw_list->AddRect(r, WebHex(0x000000, 36), rounding, 0b1111, HairlineThickness());

    if constexpr (FLOE_GUI_EFFECTS) {
        // The panel's top edge catches the light.
        GradientStop const edge_stops[] {
            {0.0f, WebHex(0xffffff, 255)},
            {0.2f, WebHex(0xffffff, 0)},
        };
        imgui.draw_list->AddRect(r,
                                 Brush::Vertical(r, Gradient {edge_stops}),
                                 rounding,
                                 0b1111,
                                 HairlineThickness());
    }
}

void DrawModalViewportBackgroundWithFullscreenDim(imgui::Context const& imgui) {
    DrawFullscreenDim(imgui);
    DrawLightPanelBackground(imgui);
}

void DrawOverlayViewportBackground(imgui::Context const& imgui) { DrawLightPanelBackground(imgui); }

void DrawLightPopupMenuBackground(imgui::Context const& imgui) {
    DrawLightPanelBackground(imgui, {.c = Col::White});
}

void DrawDarkPopupMenuBackground(imgui::Context const& imgui) {
    DrawFloatingPanelDim(imgui);
    auto const rounding = WwToPixels(k_panel_rounding);
    auto const r = imgui.curr_viewport->unpadded_bounds;
    DrawDropShadow(*imgui.draw_list, r, {.rounding = rounding});
    imgui.draw_list->AddRectFilled(r, ToU32(k_dark_panel_back_col), rounding);
    DrawFloatingPanelOutline(imgui, r, rounding);
}

struct TooltipText {
    String text;
    String footer {}; // Dimmer, as a separate paragraph beneath the text.
};

static f32 TooltipFooterGap(Fonts& fonts) { return fonts.Current()->font_size; }

static f32x2 TooltipBoxSize(Fonts& fonts,
                            FontType font,
                            TooltipText const& str,
                            f32 max_text_width,
                            f32x2 text_margin,
                            Optional<f32> fixed_text_width = k_nullopt) {
    fonts.Push(ToInt(font));
    DEFER { fonts.Pop(); };
    auto const wrap_width = fixed_text_width.ValueOr(max_text_width);
    auto size = fonts.CalcTextSize(str.text, {.wrap_width = wrap_width});
    if (str.footer.size) {
        auto const footer_size = fonts.CalcTextSize(str.footer, {.wrap_width = wrap_width});
        size = {Max(size.x, footer_size.x), size.y + TooltipFooterGap(fonts) + footer_size.y};
    }
    auto const text_width = fixed_text_width.ValueOr(Min(max_text_width, size.x));
    return f32x2 {text_width, size.y} + (text_margin * 2);
}

static void DrawTooltipBox(imgui::Context const& imgui,
                           Fonts& fonts,
                           FontType font,
                           TooltipText const& str,
                           Rect r,
                           f32x2 text_margin,
                           f32 opacity) {
    fonts.Push(ToInt(font));
    DEFER { fonts.Pop(); };

    DrawDropShadow(*imgui.overlay_draw_list, r, {.opacity = opacity});
    imgui.overlay_draw_list->AddRectFilled(r,
                                           ChangeAlpha(ToU32(Col {.c = Col::Background0}), opacity),
                                           WwToPixels(k_corner_rounding));
    auto const wrap_width = r.w - (text_margin.x * 2) + 1;
    imgui.overlay_draw_list->AddText(r.pos + text_margin,
                                     ChangeAlpha(ToU32(Col {.c = Col::Text}), opacity),
                                     str.text,
                                     {.wrap_width = wrap_width});
    if (str.footer.size) {
        auto const text_height = fonts.CalcTextSize(str.text, {.wrap_width = wrap_width}).y;
        imgui.overlay_draw_list->AddText(r.pos + text_margin +
                                             f32x2 {0, text_height + TooltipFooterGap(fonts)},
                                         ChangeAlpha(ToU32(Col {.c = Col::Subtext0}), opacity),
                                         str.footer,
                                         {.wrap_width = wrap_width});
    }
}

enum class TooltipSide : u8 { Below, Above, Right, Left };

static Array<TooltipSide, 4> TooltipSideOrder(TooltipPlacement placement) {
    switch (placement) {
        case TooltipPlacement::BelowThenAbove:
            return {TooltipSide::Below, TooltipSide::Above, TooltipSide::Right, TooltipSide::Left};
        case TooltipPlacement::AboveThenBelow:
            return {TooltipSide::Above, TooltipSide::Below, TooltipSide::Right, TooltipSide::Left};
        case TooltipPlacement::RightThenLeft:
            return {TooltipSide::Right, TooltipSide::Left, TooltipSide::Below, TooltipSide::Above};
        case TooltipPlacement::LeftThenRight:
            return {TooltipSide::Left, TooltipSide::Right, TooltipSide::Below, TooltipSide::Above};
        case TooltipPlacement::RightThenBelow:
            return {TooltipSide::Right, TooltipSide::Below, TooltipSide::Left, TooltipSide::Above};
    }
    PanicIfReached();
}

struct TooltipPlacementContext {
    Rect element_r;
    Rect avoid_r;
    f32x2 window_size;
    f32x2 text_margin;
};

// Text width available beside avoid_r on the given side, capped at the max tooltip width.
static f32 TooltipTextWidthOnSide(TooltipPlacementContext const& ctx, TooltipSide side) {
    auto const max_text_width = WwToPixels(k_tooltip_max_width);
    switch (side) {
        case TooltipSide::Below:
        case TooltipSide::Above: return max_text_width;
        case TooltipSide::Right:
            return Min(max_text_width, ctx.window_size.x - ctx.avoid_r.Right() - (ctx.text_margin.x * 2));
        case TooltipSide::Left: return Min(max_text_width, ctx.avoid_r.x - (ctx.text_margin.x * 2));
    }
    PanicIfReached();
}

static Rect PlaceTooltipBesideElement(TooltipPlacementContext const& ctx,
                                      Fonts& fonts,
                                      FontType font,
                                      TooltipText const& str,
                                      TooltipPlacement placement,
                                      Optional<f32> fixed_text_width = k_nullopt) {
    auto const min_text_width = fixed_text_width.ValueOr(WwToPixels(k_tooltip_min_width));
    auto const clamp_x = [&](Rect r) {
        r.x = Clamp(r.x, 0.0f, Max(0.0f, ctx.window_size.x - r.w));
        return r;
    };
    auto const clamp_y = [&](Rect r) {
        r.y = Clamp(r.y, 0.0f, Max(0.0f, ctx.window_size.y - r.h));
        return r;
    };

    for (auto const side : TooltipSideOrder(placement)) {
        auto const available_width = TooltipTextWidthOnSide(ctx, side);
        if (available_width < min_text_width) continue;
        auto const text_width = fixed_text_width.ValueOr(available_width);

        Rect r {.size = TooltipBoxSize(fonts, font, str, text_width, ctx.text_margin, fixed_text_width)};
        switch (side) {
            case TooltipSide::Below:
                r.pos = {ctx.element_r.CentreX() - (r.w / 2), ctx.avoid_r.Bottom()};
                if (r.Bottom() > ctx.window_size.y) continue;
                return clamp_x(r);
            case TooltipSide::Above:
                r.pos = {ctx.element_r.CentreX() - (r.w / 2), ctx.avoid_r.y - r.h};
                if (r.y < 0) continue;
                return clamp_x(r);
            case TooltipSide::Right:
                r.pos = {ctx.avoid_r.Right(), ctx.element_r.CentreY() - (r.h / 2)};
                if (r.Right() > ctx.window_size.x) continue;
                return clamp_y(r);
            case TooltipSide::Left:
                r.pos = {ctx.avoid_r.x - r.w, ctx.element_r.CentreY() - (r.h / 2)};
                if (r.x < 0) continue;
                return clamp_y(r);
        }
    }

    Rect r {.pos = ctx.element_r.pos,
            .size = TooltipBoxSize(fonts,
                                   font,
                                   str,
                                   WwToPixels(k_tooltip_max_width),
                                   ctx.text_margin,
                                   fixed_text_width)};
    return clamp_y(clamp_x(r));
}

void DrawOverlayTooltipForRect(imgui::Context const& imgui, Fonts& fonts, DrawTooltipArgs const& args) {
    TooltipPlacementContext const ctx {
        .element_r = args.r,
        .avoid_r = args.avoid_r.Expanded(WwToPixels(k_tooltip_avoid_gap)),
        .window_size = GuiIo().in.window_size.ToFloat2(),
        .text_margin = WwToPixels(k_tooltip_pad),
    };
    auto const& text_margin = ctx.text_margin;
    auto const& window_size = ctx.window_size;
    auto const& avoid_r = ctx.avoid_r;

    Optional<Rect> value_popup_r {};
    if (args.value_popup_opacity > 0) {
        TooltipText const value_popup {.text = args.value_popup};
        auto const fixed_text_width_px =
            args.value_popup_fixed_width.Transform([&](f32 w) { return WwToPixels(w); });
        value_popup_r = PlaceTooltipBesideElement(ctx,
                                                  fonts,
                                                  FontType::Body,
                                                  value_popup,
                                                  args.placement,
                                                  fixed_text_width_px);
        DrawTooltipBox(imgui,
                       fonts,
                       FontType::Body,
                       value_popup,
                       *value_popup_r,
                       text_margin,
                       args.value_popup_opacity);
    }

    if (args.tooltip_opacity > 0) {
        auto const font = FontType::BodyItalic;
        auto const gap = WwToPixels(k_small_gap);
        TooltipText const tooltip {.text = args.tooltip, .footer = args.tooltip_footer};

        // Stacked against the element and value popup, so the value popup never moves when the tooltip
        // appears and the tooltip never covers the element.
        auto const tooltip_r = ({
            Rect r;
            if (!value_popup_r) {
                r = PlaceTooltipBesideElement(ctx, fonts, font, tooltip, args.placement);
            } else if (auto const& v = *value_popup_r; v.x >= avoid_r.Right() || v.Right() <= avoid_r.x) {
                // Value popup sits in the gap beside the element: continue the stack downwards within
                // that same gap, wrapped to the same width.
                auto const side = v.x >= avoid_r.Right() ? TooltipSide::Right : TooltipSide::Left;
                r.size = TooltipBoxSize(fonts, font, tooltip, TooltipTextWidthOnSide(ctx, side), text_margin);
                r.x = side == TooltipSide::Right ? v.x : v.Right() - r.w;
                r.y = v.Bottom() + gap;
                if (r.Bottom() > window_size.y) r.y = v.y - gap - r.h;
                r.y = Clamp(r.y, 0.0f, Max(0.0f, window_size.y - r.h));
            } else {
                auto const block_r =
                    Rect::FromMinMax(Min(v.Min(), avoid_r.Min()), Max(v.Max(), avoid_r.Max())).Expanded(gap);
                r.size = TooltipBoxSize(fonts,
                                        font,
                                        tooltip,
                                        TooltipTextWidthOnSide(ctx, TooltipSide::Below),
                                        text_margin);
                auto const x = v.CentreX() - (r.w / 2);
                r.pos = {x, block_r.Bottom()};
                auto const pos =
                    imgui::BestPopupPos(r, block_r, window_size, imgui::PopupJustification::AboveOrBelow);
                if (pos.x >= 0)
                    r.pos = pos;
                else
                    r.pos = {Clamp(x, 0.0f, Max(0.0f, window_size.x - r.w)),
                             Clamp(block_r.Bottom(), 0.0f, Max(0.0f, window_size.y - r.h))};
            }
            r;
        });

        DrawTooltipBox(imgui,
                       fonts,
                       FontType::BodyItalic,
                       tooltip,
                       tooltip_r,
                       text_margin,
                       args.tooltip_opacity);
    }
}
