// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "gui/core/gui_fwd.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/framework/gui_builder.hpp"

#define BROWSER_FILTERS_TOOLTIP_NOTE(browser_name)                                                           \
    "This follows the filters you've set in the " browser_name                                               \
    ", such as the selected library, tags or search text."
#define PRESET_BROWSER_FILTERS_TOOLTIP_NOTE     BROWSER_FILTERS_TOOLTIP_NOTE("Preset Browser")
#define INSTRUMENT_BROWSER_FILTERS_TOOLTIP_NOTE BROWSER_FILTERS_TOOLTIP_NOTE("Instrument Browser")
#define IR_BROWSER_FILTERS_TOOLTIP_NOTE         BROWSER_FILTERS_TOOLTIP_NOTE("IR Browser")

namespace prefs {
struct Preferences;
}

bool Tooltip(GuiState& g, imgui::Id id, Rect window_r, TooltipArgs const& args);

// Text builders for meter tooltips. Callers construct the same DrawXOptions struct they pass to the
// corresponding Draw* function and pass it here too, so the drawn ranges and the tooltip text can never
// disagree.
struct MeterTooltipText {
    String value_popup; // Current reading.
    String tooltip; // What the drawn ranges mean.
};
MeterTooltipText
PeakMeterTooltipText(Arena& arena, StereoPeakMeter const& level, DrawPeakMeterOptions const& options);
MeterTooltipText GainReductionMeterTooltipText(Arena& arena, DrawGainReductionMeterOptions const& options);
MeterTooltipText LoudnessMeterTooltipText(Arena& arena, DrawLoudnessMeterOptions const& options);

constexpr f32 k_mid_button_height = 22.4f;

// Reusable row with prev/next arrow buttons. Add your content to the row, then call
// DoMidPanelPrevNextButtons.
Box DoMidPanelPrevNextRow(GuiBuilder& builder,
                          Optional<Box> parent, // k_nullopt to make the row the root box.
                          f32 width,
                          Corners round_corners = 0b1111);

struct MidPanelPrevNextButtonsResult {
    bool prev_fired;
    bool next_fired;
};
struct MidPanelPrevNextButtonsOptions {
    bool greyed_out = false;
    String prev_tooltip {"Previous"};
    String next_tooltip {"Next"};
};
MidPanelPrevNextButtonsResult
DoMidPanelPrevNextButtons(GuiBuilder& builder, Box row, MidPanelPrevNextButtonsOptions const& options = {});

enum class MidPanelIcon : u8 { Shuffle, Unload, Power, Seed, ShareGrains, SectionMenu };

struct MidPanelIconButtonOptions {
    MidPanelIcon icon;
    String tooltip;
    String value_popup;
    bool greyed_out = false;
    bool is_on = false; // Only meaningful for icons with an on/off state (e.g. Power).
};
Box DoMidPanelIconButton(GuiBuilder& builder, Box row, MidPanelIconButtonOptions const& options);

void DoExperimentalModeIndicatorIfNeeded(GuiBuilder& builder, Box parent, prefs::Preferences const& prefs);

// A small mark in the corner of a box, showing that clicking it opens a menu.
void DrawMenuNotch(GuiBuilder& builder, Box const& box, Col col);

// Reusable tab button used in tab bars across the GUI.
struct TabButtonOptions {
    bool is_selected;
    bool show_dot_indicator = false;
    bool show_menu_notch = false; // For a selected tab that opens a menu when it's clicked.
    f32 width = k_hug;
    TooltipString tooltip = k_nullopt;
    String tooltip_footer = {};
};
Box DoTabButton(GuiBuilder& builder, Box parent, String text, TabButtonOptions const& options, u64 id_extra);

// Toggle icon for use inside a parent box that's a button.
struct ToggleIconOptions {
    bool state;
    bool greyed_out = false;
    bool highlight_with_parent = true; // Off: the icon keeps its colour while the parent is hot or active.
    f32 width = 0; // 0 means use default icon width
    TextJustification justify = TextJustification::CentredLeft;
    Optional<Col> on_colour {}; // Custom colour for the "on" state icon.
};
Box DoToggleIcon(GuiBuilder& builder, Box parent, ToggleIconOptions const& options);
