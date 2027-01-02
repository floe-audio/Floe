// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sample_library_server.hpp"

#include <xxhash.h>

#include "base/diagnostics/debug.hpp"
#include "base/foundation/foundation.hpp"
#include "base/os/filesystem.hpp"
#include "base/os/reader.hpp"
#include "base/os/threading.hpp"
#include "base/testing/test_framework.hpp"

#include "shared/app/common_errors.hpp"
#include "shared/sample_library/audio_file.hpp"
#include "shared/sample_library/library_id_cache.hpp"
#include "shared/sample_library/sample_library.hpp"

#include "build_resources/embedded_files.h"

namespace sample_lib_server {

using namespace detail;
constexpr String k_trace_category = "SLS";
constexpr u32 k_trace_colour = 0xfcba03;

// server-thread
static void NotifyAllChannelsOfLibraryChange(Server& server, sample_lib::LibraryId library_id) {
    server.channels.Use([&](ArenaList<AsyncCommsChannel>& channels) {
        for (auto& c : channels)
            if (c.used.Load(LoadMemoryOrder::Relaxed)) c.library_changed_callback(library_id);
    });
}

// server-thread. Returns true if libraries are still scanning.
static bool UpdateLibraryJobs(Server& server, Arena& scratch_arena, Optional<DirectoryWatcher>& watcher) {
    ASSERT_EQ(CurrentThreadId(), server.server_thread_id);
    ZoneNamed(outer, true);

    // Used only by the non-production preset_tool id cache below to detect changes.
    [[maybe_unused]] auto const libraries_hash = [&]() {
        auto h = HashInitFnv1a();
        for (auto& node : server.libraries) {
            HashUpdateFnv1a(h, node.value.lib->id);
            HashUpdateFnv1a(h, node.value.lib->id_string.ToConstByteSpan());
        }
        return h;
    };
    [[maybe_unused]] u64 libraries_hash_before {};
    if constexpr (!PRODUCTION_BUILD) libraries_hash_before = libraries_hash();

    usize num_results_handled = 0;

    while (auto const r = PopCompletedScanFolderResult(server.scan_folders)) {
        ++num_results_handled;
        auto const error_id = HashMultiple(Array {"sls-scan-folder"_s, r->path});

        if (!r->outcome.HasError()) {
            server.error_notifications.RemoveError(error_id);
        } else {
            auto const is_always_scanned_folder = IsAlwaysScannedFolder(server.scan_folders, r->path);
            if (!(is_always_scanned_folder && r->outcome.Error() == FilesystemError::PathDoesNotExist)) {
                if (auto err = server.error_notifications.BeginWriteError(error_id)) {
                    DEFER { server.error_notifications.EndWriteError(*err); };
                    WriteAdvanceTruncating(err->title, "Failed to scan library folder"_s);
                    WriteAdvanceTruncating(err->message, r->path);
                    err->error_code = r->outcome.Error();
                }
            }
        }
    }

    while (auto r = PopCompletedLibraryReadResult(server.scan_folders)) {
        ++num_results_handled;
        if (!r->library) continue; // The library was a duplicate.

        auto const& outcome = *r->library;

        auto const error_id = HashMultiple(Array {"sls-read-lib"_s, r->path});

        switch (outcome.tag) {
            case ResultType::Value: {
                auto lib = outcome.GetFromTag<ResultType::Value>();
                TracyMessageEx({k_trace_category, k_trace_colour, {}},
                               "adding new library {}",
                               path::Filename(r->path));

                auto const is_replaced_by_lib = [&](sample_lib::Library const& existing) {
                    if (path::Equal(existing.path, lib->path)) return true;
                    return existing.id == lib->id && existing.revision <= lib->revision;
                };

                // Check if we actually want this library.
                bool const existing_is_newer = ({
                    bool newer = false;
                    for (auto const& node : server.libraries)
                        if (!is_replaced_by_lib(*node.value.lib) && node.value.lib->id == lib->id)
                            newer = true;
                    newer;
                });

                // Insert before removing so that readers looking up this library ID always find a live node.
                LibrariesAtomicList::Node* new_node = nullptr;
                if (!existing_is_newer) {
                    new_node = server.libraries.AllocateUninitialised();
                    PLACEMENT_NEW(&new_node->value)
                    ListedLibrary {
                        .arena = Move(r->arena),
                        .lib = lib,
                        .scan_timepoint = TimePoint::Now(),
                    };
                    server.libraries.Insert(new_node);

                    if (auto const index = Find(server.missing_libraries, lib->id)) {
                        RemoveSwapLast(server.missing_libraries, *index);
                        NotifyAllChannelsOfLibraryChange(server, lib->id);
                    }
                }

                for (auto it = server.libraries.begin(); it != server.libraries.end();)
                    if (&*it != new_node && is_replaced_by_lib(*it->value.lib)) {
                        it = server.libraries.Remove(it);
                        NotifyAllChannelsOfLibraryChange(server, lib->id);
                    } else {
                        ++it;
                    }

                server.error_notifications.RemoveError(error_id);
                break;
            }

            case ResultType::Error: {
                auto const error = outcome.GetFromTag<ResultType::Error>();
                if (error.code == FilesystemError::PathDoesNotExist) {
                    for (auto it = server.libraries.begin(); it != server.libraries.end();)
                        if (it->value.lib->path == r->path)
                            it = server.libraries.Remove(it);
                        else
                            ++it;
                    continue;
                }

                if (auto err = server.error_notifications.BeginWriteError(error_id)) {
                    DEFER { server.error_notifications.EndWriteError(*err); };
                    WriteAdvanceTruncating(err->title, "Failed to read library"_s);
                    WriteAdvanceTruncating(err->message, r->path);
                    if (error.message.size) FormatAdvanceTruncating(err->message, "\n{}\n", error.message);
                    err->error_code = error.code;
                }
                break;
            }
        }
    }

    // Check if the scan-folders have changed.
    if (watcher) {
        ZoneNamedN(fs_watch, "fs watch", true);

        auto const dirs_to_watch = ({
            auto const scan_folders = GetFolders(server.scan_folders, scratch_arena);
            auto dirs = scratch_arena.Alloc<DirectoryToWatch>(scan_folders.size);
            for (auto const [i, path] : Enumerate(scan_folders)) {
                dirs[i] = {
                    .path = path, // Already in the scratch arena.
                    .recursive = true,
                    .user_data = nullptr,
                };
            }
            dirs;
        });

        // We buffer these up so we don't spam the channels with notifications.
        ArrayList<LibrariesAtomicList::Node*> libraries_that_changed {};

        if (auto const outcome = PollDirectoryChanges(*watcher,
                                                      {
                                                          .dirs_to_watch = dirs_to_watch,
                                                          .retry_failed_directories = false,
                                                          .result_arena = scratch_arena,
                                                          .scratch_arena = scratch_arena,
                                                      });
            outcome.HasError()) {
            // IMPROVE: handle error
            LogDebug(ModuleName::SampleLibraryServer,
                     "Reading directory changes failed: {}",
                     outcome.Error());
        } else if (!server.disable_file_watching.Load(LoadMemoryOrder::Relaxed)) {
            // Buffer up the rescans to avoid wasted scans.
            ArrayList<String> libraries_to_read {};
            ArrayList<String> libraries_to_always_read {};
            ArrayList<String> folders_to_scan {};

            for (auto const& dir_changes : outcome.Value()) {
                if (dir_changes.error) {
                    // IMPROVE: handle this
                    LogDebug(ModuleName::SampleLibraryServer,
                             "Reading directory changes failed: {}",
                             dir_changes.error);
                    continue;
                }

                for (auto const& subpath_changeset : dir_changes.subpath_changesets) {
                    if (subpath_changeset.changes & DirectoryWatcher::ChangeType::ManualRescanNeeded) {
                        AppendIfNotAlreadyThere(folders_to_scan,
                                                scratch_arena,
                                                dir_changes.linked_dir_to_watch->path);
                        continue;
                    }

                    // Changes to the watched directory itself.
                    if (subpath_changeset.subpath.size == 0) continue;

                    auto const full_path =
                        path::Join(scratch_arena,
                                   Array {dir_changes.linked_dir_to_watch->path, subpath_changeset.subpath});

                    // If a directory has been renamed, it might have moved from somewhere else and it
                    // might contain libraries. We need to rescan because we likely won't get 'created'
                    // notifications for the files inside it.
                    if ((subpath_changeset.changes & (DirectoryWatcher::ChangeType::RenamedNewName |
                                                      DirectoryWatcher::ChangeType::RenamedOldOrNewName)) &&
                        ({
                            Optional<FileType> t {};
                            if (subpath_changeset.file_type)
                                t = subpath_changeset.file_type;
                            else if (auto const o = GetFileType(full_path); o.HasValue())
                                t = o.Value();
                            t;
                        }) == FileType::Directory) {
                        AppendIfNotAlreadyThere(folders_to_scan,
                                                scratch_arena,
                                                dir_changes.linked_dir_to_watch->path);
                        continue;
                    }

                    if (auto const lib_format = sample_lib::DetermineFileFormat(full_path)) {
                        // We queue-up a scan of the file. It will handle new/deleted/modified.
                        AppendIfNotAlreadyThere(libraries_to_read, scratch_arena, full_path);
                    } else {
                        for (auto& node : server.libraries) {
                            auto const& lib = *node.value.lib;
                            auto const lib_dir = TRY_OPT_OR(sample_lib::LibraryFolder(lib), continue);

                            if (path::Equal(full_path, lib_dir)) {
                                // The library folder itself has changed. We queue-up a scan of the library.
                                // It will handle new/deleted/modified.
                                AppendIfNotAlreadyThere(libraries_to_read, scratch_arena, lib.path);
                            } else if (path::IsWithinDirectory(full_path, lib_dir)) {
                                if (path::Equal(path::Extension(full_path), ".lua")) {
                                    // If the file is a Lua file, it's probably a file used by the main Lua
                                    // file. We need to rescan the library.
                                    AppendIfNotAlreadyThere(libraries_to_read, scratch_arena, lib.path);
                                } else if (sample_lib::LibraryDependsOnAudioFile(lib,
                                                                                 full_path,
                                                                                 scratch_arena)) {
                                    AppendIfNotAlreadyThere(libraries_to_always_read,
                                                            scratch_arena,
                                                            lib.path);
                                } else {
                                    // Something within the library folder has changed such as an audio file.
                                    AppendIfNotAlreadyThere(libraries_that_changed, scratch_arena, &node);

                                    for (auto& d : node.value.audio_datas) {
                                        auto const full_audio_path =
                                            path::Join(scratch_arena, Array {lib_dir, d.path.str});
                                        if (path::Equal(full_audio_path, full_path)) d.file_modified = true;
                                    }
                                }
                            }
                        }
                    }
                }
            }

            for (auto const path : libraries_to_always_read)
                AsyncReadLibrary(server.scan_folders, path, true, LibraryReadCondition::Always);
            for (auto const path : libraries_to_read)
                if (!Contains(libraries_to_always_read, path))
                    AsyncReadLibrary(server.scan_folders, path, true);
            for (auto const path : folders_to_scan)
                AsyncScanFolder(server.scan_folders, path, true);
        }

        for (auto& l : libraries_that_changed)
            NotifyAllChannelsOfLibraryChange(server, l->value.lib->id);
    }

    // Remove libraries that are not in any active scan-folders.
    for (auto it = server.libraries.begin(); it != server.libraries.end();) {
        auto const& lib = *it->value.lib;

        bool within_any_folder = false;
        if (lib.id == sample_lib::k_builtin_library_id)
            within_any_folder = true;
        else
            for (auto const f : GetFolders(server.scan_folders, scratch_arena))
                if (path::IsWithinDirectory(lib.path, f)) within_any_folder = true;

        if (!within_any_folder)
            it = server.libraries.Remove(it);
        else
            ++it;
    }

    // Remove libraries do not exist on the filesystem.
    for (auto it = server.libraries.begin(); it != server.libraries.end();) {
        auto const& lib = *it->value.lib;
        if (lib.id != sample_lib::k_builtin_library_id && GetFileType(lib.path).HasError())
            it = server.libraries.Remove(it);
        else
            ++it;
    }

    // Remove libraries that are superseded by a more recently scanned version
    for (auto it = server.libraries.begin(); it != server.libraries.end();) {
        auto const& lib = *it->value.lib;

        bool superseded = false;
        for (auto& other_node : server.libraries) {
            if (&other_node == &*it) continue;
            if (other_node.value.lib->id == lib.id &&
                other_node.value.scan_timepoint > it->value.scan_timepoint) {
                superseded = true;
                break;
            }
        }

        if (superseded)
            it = server.libraries.Remove(it);
        else
            ++it;
    }

    // Update libraries_by_id.
    {
        ZoneNamedN(rebuild_htab, "rehash", true);
        server.libraries_by_id_mutex.Lock();
        DEFER { server.libraries_by_id_mutex.Unlock(); };
        server.libraries_by_id.DeleteAll();
        for (auto& i : server.libraries) {
            auto const& lib = *i.value.lib;
            auto const inserted = server.libraries_by_id.Insert(lib.id, &i);
            ASSERT(inserted);
        }
    }

    // Snapshot {id, id_string} pairs for the on-disk cache that preset_tool consumes. preset_tool is a
    // developer-only tool, so we don't generate this file for end users. This function ticks on every
    // server iteration; comparing the pre/post hash avoids rewriting when nothing changed.
    if constexpr (!PRODUCTION_BUILD) {
        if (libraries_hash() != libraries_hash_before) {
            ArrayList<String> id_strings {};
            for (auto& node : server.libraries)
                Append(id_strings, scratch_arena, node.value.lib->id_string);
            WriteLibraryIdCache(id_strings);
        }
    }

    auto const scanning_complete = TryMarkScanningComplete(server.scan_folders);
    if (scanning_complete && num_results_handled) {
        usize num_libraries = 0;
        for (auto const& _ : server.libraries)
            ++num_libraries;
        LogInfo(ModuleName::SampleLibraryServer, "library scan complete: {} libraries", num_libraries);
    }
    return !scanning_complete;
}

static Optional<DirectoryWatcher> CreateDirectoryWatcher(ThreadsafeErrorNotifications& error_notifications) {
    Optional<DirectoryWatcher> watcher;
    auto watcher_outcome = CreateDirectoryWatcher(PageAllocator::Instance());
    auto const error_id = SourceLocationHash();
    if (!watcher_outcome.HasError()) {
        error_notifications.RemoveError(error_id);
        watcher.Emplace(watcher_outcome.ReleaseValue());
    } else {
        LogDebug(ModuleName::SampleLibraryServer,
                 "Failed to create directory watcher: {}",
                 watcher_outcome.Error());
        if (auto err = error_notifications.BeginWriteError(error_id)) {
            DEFER { error_notifications.EndWriteError(*err); };
            WriteAdvanceTruncating(err->title, "Warning: unable to monitor library folders"_s);
            err->error_code = watcher_outcome.Error();
        }
    }
    return watcher;
}

// ==========================================================================================================
// Library resource loading

using AudioDataAllocator = PageAllocator;

ListedAudioData::~ListedAudioData() {
    ZoneScoped;
    ASSERT(ref_count.Load(LoadMemoryOrder::Relaxed) == 0);
    // The load job uses this object and the library, so it must be done before either can go.
    auto _ = load.ShutdownAndRelease();
    if (audio_data.interleaved_samples.size)
        AudioDataAllocator::Instance().Free(audio_data.interleaved_samples.ToByteSpan());
    library_ref_count.FetchSub(1, RmwMemoryOrder::Relaxed);
}

ListedInstrument::~ListedInstrument() {
    ASSERT(ref_count.Load(LoadMemoryOrder::Relaxed) == 0);
    ZoneScoped;
    for (auto a : audio_data_set)
        a->ref_count.FetchSub(1, RmwMemoryOrder::Relaxed);
}

ListedImpulseResponse::~ListedImpulseResponse() {
    ASSERT(ref_count.Load(LoadMemoryOrder::Relaxed) == 0);
    audio_data->ref_count.FetchSub(1, RmwMemoryOrder::Relaxed);
}

static bool LoadSucceeded(ListedAudioData& audio_data) {
    return audio_data.load.IsFinished() && audio_data.load.Result().Succeeded();
}

static Optional<ErrorCode> LoadError(ListedAudioData& audio_data) {
    if (audio_data.load.IsFinished() && audio_data.load.Result().HasError())
        return audio_data.load.Result().Error();
    return k_nullopt;
}

static String LoadStatusString(ListedAudioData& audio_data) {
    using LoadFuture = decltype(audio_data.load);
    auto const status = audio_data.load.AcquireStatus();
    auto const cancelled = LoadFuture::IsCancelled(status);
    switch ((LoadFuture::Status)(status & LoadFuture::k_status_mask)) {
        case LoadFuture::Status::Inactive: return cancelled ? "Cancelled"_s : "Inactive"_s;
        case LoadFuture::Status::Pending: return cancelled ? "PendingCancel"_s : "PendingLoad"_s;
        case LoadFuture::Status::Running: return "Loading"_s;
        case LoadFuture::Status::Finished:
            return audio_data.load.Result().Succeeded() ? "CompletedSucessfully"_s : "CompletedWithError"_s;
    }
    PanicIfReached();
    return {};
}

// Just a little helper that we pass around when working with the thread pool.
struct ThreadPoolArgs {
    ThreadPool& pool;
    Semaphore& completed_signaller;
};

static void
LoadAudioAsync(ListedAudioData& audio_data, sample_lib::Library const& lib, ThreadPoolArgs thread_pool_args) {
    thread_pool_args.pool.Async(
        audio_data.load,
        ThreadPool::AsyncJob {
            .work = [&audio_data, &lib]() -> ErrorCodeOr<void> {
                ZoneScoped;
                try {
                    auto reader = TRY(lib.create_file_reader(lib, audio_data.path));
                    audio_data.audio_data =
                        TRY(DecodeAudioFile(reader, audio_data.path.str, AudioDataAllocator::Instance()));
                    return k_success;
                } catch (PanicException) {
                    // We're an audio plugin, we don't want to crash the host. The load must still finish
                    // so that nothing waits on it forever.
                    return ErrorCode {AudioFileError::ApiError};
                }
            },
            .on_result_set = [&completed_signaller =
                                  thread_pool_args.completed_signaller]() { completed_signaller.Signal(); },
        });
}

// If the audio load is cancelled, or pending-cancel, then queue up a load again.
static void TriggerReloadIfAudioIsCancelled(ListedAudioData& audio_data,
                                            sample_lib::Library const& lib,
                                            ThreadPoolArgs thread_pool_args,
                                            u32 debug_inst_id) {
    if (audio_data.load.TryUncancel()) {
        TracyMessageEx({k_trace_category, k_trace_colour, -1u},
                       "instID:{}, reusing audio which is still loading",
                       debug_inst_id);
        return;
    }

    // The job has either finished, or it saw the cancellation and is about to be done.
    audio_data.load.WaitUntilProducerDone();

    if (audio_data.load.IsFinished()) {
        TracyMessageEx({k_trace_category, k_trace_colour, -1u},
                       "instID:{}, reusing audio which is in state: {}",
                       debug_inst_id,
                       LoadStatusString(audio_data));
        return;
    }

    TracyMessageEx({k_trace_category, k_trace_colour, -1u},
                   "instID:{}, reloading cancelled audio",
                   debug_inst_id);
    LoadAudioAsync(audio_data, lib, thread_pool_args);
}

static ListedAudioData* FetchOrCreateAudioData(LibrariesAtomicList::Node& lib_node,
                                               sample_lib::LibraryPath path,
                                               ThreadPoolArgs thread_pool_args,
                                               u32 debug_inst_id) {
    auto const& lib = *lib_node.value.lib;
    for (auto& d : lib_node.value.audio_datas) {
        if (d.path == path && !d.file_modified) {
            TriggerReloadIfAudioIsCancelled(d, lib, thread_pool_args, debug_inst_id);
            return &d;
        }
    }

    auto audio_data = lib_node.value.audio_datas.PrependUninitialised(lib_node.value.arena);
    PLACEMENT_NEW(audio_data)
    ListedAudioData {
        .path = path,
        .file_modified = false,
        .audio_data = {},
        .ref_count = 0u,
        .library_ref_count = lib_node.reader_uses,
    };
    lib_node.reader_uses.FetchAdd(1, RmwMemoryOrder::Relaxed);

    LoadAudioAsync(*audio_data, lib, thread_pool_args);
    return audio_data;
}

// Call once all of the instrument's audio has loaded. The instrument might already be in use by other
// threads, in which case its views are already correct and must not be written to.
static void UpdateTrimmedRegionViews(ListedInstrument& inst) {
    for (auto& trimmed_region : inst.trimmed_regions) {
        auto const view = sample_lib::TrimmedAudioData(trimmed_region.whole, trimmed_region.trim);
        if (view.hash == trimmed_region.view.hash &&
            view.interleaved_samples.data == trimmed_region.view.interleaved_samples.data)
            continue;
        trimmed_region.view = view;
    }
}

static ListedInstrument* FetchOrCreateInstrument(LibrariesAtomicList::Node& lib_node,
                                                 sample_lib::Instrument const& inst,
                                                 ThreadPoolArgs thread_pool_args) {
    auto& lib = lib_node.value;
    ASSERT_EQ(&inst.library, lib.lib);

    for (auto& i : lib.instruments)
        if (i.inst.instrument.id == inst.id) {
            bool any_modified = false;
            for (auto d : i.audio_data_set) {
                if (d->file_modified) {
                    any_modified = true;
                    break;
                }
            }
            if (any_modified) break;

            for (auto d : i.audio_data_set)
                TriggerReloadIfAudioIsCancelled(*d, *lib.lib, thread_pool_args, i.debug_id);
            return &i;
        }

    static u32 g_inst_debug_id {};

    auto new_inst = lib.instruments.PrependUninitialised(lib_node.value.arena);
    PLACEMENT_NEW(new_inst)
    ListedInstrument {
        .debug_id = g_inst_debug_id++,
        .inst = {inst},
        .ref_count = 0u,
    };

    new_inst->inst.audio_datas = new_inst->arena.Alloc<AudioData const*>(inst.regions.size);

    auto audio_data_set = new_inst->arena.Alloc<ListedAudioData*>(inst.regions.size);
    usize audio_data_set_size = 0;

    auto trimmed_regions = new_inst->arena.Alloc<ListedInstrument::TrimmedRegion>(
        CountIf(inst.regions, [](sample_lib::Region const& region) { return region.trim.HasValue(); }));
    usize trimmed_regions_size = 0;

    for (auto region_index : Range(inst.regions.size)) {
        auto& region_info = inst.regions[region_index];
        auto& audio_data = new_inst->inst.audio_datas[region_index];

        auto ref_audio_data =
            FetchOrCreateAudioData(lib_node, region_info.path, thread_pool_args, new_inst->debug_id);

        if (region_info.trim) {
            auto trimmed_region = &trimmed_regions[trimmed_regions_size++];
            PLACEMENT_NEW(trimmed_region)
            ListedInstrument::TrimmedRegion {
                .view = {},
                .whole = ref_audio_data->audio_data,
                .trim = *region_info.trim,
            };
            audio_data = &trimmed_region->view;
        } else {
            audio_data = &ref_audio_data->audio_data;
        }

        if (!Contains(audio_data_set.SubSpan(0, audio_data_set_size), ref_audio_data))
            audio_data_set[audio_data_set_size++] = ref_audio_data;

        if (!new_inst->inst.file_for_gui_waveform && inst.audio_file_path_for_waveform == region_info.path)
            new_inst->inst.file_for_gui_waveform = audio_data;
    }

    ASSERT(audio_data_set_size);
    new_inst->audio_data_set = new_inst->arena.ShrinkTo(audio_data_set, audio_data_set_size);
    ASSERT_EQ(trimmed_regions_size, trimmed_regions.size);
    new_inst->trimmed_regions = trimmed_regions;

    for (auto d : new_inst->audio_data_set)
        d->ref_count.FetchAdd(1, RmwMemoryOrder::Relaxed);

    return new_inst;
}

static ListedImpulseResponse* FetchOrCreateImpulseResponse(LibrariesAtomicList::Node& lib_node,
                                                           sample_lib::ImpulseResponse const& ir,
                                                           ThreadPoolArgs thread_pool_args) {
    auto audio_data = FetchOrCreateAudioData(lib_node, ir.path, thread_pool_args, 999999);
    audio_data->ref_count.FetchAdd(1, RmwMemoryOrder::Relaxed);

    auto new_ir = lib_node.value.irs.PrependUninitialised(lib_node.value.arena);
    PLACEMENT_NEW(new_ir)
    ListedImpulseResponse {
        .ir = {ir, &audio_data->audio_data},
        .audio_data = audio_data,
        .ref_count = 0u,
    };
    return new_ir;
}

static void CancelLoadingAudioForInstrumentIfPossible(ListedInstrument const* i, uintptr_t trace_id) {
    ASSERT(i);
    ZoneScoped;
    TracyMessageEx({k_trace_category, k_trace_colour, trace_id},
                   "cancel instID:{}, num audio: {}",
                   i->debug_id,
                   i->audio_data_set.size);

    usize num_attempted_cancel = 0;
    for (auto audio_data : i->audio_data_set) {
        auto const audio_refs = audio_data->ref_count.Load(LoadMemoryOrder::Relaxed);
        ASSERT(audio_refs != 0);
        if (audio_refs == 1) {
            TracyMessageEx({k_trace_category, k_trace_colour, trace_id},
                           "instID:{} cancel attempt audio from state: {}",
                           i->debug_id,
                           LoadStatusString(*audio_data));

            audio_data->load.Cancel();

            ++num_attempted_cancel;
        }
    }

    TracyMessageEx({k_trace_category, k_trace_colour, trace_id},
                   "instID:{} num audio attempted cancel: {}",
                   i->debug_id,
                   num_attempted_cancel);
}

struct PendingResource {
    enum class State : u8 {
        AwaitingLibrary,
        AwaitingAudio,
        Cancelled,
        Failed,
        CompletedSuccessfully,
    };

    using ListedPointer = TaggedUnion<LoadRequestType,
                                      TypeAndTag<ListedInstrument*, LoadRequestType::Instrument>,
                                      TypeAndTag<ListedImpulseResponse*, LoadRequestType::Ir>>;

    using StateUnion = TaggedUnion<State,
                                   TypeAndTag<ListedPointer, State::AwaitingAudio>,
                                   TypeAndTag<ErrorCode, State::Failed>,
                                   TypeAndTag<Resource, State::CompletedSuccessfully>>;

    u32 LayerIndex() const {
        if (auto i = request.request.TryGet<LoadRequestInstrumentIdWithLayer>()) return i->layer_index;
        PanicIfReached();
        return 0;
    }
    bool IsDesired() const {
        return state.Get<ListedPointer>().Get<ListedInstrument*>() ==
               request.async_comms_channel.desired_inst[LayerIndex()];
    }
    auto& LoadingPercent() { return request.async_comms_channel.instrument_loading_percents[LayerIndex()]; }

    StateUnion state {State::AwaitingLibrary};
    QueuedRequest request;
    uintptr_t debug_id;

    PendingResource* next = nullptr;
};

struct PendingResources {
    u64 server_thread_id;
    IntrusiveSinglyLinkedList<PendingResource> list {};
};

static void DumpPendingResourcesDebugInfo(PendingResources& pending_resources) {
    ASSERT_EQ(CurrentThreadId(), pending_resources.server_thread_id);
    LogDebug(ModuleName::SampleLibraryServer, "\nPending results:");
    for (auto& pending_resource : pending_resources.list) {
        LogDebug(ModuleName::SampleLibraryServer, "  Pending result: {}", pending_resource.debug_id);
        switch (pending_resource.state.tag) {
            case PendingResource::State::AwaitingLibrary:
                LogDebug(ModuleName::SampleLibraryServer, "    Awaiting library");
                break;
            case PendingResource::State::AwaitingAudio: {
                auto& resource = pending_resource.state.Get<PendingResource::ListedPointer>();
                switch (resource.tag) {
                    case LoadRequestType::Instrument: {
                        auto inst = resource.Get<ListedInstrument*>();
                        LogDebug(ModuleName::SampleLibraryServer,
                                 "    Awaiting audio for instrument {}",
                                 inst->inst.instrument.name);
                        for (auto& audio_data : inst->audio_data_set) {
                            LogDebug(ModuleName::SampleLibraryServer,
                                     "      Audio data: {}, {}",
                                     audio_data->audio_data.hash,
                                     LoadStatusString(*audio_data));
                        }
                        break;
                    }
                    case LoadRequestType::Ir: {
                        auto ir = resource.Get<ListedImpulseResponse*>();
                        LogDebug(ModuleName::SampleLibraryServer,
                                 "    Awaiting audio for IR {}",
                                 ir->ir.ir.path);
                        LogDebug(ModuleName::SampleLibraryServer,
                                 "      Audio data: {}, {}",
                                 ir->audio_data->audio_data.hash,
                                 LoadStatusString(*ir->audio_data));
                        break;
                    }
                }
                break;
            }
            case PendingResource::State::Cancelled:
                LogDebug(ModuleName::SampleLibraryServer, "    Cancelled");
                break;
            case PendingResource::State::Failed:
                LogDebug(ModuleName::SampleLibraryServer, "    Failed");
                break;
            case PendingResource::State::CompletedSuccessfully:
                LogDebug(ModuleName::SampleLibraryServer, "    Completed successfully");
                break;
        }
    }
}

static bool ConsumeResourceRequests(PendingResources& pending_resources,
                                    Arena& arena,
                                    ThreadsafeQueue<QueuedRequest>& request_queue) {
    ASSERT_EQ(CurrentThreadId(), pending_resources.server_thread_id);
    bool any_requests = false;
    while (auto queued_request = request_queue.TryPop()) {
        ZoneNamedN(req, "request", true);

        if (!queued_request->async_comms_channel.used.Load(LoadMemoryOrder::Acquire)) continue;

        static uintptr debug_result_id = 0;
        auto pending_resource = arena.NewUninitialised<PendingResource>();
        PLACEMENT_NEW(pending_resource)
        PendingResource {
            .state = PendingResource::State::AwaitingLibrary,
            .request = *queued_request,
            .debug_id = debug_result_id++,
        };
        SinglyLinkedListPrepend(pending_resources.list.first, pending_resource);
        any_requests = true;

        TracyMessageEx({k_trace_category, k_trace_colour, pending_resource->debug_id},
                       "pending result added");
    }
    return any_requests;
}

// Must be called with server.channels locked: a channel's error_notifications belong to its owner, which may
// be destroyed as soon as the channel is closed.
static bool UpdatePendingResources(PendingResources& pending_resources,
                                   Server& server,
                                   bool libraries_are_still_loading) {
    ASSERT_EQ(CurrentThreadId(), server.server_thread_id);

    if (pending_resources.list.Empty()) return false;

    ThreadPoolArgs thread_pool_args {
        .pool = server.thread_pool,
        .completed_signaller = server.work_signaller,
    };

    auto const is_desired_by_any_pending_resource = [&](ListedInstrument const* inst) {
        for (auto& other_pending_resource : pending_resources.list)
            for (auto other_desired : other_pending_resource.request.async_comms_channel.desired_inst)
                if (other_desired == inst) return true;
        return false;
    };

    // Cancel everything for closed channels
    for (auto& pending_resource : pending_resources.list) {
        auto& channel = pending_resource.request.async_comms_channel;
        if (channel.used.Load(LoadMemoryOrder::Acquire)) continue;
        for (auto& desired : channel.desired_inst)
            desired = nullptr;
    }
    for (auto& pending_resource : pending_resources.list) {
        if (pending_resource.request.async_comms_channel.used.Load(LoadMemoryOrder::Acquire)) continue;
        switch (pending_resource.state.tag) {
            case PendingResource::State::AwaitingLibrary: break;
            case PendingResource::State::AwaitingAudio: {
                if (auto i = pending_resource.state.Get<PendingResource::ListedPointer>()
                                 .TryGet<ListedInstrument*>()) {
                    if (!is_desired_by_any_pending_resource(*i))
                        CancelLoadingAudioForInstrumentIfPossible(*i, pending_resource.debug_id);
                }
                break;
            }
            case PendingResource::State::Cancelled:
            case PendingResource::State::Failed:
            case PendingResource::State::CompletedSuccessfully: continue;
        }
        pending_resource.state = PendingResource::State::Cancelled;
    }

    // Fill in library
    for (auto& pending_resource : pending_resources.list) {
        if (pending_resource.state != PendingResource::State::AwaitingLibrary) continue;

        auto const library_id = ({
            sample_lib::LibraryId n {};
            switch (pending_resource.request.request.tag) {
                case LoadRequestType::Instrument:
                    n = pending_resource.request.request.Get<LoadRequestInstrumentIdWithLayer>().id.library;
                    break;
                case LoadRequestType::Ir:
                    n = pending_resource.request.request.Get<sample_lib::IrId>().library;
                    break;
            }
            n;
        });
        ASSERT(library_id != 0);

        LibrariesAtomicList::Node* lib {};
        if (auto l_ptr = server.libraries_by_id.Find(library_id)) lib = *l_ptr;

        auto const find_lib_error_id = Hash(library_id) ^ Hash("sls-find-lib"_s);
        auto& error_notifications = pending_resource.request.async_comms_channel.error_notifications;

        if (!lib) {
            // If libraries are still loading, then we just wait to see if the library we're missing is
            // about to be loaded. If not, then it's an error.
            if (!libraries_are_still_loading) {
                AppendIfNotAlreadyThere(server.missing_libraries, library_id);
                if (auto err = error_notifications.BeginWriteError(find_lib_error_id)) {
                    DEFER { error_notifications.EndWriteError(*err); };
                    err->error_code = CommonError::NotFound;
                    auto const lib_name = sample_lib::LookupLibraryIdString(library_id).ValueOr("Unknown"_s);
                    WriteAdvanceTruncating(err->title, "Library not found"_s);
                    FormatAdvanceTruncating(
                        err->message,
                        "\"{}\" is not installed or is otherwise unavailable. Check your preferences or consult the library installation instructions.",
                        lib_name);
                    if (library_id == sample_lib::k_mirage_compat_library_id) {
                        WriteAdvanceTruncating(
                            err->message,
                            " For compatibility with Mirage please install the Mirage Compatibility library (freely available from FrozenPlain)."_s);
                    }
                }

                pending_resource.state = ErrorCode {CommonError::NotFound};
            }
        } else {
            error_notifications.RemoveError(find_lib_error_id);

            switch (pending_resource.request.request.tag) {
                case LoadRequestType::Instrument: {
                    auto const& load_inst =
                        pending_resource.request.request.Get<LoadRequestInstrumentIdWithLayer>();
                    auto const inst_id = load_inst.id.inst_id.Items();

                    ASSERT(inst_id.size != 0);

                    auto const find_inst_error_id = Hash("sls-find-inst"_s) ^ library_id ^ Hash(inst_id);

                    if (auto const i = lib->value.lib->insts_by_id.Find(inst_id)) {
                        error_notifications.RemoveError(find_inst_error_id);

                        pending_resource.request.async_comms_channel
                            .instrument_loading_percents[load_inst.layer_index]
                            .Store(0, StoreMemoryOrder::Relaxed);

                        auto inst = FetchOrCreateInstrument(*lib, **i, thread_pool_args);
                        ASSERT(inst);

                        pending_resource.request.async_comms_channel.desired_inst[load_inst.layer_index] =
                            inst;
                        pending_resource.state = PendingResource::ListedPointer {inst};

                        TracyMessageEx({k_trace_category, k_trace_colour, pending_resource.debug_id},
                                       "option: instID:{} load Sampler inst[{}], {}, {}, {}",
                                       inst->debug_id,
                                       load_inst.layer_index,
                                       (void const*)inst,
                                       lib->value.lib->name,
                                       inst_id);
                    } else if (!libraries_are_still_loading) {
                        if (auto err = error_notifications.BeginWriteError(find_inst_error_id)) {
                            DEFER { error_notifications.EndWriteError(*err); };
                            WriteAdvanceTruncating(err->title, "Instrument not found"_s);
                            FormatAdvanceTruncating(
                                err->message,
                                "\"{}\" in library \"{}\" could not be found.",
                                inst_id,
                                sample_lib::LookupLibraryIdString(library_id).ValueOr("Unknown"));
                            err->error_code = CommonError::NotFound;
                        }

                        pending_resource.state = ErrorCode {CommonError::NotFound};
                    }
                    break;
                }
                case LoadRequestType::Ir: {
                    auto const ir_id = pending_resource.request.request.Get<sample_lib::IrId>();
                    auto const ir = lib->value.lib->irs_by_id.Find(ir_id.ir_id);

                    auto const find_ir_error_id =
                        Hash("sls-find-ir"_s) ^ library_id ^ Hash(ir_id.ir_id.Items());

                    if (ir) {
                        error_notifications.RemoveError(find_ir_error_id);

                        auto listed_ir = FetchOrCreateImpulseResponse(*lib, **ir, thread_pool_args);

                        pending_resource.state = PendingResource::ListedPointer {listed_ir};

                        TracyMessageEx({k_trace_category, k_trace_colour, pending_resource.debug_id},
                                       "option: load IR, {}, {}",
                                       ir_id.library,
                                       ir_id.ir_id);
                    } else if (!libraries_are_still_loading) {
                        if (auto err = error_notifications.BeginWriteError(find_ir_error_id)) {
                            DEFER { error_notifications.EndWriteError(*err); };
                            WriteAdvanceTruncating(err->title, "IR not found"_s);
                            FormatAdvanceTruncating(
                                err->message,
                                "\"{}\" in library \"{}\" could not be found.",
                                ir_id.ir_id,
                                sample_lib::LookupLibraryIdString(library_id).ValueOr("Unknown"));
                            err->error_code = CommonError::NotFound;
                        }

                        pending_resource.state = ErrorCode {CommonError::NotFound};
                    }
                    break;
                }
            }
        }
    }

    // For each inst, check for errors
    for (auto& pending_resource : pending_resources.list) {
        if (pending_resource.state.tag != PendingResource::State::AwaitingAudio) continue;

        auto const& listed_inst = *({
            auto i = pending_resource.state.Get<PendingResource::ListedPointer>().TryGet<ListedInstrument*>();
            if (!i) continue;
            *i;
        });

        ASSERT(listed_inst.audio_data_set.size);

        Optional<ErrorCode> error {};
        Optional<String> audio_path {};
        for (auto a : listed_inst.audio_data_set) {
            if (auto const load_error = LoadError(*a)) {
                error = load_error;
                audio_path = a->path;
                break;
            }
        }

        auto const audio_load_error_id = HashMultiple(Array {
                                             "sls-audio-load"_s,
                                             audio_path.ValueOr(""),
                                         }) ^
                                         Hash(listed_inst.inst.instrument.library.id);

        auto& error_notifications = pending_resource.request.async_comms_channel.error_notifications;
        if (!error) {
            error_notifications.RemoveError(audio_load_error_id);
        } else {
            if (auto err = error_notifications.BeginWriteError(audio_load_error_id)) {
                DEFER { error_notifications.EndWriteError(*err); };
                WriteAdvanceTruncating(err->title, "Failed to load audio"_s);
                err->error_code = *error;
                FormatAdvanceTruncating(
                    err->message,
                    "Failed to load audio file '{}', part of instrument '{}', in library '{}'",
                    *audio_path,
                    listed_inst.inst.instrument.id,
                    sample_lib::LookupLibraryIdString(listed_inst.inst.instrument.library.id)
                        .ValueOr("Unknown"));
            }

            CancelLoadingAudioForInstrumentIfPossible(&listed_inst, pending_resource.debug_id);
            if (pending_resource.IsDesired())
                pending_resource.LoadingPercent().Store(-1, StoreMemoryOrder::Relaxed);
            pending_resource.state = *error;
        }
    }

    // For each inst, check if it's still needed, and cancel if not. And update percent markers
    for (auto& pending_resource : pending_resources.list) {
        if (pending_resource.state.tag != PendingResource::State::AwaitingAudio) continue;

        auto i_ptr = pending_resource.state.Get<PendingResource::ListedPointer>().TryGet<ListedInstrument*>();
        if (!i_ptr) continue;
        auto i = *i_ptr;

        if (pending_resource.IsDesired()) {
            auto const num_completed = ({
                u32 n = 0;
                for (auto& a : i->audio_data_set)
                    if (LoadSucceeded(*a)) ++n;
                n;
            });
            if (num_completed == i->audio_data_set.size) {
                UpdateTrimmedRegionViews(*i);
                pending_resource.LoadingPercent().Store(-1, StoreMemoryOrder::Relaxed);
                pending_resource.state =
                    Resource {ResourcePointer<sample_lib::LoadedInstrument> {i->inst, i->ref_count}};
            } else {
                f32 const percent = 100.0f * ((f32)num_completed / (f32)i->audio_data_set.size);
                pending_resource.LoadingPercent().Store(RoundPositiveFloat(percent),
                                                        StoreMemoryOrder::Relaxed);
            }
        } else {
            // If it's not desired by any others it can be cancelled
            if (!is_desired_by_any_pending_resource(i))
                CancelLoadingAudioForInstrumentIfPossible(i, pending_resource.debug_id);

            pending_resource.state = PendingResource::State::Cancelled;
        }
    }

    // Store the result of the IR load in the result, if needed
    for (auto& pending_resource : pending_resources.list) {
        if (pending_resource.state.tag != PendingResource::State::AwaitingAudio) continue;

        auto ir_ptr_ptr =
            pending_resource.state.Get<PendingResource::ListedPointer>().TryGet<ListedImpulseResponse*>();
        if (!ir_ptr_ptr) continue;
        auto ir_ptr = *ir_ptr_ptr;
        auto const& ir = *ir_ptr;

        auto const audio_load_error_id = HashMultiple(Array {
                                             "sls-audio-load"_s,
                                             ir.audio_data->path.str,
                                         }) ^
                                         Hash(ir.ir.ir.library.id);

        auto& error_notifications = pending_resource.request.async_comms_channel.error_notifications;

        ASSERT(!ir.audio_data->load.IsInactive());
        if (!ir.audio_data->load.IsFinished()) continue;

        if (auto const load_error = LoadError(*ir.audio_data)) {
            auto const ir_id = pending_resource.request.request.Get<sample_lib::IrId>();
            if (auto err = error_notifications.BeginWriteError(audio_load_error_id)) {
                DEFER { error_notifications.EndWriteError(*err); };
                WriteAdvanceTruncating(err->title, "Failed to load IR"_s);
                err->error_code = *load_error;
                FormatAdvanceTruncating(err->message,
                                        "File '{}', in library {} failed to load. Check your Lua file: {}",
                                        ir.audio_data->path.str,
                                        sample_lib::LookupLibraryIdString(ir_id.library).ValueOr("Unknown"),
                                        ir.ir.ir.library.path);
            }

            pending_resource.state = *load_error;
        } else {
            error_notifications.RemoveError(audio_load_error_id);
            pending_resource.state = Resource {
                ResourcePointer<sample_lib::LoadedIr> {
                    ir_ptr->ir,
                    ir_ptr->ref_count,
                },
            };
        }
    }

    // For each result, check if all loading has completed and if so, dispatch the result
    // and remove it from the pending list
    SinglyLinkedListRemoveIf(
        pending_resources.list.first,
        [&](PendingResource const& pending_resource) {
            switch (pending_resource.state.tag) {
                case PendingResource::State::AwaitingLibrary:
                case PendingResource::State::AwaitingAudio: return false;
                case PendingResource::State::Cancelled:
                case PendingResource::State::Failed:
                case PendingResource::State::CompletedSuccessfully: break;
            }

            LoadResult result {
                .id = pending_resource.request.id,
                .result = ({
                    LoadResult::Result r {LoadResult::ResultType::Cancelled};
                    switch (pending_resource.state.tag) {
                        case PendingResource::State::AwaitingLibrary:
                        case PendingResource::State::AwaitingAudio: PanicIfReached(); break;
                        case PendingResource::State::Cancelled: break;
                        case PendingResource::State::Failed:
                            r = pending_resource.state.Get<ErrorCode>();
                            break;
                        case PendingResource::State::CompletedSuccessfully:
                            r = pending_resource.state.Get<Resource>();
                            break;
                    }
                    r;
                }),
            };

            if (pending_resource.request.async_comms_channel.used.Load(LoadMemoryOrder::Acquire)) {
                // We always add results with a ref count of 1, we do that manually rather than call
                // Retain() because here we accept that ref count might be 0 here: something that is
                // disallowed in Retain().
                if (auto ref_count = ({
                        Atomic<u32>* rc = nullptr;
                        if (auto resource = pending_resource.state.TryGet<Resource>()) {
                            switch (resource->tag) {
                                case LoadRequestType::Instrument:
                                    rc = resource->Get<ResourcePointer<sample_lib::LoadedInstrument>>()
                                             .ref_count;
                                    break;
                                case LoadRequestType::Ir:
                                    rc = resource->Get<ResourcePointer<sample_lib::LoadedIr>>().ref_count;
                                    break;
                            }
                        }
                        rc;
                    })) {
                    ref_count->FetchAdd(1, RmwMemoryOrder::Relaxed);
                }
                pending_resource.request.async_comms_channel.results.Push(result);
                pending_resource.request.async_comms_channel.result_added_callback();
            }
            return true;
        },
        [](PendingResource*) {
            // delete function
        });

    return !pending_resources.list.Empty();
}

// ==========================================================================================================
// Server thread

static void ServerThreadUpdateMetrics(Server& server) {
    ASSERT_EQ(CurrentThreadId(), server.server_thread_id);
    u32 num_insts_loaded = 0;
    u32 num_samples_loaded = 0;
    u64 total_bytes_used = 0;
    for (auto& i : server.libraries) {
        for (auto& _ : i.value.instruments)
            ++num_insts_loaded;
        for (auto& audio : i.value.audio_datas) {
            ++num_samples_loaded;
            if (LoadSucceeded(audio)) total_bytes_used += audio.audio_data.RamUsageBytes();
        }
    }

    server.num_insts_loaded.Store(num_insts_loaded, StoreMemoryOrder::Relaxed);
    server.num_samples_loaded.Store(num_samples_loaded, StoreMemoryOrder::Relaxed);
    server.total_bytes_used_by_samples.Store(total_bytes_used, StoreMemoryOrder::Relaxed);
}

static void RemoveUnreferencedObjects(Server& server) {
    ZoneScoped;
    ASSERT_EQ(CurrentThreadId(), server.server_thread_id);

    server.channels.Use([&](auto& channels) {
        // A queued request can still reference a closed channel, and freed nodes are reused.
        if (!server.request_queue.Empty()) return;
        channels.RemoveIf([](AsyncCommsChannel const& h) { return !h.used.Load(LoadMemoryOrder::Acquire); });
    });

    auto remove_unreferenced_in_lib = [](auto& lib) {
        auto remove_unreferenced = [](auto& list) {
            list.RemoveIf([](auto const& n) { return n.ref_count.Load(LoadMemoryOrder::Acquire) == 0; });
        };
        remove_unreferenced(lib.instruments);
        remove_unreferenced(lib.irs);
        remove_unreferenced(lib.audio_datas);
    };

    for (auto& l : server.libraries)
        remove_unreferenced_in_lib(l.value);
    for (auto n = server.libraries.dead_list; n != nullptr; n = n->writer_next)
        remove_unreferenced_in_lib(n->value);

    server.libraries.DeleteRemovedAndUnreferenced();
}

static void ServerThreadProc(Server& server) {
    ZoneScoped;

    server.server_thread_id = CurrentThreadId();

    Arena scratch_arena {PageAllocator::Instance(), Kb(128)};
    auto watcher = CreateDirectoryWatcher(server.error_notifications);
    DEFER {
        if (PanicOccurred()) return;
        if (watcher) DestoryDirectoryWatcher(*watcher);
    };

    while (!server.end_thread.Load(LoadMemoryOrder::Acquire)) {
        PendingResources pending_resources {
            .server_thread_id = server.server_thread_id,
        };

        // The inner processing loop that spins while there is work to do.
        while (true) {
            // We have a timeout (and therefore a polling like behaviour) because we want to periodically
            // check for directory watching events.
            server.work_signaller.TimedWait(250 * 1000);

            if (!PRODUCTION_BUILD &&
                server.request_debug_dump_current_state.Exchange(false, RmwMemoryOrder::Relaxed)) {
                ZoneNamedN(dump, "dump", true);
                LogDebug(ModuleName::SampleLibraryServer, "Dumping current state of loading thread");
                DumpPendingResourcesDebugInfo(pending_resources);
                LogDebug(ModuleName::SampleLibraryServer, "\nAvailable Libraries:");
                for (auto& lib : server.libraries) {
                    LogDebug(ModuleName::SampleLibraryServer, "  Library: {}", lib.value.lib->name);
                    for (auto& inst : lib.value.instruments)
                        LogDebug(ModuleName::SampleLibraryServer,
                                 "    Instrument: {}",
                                 inst.inst.instrument.name);
                }
            }

            ZoneNamedN(working, "working", true);

            TracyMessageEx({k_trace_category, k_trace_colour, {}}, "poll");

            if (ConsumeResourceRequests(pending_resources, scratch_arena, server.request_queue)) {
                // For quick initialisation, we load libraries only when there's been a request.
                ScanUnscannedFolders(server.scan_folders);
            }

            // There's 2 separate systems here. The library loading, and then the audio loading (which
            // includes Instruments and IRs). Before we can fulfil a request for an instrument or IR, we need
            // to have a loaded library. The library contains the information needed to locate the audio.

            auto const libraries_are_still_loading = UpdateLibraryJobs(server, scratch_arena, watcher);

            auto const resources_are_still_loading = server.channels.Use([&](auto&) {
                return UpdatePendingResources(pending_resources, server, libraries_are_still_loading);
            });

            ServerThreadUpdateMetrics(server);

            if (!resources_are_still_loading && !libraries_are_still_loading) break;
        }

        ZoneNamedN(post_inner, "post inner", true);

        TracyMessageEx({k_trace_category, k_trace_colour, -1u}, "poll completed");

        // We have completed all the loading requests, but there might still be audio data that is in the
        // thread pool. Removing an audio data cancels its load and waits for the job to be done with it.
        RemoveUnreferencedObjects(server);
        scratch_arena.Reset();
    }

    // It's necessary to do this at the end of this function because it is not guaranteed to be called in the
    // loop; the 'end' boolean can be changed at a point where the loop ends before calling this.
    while (server.request_queue.TryPop()) {
    }
    RemoveUnreferencedObjects(server);

    server.libraries.RemoveAll();
    server.libraries.DeleteRemovedAndUnreferenced();
    server.libraries_by_id.DeleteAll();
}

inline String ToString(EmbeddedString s) { return {s.data, s.size}; }

// Not thread-safe
static sample_lib::Library* BuiltinLibrary() {
    static constexpr String k_background_path = "builtin-library-background";
    static sample_lib::Library builtin_library {
        .name = "Built-in",
        .id = sample_lib::k_builtin_library_id,
        .tagline = "Built-in IRs",
        .library_url = FLOE_HOMEPAGE_URL,
        .author = FLOE_VENDOR,
        .revision = 1,
        .background_image_path = k_background_path,
        .insts_by_id = {},
        .irs_by_id = {},
        .path = ":memory:",
        .file_hash = 100,
        .create_file_reader = [](sample_lib::Library const&,
                                 sample_lib::LibraryPath path) -> ErrorCodeOr<Reader> {
            if (path == k_background_path) {
                auto data = EmbeddedDefaultBackground();
                return Reader::FromMemory({data.data, data.size});
            }

            auto const embedded_irs = GetEmbeddedIrs();
            for (auto& ir : Span<EmbeddedIr const> {embedded_irs.irs, embedded_irs.count})
                if (ToString(ir.data.filename) == path.str)
                    return Reader::FromMemory({ir.data.data, ir.data.size});

            return ErrorCode(FilesystemError::PathDoesNotExist);
        },
        .file_format_specifics = sample_lib::LuaSpecifics {}, // unused
    };

    static bool init = false;
    if (!Exchange(init, true)) {
        [[clang::no_destroy]] static ArenaStartingFixed<Kb(16)> alloc {PageAllocator::Instance()};

        auto const embedded_irs = GetEmbeddedIrs();

        builtin_library.irs_by_id = decltype(builtin_library.irs_by_id)::Create(alloc, embedded_irs.count);

        PathPool folders_path_pool;
        sample_lib::detail::InitialiseRootFolders(builtin_library, alloc);

        for (auto const& embedded_ir : Span<EmbeddedIr const> {embedded_irs.irs, embedded_irs.count}) {
            TagsBitset tags {};
            if (embedded_ir.tag1.size)
                if (auto const t = LookupTagName(ToString(embedded_ir.tag1))) tags.Set(ToInt(t->tag));
            if (embedded_ir.tag2.size)
                if (auto const t = LookupTagName(ToString(embedded_ir.tag2))) tags.Set(ToInt(t->tag));

            auto const id = ToString(embedded_ir.id);

            ArenaStartingFixed<200> scratch_arena {PageAllocator::Instance()};

            auto ir = alloc.NewUninitialised<sample_lib::ImpulseResponse>();
            PLACEMENT_NEW(ir)
            sample_lib::ImpulseResponse {
                .library = builtin_library,
                .name = id,
                .id = id,
                .path = {ToString(embedded_ir.data.filename)},
                .folder =
                    FindOrInsertFolderNode(&builtin_library.root_folders[ToInt(sample_lib::ResourceType::Ir)],
                                           ToString(embedded_ir.folder),
                                           sample_lib::k_max_folders,
                                           {
                                               .node_arena = &alloc,
                                               .name_allocator =
                                                   FolderNodeAllocators::NameAllocator {
                                                       .path_pool = folders_path_pool,
                                                       .path_pool_arena = alloc,
                                                   },
                                           }),
                .tags = tags,
                .description = ({
                    Optional<String> desc {};
                    if (auto const d = ToString(embedded_ir.description); d.size) desc = d;
                    desc;
                }),
            };
            builtin_library.irs_by_id.InsertWithoutGrowing(id, ir);
        }

        ArenaStartingFixed<100> scratch_arena {PageAllocator::Instance()};
        MUST(sample_lib::detail::PostReadBookkeeping(builtin_library, alloc, scratch_arena));

        LogDebug(ModuleName::SampleLibraryServer,
                 "Built-in library loaded, used {} bytes",
                 alloc.TotalUsed());
    }

    return &builtin_library;
}

Server::Server(ThreadPool& pool,
               Optional<String> always_scanned_folder,
               ThreadsafeErrorNotifications& error_notifications)
    : error_notifications(error_notifications)
    , thread_pool(pool)
    , scan_folders {
          .should_read_library =
              [this](u64 lib_hash, String lib_path) {
                  for (auto& node : libraries) {
                      if (auto const l = node.TryScoped()) {
                          if (l->lib->file_hash == lib_hash && l->lib->path == lib_path) return false;
                      }
                  }
                  return true;
              },
          .thread_pool = pool,
          .work_signaller = work_signaller,
      } {
    SetAlwaysScannedFolder(scan_folders, always_scanned_folder);
    {
        auto node = libraries.AllocateUninitialised();
        PLACEMENT_NEW(&node->value)
        ListedLibrary {.arena = PageAllocator::Instance(), .lib = BuiltinLibrary()};
        libraries.Insert(node);

        libraries_by_id.Insert(BuiltinLibrary()->id, node);
    }

    thread.Start([this]() { ServerThreadProc(*this); }, "samp-lib-server");
}

Server::~Server() {
    end_thread.Store(true, StoreMemoryOrder::Release);
    work_signaller.Signal();
    thread.Join();
    ASSERT(channels.Use([](auto& c) { return c.Empty(); }), "missing channel close");
}

AsyncCommsChannel& OpenAsyncCommsChannel(Server& server, OpenAsyncCommsChannelArgs const& args) {
    return server.channels.Use([&](auto& channels) -> AsyncCommsChannel& {
        auto channel = channels.PrependUninitialised(server.channels_arena);
        PLACEMENT_NEW(channel)
        AsyncCommsChannel {
            .error_notifications = args.error_notifications,
            .result_added_callback = Move(args.result_added_callback),
            .library_changed_callback = Move(args.library_changed_callback),
            .used = true,
        };
        for (auto& p : channel->instrument_loading_percents)
            p.raw = -1;
        return *channel;
    });
}

void CloseAsyncCommsChannel(Server& server, AsyncCommsChannel& channel) {
    server.channels.Use([&channel](auto& channels) {
        (void)channels;
        channel.used.Store(false, StoreMemoryOrder::Release);
        while (auto r = channel.results.TryPop())
            r->Release();
    });
}

RequestId SendAsyncLoadRequest(Server& server, AsyncCommsChannel& channel, LoadRequest const& request) {
    QueuedRequest const queued_request {
        .id = server.request_id_counter.FetchAdd(1, RmwMemoryOrder::Relaxed),
        .request = request,
        .async_comms_channel = channel,
    };
    server.request_queue.Push(queued_request);
    server.work_signaller.Signal();
    return queued_request.id;
}

bool AreLibrariesScanning(Server& server) { return IsScanning(server.scan_folders); }

bool WaitIfLibrariesAreScanning(Server& server, Optional<u32> timeout_ms) {
    return WaitIfLibrariesAreScanning(server.scan_folders, timeout_ms);
}

void RequestScanningOfUnscannedFolders(Server& server) { ScanUnscannedFolders(server.scan_folders); }

void RescanFolder(Server& server, String path) {
    ArenaStartingFixed<4000> scratch_arena {PageAllocator::Instance()};
    for (auto const f : GetFolders(server.scan_folders, scratch_arena))
        if (path::Equal(f, path) || path::IsWithinDirectory(path, f))
            AsyncScanFolder(server.scan_folders, f, true);
}

void ReadLibrary(Server& server, String path) {
    ASSERT(path::IsAbsolute(path));
    ASSERT(sample_lib::DetermineFileFormat(path));
    AsyncReadLibrary(server.scan_folders, path, true);
}

void RescanAllFolders(Server& server) {
    ArenaStartingFixed<4000> scratch_arena {PageAllocator::Instance()};
    for (auto const f : GetFolders(server.scan_folders, scratch_arena))
        AsyncScanFolder(server.scan_folders, f, true);
}

void SetExtraScanFolders(Server& server, Span<String const> extra_folders) {
    ASSERT(extra_folders.size <= k_max_extra_scan_folders);
    SetFolders(server.scan_folders, extra_folders);
}

detail::LibrariesAtomicList& LibrariesList(Server& server) { return server.libraries; }

bool LibraryLessThan(sample_lib::LibraryId const&,
                     ResourcePointer<sample_lib::Library> const& val_a,
                     sample_lib::LibraryId const&,
                     ResourcePointer<sample_lib::Library> const& val_b) {
    return val_a->name < val_b->name;
}

LibrariesTable MakeTable(Span<ResourcePointer<sample_lib::Library>> libs, Arena& arena) {
    LibrariesTable result;
    result.Reserve(arena, libs.size);
    for (auto const& l : libs) {
        bool const inserted = result.InsertWithoutGrowing(l->id, l);
        ASSERT(inserted);
    }
    return result;
}

Span<ResourcePointer<sample_lib::Library>> AllLibrariesRetained(Server& server, Arena& arena) {
    // IMPROVE: is this slow to do at every request for a library?
    RequestScanningOfUnscannedFolders(server);

    ArrayList<ResourcePointer<sample_lib::Library>> result {};
    for (auto& i : server.libraries) {
        if (i.TryRetain()) {
            auto ref = ResourcePointer<sample_lib::Library>(*i.value.lib, i.reader_uses);
            Append(result, arena, ref);
        }
    }

    return ToOwnedSpan(result, arena);
}

LibrariesTable AllLibrariesRetainedAsTable(Server& server, Arena& arena) {
    // IMPROVE: is this slow to do at every request for a library?
    RequestScanningOfUnscannedFolders(server);

    LibrariesTable result;
    for (auto& i : server.libraries) {
        if (i.TryRetain()) {
            auto ref = ResourcePointer<sample_lib::Library>(*i.value.lib, i.reader_uses);
            result.InsertGrowIfNeeded(arena, i.value.lib->id, ref);
        }
    }

    return result;
}

ResourcePointer<sample_lib::Library> FindLibraryRetained(Server& server, sample_lib::LibraryId id) {
    // IMPROVE: is this slow to do at every request for a library?
    RequestScanningOfUnscannedFolders(server);

    {
        server.libraries_by_id_mutex.Lock();
        DEFER { server.libraries_by_id_mutex.Unlock(); };
        if (auto l = server.libraries_by_id.Find(id)) {
            auto& node = **l;
            if (node.TryRetain())
                return ResourcePointer<sample_lib::Library>(*node.value.lib, node.reader_uses);
        }
    }

    // When the server thread replaces a library, the by-ID table points at the removed node until the table
    // is rebuilt later in the same update. The list itself already contains the replacement.
    for (auto& node : server.libraries) {
        if (!node.TryRetain()) continue;
        if (node.value.lib->id == id)
            return ResourcePointer<sample_lib::Library>(*node.value.lib, node.reader_uses);
        node.Release();
    }
    return {};
}

void LoadResult::ChangeRefCount(RefCountChange t) {
    if (auto resource_union = result.TryGet<Resource>()) {
        switch (resource_union->tag) {
            case LoadRequestType::Instrument:
                resource_union->Get<ResourcePointer<sample_lib::LoadedInstrument>>().ChangeRefCount(t);
                break;
            case LoadRequestType::Ir:
                resource_union->Get<ResourcePointer<sample_lib::LoadedIr>>().ChangeRefCount(t);
                break;
        }
    }
}

void LoadResult::ChangeRefCount(RefCountChange t) const { const_cast<LoadResult*>(this)->ChangeRefCount(t); }

//=================================================
//  _______        _
// |__   __|      | |
//    | | ___  ___| |_ ___
//    | |/ _ \/ __| __/ __|
//    | |  __/\__ \ |_\__ \
//    |_|\___||___/\__|___/
//
//=================================================

template <typename Type>
static Type& ExtractSuccess(tests::Tester& tester, LoadResult const& result, LoadRequest const& request) {
    switch (request.tag) {
        case LoadRequestType::Instrument: {
            auto inst = request.Get<LoadRequestInstrumentIdWithLayer>();
            tester.log.Debug("Instrument: {} - {}", inst.id.library, inst.id.inst_id);
            break;
        }
        case LoadRequestType::Ir: {
            auto ir = request.Get<sample_lib::IrId>();
            tester.log.Debug("Ir: {} - {}", ir.library, ir.ir_id);
            break;
        }
    }

    if (auto err = result.result.TryGet<ErrorCode>())
        LogDebug(ModuleName::SampleLibraryServer, "Error: {}", *err);
    REQUIRE_EQ(result.result.tag, LoadResult::ResultType::Success);
    auto opt_r = result.result.Get<Resource>().TryGetMut<Type>();
    REQUIRE(opt_r);
    return *opt_r;
}

TEST_CASE(TestSampleLibraryServer) {
    struct Fixture {
        [[maybe_unused]] Fixture(tests::Tester&) { thread_pool.Init("pool", 8u); }
        ThreadPool thread_pool;
    };

    auto& fixture = CreateOrFetchFixtureObject<Fixture>(tester);

    ThreadsafeErrorNotifications error_notif {};
    auto const libraries_dir = (String)path::Join(tester.scratch_arena,
                                                  Array {
                                                      TestFilesFolder(tester),
                                                      tests::k_libraries_test_files_subdir,
                                                  });

    auto& scratch_arena = tester.scratch_arena;
    Server server {fixture.thread_pool, {}, error_notif};
    SetExtraScanFolders(server, Array {libraries_dir});

    auto const open_args = OpenAsyncCommsChannelArgs {
        .error_notifications = error_notif,
        .result_added_callback = []() {},
        .library_changed_callback = [](sample_lib::LibraryId) {},
    };

    SUBCASE("single channel") {
        auto& channel = OpenAsyncCommsChannel(server, open_args);
        CloseAsyncCommsChannel(server, channel);
    }

    SUBCASE("multiple channels") {
        auto& channel1 = OpenAsyncCommsChannel(server, open_args);
        auto& channel2 = OpenAsyncCommsChannel(server, open_args);
        CloseAsyncCommsChannel(server, channel1);
        CloseAsyncCommsChannel(server, channel2);
    }

    SUBCASE("registering again after unregistering all") {
        auto& channel1 = OpenAsyncCommsChannel(server, open_args);
        auto& channel2 = OpenAsyncCommsChannel(server, open_args);
        CloseAsyncCommsChannel(server, channel1);
        CloseAsyncCommsChannel(server, channel2);
        auto& channel3 = OpenAsyncCommsChannel(server, open_args);
        CloseAsyncCommsChannel(server, channel3);
    }

    SUBCASE("unregister a channel directly after sending a request") {
        auto& channel = OpenAsyncCommsChannel(server, open_args);

        SendAsyncLoadRequest(server,
                             channel,
                             LoadRequestInstrumentIdWithLayer {
                                 .id =
                                     {
                                         .library = sample_lib::IdFromAuthorAndName("Tester", "Test Lua"),
                                         .inst_id = "Auto Mapped Samples",
                                     },
                                 .layer_index = 0,
                             });
        CloseAsyncCommsChannel(server, channel);
    }

    SUBCASE("loading works") {
        struct Request {
            LoadRequest request;
            TrivialFixedSizeFunction<24, void(LoadResult const&, LoadRequest const& request)> check_result;
            RequestId request_id; // filled in later
        };
        ArrayList<Request> requests {};

        SUBCASE("ir") {
            auto const builtin_ir = GetEmbeddedIrs().irs[0];
            Append(requests,
                   scratch_arena,
                   {
                       .request = sample_lib::IrId {.library = sample_lib::k_builtin_library_id,
                                                    .ir_id {ToString(builtin_ir.id)}},
                       .check_result =
                           [&](LoadResult const& r, LoadRequest const& request) {
                               auto ir =
                                   ExtractSuccess<ResourcePointer<sample_lib::LoadedIr>>(tester, r, request);
                               REQUIRE(ir->audio_data);
                               CHECK(ir->audio_data->interleaved_samples.size);
                           },
                   });
        }

        SUBCASE("library and instrument") {
            Append(requests,
                   scratch_arena,
                   {
                       .request =
                           LoadRequestInstrumentIdWithLayer {
                               .id =
                                   {
                                       .library = sample_lib::IdForMdataLibrary("SharedFilesMdata"_s),
                                       .inst_id = "Groups And Refs",
                                   },
                               .layer_index = 0,
                           },
                       .check_result =
                           [&](LoadResult const& r, LoadRequest const& request) {
                               auto inst =
                                   ExtractSuccess<ResourcePointer<sample_lib::LoadedInstrument>>(tester,
                                                                                                 r,
                                                                                                 request);
                               CHECK(inst->audio_datas.size);
                           },
                   });
        }

        SUBCASE("library and instrument (lua)") {
            Append(requests,
                   scratch_arena,
                   {
                       .request =
                           LoadRequestInstrumentIdWithLayer {
                               .id =
                                   {
                                       .library = sample_lib::IdFromAuthorAndName("Tester", "Test Lua"),
                                       .inst_id = "Single Sample",
                                   },
                               .layer_index = 0,
                           },
                       .check_result =
                           [&](LoadResult const& r, LoadRequest const& request) {
                               auto inst =
                                   ExtractSuccess<ResourcePointer<sample_lib::LoadedInstrument>>(tester,
                                                                                                 r,
                                                                                                 request);
                               CHECK(inst->audio_datas.size);
                           },
                   });
        }

        SUBCASE("trimmed region is a view into the shared audio file") {
            Append(requests,
                   scratch_arena,
                   {
                       .request =
                           LoadRequestInstrumentIdWithLayer {
                               .id =
                                   {
                                       .library = sample_lib::IdFromAuthorAndName("Tester", "Test Lua"),
                                       .inst_id = "Trimmed Sample",
                                   },
                               .layer_index = 0,
                           },
                       .check_result =
                           [&](LoadResult const& r, LoadRequest const& request) {
                               auto inst =
                                   ExtractSuccess<ResourcePointer<sample_lib::LoadedInstrument>>(tester,
                                                                                                 r,
                                                                                                 request);
                               REQUIRE_EQ(inst->audio_datas.size, 2u);
                               auto const& trimmed = *inst->audio_datas[0];
                               auto const& whole = *inst->audio_datas[1];
                               REQUIRE(whole.num_frames > 20);
                               CHECK_EQ(trimmed.num_frames, 10u);
                               CHECK(trimmed.interleaved_samples.data ==
                                     whole.interleaved_samples.data +
                                         (10 * BytesPerSample(whole.format) * whole.channels));
                               CHECK_NEQ(trimmed.hash, whole.hash);
                               CHECK(inst->file_for_gui_waveform == &trimmed);
                           },
                   });
        }

        SUBCASE("audio file shared across insts") {
            Append(requests,
                   scratch_arena,
                   {
                       .request =
                           LoadRequestInstrumentIdWithLayer {
                               .id =
                                   {
                                       .library = sample_lib::IdForMdataLibrary("SharedFilesMdata"_s),
                                       .inst_id = "Groups And Refs",
                                   },
                               .layer_index = 0,
                           },
                       .check_result =
                           [&](LoadResult const& r, LoadRequest const& request) {
                               auto i =
                                   ExtractSuccess<ResourcePointer<sample_lib::LoadedInstrument>>(tester,
                                                                                                 r,
                                                                                                 request);
                               CHECK_EQ(i->instrument.name, "Groups And Refs"_s);
                               CHECK_EQ(i->audio_datas.size, 4u);
                               for (auto& d : i->audio_datas)
                                   CHECK_NEQ(d->interleaved_samples.size, 0u);
                           },
                   });
            Append(requests,
                   scratch_arena,
                   {
                       .request =
                           LoadRequestInstrumentIdWithLayer {
                               .id =
                                   {
                                       .library = sample_lib::IdForMdataLibrary("SharedFilesMdata"_s),
                                       .inst_id = "Groups And Refs (copy)",
                                   },
                               .layer_index = 1,
                           },
                       .check_result =
                           [&](LoadResult const& r, LoadRequest const& request) {
                               auto i =
                                   ExtractSuccess<ResourcePointer<sample_lib::LoadedInstrument>>(tester,
                                                                                                 r,
                                                                                                 request);
                               CHECK_EQ(i->instrument.name, "Groups And Refs (copy)"_s);
                               CHECK_EQ(i->audio_datas.size, 4u);
                               for (auto& d : i->audio_datas)
                                   CHECK_NEQ(d->interleaved_samples.size, 0u);
                           },
                   });
            Append(requests,
                   scratch_arena,
                   {
                       .request =
                           LoadRequestInstrumentIdWithLayer {
                               .id =
                                   {
                                       .library = sample_lib::IdForMdataLibrary("SharedFilesMdata"_s),
                                       .inst_id = "Single Sample",
                                   },
                               .layer_index = 2,
                           },
                       .check_result =
                           [&](LoadResult const& r, LoadRequest const& request) {
                               auto i =
                                   ExtractSuccess<ResourcePointer<sample_lib::LoadedInstrument>>(tester,
                                                                                                 r,
                                                                                                 request);
                               CHECK_EQ(i->instrument.name, "Single Sample"_s);
                               CHECK_EQ(i->audio_datas.size, 1u);
                               for (auto& d : i->audio_datas)
                                   CHECK_NEQ(d->interleaved_samples.size, 0u);
                           },
                   });
        }

        SUBCASE("audio files shared within inst") {
            Append(requests,
                   scratch_arena,
                   {
                       .request =
                           LoadRequestInstrumentIdWithLayer {
                               .id =
                                   {
                                       .library = sample_lib::IdForMdataLibrary("SharedFilesMdata"_s),
                                       .inst_id = "Same Sample Twice",
                                   },
                               .layer_index = 0,
                           },
                       .check_result =
                           [&](LoadResult const& r, LoadRequest const& request) {
                               auto i =
                                   ExtractSuccess<ResourcePointer<sample_lib::LoadedInstrument>>(tester,
                                                                                                 r,
                                                                                                 request);
                               CHECK_EQ(i->instrument.name, "Same Sample Twice"_s);
                               CHECK_EQ(i->audio_datas.size, 2u);
                               for (auto& d : i->audio_datas)
                                   CHECK_NEQ(d->interleaved_samples.size, 0u);
                           },
                   });
        };

        SUBCASE("invalid lib+path") {
            Append(requests,
                   scratch_arena,
                   {
                       .request =
                           LoadRequestInstrumentIdWithLayer {
                               .id =
                                   {
                                       .library =
                                           sample_lib::HashLibraryIdStringWithoutRegistration("foo.bar"_s),
                                       .inst_id = "bar",
                                   },
                               .layer_index = 0,
                           },
                       .check_result =
                           [&](LoadResult const& r, LoadRequest const&) {
                               auto err = r.result.TryGet<ErrorCode>();
                               REQUIRE(err);
                               REQUIRE(*err == CommonError::NotFound);
                           },
                   });
        }
        SUBCASE("invalid path only") {
            Append(requests,
                   scratch_arena,
                   {
                       .request =
                           LoadRequestInstrumentIdWithLayer {
                               .id =
                                   {
                                       .library = sample_lib::IdForMdataLibrary("SharedFilesMdata"_s),
                                       .inst_id = "bar",
                                   },
                               .layer_index = 0,
                           },
                       .check_result =
                           [&](LoadResult const& r, LoadRequest const&) {
                               auto err = r.result.TryGet<ErrorCode>();
                               REQUIRE(err);
                               REQUIRE(*err == CommonError::NotFound);
                           },
                   });
        }

        AtomicCountdown countdown {(u32)requests.size};
        auto& channel = OpenAsyncCommsChannel(server,
                                              {
                                                  .error_notifications = error_notif,
                                                  .result_added_callback = [&]() { countdown.CountDown(); },
                                                  .library_changed_callback = [](sample_lib::LibraryId) {},
                                              });
        DEFER { CloseAsyncCommsChannel(server, channel); };

        if (requests.size) {
            for (auto& j : requests)
                j.request_id = SendAsyncLoadRequest(server, channel, j.request);

            constexpr u32 k_timeout_secs = 120;
            auto const countdown_result = countdown.WaitUntilZero(k_timeout_secs * 1000);

            if (countdown_result == WaitResult::TimedOut) {
                tester.log.Error("Timed out waiting for library resource loading to complete");
                server.request_debug_dump_current_state.Store(true, StoreMemoryOrder::Release);
                server.work_signaller.Signal();
                SleepThisThread(1000);
                // We need to hard-exit without cleaning up because the loading thread is probably
                // deadlocked
                __builtin_abort();
            }

            usize num_results = 0;
            while (auto r = channel.results.TryPop()) {
                DEFER { r->Release(); };
                for (auto const& request : requests) {
                    if (r->id == request.request_id) {
                        error_notif.ForEach([&](ThreadsafeErrorNotifications::Item const& n) {
                            tester.log.Debug("Error Notification  {}: {}: {}",
                                             n.title,
                                             n.message,
                                             n.error_code);
                            return ThreadsafeErrorNotifications::ItemIterationResult::Continue;
                        });
                        request.check_result(*r, request.request);
                    }
                }
                ++num_results;
            }
            REQUIRE_EQ(num_results, requests.size);
        }
    }

    SUBCASE("a library can be loaded from as soon as reading it is requested") {
        auto const folder = tests::TempFolderUnique(tester);
        // It must be ReadLibrary that finds the library, not the watcher or the initial scan.
        server.disable_file_watching.Store(true, StoreMemoryOrder::Relaxed);
        SetExtraScanFolders(server, Array {folder});
        RequestScanningOfUnscannedFolders(server);
        REQUIRE(WaitIfLibrariesAreScanning(server, 10000u));

        auto const library_folder = path::Join(scratch_arena, Array {folder, "New Library"_s});
        TRY(CreateDirectory(library_folder, {.create_intermediate_directories = true}));
        TRY(CopyFile(
            path::Join(scratch_arena, Array {TestFilesFolder(tester), "audio"_s, "16bit-mono.flac"_s}),
            path::Join(scratch_arena, Array {(String)library_folder, "sample.flac"_s}),
            ExistingDestinationHandling::Overwrite));

        auto& channel = OpenAsyncCommsChannel(server, open_args);
        DEFER { CloseAsyncCommsChannel(server, channel); };

        auto const lua_path = path::Join(scratch_arena, Array {(String)library_folder, "floe.lua"_s});
        // The second is for when the library exists already, but not the instrument.
        for (auto const instrument_name : Array {"First"_s, "Second"_s}) {
            CAPTURE(instrument_name);
            TRY(WriteFileAtomically(lua_path,
                                    Format(scratch_arena,
                                           R"aaa(
local library = floe.new_library({{ name = "New", tagline = "Tagline", author = "Tester" }})
local instrument = floe.new_instrument(library, {{ name = "{}" }})
floe.add_region(instrument, {{ path = "sample.flac", root_key = 60 }})
return library
)aaa",
                                           instrument_name)));

            ReadLibrary(server, lua_path);
            LoadRequest const request = LoadRequestInstrumentIdWithLayer {
                .id =
                    {
                        .library = sample_lib::IdFromAuthorAndName("Tester", "New"),
                        .inst_id = BoundedString<k_max_instrument_id_size> {instrument_name},
                    },
                .layer_index = 0,
            };
            SendAsyncLoadRequest(server, channel, request);

            Optional<LoadResult> result {};
            auto const start = TimePoint::Now();
            while (!result && start.SecondsFromNow() < 10) {
                result = channel.results.TryPop();
                if (!result) SleepThisThread(1);
            }
            REQUIRE(result);
            DEFER { result->Release(); };
            auto const inst =
                ExtractSuccess<ResourcePointer<sample_lib::LoadedInstrument>>(tester, *result, request);
            CHECK_EQ(inst->instrument.name, instrument_name);
        }
    }

    SUBCASE("changing the loop in a WAV reloads the library that reads it") {
        using WavLoop = tests::WavLoopChunkEntry;
        auto const folder = tests::TempFolderUnique(tester);
        auto const library_folder = path::Join(scratch_arena, Array {folder, "Loop Library"_s});
        TRY(CreateDirectory(library_folder, {.create_intermediate_directories = true}));
        auto const write_wav = [&](u32 last_frame) {
            return WriteFile(path::Join(scratch_arena, Array {(String)library_folder, "loop.wav"_s}),
                             tests::MakeWav(1000, Array {WavLoop {0, 100, last_frame}}, scratch_arena));
        };
        TRY(write_wav(499));
        TRY(WriteFile(path::Join(scratch_arena, Array {(String)library_folder, "floe.lua"_s}), R"aaa(
local library = floe.new_library({ name = "Loops", tagline = "Tagline", author = "Tester" })
local instrument = floe.new_instrument(library, { name = "Inst" })
floe.add_region(instrument, { path = "loop.wav", root_key = 60, loop = { builtin_loop_from_file = true } })
return library
)aaa"_s));
        SetExtraScanFolders(server, Array {folder});
        RequestScanningOfUnscannedFolders(server);

        auto const wait_for_loop_end = [&](s64 end_frame) {
            auto const start = TimePoint::Now();
            while (start.SecondsFromNow() < 10) {
                {
                    auto lib =
                        FindLibraryRetained(server, sample_lib::IdFromAuthorAndName("Tester", "Loops"));
                    DEFER { lib.Release(); };
                    if (lib) {
                        auto const inst = lib->insts_by_id.Find("Inst");
                        if (inst && (*inst)->regions[0].loop.builtin_loop &&
                            (*inst)->regions[0].loop.builtin_loop->end_frame == end_frame)
                            return true;
                    }
                }
                SleepThisThread(5);
            }
            return false;
        };
        REQUIRE(wait_for_loop_end(500));
        TRY(write_wav(799));
        CHECK(wait_for_loop_end(800));
    }

    SUBCASE("randomly send lots of requests") {
        auto const lib_id = sample_lib::IdForMdataLibrary("SharedFilesMdata"_s);
        sample_lib::InstrumentId const inst_ids[] {
            {
                .library = lib_id,
                .inst_id = "Groups And Refs",
            },
            {
                .library = lib_id,
                .inst_id = "Groups And Refs (copy)",
            },
            {
                .library = lib_id,
                .inst_id = "Single Sample",
            },
            {
                .library = lib_id,
                .inst_id = "Auto Mapped Samples",
            },
        };
        auto const builtin_irs = GetEmbeddedIrs();

        constexpr u32 k_num_calls = 200;
        auto random_seed = RandomSeed();
        AtomicCountdown countdown {k_num_calls};

        auto& channel = OpenAsyncCommsChannel(server,
                                              {
                                                  .error_notifications = error_notif,
                                                  .result_added_callback = [&]() { countdown.CountDown(); },
                                                  .library_changed_callback = [](sample_lib::LibraryId) {},
                                              });
        DEFER { CloseAsyncCommsChannel(server, channel); };

        // We sporadically set/clear library folders to test the error handling of the loading thread
        bool has_scan_folder = false;

        for (auto _ : Range(k_num_calls)) {
            SendAsyncLoadRequest(
                server,
                channel,
                (RandomIntInRange(random_seed, 0, 2) == 0)
                    ? LoadRequest {sample_lib::IrId {
                          .library = sample_lib::k_builtin_library_id,
                          .ir_id {ToString(
                              RandomElement(Span<EmbeddedIr const> {builtin_irs.irs, builtin_irs.count},
                                            random_seed)
                                  .id)}}}
                    : LoadRequest {LoadRequestInstrumentIdWithLayer {
                          .id = RandomElement(Span<sample_lib::InstrumentId const> {inst_ids}, random_seed),
                          .layer_index = RandomIntInRange<u32>(random_seed, 0, k_num_layers - 1)}});

            SleepThisThread(RandomIntInRange(random_seed, 0, 3));

            // Let's make this a bit more interesting by simulating a file rename mid-move
            if (RandomIntInRange(random_seed, 0, 4) == 0) {
                if (has_scan_folder)
                    SetExtraScanFolders(server, {});
                else
                    SetExtraScanFolders(server, Array {libraries_dir});
                has_scan_folder = !has_scan_folder;
            }

            // Additionally, let's release one the results to test ref-counting/reuse
            if (auto r = channel.results.TryPop()) r->Release();
        }

        constexpr u32 k_timeout_secs = 25;
        auto const countdown_result = countdown.WaitUntilZero(k_timeout_secs * 1000);

        if (countdown_result == WaitResult::TimedOut) {
            tester.log.Error("Timed out waiting for library resource loading to complete");
            server.request_debug_dump_current_state.Store(true, StoreMemoryOrder::Release);
            SleepThisThread(1000);
            // We need to hard-exit without cleaning up because the loading thread is probably deadlocked
            __builtin_abort();
        }
    }

    return k_success;
}

} // namespace sample_lib_server

TEST_REGISTRATION(RegisterSampleLibraryServerTests) {
    REGISTER_TEST(sample_lib_server::TestSampleLibraryServer);
}
