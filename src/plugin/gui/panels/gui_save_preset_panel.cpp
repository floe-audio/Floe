// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/panels/gui_save_preset_panel.hpp"

#include "base/os/filesystem.hpp"

#include "shared/sample_library/tags.hpp"

#include "engine/engine.hpp"
#include "gui/core/gui_file_picker.hpp"
#include "gui/core/gui_screenshot.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_modal.hpp"
#include "gui/overlays/gui_confirmation_dialog.hpp"
#include "servers/preset_server.hpp"

void OnEngineStateChange(SavePresetPanelState& state, Engine const& engine) {
    if (state.last_synced_engine_metadata != engine.state_metadata) {
        state.last_synced_engine_metadata = engine.state_metadata;
        state.metadata = engine.state_metadata;
        state.scroll_to_start = true;
    }
    state.pinned_path_needs_check = true;
}

static prefs::Descriptor RememberedAuthorPrefsDescriptor() {
    prefs::Descriptor const desc {
        .key = "preset-author"_s,
        .value_requirements =
            prefs::Descriptor::StringRequirements {
                .validator =
                    [](String& value) {
                        if (value.size > k_max_preset_author_size) return false;
                        if (!IsValidUtf8(value)) return false;
                        return true;
                    },
            },
        .default_value = "Unknown"_s,
    };
    return desc;
}

bool DoTagsGui(GuiBuilder& builder, TagsBitset& tags, Box const& root) {
    auto& selected_tags = tags;

    bool result = false;

    for (auto const category : EnumIterator<TagCategory>()) {
        if (category == TagCategory::ReverbType) continue;

        auto const category_box = DoBox(builder,
                                        root,
                                        {
                                            .id_extra = (u64)category,
                                            .size = {k_fill, k_hug},
                                            .gap = k_default_spacing / 3,
                                            .direction = Direction::Column,
                                            .cross_align = CrossAlign::Start,
                                        });

        auto const info = Tags(category);

        {

            auto const heading_box = DoBox(builder,
                                           category_box,
                                           {
                                               .size = {k_fill, k_hug},
                                               .gap = k_default_spacing / 3,
                                               .direction = Direction::Row,
                                               .cross_align = CrossAlign::Middle,
                                           });
            DoBox(builder,
                  heading_box,
                  {
                      .text = info.font_awesome_icon,
                      .font = FontType::Icons,
                  });

            DoBox(builder,
                  heading_box,
                  {
                      .text = FormatInline<k_max_tag_size + 3>("{}:", info.name),
                      .font = FontType::Body,
                      .line_break = true,
                  });
        }

        auto const tags_list = DoBox(builder,
                                     category_box,
                                     {
                                         .size = {k_fill, k_hug},
                                         .gap = k_default_spacing / 2.5f,
                                         .direction = Direction::Row,
                                         .wrap_children = true,
                                         .cross_align = CrossAlign::Start,
                                     });

        bool category_disallow_more_selection = ShouldGreyOutTagCategory(category, selected_tags);

        for (auto const& tag : info.tags) {
            auto const tag_info = GetTagInfo(tag);
            auto const is_selected = selected_tags.Get(ToInt(tag));

            bool grey_out = category_disallow_more_selection;
            if (is_selected) grey_out = false;

            auto const button = DoBox(
                builder,
                tags_list,
                BoxConfig {
                    .id_extra = (u64)tag,
                    .text = tag_info.name,
                    .font = FontType::Body,
                    .text_colour = Col {.c = grey_out ? Col::Overlay2 : Col::Text},
                    .fill = Col {.c = is_selected ? Col::Highlight : Col::Background1},
                    .radius = k_corner_rounding,
                    .rounded_corners = 0b1100,
                    .button = true,
                    .highlight = true,
                    .tooltip = tag_info.description.size ? TooltipString(tag_info.description) : k_nullopt,
                });

            if (button.button_fired) {
                result = true;
                selected_tags.SetToValue(ToInt(tag), !is_selected);
            }
        }
    }

    return result;
}

static void CommitMetadataToEngine(Engine& engine, SavePresetPanelState const& state) {
    if (engine.state_metadata == state.metadata) return;
    engine.state_metadata = state.metadata;
    RecordUndoableStep(engine, "Edit preset metadata"_s);
}

// The pinned preset's file can be renamed or moved while it's loaded, by this instance or another one.
static void ResolvePinnedPresetPath(Engine& engine, SavePresetPanelState& state, Arena& arena) {
    auto& pinned = engine.pinned_snapshot;
    if (!state.pinned_path_needs_check && !pinned.preset_path_needs_lookup) return;

    auto& preset_server = engine.shared_engine_systems.preset_server;
    auto const preset_uuid = pinned.state.extras.preset_uuid;
    auto const found = preset_uuid
                           ? FindPresetMatchingUuid(preset_server, preset_uuid, arena, pinned.preset_path)
                           : Optional<String> {};
    if (!found && AreFoldersScanning(preset_server)) return;

    state.pinned_path_needs_check = false;
    pinned.preset_path_needs_lookup = false;

    if (!found || path::Equal(*found, pinned.preset_path)) return;
    // A file that's still where it was hasn't moved: the one that was found is a copy of it.
    if (pinned.preset_path.size && GetFileType(pinned.preset_path).HasValue()) return;
    SetPinnedPresetPath(engine, *found);
}

constexpr u64 k_save_destination_store_id = HashFnv1a("save_preset.destination");

void SetSaveDestination(SavePresetPanelState& state,
                        persistent_store::Store& store,
                        SaveDestination destination) {
    state.destination = destination;
    state.destination_is_provisional = false;
    persistent_store::RemoveValue(store, k_save_destination_store_id, k_nullopt);
    persistent_store::AddValue(store, k_save_destination_store_id, ToInt(destination));
}

static SaveDestination RememberedSaveDestination(persistent_store::Store& store) {
    switch (persistent_store::GetValueAs<u8>(store, k_save_destination_store_id).ValueOr(0)) {
        case ToInt(SaveDestination::Source): return SaveDestination::Source;
        case ToInt(SaveDestination::Other): return SaveDestination::Other;
        default: return SaveDestination::User;
    }
}

struct SaveFolders {
    String user;
    Optional<String> source; // Not set if it's the same as the user folder.
    Optional<String> other; // Not set if it's the same as either of the others.
};

static SaveFolders GetSaveFolders(SavePresetPanelContext& context, Arena& arena) {
    SaveFolders folders {
        .user =
            path::Join(arena,
                       Array {context.paths.always_scanned_folder[ToInt(ScanFolderType::Presets)], "User"_s}),
    };

    if (auto const dir = path::Directory(context.engine.pinned_snapshot.preset_path);
        dir && !path::Equal(*dir, folders.user))
        folders.source = arena.Clone(*dir);

    if (auto const chosen =
            ChosenSavePresetFolder(context.engine.shared_engine_systems.persistent_store, arena);
        chosen && !path::Equal(*chosen, folders.user) &&
        !(folders.source && path::Equal(*chosen, *folders.source)))
        folders.other = chosen;

    return folders;
}

static String FolderFor(SaveFolders const& folders, SaveDestination destination) {
    switch (destination) {
        case SaveDestination::User: return folders.user;
        case SaveDestination::Source: return folders.source.ValueOr(folders.user);
        case SaveDestination::Other: return folders.other.ValueOr(folders.user);
    }
    PanicIfReached();
}

static SaveDestination
DefaultSaveDestination(SavePresetPanelContext& context, SaveFolders const& folders, Arena& arena) {
    auto& systems = context.engine.shared_engine_systems;
    auto const remembered = RememberedSaveDestination(systems.persistent_store);

    if (String const pinned_path = context.engine.pinned_snapshot.preset_path; pinned_path.size) {
        auto const read = BeginReadFolders(systems.preset_server, arena);
        DEFER { EndReadFolders(systems.preset_server, read.handle); };
        auto const preset = FindPresetByPath(read.snapshot, pinned_path);
        // A preset in a factory bank is only replaced if that's what was last asked for.
        auto const is_factory = preset && IsInsideFactoryPresetBank(read.snapshot, preset->listing.node);
        if (!is_factory) return folders.source ? SaveDestination::Source : SaveDestination::User;
        if (remembered == SaveDestination::Source) return SaveDestination::Source;
    }

    if (remembered == SaveDestination::Other && folders.other) return SaveDestination::Other;
    return SaveDestination::User;
}

static void SyncWithPinnedPreset(SavePresetPanelContext& context,
                                 SavePresetPanelState& state,
                                 SaveFolders const& folders,
                                 bool force,
                                 Arena& arena) {
    auto const& engine = context.engine;

    auto const pinned_name =
        PinnedPresetState(engine) ? (String)engine.pinned_snapshot.state.extras.display_name : String {};
    if (force || pinned_name != (String)state.synced_pinned_name) {
        AssignTruncating(state.synced_pinned_name, pinned_name);
        AssignTruncating(state.name, pinned_name);
        state.name_error = k_nullopt;
    }

    // Whether a preset is part of a factory bank isn't known until its folder has been scanned.
    auto const scanning = AreFoldersScanning(engine.shared_engine_systems.preset_server);
    String const pinned_path = engine.pinned_snapshot.preset_path;
    if (force || pinned_path != (String)state.synced_pinned_path ||
        (state.destination_is_provisional && !scanning)) {
        state.synced_pinned_path = OwnedString::Clone(pinned_path);
        state.destination = DefaultSaveDestination(context, folders, arena);
        state.destination_is_provisional = scanning;
    }

    if (state.destination == SaveDestination::Source && !folders.source)
        state.destination = SaveDestination::User;
    if (state.destination == SaveDestination::Other && !folders.other)
        state.destination = SaveDestination::User;
}

// A folder that Floe scans is named by where it is inside the scanned folder, as the browser does. Any other
// folder just has its own name.
static String FriendlyFolderName(SavePresetPanelContext& context, String folder, Arena& arena) {
    auto const name_inside = [&](String scan_folder, bool include_scan_folder_name) -> Optional<String> {
        if (path::Equal(folder, scan_folder)) return path::Filename(scan_folder);
        if (!path::IsWithinDirectory(folder, scan_folder)) return k_nullopt;

        BoundedArray<String, 20> parts;
        if (include_scan_folder_name) Append(parts, path::Filename(scan_folder));
        auto remaining = folder.SubSpan(scan_folder.size + 1);
        while (remaining.size && parts.size != parts.Capacity()) {
            usize part_size = 0;
            while (part_size != remaining.size && !path::IsDirectorySeparator(remaining[part_size]))
                ++part_size;
            if (part_size) Append(parts, remaining.SubSpan(0, part_size));
            remaining = remaining.SubSpan(Min(part_size + 1, remaining.size));
        }
        return (String)FormatJoin(arena, parts, " › "_s);
    };

    if (auto const name =
            name_inside(context.paths.always_scanned_folder[ToInt(ScanFolderType::Presets)], false))
        return *name;
    for (auto const extra_folder : ExtraScanFolders(context.paths, context.prefs, ScanFolderType::Presets))
        if (auto const name = name_inside(extra_folder, true)) return *name;
    return path::Filename(folder);
}

static String SaveName(SavePresetPanelState const& state) { return WhitespaceStripped((String)state.name); }

static void
SavePresetPanel(GuiBuilder& builder, SavePresetPanelContext& context, SavePresetPanelState& state) {
    auto const root = DoBox(builder,
                            {
                                .size = k_fill,
                                .padding = {.lrtb = k_default_spacing},
                                .gap = k_default_spacing,
                                .direction = Direction::Column,
                                .cross_align = CrossAlign::Start,
                            });

    DoBox(builder,
          root,
          {
              .text = "Save the current state of Floe as a preset."_s,
              .font = FontType::Body,
              .text_overflow = TextOverflow::Wrap,
              .size = {k_fill, k_hug},
          });

    auto const labelled_row = [&](Box parent, String label, CrossAlign cross_align = CrossAlign::Middle) {
        auto const row = DoBox(builder,
                               parent,
                               {
                                   .id_extra = Hash(label),
                                   .size = {k_fill, k_hug},
                                   .gap = k_default_spacing / 3,
                                   .direction = Direction::Row,
                                   .cross_align = cross_align,
                               });
        DoBox(builder,
              row,
              {
                  .text = label,
                  .font = FontType::Body,
                  .size = {55, k_font_body_size},
              });
        return row;
    };

    {
        auto const destination = DoBox(builder,
                                       root,
                                       {
                                           .size = {k_fill, k_hug},
                                           .gap = k_default_spacing / 2,
                                           .direction = Direction::Column,
                                           .cross_align = CrossAlign::Start,
                                       });

        {
            auto const name_row = labelled_row(destination, "Name:"_s);
            auto const input = TextInput(builder,
                                         name_row,
                                         {
                                             .text = state.name,
                                             .size = f32x2 {300, k_font_body_size * 1.3f},
                                         });
            if (state.focus_name_input && builder.IsInputAndRenderPass()) {
                builder.imgui.SetTextInputFocus(input.box.imgui_id, state.name, false);
                builder.imgui.TextInputSelectAll();
                state.focus_name_input = false;
            }
            if (input.result) {
                if (input.result->buffer_changed) {
                    AssignTruncating(state.name, input.result->text);
                    state.name_error = k_nullopt;
                }
                if (input.result->enter_pressed) state.save_requested = true;
            }
        }

        if (state.name_error)
            DoBox(builder,
                  destination,
                  {
                      .text = PresetNameErrorString(*state.name_error),
                      .font = FontType::BodyItalic,
                      .text_colour = Col {.c = Col::Red},
                  });

        {
            auto& store = context.engine.shared_engine_systems.persistent_store;
            auto const folders = GetSaveFolders(context, builder.arena);

            auto const save_to_row = labelled_row(destination, "Save to:"_s, CrossAlign::Start);
            auto const options = DoBox(builder,
                                       save_to_row,
                                       {
                                           .size = {k_fill, k_hug},
                                           .gap = k_default_spacing / 3,
                                           .direction = Direction::Column,
                                           .cross_align = CrossAlign::Start,
                                       });

            struct RadioOptions {
                Box parent;
                SaveDestination destination;
                String text;
                String hint {};
                TooltipString tooltip = k_nullopt;
            };
            auto const radio = [&](RadioOptions const& radio_options) {
                auto const selected = state.destination == radio_options.destination;
                auto const button = DoBox(builder,
                                          radio_options.parent,
                                          {
                                              .id_extra = (u64)radio_options.destination,
                                              .gap = k_medium_gap,
                                              .direction = Direction::Row,
                                              .button = true,
                                              .tooltip = radio_options.tooltip,
                                          });
                DoBox(builder,
                      button,
                      {
                          .text = selected ? ICON_FA_CIRCLE : ""_s,
                          .font = FontType::Icons,
                          .font_size = k_font_icons_size * 0.45f,
                          .text_colour = Col {.c = Col::Highlight950},
                          .text_justify = TextJustification::Centred,
                          .size = k_icon_button_size,
                          .fill = Col {.c = selected ? Col::Highlight400 : Col::Background1},
                          .radius = k_icon_button_size / 2,
                          .control_surface = selected ? ControlSurface::Normal : ControlSurface::Inset,
                          .highlight = true,
                      });
                DoBox(builder,
                      button,
                      {
                          .text = radio_options.text,
                          .text_colour = Col {.c = Col::Text},
                      });
                if (radio_options.hint.size)
                    DoBox(builder,
                          button,
                          {
                              .text = radio_options.hint,
                              .font = FontType::BodyItalic,
                              .text_colour = Col {.c = Col::Subtext0},
                          });
                return (bool)button.button_fired;
            };

            if (radio({
                    .parent = options,
                    .destination = SaveDestination::User,
                    .text = "User presets"_s,
                }))
                SetSaveDestination(state, store, SaveDestination::User);

            if (folders.source && radio({
                                      .parent = options,
                                      .destination = SaveDestination::Source,
                                      .text = FriendlyFolderName(context, *folders.source, builder.arena),
                                      .hint = "where this preset came from"_s,
                                  }))
                SetSaveDestination(state, store, SaveDestination::Source);

            {
                auto const other_row = DoBox(builder,
                                             options,
                                             {
                                                 .gap = k_medium_gap,
                                                 .direction = Direction::Row,
                                                 .cross_align = CrossAlign::Middle,
                                             });
                auto const choose_folder = [&]() {
                    OpenFilePickerSavePresetFolder(context.file_picker_state,
                                                   folders.other.ValueOr(folders.user));
                };
                if (radio({
                        .parent = other_row,
                        .destination = SaveDestination::Other,
                        .text =
                            folders.other
                                ? (String)Format(builder.arena,
                                                 "Other: {}",
                                                 FriendlyFolderName(context, *folders.other, builder.arena))
                                : "Other…"_s,
                        .tooltip = folders.other ? TooltipString {*folders.other} : k_nullopt,
                    })) {
                    if (folders.other)
                        SetSaveDestination(state, store, SaveDestination::Other);
                    else
                        choose_folder();
                }
                if (folders.other &&
                    TextButton(builder,
                               other_row,
                               {.text = "Change…"_s, .tooltip = "Choose a different folder"_s}))
                    choose_folder();
            }
        }
    }

    {
        auto const author_box = labelled_row(root, "Author:"_s);

        if (auto const input = TextInput(builder,
                                         author_box,
                                         {
                                             .text = state.metadata.author,
                                             .tooltip = "Creator of this preset"_s,
                                             .size = f32x2 {200, k_font_body_size * 1.3f},
                                         });
            input.result && input.result->buffer_changed) {
            ASSERT(input.result->text.size < 10000);
            AssignTruncating(state.metadata.author, input.result->text);
        }

        if (IconButton(builder,
                       author_box,
                       ICON_FA_FLOPPY_DISK,
                       "Remember this author"_s,
                       k_font_body_size,
                       k_font_body_size)
                .button_fired) {
            prefs::SetValue(context.prefs, RememberedAuthorPrefsDescriptor(), (String)state.metadata.author);
        }

        if (auto const remembered_name = prefs::GetValue(context.prefs, RememberedAuthorPrefsDescriptor());
            !remembered_name.is_default) {
            if (IconButton(builder,
                           author_box,
                           ICON_FA_FILE_IMPORT,
                           Format(builder.arena, "Use saved author: {}"_s, remembered_name.value),
                           k_font_body_size,
                           k_font_body_size)
                    .button_fired) {
                AssignTruncating(state.metadata.author, remembered_name.value.Get<String>());
            }
        }
    }

    {
        auto const container = DoBox(builder,
                                     root,
                                     {
                                         .size = {k_fill, k_hug},
                                         .gap = k_default_spacing / 3,
                                         .direction = Direction::Column,
                                         .cross_align = CrossAlign::Start,
                                     });
        DoBox(builder,
              container,
              {
                  .text = "Description:"_s,
                  .font = FontType::Body,
              });

        if (auto const description_field = TextInput(builder,
                                                     container,
                                                     {
                                                         .text = state.metadata.description,
                                                         .size = f32x2 {k_fill, 80},
                                                         .multiline = true,
                                                     });
            description_field.result && description_field.result->buffer_changed)
            AssignTruncating(state.metadata.description, description_field.result->text);
    }

    auto const tags_container = DoBox(builder,
                                      root,
                                      {
                                          .size = {k_fill, k_hug},
                                          .gap = k_default_spacing,
                                          .direction = Direction::Column,
                                          .cross_align = CrossAlign::Start,
                                          .name = "save-preset.tags"_s,
                                      });
    DoTagsGui(builder, state.metadata.tags, tags_container);
}

constexpr u32 k_save_panel_contents_imgui_id = (u32)SourceLocationHash();

void DoSavePresetPanel(GuiBuilder& builder, SavePresetPanelContext& context, SavePresetPanelState& state) {
    if (IsScreenshotRequest("save-preset"_s)) {
        if (!builder.imgui.IsModalOpen(state.k_panel_id)) builder.imgui.OpenModalViewport(state.k_panel_id);
    }

    if (!builder.imgui.IsModalOpen(state.k_panel_id)) {
        state.was_open = false;
        return;
    }

    auto const just_opened = !Exchange(state.was_open, true);
    if (just_opened) {
        StartScanningIfNeeded(context.engine.shared_engine_systems.preset_server);
        state.pinned_path_needs_check = true;
        state.focus_name_input = !IsScreenshotRequest("save-preset"_s);
        state.save_requested = false;
    }
    ResolvePinnedPresetPath(context.engine, state, builder.arena);
    SyncWithPinnedPreset(context, state, GetSaveFolders(context, builder.arena), just_opened, builder.arena);

    if (Exchange(state.scroll_to_start, false)) {
        if (auto w = builder.imgui.FindViewport(k_save_panel_contents_imgui_id))
            builder.imgui.SetYScroll(w, 0.0f);
    }

    DoBoxViewport(
        builder,
        {
            .run =
                [&context, &state](GuiBuilder& builder) {
                    auto const root = DoModalRootBox(builder, "save-preset-panel.modal"_s);

                    DoModalHeader(builder,
                                  {
                                      .parent = root,
                                      .title = "Save Preset",
                                      .modeless = &state.modeless,
                                  });

                    DoModalDivider(builder, root, {.horizontal = true});

                    DoBoxViewport(
                        builder,
                        {
                            .run = [&](GuiBuilder& builder) { SavePresetPanel(builder, context, state); },
                            .bounds = DoBox(builder,
                                            root,
                                            {
                                                .size = {k_fill, k_fill},
                                                .align = Align::Middle,
                                                .name = "save-preset.contents"_s,
                                            }),
                            .imgui_id = k_save_panel_contents_imgui_id,
                            .viewport_config = k_default_modal_subviewport,
                        });

                    DoModalDivider(builder, root, {.horizontal = true});

                    // bottom buttons
                    auto const button_container = DoBox(builder,
                                                        root,
                                                        {
                                                            .size = {k_fill, k_hug},
                                                            .padding = {.lrtb = k_default_spacing},
                                                            .gap = k_default_spacing,
                                                            .direction = Direction::Row,
                                                            .align = Align::End,
                                                        });

                    DoExperimentalModeIndicatorIfNeeded(builder, button_container, context.prefs);

                    if (TextButton(builder,
                                   button_container,
                                   {.text = "Cancel"_s, .tooltip = "Cancel and close"_s}))
                        builder.imgui.CloseTopModal();

                    auto const name = SaveName(state);
                    auto const folder = FolderFor(GetSaveFolders(context, builder.arena), state.destination);
                    auto const target_path = ({
                        auto const filename =
                            FormatJoin(builder.arena, Array {name, String {FLOE_PRESET_FILE_EXTENSION}});
                        (String) path::Join(builder.arena, Array {folder, (String)filename});
                    });
                    String const loaded_path = context.engine.pinned_snapshot.preset_path;
                    auto const overwrites_loaded_preset =
                        loaded_path.size && path::Equal(target_path, loaded_path);

                    if (TextButton(builder,
                                   button_container,
                                   {
                                       .text = overwrites_loaded_preset ? "Overwrite"_s : "Save"_s,
                                       .tooltip = overwrites_loaded_preset ? "Overwrite the existing preset"_s
                                                                           : "Save as a new preset"_s,
                                       .is_default = true,
                                   }))
                        state.save_requested = true;

                    if (builder.IsInputAndRenderPass() && Exchange(state.save_requested, false)) {
                        state.name_error = ValidatePresetName(name, k_max_preset_name_size, {});
                        if (!state.name_error) {
                            CommitMetadataToEngine(context.engine, state);
                            if (!overwrites_loaded_preset && GetFileType(target_path).HasValue()) {
                                auto& dialog = context.confirmation_dialog_state;
                                auto& arena = BeginConfirmationDialog(dialog);
                                dialog.title = "Replace Preset"_s;
                                dialog.body_text = Format(
                                    arena,
                                    "A preset named '{}' already exists in this folder. Do you want to replace it?",
                                    name);
                                dialog.callback = [&engine = context.engine,
                                                   &imgui = builder.imgui,
                                                   path = (String)arena.Clone(target_path),
                                                   close_panel =
                                                       !state.modeless](ConfirmationDialogResult result) {
                                    if (result != ConfirmationDialogResult::Ok) return;
                                    SaveCurrentStateToFile(engine, path);
                                    if (close_panel) imgui.CloseModal(SavePresetPanelState::k_panel_id);
                                };
                                builder.imgui.OpenModalViewport(dialog.k_id);
                            } else {
                                // The user folder doesn't exist until something is saved in it.
                                auto _ = CreateDirectory(folder, {.create_intermediate_directories = true});
                                SaveCurrentStateToFile(context.engine, target_path);
                                if (!state.modeless) builder.imgui.CloseTopModal();
                            }
                        }
                    }
                },
            .bounds = CentredModalRect(f32x2 {640, 600}),
            .imgui_id = state.k_panel_id,
            .viewport_config = ({
                auto cfg = k_default_modal_viewport;
                if (state.modeless) cfg.draw_background = DrawOverlayViewportBackground;
                cfg.exclusive_focus = !state.modeless;
                cfg.close_on_click_outside = !state.modeless;
                cfg.close_on_escape = !state.modeless;
                cfg;
            }),
        });
}
