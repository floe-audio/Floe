// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "preference_descriptors.hpp"

#include "base/os/filesystem.hpp"
#include "base/testing/test_framework.hpp"

#include "shared/descriptors/constants.hpp"

PreferenceInfo InfoForPreference(Preference preference) {
    using enum PreferenceType;
    using enum PreferenceGroup;
    switch (preference) {
        case Preference::ShowTooltips:
            return {
                .key = "show-tooltips",
                .type = Bool,
                .group = Interface,
                .default_int = true,
                .label = "Show tooltips",
                .description =
                    "Show help descriptions after hovering over a control for a moment. Value readouts are always shown.",
            };
        case Preference::InstantValueReadouts:
            return {
                .key = "instant-value-readouts",
                .type = Bool,
                .group = Interface,
                .default_int = true,
                .label = "Instant value readouts",
                .description =
                    "Show a control's value as soon as the mouse is over it. When off, the value is shown only after a moment or while the control is held down.",
            };
        case Preference::HighContrastGui:
            return {
                .key = "high-contrast-gui",
                .type = Bool,
                .group = Interface,
                .default_int = false,
                .label = "High contrast GUI",
                .description = "Use a high contrast colour scheme.",
            };
        case Preference::ShowInstanceName:
            return {
                .key = "show-instance-name",
                .type = Bool,
                .group = Interface,
                .default_int = false,
                .label = "Show instance name",
                .description = "Show the name of the instance in the top panel GUI.",
            };
        case Preference::ShowLufsMeter:
            return {
                .key = "show-lufs-meter",
                .type = Bool,
                .group = Interface,
                .default_int = false,
                .label = "Show Loudness (LUFS) meter",
                .description = "Show the loudness (LUFS) meter and readouts in the top panel GUI.",
            };
        case Preference::ShowCutoffInSemitones:
            return {
                .key = "show-cutoff-in-semitones",
                .type = Bool,
                .group = Interface,
                .default_int = false,
                .label = "Show filter/EQ cutoff in semitones",
                .description =
                    "Display filter and EQ cutoff/centre frequency parameters in semitones instead of Hz.",
            };
        case Preference::DefaultBackgroundForMixedLibraries:
            return {
                .key = "default-background-for-mixed-libraries",
                .type = Bool,
                .group = Interface,
                .default_int = false,
                .label = "Use Floe's background when layers use different libraries",
                .description =
                    "When layers use Instruments from different libraries, show Floe's default background behind every layer on the Layers page rather than each layer's own library background.",
            };

        case Preference::AutosaveIntervalSeconds:
            return {
                .key = "autosave-interval-seconds",
                .type = Int,
                .group = Autosave,
                .min = 1,
                .max = 60 * 60,
                .default_int = 10,
                .label = "Autosave interval (seconds)",
                .description = "The interval in seconds between autosaves.",
            };
        case Preference::MaxAutosavesPerInstance:
            return {
                .key = "max-autosaves-per-instance",
                .type = Int,
                .group = Autosave,
                .min = 1,
                .max = 100,
                .default_int = 16,
                .label = "Max autosaves per instance",
                .description =
                    "The maximum number of autosaves to keep per instance. Older autosaves will be deleted when this limit is reached.",
            };
        case Preference::AutosaveDeleteAfterDays:
            return {
                .key = "autosave-delete-after-days",
                .type = Int,
                .group = Autosave,
                .min = 1,
                .max = 365,
                .default_int = 7,
                .label = "Autosave delete after days",
                .description = "The number of days after which autosaves will be deleted.",
            };

        case Preference::CheckForUpdates:
            return {
                .key = "check-for-updates",
                .type = Bool,
                .group = Updates,
                .default_int = true,
                .label = "Check for updates",
                .description = "Check if there's a new version of Floe available at startup",
            };
        case Preference::CheckForBetaUpdates:
            return {
                .key = "check-for-beta-updates",
                .type = Bool,
                .group = Updates,
                .default_int = false,
                .label = "Include beta versions when checking for updates",
                .description =
                    "When checking for updates, include beta versions in addition to stable releases",
            };

        case Preference::OnlineReportingDisabled:
            return {
                .key = "online_reporting_disabled",
                .type = Bool,
                .group = General,
                .default_int = false,
                .label = "Disable anonymous error reports",
                .description =
                    "Stop Floe sending anonymous data. Otherwise, if an error occurs, Floe sends data about the error, your system, and Floe's state to a server. It also sends data points about when a session starts and ends, for determining software health.",
            };
        case Preference::ExperimentalParams:
            return {
                .key = "experimental-params",
                .type = Bool,
                .group = General,
                .default_int = false,
                .label = "Experimental parameters",
                .description =
                    "Enable experimental parameters. These are not yet finalised and may change or be removed. It is not recommended saving presets when in this mode.",
            };
        case Preference::AbbreviatedParamNames:
            return {
                .key = "abbreviated-param-names",
                .type = Bool,
                .group = General,
                .default_int = false,
                .label = "Abbreviate parameter names in DAW",
                .description =
                    "Enable short parameters names in the DAW. e.g. instead of \"Effect Distortion On\", show \"FxDs On\". Restarting your DAW might be required for this change to take effect.",
            };

        case Preference::ExtraLibrariesFolder:
            return {
                .key = "extra-libraries-folder",
                .type = Path,
                .group = Folders,
                .default_description = "none",
                .multiple_values = true,
                .label = "Extra Libraries Folder",
                .description =
                    "A folder to look for sample libraries in, as well as the default one. Subfolders are included.",
            };
        case Preference::ExtraPresetsFolder:
            return {
                .key = "extra-presets-folder",
                .type = Path,
                .group = Folders,
                .default_description = "none",
                .multiple_values = true,
                .label = "Extra Presets Folder",
                .description =
                    "A folder to look for presets in, as well as the default one. Subfolders are included.",
            };
        case Preference::LibrariesInstallLocation:
            return {
                .key = "libraries-install-location",
                .type = Path,
                .group = Folders,
                .default_description = "the default sample library folder",
                .label = "Libraries Install Location",
                .description =
                    "Where packages install sample libraries. It must be the default sample library folder or one of your extra ones.",
            };
        case Preference::PresetsInstallLocation:
            return {
                .key = "presets-install-location",
                .type = Path,
                .group = Folders,
                .default_description = "the default preset folder",
                .label = "Presets Install Location",
                .description =
                    "Where packages install presets. It must be the default preset folder or one of your extra ones.",
            };

        case Preference::DefaultPreset:
            return {
                .key = "default-preset",
                .type = Path,
                .group = Presets,
                .default_description = "none",
                .label = "Default Preset",
                .description =
                    "The preset loaded when you open a new instance of Floe. Set one by right-clicking a preset in the preset browser.",
            };
        case Preference::PresetAuthor:
            return {
                .key = "preset-author",
                .type = Text,
                .group = Presets,
                .max_size = k_max_preset_author_size,
                .default_text = "Unknown",
                .label = "Preset author",
                .description =
                    "The author name filled in for you when you save a preset. Floe updates it to the last one you used.",
            };

        case Preference::SuggestedDefaultPreset:
            return {
                .key = "suggested-default-preset",
                .type = Path,
                .group = ManagedByFloe,
                .default_description = "none",
                .label = "Suggested Default Preset",
                .description =
                    "A default preset suggested by the most recently installed preset bank. It's used if you haven't set a default preset.",
            };
        case Preference::FavouriteInstrument:
            return {
                .key = "favourite-instrument-v2",
                .type = Int,
                .group = ManagedByFloe,
                .min = SmallestRepresentableValue<s64>(),
                .max = LargestRepresentableValue<s64>(),
                .default_description = "none",
                .multiple_values = true,
                .label = "Favourite instrument",
                .description = "The identifier of an Instrument you've marked as a favourite.",
            };
        case Preference::FavouriteIr:
            return {
                .key = "favourite-ir-v2",
                .type = Int,
                .group = ManagedByFloe,
                .min = SmallestRepresentableValue<s64>(),
                .max = LargestRepresentableValue<s64>(),
                .default_description = "none",
                .multiple_values = true,
                .label = "Favourite impulse response",
                .description = "The identifier of an impulse response you've marked as a favourite.",
            };
        case Preference::FavouritePreset:
            return {
                .key = "favourite-preset-v2",
                .type = Int,
                .group = ManagedByFloe,
                .min = SmallestRepresentableValue<s64>(),
                .max = LargestRepresentableValue<s64>(),
                .default_description = "none",
                .multiple_values = true,
                .label = "Favourite preset",
                .description = "The identifier of a preset you've marked as a favourite.",
            };

        case Preference::ObsoleteWindowWidth:
            return {
                .key = "window-width",
                .type = Int,
                .group = Obsolete,
                .max = LargestRepresentableValue<u16>(),
                .default_description = "none",
                .label = "Window width",
                .description =
                    "The width of Floe's window in pixels. It's used only until the window is next resized.",
            };
        case Preference::ObsoleteKeyboardOctave:
            return {
                .key = "gui-keyboard-octave",
                .type = Int,
                .group = Obsolete,
                .min = -10,
                .max = 10,
                .default_description = "none",
                .label = "On-screen keyboard octave",
                .description =
                    "The octave of the on-screen keyboard. Floe now remembers this outside the preferences file.",
            };
        case Preference::ObsoleteShowKeyboard:
            return {
                .key = "show-keyboard",
                .type = Bool,
                .group = Obsolete,
                .default_description = "none",
                .label = "Show on-screen keyboard",
                .description = "Has no effect.",
            };
        case Preference::ObsoleteBrowserMode:
            return {
                .key = "browser-mode",
                .type = Int,
                .group = Obsolete,
                .max = LargestRepresentableValue<u8>(),
                .default_description = "none",
                .label = "Browser mode",
                .description =
                    "Whether browsers were last in Browse or Filter mode. Floe now remembers this outside the preferences file.",
            };
        case Preference::ObsoleteBrowserFilterMode:
            return {
                .key = "browser-filter-mode",
                .type = Int,
                .group = Obsolete,
                .max = LargestRepresentableValue<u8>(),
                .default_description = "none",
                .label = "Browser filter mode",
                .description =
                    "How browsers combine filters. Floe now remembers this outside the preferences file.",
            };
        case Preference::ObsoleteIgnoreUpdatesUntilAfter:
            return {
                .key = "ignore-updates-until-after",
                .type = Text,
                .group = Obsolete,
                .max_size = 64,
                .default_description = "none",
                .label = "Ignored update",
                .description =
                    "The last new version you chose to ignore. Floe now remembers this outside the preferences file.",
            };
        case Preference::ObsoleteDefaultCcParamMappings:
            return {
                .key = "default-cc-param-mappings",
                .type = Bool,
                .group = Obsolete,
                .default_description = "none",
                .label = "Default MIDI CC mappings",
                .description =
                    "Whether new instances start with Floe's own MIDI CC mappings. Replaced by the performance-controls-defaults section.",
            };
        case Preference::ObsoleteFavouriteInstrument:
            return {
                .key = "favourite-instrument",
                .type = Int,
                .group = Obsolete,
                .min = SmallestRepresentableValue<s64>(),
                .max = LargestRepresentableValue<s64>(),
                .default_description = "none",
                .multiple_values = true,
                .label = "Favourite instrument",
                .description = "Replaced by favourite-instrument-v2.",
            };
        case Preference::ObsoleteFavouriteIr:
            return {
                .key = "favourite-ir",
                .type = Int,
                .group = Obsolete,
                .min = SmallestRepresentableValue<s64>(),
                .max = LargestRepresentableValue<s64>(),
                .default_description = "none",
                .multiple_values = true,
                .label = "Favourite impulse response",
                .description = "Replaced by favourite-ir-v2.",
            };
        case Preference::ObsoleteFavouritePreset:
            return {
                .key = "favourite-preset",
                .type = Int,
                .group = Obsolete,
                .min = SmallestRepresentableValue<s64>(),
                .max = LargestRepresentableValue<s64>(),
                .default_description = "none",
                .multiple_values = true,
                .label = "Favourite preset",
                .description = "Replaced by favourite-preset-v2.",
            };
        case Preference::Count: break;
    }
    PanicIfReached();
}

PreferenceInfo InfoForPreference(PerformanceControlsPreference preference) {
    using enum PreferenceType;
    constexpr auto k_group = PreferenceGroup::General;
    switch (preference) {
        case PerformanceControlsPreference::Name:
            return {
                .key = "name",
                .type = Text,
                .group = k_group,
                .max_size = k_max_performance_profile_name_size,
                .default_description = "none",
                .label = "Profile name",
                .description =
                    "The profile's name in the Profiles menu. Required for a profile, and not used for the defaults.",
            };
        case PerformanceControlsPreference::ResetOnTransport:
            return {
                .key = "reset-on-transport",
                .type = Bool,
                .group = k_group,
                .default_int = true,
                .label = "Reset on transport",
                .description =
                    "Go back to the start of the seed's random sequence whenever you press play in your DAW, so each playback sounds the same.",
            };
        case PerformanceControlsPreference::MpeEnabled:
            return {
                .key = "mpe-enabled",
                .type = Bool,
                .group = k_group,
                .default_int = false,
                .label = "MPE",
                .description = "Treat incoming MIDI as MPE: pitch bend, pressure and slide for each note.",
            };
        case PerformanceControlsPreference::MpeSmoothingMs:
            return {
                .key = "mpe-smoothing-ms",
                .type = Int,
                .group = k_group,
                .min = 0,
                .max = 500,
                .default_int = 30,
                .label = "MPE smoothing",
                .description = "How long each note's pressure and slide take to change, in milliseconds.",
            };
        case PerformanceControlsPreference::ResetKeyswitch:
            return {
                .key = "reset-keyswitch",
                .type = Int,
                .group = k_group,
                .min = 0,
                .max = 127,
                .default_description = "none",
                .label = "Reset keyswitch",
                .description =
                    "The MIDI note that goes back to the start of the seed's random sequence. Leave this out to have no keyswitch.",
            };
        case PerformanceControlsPreference::Seed:
            return {
                .key = "seed",
                .type = Int,
                .group = k_group,
                .min = 0,
                .max = 99,
                .default_int = 0,
                .label = "Seed",
                .description = "Which random sequence Floe uses.",
            };
        case PerformanceControlsPreference::Count: break;
    }
    PanicIfReached();
}

String PreferenceKey(Preference preference) { return InfoForPreference(preference).key; }
String PreferenceKey(PerformanceControlsPreference preference) { return InfoForPreference(preference).key; }

bool IsUsablePathPreference(String value) {
    return value.size <= 8000 && path::IsAbsolute(value) && IsValidUtf8(value);
}

static prefs::Descriptor DescriptorForInfo(PreferenceInfo const& info) {
    prefs::Descriptor result {
        .key = info.key,
        .value_requirements = prefs::ValueType::Bool,
        .default_value = false,
        .gui_label = info.label,
        .long_description = info.description,
    };

    switch (info.type) {
        case PreferenceType::Bool: {
            result.default_value = info.default_int.ValueOr(0) != 0;
            break;
        }
        case PreferenceType::Int: {
            result.value_requirements = prefs::Descriptor::IntRequirements {
                .validator =
                    [min = info.min, max = info.max](s64& value) {
                        value = Clamp(value, min, max);
                        return true;
                    },
            };
            result.default_value = info.default_int.ValueOr(0);
            break;
        }
        case PreferenceType::Text: {
            result.value_requirements = prefs::Descriptor::StringRequirements {
                .validator = [max_size = info.max_size](
                                 String& value) { return value.size <= max_size && IsValidUtf8(value); },
            };
            result.default_value = info.default_text;
            break;
        }
        case PreferenceType::Path: {
            result.value_requirements = prefs::Descriptor::StringRequirements {
                .validator = [](String& value) { return IsUsablePathPreference(value); },
            };
            result.default_value = String {nullptr, 0xdeadc0de};
            break;
        }
    }

    return result;
}

prefs::Descriptor PreferenceDescriptor(Preference preference) {
    return DescriptorForInfo(InfoForPreference(preference));
}

static bool IsPerformanceControlsSection(String section) {
    return section == k_performance_controls_defaults_section ||
           (section.size > k_performance_profile_section_prefix.size + 1 &&
            StartsWithSpan(section, k_performance_profile_section_prefix) &&
            section[k_performance_profile_section_prefix.size] == '.');
}

Optional<PreferenceInfo> FindPreferenceInfo(prefs::Key const& key) {
    switch (key.tag) {
        case prefs::KeyType::GlobalString: {
            for (auto const preference : EnumIterator<Preference>())
                if (auto const info = InfoForPreference(preference); info.key == key.Get<String>())
                    return info;
            break;
        }
        case prefs::KeyType::GlobalInt: break;
        case prefs::KeyType::Sectioned: {
            auto const& sectioned = key.Get<prefs::SectionedKey>();
            if (!IsPerformanceControlsSection(sectioned.section)) break;
            auto const name = sectioned.key.TryGet<String>();
            if (!name) break;
            for (auto const preference : EnumIterator<PerformanceControlsPreference>())
                if (auto const info = InfoForPreference(preference); info.key == *name) return info;
            break;
        }
    }
    return k_nullopt;
}

bool IsKnownPreferenceKey(prefs::Key const& key) {
    if (FindPreferenceInfo(key)) return true;
    if (auto const sectioned = key.TryGet<prefs::SectionedKey>()) {
        if (sectioned->section == k_obsolete_cc_to_param_id_section) return true;
        if (auto const name = sectioned->key.TryGet<String>())
            return IsPerformanceControlsSection(sectioned->section) &&
                   StartsWithSpan(*name, k_performance_controls_cc_key_prefix);
    }
    return false;
}

// The same rules that apply when a value is read: it's usable if validating it neither rejects nor changes
// it.
static bool IsValueUsable(PreferenceInfo const& info, prefs::ValueUnion const& value) {
    return prefs::ValidatedOrDefault(value, DescriptorForInfo(info)).value == value;
}

Span<prefs::FileProblem> FindPreferencesFileProblems(String file_data, Arena& arena) {
    using ProblemType = prefs::FileProblem::Type;
    ArrayList<prefs::FileProblem> problems {};

    prefs::ForEachKeyValueLine(
        file_data,
        [&](prefs::Key const& key, Optional<prefs::ValueUnion> const& value) {
            Optional<ProblemType> type {};
            if (auto const info = FindPreferenceInfo(key)) {
                if (info->group != PreferenceGroup::Obsolete && value && !IsValueUsable(*info, *value))
                    type = ProblemType::InvalidValue;
            } else if (auto const sectioned = key.TryGet<prefs::SectionedKey>()) {
                if (auto const name = sectioned->key.TryGet<String>())
                    if (auto const global = FindPreferenceInfo(*name);
                        global && global->group != PreferenceGroup::Obsolete)
                        type = ProblemType::MisplacedKey;
            }

            if (type) Append(problems, arena, {.type = *type, .key = prefs::CloneKey(key, arena)});
        });

    return problems.Items();
}

ErrorCodeOr<void> DescribePreferencesFileProblem(prefs::FileProblem const& problem, Writer& writer) {
    auto const key_name = ({
        String k {};
        if (auto const global = problem.key.TryGet<String>())
            k = *global;
        else if (auto const sectioned = problem.key.TryGet<prefs::SectionedKey>())
            k = sectioned->key.Get<String>();
        k;
    });
    TRY(FormatToWriter(writer, "{} "_s, key_name));
    switch (problem.type) {
        case prefs::FileProblem::Type::InvalidValue: {
            if (auto const sectioned = problem.key.TryGet<prefs::SectionedKey>())
                TRY(FormatToWriter(writer, "in [{}] "_s, sectioned->section));
            auto const info = FindPreferenceInfo(problem.key);
            ASSERT(info);
            switch (info->type) {
                case PreferenceType::Bool: return writer.WriteChars("must be true or false."_s);
                case PreferenceType::Int:
                    return FormatToWriter(writer,
                                          "must be a whole number from {} to {}."_s,
                                          info->min,
                                          info->max);
                case PreferenceType::Text:
                    return FormatToWriter(writer, "must be text of up to {} bytes."_s, info->max_size);
                case PreferenceType::Path: return writer.WriteChars("must be a full path."_s);
            }
            break;
        }
        case prefs::FileProblem::Type::MisplacedKey:
            return FormatToWriter(writer,
                                  "does nothing in the [{}] section. Move it to the top of the file."_s,
                                  problem.key.Get<prefs::SectionedKey>().section);
    }
    PanicIfReached();
}

static ErrorCodeOr<void> CheckPreferenceInfos(tests::Tester& tester, Span<PreferenceInfo const> infos) {
    for (auto const [index, info] : Enumerate(infos)) {
        CAPTURE(info.key);
        CHECK(info.key.size && info.key.size <= prefs::k_max_key_size);
        CHECK(info.label.size);
        CHECK(info.description.size);
        CHECK(info.default_int || info.default_text.size || info.default_description.size);
        if (info.type == PreferenceType::Int) {
            CHECK(info.min < info.max);
            if (info.default_int) CHECK(*info.default_int >= info.min && *info.default_int <= info.max);
        }
        if (info.type == PreferenceType::Text) CHECK(info.max_size);
        for (auto const& other : infos.SubSpan(0, index))
            CHECK(other.key != info.key);
    }
    return k_success;
}

TEST_CASE(TestPreferenceDescriptors) {
    SUBCASE("information is complete and keys are unique") {
        ArrayList<PreferenceInfo> infos {};
        for (auto const preference : EnumIterator<Preference>())
            Append(infos, tester.scratch_arena, InfoForPreference(preference));
        TRY(CheckPreferenceInfos(tester, infos.Items()));

        Clear(infos);
        for (auto const preference : EnumIterator<PerformanceControlsPreference>())
            Append(infos, tester.scratch_arena, InfoForPreference(preference));
        TRY(CheckPreferenceInfos(tester, infos.Items()));
    }

    SUBCASE("defaults pass their own validation") {
        for (auto const preference : EnumIterator<Preference>()) {
            auto const info = InfoForPreference(preference);
            if (!info.default_int && !info.default_text.size) continue;
            CAPTURE(info.key);
            auto const descriptor = PreferenceDescriptor(preference);
            CHECK(prefs::ValidatedOrDefault(descriptor.default_value, descriptor).value ==
                  descriptor.default_value);
        }
    }

    SUBCASE("integers are clamped") {
        auto const descriptor = PreferenceDescriptor(Preference::MaxAutosavesPerInstance);
        CHECK_EQ(prefs::ValidatedOrDefault((s64)1000, descriptor).value.Get<s64>(), 100);
        CHECK_EQ(prefs::ValidatedOrDefault((s64)-1, descriptor).value.Get<s64>(), 1);
    }

    SUBCASE("known keys") {
        CHECK(IsKnownPreferenceKey("show-tooltips"_s));
        CHECK(!IsKnownPreferenceKey("show-tooltip"_s));
        CHECK(!IsKnownPreferenceKey((s64)1));
        CHECK(IsKnownPreferenceKey(prefs::SectionedKey {"performance-controls-defaults"_s, "seed"_s}));
        CHECK(IsKnownPreferenceKey(prefs::SectionedKey {"performance-profile.a1b2c3"_s, "cc-1"_s}));
        CHECK(!IsKnownPreferenceKey(prefs::SectionedKey {"performance-profile.a1b2c3"_s, "show-tooltips"_s}));
        CHECK(!IsKnownPreferenceKey(prefs::SectionedKey {"other"_s, "seed"_s}));
    }

    return k_success;
}

TEST_CASE(TestPreferencesFileProblems) {
    auto const descriptions = [&](String file_data) {
        AllocatingWriter writer {tester.scratch_arena};
        for (auto const& problem : FindPreferencesFileProblems(file_data, tester.scratch_arena)) {
            MUST(DescribePreferencesFileProblem(problem, writer.writer));
            MUST(writer.writer.WriteChar('\n'));
        }
        return writer.ToOwnedString();
    };

    SUBCASE("valid files have none") {
        CHECK_EQ(descriptions(""_s), ""_s);
        CHECK_EQ(descriptions("; comment\r\n"
                              "show-tooltips = FALSE\r\n"
                              "autosave-interval-seconds = 3600\n"
                              "preset-author = true\n"
                              "favourite-preset-v2 = -123456789\n"
                              "key-from-a-newer-version = ?\n"
                              "browser-mode = obsolete\n"
                              "[performance-controls-defaults]\n"
                              "seed = 3\n"
                              "cc-1 = macro.1\n"
                              "[section-from-a-newer-version]\n"
                              "key = 1\n"_s),
                 ""_s);
    }

    SUBCASE("invalid values") {
        CHECK_EQ(descriptions("\n"
                              "online_reporting_disabled = yes\n"
                              "max-autosaves-per-instance = 101\n"
                              "default-preset = Strings.floe-preset\n"
                              "[performance-profile.abc]\n"
                              "seed = high\n"_s),
                 "online_reporting_disabled must be true or false.\n"
                 "max-autosaves-per-instance must be a whole number from 1 to 100.\n"
                 "default-preset must be a full path.\n"
                 "seed in [performance-profile.abc] must be a whole number from 0 to 99.\n"_s);
    }

    SUBCASE("a setting added to the end of a file that ends with a section") {
        CHECK_EQ(
            descriptions("[performance-controls-defaults]\n"
                         "seed = 3\n"
                         "show-tooltips = false\n"_s),
            "show-tooltips does nothing in the [performance-controls-defaults] section. Move it to the top of the file.\n"_s);
    }

    SUBCASE("updated when the file changes or a value is set") {
        auto const filepath = tests::TempFilename(tester);
        TRY(WriteFile(filepath, "show-tooltips = no\nhigh-contrast-gui = no\n"_s));

        prefs::Preferences prefs;
        CHECK(prefs::Init(prefs, Array {(String)filepath}));
        DEFER { prefs::Deinit(prefs); };
        CHECK_EQ(prefs.file_problems.size, 2u);

        auto const version = prefs.file_problems_version;
        prefs::SetValue(prefs, "show-tooltips"_s, false);
        REQUIRE_EQ(prefs.file_problems.size, 1u);
        CHECK(prefs.file_problems[0].key == prefs::Key {"high-contrast-gui"_s});
        CHECK_NEQ(prefs.file_problems_version, version);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterPreferenceDescriptorsTests) {
    REGISTER_TEST(TestPreferenceDescriptors);
    REGISTER_TEST(TestPreferencesFileProblems);
}
