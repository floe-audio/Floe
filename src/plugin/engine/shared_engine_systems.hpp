// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/threading/async_operation.hpp"
#include "base/threading/thread_pool.hpp"

#include "shared/app/paths.hpp"
#include "shared/app/persistent_store.hpp"
#include "shared/app/preferences.hpp"

#include "check_for_update.hpp"
#include "clap/plugin.h"
#include "servers/preset_server.hpp"
#include "servers/sample_library_server.hpp"

// Shared across plugin instances of the engine. This usually happens when the plugin is loaded multiple times
// in the host. Sometimes though, the host will load plugin instances in separate processes for
// crash-protection.

struct SharedEngineSystems {
    SharedEngineSystems();
    ~SharedEngineSystems();

    void StartPollingThreadIfNeeded();
    void AddMirageFoldersIfNeeded();

    void RegisterFloeInstance(FloeInstanceIndex index);
    void UnregisterFloeInstance(FloeInstanceIndex index);
    void RequestGuiUpdateForAllInstances();

    RecursiveMutex registered_floe_instances_mutex {};
    BoundedArray<FloeInstanceIndex, k_max_num_floe_instances> registered_floe_instances {};

    Arena arena;
    ThreadsafeErrorNotifications error_notifications {};
    FloePaths paths;
    prefs::Preferences prefs;
    Optional<ErrorCode> notified_prefs_error {};
    u32 notified_prefs_file_problems_version {};
    persistent_store::Store persistent_store;
    Optional<u16> window_width {}; // Logical pixels, not validated. Use SetWindowWidth to change it.
    ThreadPool thread_pool;
    sample_lib_server::Server sample_library_server;
    Optional<LockableSharedMemory> shared_attributions_store {};
    PresetServer preset_server;
    check_for_update::State check_for_update_state;

    Thread polling_thread {};
    Mutex polling_mutex {};
    Atomic<u32> polling_running = 0;

    // Set by anything that needs the polling thread to come round again soon rather than after its usual
    // wait. It has to be set again on every poll for as long as that is wanted.
    Atomic<bool> poll_quickly = false;

    // At most one write of each file is in flight; changes made meanwhile are written once it finishes.
    AsyncOperation<prefs::FileWrite, ErrorCodeOr<prefs::FileWriteResult>> prefs_file_write {
        .policy = AsyncOperationPolicy::InOrder,
        .work = prefs::PerformFileWrite,
        .wake = [this]() { this->RequestGuiUpdateForAllInstances(); },
    };
    AsyncOperation<persistent_store::FileWrite, ErrorCodeOr<void>> persistent_store_file_write {
        .policy = AsyncOperationPolicy::InOrder,
        .work = persistent_store::PerformFileWrite,
        .wake = [this]() { this->RequestGuiUpdateForAllInstances(); },
    };
};

enum class NotifyInstances : bool { No, Yes };

// Main-thread. Remembers the width for next time. Use NotifyInstances::Yes for all open windows to be resized
// to it.
void SetWindowWidth(SharedEngineSystems& systems, u16 logical_width, NotifyInstances notify);

// Main-thread. Resizes open windows if another process has changed the remembered width.
void PollForExternalWindowWidthChange(SharedEngineSystems& systems);

// Main-thread. Writes changed preferences and persistent store files on the thread pool.
void WriteFilesInBackgroundIfNeeded(SharedEngineSystems& systems);
