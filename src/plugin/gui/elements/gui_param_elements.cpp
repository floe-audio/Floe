// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/elements/gui_param_elements.hpp"

#include "common_infrastructure/audio_utils.hpp"
#include "common_infrastructure/descriptors/param_descriptors.hpp"

#include "engine/engine.hpp"
#include "gui/core/gui_prefs.hpp"
#include "gui/core/gui_screenshot.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/elements/gui_modal.hpp"
#include "gui/elements/gui_popup_menu.hpp"
#include "gui/overlays/gui_confirmation_dialog.hpp"
#include "gui/panels/gui_legacy_params_panel.hpp"
#include "gui/panels/gui_macros.hpp"
#include "gui_framework/gui_frame.hpp"
#include "processing_utils/filters.hpp"
#include "processor/param.hpp"
#include "processor/processor.hpp"

constexpr f32 k_row_button_label_gap_y = 6;

bool DoResetSectionMenuItems(GuiState& g,
                             Box menu_root,
                             StateSnapshotSection const& section,
                             String name,
                             bool no_icon_gap,
                             ApplySectionOptions default_reset_options) {
    bool fired = false;

    if (MenuItem(g.builder,
                 menu_root,
                 {
                     .text = Format(g.scratch_arena, "Reset {} to Default"_s, name),
                     .no_icon_gap = no_icon_gap,
                 })
            .button_fired) {
        ApplySectionOfState(g.engine, DefaultStateSnapshot(), section, section, default_reset_options);
        fired = true;
    }

    if (auto const pinned = PinnedPresetState(g.engine)) {
        if (MenuItem(g.builder,
                     menu_root,
                     {
                         .text = Format(g.scratch_arena,
                                        "Reset {} to \"{}\" state"_s,
                                        name,
                                        pinned->extras.display_name),
                         .no_icon_gap = no_icon_gap,
                     })
                .button_fired) {
            ApplySectionOfState(g.engine, *pinned, section, section);
            fired = true;
        }
    }

    return fired;
}

static void DoParamContextMenu(GuiState& g, Box root, Span<ParamIndex const> param_indices) {
    for (auto const param_index : param_indices) {
        g.imgui.PushId(ToInt(param_index));
        DEFER { g.imgui.PopId(); };

        if (param_indices.size != 1) {
            MenuItem(
                g.builder,
                root,
                {
                    .text =
                        Format(g.scratch_arena, "{}: ", k_param_descriptors[ToInt(param_index)].gui_label),
                    .mode = MenuItemOptions::Mode::Disabled,
                });
        }

        {
            StateSnapshotSection const param_target_section {ParamSection {param_index}};

            if (MenuItem(g.builder,
                         root,
                         {
                             .text = "Copy Value"_s,
                             .tooltip = "Copy this parameter's value"_s,
                         })
                    .button_fired) {
                g.snapshot_clipboard = GuiState::CopiedSection {
                    .snapshot = CurrentStateSnapshot(g.engine),
                    .section = param_target_section,
                };
            }

            auto const can_paste_param = g.snapshot_clipboard.HasValue() &&
                                         g.snapshot_clipboard->section.tag == StateSnapshotSectionKind::Param;

            if (MenuItem(g.builder,
                         root,
                         {
                             .text = "Paste Value"_s,
                             .tooltip = "Overwrite this parameter with the previously copied value"_s,
                             .mode = can_paste_param ? MenuItemOptions::Mode::Active
                                                     : MenuItemOptions::Mode::Disabled,
                         })
                    .button_fired &&
                can_paste_param) {
                ApplySectionOfState(g.engine,
                                    g.snapshot_clipboard->snapshot,
                                    g.snapshot_clipboard->section,
                                    param_target_section);
            }
        }

        if (k_param_descriptors[ToInt(param_index)].value_type == ParamValueType::Float) {
            if (MenuItem(g.builder,
                         root,
                         {
                             .text = "Enter Value",
                             .tooltip = "Open a text input to enter a value for the parameter"_s,
                         })
                    .button_fired) {
                g.param_text_editor_to_open = GuiState::ParamTextEditorRequest {.param = param_index};
            }
        }

        if (MenuItem(g.builder,
                     root,
                     {
                         .text = "Reset Value to Default",
                         .tooltip = "Reset the parameter to its default value"_s,
                     })
                .button_fired) {
            SetParameterValue(g.engine.processor,
                              param_index,
                              k_param_descriptors[ToInt(param_index)].default_linear_value,
                              {});
        }

        if (auto const pinned = PinnedPresetState(g.engine)) {
            if (MenuItem(g.builder,
                         root,
                         {
                             .text = Format(g.scratch_arena,
                                            "Reset Value to \"{}\" state",
                                            pinned->extras.display_name),
                             .tooltip = "Reset the parameter to its value in the original state"_s,
                         })
                    .button_fired) {
                SetParameterValue(g.engine.processor, param_index, pinned->LinearParam(param_index), {});
            }
        }

        if (auto const layer_param = LayerParamIndexAndLayerFor(param_index)) {
            if (layer_param->param == LayerParamIndex::TuneSemitone) {
                MenuDivider(g.builder, root);

                auto const pitch = g.engine.processor.main_params.DescribedValue(param_index);

                struct OctaveItem {
                    f32 delta;
                    String text;
                    String tooltip;
                };
                for (auto const [index, item] : Enumerate(ArrayT<OctaveItem>({
                         {12, "+1 Octave"_s, "Raise the pitch by 12 semitones"_s},
                         {-12, "-1 Octave"_s, "Lower the pitch by 12 semitones"_s},
                     }))) {
                    g.imgui.PushId(index);
                    DEFER { g.imgui.PopId(); };

                    auto const new_value = pitch.LinearValue() + item.delta;
                    auto const fits = pitch.info.linear_range.Contains(new_value);
                    if (MenuItem(g.builder,
                                 root,
                                 {
                                     .text = item.text,
                                     .tooltip = item.tooltip,
                                     .mode = fits ? MenuItemOptions::Mode::Active
                                                  : MenuItemOptions::Mode::Disabled,
                                 })
                            .button_fired &&
                        fits) {
                        SetParameterValue(g.engine.processor, param_index, new_value, {});
                    }
                }
            } else if (layer_param->param == LayerParamIndex::TuneCents) {
                MenuDivider(g.builder, root);

                auto const detune = g.engine.processor.main_params.DescribedValue(param_index);
                auto const cents_value = detune.ProjectedValue();

                auto const whole_semitones = Trunc(Round(cents_value) / 100.0f);

                auto const semitone_index =
                    ParamIndexFromLayerParamIndex(layer_param->layer_num, LayerParamIndex::TuneSemitone);
                auto const pitch = g.engine.processor.main_params.DescribedValue(semitone_index);

                auto const foldable_semitones =
                    Trunc(Clamp(whole_semitones,
                                pitch.info.linear_range.min - pitch.LinearValue(),
                                pitch.info.linear_range.max - pitch.LinearValue()));

                if (MenuItem(g.builder,
                             root,
                             {
                                 .text = "Fold into Pitch"_s,
                                 .tooltip = "Move whole semitones from Detune into the Pitch parameter"_s,
                                 .mode = foldable_semitones != 0 ? MenuItemOptions::Mode::Active
                                                                 : MenuItemOptions::Mode::Disabled,
                             })
                        .button_fired &&
                    foldable_semitones != 0) {
                    auto const new_semitone = pitch.LinearValue() + foldable_semitones;
                    auto const new_cents_value = cents_value - (foldable_semitones * 100);
                    auto const new_cents_linear =
                        detune.info.LineariseValue(new_cents_value, false).ValueOr(detune.LinearValue());

                    BeginUndoableStep(g.engine, "Fold Detune into Pitch"_s);
                    DEFER { EndUndoableStep(g.engine); };
                    SetParameterValue(g.engine.processor, semitone_index, new_semitone, {});
                    SetParameterValue(g.engine.processor, param_index, new_cents_linear, {});
                }
            }
        }

        MenuDivider(g.builder, root);

        if (IsMidiCCLearnActive(g.engine.processor)) {
            if (MenuItem(g.builder,
                         root,
                         {
                             .text = "Cancel MIDI CC Learn",
                             .tooltip = "Cancel waiting for CC to learn"_s,
                         })
                    .button_fired) {
                CancelMidiCCLearn(g.engine.processor);
            }
        } else if (MenuItem(g.builder,
                            root,
                            {
                                .text = "MIDI CC Learn",
                                .tooltip = "Assign the next MIDI CC message received to this parameter"_s,
                            })
                       .button_fired) {
            LearnMidiCC(g.engine.processor, param_index);
        }

        auto const ccs_bitset = GetLearnedCCsBitsetForParam(g.engine.processor, param_index);
        bool const closes_popups = ccs_bitset.AnyValuesSet();
        for (auto const cc_num : Range(128uz)) {
            if (!ccs_bitset.Get(cc_num)) continue;

            g.imgui.PushId(cc_num);
            DEFER { g.imgui.PopId(); };

            if (MenuItem(g.builder,
                         root,
                         {
                             .text = Format(g.scratch_arena, "Remove MIDI CC {}", cc_num),
                             .tooltip = "Remove this MIDI CC mapping"_s,
                             .close_on_click = closes_popups,
                         })
                    .button_fired) {
                UnlearnMidiCC(g.engine.processor, param_index, (u7)cc_num);
            }
        }

        if (auto const macro_index = MacroIndexFromParamIndex(param_index)) {
            MenuDivider(g.builder, root);

            StateSnapshotSection const target_section {MacroSection {*macro_index}};

            if (MenuItem(g.builder,
                         root,
                         {
                             .text = "Copy Macro"_s,
                             .tooltip = "Copy this macro's value, name and destinations"_s,
                         })
                    .button_fired) {
                g.snapshot_clipboard = GuiState::CopiedSection {
                    .snapshot = CurrentStateSnapshot(g.engine),
                    .section = target_section,
                };
            }

            auto const can_paste = g.snapshot_clipboard.HasValue() &&
                                   g.snapshot_clipboard->section.tag == StateSnapshotSectionKind::Macro;

            if (MenuItem(
                    g.builder,
                    root,
                    {
                        .text = "Paste Macro"_s,
                        .tooltip = "Overwrite this macro with the previously copied macro"_s,
                        .mode = can_paste ? MenuItemOptions::Mode::Active : MenuItemOptions::Mode::Disabled,
                    })
                    .button_fired &&
                can_paste) {
                ApplySectionOfState(g.engine,
                                    g.snapshot_clipboard->snapshot,
                                    g.snapshot_clipboard->section,
                                    target_section);
            }

            auto const swap_with_macro = [&](u8 other) {
                BeginUndoableStep(g.engine, "Swap macros"_s);
                DEFER { EndUndoableStep(g.engine); };

                auto snapshot = CurrentStateSnapshot(g.engine);

                // A default name belongs to the position rather than the macro that's leaving it.
                auto const default_names = DefaultMacroNames();
                if (snapshot.macro_names[*macro_index] == default_names[*macro_index])
                    snapshot.macro_names[*macro_index] = default_names[other];
                if (snapshot.macro_names[other] == default_names[other])
                    snapshot.macro_names[other] = default_names[*macro_index];

                StateSnapshotSection const other_section {MacroSection {other}};
                ApplySectionOfState(g.engine, snapshot, target_section, other_section);
                ApplySectionOfState(g.engine, snapshot, other_section, target_section);
            };

            struct SwapItem {
                String text;
                String tooltip;
                Optional<u8> other;
            };
            auto const swap_items = ArrayT<SwapItem>({
                {
                    "Swap with Left"_s,
                    "Exchange this macro with the one to its left: its value, name and destinations move with it. MIDI CC and DAW automation stay with the position, not the macro."_s,
                    *macro_index > 0 ? Optional<u8> {(u8)(*macro_index - 1)} : Optional<u8> {},
                },
                {
                    "Swap with Right"_s,
                    "Exchange this macro with the one to its right: its value, name and destinations move with it. MIDI CC and DAW automation stay with the position, not the macro."_s,
                    *macro_index + 1 < k_num_macros ? Optional<u8> {(u8)(*macro_index + 1)} : Optional<u8> {},
                },
            });

            for (auto const [index, item] : Enumerate(swap_items)) {
                g.imgui.PushId(index);
                DEFER { g.imgui.PopId(); };

                if (MenuItem(g.builder,
                             root,
                             {
                                 .text = item.text,
                                 .tooltip = item.tooltip,
                                 .mode = item.other ? MenuItemOptions::Mode::Active
                                                    : MenuItemOptions::Mode::Disabled,
                             })
                        .button_fired &&
                    item.other) {
                    swap_with_macro(*item.other);
                }
            }

            DoResetSectionMenuItems(g, root, target_section, "Macro"_s, false);
        }

        if (param_indices.size != 1 && param_index != Last(param_indices)) MenuDivider(g.builder, root);
    }
}

void AddParamContextMenuBehaviour(GuiState& g,
                                  Rect window_r,
                                  imgui::Id id,
                                  Span<DescribedParamValue const> params) {
    if (AllOf(params, [](DescribedParamValue const& p) { return p.info.flags.not_automatable; })) return;

    auto const popup_id = (imgui::Id)(SourceLocationHash() ^ ({
                                          auto hash = HashInit();
                                          for (auto const& p : params)
                                              HashUpdate(hash, p.info.id);
                                          hash;
                                      }));

    // The Effects page's Filter Cutoff knob, with its menu open.
    auto const is_menu_screenshot = params.size == 1 && params[0].info.index == ParamIndex::FilterCutoff &&
                                    IsScreenshotRequest("knob-menu"_s);
    if (is_menu_screenshot && All(window_r.size > 0.0f) && !g.imgui.IsPopupMenuOpen(popup_id))
        g.imgui.OpenPopupMenu(popup_id, id);

    DoRightClickMenu(g,
                     {
                         .button_id = id,
                         .popup_id = popup_id,
                         .interaction_r = window_r,
                         .do_menu_items =
                             [&g, is_menu_screenshot, indices = ({
                                                          auto const indices =
                                                              g.scratch_arena.Alloc<ParamIndex>(params.size);
                                                          for (auto const i : Range(params.size))
                                                              indices[i] = params[i].info.index;
                                                          indices;
                                                      })](Box root) {
                                 // A named wrapper so the screenshot can find the menu.
                                 auto const menu =
                                     is_menu_screenshot
                                         ? DoBox(g.builder,
                                                 {
                                                     .parent = root,
                                                     .layout {
                                                         .size = layout::k_hug_contents,
                                                         .contents_direction = layout::Direction::Column,
                                                         .contents_align = layout::Alignment::Start,
                                                     },
                                                     .name = "knob-menu"_s,
                                                 })
                                         : root;
                                 DoParamContextMenu(g, menu, indices);
                             },
                     });
}

void AddParamContextMenuBehaviour(GuiState& g,
                                  Rect window_r,
                                  imgui::Id id,
                                  DescribedParamValue const& param) {
    AddParamContextMenuBehaviour(g, window_r, id, Array {param});
}

void AddParamContextMenuBehaviour(GuiState& g, Box const& box, DescribedParamValue const& param) {
    if (param.info.flags.not_automatable) return;

    if (auto const viewport_r = BoxRect(g.builder, box))
        AddParamContextMenuBehaviour(g, g.imgui.ViewportRectToWindowRect(*viewport_r), box.imgui_id, param);
}

String ParamTooltipText(DescribedParamValue const& param, ArenaAllocator& arena, bool greyed_out) {
    if (!greyed_out) return param.info.tooltip;
    return Format(arena, "Not active. {}", param.info.tooltip);
}

// Distortion's Type menu is grouped into the categories from k_distortion_type_categories, each rendered as a
// nested flyout submenu, with a divider before the Legacy category to set it apart. Every other Menu-type
// param keeps using the generic, flat DoParamMenuItems below.
static void DoDistortionTypeMenuItems(GuiState& g, ParamIndex param_index) {
    auto const menu_root = DoBox(g.builder,
                                 {
                                     .layout {
                                         .size = layout::k_hug_contents,
                                         .contents_direction = layout::Direction::Column,
                                         .contents_align = layout::Alignment::Start,
                                     },
                                 });
    auto const current = g.engine.processor.main_params.IntValue<int>(param_index);

    for (auto const category_index : Range(ArraySize(param_values::k_distortion_type_categories))) {
        auto const& category = param_values::k_distortion_type_categories[category_index];

        if (category.is_legacy) MenuDivider(g.builder, menu_root);

        g.builder.imgui.PushId(category_index);
        DEFER { g.builder.imgui.PopId(); };

        bool category_is_current = false;
        for (auto const member : category.members)
            if (ToInt(member) == current) category_is_current = true;

        MenuSubmenuItem(
            g.builder,
            menu_root,
            {
                .text = category.name,
                .is_selected = category_is_current,
                .do_submenu_items =
                    [&g, members = category.members, current, param_index](Box submenu_root) {
                        for (auto const member : members) {
                            g.builder.imgui.PushId((uintptr)ToInt(member));
                            DEFER { g.builder.imgui.PopId(); };
                            if (MenuItem(g.builder,
                                         submenu_root,
                                         {
                                             .text = param_values::k_distortion_type_strings[ToInt(member)],
                                             .is_selected = (ToInt(member) == current),
                                         })
                                    .button_fired) {
                                SetParameterValue(g.engine.processor, param_index, (f32)ToInt(member), {});
                            }
                        }
                    },
            });
    }
}

static void AppendMacroAdjustedValueLine(GuiState const& g,
                                         AllocatingWriter& buf,
                                         DescribedParamValue const& param,
                                         bool show_cutoff_in_semitones) {
    auto const& macro_destinations = g.engine.processor.main_macro_destinations;
    BoundedArray<usize, k_num_macros> macro_numbers {};
    for (auto const [macro_index, dests] : Enumerate(macro_destinations)) {
        for (auto const& dest : dests.items) {
            if (dest.param_index != param.info.index) continue;
            Append(macro_numbers, macro_index + 1);
            break;
        }
    }
    if (!macro_numbers.size) return;

    auto const adjusted = AdjustedLinearValue(g.engine.processor.main_params.values,
                                              macro_destinations,
                                              param.LinearValue(),
                                              param.info.index);
    ParamValueToStringOptions const to_string_options {.show_cutoff_in_semitones = show_cutoff_in_semitones};
    Array<char, k_max_param_value_string_size> adjusted_buffer;
    Array<char, k_max_param_value_string_size> unadjusted_buffer;
    auto const adjusted_string = param.info.LinearValueToString(adjusted_buffer, adjusted, to_string_options);
    if (adjusted_string ==
        param.info.LinearValueToString(unadjusted_buffer, param.LinearValue(), to_string_options))
        return;
    FormatAppend(buf, "\nMacro-adjusted to {} (M", adjusted_string);
    for (auto const [index, number] : Enumerate(macro_numbers)) {
        if (index) buf.Append(", "_s);
        FormatAppend(buf, "{}", number);
    }
    buf.AppendChar(')');
}

String
ParamValuePopupText(GuiState const& g, Span<DescribedParamValue const*> params, ArenaAllocator& arena) {
    auto const show_cutoff_in_semitones = ShowCutoffInSemitones(g.prefs);
    AllocatingWriter buf {arena};
    for (auto param : params) {
        Array<char, k_max_param_value_string_size> value_buffer;
        auto const value_string =
            param->info.LinearValueToString(value_buffer,
                                            param->LinearValue(),
                                            {.show_cutoff_in_semitones = show_cutoff_in_semitones});
        if (params.size == 1) {
            buf.Append(value_string);
        } else {
            if (MacroIndexFromParamIndex(param->info.index)) buf.Append("Macro "_s);
            FormatAppend(buf, "{}: {}", param->info.gui_label, value_string);
        }
        AppendMacroAdjustedValueLine(g, buf, *param, show_cutoff_in_semitones);
        if (param != Last(params)) buf.AppendChar('\n');
    }
    return buf.ToOwnedString();
}

String ParamValuePopupText(GuiState const& g, DescribedParamValue const& param, ArenaAllocator& arena) {
    auto param_ptr = &param;
    return ParamValuePopupText(g, {&param_ptr, 1}, arena);
}

static void DoParamMenuItems(GuiState& g, ParamIndex param_index) {
    auto const menu_root = DoBox(g.builder,
                                 {
                                     .layout {
                                         .size = layout::k_hug_contents,
                                         .contents_direction = layout::Direction::Column,
                                         .contents_align = layout::Alignment::Start,
                                     },
                                 });
    auto const current = g.engine.processor.main_params.IntValue<int>(param_index);

    for (auto const [index, item] : Enumerate(ParameterMenuItems(param_index))) {
        g.builder.imgui.PushId(index);
        DEFER { g.builder.imgui.PopId(); };
        auto const description = ParameterMenuItemDescription(param_index, (u32)index);
        if (MenuItem(g.builder,
                     menu_root,
                     {
                         .text = item,
                         .tooltip = description ? TooltipString {*description} : TooltipString {k_nullopt},
                         .is_selected = (int)index == current,
                     })
                .button_fired) {
            SetParameterValue(g.engine.processor, param_index, (f32)index, {});
        }
    }
}

// Draws a clickable warning badge in the top-right corner of the control's rect when a legacy
// parameter is currently overriding `modern_param_index`. Clicking opens a confirmation dialog
// that lets the user clear the override.
static void DoLegacyOverrideOverlay(GuiState& g, Rect window_r, ParamIndex modern_param_index) {
    if (!IsAnyLegacyOverriding(modern_param_index, g.engine.processor.main_params.values)) return;

    auto const badge_size = k_font_icons_size;
    Rect const badge_r {
        .x = window_r.Right() - badge_size,
        .y = window_r.y,
        .w = badge_size,
        .h = badge_size,
    };

    auto const imgui_id =
        (imgui::Id)(SourceLocationHash() ^ g.imgui.MakeId((u64)ToInt(modern_param_index) | 0x10000ull));

    if (g.imgui.ButtonBehaviour(badge_r,
                                imgui_id,
                                {
                                    .mouse_button = MouseButton::Left,
                                    .event = MouseButtonEvent::Up,
                                })) {
        g.imgui.OpenModalViewport(k_legacy_params_panel_id);
    }

    Tooltip(g,
            imgui_id,
            badge_r,
            {.tooltip = "Overridden by a legacy parameter — click to open the Legacy Parameters panel"_s});

    g.fonts.Push(ToInt(FontType::Icons));
    DEFER { g.fonts.Pop(); };

    auto const icon_col =
        g.imgui.IsHotOrActive(imgui_id, MouseButton::Left)
            ? ChangeBrightness(ToU32({.c = g.imgui.IsHot(imgui_id) ? Col::White : Col::Yellow}), 1.3f)
            : ToU32({.c = Col::Yellow});
    g.imgui.draw_list->AddTextInRect(badge_r,
                                     icon_col,
                                     ICON_FA_TRIANGLE_EXCLAMATION,
                                     {
                                         .justification = TextJustification::Centred,
                                         .overflow_type = TextOverflowType::AllowOverflow,
                                         .font_scaling = 0.85f,
                                     });
}

Box DoMenuParameter(GuiState& g,
                    Box parent,
                    DescribedParamValue const& param,
                    MenuParameterComponentOptions options) {
    ASSERT(param.info.value_type == ParamValueType::Menu);

    bool const legacy_override =
        IsAnyLegacyOverriding(param.info.index, g.engine.processor.main_params.values);
    if (legacy_override) options.greyed_out = true;

    auto const container = DoBox(g.builder,
                                 {
                                     .parent = parent,
                                     .id_extra = (u64)param.info.id,
                                     .layout {
                                         .size = {options.width, layout::k_hug_contents},
                                         .contents_gap = k_row_button_label_gap_y,
                                         .contents_direction = layout::Direction::Column,
                                         .contents_align = layout::Alignment::Start,
                                     },
                                 });

    auto const row = DoMidPanelPrevNextRow(g.builder, container, options.width);

    Optional<f32> new_val {};

    // We want a special behaviour when doing hug-contents.
    auto const menu_btn_width = options.width == layout::k_hug_contents
                                    ? (PixelsToWw(g.imgui.draw_list->fonts.Current()->LargestStringWidth(
                                           0,
                                           ParameterMenuItems(param.info.index))) +
                                       2)
                                    : layout::k_fill_parent;

    // Menu text button that opens a popup.
    auto const menu_btn = DoBox(
        g.builder,
        {
            .parent = row,
            .text = options.override_button_text.size ? options.override_button_text
                                                      : ParamMenuText(param.info.index, param.LinearValue()),
            .text_colours = options.greyed_out ? Colours {k_mid_text_dimmed_col}
                                               : Colours {ColSet {
                                                     .base = k_mid_text_col,
                                                     .hot = k_mid_text_hot_col,
                                                     .active = k_mid_text_hot_col,
                                                 }},
            .text_justification = TextJustification::CentredLeft,
            .text_overflow = options.allow_text_overflow ? TextOverflowType::AllowOverflow
                                                         : TextOverflowType::ShowDotsOnRight,
            .layout {
                .size = {menu_btn_width, k_mid_button_height},
            },
            .tooltip = FunctionRef<String()> {[&]() -> String {
                if (options.override_tooltip.size) return options.override_tooltip;
                return ParamTooltipText(param, g.builder.arena);
            }},
            .tooltip_footer = ParamMenuTooltipFooter(param),
            .tooltip_avoid_box = options.tooltip_avoid_box ? options.tooltip_avoid_box : &container,
            .button_behaviour = imgui::ButtonConfig {},
        });

    auto const popup_id = (imgui::Id)(SourceLocationHash() ^ param.info.id);

    // Popup menu with items.
    if (g.builder.imgui.IsPopupMenuOpen(popup_id))
        DoBoxViewport(g.builder,
                      {
                          .run =
                              [param_index = param.info.index, &g](GuiBuilder&) {
                                  if (param_index == ParamIndex::DistortionType)
                                      DoDistortionTypeMenuItems(g, param_index);
                                  else
                                      DoParamMenuItems(g, param_index);
                              },
                          .bounds = menu_btn,
                          .imgui_id = popup_id,
                          .viewport_config = k_default_popup_menu_viewport,
                      });

    if (options.do_extra_row_buttons) options.do_extra_row_buttons(row);

    auto const arrows = ({
        auto const min_val = (int)param.info.linear_range.min;
        auto const max_val = (int)param.info.linear_range.max;
        auto const current = param.IntValue<int>();
        auto const prev_val = current == min_val ? max_val : current - 1;
        auto const next_val = current == max_val ? min_val : current + 1;
        DoMidPanelPrevNextButtons(g.builder,
                                  row,
                                  {
                                      .greyed_out = options.greyed_out,
                                      .prev_tooltip = Format(g.builder.arena,
                                                             "Switch to the previous option: {}",
                                                             ParamMenuText(param.info.index, (f32)prev_val)),
                                      .next_tooltip = Format(g.builder.arena,
                                                             "Switch to the next option: {}",
                                                             ParamMenuText(param.info.index, (f32)next_val)),
                                  });
    });
    if (!legacy_override && (arrows.prev_fired || arrows.next_fired)) {
        auto val = (f32)(param.IntValue<int>() + (arrows.prev_fired ? -1 : 1));
        if (val < param.info.linear_range.min) val = param.info.linear_range.max;
        if (val > param.info.linear_range.max) val = param.info.linear_range.min;
        new_val = val;
    }

    // Menus whose options are a scale rather than a set of modes can also be dragged like a slider.
    auto const draggable = MenuIsOrderedScale(param.info.menu_type);

    static bool slider_value_changed_during_interaction = false;
    if (auto const viewport_r = BoxRect(g.builder, menu_btn)) {
        auto const window_r = g.builder.imgui.RegisterAndConvertRect(*viewport_r);

        if (!legacy_override) {
            if (draggable) {
                if (g.imgui.WasJustActivated(menu_btn.imgui_id, MouseButton::Left)) {
                    slider_value_changed_during_interaction = false;
                    ParameterJustStartedMoving(g.engine.processor, param.info.index);
                }

                auto current = param.LinearValue();
                if (g.builder.imgui.SliderBehaviourRange({
                        .rect_in_window_coords = window_r,
                        .id = menu_btn.imgui_id,
                        .min = param.info.linear_range.min,
                        .max = param.info.linear_range.max,
                        .value = current,
                        .default_value = param.info.default_linear_value,
                        .cfg = {.sensitivity = WwToPixels(20.0f)},
                    })) {
                    // Commit the nearest option rather than the drag position, so that every option takes
                    // the same amount of travel and the parameter never sits between two options.
                    auto const stepped = Round(current);
                    if (stepped != param.LinearValue()) {
                        new_val = stepped;
                        slider_value_changed_during_interaction = true;
                    }
                }
            }

            if (menu_btn.button_fired && !(draggable && slider_value_changed_during_interaction)) {
                if (GuiIo().in.modifiers.Get(ModifierKey::Modifier))
                    new_val = param.DefaultLinearValue();
                else
                    g.builder.imgui.OpenPopupMenu(popup_id, menu_btn.imgui_id);
            }

            if (new_val) SetParameterValue(g.engine.processor, param.info.index, *new_val, {});

            if (draggable && g.imgui.WasJustDeactivated(menu_btn.imgui_id, MouseButton::Left))
                ParameterJustStoppedMoving(g.engine.processor, param.info.index);

            AddParamContextMenuBehaviour(g, window_r, menu_btn.imgui_id, param);
        }

        DoLegacyOverrideOverlay(g, window_r, param.info.index);
    }

    // Label.
    if (options.label)
        DoBox(g.builder,
              {
                  .parent = container,
                  .text = options.override_label.size ? options.override_label : param.info.gui_label,
                  .text_colours =
                      options.greyed_out ? Colours {k_mid_text_dimmed_col} : Colours {k_mid_text_col},
                  .text_justification = TextJustification::Centred,
                  .text_overflow = TextOverflowType::ShowDotsOnRight,
                  .layout {
                      .size = {layout::k_fill_parent, k_font_body_size},
                  },
              });

    return container;
}

Span<f32 const> VoiceBlips01(GuiState& g,
                             Optional<u8> layer_index,
                             param_values::MpeDestination destination,
                             DescribedParamValue const& dest_knob_param) {
    auto& params = g.engine.processor.main_params;
    auto const& markers = g.voice_blip_markers;

    auto const blips = g.builder.arena.Alloc<f32>(markers.size);
    usize num_blips = 0;
    for (auto const& marker : markers) {
        if (!marker.on) continue;
        if (layer_index && marker.layer_index != *layer_index) continue;

        auto const knob_linear = ({
            Optional<f32> linear {};
            switch (destination) {
                case param_values::MpeDestination::Volume: {
                    // volume_gain already includes any MPE volume expression, so every sounding voice
                    // gets exactly one blip.
                    auto const gain = (f32)marker.volume_gain / 255.0f;
                    auto const macro_adjusted_projected = dest_knob_param.info.ProjectValue(
                        AdjustedLinearValue(params.values,
                                            g.engine.processor.main_macro_destinations,
                                            dest_knob_param.LinearValue(),
                                            dest_knob_param.info.index));
                    linear =
                        dest_knob_param.info.LineariseValue(macro_adjusted_projected * gain, true).ValueOr(0);
                    break;
                }
                case param_values::MpeDestination::Filter:
                case param_values::MpeDestination::Timbre:
                case param_values::MpeDestination::LfoAmount: {
                    if (!marker.expression_active) break;
                    auto const press_dest =
                        params.DescribedValue(marker.layer_index, LayerParamIndex::MpePressDestination)
                            .IntValue<param_values::MpeDestination>();
                    auto const slide_dest =
                        params.DescribedValue(marker.layer_index, LayerParamIndex::MpeSlideDestination)
                            .IntValue<param_values::MpeDestination>();

                    // If both press and slide route to the same destination the marker values are identical
                    // (they each contain the combined result), so one blip per voice is enough.
                    Optional<f32> value_01 {};
                    if (press_dest == destination)
                        value_01 = (f32)marker.press_dest_value / 255.0f;
                    else if (slide_dest == destination)
                        value_01 = (f32)marker.slide_dest_value / 255.0f;

                    if (value_01) {
                        switch (destination) {
                            case param_values::MpeDestination::Filter:
                                linear = dest_knob_param.info
                                             .LineariseValue(sv_filter::LinearToHz(*value_01), true)
                                             .ValueOr(0);
                                break;
                            case param_values::MpeDestination::LfoAmount:
                                linear = MapFrom01(*value_01, -1, 1);
                                break;
                            case param_values::MpeDestination::Timbre: linear = *value_01; break;
                            case param_values::MpeDestination::Off:
                            case param_values::MpeDestination::Volume:
                            case param_values::MpeDestination::Count: break;
                        }
                    }
                    break;
                }
                case param_values::MpeDestination::Off:
                case param_values::MpeDestination::Count: break;
            }
            linear;
        });
        if (!knob_linear) continue;

        blips[num_blips++] = Clamp01(MapTo01(*knob_linear,
                                             dest_knob_param.info.linear_range.min,
                                             dest_knob_param.info.linear_range.max));
    }

    if (num_blips) GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::Animate);
    return blips.SubSpan(0, num_blips);
}

Box DoKnobParameter(GuiState& g,
                    Box parent,
                    DescribedParamValue const& param,
                    ParameterComponentOptions options) {
    ASSERT(param.info.value_type == ParamValueType::Float);

    bool const legacy_override =
        IsAnyLegacyOverriding(param.info.index, g.engine.processor.main_params.values);
    if (legacy_override) options.greyed_out = true;

    bool const inactive_reason_in_popup =
        options.greyed_out && !legacy_override && options.inactive_reason.size;

    auto container =
        DoBox(g.builder,
              {
                  .parent = parent,
                  .id_extra = param.info.id,
                  .layout {
                      .size = layout::k_hug_contents,
                      .contents_gap = 2,
                      .contents_direction = layout::Direction::Column,
                      .contents_align = layout::Alignment::Start,
                  },
                  .value_popup = FunctionRef<String()> {[&]() -> String {
                      if (options.override_value_popup.size) return options.override_value_popup;
                      if (options.is_fake) return {};
                      auto const text = ParamValuePopupText(g, param, g.builder.arena);
                      if (inactive_reason_in_popup)
                          return Format(g.builder.arena, "{} (inactive: {})", text, options.inactive_reason);
                      return text;
                  }},
                  .tooltip = FunctionRef<String()> {[&]() -> String {
                      if (options.override_tooltip.size) return options.override_tooltip;
                      return ParamTooltipText(param,
                                              g.builder.arena,
                                              options.greyed_out && !inactive_reason_in_popup);
                  }},
                  .tooltip_footer = k_dragger_tooltip_footer,
              });

    auto val = param.LinearValue();
    Array<char, k_max_param_value_string_size> display_string_buffer;
    auto const display_string =
        param.info.LinearValueToString(display_string_buffer,
                                       val,
                                       {.show_cutoff_in_semitones = ShowCutoffInSemitones(g.prefs)});
    Optional<f32> new_val {};
    Optional<imgui::TextInputResult> param_text_input_result {};

    // Dragger behaviour.
    if (auto const viewport_r = BoxRect(g.builder, container)) {
        auto const window_r = g.builder.imgui.RegisterAndConvertRect(*viewport_r);

        if (!legacy_override && !options.is_fake) {
            auto const dragger_result = g.builder.imgui.DraggerBehaviour({
                .rect_in_window_coords = window_r,
                .id = container.imgui_id,
                .text = options.is_fake ? ""_s : (String)display_string,
                .min = param.info.linear_range.min,
                .max = param.info.linear_range.max,
                .value = val,
                .default_value = param.info.default_linear_value,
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
                    .sensitivity = 256 / param.info.linear_range.Delta(),
                    .slower_with_shift = true,
                    .default_on_modifer = true,
                },
            });

            container.is_active = g.imgui.IsActive(container.imgui_id, MouseButton::Left);
            container.is_hot = g.imgui.IsHot(container.imgui_id);

            if (dragger_result.new_string_value) {
                if (auto v = param.info.StringToLinearValue(*dragger_result.new_string_value,
                                                            ShowCutoffInSemitones(g.prefs))) {
                    new_val = v;
                    GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
                }
            }
            if (dragger_result.value_changed) new_val = val;
            param_text_input_result = dragger_result.text_input_result;

            if (g.imgui.WasJustActivated(container.imgui_id, MouseButton::Left))
                ParameterJustStartedMoving(g.engine.processor, param.info.index);

            if (new_val) SetParameterValue(g.engine.processor, param.info.index, *new_val, {});

            if (g.imgui.WasJustDeactivated(container.imgui_id, MouseButton::Left))
                ParameterJustStoppedMoving(g.engine.processor, param.info.index);

            AddParamContextMenuBehaviour(g, window_r, container.imgui_id, param);
            OverlayMacroDestinationRegion(g, window_r, param.info.index);
        }

        DoLegacyOverrideOverlay(g, window_r, param.info.index);
    }

    // Focus the text input if requested.
    if (g.builder.IsInputAndRenderPass()) {
        if (ConsumeParamTextEditorRequest(g, param.info.index, container.imgui_id)) {
            g.imgui.SetTextInputFocus(container.imgui_id, display_string, false);
            g.imgui.TextInputSelectAll();
        }
    }

    auto const knob_width = options.width;
    auto const knob_height = knob_width * options.knob_height_fraction;

    if (auto const r = BoxRect(g.builder,
                               DoBox(g.builder,
                                     {
                                         .parent = container,
                                         .layout {
                                             .size = {knob_width, knob_height},
                                         },
                                     }))) {
        auto const current_percent =
            MapTo01(new_val ? *new_val : val, param.info.linear_range.min, param.info.linear_range.max);
        auto const modulated_percent = MapTo01(AdjustedLinearValue(g.engine.processor.main_params.values,
                                                                   g.engine.processor.main_macro_destinations,
                                                                   val,
                                                                   param.info.index),
                                               param.info.linear_range.min,
                                               param.info.linear_range.max);

        if (options.peak_meter) {
            auto const window_r = g.imgui.ViewportRectToWindowRect(*r);
            auto const knob_width_px = window_r.w;
            auto const peak_meter_width_px = WwToPixels(21.0f);
            auto const peak_meter_height_px = knob_width_px * 0.52f;
            auto const peak_meter_y_offs = knob_width_px * 0.26f;

            Rect const peak_meter_r {
                .x = window_r.Centre().x - (peak_meter_width_px / 2),
                .y = window_r.y + peak_meter_y_offs,
                .w = peak_meter_width_px,
                .h = peak_meter_height_px,
            };
            DrawPeakMeter(g.imgui, peak_meter_r, options.peak_meter, {.flash_when_clipping = false});
        }

        DrawKnob(g.builder.imgui,
                 container.imgui_id,
                 g.builder.imgui.ViewportRectToWindowRect(*r),
                 current_percent,
                 {
                     .highlight_col = ToU32(options.knob_highlight_col),
                     .line_col = ToU32(options.knob_line_col),
                     .overload_position = param.info.display_format == ParamDisplayFormat::VolumeAmp
                                              ? param.info.LineariseValue(1, true)
                                              : k_nullopt,
                     .outer_arc_percent = modulated_percent,
                     .voice_blips_01 = options.voice_blips_01,
                     .style_system = options.style_system,
                     .greyed_out = options.greyed_out,
                     .is_fake = options.is_fake,
                     .bidirectional = options.bidirectional,
                 });
    }

    // Draw text input after the knob so its on top.
    if (param_text_input_result) {
        if (auto const rel_r = BoxRect(g.builder, container)) {
            auto const r = g.builder.imgui.ViewportRectToWindowRect(*rel_r);

            DrawParameterTextInput(g.builder.imgui, r, *param_text_input_result);
        }
    }

    if (options.label) {
        auto const label_colours = [&]() -> Colours {
            switch (options.style_system) {
                case GuiStyleSystem::MidPanel: {
                    return options.greyed_out ? Colours {k_mid_text_dimmed_col} : Colours {k_mid_text_col};
                }
                case GuiStyleSystem::TopBottomPanels:
                case GuiStyleSystem::Overlay: {
                    return Col {.c = options.greyed_out ? Col::Overlay0 : Col::Text, .dark_mode = true};
                }
            }
            Panic("Invalid style system");
        }();

        DoBox(g.builder,
              {
                  .parent = container,
                  .text = options.override_label.size ? options.override_label : param.info.gui_label,
                  .text_colours = label_colours,
                  .text_justification = TextJustification::Centred,
                  .layout {
                      .size = {knob_width, k_font_body_size},
                  },
              });
    }

    return container;
}

Box DoVerticalSliderParameter(GuiState& g,
                              Box parent,
                              DescribedParamValue const& param,
                              VerticalSliderParameterOptions options) {
    ASSERT(param.info.value_type == ParamValueType::Float);

    bool const legacy_override =
        IsAnyLegacyOverriding(param.info.index, g.engine.processor.main_params.values);
    if (legacy_override) options.greyed_out = true;

    auto container =
        DoBox(g.builder,
              {
                  .parent = parent,
                  .id_extra = param.info.id,
                  .layout {
                      .size = {options.width, options.height},
                  },
                  .value_popup = options.is_fake ? TooltipString {k_nullopt}
                                                 : TooltipString {FunctionRef<String()> {[&]() -> String {
                                                       return ParamValuePopupText(g, param, g.builder.arena);
                                                   }}},
                  .tooltip = FunctionRef<String()> {[&]() -> String {
                      if (options.override_tooltip.size) return options.override_tooltip;
                      return ParamTooltipText(param, g.builder.arena);
                  }},
                  .tooltip_footer = k_dragger_tooltip_footer,
              });

    auto val = param.LinearValue();
    Array<char, k_max_param_value_string_size> display_string_buffer;
    auto const display_string =
        param.info.LinearValueToString(display_string_buffer,
                                       val,
                                       {.show_cutoff_in_semitones = ShowCutoffInSemitones(g.prefs)});
    Optional<f32> new_val {};
    Optional<imgui::TextInputResult> param_text_input_result {};

    // Dragger behaviour.
    if (auto const viewport_r = BoxRect(g.builder, container)) {
        auto const window_r = g.builder.imgui.RegisterAndConvertRect(*viewport_r);

        if (!legacy_override && !options.is_fake) {
            auto const dragger_result = g.builder.imgui.DraggerBehaviour({
                .rect_in_window_coords = window_r,
                .id = container.imgui_id,
                .text = (String)display_string,
                .min = param.info.linear_range.min,
                .max = param.info.linear_range.max,
                .value = val,
                .default_value = param.info.default_linear_value,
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
                    .sensitivity = 256 / param.info.linear_range.Delta(),
                    .slower_with_shift = true,
                    .default_on_modifer = true,
                },
            });

            container.is_active = g.imgui.IsActive(container.imgui_id, MouseButton::Left);
            container.is_hot = g.imgui.IsHot(container.imgui_id);

            if (dragger_result.new_string_value) {
                if (auto v = param.info.StringToLinearValue(*dragger_result.new_string_value,
                                                            ShowCutoffInSemitones(g.prefs))) {
                    new_val = v;
                    GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
                }
            }
            if (dragger_result.value_changed) new_val = val;
            param_text_input_result = dragger_result.text_input_result;

            if (g.imgui.WasJustActivated(container.imgui_id, MouseButton::Left))
                ParameterJustStartedMoving(g.engine.processor, param.info.index);

            if (new_val) SetParameterValue(g.engine.processor, param.info.index, *new_val, {});

            if (g.imgui.WasJustDeactivated(container.imgui_id, MouseButton::Left))
                ParameterJustStoppedMoving(g.engine.processor, param.info.index);

            AddParamContextMenuBehaviour(g, window_r, container.imgui_id, param);
            OverlayMacroDestinationRegion(g, window_r, param.info.index);
        }

        DoLegacyOverrideOverlay(g, window_r, param.info.index);
    }

    // Focus the text input if requested.
    if (g.builder.IsInputAndRenderPass()) {
        if (ConsumeParamTextEditorRequest(g, param.info.index, container.imgui_id)) {
            g.imgui.SetTextInputFocus(container.imgui_id, display_string, false);
            g.imgui.TextInputSelectAll();
        }
    }

    // Drawing.
    if (auto const r = BoxRect(g.builder, container)) {
        auto const current_percent =
            MapTo01(new_val ? *new_val : val, param.info.linear_range.min, param.info.linear_range.max);
        auto const modulated_percent = MapTo01(AdjustedLinearValue(g.engine.processor.main_params.values,
                                                                   g.engine.processor.main_macro_destinations,
                                                                   val,
                                                                   param.info.index),
                                               param.info.linear_range.min,
                                               param.info.linear_range.max);

        DrawVerticalSlider(g.builder.imgui,
                           container.imgui_id,
                           g.builder.imgui.ViewportRectToWindowRect(*r),
                           current_percent,
                           {
                               .highlight_col = ToU32(options.highlight_col),
                               .line_col = ToU32(options.line_col),
                               .modulation_percent = modulated_percent,
                               .voice_blips_01 = options.voice_blips_01,
                               .style_system = options.style_system,
                               .greyed_out = options.greyed_out,
                               .is_fake = options.is_fake,
                           });
    }

    // Draw text input after the slider so its on top.
    if (param_text_input_result) {
        if (auto const rel_r = BoxRect(g.builder, container)) {
            auto const r = g.builder.imgui.ViewportRectToWindowRect(*rel_r);

            DrawParameterTextInput(g.builder.imgui, r, *param_text_input_result);
        }
    }

    return container;
}

Box DoButtonParameter(GuiState& g,
                      Box parent,
                      DescribedParamValue const& param,
                      ButtonParameterComponentOptions options) {
    bool const state = options.locked_state ? *options.locked_state : param.BoolValue();

    bool const legacy_override =
        IsAnyLegacyOverriding(param.info.index, g.engine.processor.main_params.values);
    bool const interactive = !legacy_override && !options.locked_state;
    if (!interactive) options.greyed_out = true;

    auto const label_text = options.override_label.size ? options.override_label : param.info.gui_label;

    auto const container =
        DoBox(g.builder,
              {
                  .parent = parent,
                  .id_extra = (u64)param.info.id,
                  .layout {
                      .size = {options.width, options.height},
                      .margins = options.margins,
                      .contents_padding = {.r = options.extra_clickable_width},
                      .contents_direction = layout::Direction::Row,
                      .contents_align = layout::Alignment::Start,
                      .contents_cross_axis_align = layout::CrossAxisAlign::Middle,
                  },
                  .tooltip = FunctionRef<String()> {[&]() -> String {
                      if (options.override_tooltip.size) return options.override_tooltip;
                      return ParamTooltipText(param, g.builder.arena);
                  }},
                  .tooltip_footer = interactive ? ParamClickableTooltipFooter(param) : String {},
                  .button_behaviour =
                      imgui::ButtonConfig {
                          .cursor_type = interactive ? CursorType::Hand : CursorType::Default,
                      },
              });

    // Toggle icon.
    DoToggleIcon(g.builder,
                 container,
                 {
                     .state = state,
                     .greyed_out = options.greyed_out,
                     .parent_dictates_hot_and_active = interactive,
                     .on_colour = options.on_colour,
                 });

    // Text label.
    auto const label_colours = ({
        auto const base = options.greyed_out ? k_mid_text_dimmed_col : k_mid_text_col;
        auto const hot = interactive ? k_mid_text_hot_col : base;
        Colours {ColSet {.base = base, .hot = hot, .active = hot}};
    });
    DoBox(g.builder,
          {
              .parent = container,
              .text = label_text,
              .size_from_text = options.width == layout::k_hug_contents,
              .size_from_text_preserve_height = true,
              .text_colours = label_colours,
              .text_justification = TextJustification::CentredLeft,
              .parent_dictates_hot_and_active = interactive,
              .layout {
                  .size = {layout::k_fill_parent, options.height},
              },
          });

    // Toggle behaviour.
    if (interactive && container.button_fired)
        SetParameterValue(g.engine.processor, param.info.index, state ? 0.0f : 1.0f, {});

    if (interactive) AddParamContextMenuBehaviour(g, container, param);

    if (auto const viewport_r = BoxRect(g.builder, container)) {
        auto const window_r = g.builder.imgui.RegisterAndConvertRect(*viewport_r);
        DoLegacyOverrideOverlay(g, window_r, param.info.index);
    }

    return container;
}

static constexpr Col k_mute_button_on_col {.c = Col::Cyan, .alpha = 179};
static constexpr Col k_solo_button_on_col {.c = Col::Amber, .alpha = 223};
static constexpr Col k_mute_solo_text_on_col {.c = Col::Black};
static constexpr Col k_mute_solo_text_on_hot_col {.c = Col::Black, .alpha = 127};
static constexpr Col k_mute_solo_divider_col {.c = Col::White, .alpha = 25};

static void
DoMuteSoloButton(GuiState& g, Box parent, DescribedParamValue const& param, bool is_solo, bool vertical) {
    auto const state = param.BoolValue();
    auto const on_back_col = is_solo ? k_solo_button_on_col : k_mute_button_on_col;

    Corners const corners = vertical ? (is_solo ? (Corners)0b0011 : (Corners)0b1100)
                                     : (is_solo ? (Corners)0b0110 : (Corners)0b1001);

    auto const btn = DoBox(
        g.builder,
        {
            .parent = parent,
            .id_extra = is_solo,
            .text = is_solo ? ICON_FA_S : ICON_FA_M,
            .font = FontType::Icons,
            .font_size = 10,
            .text_colours = state ? Colours {ColSet {
                                        .base = k_mute_solo_text_on_col,
                                        .hot = k_mute_solo_text_on_hot_col,
                                        .active = k_mute_solo_text_on_hot_col,
                                    }}
                                  : Colours {ColSet {
                                        .base = Col {.c = Col::White, .dark_mode = true, .alpha = 170},
                                        .hot = k_mid_text_hot_col,
                                        .active = k_mid_text_hot_col,
                                    }},
            .text_justification = TextJustification::Centred,
            .background_fill_colours = state ? Colours {on_back_col} : Colours {Col {.c = Col::None}},
            .round_background_corners = corners,
            .corner_rounding = k_corner_rounding,
            .layout {
                .size = layout::k_fill_parent,
            },
            .tooltip =
                FunctionRef<String()> {[&]() -> String { return ParamTooltipText(param, g.builder.arena); }},
            .tooltip_footer = ParamClickableTooltipFooter(param),
            .button_behaviour = imgui::ButtonConfig {},
        });

    if (btn.button_fired) SetParameterValue(g.engine.processor, param.info.index, state ? 0.0f : 1.0f, {});

    AddParamContextMenuBehaviour(g, btn, param);
}

void DoMuteSoloButtons(GuiState& g,
                       Box parent,
                       DescribedParamValue const& mute_param,
                       DescribedParamValue const& solo_param,
                       MuteSoloButtonsOptions const& options) {
    auto const vertical = options.vertical;
    auto const extent = options.button_extent.ValueOr(k_mid_button_height);

    f32 const w = vertical ? extent : extent * 2;
    f32 const h = vertical ? extent * 2 : extent;
    auto const direction = vertical ? layout::Direction::Column : layout::Direction::Row;

    auto const container = DoBox(g.builder,
                                 {
                                     .parent = parent,
                                     .layout {
                                         .size = {w, h},
                                         .contents_direction = direction,
                                         .contents_align = layout::Alignment::Start,
                                     },
                                     .name = options.name,
                                 });

    if (auto const r = BoxRect(g.builder, container)) {
        auto const window_r = g.imgui.ViewportRectToWindowRect(*r);
        auto const rounding = WwToPixels(k_corner_rounding);
        g.imgui.draw_list->AddRectFilled(window_r, ToU32(k_mid_dark_surface_col), rounding);

        // Divider line between the two buttons
        if (vertical)
            g.imgui.draw_list->AddLine({window_r.x, window_r.Centre().y},
                                       {window_r.Right(), window_r.Centre().y},
                                       ToU32(k_mute_solo_divider_col),
                                       HairlineThickness());
        else
            g.imgui.draw_list->AddLine({window_r.Centre().x, window_r.y},
                                       {window_r.Centre().x, window_r.Bottom()},
                                       ToU32(k_mute_solo_divider_col),
                                       HairlineThickness());
    }

    DoMuteSoloButton(g, container, mute_param, false, vertical);
    DoMuteSoloButton(g, container, solo_param, true, vertical);
}

Box DoIntParameter(GuiState& g,
                   Box parent,
                   DescribedParamValue const& param,
                   IntParameterComponentOptions options) {
    ASSERT(param.info.value_type == ParamValueType::Int);

    bool const legacy_override =
        IsAnyLegacyOverriding(param.info.index, g.engine.processor.main_params.values);
    if (legacy_override) options.greyed_out = true;

    auto const container = DoBox(g.builder,
                                 {
                                     .parent = parent,
                                     .id_extra = (u64)param.info.id,
                                     .layout {
                                         .size = layout::k_hug_contents,
                                         .contents_gap = k_row_button_label_gap_y,
                                         .contents_direction = layout::Direction::Column,
                                         .contents_align = layout::Alignment::Start,
                                     },
                                 });

    auto const row = DoMidPanelPrevNextRow(g.builder, container, options.width);

    auto const format_value = [&]() -> String {
        if (options.midi_note_names) return NoteName(CheckedCast<u7>(param.IntValue<int>()));
        auto const format_str = options.always_show_plus ? "{+}"_s : "{}"_s;
        return Format(g.scratch_arena, format_str, param.IntValue<int>());
    };

    auto const display_string = format_value();
    Optional<f32> new_val {};
    Optional<imgui::TextInputResult> param_text_input_result {};

    // Dragger text area.
    auto const dragger_box =
        DoBox(g.builder,
              {
                  .parent = row,
                  .text = display_string,
                  .text_colours = Colours {options.greyed_out ? k_mid_text_dimmed_col : k_mid_text_col},
                  .text_justification = TextJustification::CentredLeft,
                  .text_overflow = TextOverflowType::AllowOverflow,
                  .layout {
                      .size = {layout::k_fill_parent, k_mid_button_height},
                  },
                  .tooltip = FunctionRef<String()> {[&]() -> String {
                      if (options.override_tooltip.size) return options.override_tooltip;
                      return ParamTooltipText(param, g.builder.arena, options.greyed_out);
                  }},
                  .tooltip_footer = k_dragger_tooltip_footer,
                  .tooltip_avoid_box = options.tooltip_avoid_box ? options.tooltip_avoid_box : &container,
              });

    // Dragger behaviour.
    if (auto const viewport_r = BoxRect(g.builder, dragger_box)) {
        auto const window_r = g.builder.imgui.RegisterAndConvertRect(*viewport_r);

        if (!legacy_override) {
            auto val = (f32)param.IntValue<int>();

            imgui::TextInputConfig const text_input_cfg = {
                .chars_decimal = !options.midi_note_names,
                .chars_note_names = options.midi_note_names,
                .tab_focuses_next_input = true,
                .centre_align = false,
                .escape_unfocuses = true,
                .select_all_when_opening = true,
            };

            auto const dragger_result = g.builder.imgui.DraggerBehaviour({
                .rect_in_window_coords = window_r,
                .id = dragger_box.imgui_id,
                .text = display_string,
                .min = param.info.linear_range.min,
                .max = param.info.linear_range.max,
                .value = val,
                .default_value = param.info.default_linear_value,
                .text_input_button_cfg {
                    .mouse_button = MouseButton::Left,
                    .event = MouseButtonEvent::DoubleClick,
                },
                .text_input_cfg = text_input_cfg,
                .slider_cfg {
                    .sensitivity = 15,
                    .slower_with_shift = true,
                    .default_on_modifer = true,
                },
            });

            if (dragger_result.new_string_value) {
                if (options.midi_note_names) {
                    if (auto const midi_note = MidiNoteFromName(*dragger_result.new_string_value))
                        new_val = (f32)midi_note.Value();
                } else if (auto const o = ParseInt(*dragger_result.new_string_value, ParseIntBase::Decimal)) {
                    new_val = (f32)Clamp((int)o.Value(),
                                         (int)param.info.linear_range.min,
                                         (int)param.info.linear_range.max);
                }
            }
            if (dragger_result.value_changed) {
                // Commit the nearest step rather than the drag position, so that every step takes the same
                // amount of travel and the parameter never sits between two steps.
                auto const stepped = Round(val);
                if (stepped != param.LinearValue()) new_val = stepped;
            }
            param_text_input_result = dragger_result.text_input_result;

            if (g.imgui.WasJustActivated(dragger_box.imgui_id, MouseButton::Left))
                ParameterJustStartedMoving(g.engine.processor, param.info.index);

            if (new_val) SetParameterValue(g.engine.processor, param.info.index, *new_val, {});

            if (g.imgui.WasJustDeactivated(dragger_box.imgui_id, MouseButton::Left))
                ParameterJustStoppedMoving(g.engine.processor, param.info.index);

            AddParamContextMenuBehaviour(g, window_r, dragger_box.imgui_id, param);
            OverlayMacroDestinationRegion(g, window_r, param.info.index);
        }

        DoLegacyOverrideOverlay(g, window_r, param.info.index);
    }

    auto const arrows = DoMidPanelPrevNextButtons(
        g.builder,
        row,
        {
            .greyed_out = options.greyed_out,
            .prev_tooltip = Format(g.builder.arena, "Decrease {}", param.info.gui_label),
            .next_tooltip = Format(g.builder.arena, "Increase {}", param.info.gui_label),
        });
    if (!legacy_override && (arrows.prev_fired || arrows.next_fired)) {
        auto val = (f32)(param.IntValue<int>() + (arrows.prev_fired ? -1 : 1));
        val = Clamp(val, param.info.linear_range.min, param.info.linear_range.max);
        SetParameterValue(g.engine.processor, param.info.index, val, {});
    }

    // Draw text input overlay after the row so it's on top.
    if (param_text_input_result) {
        if (auto const rel_r = BoxRect(g.builder, dragger_box)) {
            auto const r = g.builder.imgui.ViewportRectToWindowRect(*rel_r);
            DrawParameterTextInput(g.builder.imgui, r, *param_text_input_result);
        }
    }

    // Focus the text input if requested.
    if (g.builder.IsInputAndRenderPass()) {
        if (ConsumeParamTextEditorRequest(g, param.info.index, dragger_box.imgui_id))
            g.imgui.SetTextInputFocus(dragger_box.imgui_id, display_string, false);
    }

    // Label.
    if (options.label)
        DoBox(g.builder,
              {
                  .parent = container,
                  .text = options.override_label.size ? options.override_label : param.info.gui_label,
                  .text_colours =
                      options.greyed_out ? Colours {k_mid_text_dimmed_col} : Colours {k_mid_text_col},
                  .text_justification = TextJustification::Centred,
                  .text_overflow = TextOverflowType::ShowDotsOnRight,
                  .layout {
                      .size = {layout::k_fill_parent, k_font_body_size},
                  },
              });

    return container;
}

Box DoPercentDraggerParameter(GuiState& g,
                              Box parent,
                              DescribedParamValue const& param,
                              PercentDraggerOptions options) {
    bool const legacy_override =
        IsAnyLegacyOverriding(param.info.index, g.engine.processor.main_params.values);
    if (legacy_override) options.greyed_out = true;

    auto const container = DoBox(g.builder,
                                 {
                                     .parent = parent,
                                     .id_extra = (u64)param.info.id,
                                     .layout {
                                         .size = layout::k_hug_contents,
                                         .contents_gap = k_row_button_label_gap_y,
                                         .contents_direction = layout::Direction::Column,
                                         .contents_align = layout::Alignment::Start,
                                     },
                                 });

    auto const row = DoMidPanelPrevNextRow(g.builder, container, options.width);

    auto const percent = (int)Round(param.LinearValue() * 100);
    auto const display_string = Format(g.scratch_arena, "{}%", percent);
    Optional<f32> new_val {};
    Optional<imgui::TextInputResult> param_text_input_result {};

    auto const dragger_box = DoBox(
        g.builder,
        {
            .parent = row,
            .text = display_string,
            .text_colours = Colours {options.greyed_out ? k_mid_text_dimmed_col : k_mid_text_col},
            .text_justification = TextJustification::CentredLeft,
            .text_overflow = TextOverflowType::AllowOverflow,
            .layout {
                .size = {layout::k_fill_parent, k_mid_button_height},
            },
            .tooltip =
                FunctionRef<String()> {[&]() -> String { return ParamTooltipText(param, g.builder.arena); }},
            .tooltip_footer = k_dragger_tooltip_footer,
            .tooltip_avoid_box = options.tooltip_avoid_box ? options.tooltip_avoid_box : &container,
        });

    if (auto const viewport_r = BoxRect(g.builder, dragger_box)) {
        auto const window_r = g.builder.imgui.RegisterAndConvertRect(*viewport_r);

        if (!legacy_override) {
            auto val = (f32)percent;
            auto const min_percent = param.info.linear_range.min * 100;
            auto const max_percent = param.info.linear_range.max * 100;

            auto const dragger_result = g.builder.imgui.DraggerBehaviour({
                .rect_in_window_coords = window_r,
                .id = dragger_box.imgui_id,
                .text = display_string,
                .min = min_percent,
                .max = max_percent,
                .value = val,
                .default_value = Round(param.info.default_linear_value * 100),
                .text_input_button_cfg {
                    .mouse_button = MouseButton::Left,
                    .event = MouseButtonEvent::DoubleClick,
                },
                .text_input_cfg {
                    .chars_decimal = true,
                    .tab_focuses_next_input = true,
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

            if (dragger_result.new_string_value) {
                if (auto const o = ParseInt(*dragger_result.new_string_value, ParseIntBase::Decimal))
                    new_val = Clamp((f32)o.Value(), min_percent, max_percent) / 100.0f;
            }
            if (dragger_result.value_changed) {
                auto const stepped = Round(val) / 100.0f;
                if (stepped != param.LinearValue()) new_val = stepped;
            }
            param_text_input_result = dragger_result.text_input_result;

            if (g.imgui.WasJustActivated(dragger_box.imgui_id, MouseButton::Left))
                ParameterJustStartedMoving(g.engine.processor, param.info.index);

            if (new_val) SetParameterValue(g.engine.processor, param.info.index, *new_val, {});

            if (g.imgui.WasJustDeactivated(dragger_box.imgui_id, MouseButton::Left))
                ParameterJustStoppedMoving(g.engine.processor, param.info.index);

            AddParamContextMenuBehaviour(g, window_r, dragger_box.imgui_id, param);
            OverlayMacroDestinationRegion(g, window_r, param.info.index);
        }

        DoLegacyOverrideOverlay(g, window_r, param.info.index);
    }

    auto const arrows = DoMidPanelPrevNextButtons(
        g.builder,
        row,
        {
            .greyed_out = options.greyed_out,
            .prev_tooltip = Format(g.builder.arena, "Decrease {}", param.info.gui_label),
            .next_tooltip = Format(g.builder.arena, "Increase {}", param.info.gui_label),
        });
    if (!legacy_override && (arrows.prev_fired || arrows.next_fired)) {
        auto val = Clamp((f32)(percent + (arrows.prev_fired ? -1 : 1)) / 100.0f, 0.0f, 1.0f);
        SetParameterValue(g.engine.processor, param.info.index, val, {});
    }

    if (param_text_input_result) {
        if (auto const rel_r = BoxRect(g.builder, dragger_box)) {
            auto const r = g.builder.imgui.ViewportRectToWindowRect(*rel_r);
            DrawParameterTextInput(g.builder.imgui, r, *param_text_input_result);
        }
    }

    if (options.label)
        DoBox(g.builder,
              {
                  .parent = container,
                  .text = options.override_label.size ? options.override_label : param.info.gui_label,
                  .text_colours =
                      options.greyed_out ? Colours {k_mid_text_dimmed_col} : Colours {k_mid_text_col},
                  .text_justification = TextJustification::Centred,
                  .text_overflow = TextOverflowType::ShowDotsOnRight,
                  .layout {
                      .size = {layout::k_fill_parent, k_font_body_size},
                  },
              });

    return container;
}

constexpr imgui::ButtonConfig k_param_text_input_button_flags = {
    .mouse_button = MouseButton::Left,
    .event = MouseButtonEvent::DoubleClick,
};

constexpr imgui::TextInputConfig k_param_text_input_flags = {
    .centre_align = true,
    .escape_unfocuses = true,
    .select_all_when_opening = true,
};

imgui::Id ParamTextEditorOverlayId(imgui::Context& imgui) { return imgui.MakeId("text input"); }

bool ConsumeParamTextEditorRequest(GuiState& g, ParamIndex param, imgui::Id widget_id) {
    if (!g.param_text_editor_to_open) return false;
    if (g.param_text_editor_to_open->param != param) return false;
    if (g.param_text_editor_to_open->widget_id != imgui::k_null_id &&
        g.param_text_editor_to_open->widget_id != widget_id)
        return false;
    g.param_text_editor_to_open.Clear();
    return true;
}

void HandleShowingTextEditorForParams(GuiState& g, Rect r, Span<ParamIndex const> params) {
    if (g.param_text_editor_to_open) {
        auto const requested_widget_id = g.param_text_editor_to_open->widget_id;
        auto const id = ParamTextEditorOverlayId(g.imgui);
        if (requested_widget_id != imgui::k_null_id && requested_widget_id != id) return;

        for (auto const p : params) {
            if (p == g.param_text_editor_to_open->param) {
                auto const p_obj = g.engine.processor.main_params.DescribedValue(p);
                auto const show_cutoff_in_semitones = ShowCutoffInSemitones(g.prefs);
                Array<char, k_max_param_value_string_size> buffer;
                auto const str =
                    p_obj.info.LinearValueToString(buffer,
                                                   p_obj.LinearValue(),
                                                   {.show_cutoff_in_semitones = show_cutoff_in_semitones});

                g.imgui.SetTextInputFocus(id, str, false);

                auto const text_input = ({
                    auto const input_r = g.imgui.RegisterAndConvertRect(r);
                    auto const o = g.imgui.TextInputBehaviour({
                        .rect_in_window_coords = input_r,
                        .id = id,
                        .text = str,
                        .input_cfg = k_param_text_input_flags,
                        .button_cfg = k_param_text_input_button_flags,
                    });
                    DrawParameterTextInput(g.imgui, input_r, o);
                    o;
                });

                if (text_input.enter_pressed || g.imgui.TextInputJustUnfocused(id)) {
                    if (auto val =
                            p_obj.info.StringToLinearValue(text_input.text, show_cutoff_in_semitones)) {
                        SetParameterValue(g.engine.processor, p, *val, {});
                        GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
                    }
                    g.param_text_editor_to_open.Clear();
                }
                break;
            }
        }
    }
}

void ParameterTooltip(GuiState& g,
                      DescribedParamValue const& param,
                      imgui::Id imgui_id,
                      Rect window_r,
                      Optional<Rect> avoid_r,
                      String tooltip_footer) {
    auto param_ptr = &param;
    ParameterTooltip(g, {&param_ptr, 1}, imgui_id, window_r, avoid_r, tooltip_footer);
}

void ParameterTooltip(GuiState& g,
                      Span<DescribedParamValue const*> params,
                      imgui::Id imgui_id,
                      Rect window_r,
                      Optional<Rect> avoid_r,
                      String tooltip_footer,
                      String tooltip_note,
                      Optional<f32> value_popup_fixed_width) {
    Tooltip(g,
            imgui_id,
            window_r,
            {
                .value_popup = FunctionRef<String()> {[&]() -> String {
                    return ParamValuePopupText(g, params, g.scratch_arena);
                }},
                .value_popup_fixed_width = value_popup_fixed_width,
                .tooltip = FunctionRef<String()> {[&]() -> String {
                    if (params.size == 1 && !tooltip_note.size)
                        return ParamTooltipText(*params[0], g.scratch_arena);
                    AllocatingWriter buf {g.scratch_arena};
                    for (auto param : params) {
                        buf.Append(ParamTooltipText(*param, g.scratch_arena));
                        if (param != Last(params)) buf.Append("\n\n"_s);
                    }
                    if (tooltip_note.size) FormatAppend(buf, "\n\n{}", tooltip_note);
                    return buf.ToOwnedString();
                }},
                .tooltip_footer = tooltip_footer,
                .avoid_r = avoid_r,
            });
}
