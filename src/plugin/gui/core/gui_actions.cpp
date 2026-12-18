// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_actions.hpp"

#include "gui_framework/gui_imgui.hpp"

void UninstallSampleLibrary(imgui::Context& imgui,
                            sample_lib::Library const& lib,
                            ConfirmationDialogState& confirmation_dialog_state,
                            ThreadsafeErrorNotifications& error_notifications,
                            Notifications& notifications) {
    auto const library_path =
        lib.file_format_specifics.tag == sample_lib::FileFormat::Lua ? path::Directory(lib.path) : lib.path;
    if (library_path) {
        auto& arena = BeginConfirmationDialog(confirmation_dialog_state);
        auto cloned_path = arena.Clone(*library_path);

        confirmation_dialog_state.title = "Delete Library"_s;
        confirmation_dialog_state.body_text = fmt::Format(
            arena,
            "Are you sure you want to delete the library '{}'?\n\nThis will send the library {} to the {}. You can restore it from there if needed.",
            lib.name,
            lib.file_format_specifics.tag == sample_lib::FileFormat::Lua ? "folder and all its contents"
                                                                         : "file",
            TRASH_NAME);

        confirmation_dialog_state.callback = [&error_notifications = error_notifications,
                                              &gui_notifications = notifications,
                                              cloned_path](ConfirmationDialogResult result) {
            if (result == ConfirmationDialogResult::Ok) {
                ArenaAllocatorWithInlineStorage<Kb(1)> scratch_arena {Malloc::Instance()};
                auto const outcome = TrashFileOrDirectory(cloned_path, scratch_arena);
                auto const id = HashMultiple(Array {"library-delete"_s, cloned_path});

                if (outcome.HasValue()) {
                    error_notifications.RemoveError(id);
                    gui_notifications.AddOrUpdate(
                        id,
                        [p = DynamicArrayBounded<char, 200>(path::Filename(cloned_path))](ArenaAllocator&) {
                            return NotificationDisplayInfo {
                                .title = "Library Deleted",
                                .message = p,
                                .dismissable = true,
                                .icon = NotificationDisplayInfo::IconType::Success,
                            };
                        });
                } else if (auto item = error_notifications.BeginWriteError(id)) {
                    DEFER { error_notifications.EndWriteError(*item); };
                    WriteFittingAndIncrement(item->title.size,
                                             item->title.data,
                                             "Failed to send library to trash"_s);
                    item->error_code = outcome.Error();
                }
            }
        };

        imgui.OpenModalViewport(confirmation_dialog_state.k_id);
    }
}
