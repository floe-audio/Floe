// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include <IconsFontAwesome6.h>

#include "engine/engine.hpp"
#include "gui/controls/gui_keyboard.hpp"
#include "gui/core/gui_prefs.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/elements/gui_modal.hpp"
#include "gui/elements/gui_param_elements.hpp"
#include "gui/panels/gui_section_menu.hpp"
#include "processor/param_activity.hpp"
#include "processor/processor.hpp"

static bool IconButton(GuiBuilder& builder,
                       Box const parent,
                       String icon,
                       TooltipString tooltip,
                       f32 font_scale = 1.0f,
                       u64 id_extra = SourceLocationHash()) {
    auto const button = DoBox(builder,
                              parent,
                              {
                                  .id_extra = id_extra,
                                  .padding = {.lr = 3, .tb = 2},
                                  .button = true,
                                  .tooltip = tooltip,
                              });

    DoBox(builder,
          button,
          {
              .text = icon,
              .font = FontType::Icons,
              .font_size = k_font_icons_size * font_scale,
              .text_colour =
                  ColSet {
                      .base = k_dark_icon_col,
                      .hot {.c = Col::Highlight},
                  },
          });
    return button.button_fired;
}

static Optional<s64> OctaveDragger(GuiBuilder& builder,
                                   Box const parent,
                                   s64 value,
                                   s64 oct_lowest,
                                   s64 oct_highest,
                                   u64 id_extra = SourceLocationHash()) {
    auto percent = MapTo01((f32)value, (f32)oct_lowest, (f32)oct_highest);
    auto const box =
        DoBox(builder,
              parent,
              {
                  .id_extra = id_extra,
                  .size = {28, k_font_body_size},
                  .direction = Direction::Row,
                  .align = Align::Middle,
                  .cross_align = CrossAlign::Middle,
                  .tooltip = "The octave offset of the on-screen keyboard. It only changes which "
                             "notes the keyboard shows; it doesn't transpose anything you play from "
                             "a MIDI keyboard or your DAW."_s,
                  .tooltip_footer = "Drag up and down to set. Double-click to type."_s,
              });

    Optional<s64> new_value {};

    if (auto const viewport_r = BoxRect(builder, box)) {
        auto constexpr k_fmt_string = "{+}"_s;
        imgui::TextInputConfig constexpr k_input_config = {
            .chars_decimal = true,
            .centre_align = true,
            .escape_unfocuses = true,
            .select_all_when_opening = true,
        };
        DrawTextInputConfig constexpr k_draw_config = {
            .text_col = k_dark_text_col,
            .cursor_col = k_dark_text_col,
            .selection_col = {.c = Col::Highlight, .alpha = 128},
        };

        auto const window_r = builder.imgui.RegisterAndConvertRect(*viewport_r);
        auto const text = Format(builder.arena, k_fmt_string, value);
        auto const dragger_result = builder.imgui.DraggerBehaviour({
            .rect_in_window_coords = window_r,
            .id = box.imgui_id,
            .text = text,
            .min = 0,
            .max = 1,
            .value = percent,
            .default_value = 0,
            .text_input_button_cfg {
                .mouse_button = MouseButton::Left,
                .event = MouseButtonEvent::DoubleClick,
            },
            .text_input_cfg = k_input_config,
            .slider_cfg {
                .sensitivity = 200,
                .slower_with_shift = true,
                .default_on_modifer = true,
            },
        });

        if (dragger_result.new_string_value)
            new_value = ParseInt(*dragger_result.new_string_value, ParseIntBase::Decimal);

        if (dragger_result.value_changed)
            new_value = (s64)MapFrom01(percent, (f32)oct_lowest, (f32)oct_highest);

        if (dragger_result.text_input_result)
            DrawTextInput(builder.imgui, *dragger_result.text_input_result, k_draw_config);
        else {
            auto const draw_text = new_value ? Format(builder.arena, k_fmt_string, *new_value) : text;
            auto const pos = imgui::TextInputTextPos(draw_text, window_r, k_input_config, builder.fonts);
            builder.imgui.draw_list->AddText(pos, ToU32(k_draw_config.text_col), draw_text, {});
        }
    }

    return new_value;
}

static void DoBotPanel(GuiState& g) {
    auto& builder = g.builder;

    constexpr prefs::SetValueOptions k_silent {.dont_send_on_change_event = true,
                                               .dont_mark_as_changed = true};
    auto const prev_octave = prefs::LookupInt(g.prefs, prefs::key::k_gui_keyboard_octave).ValueOr(0);
    bool const key_range_screenshot_active = IsScreenshotRequest("key-range-bars"_s) ||
                                             IsScreenshotRequest("key-range-enlarged"_s) ||
                                             IsScreenshotRequest("keyboard"_s);
    DEFER {
        if (key_range_screenshot_active)
            prefs::SetValue(g.prefs, prefs::key::k_gui_keyboard_octave, prev_octave, k_silent);
    };
    if (key_range_screenshot_active) {
        g.mid_panel_state.tab = MidPanelTab::Layers;
        prefs::SetValue(g.prefs, prefs::key::k_gui_keyboard_octave, s64 {0}, k_silent);
    }
    if (IsScreenshotRequest("macros"_s)) {
        g.mid_panel_state.tab = MidPanelTab::Layers;
        g.bottom_panel_state.type = BottomPanelType::EditMacros;
    }
    if (IsScreenshotRequest("macros-play"_s) || IsScreenshotRequest("keyboard"_s)) {
        g.mid_panel_state.tab = MidPanelTab::Layers;
        g.bottom_panel_state.type = BottomPanelType::Play;
    }

    bool const perform_tab_active = g.mid_panel_state.tab == MidPanelTab::Perform;

    if (perform_tab_active || g.bottom_panel_state.type != BottomPanelType::EditMacros)
        g.macros_gui_state.revealed_empty_macro.Clear();

    auto const root = DoBox(builder,
                            {
                                .size = k_fill,
                                .gap = 0,
                                .direction = Direction::Row,
                                .cross_align = CrossAlign::Middle,
                                .fill = Col {.c = Col::Background0, .dark_mode = true},
                                .name = "bot-panel"_s,
                            });

    // Applied once the panel is drawn: the boxes made in this pass have to match the ones that were laid out.
    Optional<BottomPanelType> new_panel {};
    DEFER {
        if (new_panel) {
            g.bottom_panel_state.type = *new_panel;
            GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
        }
    };

    if (!perform_tab_active) {
        auto const tabs = DoBox(builder,
                                root,
                                {
                                    .size = {55, k_fill},
                                    .padding = {.lr = 3, .tb = 6},
                                    .gap = 2,
                                    .direction = Direction::Column,
                                    .align = Align::Middle,
                                    .cross_align = CrossAlign::Start,
                                    .fill = Col {.c = Col::Background0, .dark_mode = true},
                                    .name = "bot-panel.tabs"_s,
                                });

        auto const tab_button = [&](BottomPanelType type,
                                    TooltipString tooltip,
                                    String tooltip_footer = {},
                                    bool has_menu = false,
                                    u64 id_extra = SourceLocationHash()) {
            auto const name = [type]() -> String {
                switch (type) {
                    case BottomPanelType::Play: return "PLAY"_s;
                    case BottomPanelType::EditMacros: return "MACROS"_s;
                    case BottomPanelType::Count: PanicIfReached();
                }
            }();
            return DoTabButton(builder,
                               tabs,
                               name,
                               {
                                   .is_selected = type == g.bottom_panel_state.type,
                                   .show_menu_notch = has_menu && type == g.bottom_panel_state.type,
                                   .width = k_fill,
                                   .tooltip = tooltip,
                                   .tooltip_footer = tooltip_footer,
                               },
                               id_extra);
        };

        if (tab_button(BottomPanelType::Play, "Play tab: core UI for playing sounds"_s).button_fired)
            new_panel = BottomPanelType::Play;

        bool const macros_selected = g.bottom_panel_state.type == BottomPanelType::EditMacros;
        auto const macros_tab = tab_button(BottomPanelType::EditMacros,
                                           "Edit macros tab: change macro destinations and names"_s,
                                           macros_selected ? k_section_menu_tooltip_footer
                                                           : k_section_menu_right_click_tooltip_footer,
                                           true);
        if (macros_tab.button_fired && !macros_selected) new_panel = BottomPanelType::EditMacros;
        DoSectionMenuFor(g,
                         macros_tab,
                         {
                             .section = AllMacrosSection {},
                             .name = "Macros"_s,
                         },
                         macros_tab.button_fired && macros_selected);
    }

    if (perform_tab_active) {
        // Full-width keyboard
        constexpr s8 k_perform_num_octaves = 9;
        constexpr int k_perform_starting_octave = -1;

        auto const keyboard = DoBox(builder,
                                    root,
                                    {
                                        .size = k_fill,
                                        .margins = {.lrtb = 3},
                                    });
        if (auto const r = BoxRect(builder, keyboard)) {
            if (auto key = KeyboardGui(g, *r, k_perform_starting_octave, k_perform_num_octaves)) {
                g.engine.processor.gui_note_click_state.Store(
                    {
                        .velocity = key->velocity,
                        .key = key->note,
                        .is_held = key->is_down,
                    },
                    StoreMemoryOrder::Release);
                g.engine.host.request_process(&g.engine.host);
            }
        }
    } else if (g.bottom_panel_state.type == BottomPanelType::Play) {
        // Macro knobs.
        {
            auto const shown_macros = ShownMacroIndices(g.engine.processor.main_macro_destinations);
            // One row holds eight knobs before the keyboard gets too narrow to play.
            bool const two_rows = shown_macros.size > 8;

            auto const macro_box = DoBox(builder,
                                         root,
                                         {
                                             .size = {k_hug, k_fill},
                                             .margins = {.lr = 3, .tb = two_rows ? 0.0f : 3.0f},
                                             .padding = {.lr = 20},
                                             .gap = two_rows ? 2.0f : 30.0f,
                                             .direction = two_rows ? Direction::Column : Direction::Row,
                                             .align = Align::Middle,
                                             .cross_align = two_rows ? CrossAlign::Start : CrossAlign::Middle,
                                             .fill = Col {.c = Col::None},
                                             .radius = k_corner_rounding,
                                             .name = "bot-panel.play-macros"_s,
                                         });

            auto const activity_context = CreateParamActivityContext(g.engine.processor);
            auto const do_macro_knob = [&](Box parent, u8 macro_index) {
                auto const inactive_reason = MacroInactiveReason(activity_context,
                                                                 g.engine.processor.main_macro_destinations,
                                                                 macro_index);
                DoKnobParameter(g,
                                parent,
                                g.engine.processor.main_params.DescribedValue(k_macro_params[macro_index]),
                                {
                                    .width = two_rows ? 20.0f : k_small_knob_width,
                                    .greyed_out = inactive_reason.size != 0,
                                    .small_label = two_rows,
                                    .inactive_reason = inactive_reason,
                                    .override_label = g.engine.macro_names[macro_index],
                                });
            };

            if (!two_rows) {
                for (auto const macro_index : shown_macros)
                    do_macro_knob(macro_box, macro_index);
            } else {
                auto const num_columns = (shown_macros.size + 1) / 2;
                for (auto const row_index : Range<usize>(2)) {
                    auto const row = DoBox(builder,
                                           macro_box,
                                           {
                                               .id_extra = row_index,
                                               .size = {k_hug, k_hug},
                                               .gap = 35,
                                               .direction = Direction::Row,
                                           });
                    for (auto const column_index : Range(num_columns)) {
                        auto const shown_index = (row_index * num_columns) + column_index;
                        if (shown_index < shown_macros.size) do_macro_knob(row, shown_macros[shown_index]);
                    }
                }
            }
        }

        auto const keyboard_octave =
            Clamp<s64>(prefs::LookupInt(g.prefs, prefs::key::k_gui_keyboard_octave).ValueOr(0),
                       k_octave_lowest,
                       k_octave_highest);

        {
            auto const keyboard = DoBox(builder,
                                        root,
                                        {
                                            .size = k_fill,
                                            .margins = {.l = 0, .r = 3, .tb = 3},
                                            .name = "bot-keyboard"_s,
                                        });
            if (auto const r = BoxRect(builder, keyboard)) {
                if (auto key = KeyboardGui(g, *r, (int)keyboard_octave)) {
                    g.engine.processor.gui_note_click_state.Store(
                        {
                            .velocity = key->velocity,
                            .key = key->note,
                            .is_held = key->is_down,
                        },
                        StoreMemoryOrder::Release);
                    g.engine.host.request_process(&g.engine.host);
                }
            }
        }

        {
            auto const octave_box = DoBox(builder,
                                          root,
                                          {
                                              .size = {k_hug, k_fill},
                                              .direction = Direction::Column,
                                              .align = Align::Middle,
                                              .cross_align = CrossAlign::Middle,
                                              .name = "bot-panel.octave"_s,
                                          });

            Optional<s64> new_octave {};

            if (IconButton(builder,
                           octave_box,
                           ICON_FA_CARET_UP,
                           "Move the on-screen keyboard up one octave. It only changes which notes the "
                           "keyboard shows, not what your MIDI keyboard or DAW plays."_s))
                new_octave = Min<s64>(keyboard_octave + 1, k_octave_highest);

            if (auto const v =
                    OctaveDragger(builder, octave_box, keyboard_octave, k_octave_lowest, k_octave_highest))
                new_octave = *v;

            if (IconButton(builder,
                           octave_box,
                           ICON_FA_CARET_DOWN,
                           "Move the on-screen keyboard down one octave. It only changes which notes the "
                           "keyboard shows, not what your MIDI keyboard or DAW plays."_s))
                new_octave = Max<s64>(keyboard_octave - 1, k_octave_lowest);

            if (new_octave) prefs::SetValue(g.prefs, prefs::key::k_gui_keyboard_octave, *new_octave);
        }
    } else {
        switch (g.bottom_panel_state.type) {
            case BottomPanelType::EditMacros: {
                DoMacrosEditGui(g,
                                DoBox(builder,
                                      root,
                                      {
                                          .size = k_fill,
                                      }));
                break;
            }
            case BottomPanelType::Play:
            case BottomPanelType::Count: PanicIfReached();
        }
    }
}

void BotPanel(GuiState& g, Rect const r) {
    DoBoxViewport(g.builder,
                  {
                      .run = [&g](GuiBuilder&) { DoBotPanel(g); },
                      .bounds = r,
                      .imgui_id = g.imgui.MakeId("BotPanel"),
                      .viewport_config = ({
                          auto cfg = k_default_modal_subviewport;
                          cfg.scrollbar_visibility = imgui::ViewportScrollbarVisibility::Never;
                          cfg;
                      }),
                  });
}

constexpr u64 k_type_id = HashFnv1a("bottom_panel.type");

GuiSubsystem<BottomPanelState> const g_bot_panel_subsystem {
    .encode =
        [](BottomPanelState const& s, imgui::Context&, persistent_store::StoreTable& out, Arena& arena) {
            persistent_store::AddValue(out, arena, k_type_id, s.type);
        },
    .decode =
        [](BottomPanelState& s, imgui::Context&, persistent_store::StoreTable const& store) {
            persistent_store::ReadEnum(store, k_type_id, s.type);
        },
};
