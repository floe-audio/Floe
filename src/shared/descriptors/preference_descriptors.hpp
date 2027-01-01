// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/app/preferences.hpp"

// Every key that Floe uses in the preferences file. The website's reference page is generated from this, for
// people who edit the file by hand, so write descriptions with them in mind too.
//
// State that Floe remembers for convenience (the size of a panel, the last folder used) belongs in the
// persistent store instead. Preferences are for things that someone would want to edit, back up, or take to
// another computer.
//
// Never reuse the key of an obsolete preference, and don't rename keys: files are shared between versions.

enum class Preference : u8 {
    ShowTooltips,
    InstantValueReadouts,
    HighContrastGui,
    ShowInstanceName,
    ShowLufsMeter,
    ShowCutoffInSemitones,
    DefaultBackgroundForMixedLibraries,

    AutosaveIntervalSeconds,
    MaxAutosavesPerInstance,
    AutosaveDeleteAfterDays,

    CheckForUpdates,
    CheckForBetaUpdates,

    OnlineReportingDisabled,
    ExperimentalParams,
    AbbreviatedParamNames,

    ExtraLibrariesFolder,
    ExtraPresetsFolder,
    LibrariesInstallLocation,
    PresetsInstallLocation,

    DefaultPreset,
    PresetAuthor,

    SuggestedDefaultPreset,
    FavouriteInstrument,
    FavouriteIr,
    FavouritePreset,

    ObsoleteWindowWidth,
    ObsoleteKeyboardOctave,
    ObsoleteShowKeyboard,
    ObsoleteBrowserMode,
    ObsoleteBrowserFilterMode,
    ObsoleteIgnoreUpdatesUntilAfter,
    ObsoleteDefaultCcParamMappings,
    ObsoleteFavouriteInstrument,
    ObsoleteFavouriteIr,
    ObsoleteFavouritePreset,

    Count,
};

enum class PreferenceGroup : u8 {
    Interface,
    Autosave,
    Updates,
    General,
    Folders,
    Presets,
    ManagedByFloe, // Not meant to be edited by hand.
    Obsolete, // Only read to support files from older versions, if at all.
    Count,
};

// Keys in a [performance-profile.<id>] or [performance-controls-defaults] section. There are also
// "cc-<number>" keys, see k_performance_controls_cc_key_prefix.
enum class PerformanceControlsPreference : u8 {
    Name,
    ResetOnTransport,
    MpeEnabled,
    MpeSmoothingMs,
    ResetKeyswitch,
    Seed,
    Count,
};

constexpr String k_performance_profile_section_prefix = "performance-profile"_s;
constexpr String k_performance_controls_defaults_section = "performance-controls-defaults"_s;
constexpr String k_performance_controls_cc_key_prefix = "cc-"_s; // The values are ParamDescriptor::id_string.
constexpr usize k_max_performance_profile_name_size = 100;
constexpr String k_obsolete_cc_to_param_id_section = "Default Map MIDI CC to Param IDs"_s;

enum class PreferenceType : u8 { Bool, Int, Text, Path };

struct PreferenceInfo {
    String key;
    PreferenceType type;
    PreferenceGroup group;
    s64 min {}; // Int only. Values outside of the range are clamped.
    s64 max {};
    usize max_size {}; // Text only.
    Optional<s64> default_int {}; // Int and Bool.
    String default_text {}; // Text only.
    String default_description {}; // For when there's no fixed default.
    bool multiple_values {}; // The key can be on many lines, each adding a value.
    String label;
    String description;
};

PreferenceInfo InfoForPreference(Preference preference);
PreferenceInfo InfoForPreference(PerformanceControlsPreference preference);

String PreferenceKey(Preference preference);
String PreferenceKey(PerformanceControlsPreference preference);

// Use with prefs::GetValue, prefs::SetValue, etc. If there's no fixed default, default_value is only an
// indicator that there's no valid value.
prefs::Descriptor PreferenceDescriptor(Preference preference);

// Every PreferenceType::Path value has to be this, though it might not exist.
bool IsUsablePathPreference(String value);

Optional<PreferenceInfo> FindPreferenceInfo(prefs::Key const& key);

// Whether the key is something described in this file.
bool IsKnownPreferenceKey(prefs::Key const& key);

// Lines that someone has probably typed by mistake.
Span<prefs::FileProblem> FindPreferencesFileProblems(String file_data, Arena& arena);

// A sentence for the user.
ErrorCodeOr<void> DescribePreferencesFileProblem(prefs::FileProblem const& problem, Writer& writer);
