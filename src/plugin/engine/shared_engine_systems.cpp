// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "shared_engine_systems.hpp"

#include "base/foundation/foundation.hpp"
#include "base/os/misc.hpp"

#include "shared/app/error_reporting.hpp"
#include "shared/app/performance_profile.hpp"
#include "shared/descriptors/preference_descriptors.hpp"

#include "clap_interface/plugin.hpp"
#include "remembered_state.hpp"

// Polling thread. Returns true if there's a problem.
static bool UpdateFolderProblemNotification(SharedEngineSystems& systems, bool had_problem) {
    constexpr auto k_error_id = HashFnv1a("folder-problem");
    auto const problem = FindFolderProblem(systems.paths);

    // Only act on changes so that the notification doesn't come straight back after the user dismisses it.
    if (problem.HasValue() == had_problem) return had_problem;

    if (!problem) {
        systems.error_notifications.RemoveError(k_error_id);
    } else if (auto err = systems.error_notifications.BeginWriteError(k_error_id)) {
        DEFER { ThreadsafeErrorNotifications::EndWriteError(*err); };
        WriteAdvanceTruncating(err->title, "Floe can't use one of its folders"_s);
        FormatAdvanceTruncating(
            err->message,
            "Your preferences, autosaves, or newly installed libraries and presets might not be saved. Check that you have permission to write to this folder and the folders it's in: {}\nFor help, see File Locations in the documentation on floe.audio.",
            problem->folder);
        err->error_code = problem->error;
    }
    systems.RequestGuiUpdateForAllInstances();
    return problem.HasValue();
}

void SharedEngineSystems::StartPollingThreadIfNeeded() {
    if (polling_running.Load(LoadMemoryOrder::Acquire)) return;
    polling_running.Store(1, StoreMemoryOrder::Release);
    polling_thread.Start(
        [this]() {
            {
                ArenaStartingFixed<2000> scratch_arena {PageAllocator::Instance()};
                auto const o = CleanupOldLogFilesIfNeeded(scratch_arena);
                if (o.HasError())
                    LogError(ModuleName::Global, "Failed to cleanup old log files: {}", o.Error());
            }

            // Hosts that scan or validate plugins create and destroy us within moments. They'd fill the Logs
            // folder with files that are no use to anyone, so we don't write any until we've run for a
            // second.
            bool write_log_file = false;

            // While there's a problem we check regularly, so that we recover without a restart.
            constexpr f64 k_folder_check_interval_seconds = 10;
            bool checked_folders = false;
            bool has_folder_problem = false;
            TimePoint last_folder_check {};

            while (polling_running.Load(LoadMemoryOrder::Relaxed)) {
                WaitIfValueIsExpected(polling_running,
                                      1,
                                      poll_quickly.Exchange(false, RmwMemoryOrder::AcquireRelease) ? 100u
                                                                                                   : 1000u);
                {
                    registered_floe_instances_mutex.Lock();
                    DEFER { registered_floe_instances_mutex.Unlock(); };
                    for (auto index : registered_floe_instances)
                        OnPollThread(index);
                }
                check_for_update::CheckForUpdateIfNeeded(check_for_update_state);
                persistent_store::StoreActualFileModifiedTime(persistent_store);

                if (polling_running.Load(LoadMemoryOrder::Relaxed)) {
                    if (!checked_folders || (has_folder_problem && last_folder_check.SecondsFromNow() >
                                                                       k_folder_check_interval_seconds)) {
                        has_folder_problem = UpdateFolderProblemNotification(*this, has_folder_problem);
                        last_folder_check = TimePoint::Now();
                        checked_folders = true;
                    }
                    WriteQueuedLogMessages();
                    write_log_file = true;
                }
            }

            if (write_log_file) WriteQueuedLogMessages({.close_file = true});
        },
        "polling");
}

void SharedEngineSystems::AddMirageFoldersIfNeeded() {
    if constexpr (IS_LINUX) return; // Mirage didn't exist on Linux.
    if (FloeHomeOverride()) return;

    // When Mirage opens, it scans its libraries/presets folder and adds all the paths to its
    // preferences file. It's possible that Mirage hasn't been opened after libraries/presets were
    // manually installed, so we need to recreate Mirage's behaviour here.

    auto add_if_exists = [&](ScanFolderType type, String dir) {
        if (auto const o = GetFileType(dir); o.HasValue() && o.Value() == FileType::Directory)
            prefs::AddValue(prefs,
                            ExtraScanFolderDescriptor(paths, type),
                            (String)dir,
                            {.dont_send_on_change_event = true});
    };

    if constexpr (IS_WINDOWS) {
        add_if_exists(ScanFolderType::Libraries, "C:\\Users\\Public\\FrozenPlain\\Mirage\\Libraries");
        add_if_exists(ScanFolderType::Presets, "C:\\Users\\Public\\FrozenPlain\\Mirage\\Presets");
    } else if constexpr (IS_MACOS) {
        add_if_exists(ScanFolderType::Libraries, "/Library/Application Support/FrozenPlain/Mirage/Libraries");
        add_if_exists(ScanFolderType::Presets, "/Library/Application Support/FrozenPlain/Mirage/Presets");
    }

    struct MiragePath {
        ScanFolderType type;
        FloeKnownDirectoryType known_dir_type;
    };
    for (auto const p : ArrayT<MiragePath>({
             {ScanFolderType::Libraries, FloeKnownDirectoryType::MirageDefaultLibraries},
             {ScanFolderType::Presets, FloeKnownDirectoryType::MirageDefaultPresets},
         })) {
        ArenaStartingFixed<2000> path_arena {PageAllocator::Instance()};
        auto const dir = FloeKnownDirectory(path_arena, p.known_dir_type, k_nullopt, {.create = false});
        if (auto const o = GetFileType(dir); o.HasValue() && o.Value() == FileType::Directory)
            prefs::AddValue(prefs,
                            ExtraScanFolderDescriptor(paths, p.type),
                            (String)dir,
                            {.dont_send_on_change_event = true});
    }

    prefs.write_to_file_needed = true;
}

SharedEngineSystems::SharedEngineSystems()
    : arena(PageAllocator::Instance(), Kb(4))
    , paths(CreateFloePaths(arena, true))
    , prefs {.arena = PageAllocator::Instance(), .only_known_keys = true}
    , persistent_store {.filepath = paths.persistent_store_path}
    , sample_library_server(thread_pool,
                            paths.always_scanned_folder[ToInt(ScanFolderType::Libraries)],
                            error_notifications)
    , preset_server {.error_notifications = error_notifications} {
    InitBackgroundErrorReporting();
    check_for_update::Init(check_for_update_state, prefs);

    prefs.on_change = [this](prefs::Key const& key, prefs::Value const* value) {
        ASSERT(g_is_logical_main_thread);

        if (key == PreferenceKey(Preference::ExtraLibrariesFolder)) {
            sample_lib_server::SetExtraScanFolders(sample_library_server,
                                                   ExtraScanFolders(paths, value, ScanFolderType::Libraries));
        } else if (key == PreferenceKey(Preference::ExtraPresetsFolder)) {
            SetExtraScanFolders(preset_server, ExtraScanFolders(paths, value, ScanFolderType::Presets));
        }
        ErrorReportingOnPreferenceChanged(key, value);
        check_for_update::OnPreferenceChanged(check_for_update_state, key, value);

        registered_floe_instances_mutex.Lock();
        DEFER { registered_floe_instances_mutex.Unlock(); };
        for (auto index : registered_floe_instances)
            OnPreferenceChanged(index, key, value);
    };

    thread_pool.Init("global", {});

    if (auto const path_used = prefs::Init(prefs, paths.possible_preferences_paths);
        !prefs.read_error && (!path_used || *path_used != 0)) {
        // If we reach here then we can assume this is the first time Floe is run.

        if (path_used) {
            // We're assuming path[0] is Floe's prefs, and all other paths are Mirage.
            ASSERT_EQ(path::Extension(paths.possible_preferences_paths[0]), ".ini"_s);
        }

        AddMirageFoldersIfNeeded();
    }

    CopyRememberedStateFromPreferences(prefs, persistent_store);
    window_width = persistent_store::GetValueAs<u16>(persistent_store, k_window_width_store_id);

    perf_profile::MigrateIfNeeded(prefs);

    if constexpr (!PRODUCTION_BUILD) {
        ArenaStartingFixed<1000> scratch {PageAllocator::Instance()};
        auto _ = sample_lib::WriteLuaLspDefintionsFile(scratch);
    }

    sample_lib_server::SetExtraScanFolders(sample_library_server,
                                           ExtraScanFolders(paths, prefs, ScanFolderType::Libraries));

    InitPresetServer(preset_server, paths.always_scanned_folder[ToInt(ScanFolderType::Presets)]);
    SetExtraScanFolders(preset_server, ExtraScanFolders(paths, prefs, ScanFolderType::Presets));
}

SharedEngineSystems::~SharedEngineSystems() {
    if (polling_running.Load(LoadMemoryOrder::Acquire)) {
        polling_running.Store(0, StoreMemoryOrder::Release);
        WakeWaitingThreads(polling_running, NumWaitingThreads::All);
        polling_thread.Join();
    }

    ShutdownPresetServer(preset_server);

    Shutdown(prefs_file_write, thread_pool);
    Shutdown(persistent_store_file_write, thread_pool);
    prefs.on_change = {}; // Saving can load changes made by other processes.
    prefs::WriteIfNeeded(prefs);
    persistent_store::WriteIfNeeded(persistent_store);
    prefs::Deinit(prefs);

    ShutdownBackgroundErrorReporting();
}

static void NotifyInstancesOfWindowWidth(SharedEngineSystems& systems) {
    systems.registered_floe_instances_mutex.Lock();
    DEFER { systems.registered_floe_instances_mutex.Unlock(); };
    for (auto const index : systems.registered_floe_instances)
        OnWindowWidthChanged(index);
}

void SetWindowWidth(SharedEngineSystems& systems, u16 logical_width, NotifyInstances notify) {
    ASSERT(g_is_logical_main_thread);
    if (systems.window_width == logical_width) return;
    systems.window_width = logical_width;
    persistent_store::SetValue(systems.persistent_store, k_window_width_store_id, logical_width);
    if (notify == NotifyInstances::Yes) NotifyInstancesOfWindowWidth(systems);
}

void PollForExternalWindowWidthChange(SharedEngineSystems& systems) {
    ASSERT(g_is_logical_main_thread);
    auto const stored = persistent_store::GetValueAs<u16>(systems.persistent_store, k_window_width_store_id);
    if (!stored || systems.window_width == *stored) return;
    systems.window_width = *stored;
    NotifyInstancesOfWindowWidth(systems);
}

static void UpdatePrefsErrorNotification(SharedEngineSystems& systems) {
    auto const& prefs = systems.prefs;
    auto const error = prefs.read_error ? prefs.read_error : prefs.write_error;

    // Only act on changes so that the notification doesn't come straight back after the user dismisses it.
    if (error == systems.notified_prefs_error) return;
    systems.notified_prefs_error = error;

    constexpr auto k_error_id = HashFnv1a("preferences-file");
    if (!error) {
        systems.error_notifications.RemoveError(k_error_id);
    } else if (auto err = systems.error_notifications.BeginWriteError(k_error_id)) {
        DEFER { ThreadsafeErrorNotifications::EndWriteError(*err); };
        if (prefs.read_error) {
            WriteAdvanceTruncating(err->title, "Can't read your preferences"_s);
            WriteAdvanceTruncating(
                err->message,
                "Floe is using its default preferences for now. Changes you make won't be saved until this file can be read: "_s);
        } else {
            WriteAdvanceTruncating(err->title, "Can't save your preferences"_s);
            WriteAdvanceTruncating(
                err->message,
                "Changes you make will be lost when you close Floe, unless this file can be written: "_s);
        }
        WriteAdvanceTruncating(err->message, systems.paths.preferences_path);
        err->error_code = error;
    }
}

static void UpdatePrefsFileProblemsNotification(SharedEngineSystems& systems) {
    auto const& prefs = systems.prefs;
    if (prefs.file_problems_version == systems.notified_prefs_file_problems_version) return;
    systems.notified_prefs_file_problems_version = prefs.file_problems_version;

    constexpr auto k_error_id = HashFnv1a("preferences-file-problems");
    if (!prefs.file_problems.size) {
        systems.error_notifications.RemoveError(k_error_id);
        return;
    }

    if (auto err = systems.error_notifications.BeginWriteError(k_error_id)) {
        DEFER { ThreadsafeErrorNotifications::EndWriteError(*err); };
        constexpr usize k_max_shown = 3;
        WriteAdvanceTruncating(err->title, "Mistakes in your preferences file"_s);
        ArenaStartingFixed<1000> scratch {PageAllocator::Instance()};
        AllocatingWriter message {scratch};
        for (auto const& problem :
             prefs.file_problems.SubSpan(0, Min(prefs.file_problems.size, k_max_shown))) {
            MUST(DescribePreferencesFileProblem(problem, message.writer));
            MUST(message.writer.WriteChar('\n'));
        }
        if (prefs.file_problems.size > k_max_shown)
            MUST(FormatToWriter(message.writer, "And {} more.\n", prefs.file_problems.size - k_max_shown));
        WriteAdvanceTruncating(err->message, WhitespaceStrippedEnd(message.WrittenString()));
    }
}

void WriteFilesInBackgroundIfNeeded(SharedEngineSystems& systems) {
    ASSERT(g_is_logical_main_thread);
    auto& thread_pool = systems.thread_pool;

    if (auto const done = TryCollect(systems.prefs_file_write, thread_pool))
        prefs::OnFileWriteFinished(systems.prefs, done->request, done->result);
    if (!PendingRequest(systems.prefs_file_write) && prefs::FileWriteDue(systems.prefs)) {
        auto& pending = NewRequest(systems.prefs_file_write);
        pending.request = *prefs::TakeFileWriteIfNeeded(systems.prefs, pending.arena);
        Submit(systems.prefs_file_write, thread_pool, pending);
    }
    UpdatePrefsErrorNotification(systems);
    UpdatePrefsFileProblemsNotification(systems);

    if (auto const done = TryCollect(systems.persistent_store_file_write, thread_pool);
        done && done->result.HasError())
        persistent_store::ReportFileWriteError(done->result.Error());
    if (!PendingRequest(systems.persistent_store_file_write) &&
        systems.persistent_store.write_to_file_needed) {
        auto& pending = NewRequest(systems.persistent_store_file_write);
        pending.request = *persistent_store::TakeFileWriteIfNeeded(systems.persistent_store, pending.arena);
        Submit(systems.persistent_store_file_write, thread_pool, pending);
    }
}

void SharedEngineSystems::RequestGuiUpdateForAllInstances() {
    registered_floe_instances_mutex.Lock();
    DEFER { registered_floe_instances_mutex.Unlock(); };
    for (auto const index : registered_floe_instances)
        RequestGuiUpdate(index);
}

void SharedEngineSystems::RegisterFloeInstance(FloeInstanceIndex index) {
    registered_floe_instances_mutex.Lock();
    DEFER { registered_floe_instances_mutex.Unlock(); };
    ASSERT(!Contains(registered_floe_instances, index));
    Append(registered_floe_instances, index);
}

void SharedEngineSystems::UnregisterFloeInstance(FloeInstanceIndex index) {
    registered_floe_instances_mutex.Lock();
    DEFER { registered_floe_instances_mutex.Unlock(); };
    auto const num_removed = RemoveValueSwapLast(registered_floe_instances, index);
    ASSERT_EQ(num_removed, 1u);
}
