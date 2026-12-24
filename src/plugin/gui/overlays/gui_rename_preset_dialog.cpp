// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_rename_preset_dialog.hpp"

#include "base/os/filesystem.hpp"
#include "base/testing/test_framework.hpp"

#include "engine/default_preset.hpp"
#include "engine/engine.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_modal.hpp"

ErrorCodeOr<void> RenamePresetFile(PresetRename const& rename) {
    // Changing only the case of a name finds the file itself on a case-insensitive filesystem.
    if (!IsEqualToCaseInsensitiveAscii(rename.from_path, rename.to_path) &&
        GetFileType(rename.to_path).HasValue())
        return ErrorCode {FilesystemError::PathAlreadyExists};
    TRY(Rename(rename.from_path, rename.to_path));
    return k_success;
}

void OpenRenamePresetDialog(imgui::Context& imgui,
                            RenamePresetDialogState& state,
                            PresetLocation const& preset) {
    auto const& folder = *preset.listing.folder;

    state.arena.Reset();
    state.path = folder.FullPathForPreset(preset.preset, state.arena);
    state.other_names_in_folder = ({
        auto names = state.arena.Alloc<String>(folder.presets.size);
        usize num_names = 0;
        for (auto const& other : folder.presets)
            if (&other != &preset.preset) names[num_names++] = state.arena.Clone(other.name);
        names.SubSpan(0, num_names);
    });
    AssignTruncating(state.name_input, preset.preset.name);
    state.name_error = k_nullopt;
    state.focus_name_input = true;

    imgui.OpenModalViewport(state.k_id);
}

void CollectPresetRenames(RenamePresetDialogState& state, RenamePresetDialogContext const& context) {
    ASSERT(g_is_logical_main_thread);
    while (auto completed = TryCollect(state.renames, context.thread_pool)) {
        auto const& rename = completed->request;
        auto const error_id = HashMultiple(Array {"preset-rename"_s, rename.from_path});

        if (completed->result.HasError()) {
            if (auto err = context.engine.error_notifications.BeginWriteError(error_id)) {
                DEFER { context.engine.error_notifications.EndWriteError(*err); };
                WriteAdvanceTruncating(err->title, "Failed to rename preset"_s);
                WriteAdvanceTruncating(err->message, rename.from_path);
                err->error_code = completed->result.Error();
            }
            continue;
        }

        context.engine.error_notifications.RemoveError(error_id);
        MoveDefaultPreset(context.prefs, rename.from_path, rename.to_path);
        if (path::Equal(context.engine.pinned_snapshot.preset_path, rename.from_path))
            SetPinnedPresetPath(context.engine, rename.to_path);
    }
}

static void RenamePresetDialogContent(GuiBuilder& builder,
                                      RenamePresetDialogState& state,
                                      RenamePresetDialogContext const& context) {
    auto const panel = DoBox(builder,
                             {
                                 .size = k_fill,
                                 .padding = {.lrtb = k_default_spacing},
                                 .gap = k_default_spacing,
                                 .direction = Direction::Column,
                                 .cross_align = CrossAlign::Start,
                             });

    bool submit = false;

    auto const input = TextInput(builder,
                                 panel,
                                 {
                                     .text = state.name_input,
                                     .tooltip = "Preset name"_s,
                                     .size = f32x2 {k_fill, k_font_body_size * 1.3f},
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

    if (state.name_error)
        DoBox(builder,
              panel,
              {
                  .text = PresetNameErrorString(*state.name_error),
                  .font = FontType::BodyItalic,
                  .text_colour = Col {.c = Col::Red},
              });

    auto const buttons_container = DoBox(builder,
                                         panel,
                                         {
                                             .size = {k_fill, k_hug},
                                             .gap = k_default_spacing,
                                             .direction = Direction::Row,
                                             .align = Align::End,
                                         });

    if (TextButton(builder, buttons_container, {.text = "Cancel"_s})) {
        builder.imgui.CloseTopModal();
        return;
    }

    if (TextButton(builder, buttons_container, {.text = "Rename"_s, .is_default = true})) submit = true;

    if (submit) {
        auto const name = WhitespaceStripped((String)state.name_input);
        state.name_error = ValidatePresetName(name, k_max_preset_name_size, state.other_names_in_folder);
        if (!state.name_error) {
            if (name != path::FilenameWithoutExtension(state.path)) {
                auto& pending = NewRequest(state.renames);
                pending.request = {
                    .from_path = pending.arena.Clone(state.path),
                    .to_path = ({
                        auto const filename =
                            FormatJoin(pending.arena, Array {name, path::Extension(state.path)});
                        path::Join(pending.arena,
                                   Array {path::Directory(state.path).ValueOr({}), (String)filename});
                    }),
                };
                Submit(state.renames, context.thread_pool, pending);
            }
            builder.imgui.CloseTopModal();
        }
    }
}

void DoRenamePresetDialog(GuiBuilder& builder,
                          RenamePresetDialogState& state,
                          RenamePresetDialogContext const& context) {
    if (!builder.imgui.IsModalOpen(state.k_id)) return;

    DoBoxViewport(builder,
                  {
                      .run =
                          [&state, &context](GuiBuilder& builder) {
                              auto const root = DoModalRootBox(builder);

                              DoModalHeader(builder,
                                            {
                                                .parent = root,
                                                .title = "Rename Preset"_s,
                                            });

                              DoModalDivider(builder, root, {.horizontal = true});

                              DoBoxViewport(builder,
                                            {
                                                .run =
                                                    [&state, &context](GuiBuilder& builder) {
                                                        RenamePresetDialogContent(builder, state, context);
                                                    },
                                                .bounds = DoBox(builder,
                                                                root,
                                                                {
                                                                    .size = {k_fill, k_fill},
                                                                }),
                                                .imgui_id = builder.imgui.MakeId("RenamePresetDialogContent"),
                                                .viewport_config = k_default_modal_subviewport,
                                            });
                          },
                      .bounds = CentredModalRect(f32x2 {380.0f, 165.0f}),
                      .imgui_id = state.k_id,
                      .viewport_config = k_default_modal_viewport,
                  });
}

TEST_CASE(TestRenamePresetFile) {
    auto& arena = tester.scratch_arena;
    auto const folder = tests::TempFolderUnique(tester);
    auto const path_for = [&](String filename) {
        return (String)path::Join(arena, Array {folder, filename});
    };

    auto const original = path_for("Original.floe-preset"_s);
    auto const renamed = path_for("Renamed.floe-preset"_s);
    auto const other = path_for("Other.floe-preset"_s);
    TRY(WriteFile(original, "original"_s));
    TRY(WriteFile(other, "other"_s));

    TRY(RenamePresetFile({.from_path = original, .to_path = renamed}));
    CHECK(GetFileType(original).HasError());
    CHECK_EQ(TRY(ReadEntireFile(renamed, arena)), "original"_s);

    SUBCASE("an existing preset is never replaced") {
        auto const outcome = RenamePresetFile({.from_path = renamed, .to_path = other});
        REQUIRE(outcome.HasError());
        CHECK(outcome.Error() == FilesystemError::PathAlreadyExists);
        CHECK_EQ(TRY(ReadEntireFile(other, arena)), "other"_s);
    }

    SUBCASE("only the case of the name changes") {
        auto const recased = path_for("RENAMED.floe-preset"_s);
        TRY(RenamePresetFile({.from_path = renamed, .to_path = recased}));
        CHECK_EQ(TRY(ReadEntireFile(recased, arena)), "original"_s);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterRenamePresetDialogTests) { REGISTER_TEST(TestRenamePresetFile); }
