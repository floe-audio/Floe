// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/app/paths.hpp"
#include "shared/app/persistent_store.hpp"

#include "engine/package_installation.hpp"
#include "gui/core/gui_file_picker.hpp"
#include "gui/core/gui_fwd.hpp"
#include "gui/core/gui_subsystem.hpp"
#include "servers/sample_library_server.hpp"

struct FloeClapExtensionHost;
struct SharedEngineSystems;

struct PreferencesPanelState {
    enum class Tab : u8 {
        General,
        Folders,
        Packages,
        Devices,
        Count,
    };
    static constexpr u64 k_panel_id = HashFnv1a("prefs-panel");
    Tab tab {Tab::General};
};

struct PreferencesPanelContext {
    SharedEngineSystems& shared_engine_systems;
    prefs::Preferences& prefs;
    FloePaths const& paths;
    sample_lib_server::Server& sample_lib_server;
    package::InstallJobs& package_install_jobs;
    ThreadPool& thread_pool;
    FilePickerState& file_picker_state;
    persistent_store::Store& persistent_store;
    PresetServer& presets_server;
    // Absolute path of the preset the current state came from. Empty if the state isn't from a preset file.
    String current_preset_path {};
    FloeClapExtensionHost const* standalone_host {}; // null outside the standalone host
    Optional<BeginReadFoldersResult> presets {};
};

void DoPreferencesPanel(GuiBuilder& builder, PreferencesPanelContext& context, PreferencesPanelState& state);

extern GuiSubsystem<PreferencesPanelState> const g_prefs_panel_subsystem;
