// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/descriptors/constants.hpp"

#include "preferences.hpp"

enum class ScanFolderType : u8 { Presets, Libraries, Count };

enum class PresetFilePickerMode : u8 { Load, Save, Count };

struct FloePaths {
    String always_scanned_folder[ToInt(ScanFolderType::Count)];
    String preferences_path; // path to write to
    Span<String> possible_preferences_paths; // sorted. the first is recommended path to read
    String autosave_path;
    String persistent_store_path;
};

FloePaths CreateFloePaths(Arena& arena, bool create_folders);

struct FolderProblem {
    String folder; // one of the FloePaths
    ErrorCode error;
};

// Creates any of our folders that don't exist, and checks that we can write to the ones we save to ourselves.
Optional<FolderProblem> FindFolderProblem(FloePaths const& paths);

// String. Use this with prefs::GetString and prefs::SetValue
prefs::Descriptor
InstallLocationDescriptor(FloePaths const& paths, prefs::PreferencesTable const& prefs, ScanFolderType type);

// String list. Use this with prefs::GetValues and prefs::AddValue, prefs::RemoveValue
prefs::Descriptor ExtraScanFolderDescriptor(FloePaths const& paths, ScanFolderType type);

// Valid, de-duplicated folders. 'value_list' is the key's value list, as given to the on_change callback.
BoundedArray<String, k_max_extra_scan_folders>
ExtraScanFolders(FloePaths const& paths, prefs::Value const* value_list, ScanFolderType type);

inline BoundedArray<String, k_max_extra_scan_folders>
ExtraScanFolders(FloePaths const& paths, prefs::PreferencesTable const& prefs, ScanFolderType type) {
    return ExtraScanFolders(paths,
                            prefs::LookupValues(prefs, ExtraScanFolderDescriptor(paths, type).key),
                            type);
}
