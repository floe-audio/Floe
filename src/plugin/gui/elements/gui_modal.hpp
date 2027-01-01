// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <IconsFontAwesome6.h>

#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/framework/gui_builder.hpp"

constexpr imgui::ViewportConfig k_default_modal_viewport {
    .mode = imgui::ViewportMode::Modal,
    .positioning = imgui::ViewportPositioning::WindowAbsolute,
    .draw_background = DrawModalViewportBackgroundWithFullscreenDim,
    .draw_scrollbars = DrawLightScrollbars,
    .scrollbar_padding = k_scrollbar_rhs_space,
    .scrollbar_width = k_scrollbar_width,
    .scroll_button_size = k_scroll_button_size,
    .scrollbar_visibility = {imgui::ViewportScrollbarVisibility::Never,
                             imgui::ViewportScrollbarVisibility::Auto},
    .exclusive_focus = true,
    .close_on_click_outside = true,
    .close_on_escape = true,
};

constexpr imgui::ViewportConfig k_default_modal_subviewport {
    .draw_scrollbars = DrawLightScrollbars,
    .scrollbar_padding = k_scrollbar_rhs_space,
    .scrollbar_width = k_scrollbar_width,
    .scroll_button_size = k_scroll_button_size,
    .scrollbar_visibility = {imgui::ViewportScrollbarVisibility::Never,
                             imgui::ViewportScrollbarVisibility::Auto},
};

constexpr imgui::ViewportConfig k_dark_modal_subviewport = [] {
    auto cfg = k_default_modal_subviewport;
    cfg.draw_scrollbars = DrawDarkScrollbars;
    return cfg;
}();

// Creates the root container for a panel. Pass `name` to register a named rect equal to the modal bounds.
Box DoModalRootBox(GuiBuilder& builder, String name = {});

// Configuration structs for panel components
struct ModalHeaderConfig {
    Box parent;
    String title;
    bool* modeless {};
    // Rendered between the title and the lock/close icons. For a compact, secondary control that should be
    // reachable from the header without competing with the panel's main content.
    FunctionRef<void(GuiBuilder&, Box parent)> trailing_content {};
};

// Creates a standard panel header with title and close button
Box DoModalHeader(GuiBuilder& builder, ModalHeaderConfig const& config);

struct DividerOptions {
    f32 margin = 0;
    bool horizontal = false;
    bool vertical = false;
    bool subtle = false;
    GuiSurface surface = GuiSurface::Light;
    // Put the line on the first pixel row/column of its box instead of the centre, so that it sits flush
    // against whatever precedes it even when the layout lands on a sub-pixel position.
    bool snap_to_start = false;
};
Box DoModalDivider(GuiBuilder& builder,
                   Box parent,
                   DividerOptions options,
                   u64 id_extra = SourceLocationHash());

using ModalTabIndex = u8;

struct ModalTabConfig {
    Optional<String> icon;
    String text;
    ModalTabIndex index;
    String tooltip {};
};

struct ModalTabBarConfig {
    Box parent;
    Span<ModalTabConfig const> tabs;
    ModalTabIndex& current_tab_index;
};

// Creates a tab bar with configurable tabs
Box DoModalTabBar(GuiBuilder& builder, ModalTabBarConfig const& config);

struct ModalConfig {
    String title;
    bool* modeless {};
    Span<ModalTabConfig const> tabs;
    ModalTabIndex& current_tab_index;
};

// High-level function that creates a complete modal layout within an already open modal window.
Box DoModal(GuiBuilder& builder, ModalConfig const& config);

bool CheckboxButton(GuiBuilder& builder,
                    Box parent,
                    Optional<String> text,
                    bool state,
                    TooltipString tooltip = k_nullopt,
                    GuiSurface surface = GuiSurface::Light,
                    u64 id_extra = SourceLocationHash());

struct TextButtonOptions {
    String text;
    TooltipString tooltip = k_nullopt;
    bool fill_x = false;
    bool disabled = false;
    // The recommended or most-common action. Styled with the accent colour. Place it last (rightmost) in
    // the button row.
    bool is_default = false;
};

bool TextButton(GuiBuilder& builder,
                Box parent,
                TextButtonOptions const& options,
                u64 id_extra = SourceLocationHash());

Box IconButton(GuiBuilder& builder,
               Box parent,
               String icon,
               String tooltip,
               f32 font_size,
               f32x2 size,
               u64 id_extra = SourceLocationHash(),
               bool closes_popup_or_modal = false,
               bool disabled = false); // Still shows the tooltip, so it can explain why.

struct TextInputOptions {
    String text;
    String placeholder = {}; // Shown while the input is empty.
    TooltipString tooltip = k_nullopt;
    f32x2 size;
    bool border = true;
    bool background = true;
    bool multiline = false;
    GuiSurface surface = GuiSurface::Light;
};

struct TextInputResult {
    Box box;
    Optional<imgui::TextInputResult> result;
};

TextInputResult TextInput(GuiBuilder& builder,
                          Box parent,
                          TextInputOptions const& options,
                          u64 id_extra = SourceLocationHash());

struct IntFieldOptions {
    String label;
    TooltipString tooltip = k_nullopt;
    f32 width;
    s64 value;
    FunctionRef<s64(s64 value)> constrainer;
    GuiSurface surface = GuiSurface::Light;
    bool midi_note_names = false;
    bool greyed_out = false;
};

Optional<s64> IntField(GuiBuilder& builder,
                       Box parent,
                       IntFieldOptions const& options,
                       u64 id_extra = SourceLocationHash());

struct SearchBoxOptions {
    BoundedString<100>& text;
    TooltipString tooltip = k_nullopt;
    String placeholder = {};
    f32x2 size;
    GuiSurface surface = GuiSurface::Light;
};

// A pill-shaped search box: magnifying-glass icon, text input with placeholder text, and a clear button
// that appears once there's text.
void SearchBox(GuiBuilder& builder,
               Box parent,
               SearchBoxOptions const& options,
               u64 id_extra = SourceLocationHash());

// Settings rows: a label column on the left, with the controls it describes in a column on the right. Put
// SettingsSectionDivider between rows that aren't related.
constexpr f32 k_settings_lhs_width = 190.0f;
constexpr f32 k_settings_options_gap = 5.0f;
constexpr f32 k_settings_section_gap = 12.0f;

Box SettingsRow(GuiBuilder& builder, Box parent, u64 id_extra = SourceLocationHash());

// The label is centred on the first control of its row.
void SettingsLhsText(GuiBuilder& builder,
                     Box parent,
                     String text,
                     f32 first_control_height,
                     u64 id_extra = SourceLocationHash());

Box SettingsRhsColumn(GuiBuilder& builder, Box parent, f32 gap, u64 id_extra = SourceLocationHash());

void SettingsRhsText(GuiBuilder& builder, Box parent, String text, u64 id_extra = SourceLocationHash());

// Rows that belong together, without a divider between them.
Box SettingsRowGroup(GuiBuilder& builder, Box parent, u64 id_extra = SourceLocationHash());

void SettingsSectionDivider(GuiBuilder& builder, Box parent, u64 id_extra = SourceLocationHash());
