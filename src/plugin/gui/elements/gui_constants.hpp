// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/foundation/foundation.hpp"

#include "gui/framework/colours.hpp"

// What an element is drawn on top of, which decides the colours it needs. See the GUI primer in knowledge/
// for which to use where.
enum class GuiSurface : u8 {
    Light, // Opaque and light. Plain Col values: the neutral colours are light unless dark_mode is set.
    Dark, // Opaque and dark. k_dark_* colours, or a Col with dark_mode set.
    Glass, // Translucent black/white shades that work over an image or any dark colour. k_glass_* colours.
};

constexpr bool NeedsDarkModeColours(GuiSurface surface) {
    switch (surface) {
        case GuiSurface::Light: return false;
        case GuiSurface::Dark:
        case GuiSurface::Glass: return true;
    }
    return false;
}

// Values for ViewportConfig::z_order, from bottom to top.
enum class ViewportLayer : u8 {
    Panels, // The default. Modals stack on this layer in the order that they're opened.
    Errors,
    Notifications,
    PackageInstallDialogs,
    FileDrag,
    DeveloperPanel,
};

constexpr f32 k_corner_rounding = 3.94f;
constexpr f32 k_default_spacing = 16.0f;
constexpr f32 k_button_padding_x = 5.0f;
constexpr f32 k_button_padding_y = 2.0f;
constexpr f32 k_scrollbar_width = 10.0f;
constexpr f32 k_scrollbar_rhs_space = 1.0f;
constexpr f32 k_scroll_button_size = k_scrollbar_width;
constexpr f32 k_panel_rounding = 4.0f;
constexpr f32 k_small_gap = 3.0f;
constexpr f32 k_medium_gap = 10.0f;
constexpr f32 k_icon_button_size = 16.0f;
constexpr f32 k_menu_item_padding_x = 6;
constexpr f32 k_menu_item_padding_y = 4;

constexpr f32 k_library_icon_standard_size = 20;
constexpr f32 k_small_knob_width = 28.90f;
constexpr f32x2 k_tooltip_pad = {7.6f, 6.4f};
constexpr f32 k_tooltip_max_width = 244.0f;
constexpr f32 k_tooltip_min_width = 90.0f;
constexpr f32 k_tooltip_avoid_gap = 3.0f;
constexpr f32 k_peak_meter_standard_width = 21.0f;
constexpr f32 k_graph_handle_radius = 3.5f;

// GuiSurface::Glass.
constexpr Col k_glass_text_col {.c = Col::White, .alpha = 223};
constexpr Col k_glass_text_dimmed_col {.c = Col::White, .alpha = 130};
constexpr Col k_glass_text_hot_col {.c = Col::Highlight100};
constexpr Col k_glass_text_on_col {.c = Col::Highlight200};
constexpr Col k_glass_icon_col {.c = Col::White, .alpha = 141};
constexpr Col k_glass_icon_dimmed_col {.c = Col::White, .alpha = 110};
constexpr Col k_glass_control_back_col {.c = Col::Black, .alpha = 53};

// GuiSurface::Dark.
constexpr Col k_dark_panel_back_col {.c = Col::Background1, .dark_mode = true};
constexpr Col k_dark_text_col {.c = Col::Text, .dark_mode = true};
constexpr Col k_dark_text_dimmed_col {.c = Col::Subtext0, .dark_mode = true};
constexpr Col k_dark_text_faint_col {.c = Col::Overlay2, .dark_mode = true};
constexpr Col k_dark_icon_col {.c = Col::Subtext1, .dark_mode = true};

// Graph-like displays: envelopes, filter/LFO/effect curves, curve maps, step sequencer.
constexpr Col k_graph_back_col {.c = Col::Black, .alpha = 37};
constexpr Col k_graph_shade_col {.c = Col::Black, .alpha = 38};
constexpr Col k_graph_area_col {.c = Col::Highlight200, .alpha = 28};
constexpr Col k_graph_grid_col {.c = Col::White, .alpha = 20};
constexpr Col k_graph_grid_zero_col {.c = Col::White, .alpha = 45};
constexpr Col k_graph_highlight_col {.c = Col::Highlight200};
constexpr Col k_graph_highlight_greyed_out_col {.c = Col::Highlight200, .alpha = 115};
constexpr Col k_graph_handle_hover_col {.c = Col::Highlight50};
constexpr Col k_graph_point_hover_col {.c = Col::White};

constexpr Col k_voice_marker_col {.c = Col::Red};

// Marks where a macro has moved something away from the value its control is set to.
constexpr Col k_macro_adjusted_col {.c = Col::Blue, .alpha = 153};
