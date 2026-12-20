// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "foundation/foundation.hpp"
#include "utils/error_notifications.hpp"
#include "utils/thread_extra/async_operation.hpp"

#include "common_infrastructure/sample_library/sample_library.hpp"

#include "gui/overlays/gui_confirmation_dialog.hpp"
#include "gui/overlays/gui_notifications.hpp"

struct PresetServer;

enum class TrashItemType : u8 {
    SampleLibrary,
    PresetFile,
    PresetFolder,
    PackageFile,
};

struct TrashRequest {
    MallocArrayList<char> path {};
    TrashItemType type {};
};

// Sends files to the trash on the thread pool so a slow drive doesn't stall the GUI. Outcomes are reported
// when collected.
struct FileTrasher {
    AsyncOperation<TrashRequest, ErrorCodeOr<void>> operation;
    ThreadPool& thread_pool;
};

ErrorCodeOr<void> TrashFile(TrashRequest const& request);

void RequestTrash(FileTrasher& trasher, TrashItemType type, String path);

struct TrashOutcomeContext {
    Notifications& notifications;
    ThreadsafeErrorNotifications& error_notifications;
    PresetServer& preset_server;
};

void CollectTrashOutcomes(FileTrasher& trasher, TrashOutcomeContext const& context);

void ShutdownFileTrasher(FileTrasher& trasher);

void UninstallSampleLibrary(imgui::Context& imgui,
                            sample_lib::Library const& lib,
                            ConfirmationDialogState& confirmation_dialog_state,
                            FileTrasher& file_trasher);
