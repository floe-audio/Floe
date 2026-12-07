// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "utils/error_notifications.hpp"
#include "utils/thread_extra/thread_extra.hpp"

#include "common_infrastructure/constants.hpp"
#include "common_infrastructure/preset_bank_info.hpp"
#include "common_infrastructure/state/state_coding.hpp"
#include "common_infrastructure/state/state_snapshot.hpp"

// Preset folders are designed to be unconnected to other folders. They are the granular unit of scanning and
// updating. The hierarchy of folders is represented separately in a FolderNode tree - this has to be built
// for a specific point in time, whereas PresetFolders can be created and destroyed as per our epoch-based
// reclamation scheme.
struct PresetFolder {
    struct Preset {
        String name {};
        StateMetadataRef metadata {};
        u64 author_hash {}; // cached Hash(metadata.author)
        OrderedSet<sample_lib::LibraryId, NoHash, sample_lib::LibraryIdLessThanSet> used_libraries {};
        u64 file_hash {}; // used for duplicate detection
        u64 preset_uuid {}; // stable ID across changes/renames
        u64 full_path_hash {};
        String file_extension {}; // Only if file_format is Mirage. Mirage had variable extensions.
        PresetFormat file_format {};
    };

    String FullPathForPreset(Preset const& preset, Allocator& a) const;

    ArenaAllocator arena {Malloc::Instance(), 0, 512};

    String scan_folder {};
    String folder {}; // subpath of scan_folder, if any
    DynamicArrayUnmanaged<Preset> presets {};
    Set<sample_lib::LibraryId, NoHash> used_libraries {};
    TagsBitset used_tags {};

    Optional<PresetBank> preset_bank_info {}; // From metadata file (primary importance)

    u64 all_presets_hash {}; // Hash of all presets in this folder.

    // private
    Optional<u64> delete_after_version {};
    bool awaiting_rescan {}; // Server thread only.
};

struct PresetServer {
    struct ScanFolder {
        String path {};
        bool always_scanned_folder {};
        bool scanned {};
    };

    static constexpr u64 k_no_version = (u64)-1;

    ThreadsafeErrorNotifications& error_notifications;

    // The reader thread can send the server an array of folder that it should scan.
    Mutex scan_folders_request_mutex;
    ArenaAllocator scan_folders_request_arena {Malloc::Instance(), 0, 128};
    Optional<Span<String>> scan_folders_request {};
    MutexProtected<DynamicArray<char>> rescan_folder_requests {Malloc::Instance()};

    // Preset thread. Only used by free-list allocators so it's bounded by peak usage.
    ArenaAllocator arena {PageAllocator::Instance()};

    ArenaList<PresetFolder> folder_pool {}; // Allocation for folders
    PathPool scan_folder_path_pool {};

    Mutex mutex;

    // We're using a sort of basic "epoch-based reclamation" to delete folders that are no longer in use
    // without the reader having to do much locking.
    Atomic<u64> published_version {};

    // Multiple readers support: track all active reader versions and maintain the oldest
    MutexProtected<DynamicArray<u64>> active_reader_versions {Malloc::Instance()};
    Atomic<u64> oldest_version_in_use = k_no_version;

    // The next fields are versioned and mutex protected
    DynamicArray<PresetFolder*> folders {Malloc::Instance()};

    // Aggregate info rebuilt from scratch on every publish. Only read under the mutex (readers copy it), so
    // the arena can be reset each time.
    ArenaAllocator published_arena {PageAllocator::Instance()};
    TagsBitset used_tags {};
    Set<sample_lib::LibraryId, NoHash> used_libraries {};
    Set<String> authors {};
    Span<FolderNode> folder_nodes {};
    Span<usize> folder_node_order_indices {};
    Span<usize> folder_node_preset_bank_indices {};
    Span<usize> folder_display_order {}; // Indices into folders.

    DynamicSet<u64, NoHash> preset_file_hashes {Malloc::Instance()};
    Bitset<ToInt(PresetFormat::Count)> has_preset_type {};

    DynamicArrayBounded<ScanFolder, k_max_extra_scan_folders + 1> scan_folders {};

    Thread thread;
    WorkSignaller work_signaller;
    u64 server_thread_id {};
    Atomic<bool> end_thread {false};

    Atomic<bool> enable_scanning {};
    Atomic<u32> is_scanning {};
    Atomic<bool> rescan_all_requested {false};
};

void InitPresetServer(PresetServer& server, String always_scanned_folder);
void ShutdownPresetServer(PresetServer& server);

void SetExtraScanFolders(PresetServer& server, Span<String const> folders);

// A 'listing' augments a FolderNode with more preset-specific information such as the PresetFolder
// (immutable), and preset bank info. For convenience, the node's user_data is also points to this listing so
// that given only a node you can get the listing.
struct PresetFolderListing {
    // May be null if the folder does not contain any presets, in which case it's just a node in the folder
    // tree.
    PresetFolder const* folder;

    // This is of secondary importance if preset_bank_info is specified in PresetFolder.
    PresetBank const* fallback_preset_bank_info;

    // The node's user_data is this listing.
    FolderNode const& node;
};

// If all presets in this folder and all subfolders use the same single library, return that library.
Optional<sample_lib::LibraryId> AllPresetsSingleLibrary(FolderNode const& node);

// The bank associated with a specific node, if there is any.
PresetBank const* PresetBankAtNode(FolderNode const& node);

// The bank that is node is part of.
PresetBank const* ContainingPresetBank(FolderNode const* node);

// The bank ships with a library rather than being user-made: its metadata says so, or its folder name
// contains "factory presets".
bool IsFactoryPresetBank(FolderNode const& bank_node);

bool IsInsideFolder(PresetFolderListing const* listing, usize folder_node_hash);

bool HasNestedBank(FolderNode const& node);

// Real filepath to the folder.
Optional<String> FolderPath(FolderNode const* folder, ArenaAllocator& arena);

struct PresetsSnapshot {
    // Folders that contain presets, grouped by bank in bank order, then sorted by path. These will have
    // non-null PresetFolderListing::folder.
    Span<PresetFolderListing const*> folders;

    // Root nodes of all preset banks, sorted by display name. All presets are guaranteed to be inside one of
    // these nodes. Presets that aren't explicitly put into banks will be smartly grouped into "misc" banks.
    Span<PresetFolderListing const*> banks;

    // Additional convenience data
    TagsBitset used_tags;
    Set<sample_lib::LibraryId, NoHash> used_libraries;
    Set<String> authors;
    Bitset<ToInt(PresetFormat::Count)> has_preset_type {};
};

// Opaque handle that must be returned to EndReadFolders when done reading the snapshot.
enum class PresetServerReadHandle : u64 {};

struct BeginReadFoldersResult {
    PresetsSnapshot snapshot;
    PresetServerReadHandle handle;
};

// Trigger the server to start the scanning process if its not already doing so.
void StartScanningIfNeeded(PresetServer& server);

BeginReadFoldersResult BeginReadFolders(PresetServer& server, ArenaAllocator& arena);
void EndReadFolders(PresetServer& server, PresetServerReadHandle handle);

Optional<String> FindPresetMatchingUuid(PresetServer& server, u64 preset_uuid, Allocator& allocator);

// Waits until all folders have finished scanning.
// Returns true if loading completed, false if timeout was reached. If timeout is nullopt, waits indefinitely.
// If timeout is 0, just returns 'is scanning' status immediately.
// Must have called StartScanningIfNeeded before this.
// [threadsafe]
bool WaitIfFoldersAreScanning(PresetServer& server, Optional<u32> timeout);
bool AreFoldersScanning(PresetServer& server);

void RescanFolder(PresetServer& server, String folder);

void RescanAllFolders(PresetServer& server);
