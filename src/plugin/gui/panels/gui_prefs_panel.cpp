// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_prefs_panel.hpp"

#include "base/os/misc.hpp"

#include "shared/app/autosave.hpp"
#include "shared/app/engine_prefs.hpp"
#include "shared/app/error_reporting.hpp"

#include "clap_interface/plugin.hpp"
#include "engine/check_for_update.hpp"
#include "engine/default_preset.hpp"
#include "gui/core/gui_prefs.hpp"
#include "gui/core/gui_screenshot.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_modal.hpp"
#include "gui/elements/gui_popup_menu.hpp"
#include "gui/framework/app_window_sizes.hpp"
#include "gui/framework/font_type.hpp"
#include "gui/framework/gui_builder.hpp"
#include "gui/framework/gui_frame.hpp"
#include "gui/framework/layout.hpp"

static void
PreferencesLhsTextWidget(GuiBuilder& builder, Box parent, String text, u64 id_extra = SourceLocationHash()) {
    DoBox(builder,
          {
              .parent = parent,
              .id_extra = id_extra,
              .text = text,
              .font = FontType::Body,
              .layout {
                  .size = {190.0f, k_font_body_size},
              },
          });
}

static void
PreferencesRhsText(GuiBuilder& builder, Box parent, String text, u64 id_extra = SourceLocationHash()) {
    DoBox(builder,
          {
              .parent = parent,
              .id_extra = id_extra,
              .text = text,
              .text_sizing = TextSizing::Hug,
              .font = FontType::BodyItalic,
              .text_colours = Col {.c = Col::Subtext0},
          });
}

static Box PreferencesRow(GuiBuilder& builder, Box parent, u64 id_extra = SourceLocationHash()) {
    return DoBox(builder,
                 {
                     .parent = parent,
                     .id_extra = id_extra,
                     .layout {
                         .size = {layout::k_fill_parent, layout::k_hug_contents},
                         .contents_direction = layout::Direction::Row,
                         .contents_align = layout::Alignment::Start,
                         .contents_cross_axis_align = layout::CrossAxisAlign::Start,
                     },
                 });
}

static Box
PreferencesRhsColumn(GuiBuilder& builder, Box parent, f32 gap, u64 id_extra = SourceLocationHash()) {
    return DoBox(builder,
                 {
                     .parent = parent,
                     .id_extra = id_extra,
                     .layout {
                         .size = {layout::k_fill_parent, layout::k_hug_contents},
                         .contents_gap = gap,
                         .contents_direction = layout::Direction::Column,
                         .contents_align = layout::Alignment::Start,
                         .contents_cross_axis_align = layout::CrossAxisAlign::Start,
                     },
                 });
}

struct FolderSelectorResult {
    bool delete_pressed;
    bool open_pressed;
};

static FolderSelectorResult PreferencesFolderSelector(GuiBuilder& builder,
                                                      Box parent,
                                                      String path,
                                                      String subtext,
                                                      bool deletable,
                                                      u64 id_extra = SourceLocationHash()) {
    auto const container = DoBox(builder,
                                 {
                                     .parent = parent,
                                     .id_extra = id_extra,
                                     .layout {
                                         .size = {layout::k_fill_parent, layout::k_hug_contents},
                                         .contents_gap = k_small_gap,
                                         .contents_direction = layout::Direction::Column,
                                         .contents_cross_axis_align = layout::CrossAxisAlign::Start,
                                     },
                                 });

    auto const path_container = DoBox(builder,
                                      {
                                          .parent = container,
                                          .background_fill_colours = Col {.c = Col::Background1},
                                          .corner_rounding = k_corner_rounding,
                                          .layout {
                                              .size = {layout::k_fill_parent, layout::k_hug_contents},
                                              .contents_padding = {.lr = 5, .tb = 2},
                                              .contents_direction = layout::Direction::Row,
                                              .contents_align = layout::Alignment::Justify,
                                          },
                                      });

    auto const display_path = path::MakeDisplayPath(path, {.compact_middle_sections = true}, builder.arena);
    DoBox(builder,
          {
              .parent = path_container,
              .text = display_path,
              .font = FontType::Body,
              .text_overflow = TextOverflowType::ShowDotsOnRight,
              .layout {
                  .size = {layout::k_fill_parent, k_font_body_size},
              },
              .value_popup = display_path.data == path.data ? TooltipString(k_nullopt) : path,
          });
    auto const icon_button_container = DoBox(builder,
                                             {
                                                 .parent = path_container,
                                                 .layout {
                                                     .size = {layout::k_hug_contents, layout::k_hug_contents},
                                                     .contents_gap = k_small_gap,
                                                     .contents_direction = layout::Direction::Row,
                                                 },
                                             });

    FolderSelectorResult result {};
    if (deletable) {
        result.delete_pressed = DoBox(builder,
                                      {
                                          .parent = icon_button_container,
                                          .text = ICON_FA_TRASH,
                                          .text_sizing = TextSizing::Hug,
                                          .font = FontType::Icons,
                                          .font_size = k_font_icons_size * 0.8f,
                                          .text_colours = Col {.c = Col::Subtext0},
                                          .background_fill_auto_hot_active_overlay = true,
                                          .corner_rounding = k_corner_rounding,
                                          .tooltip = "Stop scanning this folder"_s,
                                          .button_behaviour = imgui::ButtonConfig {},
                                          .extra_margin_for_mouse_events = 2,
                                      })
                                    .button_fired;
    }
    result.open_pressed =
        DoBox(builder,
              {
                  .parent = icon_button_container,
                  .text = ICON_FA_UP_RIGHT_FROM_SQUARE,
                  .text_sizing = TextSizing::Hug,
                  .font = FontType::Icons,
                  .font_size = k_font_icons_size * 0.8f,
                  .text_colours = Col {.c = Col::Subtext0},
                  .background_fill_auto_hot_active_overlay = true,
                  .corner_rounding = k_corner_rounding,
                  .tooltip = (String)FormatInline<64>("Open folder in {}"_s, GetFileBrowserAppName()),
                  .button_behaviour = imgui::ButtonConfig {},
                  .extra_margin_for_mouse_events = 2,
              })
            .button_fired;

    if (subtext.size) PreferencesRhsText(builder, container, subtext);

    return result;
}

static void SetFolderSubtext(FixedWriter& out,
                             String dir,
                             bool is_default,
                             ScanFolderType type,
                             sample_lib_server::Server& server,
                             PresetsSnapshot const& snapshot) {
    out.Clear();
    switch (type) {
        case ScanFolderType::Libraries: {
            u32 num_libs = 0;
            for (auto& l_node : sample_lib_server::LibrariesList(server)) {
                if (auto l = l_node.TryScoped()) {
                    if (path::IsWithinDirectory(l->lib->path, dir)) ++num_libs;
                }
            }

            auto const count_text = IntToString(num_libs);
            FormatAppend(out,
                         "{}Contains {} sample librar{}",
                         is_default ? "Default. "_s : ""_s,
                         num_libs < 1000 ? (String)count_text : "many"_s,
                         num_libs == 1 ? "y"_s : "ies"_s);

            break;
        }
        case ScanFolderType::Presets: {
            usize num_presets = 0;
            for (auto const folder : snapshot.folders)
                if (path::Equal(folder->folder->scan_folder, dir))
                    num_presets += folder->folder->presets.size;

            auto const count_text = IntToString(num_presets);
            FormatAppend(out,
                         "{}Contains {} preset{}",
                         is_default ? "Default. "_s : ""_s,
                         num_presets < 10000 ? (String)count_text : "many"_s,
                         num_presets == 1 ? ""_s : "s"_s);
            break;
        }
        case ScanFolderType::Count: break;
    }
}

static void FolderPreferencesPanel(GuiBuilder& builder, PreferencesPanelContext& context) {
    sample_lib_server::RequestScanningOfUnscannedFolders(context.sample_lib_server);

    auto const root = DoBox(builder,
                            {
                                .layout {
                                    .size = layout::k_fill_parent,
                                    .contents_padding = {.lrtb = k_default_spacing},
                                    .contents_gap = 28,
                                    .contents_direction = layout::Direction::Column,
                                    .contents_align = layout::Alignment::Start,
                                },
                            });

    for (auto const scan_folder_type : EnumIterator<ScanFolderType>()) {
        builder.imgui.PushId((u64)scan_folder_type);
        DEFER { builder.imgui.PopId(); };
        auto const row = PreferencesRow(builder, root);
        PreferencesLhsTextWidget(builder, row, ({
                                     String s;
                                     switch ((ScanFolderType)scan_folder_type) {
                                         case ScanFolderType::Libraries: s = "Sample library folders"; break;
                                         case ScanFolderType::Presets: s = "Preset folders"; break;
                                         case ScanFolderType::Count: PanicIfReached();
                                     }
                                     s;
                                 }));

        auto const rhs_column = PreferencesRhsColumn(builder, row, k_medium_gap);

        Array<char, 200> subtext_storage;
        FixedWriter subtext {subtext_storage};

        {
            auto const dir = context.paths.always_scanned_folder[ToInt(scan_folder_type)];
            SetFolderSubtext(subtext,
                             dir,
                             true,
                             (ScanFolderType)scan_folder_type,
                             context.sample_lib_server,
                             context.presets->snapshot);
            if (auto const o =
                    PreferencesFolderSelector(builder, rhs_column, dir, subtext.WrittenString(), false);
                o.open_pressed)
                OpenFolderInFileBrowser(dir);
        }

        Optional<String> to_remove {};
        if (!IsAnyScreenshotInProgress())
            for (auto const dir : ExtraScanFolders(context.paths, context.prefs, scan_folder_type)) {
                SetFolderSubtext(subtext,
                                 dir,
                                 false,
                                 (ScanFolderType)scan_folder_type,
                                 context.sample_lib_server,
                                 context.presets->snapshot);
                if (auto const o = PreferencesFolderSelector(builder,
                                                             rhs_column,
                                                             dir,
                                                             subtext.WrittenString(),
                                                             true,
                                                             Hash(dir));
                    o.open_pressed || o.delete_pressed) {
                    if (o.open_pressed) OpenFolderInFileBrowser(dir);
                    if (o.delete_pressed) to_remove = dir;
                }
            }
        if (to_remove)
            prefs::RemoveValue(context.prefs,
                               ExtraScanFolderDescriptor(context.paths, scan_folder_type),
                               *to_remove);

        auto const contents_name = ({
            String s;
            switch ((ScanFolderType)scan_folder_type) {
                case ScanFolderType::Libraries: s = "sample libraries"; break;
                case ScanFolderType::Presets: s = "presets"; break;
                case ScanFolderType::Count: PanicIfReached();
            }
            s;
        });
        if (ExtraScanFolders(context.paths, context.prefs, scan_folder_type).size !=
                k_max_extra_scan_folders &&
            TextButton(builder,
                       rhs_column,
                       {
                           .text = "Add folder",
                           .tooltip = (String)FormatInline<100>("Add a folder to scan for {}", contents_name),
                       })) {
            OpenFilePickerAddExtraScanFolders(
                context.file_picker_state,
                context.prefs,
                context.paths,
                context.persistent_store,
                {.type = (ScanFolderType)scan_folder_type, .set_as_install_folder = false});
        }
    }
}

static void
InstallLocationMenu(GuiBuilder& builder, PreferencesPanelContext& context, ScanFolderType scan_folder_type) {
    sample_lib_server::RequestScanningOfUnscannedFolders(context.sample_lib_server);

    auto const root = DoBox(builder,
                            {
                                .layout {
                                    .size = layout::k_hug_contents,
                                    .contents_direction = layout::Direction::Column,
                                    .contents_align = layout::Alignment::Start,
                                },
                            });

    Array<char, 200> subtext_storage;
    FixedWriter subtext {subtext_storage};

    auto const current_install_location =
        prefs::GetString(context.prefs,
                         InstallLocationDescriptor(context.paths, context.prefs, scan_folder_type));

    {
        auto const dir = context.paths.always_scanned_folder[ToInt(scan_folder_type)];
        SetFolderSubtext(subtext,
                         dir,
                         true,
                         scan_folder_type,
                         context.sample_lib_server,
                         context.presets->snapshot);
        if (MenuItem(builder,
                     root,
                     {
                         .text = dir,
                         .subtext = subtext.WrittenString(),
                         .is_selected = path::Equal(dir, current_install_location),
                     })
                .button_fired) {
            prefs::SetValue(context.prefs,
                            InstallLocationDescriptor(context.paths, context.prefs, scan_folder_type),
                            dir);
        }
    }

    for (auto const dir : ExtraScanFolders(context.paths, context.prefs, scan_folder_type)) {
        SetFolderSubtext(subtext,
                         dir,
                         false,
                         scan_folder_type,
                         context.sample_lib_server,
                         context.presets->snapshot);
        if (MenuItem(builder,
                     root,
                     {
                         .text = dir,
                         .subtext = subtext.WrittenString(),
                         .is_selected = path::Equal(dir, current_install_location),
                     },
                     Hash(dir))
                .button_fired) {
            prefs::SetValue(context.prefs,
                            InstallLocationDescriptor(context.paths, context.prefs, scan_folder_type),
                            dir);
        }
    }

    DoBox(builder,
          {
              .parent = root,
              .background_fill_colours = Col {.c = Col::Overlay0},
              .layout {
                  .size = {layout::k_fill_parent, PixelsToWw(1.0f)},
                  .margins {.tb = k_menu_item_padding_y},
              },
          });

    auto const add_button =
        DoBox(builder,
              {
                  .parent = root,
                  .background_fill_auto_hot_active_overlay = true,
                  .layout {
                      .size = {layout::k_fill_parent, layout::k_hug_contents},
                      .contents_padding = {.l = (k_menu_item_padding_x * 2) + k_icon_button_size,
                                           .r = k_menu_item_padding_x,
                                           .tb = k_menu_item_padding_y},
                      .contents_direction = layout::Direction::Row,
                      .contents_align = layout::Alignment::Start,
                  },
                  .tooltip = "Select a new folder"_s,
                  .button_behaviour = imgui::ButtonConfig {},
              });
    DoBox(builder,
          {
              .parent = add_button,
              .text = "Add folder",
              .text_sizing = TextSizing::Hug,
          });

    if (add_button.button_fired) {
        OpenFilePickerAddExtraScanFolders(context.file_picker_state,
                                          context.prefs,
                                          context.paths,
                                          context.persistent_store,
                                          {.type = scan_folder_type, .set_as_install_folder = true});
        builder.imgui.CloseTopPopupOnly();
    }
}

static void PackagesPreferencesPanel(GuiBuilder& builder, PreferencesPanelContext& context) {
    auto const root = DoBox(builder,
                            {
                                .layout {
                                    .size = layout::k_fill_parent,
                                    .contents_padding = {.lrtb = k_default_spacing},
                                    .contents_gap = k_medium_gap,
                                    .contents_direction = layout::Direction::Column,
                                    .contents_align = layout::Alignment::Start,
                                },
                            });

    for (auto const scan_folder_type : EnumIterator<ScanFolderType>()) {
        builder.imgui.PushId((u64)scan_folder_type);
        DEFER { builder.imgui.PopId(); };

        auto const row = PreferencesRow(builder, root);
        PreferencesLhsTextWidget(builder, row, ({
                                     String s;
                                     switch ((ScanFolderType)scan_folder_type) {
                                         case ScanFolderType::Libraries:
                                             s = "Sample library install folder";
                                             break;
                                         case ScanFolderType::Presets: s = "Preset install folder"; break;
                                         case ScanFolderType::Count: PanicIfReached();
                                     }
                                     s;
                                 }));

        auto const popup_id = builder.imgui.MakeId(ToInt(scan_folder_type));

        String menu_text =
            prefs::GetString(context.prefs,
                             InstallLocationDescriptor(context.paths, context.prefs, scan_folder_type));
        if (auto const default_dir = context.paths.always_scanned_folder[ToInt(scan_folder_type)];
            menu_text == default_dir) {
            menu_text = "Default";
        } else {
            menu_text = path::MakeDisplayPath(menu_text, {.compact_middle_sections = true}, builder.arena);
        }

        auto const btn = MenuOpenButton(builder,
                                        row,
                                        {
                                            .text = menu_text,
                                            .tooltip = "Select install location"_s,
                                            .width = layout::k_fill_parent,
                                        });
        if (btn.button_fired) builder.imgui.OpenPopupMenu(popup_id, btn.imgui_id);

        if (builder.imgui.IsPopupMenuOpen(popup_id))
            DoBoxViewport(builder,
                          {
                              .run =
                                  [scan_folder_type, &context](GuiBuilder& builder) {
                                      InstallLocationMenu(builder, context, (ScanFolderType)scan_folder_type);
                                  },
                              .bounds = btn,
                              .imgui_id = popup_id,
                              .viewport_config = k_default_popup_menu_viewport,
                          });
    }

    Box last_row;
    {
        auto const row = PreferencesRow(builder, root);
        last_row = row;
        PreferencesLhsTextWidget(builder, row, "Install");
        auto const rhs = PreferencesRhsColumn(builder, row, k_small_gap);
        PreferencesRhsText(builder, rhs, "Install libraries and presets from a package file");
        if (!context.package_install_jobs.Full()) {
            auto const button_container =
                DoBox(builder,
                      {
                          .parent = rhs,
                          .layout {.size = {layout::k_hug_contents, layout::k_hug_contents}},
                      });
            if (TextButton(builder,
                           button_container,
                           {.text = "Install package",
                            .tooltip = "Install libraries and presets from a package file"_s})) {
                OpenFilePickerInstallPackage(context.file_picker_state, context.persistent_store);
            }
            if (auto const r = BoxRect(builder, button_container))
                builder.imgui.RegisterNamedRect("prefs-install.install-button"_s,
                                                builder.imgui.ViewportRectToWindowRect(*r));
        }
    }

    if (auto const r = BoxRect(builder, last_row))
        builder.imgui.RegisterNamedRect("prefs-install.last-row"_s,
                                        builder.imgui.ViewportRectToWindowRect(*r));
}

constexpr f32 k_settings_int_field_width = 30.0f;

static void
Setting(GuiBuilder& builder, PreferencesPanelContext& context, Box parent, prefs::Descriptor const& info) {
    builder.imgui.PushId(HashKey(info.key));
    DEFER { builder.imgui.PopId(); };

    switch (info.value_requirements.tag) {
        case prefs::ValueType::Int: {
            auto const& int_info = info.value_requirements.Get<prefs::Descriptor::IntRequirements>();
            if (auto const v = IntField(builder,
                                        parent,
                                        {
                                            .label = info.gui_label,
                                            .tooltip = info.long_description,
                                            .width = k_settings_int_field_width,
                                            .value = prefs::GetValue(context.prefs, info).value.Get<s64>(),
                                            .constrainer =
                                                [&int_info](s64 value) {
                                                    if (int_info.validator) int_info.validator(value);
                                                    return value;
                                                },
                                        })) {
                prefs::SetValue(context.prefs, info, *v);
            }
            break;
        }
        case prefs::ValueType::Bool: {
            auto const state = prefs::GetValue(context.prefs, info).value.Get<bool>();
            if (CheckboxButton(builder, parent, info.gui_label, state, info.long_description))
                prefs::SetValue(context.prefs, info, !state);
            break;
        }
        case prefs::ValueType::String: {
            Panic("not implemented");
            break;
        }
    }
}

constexpr s64 AlignTo(s64 value, s64 alignment) {
    s64 remainder = value % alignment;
    if (remainder == 0) return value;
    return value + (alignment - remainder);
}

static void GeneralPreferencesPanel(GuiBuilder& builder, PreferencesPanelContext& context) {
    auto const root = DoBox(builder,
                            {
                                .layout {
                                    .size = layout::k_fill_parent,
                                    .contents_padding = {.lrtb = k_default_spacing},
                                    .contents_gap = k_medium_gap,
                                    .contents_direction = layout::Direction::Column,
                                    .contents_align = layout::Alignment::Start,
                                },
                            });

    {
        auto const style_row = PreferencesRow(builder, root);

        PreferencesLhsTextWidget(builder, style_row, "UI");
        auto const options_rhs_column = PreferencesRhsColumn(builder, style_row, k_small_gap);

        for (auto const gui_setting : EnumIterator<GuiPreference>()) {
            auto const desc = SettingDescriptor(gui_setting);
            if (gui_setting == GuiPreference::WindowWidth) {
                auto const& int_info = desc.value_requirements.Get<prefs::Descriptor::IntRequirements>();
                auto const stored = prefs::GetValue(context.prefs, desc);
                auto const width_pixels =
                    stored.is_default ? (s64)GuiIo().in.window_size.width : stored.value.Get<s64>();
                if (auto const v =
                        IntField(builder,
                                 options_rhs_column,
                                 {
                                     .label = "Window size",
                                     .tooltip = desc.long_description,
                                     .width = k_settings_int_field_width,
                                     .value = width_pixels / k_window_width_step,
                                     .constrainer =
                                         [&int_info](s64 steps) {
                                             s64 pixels;
                                             if (__builtin_mul_overflow(steps, k_window_width_step, &pixels))
                                                 pixels = steps;
                                             if (int_info.validator) int_info.validator(pixels);
                                             return pixels / k_window_width_step;
                                         },
                                 })) {
                    prefs::SetValue(context.prefs, desc, *v * k_window_width_step);
                }
                continue;
            }
            Setting(builder, context, options_rhs_column, desc);
        }
    }

    {
        auto const default_preset_row = PreferencesRow(builder, root);

        PreferencesLhsTextWidget(builder, default_preset_row, "Default Preset");

        auto const rhs = DoBox(builder,
                               {
                                   .parent = default_preset_row,
                                   .layout {
                                       .size = {layout::k_fill_parent, layout::k_hug_contents},
                                       .contents_gap = k_small_gap,
                                       .contents_direction = layout::Direction::Column,
                                       .contents_cross_axis_align = layout::CrossAxisAlign::Start,
                                   },
                               });

        auto const default_preset = ResolveDefaultPreset(context.prefs);

        auto const name_row = DoBox(builder,
                                    {
                                        .parent = rhs,
                                        .layout {
                                            .size = {layout::k_fill_parent, layout::k_hug_contents},
                                            .contents_gap = k_small_gap,
                                            .contents_direction = layout::Direction::Row,
                                            .contents_cross_axis_align = layout::CrossAxisAlign::Middle,
                                        },
                                    });

        DoBox(builder,
              {
                  .parent = name_row,
                  .text = default_preset ? path::FilenameWithoutExtension(default_preset->path) : "None"_s,
                  .font = FontType::Body,
                  .text_overflow = TextOverflowType::ShowDotsOnRight,
                  .layout {
                      .size = {layout::k_fill_parent, k_font_body_size},
                  },
                  .value_popup =
                      default_preset ? TooltipString(default_preset->path) : TooltipString(k_nullopt),
                  .tooltip = DefaultPresetDescriptor().long_description,
              });

        if (default_preset) {
            if (DoBox(builder,
                      {
                          .parent = name_row,
                          .text = ICON_FA_TRASH,
                          .text_sizing = TextSizing::Hug,
                          .font = FontType::Icons,
                          .font_size = k_font_icons_size * 0.8f,
                          .text_colours = Col {.c = Col::Subtext0},
                          .background_fill_auto_hot_active_overlay = true,
                          .corner_rounding = k_corner_rounding,
                          .tooltip = "Clear the default preset"_s,
                          .button_behaviour = imgui::ButtonConfig {},
                          .extra_margin_for_mouse_events = 2,
                      })
                    .button_fired) {
                ClearDefaultPreset(context.prefs);
            }

            if (!default_preset->is_user_set)
                PreferencesRhsText(builder, rhs, "Suggested by an installed preset bank"_s);
        }

        // Setting the default to a preset you're not currently playing is done from the preset browser's
        // right-click menu; this covers the other case.
        auto const current_is_default = default_preset && default_preset->is_user_set &&
                                        path::Equal(default_preset->path, context.current_preset_path);
        if (TextButton(builder,
                       rhs,
                       {
                           .text = "Use Current Preset",
                           .tooltip = !context.current_preset_path.size
                                          ? "Load a preset to be able to make it the default"_s
                                      : current_is_default ? "The current preset is already the default"_s
                                                           : "Make the currently loaded preset the default"_s,
                           .disabled = !context.current_preset_path.size || current_is_default,
                       })) {
            SetDefaultPreset(context.prefs, context.current_preset_path);
        }
    }

    {
        auto const misc_row = PreferencesRow(builder, root);

        PreferencesLhsTextWidget(builder, misc_row, "General");
        auto const options_rhs_column = PreferencesRhsColumn(builder, misc_row, k_small_gap);

        Setting(builder, context, options_rhs_column, IsOnlineReportingDisabledDescriptor());

        for (auto const autosave_setting : EnumIterator<AutosaveSetting>())
            Setting(builder, context, options_rhs_column, SettingDescriptor(autosave_setting));

        Setting(builder, context, options_rhs_column, check_for_update::CheckAllowedPrefDescriptor());
        Setting(builder, context, options_rhs_column, check_for_update::CheckBetaPrefDescriptor());
        if (k_num_experimental_parameters)
            Setting(builder, context, options_rhs_column, ExperimentalParamsPreferenceDescriptor());
        Setting(builder, context, options_rhs_column, AbbreviatedParamNamesPreferenceDescriptor());
    }
}

static void DeviceSelectionMenu(GuiBuilder& builder, PreferencesPanelContext& context, HostDeviceType type) {
    auto const host = context.standalone_host;
    auto const root = DoBox(builder,
                            {
                                .layout {
                                    .size = layout::k_hug_contents,
                                    .contents_direction = layout::Direction::Column,
                                    .contents_align = layout::Alignment::Start,
                                },
                            });

    HostDeviceInfo current {};
    if (host->current_device) host->current_device(host, type, &current);

    String const default_label = type == HostDeviceType::AudioBackend ? "Auto"_s : "System default"_s;
    if (MenuItem(builder, root, {.text = default_label, .is_selected = current.is_default}).button_fired) {
        if (host->set_device) host->set_device(host, type, {});
    }

    auto const count = host->num_devices ? host->num_devices(host, type) : 0;
    for (auto const index : Range(count)) {
        HostDeviceInfo info {};
        if (!host->device_info || !host->device_info(host, type, index, &info)) continue;
        if (MenuItem(builder,
                     root,
                     {
                         .text = info.name,
                         .subtext = info.is_default ? "System default"_s : String {},
                         .is_selected = !current.is_default && info.id == current.id,
                     },
                     info.id)
                .button_fired) {
            if (host->set_device) host->set_device(host, type, info.id);
        }
    }
}

static void DevicesPreferencesPanel(GuiBuilder& builder, PreferencesPanelContext& context) {
    auto const host = context.standalone_host;
    if (!host) return;
    auto const root = DoBox(builder,
                            {
                                .layout {
                                    .size = layout::k_fill_parent,
                                    .contents_padding = {.lrtb = k_default_spacing},
                                    .contents_gap = k_medium_gap,
                                    .contents_direction = layout::Direction::Column,
                                    .contents_align = layout::Alignment::Start,
                                },
                            });

    struct DeviceRow {
        HostDeviceType type;
        String label;
    };
    for (auto const& device_row : Array {
             DeviceRow {HostDeviceType::AudioBackend, "Audio backend"},
             DeviceRow {HostDeviceType::AudioOutput, "Audio output"},
         }) {
        builder.imgui.PushId((u64)device_row.type);
        DEFER { builder.imgui.PopId(); };

        auto const row = PreferencesRow(builder, root);
        PreferencesLhsTextWidget(builder, row, device_row.label);
        auto const rhs = PreferencesRhsColumn(builder, row, k_small_gap);

        HostDeviceInfo current {};
        if (host->current_device) host->current_device(host, device_row.type, &current);
        String const menu_text =
            !current.is_default
                ? current.name
                : (device_row.type == HostDeviceType::AudioBackend ? "Auto"_s : "System default"_s);

        auto const popup_id = builder.imgui.MakeId(99);
        auto const btn = MenuOpenButton(builder,
                                        rhs,
                                        {
                                            .text = menu_text,
                                            .tooltip = "Select device"_s,
                                            .width = layout::k_fill_parent,
                                        });
        if (btn.button_fired) builder.imgui.OpenPopupMenu(popup_id, btn.imgui_id);

        if (builder.imgui.IsPopupMenuOpen(popup_id))
            DoBoxViewport(
                builder,
                {
                    .run = [type = device_row.type,
                            &context](GuiBuilder& builder) { DeviceSelectionMenu(builder, context, type); },
                    .bounds = btn,
                    .imgui_id = popup_id,
                    .viewport_config = k_default_popup_menu_viewport,
                });

        if (host->device_has_error && host->device_has_error(host, device_row.type))
            PreferencesRhsText(builder, rhs, "Device unavailable"_s);
    }

    {
        auto const row = PreferencesRow(builder, root);
        PreferencesLhsTextWidget(builder, row, "MIDI inputs");
        auto const rhs = PreferencesRhsColumn(builder, row, k_small_gap);

        auto const count = host->num_devices ? host->num_devices(host, HostDeviceType::MidiInput) : 0;
        for (auto const index : Range(count)) {
            HostDeviceInfo info {};
            if (!host->device_info || !host->device_info(host, HostDeviceType::MidiInput, index, &info))
                continue;
            builder.imgui.PushId(info.id);
            DEFER { builder.imgui.PopId(); };

            auto const input_row = DoBox(builder,
                                         {
                                             .parent = rhs,
                                             .layout {
                                                 .size = layout::k_hug_contents,
                                                 .contents_gap = k_medium_gap,
                                                 .contents_direction = layout::Direction::Row,
                                                 .contents_cross_axis_align = layout::CrossAxisAlign::Middle,
                                             },
                                         });
            if (CheckboxButton(builder,
                               input_row,
                               info.name,
                               info.is_enabled,
                               "Receive MIDI from this input"_s))
                if (host->set_midi_input_enabled)
                    host->set_midi_input_enabled(host, info.id, !info.is_enabled);

            String status_text {};
            switch (info.status) {
                case HostDeviceStatus::Ok:
                    status_text = info.is_default ? "System default"_s : String {};
                    break;
                case HostDeviceStatus::NotConnected: status_text = "Not connected"_s; break;
                case HostDeviceStatus::Unavailable: status_text = "Unavailable"_s; break;
            }
            if (status_text.size) PreferencesRhsText(builder, input_row, status_text);
        }

        if (host->device_has_error && host->device_has_error(host, HostDeviceType::MidiInput))
            PreferencesRhsText(builder, rhs, "MIDI unavailable"_s);
        else if (!count)
            PreferencesRhsText(builder, rhs, "No MIDI inputs found"_s);
    }

    if (TextButton(builder, root, {.text = "Refresh devices", .tooltip = "Rescan for connected devices"_s}))
        if (host->refresh_devices) host->refresh_devices(host);

    if (host->get_tempo && host->set_tempo) {
        auto const row = PreferencesRow(builder, root);
        PreferencesLhsTextWidget(builder, row, "Tempo");
        auto const rhs = PreferencesRhsColumn(builder, row, k_small_gap);
        if (auto const v = IntField(builder,
                                    rhs,
                                    {
                                        .label = "BPM"_s,
                                        .tooltip = "Tempo in beats per minute"_s,
                                        .width = k_settings_int_field_width,
                                        .value = (s64)host->get_tempo(host),
                                        .constrainer = [](s64 value) { return Clamp<s64>(value, 20, 999); },
                                    })) {
            host->set_tempo(host, (f64)*v);
        }
    }
}

static void
PreferencesPanel(GuiBuilder& builder, PreferencesPanelContext& context, PreferencesPanelState& state) {
    bool const show_devices = context.standalone_host && context.standalone_host->num_devices;
    if (state.tab == PreferencesPanelState::Tab::Devices && !show_devices)
        state.tab = PreferencesPanelState::Tab::General;

    BoundedArray<ModalTabConfig, ToInt(PreferencesPanelState::Tab::Count)> tabs {};
    for (auto const tab : EnumIterator<PreferencesPanelState::Tab>()) {
        ModalTabConfig cfg {};
        switch (tab) {
            case PreferencesPanelState::Tab::General:
                cfg = {.icon = ICON_FA_SLIDERS, .text = "General"};
                break;
            case PreferencesPanelState::Tab::Folders:
                cfg = {.icon = ICON_FA_FOLDER_OPEN, .text = "Folders"};
                break;
            case PreferencesPanelState::Tab::Packages:
                cfg = {.icon = ICON_FA_BOX_OPEN, .text = "Packages"};
                break;
            case PreferencesPanelState::Tab::Devices:
                if (!show_devices) continue;
                cfg = {.icon = ICON_FA_HEADPHONES, .text = "Devices"};
                break;
            case PreferencesPanelState::Tab::Count: continue;
        }
        cfg.index = ToInt(tab);
        Append(tabs, cfg);
    }

    auto const root = DoModal(builder,
                              {
                                  .title = "Preferences"_s,
                                  .tabs = tabs,
                                  .current_tab_index = ToIntRef(state.tab),
                              });

    using TabPanelFunction = void (*)(GuiBuilder&, PreferencesPanelContext&);
    DoBoxViewport(builder,
                  {
                      .run = ({
                          TabPanelFunction f {};
                          switch (state.tab) {
                              case PreferencesPanelState::Tab::General: f = GeneralPreferencesPanel; break;
                              case PreferencesPanelState::Tab::Folders: f = FolderPreferencesPanel; break;
                              case PreferencesPanelState::Tab::Packages: f = PackagesPreferencesPanel; break;
                              case PreferencesPanelState::Tab::Devices: f = DevicesPreferencesPanel; break;
                              case PreferencesPanelState::Tab::Count: PanicIfReached();
                          }
                          [f, &context](GuiBuilder& builder) { f(builder, context); };
                      }),
                      .bounds = DoBox(builder,
                                      {
                                          .parent = root,
                                          .layout {
                                              .size = {layout::k_fill_parent, layout::k_fill_parent},
                                          },
                                      }),
                      .imgui_id = builder.imgui.MakeId((u64)state.tab + 999999),
                      .viewport_config = k_default_modal_subviewport,
                  });
}

void DoPreferencesPanel(GuiBuilder& builder, PreferencesPanelContext& context, PreferencesPanelState& state) {
    ASSERT(builder.imgui.CurrentVpWidth() > 0);

    if (IsScreenshotRequest("install-packages"_s)) {
        if (!builder.imgui.IsModalOpen(state.k_panel_id)) builder.imgui.OpenModalViewport(state.k_panel_id);
        state.tab = PreferencesPanelState::Tab::Packages;
    } else if (IsScreenshotRequest("folders"_s)) {
        if (!builder.imgui.IsModalOpen(state.k_panel_id)) builder.imgui.OpenModalViewport(state.k_panel_id);
        state.tab = PreferencesPanelState::Tab::Folders;
    }

    if (!builder.imgui.IsModalOpen(state.k_panel_id)) return;

    bool init = false;
    if (!context.presets) {
        context.presets = BeginReadFolders(context.presets_server, builder.arena);
        init = true;
    }
    DEFER {
        if (init) EndReadFolders(context.presets_server, context.presets->handle);
    };

    auto const modal_bounds = CentredModalRect(f32x2 {625, 443});
    builder.imgui.RegisterNamedRect("prefs-panel.modal"_s,
                                    builder.imgui.ViewportRectToWindowRect(modal_bounds));
    DoBoxViewport(
        builder,
        {
            .run = [&context, &state](GuiBuilder& builder) { PreferencesPanel(builder, context, state); },
            .bounds = modal_bounds,
            .imgui_id = state.k_panel_id,
            .viewport_config = k_default_modal_viewport,
        });
}

constexpr u64 k_tab_id = HashFnv1a("prefs_panel.tab");

GuiSubsystem<PreferencesPanelState> const g_prefs_panel_subsystem {
    .encode =
        [](PreferencesPanelState const& s, imgui::Context&, persistent_store::StoreTable& out, Arena& arena) {
            persistent_store::AddValue(out, arena, k_tab_id, s.tab);
        },
    .decode =
        [](PreferencesPanelState& s, imgui::Context&, persistent_store::StoreTable const& store) {
            persistent_store::ReadEnum(store, k_tab_id, s.tab);
        },
};
