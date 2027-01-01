// Copyright 2024-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "paths.hpp"

#include "base/os/filesystem.hpp"
#include "base/testing/test_framework.hpp"

#include "shared/descriptors/preference_descriptors.hpp"

#include "error_reporting.hpp"

static Span<String> PossiblePrefFilePaths(Arena& arena) {
    BoundedArray<String, 4> result {};

    // Best path
    {
        String error_log {};
        Append(result, PreferencesFilepath(&error_log));
        if (error_log.size) {
            ReportError(ErrorLevel::Warning,
                        SourceLocationHash(),
                        "Failed to get known preferences directory\n{}",
                        error_log);
        }
    }

    // Paths that Mirage used.
    // Some of these are actually a bit problematic for reading/writing due to permissions but it doesn't
    // matter for this case. We're just doing our best to retain any existing preferences.
    if (!FloeHomeOverride()) {
        auto add_path = [&](KnownDirectoryType known_dir, Span<String const> sub_paths, String filename) {
            Append(result,
                   KnownDirectoryWithSubdirectories(arena,
                                                    known_dir,
                                                    sub_paths,
                                                    filename,
                                                    {.create = false, .error_log = nullptr}));
        };

        // Mirage used its per-user file if it existed, and only fell back to the global one otherwise.

        // ~/AppData/Local/FrozenPlain/Mirage/mirage.json
        // ~/Music/Audio Music Apps/Plug-In Settings/FrozenPlain/mirage.json
        {
            BoundedArray<String, 2> sub_paths;
            Append(sub_paths, "FrozenPlain"_s);
            if constexpr (IS_WINDOWS) Append(sub_paths, "Mirage"_s);
            add_path(KnownDirectoryType::MiragePreferences, sub_paths, "mirage.json"_s);
        }

        // macOS had an additional possible path.
        // ~/Library/Application Support/FrozenPlain/Mirage/mirage.json
        if constexpr (IS_MACOS) {
            add_path(KnownDirectoryType::MiragePreferencesAlternate,
                     Array {"FrozenPlain"_s, "Mirage"},
                     "mirage.json");
        }

        // C:/ProgramData/FrozenPlain/Mirage/Settings/mirage.json
        // /Library/Application Support/FrozenPlain/Mirage/Settings/mirage.json
        add_path(KnownDirectoryType::MirageGlobalPreferences,
                 Array {"FrozenPlain"_s, "Mirage", "Settings"},
                 "mirage.json"_s);
    }

    return arena.Clone(result.Items());
}

static String AlwaysScannedFolder(ScanFolderType type, Arena& allocator, bool create) {
    auto const dir_type = ({
        FloeKnownDirectoryType d {};
        switch (type) {
            case ScanFolderType::Libraries: d = FloeKnownDirectoryType::Libraries; break;
            case ScanFolderType::Presets: d = FloeKnownDirectoryType::Presets; break;
            case ScanFolderType::Count: PanicIfReached();
        }
        d;
    });
    Array<char, 500> error_log_storage;
    FixedWriter error_log {error_log_storage};
    auto const result = FloeKnownDirectory(allocator,
                                           dir_type,
                                           k_nullopt,
                                           {.create = create, .error_log = &error_log.writer});
    if (error_log.WrittenString().size) {
        ReportError(ErrorLevel::Warning,
                    HashFnv1a("always scanned folder") + ToInt(dir_type),
                    "Failed to get always scanned folder\n{}",
                    error_log.WrittenString());
    }
    return result;
}

FloePaths CreateFloePaths(Arena& arena, bool create_folders) {
    auto const possible_prefs_paths = PossiblePrefFilePaths(arena);

    FloePaths result {
        .preferences_path = possible_prefs_paths[0],
        .possible_preferences_paths = possible_prefs_paths,
    };

    for (auto const type : Range(ToInt(ScanFolderType::Count)))
        result.always_scanned_folder[type] = AlwaysScannedFolder((ScanFolderType)type, arena, create_folders);

    {
        Array<char, Kb(1)> error_log_storage;
        FixedWriter error_log {error_log_storage};
        result.autosave_path = FloeKnownDirectory(arena,
                                                  FloeKnownDirectoryType::Autosaves,
                                                  k_nullopt,
                                                  {.create = create_folders, .error_log = &error_log.writer});
        if (error_log.WrittenString().size) {
            ReportError(ErrorLevel::Warning,
                        HashFnv1a("autosave path"),
                        "Failed to get autosave path\n{}",
                        error_log.WrittenString());
        }
    }

    {
        Array<char, Kb(1)> error_log_storage;
        FixedWriter error_log {error_log_storage};
        result.persistent_store_path =
            FloeKnownDirectory(arena,
                               FloeKnownDirectoryType::State,
                               "persistent_store"_s,
                               {.create = create_folders, .error_log = &error_log.writer});
        if (error_log.WrittenString().size) {
            ReportError(ErrorLevel::Warning,
                        HashFnv1a("persistent store path"),
                        "Failed to get persistent store path\n{}",
                        error_log.WrittenString());
        }
    }

    return result;
}

static ErrorCodeOr<void> CheckFolderIsWritable(String folder) {
    ArenaStartingFixed<1000> scratch {PageAllocator::Instance()};
    auto seed = RandomSeed();
    auto const path =
        path::Join(scratch, Array {folder, UniqueFilename(k_temporary_directory_prefix, "", seed)});
    // The file is closed before it's deleted.
    TRY(OpenFile(path,
                 {
                     .capability = FileMode::Capability::Write,
                     .creation = FileMode::Creation::CreateNew,
                 }));
    return Delete(path, {.type = DeleteOptions::Type::File});
}

Optional<FolderProblem> FindFolderProblem(FloePaths const& paths) {
    struct Folder {
        String path;
        bool must_be_writable;
    };
    // Having libraries and presets in a read-only place is a valid setup.
    for (auto const& folder : Array {
             Folder {*path::Directory(paths.preferences_path), true},
             Folder {paths.autosave_path, true},
             Folder {paths.always_scanned_folder[ToInt(ScanFolderType::Libraries)], false},
             Folder {paths.always_scanned_folder[ToInt(ScanFolderType::Presets)], false},
         }) {
        if (auto const o =
                CreateDirectory(folder.path,
                                {.create_intermediate_directories = true, .fail_if_exists = false});
            o.HasError())
            return FolderProblem {folder.path, o.Error()};
        if (folder.must_be_writable)
            if (auto const o = CheckFolderIsWritable(folder.path); o.HasError())
                return FolderProblem {folder.path, o.Error()};
    }
    return k_nullopt;
}

prefs::Descriptor ExtraScanFolderDescriptor(FloePaths const& paths, ScanFolderType type) {
    auto result = ({
        Preference p {};
        switch (type) {
            case ScanFolderType::Presets: p = Preference::ExtraPresetsFolder; break;
            case ScanFolderType::Libraries: p = Preference::ExtraLibrariesFolder; break;
            case ScanFolderType::Count: PanicIfReached();
        }
        PreferenceDescriptor(p);
    });
    auto& requirements = result.value_requirements.Get<prefs::Descriptor::StringRequirements>();
    requirements.validator = [&paths, type](String& value) {
        if (!IsUsablePathPreference(value)) return false;
        if (path::Equal(value, paths.always_scanned_folder[ToInt(type)])) return false;
        value = path::TrimDirectorySeparatorsEnd(value);
        return true;
    };
    return result;
}

BoundedArray<String, k_max_extra_scan_folders>
ExtraScanFolders(FloePaths const& paths, prefs::Value const* value_list, ScanFolderType type) {
    auto const descriptor = ExtraScanFolderDescriptor(paths, type);
    BoundedArray<String, k_max_extra_scan_folders> folders;
    for (auto value = value_list; value; value = value->next) {
        if (folders.size == k_max_extra_scan_folders) break;
        auto const validated = prefs::ValidatedOrDefault(*value, descriptor);
        if (validated.is_default) continue;
        AppendIfNotAlreadyThere(folders, validated.value.Get<String>());
    }
    return folders;
}

prefs::Descriptor
InstallLocationDescriptor(FloePaths const& paths, prefs::PreferencesTable const& prefs, ScanFolderType type) {
    auto result = ({
        Preference p {};
        switch (type) {
            case ScanFolderType::Presets: p = Preference::PresetsInstallLocation; break;
            case ScanFolderType::Libraries: p = Preference::LibrariesInstallLocation; break;
            case ScanFolderType::Count: PanicIfReached();
        }
        PreferenceDescriptor(p);
    });
    result.default_value = paths.always_scanned_folder[ToInt(type)];
    auto& requirements = result.value_requirements.Get<prefs::Descriptor::StringRequirements>();
    requirements.validator = [&paths, &prefs, type](String& value) {
        if (!IsUsablePathPreference(value)) return false;

        // We require install locations to be part of the known folders.
        if (value == paths.always_scanned_folder[ToInt(type)]) return true;
        for (auto const& extra_folder : ExtraScanFolders(paths, prefs, type))
            if (path::Equal(value, extra_folder)) return true;
        return false;
    };
    return result;
}

TEST_CASE(TestExtraScanFolders) {
#if IS_WINDOWS
#define TEST_ROOT "C:\\"
#else
#define TEST_ROOT "/"
#endif

    FloePaths paths {};
    paths.always_scanned_folder[ToInt(ScanFolderType::Libraries)] = TEST_ROOT "always"_s;
    auto const descriptor = ExtraScanFolderDescriptor(paths, ScanFolderType::Libraries);

    prefs::Preferences preferences;
    auto const add_raw = [&](prefs::ValueUnion const& value) {
        prefs::AddValue(preferences, descriptor.key, value);
    };
    auto const folders = [&]() { return ExtraScanFolders(paths, preferences, ScanFolderType::Libraries); };

    SUBCASE("hand-edited values that aren't usable folders are skipped") {
        add_raw((s64)123);
        add_raw(true);
        add_raw("relative/folder"_s);
        add_raw(TEST_ROOT "always"_s);
        add_raw(TEST_ROOT "libraries"_s);

        auto const result = folders();
        REQUIRE_EQ(result.size, 1u);
        CHECK_EQ(result[0], TEST_ROOT "libraries"_s);

        auto const from_value_list = ExtraScanFolders(paths,
                                                      prefs::LookupValues(preferences, descriptor.key),
                                                      ScanFolderType::Libraries);
        CHECK_EQ(from_value_list.size, 1u);
    }

    SUBCASE("trailing separators don't make a second folder, and both spellings are removed together") {
        add_raw(TEST_ROOT "libraries"_s);
        add_raw(TEST_ROOT "libraries/"_s);

        auto const result = folders();
        REQUIRE_EQ(result.size, 1u);
        CHECK_EQ(result[0], TEST_ROOT "libraries"_s);

        CHECK(prefs::RemoveValue(preferences, descriptor, result[0]));
        CHECK_EQ(folders().size, 0u);
        CHECK(!prefs::LookupValues(preferences, descriptor.key));
    }

    SUBCASE("every folder is returned at the limit") {
        for (auto const folder_index : Range(k_max_extra_scan_folders + 1))
            add_raw((String)Format(tester.scratch_arena, TEST_ROOT "libraries-{}", folder_index));
        CHECK_EQ(folders().size, k_max_extra_scan_folders);
    }

#undef TEST_ROOT
    return k_success;
}

TEST_CASE(TestFindFolderProblem) {
    auto& arena = tester.scratch_arena;
    auto const root = path::Join(arena, Array {tests::TempFolderUnique(tester), "Floe"_s});

    FloePaths paths {
        .preferences_path = path::Join(arena, Array {(String)root, "Preferences"_s, "floe.ini"_s}),
        .autosave_path = path::Join(arena, Array {(String)root, "Autosaves"_s}),
    };
    paths.always_scanned_folder[ToInt(ScanFolderType::Libraries)] =
        path::Join(arena, Array {(String)root, "Libraries"_s});
    paths.always_scanned_folder[ToInt(ScanFolderType::Presets)] =
        path::Join(arena, Array {(String)root, "Presets"_s});

    // A file where our folder should be stops us creating anything, whichever user runs the tests.
    TRY(WriteFile(root, "not a folder"_s));
    auto const problem = FindFolderProblem(paths);
    REQUIRE(problem);
    CHECK_EQ(problem->folder, *path::Directory(paths.preferences_path));

    // Once it's been fixed, the folders are created.
    TRY(Delete(root, {.type = DeleteOptions::Type::File}));
    CHECK(!FindFolderProblem(paths));
    CHECK(!FindFolderProblem(paths));
    for (auto const& folder : Array {paths.autosave_path,
                                     paths.always_scanned_folder[ToInt(ScanFolderType::Libraries)],
                                     paths.always_scanned_folder[ToInt(ScanFolderType::Presets)]})
        CHECK_EQ(TRY(GetFileType(folder)), FileType::Directory);

    // Nothing is left behind.
    CHECK_EQ(TRY(FindEntriesInFolder(arena, paths.autosave_path, {})).size, 0u);

    return k_success;
}

TEST_REGISTRATION(RegisterPathsTests) {
    REGISTER_TEST(TestExtraScanFolders);
    REGISTER_TEST(TestFindFolderProblem);
}
