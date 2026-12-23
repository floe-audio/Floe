// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_filter_graph_draw.hpp"

#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/framework/colours.hpp"

namespace filter_graph_draw {

constexpr usize k_curve_points = 160;

f32 DbToY(f32 db, Rect viewport_r) {
    auto const t = MapTo01(db, k_min_db, k_max_db);
    return viewport_r.Bottom() - (t * viewport_r.h);
}

void DrawBackground(imgui::Context& imgui, Rect viewport_r, ParamDescriptor const& freq_param_info) {
    auto const window_rect = imgui.ViewportRectToWindowRect(viewport_r);
    auto const rounding = WwToPixels(k_corner_rounding);
    imgui.draw_list->AddRectFilled(window_rect, ToU32(k_graph_back_col), rounding);

    if constexpr (FLOE_GUI_EFFECTS) {
        // A subtle inset: shade falling from the top edge, and a faint light line along the bottom.
        Rect const shade_r {.xywh = {window_rect.x, window_rect.y, window_rect.w, WwToPixels(6.0f)}};
        imgui.draw_list->AddRectFilled(shade_r,
                                       Brush::Vertical(shade_r, {WebHex(0x000000, 40), WebHex(0x000000, 0)}),
                                       rounding,
                                       0b1100);
        auto const edge_thickness = HairlineThickness();
        imgui.draw_list->AddHorizontalLine(window_rect.x + rounding,
                                           window_rect.Right() - rounding,
                                           window_rect.Bottom() - (edge_thickness / 2),
                                           WebHex(0xffffff, 12),
                                           edge_thickness);
    }

    auto const grid_col = ToU32(k_graph_grid_col);
    auto const zero_col = ToU32(k_graph_grid_zero_col);
    for (auto const db : Array {-18.0f, -12.0f, -6.0f, 0.0f, 6.0f, 12.0f, 18.0f}) {
        auto const y = DbToY(db, viewport_r);
        auto const p0 = imgui.ViewportPosToWindowPos({viewport_r.x, y});
        auto const p1 = imgui.ViewportPosToWindowPos({viewport_r.Right(), y});
        imgui.draw_list->AddHorizontalLine(p0.x,
                                           p1.x,
                                           p0.y,
                                           db == 0.0f ? zero_col : grid_col,
                                           HairlineThickness());
    }

    for (auto const f_hz : Array {100.0f, 1000.0f, 10000.0f}) {
        auto const linear = freq_param_info.LineariseValue(f_hz, true);
        if (!linear) continue;
        auto const x = viewport_r.x + (*linear * viewport_r.w);
        auto const p0 = imgui.ViewportPosToWindowPos({x, viewport_r.y});
        auto const p1 = imgui.ViewportPosToWindowPos({x, viewport_r.Bottom()});
        imgui.draw_list->AddVerticalLine(p0.x, p0.y, p1.y, grid_col, HairlineThickness());
    }
}

static BoundedArray<f32x2, k_curve_points>
CurvePointsInWindow(imgui::Context& imgui,
                    Rect viewport_r,
                    TrivialFunctionRef<f32(f32 freq_hz)> magnitude_db,
                    ParamDescriptor const& freq_param_info) {
    BoundedArray<f32x2, k_curve_points> curve_points;
    for (auto const i : Range(k_curve_points)) {
        auto const t = (f32)i / (f32)(k_curve_points - 1);
        auto const x = viewport_r.x + (t * viewport_r.w);
        auto const freq_hz = freq_param_info.ProjectValue(t);
        auto const y = DbToY(magnitude_db(freq_hz), viewport_r);
        Append(curve_points, imgui.ViewportPosToWindowPos({x, y}));
    }
    return curve_points;
}

void DrawResponseCurve(imgui::Context& imgui,
                       Rect viewport_r,
                       TrivialFunctionRef<f32(f32 freq_hz)> magnitude_db,
                       TrivialFunctionRef<f32(f32 freq_hz)> base_magnitude_db,
                       ParamDescriptor const& freq_param_info,
                       bool greyed_out) {
    auto const curve_points = CurvePointsInWindow(imgui, viewport_r, magnitude_db, freq_param_info);
    auto const base_curve_points = CurvePointsInWindow(imgui, viewport_r, base_magnitude_db, freq_param_info);
    auto const base_differs = ({
        bool differs = false;
        for (auto const i : Range(k_curve_points)) {
            if (Abs(curve_points[i].y - base_curve_points[i].y) > 0.5f) {
                differs = true;
                break;
            }
        }
        differs;
    });

    auto const window_rect = imgui.ViewportRectToWindowRect(viewport_r);
    imgui.draw_list->PushClipRect(window_rect.Min(), window_rect.Max(), true);
    DEFER { imgui.draw_list->PopClipRect(); };

    auto const zero_y_window = imgui.ViewportPosToWindowPos({viewport_r.x, DbToY(0.0f, viewport_r)}).y;
    auto const area_col = ToU32(k_graph_area_col);
    auto const line_col = ToU32(greyed_out ? k_graph_highlight_greyed_out_col : k_graph_highlight_col);
    if constexpr (FLOE_GUI_EFFECTS) {
        // Strongest against the curve, fading to the 0 dB line.
        imgui.draw_list->AddAreaFilled(curve_points,
                                       zero_y_window,
                                       ChangeAlpha(area_col, 1.35f),
                                       ChangeAlpha(area_col, 0.4f));
        if (!greyed_out) {
            auto const glow_col = ChangeAlpha(line_col, 0.07f);
            imgui.draw_list->AddPolylineGlow(curve_points,
                                             glow_col,
                                             false,
                                             CurveLineThickness(1.5f),
                                             WwToPixels(5.0f));
        }
    } else {
        imgui.draw_list->AddAreaFilled(curve_points, zero_y_window, area_col);
    }

    if (base_differs) {
        auto base_line_col = FromU32(line_col);
        base_line_col.a /= 3;
        imgui.draw_list->AddPolyline(base_curve_points,
                                     ToU32(base_line_col),
                                     false,
                                     CurveLineThickness(1.0f));
    }
    imgui.draw_list->AddPolyline(curve_points, line_col, false, CurveLineThickness(1.5f));
}

void DrawHandle(imgui::Context& imgui,
                f32x2 pos_in_window,
                f32 radius,
                imgui::Id interaction_id,
                bool greyed_out) {
    auto col = ToU32(greyed_out ? k_graph_highlight_greyed_out_col : k_graph_highlight_col);
    if (imgui.IsHot(interaction_id) || imgui.IsActive(interaction_id, MouseButton::Left)) {
        if constexpr (FLOE_GUI_EFFECTS) {
            // A soft halo, fading out by the same distance as the plain one.
            auto const halo_col = ChangeAlpha(col, 0.75f);
            GradientStop const halo_stops[] {
                {0.0f, halo_col},
                {0.6f, halo_col},
                {1.0f, halo_col & k_alpha_mask_inv},
            };
            imgui.draw_list->AddCircleFilled(
                pos_in_window,
                radius * 1.8f,
                Brush::Radial(pos_in_window, radius * 1.8f, Gradient {halo_stops}));
        } else {
            auto halo = FromU32(col);
            halo.a /= 2;
            imgui.draw_list->AddCircleFilled(pos_in_window, radius * 1.8f, ToU32(halo));
        }
        col = ToU32(k_graph_handle_hover_col);
    }
    if constexpr (FLOE_GUI_EFFECTS)
        imgui.draw_list->AddCircleFilled(pos_in_window,
                                         radius + Max(1.0f, radius * 0.25f),
                                         WebHex(0x000000, 50));
    imgui.draw_list->AddCircleFilled(pos_in_window, radius, col);
}

} // namespace filter_graph_draw
