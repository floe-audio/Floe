// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_performance_controls_panel.hpp"

#include <IconsFontAwesome6.h>

#include "base/diagnostics/logger.hpp"

#include "shared/app/performance_profile.hpp"
#include "shared/descriptors/param_descriptors.hpp"

#include "dsp/midi.hpp"
#include "engine/engine.hpp"
#include "gui/core/custom_icons.hpp"
#include "gui/core/gui_screenshot.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_modal.hpp"
#include "gui/elements/gui_popup_menu.hpp"
#include "gui/framework/gui_builder.hpp"
#include "gui/framework/layout.hpp"

constexpr f32 k_cc_col_width = 60.0f;
constexpr f32 k_icon_col_width = 25.0f;
constexpr f32 k_table_row_height = 22.0f;
constexpr f32 k_field_height = 20.0f;
constexpr f32 k_field_width = 60.0f;

static Box TableRow(GuiBuilder& builder, Box parent, u64 id_extra = SourceLocationHash()) {
    return DoBox(builder,
                 parent,
                 {
                     .id_extra = id_extra,
                     .size = {k_fill, k_hug},
                     .gap = 0,
                     .direction = Direction::Row,
                     .cross_align = CrossAlign::Middle,
                 });
}

static void TableHeaderText(GuiBuilder& builder,
                            Box parent,
                            String text,
                            f32 width,
                            TextJustification justify = TextJustification::CentredLeft,
                            u64 id_extra = SourceLocationHash()) {
    DoBox(builder,
          parent,
          {
              .id_extra = id_extra,
              .text = text,
              .font = FontType::Body,
              .text_colour = Col {.c = Col::Subtext0},
              .text_justify = justify,
              .text_overflow = TextOverflow::DotsOnRight,
              .size = {width, k_font_body_size},
          });
}

static String NameErrorString(perf_profile::NameError error) {
    switch (error) {
        case perf_profile::NameError::Empty: return "Name can't be empty"_s;
        case perf_profile::NameError::TooLong: return "Name is too long"_s;
        case perf_profile::NameError::InvalidCharacters: return "Name contains invalid characters"_s;
        case perf_profile::NameError::AlreadyExists: return "A profile with this name already exists"_s;
    }
    PanicIfReached();
}

static void ClearTextEntry(PerformanceControlsPanelState& state) {
    state.text_entry_mode = PerformanceControlsPanelState::TextEntryMode::None;
    state.name_input.size = 0;
    state.rename_target.size = 0;
    state.name_error = k_nullopt;
}

// The body of the profile dropdown while naming a new profile or renaming the selected one. Replaces the
// profile list + actions until submitted or cancelled.
static void TextEntryRow(GuiBuilder& builder,
                         PerformanceControlsPanelContext& context,
                         PerformanceControlsPanelState& state,
                         Box root) {
    bool const is_rename = state.text_entry_mode == PerformanceControlsPanelState::TextEntryMode::Rename;

    auto const container =
        DoBox(builder,
              root,
              {
                  .size = {k_fill, k_hug},
                  .padding = {.lr = k_menu_item_padding_x, .t = k_small_gap, .b = k_menu_item_padding_y},
                  .gap = k_small_gap,
                  .direction = Direction::Column,
              });

    DoBox(builder,
          container,
          {
              .text = is_rename ? "Rename profile"_s : "Save current settings as a new profile"_s,
              .font = FontType::BodyItalic,
              .text_colour = Col {.c = Col::Subtext0},
          });

    auto const row = DoBox(builder,
                           container,
                           {
                               .size = {k_fill, k_hug},
                               .gap = k_small_gap,
                               .direction = Direction::Row,
                               .cross_align = CrossAlign::Middle,
                           });

    bool submit = false;
    bool cancel = false;

    auto const input = TextInput(builder,
                                 row,
                                 {
                                     .text = state.name_input,
                                     .tooltip = "Profile name"_s,
                                     .size = f32x2 {200, k_font_body_size * 1.3f},
                                 });
    if (input.result) {
        if (input.result->buffer_changed) {
            AssignTruncating(state.name_input, input.result->text);
            state.name_error = k_nullopt;
        }
        if (input.result->enter_pressed) submit = true;
    }

    if (TextButton(builder, row, {.text = is_rename ? "Rename"_s : "Save"_s, .is_default = true}))
        submit = true;

    if (TextButton(builder, row, {.text = "Cancel"_s})) cancel = true;

    if (cancel) {
        ClearTextEntry(state);
        builder.imgui.CloseTopPopupOnly();
    }

    if (submit) {
        auto const trimmed = WhitespaceStripped((String)state.name_input);
        auto const ignore = is_rename ? Optional<String> {state.rename_target} : k_nullopt;
        if (auto const error = perf_profile::ValidateProfileName(context.prefs, trimmed, ignore)) {
            state.name_error = error;
        } else if (is_rename) {
            perf_profile::RenameProfile(context.prefs, state.rename_target, trimmed);
            if (context.engine.loaded_profile_name == (String)state.rename_target)
                AssignTruncating(context.engine.loaded_profile_name, trimmed);
            ClearTextEntry(state);
            builder.imgui.CloseTopPopupOnly();
        } else {
            auto profile = CaptureCurrentPerformanceProfile(context.engine.processor);
            AssignTruncating(profile.name, trimmed);
            perf_profile::SaveProfile(context.prefs, profile);
            AssignTruncating(context.engine.loaded_profile_name, trimmed);
            ClearTextEntry(state);
            builder.imgui.CloseTopPopupOnly();
        }
    }

    if (state.name_error) {
        DoBox(builder,
              container,
              {
                  .text = NameErrorString(*state.name_error),
                  .font = FontType::BodyItalic,
                  .text_colour = Col {.c = Col::Red},
              });
    }
}

// One row in the profile list: click the name to load that profile into the current instance. The icon
// buttons manage the profile itself without ever needing to know which profile is currently "active" — there
// is no such notion; the current instance settings are always unnamed.
static void ProfileRow(GuiBuilder& builder,
                       PerformanceControlsPanelContext& context,
                       PerformanceControlsPanelState& state,
                       Box root,
                       String name) {
    builder.imgui.PushId(Hash(name));
    DEFER { builder.imgui.PopId(); };

    auto const row = DoBox(builder,
                           root,
                           {
                               .size = {k_fill, k_hug},
                               .direction = Direction::Row,
                               .cross_align = CrossAlign::Middle,
                           });

    auto const load_button = DoBox(builder,
                                   row,
                                   {
                                       .size = {k_fill, k_table_row_height},
                                       .padding = {.l = k_menu_item_padding_x},
                                       .gap = k_small_gap,
                                       .direction = Direction::Row,
                                       .cross_align = CrossAlign::Middle,
                                       .fill = k_menu_item_fill,
                                       .radius = k_corner_rounding,
                                       .button = imgui::ButtonConfig {.closes_popup_or_modal = true},
                                       .tooltip = "Load this profile, applying it to the current instance"_s,
                                   });
    DoBox(builder,
          load_button,
          {
              .text = name == (String)context.engine.loaded_profile_name ? ICON_FA_CHECK : ""_s,
              .font = FontType::Icons,
              .font_size = k_font_icons_size * 0.7f,
              .text_justify = TextJustification::Centred,
              .size = {12, k_table_row_height},
          });
    DoBox(builder,
          load_button,
          {
              .text = name,
              .font = FontType::Body,
              .text_justify = TextJustification::CentredLeft,
              .text_overflow = TextOverflow::DotsOnRight,
              .size = {k_fill, k_table_row_height},
          });

    if (load_button.button_fired) {
        if (auto const profile = perf_profile::LookupProfile(context.prefs, name)) {
            ApplyPerformanceProfile(context.engine.processor, *profile);
            AssignTruncating(context.engine.loaded_profile_name, name);
        }
    }

    if (IconButton(builder,
                   row,
                   ICON_FA_FLOPPY_DISK,
                   "Overwrite this profile with the current settings"_s,
                   k_font_icons_size * 0.8f,
                   f32x2 {k_icon_col_width, k_table_row_height},
                   SourceLocationHash(),
                   true)
            .button_fired) {
        auto& arena = BeginConfirmationDialog(context.confirmation_dialog_state);
        auto cloned_name = arena.Clone(name);

        context.confirmation_dialog_state.title = "Overwrite Profile"_s;
        context.confirmation_dialog_state.body_text = Format(
            arena,
            "Are you sure you want to overwrite the profile '{}' with the current settings? This can't be undone.",
            name);
        context.confirmation_dialog_state.callback =
            [&prefs = context.prefs, &engine = context.engine, cloned_name](ConfirmationDialogResult result) {
                if (result == ConfirmationDialogResult::Ok) {
                    auto profile = CaptureCurrentPerformanceProfile(engine.processor);
                    AssignTruncating(profile.name, cloned_name);
                    perf_profile::SaveProfile(prefs, profile);
                    AssignTruncating(engine.loaded_profile_name, cloned_name);
                }
            };
        builder.imgui.OpenModalViewport(context.confirmation_dialog_state.k_id);
    }

    if (IconButton(builder,
                   row,
                   ICON_FA_PEN,
                   "Rename this profile"_s,
                   k_font_icons_size * 0.8f,
                   f32x2 {k_icon_col_width, k_table_row_height})
            .button_fired) {
        state.text_entry_mode = PerformanceControlsPanelState::TextEntryMode::Rename;
        AssignTruncating(state.rename_target, name);
        AssignTruncating(state.name_input, name);
        state.name_error = k_nullopt;
    }

    if (IconButton(builder,
                   row,
                   ICON_FA_TRASH,
                   "Delete this profile"_s,
                   k_font_icons_size * 0.8f,
                   f32x2 {k_icon_col_width, k_table_row_height},
                   SourceLocationHash(),
                   true)
            .button_fired) {
        auto& arena = BeginConfirmationDialog(context.confirmation_dialog_state);
        auto cloned_name = arena.Clone(name);

        context.confirmation_dialog_state.title = "Delete Profile"_s;
        context.confirmation_dialog_state.body_text =
            Format(arena, "Are you sure you want to delete the profile '{}'? This can't be undone.", name);
        context.confirmation_dialog_state.callback = [&prefs = context.prefs,
                                                      cloned_name](ConfirmationDialogResult result) {
            if (result == ConfirmationDialogResult::Ok) perf_profile::DeleteProfile(prefs, cloned_name);
        };
        builder.imgui.OpenModalViewport(context.confirmation_dialog_state.k_id);
    }
}

// The full content of the header's profile dropdown: pick a profile to apply, or manage profiles. Profiles
// are deliberately tucked away here rather than given their own panel section — picking one is occasional,
// not the primary reason someone opens this panel.
static void ProfileMenuContent(GuiBuilder& builder,
                               PerformanceControlsPanelContext& context,
                               PerformanceControlsPanelState& state) {
    auto const root = DoBox(builder,
                            {
                                .direction = Direction::Column,
                            });

    if (state.text_entry_mode != PerformanceControlsPanelState::TextEntryMode::None) {
        TextEntryRow(builder, context, state, root);
        return;
    }

    auto const names = perf_profile::ListProfileNames(context.prefs, builder.arena);

    if (names.size == 0) {
        DoBox(builder,
              root,
              {
                  .text = "No profiles yet"_s,
                  .font = FontType::BodyItalic,
                  .text_colour = Col {.c = Col::Subtext0},
                  .margins = {.lr = k_menu_item_padding_x, .tb = k_menu_item_padding_y},
              });
    } else {
        for (auto const name : names)
            ProfileRow(builder, context, state, root, name);
    }

    MenuDivider(builder, root);

    if (MenuItem(builder, root, {.text = "Save current settings as new profile…"_s, .close_on_click = false})
            .button_fired) {
        state.text_entry_mode = PerformanceControlsPanelState::TextEntryMode::SaveAsNew;
        state.name_input.size = 0;
        state.name_error = k_nullopt;
    }
}

// What to show in the header profile button: either the generic label, or the name of the profile the
// current settings are following (with an asterisk if they've since diverged from it).
struct LoadedProfileDisplay {
    String name;
    bool modified;
};

// Figures out which saved profile (if any) the current settings should be labelled with, caching the result
// onto the engine so it survives closing and reopening the panel. If nothing is explicitly tracked yet
// (e.g. straight after loading a DAW project), falls back to scanning saved profiles for an exact content
// match, so the panel can label settings it never saw loaded via this menu. The scan only ever runs once per
// instance (see loaded_profile_name_scan_attempted) so a permanent non-match doesn't rescan every frame.
static Optional<LoadedProfileDisplay> DetermineLoadedProfile(PerformanceControlsPanelContext& context,
                                                             Arena& arena) {
    auto& loaded_name = context.engine.loaded_profile_name;
    auto const current = CaptureCurrentPerformanceProfile(context.engine.processor);

    if (loaded_name.size == 0 && !context.engine.loaded_profile_name_scan_attempted) {
        context.engine.loaded_profile_name_scan_attempted = true;
        for (auto const name : perf_profile::ListProfileNames(context.prefs, arena)) {
            auto const profile = perf_profile::LookupProfile(context.prefs, name);
            if (profile && profile->controls == current.controls) {
                AssignTruncating(loaded_name, name);
                break;
            }
        }
    }

    if (loaded_name.size == 0) return k_nullopt;

    auto const profile = perf_profile::LookupProfile(context.prefs, loaded_name);
    if (!profile) {
        // The tracked profile was deleted (or renamed elsewhere without updating loaded_name).
        loaded_name.size = 0;
        context.engine.loaded_profile_name_scan_attempted = false;
        return k_nullopt;
    }

    return LoadedProfileDisplay {
        .name = loaded_name,
        .modified = profile->controls != current.controls,
    };
}

// Compact profile picker shown in the panel header, next to the title.
static void HeaderProfileControl(GuiBuilder& builder,
                                 Box parent,
                                 PerformanceControlsPanelContext& context,
                                 PerformanceControlsPanelState& state) {
    auto const popup_id = builder.imgui.MakeId("perf-profile-picker"_s);

    auto const loaded = DetermineLoadedProfile(context, builder.arena);

    auto const container = DoBox(builder,
                                 parent,
                                 {
                                     .gap = 8,
                                     .direction = Direction::Row,
                                     .cross_align = CrossAlign::Middle,
                                 });

    DoBox(builder,
          container,
          {
              .text = "Profile"_s,
              .text_colour = Col {.c = Col::Subtext0},
          });

    auto const btn = MenuOpenButton(
        builder,
        container,
        {
            .text = !loaded            ? "None"_s
                    : loaded->modified ? (String)Format(builder.arena, "{} (edited)", loaded->name)
                                       : loaded->name,
            .tooltip =
                "Profiles are saved sets of these settings, handy for switching between MIDI controllers. Load, save or manage them here."_s,
            .width = 150,
        });
    if (btn.button_fired) builder.imgui.OpenPopupMenu(popup_id, btn.imgui_id);
    if (auto const r = BoxRect(builder, btn))
        builder.imgui.RegisterNamedRect("performance-controls.profiles"_s,
                                        builder.imgui.ViewportRectToWindowRect(*r));

    if (builder.imgui.IsPopupMenuOpen(popup_id))
        DoBoxViewport(builder,
                      {
                          .run = [&context, &state](
                                     GuiBuilder& builder) { ProfileMenuContent(builder, context, state); },
                          .bounds = btn,
                          .imgui_id = popup_id,
                          .viewport_config = k_default_popup_menu_viewport,
                      });
}

static void ReproducibilityTab(GuiBuilder& builder, PerformanceControlsPanelContext& context) {
    auto settings = context.engine.processor.performance_settings.Load(LoadMemoryOrder::Relaxed);
    auto const initial_settings = settings;

    auto const controls = DoBox(builder,
                                {
                                    .size = {k_fill, k_hug},
                                    .padding = {.lrtb = k_default_spacing},
                                    .gap = k_settings_section_gap,
                                    .direction = Direction::Column,
                                    .cross_align = CrossAlign::Start,
                                    .name = "reproducibility.controls"_s,
                                });

    DoBox(builder,
          controls,
          {
              .text = "These settings make Floe's random variation play back the same way every time."_s,
              .font = FontType::BodyItalic,
              .text_colour = Col {.c = Col::Subtext0},
          });

    // Named hugging wrappers so the doc screenshot can number each setting.
    auto const named_box = [&](Box parent, String name) {
        return DoBox(builder,
                     parent,
                     {
                         .id_extra = HashFnv1a(name),
                         .gap = k_medium_gap,
                         .direction = Direction::Row,
                         .cross_align = CrossAlign::Middle,
                         .name = name,
                     });
    };

    {
        auto const row = SettingsRow(builder, controls);
        SettingsLhsText(builder, row, "Reset"_s, k_icon_button_size);
        auto const rhs = SettingsRhsColumn(builder, row, k_medium_gap);

        if (CheckboxButton(
                builder,
                named_box(rhs, "reproducibility.reset-on-transport"_s),
                "Reset on transport"_s,
                settings.reset_on_transport,
                "Reset round robin positions and random sequences when the DAW transport starts playing"_s))
            settings.reset_on_transport = !settings.reset_on_transport;

        auto const keyswitch_row = named_box(rhs, "reproducibility.reset-keyswitch"_s);

        bool const keyswitch_enabled = settings.reset_keyswitch.HasValue();

        if (CheckboxButton(builder,
                           keyswitch_row,
                           "Reset keyswitch"_s,
                           keyswitch_enabled,
                           "Enable a MIDI note that resets round robin positions and random sequences"_s)) {
            if (keyswitch_enabled)
                settings.reset_keyswitch = k_nullopt;
            else
                settings.reset_keyswitch = (u7)0;
        }

        bool const ks_active = settings.reset_keyswitch.HasValue();
        auto const keyswitch_value = (s64)settings.reset_keyswitch.ValueOr((u7)0);

        if (auto const v = IntField(builder,
                                    keyswitch_row,
                                    {
                                        .tooltip = "MIDI note that triggers a reset"_s,
                                        .width = k_field_width,
                                        .value = keyswitch_value,
                                        .constrainer = [](s64 value) { return Clamp<s64>(value, 0, 127); },
                                        .midi_note_names = true,
                                        .greyed_out = !ks_active,
                                    })) {
            settings.reset_keyswitch = (u7)*v;
        }
    }

    SettingsSectionDivider(builder, controls);

    {
        auto const row = SettingsRow(builder, controls);
        SettingsLhsText(builder, row, "Seed"_s, k_field_height);
        if (auto const v = IntField(
                builder,
                named_box(SettingsRhsColumn(builder, row, 0), "reproducibility.seed"_s),
                {
                    .tooltip =
                        "Different seeds produce different round robin starting positions and random sequences"_s,
                    .width = k_field_width,
                    .value = settings.seed,
                    .constrainer = [](s64 value) { return Clamp(value, (s64)0, (s64)99); },
                })) {
            settings.seed = (u8)*v;
        }
    }

    if (settings != initial_settings)
        context.engine.processor.performance_settings.Store(settings, StoreMemoryOrder::Release);
}

static void MpeTab(GuiBuilder& builder, PerformanceControlsPanelContext& context) {
    auto settings = context.engine.processor.performance_settings.Load(LoadMemoryOrder::Relaxed);
    auto const initial_settings = settings;

    auto const controls = DoBox(builder,
                                {
                                    .size = {k_fill, k_hug},
                                    .padding = {.lrtb = k_default_spacing},
                                    .gap = k_settings_section_gap,
                                    .direction = Direction::Column,
                                    .cross_align = CrossAlign::Start,
                                    .name = "mpe.controls"_s,
                                });

    {
        auto const row = SettingsRow(builder, controls);
        SettingsLhsText(builder, row, "MPE"_s, k_icon_button_size);
        if (CheckboxButton(builder,
                           SettingsRhsColumn(builder, row, 0),
                           "Enable MPE"_s,
                           settings.mpe_enabled,
                           "Interpret incoming MIDI as MPE (MIDI Polyphonic Expression): each note gets "
                           "per-note pitch bend, pressure ('press') and CC74 ('slide')"_s))
            settings.mpe_enabled = !settings.mpe_enabled;
    }

    SettingsSectionDivider(builder, controls);

    {
        auto const row = SettingsRow(builder, controls);
        SettingsLhsText(builder, row, "Smoothing"_s, k_field_height);
        if (auto const v = IntField(
                builder,
                SettingsRhsColumn(builder, row, 0),
                {
                    .label = "ms"_s,
                    .tooltip =
                        "How gradually per-note press and slide changes are applied, in milliseconds. Lower is more responsive; higher is smoother"_s,
                    .width = k_field_width,
                    .value = settings.mpe_smoothing_ms,
                    .constrainer = [](s64 value) { return Clamp<s64>(value, 0, 500); },
                    .greyed_out = !settings.mpe_enabled,
                })) {
            settings.mpe_smoothing_ms = (u16)*v;
        }
    }

    SettingsSectionDivider(builder, controls);

    DoBox(builder,
          controls,
          {
              .text = "Choose what press and slide control with the MPE button on each layer's CFG page."_s,
              .font = FontType::BodyItalic,
              .text_colour = Col {.c = Col::Subtext0},
              .text_overflow = TextOverflow::Wrap,
              .size = {k_fill, k_hug},
          });

    if (settings != initial_settings)
        context.engine.processor.performance_settings.Store(settings, StoreMemoryOrder::Release);
}

static void MidiCcTableContent(GuiBuilder& builder, PerformanceControlsPanelContext& context) {
    auto const root = DoBox(builder,
                            {
                                .size = k_fill,
                                .gap = 0,
                                .direction = Direction::Column,
                            });

    bool has_any_assignments = false;

    for (auto const param_index_int : Range<u16>(k_num_parameters)) {
        auto const param_index = (ParamIndex)param_index_int;
        auto const& descriptor = k_param_descriptors[param_index_int];

        if (descriptor.flags.not_automatable) continue;

        auto const ccs_bitset = GetLearnedCCsBitsetForParam(context.engine.processor, param_index);
        if (!ccs_bitset.AnyValuesSet()) continue;

        for (auto const cc_num : Range(128uz)) {
            if (!ccs_bitset.Get(cc_num)) continue;

            has_any_assignments = true;

            builder.imgui.PushId(((u64)param_index_int * 128) + cc_num);
            DEFER { builder.imgui.PopId(); };

            auto const row = TableRow(builder, root);

            DoBox(builder,
                  row,
                  {
                      .text = Format(builder.arena, "{}", cc_num),
                      .text_justify = TextJustification::CentredLeft,
                      .size = {k_cc_col_width, k_table_row_height},
                  });

            // Module first, dimmed, so the list reads the way the parameter picker groups things.
            DoBox(builder,
                  row,
                  {
                      .text = builder.arena.Clone((String)descriptor.ModuleString(" › ")),
                      .text_colour = Col {.c = Col::Subtext0},
                  });
            DoBox(builder,
                  row,
                  {
                      .text = " › "_s,
                      .text_colour = Col {.c = Col::Overlay1},
                  });
            DoBox(builder,
                  row,
                  {
                      .text = descriptor.name,
                      .text_justify = TextJustification::CentredLeft,
                      .text_overflow = TextOverflow::DotsOnRight,
                      .size = {k_fill, k_table_row_height},
                  });

            {
                auto const remove_btn =
                    DoBox(builder,
                          row,
                          {
                              .text = ICON_FA_TRASH,
                              .font = FontType::Icons,
                              .font_size = k_font_icons_size * 0.8f,
                              .text_colour =
                                  ColSet {
                                      .base = Col {.c = Col::Subtext0},
                                      .hot = Col {.c = Col::Text},
                                  },
                              .text_justify = TextJustification::Centred,
                              .size = {k_icon_col_width, k_table_row_height},
                              .radius = k_corner_rounding,
                              .button = true,
                              .hit_margin = 2,
                              .highlight = true,
                              .tooltip = "Remove this MIDI CC mapping from this instance"_s,
                          });

                if (remove_btn.button_fired) UnlearnMidiCC(context.engine.processor, param_index, (u7)cc_num);
            }

            SettingsSectionDivider(builder, root);
        }
    }

    if (!has_any_assignments) {
        auto const centred = DoBox(builder,
                                   root,
                                   {
                                       .size = k_fill,
                                       .direction = Direction::Row,
                                       .align = Align::Middle,
                                       .cross_align = CrossAlign::Middle,
                                   });
        DoBox(
            builder,
            centred,
            {
                .text = "No mappings yet. Right-click any knob and choose MIDI CC Learn, or add one below."_s,
                .font = FontType::BodyItalic,
                .text_colour = Col {.c = Col::Subtext0},
            });
    }
}

// Snaps to the nearest CC number that Floe's live MIDI CC learn actually listens to (excludes bank-select,
// RPN/NRPN, and channel-mode CCs — see k_midi_learn_controller_bitset). A manually-picked CC outside this
// set would be stored but silently never fire at runtime.
static s64 NearestLearnableCc(s64 value) {
    value = Clamp<s64>(value, 0, 127);
    for (s64 offset = 0; offset < 128; ++offset) {
        if (auto const below = value - offset; below >= 0 && k_midi_learn_controller_bitset.Get((usize)below))
            return below;
        if (auto const above = value + offset;
            above <= 127 && k_midi_learn_controller_bitset.Get((usize)above))
            return above;
    }
    PanicIfReached();
}

// The content of the parameter-picker popup used by the "add assignment" row: a search box plus every
// automatable parameter that matches it.
static void AddCcParamMenuContent(GuiBuilder& builder, PerformanceControlsPanelState& state) {
    auto const root = DoBox(builder,
                            {
                                .size = f32x2 {240, 380},
                                .direction = Direction::Column,
                            });

    SearchBox(builder,
              DoBox(builder,
                    root,
                    {
                        .size = {k_fill, k_hug},
                        .margins = {.lr = 4},
                        .align = Align::Middle,
                    }),
              {
                  .text = state.add_cc_param_search,
                  .tooltip = "Search parameters"_s,
                  .placeholder = "Search parameters"_s,
                  .size = {k_fill, k_font_body_size * 1.3f},
              });

    MenuDivider(builder, root);

    DoBoxViewport(
        builder,
        {
            .run =
                [&state](GuiBuilder& builder) {
                    auto const root = DoBox(builder,
                                            {
                                                .size = k_fill,
                                                .direction = Direction::Column,
                                            });

                    bool any_match = false;

                    for (auto const param_index_int : Range<u16>(k_num_parameters)) {
                        auto const param_index = (ParamIndex)param_index_int;
                        auto const& descriptor = k_param_descriptors[param_index_int];

                        if (descriptor.flags.not_automatable) continue;

                        auto const module_string = descriptor.ModuleString(" › ");
                        if (state.add_cc_param_search.size &&
                            !ContainsCaseInsensitiveAscii(descriptor.name, state.add_cc_param_search) &&
                            !ContainsCaseInsensitiveAscii(module_string, state.add_cc_param_search))
                            continue;

                        any_match = true;

                        if (MenuItem(
                                builder,
                                root,
                                {
                                    .text = descriptor.name,
                                    .subtext = (String)module_string,
                                    .is_selected = state.add_cc_param && *state.add_cc_param == param_index,
                                },
                                param_index_int)
                                .button_fired) {
                            state.add_cc_param = param_index;
                        }
                    }

                    if (!any_match) {
                        DoBox(builder,
                              root,
                              {
                                  .text = "No matching parameters"_s,
                                  .font = FontType::BodyItalic,
                                  .text_colour = Col {.c = Col::Subtext0},
                                  .margins = {.lr = k_menu_item_padding_x, .tb = k_menu_item_padding_y},
                              });
                    }
                },
            .bounds = DoBox(builder,
                            root,
                            {
                                .size = k_fill,
                                .align = Align::Middle,
                            }),
            .imgui_id = SourceLocationHash(),
            .viewport_config = k_default_modal_subviewport,
        });
}

static void CloseAddCcAssignment(PerformanceControlsPanelState& state) {
    state.add_cc_expanded = false;
    state.add_cc_param = k_nullopt;
    state.add_cc_param_search.size = 0;
    state.add_cc_number = 1;
}

// Replaces the "Add mapping" button under the MIDI CC table: manually creates a CC-to-parameter mapping, as
// an alternative to right-clicking a parameter and using 'MIDI CC Learn'.
static void AddCcAssignmentRow(GuiBuilder& builder,
                               PerformanceControlsPanelContext& context,
                               PerformanceControlsPanelState& state,
                               Box parent) {
    auto const row = DoBox(builder,
                           parent,
                           {
                               .size = {k_fill, k_hug},
                               .gap = k_medium_gap,
                               .direction = Direction::Row,
                               .cross_align = CrossAlign::Middle,
                           });

    DoBox(builder,
          row,
          {
              .text = "CC"_s,
          });

    if (auto const v = IntField(builder,
                                row,
                                {
                                    .tooltip = "The MIDI CC number to map"_s,
                                    .width = 40,
                                    .value = state.add_cc_number,
                                    .constrainer = [](s64 value) { return NearestLearnableCc(value); },
                                })) {
        state.add_cc_number = *v;
    }

    DoBox(builder,
          row,
          {
              .text = "controls"_s,
          });

    auto const popup_id = builder.imgui.MakeId("perf-add-cc-param-picker"_s);

    auto const picker_btn =
        MenuOpenButton(builder,
                       row,
                       {
                           .text = state.add_cc_param ? k_param_descriptors[ToInt(*state.add_cc_param)].name
                                                      : "Choose parameter…"_s,
                           .tooltip = "The parameter that the MIDI CC will control"_s,
                           .width = 190,
                       });
    if (picker_btn.button_fired) builder.imgui.OpenPopupMenu(popup_id, picker_btn.imgui_id);

    if (builder.imgui.IsPopupMenuOpen(popup_id))
        DoBoxViewport(builder,
                      {
                          .run = [&state](GuiBuilder& builder) { AddCcParamMenuContent(builder, state); },
                          .bounds = picker_btn,
                          .imgui_id = popup_id,
                          .viewport_config = ({
                              auto cfg = k_default_popup_menu_viewport;
                              cfg.scrollbar_visibility.y = imgui::ViewportScrollbarVisibility::Always;
                              cfg;
                          }),
                      });

    DoBox(builder, row, {.size = {k_fill, 1}});

    bool const cancel = TextButton(builder, row, {.text = "Cancel"_s});

    if (TextButton(builder,
                   row,
                   {
                       .text = "Add"_s,
                       .tooltip = "Add this MIDI CC mapping to this instance"_s,
                       .disabled = !state.add_cc_param.HasValue(),
                       .is_default = true,
                   })) {
        if (state.add_cc_param) {
            AddLearnedMidiCC(context.engine.processor, *state.add_cc_param, (u7)state.add_cc_number);
            CloseAddCcAssignment(state);
        }
    }

    if (cancel) CloseAddCcAssignment(state);
}

static void MidiCcTab(GuiBuilder& builder,
                      PerformanceControlsPanelContext& context,
                      PerformanceControlsPanelState& state) {
    auto const root = DoBox(builder,
                            {
                                .size = k_fill,
                                .padding = {.lrtb = k_default_spacing},
                                .direction = Direction::Column,
                            });

    {
        auto const header_row = DoBox(builder,
                                      root,
                                      {
                                          .size = {k_fill, k_hug},
                                          .padding = {.b = 5},
                                          .direction = Direction::Row,
                                          .cross_align = CrossAlign::Middle,
                                      });
        TableHeaderText(builder, header_row, "CC"_s, k_cc_col_width);
        TableHeaderText(builder, header_row, "Parameter"_s, k_fill);
    }

    SettingsSectionDivider(builder, root);

    DoBoxViewport(builder,
                  {
                      .run = [&context](GuiBuilder& builder) { MidiCcTableContent(builder, context); },
                      .bounds = DoBox(builder,
                                      root,
                                      {
                                          .size = {k_fill, k_fill},
                                          .align = Align::Middle,
                                      }),
                      .imgui_id = builder.imgui.MakeId("PerformanceControlsCcContent"_s),
                      .viewport_config = ({
                          auto cfg = k_default_modal_subviewport;
                          cfg.scrollbar_inside_padding = true;
                          cfg;
                      }),
                  });

    SettingsSectionDivider(builder, root);

    // Pinned below the list so that adding a mapping is always in the same place, however long the list is.
    auto const footer = DoBox(builder,
                              root,
                              {
                                  .size = {k_fill, k_hug},
                                  .padding = {.t = k_medium_gap},
                                  .direction = Direction::Row,
                                  .cross_align = CrossAlign::Middle,
                              });

    if (state.add_cc_expanded) {
        AddCcAssignmentRow(builder, context, state, footer);
    } else if (
        TextButton(
            builder,
            footer,
            {
                .text = "Add mapping"_s,
                .tooltip =
                    "Create a MIDI CC mapping by choosing a CC number and a parameter, as an alternative to right-clicking a parameter and using 'MIDI CC Learn'"_s,
            })) {
        state.add_cc_expanded = true;
    }
}

static void PerformanceControlsPanel(GuiBuilder& builder,
                                     PerformanceControlsPanelContext& context,
                                     PerformanceControlsPanelState& state) {
    auto const root = DoModalRootBox(builder);

    DoModalHeader(builder,
                  {
                      .parent = root,
                      .title = "Performance Controls"_s,
                      .trailing_content =
                          [&context, &state](GuiBuilder& builder, Box parent) {
                              HeaderProfileControl(builder, parent, context, state);
                          },
                  });

    // Explains the instance-only scope of the panel, alongside the one common cross-instance action: making
    // the current settings the ones new instances start with. The row has a fixed height so swapping the
    // status text for the buttons doesn't shift the content below.
    {
        auto const row = DoBox(builder,
                               root,
                               {
                                   .size = {k_fill, k_font_body_size + (2 * k_button_padding_y)},
                                   .margins = {.b = 10},
                                   .padding = {.lr = k_default_spacing},
                                   .gap = k_medium_gap,
                                   .direction = Direction::Row,
                                   .cross_align = CrossAlign::Middle,
                                   .name = "performance-controls.defaults-row"_s,
                               });

        if (!state.new_instance_defaults_cache)
            state.new_instance_defaults_cache = perf_profile::DefaultOrFallback(context.prefs);

        auto const current = CaptureCurrentPerformanceProfile(context.engine.processor);
        bool const matches_defaults = current == *state.new_instance_defaults_cache;

        DoBox(
            builder,
            row,
            {
                .text = "Applies to this instance only."_s,
                .font = FontType::BodyItalic,
                .text_colour = Col {.c = Col::Subtext0},
                .text_justify = TextJustification::CentredLeft,
                .size = {k_fill, k_font_body_size},
                .tooltip =
                    "These settings belong to this instance of Floe and are saved with your DAW project. Loading a preset leaves them untouched."_s,
            });

        if (matches_defaults) {
            auto const status = DoBox(builder,
                                      row,
                                      {
                                          .gap = 5,
                                          .direction = Direction::Row,
                                          .cross_align = CrossAlign::Middle,
                                          .tooltip = "New Floe instances start with these settings"_s,
                                      });
            DoBox(builder,
                  status,
                  {
                      .text = ICON_FA_CHECK,
                      .font = FontType::Icons,
                      .font_size = k_font_icons_size * 0.8f,
                      .text_colour = Col {.c = Col::Subtext0},
                  });
            DoBox(builder,
                  status,
                  {
                      .text = "Default for new instances"_s,
                      .font = FontType::Body,
                      .text_colour = Col {.c = Col::Subtext0},
                  });
        } else {
            DoBox(builder,
                  row,
                  {
                      .text = "Differs from your default"_s,
                      .font = FontType::Body,
                      .text_colour = Col {.c = Col::Subtext0},
                      .tooltip = "New Floe instances start with different settings from these"_s,
                  });

            if (TextButton(
                    builder,
                    row,
                    {
                        .text = "Reset to default"_s,
                        .tooltip = "Reset this instance's settings to the default for new Floe instances"_s,
                    })) {
                ApplyPerformanceProfile(context.engine.processor, *state.new_instance_defaults_cache);
                context.engine.loaded_profile_name.size = 0;
                context.engine.loaded_profile_name_scan_attempted = false;
            }

            if (TextButton(builder,
                           row,
                           {
                               .text = "Make default"_s,
                               .tooltip = "Make these settings the ones new Floe instances start with"_s,
                           })) {
                perf_profile::SaveDefault(context.prefs, current);
                state.new_instance_defaults_cache = current;
            }
        }
    }

    BoundedArray<ModalTabConfig, ToInt(PerformanceControlsPanelState::Tab::Count)> tabs {};
    for (auto const tab : EnumIterator<PerformanceControlsPanelState::Tab>()) {
        ModalTabConfig cfg {};
        switch (tab) {
            case PerformanceControlsPanelState::Tab::Reproducibility:
                cfg = {
                    .icon = ICON_FA_REPEAT,
                    .text = "Reproducibility",
                    .tooltip = "Make Floe's random variation play back the same way every time."_s,
                };
                break;
            case PerformanceControlsPanelState::Tab::Mpe:
                cfg = {
                    .icon = ICON_FA_HAND,
                    .text = "MPE",
                    .tooltip =
                        "Set up MPE (MIDI Polyphonic Expression), for controllers that shape each note separately."_s,
                };
                break;
            case PerformanceControlsPanelState::Tab::MidiCc:
                cfg = {
                    .icon = ICON_CUSTOM_MIDI,
                    .text = "MIDI CC",
                    .tooltip =
                        "Map the knobs, faders and pedals on your MIDI controller to Floe's parameters."_s,
                };
                break;
            case PerformanceControlsPanelState::Tab::Count: continue;
        }
        cfg.index = ToInt(tab);
        Append(tabs, cfg);
    }
    auto const tab_bar =
        DoModalTabBar(builder, {.parent = root, .tabs = tabs, .current_tab_index = ToIntRef(state.tab)});
    if (auto const r = BoxRect(builder, tab_bar))
        builder.imgui.RegisterNamedRect("performance-controls.tabs"_s,
                                        builder.imgui.ViewportRectToWindowRect(*r));

    // The tab dispatch happens inside the viewport's deferred `run`, which executes only after the tab
    // bar's click handling above has fully resolved `state.tab` for this frame. Reading `state.tab`
    // directly here instead would let the two layout passes build different box trees on the frame a tab
    // is clicked (the bounds box below is always created either way, so it stays a valid anchor).
    DoBoxViewport(builder,
                  {
                      .run =
                          [&context, &state](GuiBuilder& builder) {
                              switch (state.tab) {
                                  case PerformanceControlsPanelState::Tab::Reproducibility:
                                      ReproducibilityTab(builder, context);
                                      break;
                                  case PerformanceControlsPanelState::Tab::Mpe:
                                      MpeTab(builder, context);
                                      break;
                                  case PerformanceControlsPanelState::Tab::MidiCc:
                                      MidiCcTab(builder, context, state);
                                      break;
                                  case PerformanceControlsPanelState::Tab::Count: PanicIfReached();
                              }
                          },
                      .bounds = DoBox(builder,
                                      root,
                                      {
                                          .size = {k_fill, k_fill},
                                          .align = Align::Middle,
                                      }),
                      .imgui_id = builder.imgui.MakeId((u64)ToInt(state.tab) + 999999),
                      .viewport_config = k_default_modal_subviewport,
                  });
}

void DoPerformanceControlsPanel(GuiBuilder& builder,
                                PerformanceControlsPanelContext& context,
                                PerformanceControlsPanelState& state) {
    if (IsScreenshotRequest("performance-controls"_s) || IsScreenshotRequest("reproducibility"_s) ||
        IsScreenshotRequest("midi-cc"_s) || IsScreenshotRequest("mpe"_s)) {
        if (!builder.imgui.IsModalOpen(state.k_panel_id)) builder.imgui.OpenModalViewport(state.k_panel_id);
        if (IsScreenshotRequest("reproducibility"_s))
            state.tab = PerformanceControlsPanelState::Tab::Reproducibility;
        if (IsScreenshotRequest("midi-cc"_s)) state.tab = PerformanceControlsPanelState::Tab::MidiCc;
        if (IsScreenshotRequest("mpe"_s)) state.tab = PerformanceControlsPanelState::Tab::Mpe;
    }

    if (!builder.imgui.IsModalOpen(state.k_panel_id)) {
        state.new_instance_defaults_cache = k_nullopt;
        return;
    }

    auto const bounds = CentredModalRect(f32x2 {640, 360});
    builder.imgui.RegisterNamedRect("performance-controls-panel.modal"_s,
                                    builder.imgui.ViewportRectToWindowRect(bounds));

    DoBoxViewport(
        builder,
        {
            .run = [&context, &state](GuiBuilder& b) { PerformanceControlsPanel(b, context, state); },
            .bounds = bounds,
            .imgui_id = state.k_panel_id,
            .viewport_config = k_default_modal_viewport,
        });
}
