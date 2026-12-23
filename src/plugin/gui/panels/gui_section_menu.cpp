// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_section_menu.hpp"

#include <IconsFontAwesome6.h>

#include "base/testing/test_framework.hpp"

#include "shared/app/engine_prefs.hpp"

#include "build_resources/embedded_files.h"
#include "engine/engine.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_modal.hpp"
#include "gui/elements/gui_param_elements.hpp"
#include "gui/elements/gui_popup_menu.hpp"

ErrorCodeOr<SectionPresetJobResult> DoSectionPresetJob(SectionPresetJob const& job) {
    switch (job.type) {
        case SectionPresetJob::Type::List:
            return SectionPresetJobResult {.names = TRY(ListSectionPresets(job.path, *job.arena))};
        case SectionPresetJob::Type::Load: {
            auto const data = TRY(ReadEntireFile(job.path, *job.arena));
            return SectionPresetJobResult {
                .loaded_state =
                    job.arena->New<StateSnapshot>(TRY(DecodeSectionPreset(data.ToByteSpan(), job.type_id))),
            };
        }
        case SectionPresetJob::Type::Save: {
            if (!job.overwrite && GetFileType(job.path).HasValue())
                return ErrorCode {FilesystemError::PathAlreadyExists};
            TRY(CreateDirectory(*path::Directory(job.path), {.create_intermediate_directories = true}));
            AllocatingWriter writer {*job.arena};
            TRY(EncodeSectionPreset(writer.writer,
                                    *job.state_to_save,
                                    job.type_id,
                                    job.write_experimental_params));
            TRY(WriteFile(job.path, writer.Written()));
            return SectionPresetJobResult {};
        }
        case SectionPresetJob::Type::Rename: {
            // Changing only the case of a name finds the file itself on a case-insensitive filesystem.
            if (!IsEqualToCaseInsensitiveAscii(job.path, job.new_path) &&
                GetFileType(job.new_path).HasValue())
                return ErrorCode {FilesystemError::PathAlreadyExists};
            TRY(Rename(job.path, job.new_path));
            return SectionPresetJobResult {};
        }
    }
    PanicIfReached();
}

static String PresetFolder(GuiState& g, SectionPresetType const& type, Arena& arena) {
    return path::Join(
        arena,
        Array {g.shared_engine_systems.paths.always_scanned_folder[ToInt(ScanFolderType::Presets)],
               "Section Presets"_s,
               type.folder_name});
}

static String PresetPath(GuiState& g, SectionPresetType const& type, String name, Arena& arena) {
    auto const filename = FormatJoin(arena, Array {name, String {FLOE_SECTION_PRESET_FILE_EXTENSION}});
    return path::Join(arena, Array {PresetFolder(g, type, arena), (String)filename});
}

static void SubmitListJob(GuiState& g, StateSnapshotSection const& section, SectionPresetType const& type) {
    auto& jobs = g.section_menu_state.jobs;
    auto& pending = NewRequest(jobs);
    pending.request = {
        .type = SectionPresetJob::Type::List,
        .section = section,
        .type_id = type.id,
        .path = PresetFolder(g, type, pending.arena),
        .arena = &pending.arena,
    };
    Submit(jobs, g.shared_engine_systems.thread_pool, pending);
}

static void
SubmitLoadJob(GuiState& g, StateSnapshotSection const& section, SectionPresetType const& type, String name) {
    auto& jobs = g.section_menu_state.jobs;
    auto& pending = NewRequest(jobs);
    pending.request = {
        .type = SectionPresetJob::Type::Load,
        .section = section,
        .type_id = type.id,
        .path = PresetPath(g, type, name, pending.arena),
        .arena = &pending.arena,
    };
    Submit(jobs, g.shared_engine_systems.thread_pool, pending);
}

static void SubmitSaveJob(GuiState& g,
                          StateSnapshotSection const& section,
                          SectionPresetType const& type,
                          String name,
                          bool overwrite) {
    auto& jobs = g.section_menu_state.jobs;
    auto& pending = NewRequest(jobs);
    auto state = SectionPresetState(CurrentStateSnapshot(g.engine), section);
    // Every preset file has its own identity.
    auto seed = RandomSeed();
    state.extras.preset_uuid = RandomU64(seed);
    pending.request = {
        .type = SectionPresetJob::Type::Save,
        .section = section,
        .type_id = type.id,
        .path = PresetPath(g, type, name, pending.arena),
        .state_to_save = pending.arena.New<StateSnapshot>(state),
        .overwrite = overwrite,
        .write_experimental_params = prefs::GetBool(g.prefs, ExperimentalParamsPreferenceDescriptor()),
        .arena = &pending.arena,
    };
    Submit(jobs, g.shared_engine_systems.thread_pool, pending);
}

static void SubmitRenameJob(GuiState& g,
                            StateSnapshotSection const& section,
                            SectionPresetType const& type,
                            String name,
                            String new_name) {
    auto& jobs = g.section_menu_state.jobs;
    auto& pending = NewRequest(jobs);
    pending.request = {
        .type = SectionPresetJob::Type::Rename,
        .section = section,
        .type_id = type.id,
        .path = PresetPath(g, type, name, pending.arena),
        .new_path = PresetPath(g, type, new_name, pending.arena),
        .arena = &pending.arena,
    };
    Submit(jobs, g.shared_engine_systems.thread_pool, pending);
}

static void ApplySectionPreset(GuiState& g, StateSnapshotSection const& section, StateSnapshot const& state) {
    ApplySectionOfState(g.engine,
                        state,
                        StoredSectionFor(section),
                        section,
                        {.undo_name = "Load section preset"_s});
}

static void SetPresetNames(SectionMenuState& state, Span<String const> names) {
    state.preset_names = k_nullopt;
    state.names_arena.Reset();
    state.preset_names = state.names_arena.CloneEach(names);
}

void CollectSectionPresetJobs(GuiState& g) {
    ASSERT(g_is_logical_main_thread);
    auto& state = g.section_menu_state;
    while (auto completed = TryCollect(state.jobs, g.shared_engine_systems.thread_pool)) {
        auto const& job = completed->request;
        auto const error_id = HashMultiple(Array {"section-preset"_s, job.path});

        if (completed->result.HasError()) {
            if (job.type == SectionPresetJob::Type::List && state.section == job.section)
                state.preset_names = Span<String> {};
            if (auto err = g.engine.error_notifications.BeginWriteError(error_id)) {
                DEFER { g.engine.error_notifications.EndWriteError(*err); };
                auto const title = ({
                    String t {};
                    switch (job.type) {
                        case SectionPresetJob::Type::List: t = "Failed to read presets folder"_s; break;
                        case SectionPresetJob::Type::Load: t = "Failed to load preset"_s; break;
                        case SectionPresetJob::Type::Save: t = "Failed to save preset"_s; break;
                        case SectionPresetJob::Type::Rename: t = "Failed to rename preset"_s; break;
                    }
                    t;
                });
                WriteAdvanceTruncating(err->title, title);
                WriteAdvanceTruncating(err->message, job.path);
                err->error_code = completed->result.Error();
            }
            continue;
        }

        g.engine.error_notifications.RemoveError(error_id);
        auto const& result = completed->result.Value();
        switch (job.type) {
            case SectionPresetJob::Type::List: {
                if (state.section != job.section) break; // A different menu has been opened since.
                SetPresetNames(state, result.names);
                break;
            }
            case SectionPresetJob::Type::Load:
                ApplySectionPreset(g, job.section, *result.loaded_state);
                break;
            case SectionPresetJob::Type::Save:
            case SectionPresetJob::Type::Rename: break;
        }
    }
}

static void StopNaming(SectionMenuState& state) {
    state.naming_mode = SectionMenuState::NamingMode::None;
    state.focus_name_input = false;
    state.name_input.size = 0;
    state.rename_target.size = 0;
    state.name_error = k_nullopt;
}

static String NameErrorString(SectionPresetNameError error) {
    switch (error) {
        case SectionPresetNameError::Empty: return "Name can't be empty"_s;
        case SectionPresetNameError::TooLong: return "Name is too long"_s;
        case SectionPresetNameError::InvalidCharacters:
            return "Name contains characters that can't be used in a file name"_s;
        case SectionPresetNameError::AlreadyExists: return "A preset with this name already exists"_s;
    }
    PanicIfReached();
}

// Replaces the menu's items while a preset is being named.
static void
DoNaming(GuiState& g, Box root, SectionMenuOptions const& options, SectionPresetType const& type) {
    auto& builder = g.builder;
    auto& state = g.section_menu_state;
    bool const is_rename = state.naming_mode == SectionMenuState::NamingMode::Rename;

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
              .text = is_rename ? (String)Format(g.scratch_arena, "Rename \"{}\"", state.rename_target)
                                : (String)Format(g.scratch_arena, "Save {} as a new preset", options.name),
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

    auto const input = TextInput(builder,
                                 row,
                                 {
                                     .text = state.name_input,
                                     .tooltip = "Preset name"_s,
                                     .size = f32x2 {200, k_font_body_size * 1.3f},
                                 });
    if (state.focus_name_input && builder.IsInputAndRenderPass()) {
        builder.imgui.SetTextInputFocus(input.box.imgui_id, state.name_input, false);
        builder.imgui.TextInputSelectAll();
        state.focus_name_input = false;
    }
    if (input.result) {
        if (input.result->buffer_changed) {
            AssignTruncating(state.name_input, input.result->text);
            state.name_error = k_nullopt;
        }
        if (input.result->enter_pressed) submit = true;
    }

    if (TextButton(builder, row, {.text = "Cancel"_s})) {
        StopNaming(state);
        return;
    }
    if (TextButton(builder, row, {.text = is_rename ? "Rename"_s : "Save"_s, .is_default = true}))
        submit = true;

    if (state.name_error)
        DoBox(builder,
              container,
              {
                  .text = NameErrorString(*state.name_error),
                  .font = FontType::BodyItalic,
                  .text_colour = Col {.c = Col::Red},
              });

    if (submit) {
        auto const name = WhitespaceStripped((String)state.name_input);

        auto const all_names = state.preset_names.ValueOr({});
        auto other_names = g.scratch_arena.Alloc<String>(all_names.size);
        usize num_other_names = 0;
        for (auto const existing : all_names)
            if (!is_rename || existing != (String)state.rename_target)
                other_names[num_other_names++] = existing;

        state.name_error = ValidateSectionPresetName(name, other_names.SubSpan(0, num_other_names));
        if (!state.name_error) {
            if (is_rename)
                SubmitRenameJob(g, options.section, type, state.rename_target, name);
            else
                SubmitSaveJob(g, options.section, type, name, false);
            StopNaming(state);
            builder.imgui.CloseTopMenu();
        }
    }
}

static void DoPresetRow(GuiState& g,
                        Box root,
                        SectionMenuOptions const& options,
                        SectionPresetType const& type,
                        String name) {
    auto& builder = g.builder;
    auto& state = g.section_menu_state;

    builder.imgui.PushId(Hash(name));
    DEFER { builder.imgui.PopId(); };

    constexpr f32 k_row_height = 20;
    constexpr f32x2 k_button_size = {25, k_row_height};
    constexpr f32 k_button_font_size = k_font_icons_size * 0.8f;

    auto const row = DoBox(builder,
                           root,
                           {
                               .size = {k_fill, k_hug},
                               .direction = Direction::Row,
                               .cross_align = CrossAlign::Middle,
                           });

    if (DoBox(builder,
              row,
              {
                  .text = name,
                  .font = FontType::Body,
                  .text_justify = TextJustification::CentredLeft,
                  .text_overflow = TextOverflow::DotsOnRight,
                  .size = {k_fill, k_row_height},
                  .margins = {.l = k_menu_item_padding_x},
                  .button = imgui::ButtonConfig {.closes_popup_or_modal = true},
                  .highlight = true,
                  .tooltip = "Load this preset"_s,
              })
            .button_fired)
        SubmitLoadJob(g, options.section, type, name);

    if (IconButton(builder,
                   row,
                   ICON_FA_FLOPPY_DISK,
                   "Overwrite this preset with the current settings"_s,
                   k_button_font_size,
                   k_button_size,
                   SourceLocationHash(),
                   true)
            .button_fired) {
        auto& dialog = g.confirmation_dialog_state;
        auto& arena = BeginConfirmationDialog(dialog);
        dialog.title = "Overwrite Preset"_s;
        dialog.body_text = Format(
            arena,
            "Are you sure you want to overwrite the preset '{}' with the current settings? This can't be undone.",
            name);
        struct Overwrite {
            StateSnapshotSection section;
            SectionPresetType type;
            String name;
        };
        auto const* overwrite = arena.New<Overwrite>(
            Overwrite {.section = options.section, .type = type, .name = arena.Clone(name)});
        dialog.callback = [&g, overwrite](ConfirmationDialogResult result) {
            if (result == ConfirmationDialogResult::Ok)
                SubmitSaveJob(g, overwrite->section, overwrite->type, overwrite->name, true);
        };
        builder.imgui.OpenModalViewport(dialog.k_id);
    }

    if (IconButton(builder, row, ICON_FA_PEN, "Rename this preset"_s, k_button_font_size, k_button_size)
            .button_fired) {
        state.naming_mode = SectionMenuState::NamingMode::Rename;
        state.focus_name_input = true;
        AssignTruncating(state.rename_target, name);
        AssignTruncating(state.name_input, name);
        state.name_error = k_nullopt;
    }

    if (IconButton(builder,
                   row,
                   ICON_FA_TRASH,
                   "Send this preset to the " TRASH_NAME ""_s,
                   k_button_font_size,
                   k_button_size,
                   SourceLocationHash(),
                   true)
            .button_fired)
        RequestTrash(g.file_trasher, TrashItemType::PresetFile, PresetPath(g, type, name, g.scratch_arena));
}

static bool HasFactoryPresets(String type_id) {
    auto const embedded = GetEmbeddedSectionPresets();
    for (auto const& preset : Span {embedded.presets, embedded.count})
        if (SectionPresetTypeIdOfData({preset.data.data, preset.data.size}) == type_id) return true;
    return false;
}

static void DoFactoryPresetItems(GuiState& g, Box root, StateSnapshotSection const& section, String type_id) {
    auto const embedded = GetEmbeddedSectionPresets();
    for (auto const [index, preset] : Enumerate(Span {embedded.presets, embedded.count})) {
        Span<u8 const> const data {preset.data.data, preset.data.size};
        if (SectionPresetTypeIdOfData(data) != type_id) continue;
        if (MenuItem(g.builder,
                     root,
                     {
                         .text = {preset.name.data, preset.name.size},
                         .no_icon_gap = true,
                     },
                     SourceLocationHash() + index)
                .button_fired) {
            auto const state = DecodeSectionPreset(data, type_id);
            ASSERT(state.HasValue());
            ApplySectionPreset(g, section, state.Value());
        }
    }
}

static void
DoPresetItems(GuiState& g, Box root, SectionMenuOptions const& options, SectionPresetType const& type) {
    auto& state = g.section_menu_state;

    if (!state.preset_names || !state.preset_names->size)
        DoBox(g.builder,
              root,
              {
                  .text = state.preset_names ? "No saved presets yet"_s : "Reading presets…"_s,
                  .font = FontType::BodyItalic,
                  .text_colour = Col {.c = Col::Subtext0},
                  .margins = {.lr = k_menu_item_padding_x, .tb = k_menu_item_padding_y},
              });
    else
        for (auto const name : *state.preset_names)
            DoPresetRow(g, root, options, type, name);

    if (HasFactoryPresets(type.id))
        MenuSubmenuItem(g.builder,
                        root,
                        {
                            .text = "Factory Presets"_s,
                            .do_submenu_items =
                                [&g, section = options.section, type_id = type.id](Box submenu_root) {
                                    DoFactoryPresetItems(g, submenu_root, section, type_id);
                                },
                        });

    if (MenuItem(g.builder,
                 root,
                 {
                     .text = Format(g.scratch_arena, "Save {} as Preset…"_s, options.name),
                     .close_on_click = false,
                     .no_icon_gap = true,
                 })
            .button_fired) {
        state.naming_mode = SectionMenuState::NamingMode::SaveAsNew;
        state.focus_name_input = true;
        state.name_input.size = 0;
        state.name_error = k_nullopt;
    }
}

void DoSectionMenuItems(GuiState& g, Box root, SectionMenuOptions const& options) {
    auto& state = g.section_menu_state;
    auto const type = SectionPresetTypeForSection(options.section);
    ASSERT(type);

    // Start afresh each time a menu opens.
    auto const update = GuiIo().in.update_count;
    if (state.section != options.section || state.last_shown_update + 1 < update) {
        state.section = options.section;
        state.preset_names = k_nullopt;
        StopNaming(state);
        SubmitListJob(g, options.section, *type);
    }
    state.last_shown_update = update;

    if (state.naming_mode != SectionMenuState::NamingMode::None) {
        DoNaming(g, root, options, *type);
        return;
    }

    DoPresetItems(g, root, options, *type);

    MenuDivider(g.builder, root);

    if (MenuItem(g.builder,
                 root,
                 {
                     .text = Format(g.scratch_arena, "Copy {}"_s, options.name),
                     .no_icon_gap = true,
                 })
            .button_fired)
        CopySectionToClipboard(g, options.section);

    // Sections can be pasted to the equivalent section of another layer.
    auto const can_paste =
        g.snapshot_clipboard.HasValue() &&
        StoredSectionFor(g.snapshot_clipboard->section) == StoredSectionFor(options.section);
    if (MenuItem(g.builder,
                 root,
                 {
                     .text = Format(g.scratch_arena, "Paste {}"_s, options.name),
                     .mode = can_paste ? MenuItemOptions::Mode::Active : MenuItemOptions::Mode::Disabled,
                     .no_icon_gap = true,
                 })
            .button_fired &&
        can_paste)
        ApplySectionOfState(g.engine,
                            g.snapshot_clipboard->snapshot,
                            g.snapshot_clipboard->section,
                            options.section);

    DoResetSectionMenuItems(g,
                            root,
                            options.reset_section.ValueOr(options.section),
                            options.name,
                            true,
                            options.reset_options);

    if (options.do_extra_items) {
        MenuDivider(g.builder, root);
        options.do_extra_items(root);
    }
}

void DoSectionMenuFor(GuiState& g, Box const& box, SectionMenuOptions const& options, bool open) {
    auto const popup_id = box.imgui_id ^ SourceLocationHash();
    if (open) g.imgui.OpenPopupMenu(popup_id, box.imgui_id);
    DoRightClickMenu(g, box, popup_id, [&](Box root) { DoSectionMenuItems(g, root, options); });
}

Box DoSectionMenuButton(GuiState& g, Box parent, SectionMenuOptions const& options) {
    auto const button = DoMidPanelIconButton(
        g.builder,
        parent,
        {
            .icon = MidPanelIcon::SectionMenu,
            .tooltip =
                Format(g.scratch_arena, "{}: load and save presets, copy, paste or reset."_s, options.name),
        });

    DoSectionMenuFor(g, button, options, button.button_fired);
    return button;
}

TEST_CASE(TestSectionPresetJobs) {
    auto& arena = tester.scratch_arena;
    StateSnapshotSection const section {EffectSection {EffectType::Delay}};
    auto const type = *SectionPresetTypeForSection(section);

    // The folder doesn't exist until the first save.
    auto const folder =
        (String)path::Join(arena,
                           Array {tests::TempFolderUnique(tester), "Section Presets"_s, type.folder_name});
    auto const path_for = [&](String filename) {
        return (String)path::Join(arena, Array {folder, filename});
    };

    auto const list = [&]() -> ErrorCodeOr<Span<String>> {
        return TRY(DoSectionPresetJob({
                       .type = SectionPresetJob::Type::List,
                       .path = folder,
                       .arena = &arena,
                   }))
            .names;
    };
    auto const save = [&](StateSnapshot const& state, bool overwrite) {
        return DoSectionPresetJob({
            .type = SectionPresetJob::Type::Save,
            .type_id = type.id,
            .path = path_for("One.floe-section"_s),
            .state_to_save = &state,
            .overwrite = overwrite,
            .arena = &arena,
        });
    };
    auto const load = [&](String filename, String type_id) {
        return DoSectionPresetJob({
            .type = SectionPresetJob::Type::Load,
            .type_id = type_id,
            .path = path_for(filename),
            .arena = &arena,
        });
    };

    CHECK_EQ(TRY(list()).size, 0uz);

    auto source = DefaultStateSnapshot();
    source.LinearParam(ParamIndex::DelayMix) = 0.25f;
    auto const state = SectionPresetState(source, section);
    TRY(save(state, false));
    CHECK_EQ(TRY(list()).size, 1uz);

    // Existing files are only replaced when asked to.
    CHECK(save(DefaultStateSnapshot(), false).HasError());
    CHECK(TRY(load("One.floe-section"_s, type.id)).loaded_state->Patch() == state.Patch());

    source.LinearParam(ParamIndex::DelayMix) = 0.75f;
    TRY(save(SectionPresetState(source, section), true));

    TRY(DoSectionPresetJob({
        .type = SectionPresetJob::Type::Rename,
        .path = path_for("One.floe-section"_s),
        .new_path = path_for("Two.floe-section"_s),
        .arena = &arena,
    }));
    auto const names = TRY(list());
    REQUIRE_EQ(names.size, 1uz);
    CHECK_EQ(names[0], "Two"_s);

    CHECK_APPROX_EQ(TRY(load("Two.floe-section"_s, type.id)).loaded_state->LinearParam(ParamIndex::DelayMix),
                    0.75f,
                    0.0001f);
    CHECK(load("Two.floe-section"_s, "layer-lfo"_s).HasError());
    CHECK(load("One.floe-section"_s, type.id).HasError());

    return k_success;
}

TEST_CASE(TestSectionPresetNamesOutliveJob) {
    SectionMenuState state {.jobs {.policy = AsyncOperationPolicy::InOrder, .work = DoSectionPresetJob}};
    {
        Arena job_arena {Malloc::Instance()};
        auto names = job_arena.Alloc<String>(2);
        names[0] = job_arena.Clone("Slow Drift"_s);
        names[1] = job_arena.Clone("Tight Pluck"_s);
        SetPresetNames(state, names);
        FillMemory(const_cast<char*>(names[0].data), '#', names[0].size);
        FillMemory(const_cast<char*>(names[1].data), '#', names[1].size);
    }
    REQUIRE(state.preset_names);
    REQUIRE_EQ(state.preset_names->size, 2uz);
    CHECK_EQ((*state.preset_names)[0], "Slow Drift"_s);
    CHECK_EQ((*state.preset_names)[1], "Tight Pluck"_s);
    return k_success;
}

TEST_CASE(TestEmbeddedSectionPresetsAreValid) {
    auto const embedded = GetEmbeddedSectionPresets();
    for (auto const& preset : Span {embedded.presets, embedded.count}) {
        Span<u8 const> const data {preset.data.data, preset.data.size};
        CAPTURE(String(preset.name.data, preset.name.size));
        auto const type_id = SectionPresetTypeIdOfData(data);
        REQUIRE(type_id);
        CHECK(DecodeSectionPreset(data, *type_id).HasValue());
    }
    return k_success;
}

TEST_REGISTRATION(RegisterSectionMenuTests) {
    REGISTER_TEST(TestSectionPresetJobs);
    REGISTER_TEST(TestSectionPresetNamesOutliveJob);
    REGISTER_TEST(TestEmbeddedSectionPresetsAreValid);
}
