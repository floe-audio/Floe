// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/threading/async_operation.hpp"

#include "shared/app/paths.hpp"
#include "shared/app/persistent_store.hpp"
#include "shared/state/state_coding.hpp"

#include "engine/engine.hpp"
#include "engine/package_installation.hpp"
#include "gui/framework/gui_frame.hpp"

struct Notifications;
struct SavePresetPanelState;

struct AddScanFolderFilePickerState {
    ScanFolderType type {};
    bool set_as_install_folder {};
};

enum class FilePickerStateType : u8 {
    None,
    AddScanFolder,
    InstallPackage,
    LoadLicenseFile,
    SavePresetFolder,
    LoadPreset,
};

using FilePickerUnion =
    TaggedUnion<FilePickerStateType,
                TypeAndTag<AddScanFolderFilePickerState, FilePickerStateType::AddScanFolder>>;

struct FilePickerState {
    FilePickerUnion data;
};

struct LicenseFileRead {
    String path {};
};

using LicenseFileReadOperation = AsyncOperation<LicenseFileRead, ErrorCodeOr<OwnedString>>;

ErrorCodeOr<OwnedString> ReadLicenseFile(LicenseFileRead const& request);

void RequestLicenseFileRead(LicenseFileReadOperation& license_file_read,
                            ThreadPool& thread_pool,
                            String path);

void ApplyLicenseFileOnceRead(LicenseFileReadOperation& license_file_read,
                              package::InstallJobs& package_install_jobs,
                              ThreadPool& thread_pool);

// Ephemeral
struct FilePickerContext {
    prefs::Preferences& prefs;
    FloePaths& paths;
    LicenseFileReadOperation& license_file_read;
    ThreadPool& thread_pool;
    Engine& engine;
    Notifications& notifications;
    SavePresetPanelState& save_preset_panel_state;
};

void OpenFilePickerAddExtraScanFolders(FilePickerState& state,
                                       prefs::Preferences const& prefs,
                                       FloePaths const& paths,
                                       persistent_store::Store& store,
                                       AddScanFolderFilePickerState data);

void OpenFilePickerInstallPackage(FilePickerState& state, persistent_store::Store& store);

void OpenFilePickerLoadLicenseFile(FilePickerState& state, persistent_store::Store& store);

// A folder of the user's choosing for saving presets in, if they've chosen one.
Optional<String> ChosenSavePresetFolder(persistent_store::Store& store, Arena& arena);

void OpenFilePickerSavePresetFolder(FilePickerState& state, String default_folder);

void OpenFilePickerLoadPreset(FilePickerState& state, FloePaths const& paths, persistent_store::Store& store);

void CheckForFilePickerResults(GuiFrameInput const& frame_input,
                               FilePickerState& state,
                               FilePickerContext const& context);
