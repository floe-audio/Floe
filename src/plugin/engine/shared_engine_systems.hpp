// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/foundation.hpp"
#include "utils/thread_extra/async_operation.hpp"
#include "utils/thread_extra/thread_pool.hpp"

#include "common_infrastructure/paths.hpp"
#include "common_infrastructure/persistent_store.hpp"
#include "common_infrastructure/preferences.hpp"
#include "common_infrastructure/sample_library/server/sample_library_server.hpp"
#include "common_infrastructure/sentry/sentry.hpp"

#include "check_for_update.hpp"
#include "clap/plugin.h"
#include "preset_server/preset_server.hpp"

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

    ArenaAllocator arena;
    ThreadsafeErrorNotifications error_notifications {};
    FloePaths paths;
    prefs::Preferences prefs;
    persistent_store::Store persistent_store;
    ThreadPool thread_pool;
    sample_lib_server::Server sample_library_server;
    Optional<LockableSharedMemory> shared_attributions_store {};
    PresetServer preset_server;
    check_for_update::State check_for_update_state;

    Thread polling_thread {};
    Mutex polling_mutex {};
    Atomic<u32> polling_running = 0;

    // At most one write of each file is in flight; changes made meanwhile are written once it finishes.
    AsyncOperation<prefs::FileWrite, ErrorCodeOr<void>> prefs_file_write {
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

// Main-thread. Writes changed preferences and persistent store files on the thread pool.
void WriteFilesInBackgroundIfNeeded(SharedEngineSystems& systems);
