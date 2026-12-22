// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_actions.hpp"

#include "gui_framework/gui_imgui.hpp"
#include "preset_server/preset_server.hpp"

ErrorCodeOr<void> TrashFile(TrashRequest const& request) {
    ArenaAllocatorWithInlineStorage<Kb(1)> scratch_arena {Malloc::Instance()};
    TRY(TrashFileOrDirectory(request.path, scratch_arena));
    return k_success;
}

void RequestTrash(FileTrasher& trasher, TrashItemType type, String path) {
    ASSERT(g_is_logical_main_thread);
    ASSERT(path.size);
    auto& pending = NewRequest(trasher.operation);
    pending.request = {.path = pending.arena.Clone(path), .type = type};
    Submit(trasher.operation, trasher.thread_pool, pending);
}

static void OnTrashCompleted(TrashRequest const& request,
                             ErrorCodeOr<void> const& outcome,
                             TrashOutcomeContext const& context) {
    String const path = request.path;

    struct Wording {
        String id_prefix;
        String success_title; // Empty for no success notification.
        String failure_title;
    };
    auto const wording = ({
        Wording w {};
        switch (request.type) {
            case TrashItemType::SampleLibrary:
                w = {"library-delete"_s, "Library Deleted"_s, "Failed to send library to trash"_s};
                break;
            case TrashItemType::PresetFile:
                w = {"preset-trash"_s, {}, "Failed to send preset to trash"_s};
                break;
            case TrashItemType::PresetFolder:
                w = {"preset-folder-delete"_s,
                     "Preset Folder Deleted"_s,
                     "Failed to send preset folder to trash"_s};
                break;
            case TrashItemType::PackageFile:
                w = {"package-file-trash"_s,
                     "Package File Sent to " TRASH_NAME ""_s,
                     "Failed to send package file to " TRASH_NAME ""_s};
                break;
        }
        w;
    });

    auto const id = HashMultiple(Array {wording.id_prefix, path});

    if (outcome.Succeeded()) {
        context.error_notifications.RemoveError(id);
        if (wording.success_title.size) {
            auto& notification = context.notifications.AddOrUpdate(id);
            notification.icon = Notification::IconType::Success;
            AssignTruncating(notification.title, wording.success_title);
            AssignTruncating(notification.message, path::Filename(path));
        }
        if (request.type == TrashItemType::PresetFolder)
            if (auto const parent = path::Directory(path)) RescanFolder(context.preset_server, *parent);
    } else if (auto item = context.error_notifications.BeginWriteError(id)) {
        DEFER { context.error_notifications.EndWriteError(*item); };
        WriteAdvanceTruncating(item->title, wording.failure_title);
        item->error_code = outcome.Error();
    }
}

void CollectTrashOutcomes(FileTrasher& trasher, TrashOutcomeContext const& context) {
    ASSERT(g_is_logical_main_thread);
    while (auto completed = TryCollect(trasher.operation, trasher.thread_pool))
        OnTrashCompleted(completed->request, completed->result, context);
}

void ShutdownFileTrasher(FileTrasher& trasher) { Shutdown(trasher.operation, trasher.thread_pool); }

void UninstallSampleLibrary(imgui::Context& imgui,
                            sample_lib::Library const& lib,
                            ConfirmationDialogState& confirmation_dialog_state,
                            FileTrasher& file_trasher) {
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

        confirmation_dialog_state.callback = [&file_trasher, cloned_path](ConfirmationDialogResult result) {
            if (result == ConfirmationDialogResult::Ok)
                RequestTrash(file_trasher, TrashItemType::SampleLibrary, cloned_path);
        };

        imgui.OpenModalViewport(confirmation_dialog_state.k_id);
    }
}
