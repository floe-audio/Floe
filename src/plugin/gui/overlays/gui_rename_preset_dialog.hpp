// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/threading/async_operation.hpp"

#include "shared/app/preferences.hpp"
#include "shared/descriptors/constants.hpp"
#include "shared/state/state_coding.hpp"

#include "gui/core/gui_fwd.hpp"
#include "servers/preset_server.hpp"

struct Engine;

// Renaming a preset only moves its file: the preset keeps its identity, so favourites follow it.

struct PresetRename {
    String from_path {};
    String to_path {};
};

struct RenamePresetDialogState {
    static constexpr imgui::Id k_id = SourceLocationHash();

    // The file is moved on the thread pool so that a slow drive doesn't stall the GUI.
    AsyncOperation<PresetRename, ErrorCodeOr<void>> renames;

    Arena arena {Malloc::Instance(), 0, 512};
    String path {};
    Span<String> other_names_in_folder {};
    BoundedString<k_max_preset_name_size> name_input {};
    Optional<PresetNameError> name_error {};
    bool focus_name_input {}; // Pending request.
};

struct RenamePresetDialogContext {
    Engine& engine;
    prefs::Preferences& prefs;
    ThreadPool& thread_pool;
};

ErrorCodeOr<void> RenamePresetFile(PresetRename const& rename);

void OpenRenamePresetDialog(imgui::Context& imgui,
                            RenamePresetDialogState& state,
                            PresetLocation const& preset);

void CollectPresetRenames(RenamePresetDialogState& state, RenamePresetDialogContext const& context);

void DoRenamePresetDialog(GuiBuilder& builder,
                          RenamePresetDialogState& state,
                          RenamePresetDialogContext const& context);
