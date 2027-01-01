// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/elements/gui_modal.hpp"

#include "shared/audio/audio_utils.hpp"

#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/framework/font_type.hpp"

Box DoModalRootBox(GuiBuilder& builder, String name) {
    return DoBox(builder,
                 {
                     .size = k_fill,
                     .direction = Direction::Column,
                     .name = name,
                 });
}

// Creates a standard panel header with title and close button
Box DoModalHeader(GuiBuilder& builder, ModalHeaderConfig const& config) {
    ASSERT(config.title.size);
    auto const title_container = DoBox(builder,
                                       config.parent,
                                       {
                                           .size = {k_fill, k_hug},
                                           .padding = {.lrtb = k_default_spacing},
                                           .gap = k_default_spacing * 1.2f,
                                           .direction = Direction::Row,
                                           .align = Align::Justify,
                                       });

    DoBox(builder,
          title_container,
          {
              .text = config.title,
              .font = FontType::Heading1,
              .size = {k_fill, k_font_heading1_size},
          });

    if (config.trailing_content) config.trailing_content(builder, title_container);

    if (config.modeless) {
        if (DoBox(builder,
                  title_container,
                  {
                      .text = *config.modeless ? ICON_FA_UNLOCK : ICON_FA_LOCK,
                      .font = FontType::Icons,
                      .radius = k_corner_rounding,
                      .button = true,
                      .hit_margin = 8,
                      .highlight = true,
                  })
                .button_fired) {
            if (!config.modeless) builder.imgui.CloseTopModal();
            *config.modeless = !*config.modeless;
        }
    }

    DoBox(builder,
          title_container,
          {
              .text = ICON_FA_XMARK,
              .font = FontType::Icons,
              .radius = k_corner_rounding,
              .button =
                  imgui::ButtonConfig {
                      .closes_popup_or_modal = true,
                  },
              .hit_margin = 8,
              .highlight = true,
          });

    return title_container;
}

Box DoModalDivider(GuiBuilder& builder, Box parent, DividerOptions options, u64 id_extra) {
    auto const one_pixel = PixelsToWw(1.0f);
    auto const box =
        DoBox(builder,
              parent,
              {
                  .id_extra = id_extra,
                  .size = options.horizontal ? f32x2 {k_fill, one_pixel} : f32x2 {one_pixel, k_fill},
                  .margins = {.lr = options.vertical ? options.margin : 0,
                              .tb = options.horizontal ? options.margin : 0},
                  .align = Align::Middle,
              });

    // Bypass DoBox's background fill so the line lands on a pixel boundary regardless of the layout's
    // sub-pixel position. Without this, a 1-px-tall fill at e.g. y=12.5 spreads across two rows at ~50%
    // coverage, producing a blurry double-line.
    if (auto const viewport_r = BoxRect(builder, box)) {
        auto const r = builder.imgui.ViewportRectToWindowRect(*viewport_r);
        auto const col = ToU32(Col {.c = !options.subtle ? Col::Surface2 : Col::Surface0,
                                    .dark_mode = NeedsDarkModeColours(options.surface)});
        f32x2 p_min;
        f32x2 p_max;
        if (options.horizontal) {
            auto const y = options.snap_to_start ? Floor(r.y) : Round(r.Centre().y);
            p_min = {Floor(r.x), y};
            p_max = {Ceil(r.Right()), y + 1.0f};
        } else {
            auto const x = options.snap_to_start ? Floor(r.x) : Round(r.Centre().x);
            p_min = {x, Floor(r.y)};
            p_max = {x + 1.0f, Ceil(r.Bottom())};
        }
        builder.imgui.draw_list->AddRectFilled(p_min, p_max, col);
    }

    return box;
}

// Creates a tab bar with configurable tabs
Box DoModalTabBar(GuiBuilder& builder, ModalTabBarConfig const& config) {
    constexpr auto k_tab_border = 4;
    auto const tab_container = DoBox(builder,
                                     config.parent,
                                     {
                                         .size = {k_fill, k_hug},
                                         .padding = {.lr = k_tab_border, .t = k_tab_border},
                                         .direction = Direction::Row,
                                         .cross_align = CrossAlign::Start,
                                         .fill = Col {.c = Col::Background1},
                                     });
    if (auto const r = BoxRect(builder, tab_container))
        DrawTabTrack(builder.imgui, builder.imgui.ViewportRectToWindowRect(*r));

    for (auto const& tab : config.tabs) {
        bool const is_current = tab.index == config.current_tab_index;

        auto const tab_box =
            DoBox(builder,
                  tab_container,
                  {
                      .id_extra = tab.index,
                      .padding = {.lr = k_default_spacing, .tb = 4},
                      .gap = 5,
                      .direction = Direction::Row,
                      .fill = Col {.c = is_current ? Col::Background0 : Col::None},
                      .radius = k_corner_rounding,
                      .rounded_corners = 0b1100,
                      .button = !is_current,
                      .highlight = true,
                      .tooltip = tab.tooltip.size ? TooltipString(tab.tooltip) : TooltipString(k_nullopt),
                  });

        if (tab_box.button_fired) config.current_tab_index = tab.index;

        if (is_current)
            if (auto const r = BoxRect(builder, tab_box))
                DrawSelectedTabEdge(builder.imgui, builder.imgui.ViewportRectToWindowRect(*r));

        if (tab.icon) {
            DoBox(builder,
                  tab_box,
                  BoxConfig {
                      .text = *tab.icon,
                      .font = FontType::Icons,
                      .font_size = k_font_icons_size * 0.8f,
                      .text_colour = Col {.c = is_current ? Col::Subtext0 : Col::Overlay1},
                  });
        }

        DoBox(builder,
              tab_box,
              {
                  .text = tab.text,
                  .text_colour = Col {.c = is_current ? Col::Text : Col::Subtext0},
              });
    }

    return tab_container;
}

// High-level function that creates a complete modal layout within an already open modal window.
Box DoModal(GuiBuilder& builder, ModalConfig const& config) {
    auto const root = DoModalRootBox(builder);

    DoModalHeader(builder,
                  {
                      .parent = root,
                      .title = config.title,
                      .modeless = config.modeless,
                  });

    DoModalTabBar(builder,
                  {
                      .parent = root,
                      .tabs = config.tabs,
                      .current_tab_index = config.current_tab_index,
                  });

    return root;
}

bool CheckboxButton(GuiBuilder& builder,
                    Box parent,
                    Optional<String> text,
                    bool state,
                    TooltipString tooltip,
                    GuiSurface surface,
                    u64 id_extra) {
    auto const dark_mode = NeedsDarkModeColours(surface);
    // On GuiSurface::Light the box is an empty well that fills with a lit cap when on.
    auto const lit = state && !dark_mode;
    auto const button = DoBox(builder,
                              parent,
                              {
                                  .id_extra = id_extra,
                                  .gap = text ? k_medium_gap : 0.0f,
                                  .direction = Direction::Row,
                                  .button = true,
                                  .tooltip = tooltip,
                              });

    DoBox(
        builder,
        button,
        {
            .text = state ? ICON_FA_CHECK : ""_s,
            .font = FontType::Icons,
            .font_size = k_font_icons_size * 0.7f,
            .text_colour = lit ? Col {.c = Col::Highlight950} : Col {.c = Col::Text, .dark_mode = dark_mode},
            .text_justify = TextJustification::Centred,
            .size = k_icon_button_size,
            .fill = lit         ? Col {.c = Col::Highlight400}
                    : dark_mode ? Col {.c = Col::Background2, .dark_mode = true}
                                : Col {.c = Col::Background1},
            .border = Col {.c = dark_mode ? Col::Overlay0 : Col::None, .dark_mode = dark_mode},
            .radius = k_corner_rounding,
            .control_surface = lit ? ControlSurface::Normal : ControlSurface::Inset,
            .highlight = true,
        });

    if (text)
        DoBox(builder,
              button,
              {
                  .text = *text,
                  .text_colour = Col {.c = Col::Text, .dark_mode = dark_mode},
              });

    return button.button_fired;
}

bool TextButton(GuiBuilder& builder, Box parent, TextButtonOptions const& options, u64 id_extra) {
    auto const button =
        DoBox(builder,
              parent,
              {
                  .id_extra = id_extra,
                  .size = {options.fill_x ? k_fill : k_hug, k_hug},
                  .padding = {.lr = 8, .tb = k_button_padding_y},
                  .align = Align::Middle,
                  .fill = Col {.c = options.disabled     ? Col::Background1
                                    : options.is_default ? Col::Highlight400
                                                         : Col::White},
                  .border = Col {.c = options.disabled ? Col::Background2 : Col::None},
                  .radius = k_corner_rounding,
                  .control_surface = options.disabled ? ControlSurface::None : ControlSurface::Normal,
                  .button = !options.disabled,
                  .highlight = !options.disabled,
                  .tooltip = options.disabled ? k_nullopt : options.tooltip,
              });

    DoBox(builder,
          button,
          {
              .text = options.text,
              .font = FontType::Body,
              .text_colour = Col {.c = options.disabled     ? Col::Surface1
                                       : options.is_default ? Col::Highlight950
                                                            : Col::Text},
              .text_justify = TextJustification::Centred,
              .text_overflow = TextOverflow::DotsOnRight,
              .size = options.fill_x ? f32x2 {k_fill, k_font_body_size} : f32x2(k_hug),
          });

    return button.button_fired;
}

Box IconButton(GuiBuilder& builder,
               Box parent,
               String icon,
               String tooltip,
               f32 font_size,
               f32x2 size,
               u64 id_extra,
               bool closes_popup_or_modal,
               bool disabled) {
    auto const button = DoBox(builder,
                              parent,
                              {
                                  .id_extra = id_extra,
                                  .size = size,
                                  .align = Align::Middle,
                                  .cross_align = CrossAlign::Middle,
                                  .radius = k_corner_rounding,
                                  .button = disabled ? k_nullopt
                                                     : Optional<imgui::ButtonConfig>(imgui::ButtonConfig {
                                                           .closes_popup_or_modal = closes_popup_or_modal,
                                                       }),
                                  .highlight = !disabled,
                                  .tooltip = tooltip,
                              });

    DoBox(builder,
          button,
          {
              .text = icon,
              .font = FontType::Icons,
              .font_size = font_size,
              .text_colour = Col {.c = disabled ? Col::Surface1 : Col::Subtext0},
          });

    return button;
}

TextInputResult TextInput(GuiBuilder& builder, Box parent, TextInputOptions const& options, u64 id_extra) {
    auto const dm = NeedsDarkModeColours(options.surface);
    // On GuiSurface::Light the inset surface draws the edge of a field that has a background.
    auto const resting_border = options.border && (dm || !options.background);
    auto const box =
        DoBox(builder,
              parent,
              {
                  .id_extra = id_extra,
                  .size = options.size,
                  .align = Align::Middle,
                  .fill = Col {.c = !options.background ? Col::None
                                    : dm                ? Col::Background2
                                                        : Col::Background1,
                               .dark_mode = dm},
                  .border =
                      ColSet {
                          .base = {.c = resting_border ? Col::Overlay0 : Col::None, .dark_mode = dm},
                          .hot = {.c = resting_border ? Col::Overlay1 : Col::None, .dark_mode = dm},
                          .active = {.c = options.border ? Col::Blue : Col::None, .dark_mode = dm},
                      },
                  .radius = k_corner_rounding,
                  .control_surface = options.background ? ControlSurface::Inset : ControlSurface::None,
                  .tooltip = options.tooltip,
              });

    Optional<imgui::TextInputResult> result {};

    if (auto const r = BoxRect(builder, box)) {
        auto const window_r = builder.imgui.RegisterAndConvertRect(*r);
        result = builder.imgui.TextInputBehaviour({
            .rect_in_window_coords = window_r,
            .id = box.imgui_id,
            .text = options.text,
            .placeholder_text = options.placeholder,
            .input_cfg =
                {
                    .x_padding = WwToPixels(4.0f),
                    .centre_align = false,
                    .escape_unfocuses = true,
                    .select_all_when_opening = false,
                    .multiline = options.multiline,
                },
            .button_cfg =
                {
                    .mouse_button = MouseButton::Left,
                    .event = MouseButtonEvent::Down,
                },
        });

        DrawTextInput(builder.imgui,
                      *result,
                      {
                          .text_col = {.c = Col::Text, .dark_mode = dm},
                          .cursor_col = {.c = Col::Text, .dark_mode = dm},
                          .selection_col = {.c = Col::Highlight, .dark_mode = dm, .alpha = 128},
                      });
    }

    return {.box = box, .result = result};
}

Optional<s64> IntField(GuiBuilder& builder, Box parent, IntFieldOptions const& options, u64 id_extra) {
    auto const dm = NeedsDarkModeColours(options.surface);
    auto const greyed = options.greyed_out;
    auto const text_col = Col {.c = greyed ? Col::Overlay0 : Col::Text, .dark_mode = dm};
    auto const stepper_col = dm || greyed ? text_col : Col {.c = Col::Subtext0};
    auto const min = options.constrainer(SmallestRepresentableValue<s64>());
    auto const max = options.constrainer(LargestRepresentableValue<s64>());
    auto value = Clamp(options.value, min, max);
    auto const initial_value = value;
    auto const container = DoBox(builder,
                                 parent,
                                 {
                                     .id_extra = id_extra,
                                     .gap = k_medium_gap,
                                     .direction = Direction::Row,
                                     .cross_align = CrossAlign::Middle,
                                 });

    // On GuiSurface::Light the value is sunk and the stepper buttons are a raised segment within it, kept
    // clear of the edge that the inset surface draws.
    auto const surface_edge_width = dm ? 0.0f : PixelsToWw(HairlineThickness());
    auto const item_container =
        DoBox(builder,
              container,
              {
                  .padding = {.l = 4, .r = surface_edge_width, .tb = surface_edge_width},
                  .direction = Direction::Row,
                  .cross_align = CrossAlign::Middle,
                  .fill = Col {.c = dm ? Col::Background2 : Col::Background1, .dark_mode = dm},
                  .border = Col {.c = dm ? Col::Overlay0 : Col::None, .dark_mode = dm},
                  .radius = k_corner_rounding,
                  .control_surface = ControlSurface::Inset,
              });

    String display_string;
    if (options.midi_note_names && value >= 0 && value <= 127)
        display_string = NoteName((u7)value);
    else
        display_string = builder.arena.Clone(IntToString(value));

    Optional<imgui::TextInputResult> text_input_result {};

    // Dragger text area.
    auto const dragger_box = DoBox(builder,
                                   item_container,
                                   {
                                       .text = display_string,
                                       .text_colour = text_col,
                                       .text_justify = TextJustification::CentredLeft,
                                       .size = {options.width, 20},
                                       .tooltip = options.tooltip,
                                   });

    // Dragger behaviour.
    if (!greyed) {
        if (auto const viewport_r = BoxRect(builder, dragger_box)) {
            auto const window_r = builder.imgui.RegisterAndConvertRect(*viewport_r);

            auto val = (f32)value;

            auto const dragger_result = builder.imgui.DraggerBehaviour({
                .rect_in_window_coords = window_r,
                .id = dragger_box.imgui_id,
                .text = display_string,
                .min = (f32)min,
                .max = (f32)max,
                .value = val,
                .default_value = (f32)min,
                .text_input_button_cfg {
                    .mouse_button = MouseButton::Left,
                    .event = MouseButtonEvent::DoubleClick,
                },
                .text_input_cfg {
                    .x_padding = WwToPixels(4.0f),
                    .chars_decimal = !options.midi_note_names,
                    .chars_note_names = options.midi_note_names,
                    .centre_align = false,
                    .escape_unfocuses = true,
                    .select_all_when_opening = true,
                },
                .slider_cfg {
                    .sensitivity = 15,
                    .slower_with_shift = true,
                    .default_on_modifer = true,
                },
            });

            if (dragger_result.value_changed) value = options.constrainer((s64)(int)val);

            if (dragger_result.new_string_value) {
                if (options.midi_note_names) {
                    if (auto const midi_note = MidiNoteFromName(*dragger_result.new_string_value))
                        value = options.constrainer((s64)midi_note.Value());
                } else if (auto const o = ParseInt(*dragger_result.new_string_value, ParseIntBase::Decimal)) {
                    value = options.constrainer(o.Value());
                }
            }

            text_input_result = dragger_result.text_input_result;
        }
    }

    auto const k_button_width = 13.0f;

    if (DoBox(builder,
              item_container,
              {
                  .text = ICON_FA_CARET_LEFT,
                  .font = FontType::Icons,
                  .text_colour = stepper_col,
                  .text_justify = TextJustification::Centred,
                  .size = {k_button_width, k_fill},
                  .fill = Col {.c = dm ? Col::None : Col::White},
                  .border = Col {.c = dm ? Col::None : Col::Surface0},
                  .border_edges = 0b0001,
                  .radius = dm ? k_corner_rounding : 0,
                  .rounded_corners = 0b1001,
                  .button = !greyed,
                  .highlight = !greyed,
                  .tooltip = greyed ? TooltipString(k_nullopt) : TooltipString("Decrease value"_s),
              })
            .button_fired) {
        value = options.constrainer(value - 1);
    }

    if (DoBox(builder,
              item_container,
              {
                  .text = ICON_FA_CARET_RIGHT,
                  .font = FontType::Icons,
                  .text_colour = stepper_col,
                  .text_justify = TextJustification::Centred,
                  .size = {k_button_width, k_fill},
                  .fill = Col {.c = dm ? Col::None : Col::White},
                  .border = Col {.c = dm ? Col::None : Col::Surface0},
                  .border_edges = 0b0001,
                  .radius = k_corner_rounding,
                  .rounded_corners = 0b0110,
                  .button = !greyed,
                  .highlight = !greyed,
                  .tooltip = greyed ? TooltipString(k_nullopt) : TooltipString("Increase value"_s),
              })
            .button_fired) {
        value = options.constrainer(value + 1);
    }

    // Draw text input overlay after the dragger so it's on top.
    if (text_input_result) {
        if (auto const rel_r = BoxRect(builder, dragger_box)) {
            auto const r = builder.imgui.ViewportRectToWindowRect(*rel_r);
            DrawParameterTextInput(builder.imgui,
                                   r,
                                   *text_input_result,
                                   {.surface = options.surface, .draw_border = false});
        }
    }

    // label
    if (options.label.size)
        DoBox(builder,
              container,
              {
                  .text = options.label,
                  .text_colour = Col {.c = Col::Text, .dark_mode = dm},
                  .tooltip = options.tooltip,
              });

    if (value != initial_value) return value;
    return k_nullopt;
}

void SearchBox(GuiBuilder& builder, Box parent, SearchBoxOptions const& options, u64 id_extra) {
    auto const dm = NeedsDarkModeColours(options.surface);

    auto const box = DoBox(builder,
                           parent,
                           {
                               .id_extra = id_extra,
                               .size = options.size,
                               .padding = {.lr = k_small_gap},
                               .direction = Direction::Row,
                               .cross_align = CrossAlign::Middle,
                               .fill = Col {.c = dm ? Col::Surface0 : Col::Background1, .dark_mode = dm},
                               .radius = k_corner_rounding,
                               .control_surface = ControlSurface::Inset,
                           });

    DoBox(builder,
          box,
          {
              .text = ICON_FA_MAGNIFYING_GLASS,
              .font = FontType::Icons,
              .font_size = options.size.y * 0.8f,
              .text_colour = Col {.c = Col::Subtext0, .dark_mode = dm},
          });

    auto const text_input_box = DoBox(builder,
                                      box,
                                      {
                                          .size = {k_fill, options.size.y},
                                          .radius = k_corner_rounding,
                                          .tooltip = options.tooltip,
                                      });

    Optional<imgui::TextInputResult> result {};
    if (auto const r = BoxRect(builder, text_input_box)) {
        auto const window_r = builder.imgui.RegisterAndConvertRect(*r);
        result = builder.imgui.TextInputBehaviour({
            .rect_in_window_coords = window_r,
            .id = text_input_box.imgui_id,
            .text = (String)options.text,
            .placeholder_text = options.placeholder,
            .input_cfg =
                {
                    .x_padding = WwToPixels(4.0f),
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

        DrawTextInput(builder.imgui,
                      *result,
                      {
                          .text_col = {.c = Col::Text, .dark_mode = dm},
                          .cursor_col = {.c = Col::Text, .dark_mode = dm},
                          .selection_col = {.c = Col::Highlight, .dark_mode = dm, .alpha = 128},
                      });
    }

    if (result && result->buffer_changed) {
        AssignTruncating(options.text, result->text);
        GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
    }

    if (options.text.size) {
        if (DoBox(builder,
                  box,
                  {
                      .text = ICON_FA_XMARK,
                      .font = FontType::Icons,
                      .font_size = options.size.y * 0.9f,
                      .text_colour = Col {.c = Col::Subtext0, .dark_mode = dm},
                      .button = true,
                      .highlight = true,
                      .tooltip = "Clear search"_s,
                  })
                .button_fired) {
            options.text.size = 0;
        }
    }
}

Box SettingsRow(GuiBuilder& builder, Box parent, u64 id_extra) {
    return DoBox(builder,
                 parent,
                 {
                     .id_extra = id_extra,
                     .size = {k_fill, k_hug},
                     .direction = Direction::Row,
                     .cross_align = CrossAlign::Start,
                 });
}

void SettingsLhsText(GuiBuilder& builder, Box parent, String text, f32 first_control_height, u64 id_extra) {
    DoBox(builder,
          parent,
          {
              .id_extra = id_extra,
              .text = text,
              .font = FontType::Body,
              .text_justify = TextJustification::CentredLeft,
              .size = {k_settings_lhs_width, first_control_height},
          });
}

Box SettingsRhsColumn(GuiBuilder& builder, Box parent, f32 gap, u64 id_extra) {
    return DoBox(builder,
                 parent,
                 {
                     .id_extra = id_extra,
                     .size = {k_fill, k_hug},
                     .gap = gap,
                     .direction = Direction::Column,
                     .cross_align = CrossAlign::Start,
                 });
}

void SettingsRhsText(GuiBuilder& builder, Box parent, String text, u64 id_extra) {
    DoBox(builder,
          parent,
          {
              .id_extra = id_extra,
              .text = text,
              .font = FontType::BodyItalic,
              .text_colour = Col {.c = Col::Subtext0},
          });
}

Box SettingsRowGroup(GuiBuilder& builder, Box parent, u64 id_extra) {
    return DoBox(builder,
                 parent,
                 {
                     .id_extra = id_extra,
                     .size = {k_fill, k_hug},
                     .gap = k_medium_gap,
                     .direction = Direction::Column,
                 });
}

void SettingsSectionDivider(GuiBuilder& builder, Box parent, u64 id_extra) {
    DoModalDivider(builder, parent, {.horizontal = true, .subtle = true}, id_extra);
}
