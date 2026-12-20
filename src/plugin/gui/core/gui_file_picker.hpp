// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/foundation.hpp"
#include "utils/thread_extra/async_operation.hpp"

#include "common_infrastructure/paths.hpp"
#include "common_infrastructure/persistent_store.hpp"
#include "common_infrastructure/state/state_coding.hpp"

#include "engine/engine.hpp"
#include "engine/package_installation.hpp"
#include "gui_framework/gui_frame.hpp"

struct AddScanFolderFilePickerState {
    ScanFolderType type {};
    bool set_as_install_folder {};
};

enum class FilePickerStateType : u8 {
    None,
    AddScanFolder,
    InstallPackage,
    LoadLicenseFile,
    SavePreset,
    LoadPreset,
};

using FilePickerUnion =
    TaggedUnion<FilePickerStateType,
                TypeAndTag<AddScanFolderFilePickerState, FilePickerStateType::AddScanFolder>>;

struct FilePickerState {
    FilePickerUnion data;
};

struct LicenseFileRead {
    MallocArrayList<char> path {};
};

using LicenseFileReadOperation = AsyncOperation<LicenseFileRead, ErrorCodeOr<MallocArrayList<char>>>;

ErrorCodeOr<MallocArrayList<char>> ReadLicenseFile(LicenseFileRead const& request);

void ApplyLicenseFileOnceRead(LicenseFileReadOperation& license_file_read,
                              package::InstallJobs& package_install_jobs,
                              ThreadPool& thread_pool);

// Ephemeral
struct FilePickerContext {
    prefs::Preferences& prefs;
    FloePaths& paths;
    package::InstallJobs& package_install_jobs;
    LicenseFileReadOperation& license_file_read;
    ThreadPool& thread_pool;
    sample_lib_server::Server& sample_lib_server;
    PresetServer& preset_server;
    Engine& engine;
};

void OpenFilePickerAddExtraScanFolders(FilePickerState& state,
                                       prefs::Preferences const& prefs,
                                       FloePaths const& paths,
                                       persistent_store::Store& store,
                                       AddScanFolderFilePickerState data);

void OpenFilePickerInstallPackage(FilePickerState& state, persistent_store::Store& store);

void OpenFilePickerLoadLicenseFile(FilePickerState& state, persistent_store::Store& store);

void OpenFilePickerSavePreset(FilePickerState& state, FloePaths const& paths, persistent_store::Store& store);

void OpenFilePickerLoadPreset(FilePickerState& state, FloePaths const& paths, persistent_store::Store& store);

void CheckForFilePickerResults(GuiFrameInput const& frame_input,
                               FilePickerState& state,
                               FilePickerContext const& context);
