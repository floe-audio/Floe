// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "preset_server.hpp"

#include <xxhash.h>

#include "foundation/container/arena_append_list.hpp"
#include "tests/framework.hpp"
#include "utils/logger/logger.hpp"

#include "common_infrastructure/state/state_coding.hpp"

constexpr bool k_skip_duplicate_presets = false;

// If all presets in this folder and all subfolders use the same single library, return that library.
static bool AllPresetsSingleLibrary(FolderNode const* node, Optional<sample_lib::LibraryId>& single_library) {
    if (auto const folder = node->user_data.As<PresetFolderListing const>()->folder) {
        if (folder->used_libraries.size > 3) return false;
        if (folder->used_libraries.size != 0) {
            ASSERT(folder->used_libraries.size == 1 || folder->used_libraries.size == 2 ||
                   folder->used_libraries.size == 3);

            Optional<sample_lib::LibraryId> library;
            if (folder->used_libraries.size != 1) {
                u8 num_proper_libraries = 0;
                for (auto const& lib : folder->used_libraries) {
                    if (lib.key != sample_lib::k_mirage_compat_library_id &&
                        lib.key != sample_lib::k_builtin_library_id) {
                        ++num_proper_libraries;
                        if (num_proper_libraries == 2) return false;
                        library = lib.key;
                    }
                }
            } else {
                library = (*folder->used_libraries.begin()).key;
            }

            if (library) {
                if (single_library) {
                    if (*single_library != *library) return false;
                } else {
                    single_library = *library;
                }
            }
        }
    }

    for (auto* child = node->first_child; child; child = child->next)
        if (!AllPresetsSingleLibrary(child, single_library)) return false;

    return true;
}

Optional<sample_lib::LibraryId> AllPresetsSingleLibrary(FolderNode const& node) {
    Optional<sample_lib::LibraryId> single_library {};
    if (AllPresetsSingleLibrary(&node, single_library)) return single_library;
    return k_nullopt;
}

PresetBank const* PresetBankAtNode(FolderNode const& node) {
    PresetBank const* metadata {};
    auto const listing = node.user_data.As<PresetFolderListing const>();
    if (listing->folder && listing->folder->preset_bank_info)
        metadata = &*listing->folder->preset_bank_info;
    else if (listing->fallback_preset_bank_info)
        metadata = listing->fallback_preset_bank_info;
    return metadata;
}

PresetBank const* ContainingPresetBank(FolderNode const* node) {
    for (auto f = node; f; f = f->parent)
        if (auto const info = PresetBankAtNode(*f); info) return info;
    return nullptr;
}

bool IsFactoryPresetBank(FolderNode const& bank_node) {
    if (auto const info = PresetBankAtNode(bank_node); info && info->factory) return true;
    auto const name = bank_node.display_name.size ? bank_node.display_name : bank_node.name;
    return ContainsCaseInsensitiveAscii(name, "factory presets"_s);
}

Optional<String> FolderPath(FolderNode const* folder, ArenaAllocator& arena) {
    if (!folder) return k_nullopt;

    BoundedArray<String, 20> parts;
    for (auto f = folder; f; f = f->parent)
        Append(parts, f->name);
    Reverse(parts);

    return path::Join(arena, parts);
}

bool IsInsideFolder(PresetFolderListing const* node, usize folder_node_hash) {
    FolderNode const* possible_parent = nullptr;
    for (auto f = &node->node; f; f = f->parent)
        if (f->Hash() == folder_node_hash) {
            possible_parent = f;
            break;
        }
    if (!possible_parent) return false;

    // The node and the possible parent must be in the same preset bank.
    if (ContainingPresetBank(&node->node) != ContainingPresetBank(possible_parent)) return false;
    return true;
}

bool HasNestedBank(FolderNode const& folder) {
    bool has_child_bank = false;
    auto root_pack = PresetBankAtNode(folder);
    ForEachNode(const_cast<FolderNode*>(&folder), [&](FolderNode const* node) {
        if (has_child_bank) return;
        if (node == &folder) return;
        auto bank = PresetBankAtNode(*node);
        if (!bank) return;
        if (root_pack != bank) has_child_bank = true;
    });
    return has_child_bank;
}

static u64 FolderContentsHash(FolderNode const* node) {
    // Using XOR and only when we have an all_presets_hash means it doesn't matter about the order or exact
    // hierarchy of the tree.
    u64 hash = 0;
    if (auto const folder = node->user_data.As<PresetFolderListing const>()->folder)
        hash ^= folder->all_presets_hash;
    for (auto n = node->first_child; n; n = n->next)
        hash ^= FolderContentsHash(n);
    return hash;
}

static String ExtensionForPreset(PresetFolder::Preset const& preset) {
    switch (preset.file_format) {
        case PresetFormat::Mirage: return preset.file_extension;
        case PresetFormat::Floe: return FLOE_PRESET_FILE_EXTENSION;
        case PresetFormat::Count: PanicIfReached();
    }
}

String PresetFolder::FullPathForPreset(PresetFolder::Preset const& preset, Allocator& a) const {
    auto path = path::Join(a, Array {scan_folder, folder, preset.name});
    path = FormatJoinAppendResizeAllocation(a, path, Array {ExtensionForPreset(preset)});
    return path;
}

// Compares against what FullPathForPreset would return, without building it.
bool PresetFolder::IsFullPathForPreset(PresetFolder::Preset const& preset, String path) const {
    auto const chars_equal = [](char a, char b) {
        if constexpr (IS_WINDOWS) {
            if (path::IsDirectorySeparator(a) && path::IsDirectorySeparator(b)) return true;
            return ToLowercaseAscii(a) == ToLowercaseAscii(b);
        }
        return a == b;
    };

    usize pos = 0;
    auto const matches_next = [&](String part) {
        if (path.size - pos < part.size) return false;
        for (auto const c : part)
            if (!chars_equal(path[pos++], c)) return false;
        return true;
    };

    for (auto const part : Array {scan_folder, folder, preset.name}) {
        if (!part.size) continue;
        if (pos && !path::IsDirectorySeparator(path[pos - 1]))
            if (pos == path.size || !path::IsDirectorySeparator(path[pos++])) return false;
        if (!matches_next(part)) return false;
    }

    return matches_next(ExtensionForPreset(preset)) && pos == path.size;
}

static Span<FolderNode> CloneFolderNodes(Span<FolderNode> folders, ArenaAllocator& arena) {
    auto result = arena.Alloc<FolderNode>(folders.size);
    auto listings = arena.Alloc<PresetFolderListing>(folders.size);

    auto const old_pointer_to_new_pointer = [&](FolderNode const* old_node) -> FolderNode* {
        if (!old_node) return nullptr;
        return result.data + (old_node - folders.data);
    };

    for (usize i = 0; i < folders.size; ++i) {
        result[i] = folders[i];
        result[i].parent = old_pointer_to_new_pointer(folders[i].parent);
        result[i].first_child = old_pointer_to_new_pointer(folders[i].first_child);
        result[i].next = old_pointer_to_new_pointer(folders[i].next);

        result[i].display_name = arena.Clone(folders[i].display_name);
        // result[i].name doesn't need cloning because it references into PresetFolder memory.

        ASSERT(folders[i].user_data.As<PresetFolderListing>());
        auto old_listing = folders[i].user_data.As<PresetFolderListing>();
        PLACEMENT_NEW(&listings[i])
        PresetFolderListing {
            .folder = nullptr, // The folder points to the old arena, so we can't copy it.
            .fallback_preset_bank_info = old_listing->fallback_preset_bank_info, // Static data.
            .node = result[i],
        };
        result[i].user_data = TypeErasedUserData::Create(&listings[i]);
    }

    return result;
}

// Reader thread
void StartScanningIfNeeded(PresetServer& server) {
    server.enable_scanning.Store(true, StoreMemoryOrder::Relaxed);
}

// Reader thread
Optional<String> FindPresetMatchingUuid(PresetServer& server, u64 preset_uuid, Allocator& allocator) {
    StartScanningIfNeeded(server);

    server.mutex.Lock();
    DEFER { server.mutex.Unlock(); };

    for (auto const folder : server.folders) {
        for (auto const& preset : folder->presets)
            if (preset.preset_uuid == preset_uuid) return folder->FullPathForPreset(preset, allocator);
    }

    return k_nullopt;
}

static u64 OldestVersion(Span<u64> versions) {
    auto oldest = versions[0];
    for (auto const v : versions)
        oldest = Min(oldest, v);
    return oldest;
}

// Reader thread
static void BeginReaderUsingVersion(MutexProtected<MallocArrayList<u64>>& active_versions,
                                    Atomic<u64>& oldest_version_in_use,
                                    u64 version) {
    active_versions.Use([&](auto& array) {
        Append(array, version);
        oldest_version_in_use.Store(OldestVersion(array), StoreMemoryOrder::Release);
    });
}

// Reader thread
static void EndReaderUsingVersion(MutexProtected<MallocArrayList<u64>>& active_versions,
                                  Atomic<u64>& oldest_version_in_use,
                                  u64 version) {
    active_versions.Use([&](auto& array) {
        RemoveValueSwapLast(array, version);
        if (array.size == 0)
            oldest_version_in_use.Store(PresetServer::k_no_version, StoreMemoryOrder::Release);
        else
            oldest_version_in_use.Store(OldestVersion(array), StoreMemoryOrder::Release);
    });
}

// Reader thread
BeginReadFoldersResult BeginReadFolders(PresetServer& server, ArenaAllocator& arena) {
    // Trigger the server to start the scanning process if its not already doing so.
    StartScanningIfNeeded(server);

    // We tell the server that we're reading the current version so that it knows not to delete any folders
    // that we might be using.
    auto const current_version = server.published_version.Load(LoadMemoryOrder::Acquire);
    BeginReaderUsingVersion(server.active_reader_versions, server.oldest_version_in_use, current_version);

    // We take a snapshot of the folders list so that the server can continue to modify it while we're
    // reading and we don't have to do locking or reference counting. We only copy pointers.
    server.mutex.Lock();
    DEFER { server.mutex.Unlock(); };

    ASSERT_EQ(server.folder_node_order_indices.size, server.folders.size);
    ASSERT_EQ(server.folder_display_order.size, server.folders.size);

    auto folders_nodes = CloneFolderNodes(server.folder_nodes, arena);
    auto preset_folders = arena.Alloc<PresetFolderListing const*>(server.folders.size);
    for (auto const [display_index, folder_index] : Enumerate(server.folder_display_order)) {
        auto& node = folders_nodes[server.folder_node_order_indices[folder_index]];
        auto node_listing = node.user_data.As<PresetFolderListing>();
        node_listing->folder = server.folders[folder_index];
        preset_folders[display_index] = node_listing;
    }

    auto preset_banks = arena.Alloc<PresetFolderListing const*>(server.folder_node_preset_bank_indices.size);
    for (auto const i : Range(server.folder_node_preset_bank_indices.size))
        preset_banks[i] =
            folders_nodes[server.folder_node_preset_bank_indices[i]].user_data.As<PresetFolderListing>();

    return {
        .snapshot =
            {
                .folders = preset_folders,
                .banks = preset_banks,
                .used_tags = server.used_tags,
                .used_libraries = {server.used_libraries.Clone(arena, CloneType::Deep)},
                .authors = {server.authors.Clone(arena, CloneType::Deep)},
                .has_preset_type = server.has_preset_type,
            },
        .handle = (PresetServerReadHandle)current_version,
    };
}

void EndReadFolders(PresetServer& server, PresetServerReadHandle handle) {
    EndReaderUsingVersion(server.active_reader_versions, server.oldest_version_in_use, (u64)handle);
}

static bool FolderIsSafeForDeletion(PresetFolder const& folder, u64 current_version, u64 in_use_version) {
    if (!folder.delete_after_version) return false;

    // If the folder was removed in a previous version, we would like to delete it if we can.
    if (*folder.delete_after_version < current_version) {

        // If there was no reader at the time we checked we can delete it because if a new
        // reader were to have started, it would have seen the current version and used that.
        if (in_use_version == PresetServer::k_no_version) return true;

        // If there were readers at the time we checked, we just need to make sure that the readers
        // are using a version after the folder was removed.
        if (in_use_version > *folder.delete_after_version) return true;
    }

    return false;
}

static void DeleteUnusedFolders(PresetServer& server) {
    ASSERT(CurrentThreadId() == server.server_thread_id);

    auto const current_version = server.published_version.Load(LoadMemoryOrder::Relaxed);
    auto const in_use_version = server.oldest_version_in_use.Load(LoadMemoryOrder::Acquire);

    server.folder_pool.RemoveIf([&](PresetFolder const& folder) {
        if (FolderIsSafeForDeletion(folder, current_version, in_use_version)) {
            LogDebug(
                ModuleName::PresetServer,
                "Deleting folder: {}, current_version: {}, in_use_version: {}, folder_deleted_version: {}",
                folder.folder,
                current_version,
                in_use_version,
                *folder.delete_after_version);
            return true;
        }
        return false;
    });
}

static void AddPresetToFolder(PresetFolder& folder,
                              ArenaAppendList<PresetFolder::Preset>& presets,
                              ArenaAllocator& scratch_arena,
                              dir_iterator::Entry const& entry,
                              StateSnapshot const& state,
                              u64 file_hash,
                              u64 full_path_hash,
                              PresetFormat file_format) {
    auto used_libraries =
        OrderedSet<sample_lib::LibraryId, NoHash, sample_lib::LibraryIdLessThanSet>::Create(folder.arena,
                                                                                            k_num_layers + 1);

    for (auto const& inst_id : state.inst_ids) {
        if (auto const& sampled_inst = inst_id.TryGet<sample_lib::InstrumentId>()) {
            folder.used_libraries.InsertGrowIfNeeded(folder.arena, sampled_inst->library);
            used_libraries.InsertWithoutGrowing(sampled_inst->library);
        }
    }

    if (state.ir_id) {
        if (state.ir_id->library != sample_lib::k_builtin_library_id) {
            folder.used_libraries.InsertGrowIfNeeded(folder.arena, state.ir_id->library);
            used_libraries.InsertWithoutGrowing(state.ir_id->library);
        }
    }

    ASSERT(state.extras.preset_uuid);

    presets.Append(scratch_arena,
                   PresetFolder::Preset {
                       .name = folder.arena.Clone(path::FilenameWithoutExtension(entry.subpath)),
                       .metadata {
                           .tags = ({
                               folder.used_tags |= state.metadata.tags;
                               state.metadata.tags;
                           }),
                           .author = folder.arena.Clone(state.metadata.author),
                           .description = folder.arena.Clone(state.metadata.description),
                       },
                       .author_hash = Hash(state.metadata.author.Items()),
                       .used_libraries = used_libraries,
                       .file_hash = file_hash,
                       .preset_uuid = state.extras.preset_uuid,
                       .full_path_hash = full_path_hash,
                       .file_extension = file_format == PresetFormat::Mirage
                                             ? (String)folder.arena.Clone(path::Extension(entry.subpath))
                                             : ""_s,
                       .file_format = file_format,
                   });
}

constexpr usize k_max_nested_folders = 10;

// There's a reasonable amount of aggregating work that needs to be done. We do this separately so that under
// the mutex all we need is to copy some contiguous data.
struct FoldersAggregateInfo {
    struct FolderNodeAllocator : Allocator {
        Span<u8> DoAlloc(usize size, usize) override {
            ASSERT(size == sizeof(FolderNode));
            ASSERT(used != folders.size);
            return Span<u8> {(u8*)&folders[used++], sizeof(FolderNode)};
        }
        bool DoTryResizeInPlace(Span<u8>, usize) override {
            PanicIfReached();
            return false;
        }
        void DoFree(Span<u8>) override { PanicIfReached(); }
        Span<FolderNode> UsedNodes() const { return {folders.data, used}; }
        Span<FolderNode> folders;
        usize used = 0;
    };

    struct ListingAllocator : Allocator {
        Span<u8> DoAlloc(usize size, usize) override {
            ASSERT(size == sizeof(PresetFolderListing));
            ASSERT(used != folders.size);
            return Span<u8> {(u8*)&folders[used++], sizeof(PresetFolderListing)};
        }
        bool DoTryResizeInPlace(Span<u8>, usize) override {
            PanicIfReached();
            return false;
        }
        void DoFree(Span<u8>) override { PanicIfReached(); }
        Span<PresetFolderListing> folders;
        usize used = 0;
    };

    FoldersAggregateInfo(ArenaAllocator& arena, usize folders_used) : arena {arena} {
        // We must know the full size up front so no reallocation happens.
        folder_node_allocator.folders = arena.Alloc<FolderNode>(folders_used);
        listing_allocator.folders = arena.Alloc<PresetFolderListing>(folders_used);
    }

    // IMPORTANT: you must call this in sorted folder order so that the nodes are created in the same order as
    // the folders.
    void AddFolder(PresetFolder const& folder) {
        {
            auto found = scan_folder_nodes.FindOrInsertGrowIfNeeded(arena, folder.scan_folder, nullptr);
            if (found.inserted) {
                found.element.data = folder_node_allocator.New<FolderNode>(FolderNode {
                    .name = folder.scan_folder,
                });
            }
            auto& root = found.element.data;

            auto node = FindOrInsertFolderNode(root,
                                               folder.folder,
                                               k_max_nested_folders,
                                               {
                                                   .node_allocator = folder_node_allocator,
                                                   .name_allocator = k_nullopt,
                                               });
            // It's possible that the folder is too nested, in which case we fallback to putting it inside the
            // root.
            if (!node) node = root;

            {
                auto listing = listing_allocator.NewUninitialised<PresetFolderListing>();
                PLACEMENT_NEW(listing)
                PresetFolderListing {
                    .folder = &folder,
                    .node = *node,
                };
                node->user_data = TypeErasedUserData::Create(listing);
            }

            for (auto n = node->parent; n; n = n->parent) {
                if (!n->user_data) {
                    auto listing = listing_allocator.NewUninitialised<PresetFolderListing>();
                    PLACEMENT_NEW(listing)
                    PresetFolderListing {
                        .folder = nullptr,
                        .fallback_preset_bank_info = nullptr,
                        .node = *n,
                    };
                    n->user_data = TypeErasedUserData::Create(listing);
                }
            }

            auto const index = CheckedCast<usize>(node - folder_node_allocator.folders.data);
            ASSERT(index < folder_node_allocator.used);
            Append(folder_node_indices, arena, index);
        }

        for (auto const& preset : folder.presets)
            AddPreset(preset);
    }

    void AddPreset(PresetFolder::Preset const& preset) {
        // Tags and libraries point to memory within each folder, so they share the same versioning as the
        // folders.

        used_tags |= preset.metadata.tags;

        for (auto const [lib_id, lib_id_hash] : preset.used_libraries)
            used_libraries.InsertGrowIfNeeded(arena, lib_id, lib_id_hash);

        if (preset.metadata.author.size) authors.InsertGrowIfNeeded(arena, preset.metadata.author);

        has_preset_type.Set(ToInt(preset.file_format));
    }

    // Floe didn't use to have preset banks. To smooth the transition for users, we detect all the preset
    // banks that existed before the Floe update and fill in the metadata for them.
    static PresetBank const* KnownPresetBank(FolderNode const* node) {
        auto const hash = FolderContentsHash(node);
        switch (hash) {
            case 17797709789825583399ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.AbstractEnergy.1"),
                    .subtitle = "Factory presets for Abstract Energy (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 17678716117694255396ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.Wraith.1"),
                    .subtitle = "Factory presets for Wraith (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 4522276088530940864ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.ArcticStrings.1"),
                    .subtitle = "Factory presets for Arctic Strings (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 17067796986821586660ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.CinematicAtmosphereToolkit.1"),
                    .subtitle = "Factory presets for Cinematic Atmosphere Toolkit (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 1113295807784802420ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.DeepConjuring.1"),
                    .subtitle = "Factory presets for Deep Conjuring (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 14194170911065684425ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.FeedbackLoops.1"),
                    .subtitle = "Factory presets for Feedback Loops (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 10657727448210940357ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.IsolatedSignals.1"),
                    .subtitle = "Factory presets for Isolated Signals (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 5014338070805093321ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.LostReveries.1"),
                    .subtitle = "Factory presets for Lost Reveries (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 13346224102117216586ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.MusicBoxSuiteFree.1"),
                    .subtitle = "Factory presets for Music Box Suite Free (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 10450269504034189798ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.MusicBoxSuite.1"),
                    .subtitle = "Factory presets for Music Box Suite (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 12314029761590835424ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.Phoenix.1"),
                    .subtitle = "Factory presets for Phoenix (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 1979436314251425427ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.ScenicVibrations.1"),
                    .subtitle = "Factory presets for Scenic Vibrations (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 5617954846491642181ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.Slow.1"),
                    .subtitle = "Factory presets for Slow (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 4523343789936516079ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.SqueakyGate.1"),
                    .subtitle = "Factory presets for Squeaky Gate (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 15901798520857468560ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.Dreamstates.1"),
                    .subtitle = "Factory presets for Dreamstates (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 9622774010603600999ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.Paranormal.1"),
                    .subtitle = "Factory presets for Paranormal (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 2299133524087718373ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.ScareTactics.1"),
                    .subtitle = "Factory presets for Scare Tactics (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 3960283021267125531ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.SignalInterference.1"),
                    .subtitle = "Factory presets for Signal Interference (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 2834298600494183622ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.Terracotta.1"),
                    .subtitle = "Factory presets for Terracotta (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 7286607532220839066ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.WraithDemo.1"),
                    .subtitle = "Factory presets for Wraith Demo (Mirage presets)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 3719497291850758672ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.Dulcitone"),
                    .subtitle = "Factory presets for Dulcitone"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 6899967127661925909ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.MusicBoxSuite"),
                    .subtitle = "Factory presets for Music Box Suite (Floe edition)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 9336774792391258852ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.MusicBoxSuiteFree"),
                    .subtitle = "Factory presets for Music Box Suite Free (Floe edition)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
            case 11142846282151865892ull: {
                static constexpr PresetBank k_metadata {
                    .id = HashFnv1a("com.FrozenPlain.MusicBoxSuiteFree.Beta"),
                    .subtitle = "Factory presets for Music Box Suite Free (Floe beta edition)"_s,
                    .revision = 1,
                    .factory = true,
                };
                return &k_metadata;
            }
        }
        return nullptr;
    }

    void Finalise(ArenaAllocator& scratch_arena) {
        for (auto [_, root, _] : scan_folder_nodes) {
            // Add preset bank info for banks that we know existed before Floe had metadata files.
            ForEachNode(root, [&](FolderNode* node) {
                auto listing = node->user_data.As<PresetFolderListing>();
                ASSERT(listing);
                if (auto const bank = KnownPresetBank(node)) listing->fallback_preset_bank_info = bank;
            });

            // We want to avoid root nodes from being 'known preset banks' because it has a strange UX and
            // complicates finding Floe-Details.
            if (auto root_listing = root->user_data.As<PresetFolderListing>();
                root_listing && root_listing->fallback_preset_bank_info) {
                for (auto* child = root->first_child; child; child = child->next) {
                    auto child_listing = child->user_data.As<PresetFolderListing>();
                    if (child_listing &&
                        child_listing->fallback_preset_bank_info == root_listing->fallback_preset_bank_info) {
                        // We found a child that has the same known bank. Let's prefer this over the root
                        // node.
                        root_listing->fallback_preset_bank_info = nullptr;
                        break;
                    }
                }
            }

            ArrayList<FolderNode*> miscellaneous_banks {};

            // Add orphaned PresetFolder nodes to new "Miscellaneous" banks.
            ForEachNode(root, [&](FolderNode* node) {
                if (!node->user_data.As<PresetFolderListing>()->folder) return;

                for (auto n = node; n; n = n->parent)
                    if (PresetBankAtNode(*n)) return;

                // The node is not part of any bank. We should see if we should create metadata for it
                // by again walking up the tree, this time looking for the topmost parent that has a
                // PresetFolder; we will put the metadata there.
                BoundedArray<FolderNode*, k_max_nested_folders> lineage {};
                for (auto n = node; n; n = n->parent)
                    AppendOrDrop(lineage, n);

                // Walk back down the lineage looking for a PresetFolder, we use the topmost one we find.
                for (usize i = lineage.size; i-- > 0;) {
                    if (auto const listing = lineage[i]->user_data.As<PresetFolderListing>();
                        listing->folder) {
                        AppendIfNotAlreadyThere(miscellaneous_banks, scratch_arena, lineage[i]);
                        break;
                    }
                }
            });

            if (miscellaneous_banks.size) {
                static constexpr PresetBank k_miscellaneous_info {
                    .id = k_misc_bank_id,
                    .subtitle = ""_s,
                };
                auto const node = FirstCommonAncestor(miscellaneous_banks);
                auto listing = node->user_data.As<PresetFolderListing>();
                listing->fallback_preset_bank_info = &k_miscellaneous_info;
            }

            ForEachNode(root, [&](FolderNode* node) {
                if (auto m = PresetBankAtNode(*node)) {
                    // Since we consider nesting of folders to be unimportant when identifying legacy banks,
                    // we can end up with the subfolder having the same metadata as the parent. We don't want
                    // to list both as separate banks so we walk up the tree to find the topmost folder with
                    // the same metadata. This was quite common with the old Mirage factory presets which had
                    // folders like LibraryName/Factory.
                    for (; node->parent && PresetBankAtNode(*node->parent) == m; node = node->parent)
                        ;
                    auto const index = CheckedCast<usize>(node - folder_node_allocator.folders.data);
                    AppendIfNotAlreadyThere(folder_node_preset_bank_indices, arena, index);
                }
            });

            // We want to tidy up bank display names to only show what is necessary but being verbose when we
            // have to.
            for (auto const node_index : folder_node_preset_bank_indices) {
                auto& node = folder_node_allocator.folders[node_index];

                auto const name = path::Filename(node.name);
                bool is_unique = true;
                for (auto const other_node_index : folder_node_preset_bank_indices) {
                    auto& other_node = folder_node_allocator.folders[other_node_index];
                    if (&node == &other_node) continue;
                    if (!PresetBankAtNode(other_node)) continue;
                    if (name == path::Filename(other_node.name)) {
                        is_unique = false;
                        break;
                    }
                }
                if (is_unique)
                    node.display_name = name;
                else {
                    auto listing = node.user_data.As<PresetFolderListing>();
                    ASSERT(listing);

                    ArenaAllocatorWithInlineStorage<2000> temp_arena {PageAllocator::Instance()};

                    auto const path =
                        listing->folder
                            ? (String)path::Join(
                                  temp_arena,
                                  Array {listing->folder->scan_folder, listing->folder->folder})
                            : (path::IsAbsolute(node.name) ? node.name : *FolderPath(&node, temp_arena));

                    node.display_name = path::MakeDisplayPath(path,
                                                              {
                                                                  .stylize_dir_separators = true,
                                                                  .compact_middle_sections = true,
                                                              },
                                                              arena);
                }
            }

            ForEachNode(root, [&](FolderNode* node) {
                node->Hash(); // Populate the hash cache.
            });
        }

        // Banks are listed by display name, mixing banks from different scan folders.
        Sort(folder_node_preset_bank_indices, [&](usize a, usize b) {
            if (auto const cmp = CompareCaseInsensitiveAscii(folder_node_allocator.folders[a].display_name,
                                                             folder_node_allocator.folders[b].display_name))
                return cmp < 0;
            return a < b;
        });

        // Folders are presented grouped by their bank in the same order as the banks, then in path order.
        auto const bank_rank_of_folder = ({
            auto ranks = scratch_arena.Alloc<usize>(folder_node_indices.size);
            for (auto const [folder_index, node_index] : Enumerate(folder_node_indices)) {
                Optional<usize> rank {};
                for (auto node = &folder_node_allocator.folders[node_index]; node && !rank;
                     node = node->parent)
                    rank = Find(folder_node_preset_bank_indices,
                                CheckedCast<usize>(node - folder_node_allocator.folders.data));
                ASSERT(rank.HasValue());
                ranks[folder_index] = *rank;
            }
            ranks;
        });
        folder_display_order = arena.Alloc<usize>(folder_node_indices.size);
        for (auto const folder_index : Range(folder_display_order.size))
            folder_display_order[folder_index] = folder_index;
        Sort(folder_display_order, [&](usize a, usize b) {
            if (bank_rank_of_folder[a] != bank_rank_of_folder[b])
                return bank_rank_of_folder[a] < bank_rank_of_folder[b];
            return a < b;
        });
    }

    // Call under the mutex.
    void CopyToServer(PresetServer& server) const {
        auto& published_arena = server.published_arena;
        published_arena.Reset();

        server.used_tags = used_tags;
        server.used_libraries = {used_libraries.Clone(published_arena, CloneType::Deep)};
        server.authors = {authors.Clone(published_arena, CloneType::Deep)};

        server.has_preset_type = has_preset_type;

        server.folder_nodes = CloneFolderNodes(folder_node_allocator.UsedNodes(), published_arena);
        server.folder_node_order_indices = published_arena.Clone(folder_node_indices);
        server.folder_node_preset_bank_indices = published_arena.Clone(folder_node_preset_bank_indices);
        server.folder_display_order = published_arena.Clone(folder_display_order);
    }

    ArenaAllocator& arena;
    TagsBitset used_tags {};
    Set<sample_lib::LibraryId, NoHash> used_libraries;
    Set<String> authors;
    FolderNodeAllocator folder_node_allocator;
    ListingAllocator listing_allocator;
    OrderedHashTable<String, FolderNode*> scan_folder_nodes;
    ArrayList<usize> folder_node_indices {};
    ArrayList<usize> folder_node_preset_bank_indices {};
    Span<usize> folder_display_order {};
    Bitset<ToInt(PresetFormat::Count)> has_preset_type {};
};

static void
AppendFolderAndPublish(PresetServer& server, PresetFolder* new_preset_folder, ArenaAllocator& scratch_arena) {
    ASSERT(CurrentThreadId() == server.server_thread_id);

    auto const insert_point = BinarySearchForSlotToInsert(server.folders, [&](PresetFolder const* folder) {
        if (folder->scan_folder == new_preset_folder->scan_folder) {
            if (folder->folder < new_preset_folder->folder) return -1;
            return 1;
        } else {
            if (folder->scan_folder < new_preset_folder->scan_folder) return -1;
            return 1;
        }
    });

    FoldersAggregateInfo info {scratch_arena,
                               ((server.folders.size + 1) * k_max_nested_folders) + server.scan_folders.size};
    for (auto const folder_index : Range(server.folders.size)) {
        // We call AddFolder at the correct ordered index.
        if (folder_index == insert_point) info.AddFolder(*new_preset_folder);
        info.AddFolder(*server.folders[folder_index]);
    }
    if (insert_point == server.folders.size) info.AddFolder(*new_preset_folder);
    info.Finalise(scratch_arena);

    server.mutex.Lock();
    DEFER { server.mutex.Unlock(); };

    Insert(server.folders, insert_point, new_preset_folder);

    info.CopyToServer(server);
    ASSERT_EQ(server.folders.size, server.folder_node_order_indices.size);

    server.published_version.FetchAdd(1, RmwMemoryOrder::AcquireRelease);
}

static void RemoveFolderAndPublish(PresetServer& server, usize index, ArenaAllocator& scratch_arena) {
    ASSERT(CurrentThreadId() == server.server_thread_id);

    auto& folder = *server.folders[index];
    folder.delete_after_version = server.published_version.Load(LoadMemoryOrder::Relaxed);
    if constexpr (k_skip_duplicate_presets)
        for (auto const& preset : folder.presets)
            server.preset_file_hashes.Delete(preset.file_hash);

    FoldersAggregateInfo info {scratch_arena,
                               ((server.folders.size + 1) * k_max_nested_folders) + server.scan_folders.size};
    for (auto const& existing_folder : server.folders) {
        if (existing_folder == &folder) continue;
        info.AddFolder(*existing_folder);
    }
    info.Finalise(scratch_arena);

    server.mutex.Lock();
    DEFER { server.mutex.Unlock(); };

    Remove(server.folders, index);

    info.CopyToServer(server);

    server.published_version.FetchAdd(1, RmwMemoryOrder::AcquireRelease);
}

static void ReplaceAndPublish(PresetServer& server,
                              usize existing_index,
                              PresetFolder* new_preset_folder,
                              ArenaAllocator& scratch_arena) {
    ASSERT(CurrentThreadId() == server.server_thread_id);

    auto& old_folder = *server.folders[existing_index];
    old_folder.delete_after_version = server.published_version.Load(LoadMemoryOrder::Relaxed);

    if constexpr (k_skip_duplicate_presets)
        for (auto const& preset : old_folder.presets)
            server.preset_file_hashes.Delete(preset.file_hash);

    FoldersAggregateInfo info {scratch_arena,
                               ((server.folders.size + 1) * k_max_nested_folders) + server.scan_folders.size};
    for (auto const folder_index : Range(server.folders.size))
        if (folder_index == existing_index)
            info.AddFolder(*new_preset_folder);
        else
            info.AddFolder(*server.folders[folder_index]);
    info.Finalise(scratch_arena);

    server.mutex.Lock();
    DEFER { server.mutex.Unlock(); };

    server.folders[existing_index] = new_preset_folder;

    info.CopyToServer(server);

    server.published_version.FetchAdd(1, RmwMemoryOrder::AcquireRelease);
}

static PresetFolder*
CreatePresetFolder(PresetServer& server, String scan_folder, String subfolder_of_scan_folder) {
    auto preset_folder = server.folder_pool.PrependUninitialised(server.arena);
    PLACEMENT_NEW(preset_folder) PresetFolder();
    preset_folder->scan_folder = preset_folder->arena.Clone(scan_folder);
    preset_folder->folder = ({
        auto f = preset_folder->arena.Clone(subfolder_of_scan_folder);
        if constexpr (IS_WINDOWS) Replace(f, '\\', '/');
        f;
    });

    return preset_folder;
}

static ErrorCodeOr<PresetBank>
ReadPresetBankFile(String path, ArenaAllocator& arena, ArenaAllocator& scratch_arena) {
    auto const file_data = TRY(ReadEntireFile(path, scratch_arena));
    return ParsePresetBankFile(file_data, arena);
}

using AncestorFolderIdentities = BoundedArray<FileIdentity, k_max_nested_folders + 1>;

static ErrorCodeOr<void> ScanFolder(PresetServer& server,
                                    String subfolder_of_scan_folder,
                                    ArenaAllocator& scratch_arena,
                                    PresetServer::ScanFolder& scan_folder,
                                    AncestorFolderIdentities& ancestor_folders,
                                    u32 depth = 0) {
    ASSERT(CurrentThreadId() == server.server_thread_id);

    if (depth > k_max_nested_folders) {
        LogError(ModuleName::PresetServer, "Too many nested folders in scan folder");
        return ErrorCode {FilesystemError::FolderContainsTooManyFiles};
    }

    auto const absolute_folder =
        (String)path::Join(scratch_arena, Array {(String)scan_folder.path, subfolder_of_scan_folder});

    // A symlink pointing to one of its own ancestors would otherwise have us descend until the depth limit.
    auto const folder_identity = ({
        Optional<FileIdentity> identity {};
        if (auto const o = GetFileIdentity(absolute_folder); o.HasValue()) identity = o.Value();
        identity;
    });
    if (folder_identity && Contains(ancestor_folders, *folder_identity)) return k_success;

    auto const entries = TRY(FindEntriesInFolder(scratch_arena,
                                                 absolute_folder,
                                                 {
                                                     .options =
                                                         {
                                                             .wildcard = "*",
                                                             .get_file_size = false,
                                                             .skip_dot_files = true,
                                                         },
                                                     .recursive = false,
                                                     .only_file_type = k_nullopt,
                                                 }));

    PresetFolder* preset_folder {};
    ArenaAppendList<PresetFolder::Preset> presets {};

    for (auto const& entry : entries) {
        if (entry.type != FileType::File) continue;

        if (path::Equal(entry.subpath, k_preset_bank_filename)) {
            if (!preset_folder)
                preset_folder = CreatePresetFolder(server, scan_folder.path, subfolder_of_scan_folder);
            preset_folder->preset_bank_info =
                TRY_OR(ReadPresetBankFile(path::Join(scratch_arena, Array {absolute_folder, entry.subpath}),
                                          preset_folder->arena,
                                          scratch_arena),
                       continue);
            continue;
        }

        auto const preset_format = PresetFormatFromPath(entry.subpath);
        if (!preset_format) continue;

        if constexpr (IS_WINDOWS) Replace(entry.subpath, '\\', '/');

        auto const full_path = (String)path::Join(scratch_arena, Array {absolute_folder, entry.subpath});

        auto const file_data = TRY_OR(ReadEntireFile(full_path, scratch_arena), {
            LogDebug(ModuleName::PresetServer, "filesystem: failed to read {}, {}", entry.subpath, error);
            continue;
        });
        DEFER {
            if (file_data.size) scratch_arena.Free(file_data.ToByteSpan());
        };

        auto const file_hash = XXH3_64bits(file_data.data, file_data.size) + HashFnv1a((String)entry.subpath);

        if constexpr (k_skip_duplicate_presets) {
            if (server.preset_file_hashes.Contains(file_hash)) continue;
            server.preset_file_hashes.Insert(file_hash);
        }

        auto reader = Reader::FromMemory(file_data);
        auto const snapshot = TRY_OR(LoadPresetFile(*preset_format, reader, scratch_arena), {
            LogDebug(ModuleName::PresetServer, "preset: failed to read {}, {}", entry.subpath, error);
            continue;
        });

        if (!preset_folder)
            preset_folder = CreatePresetFolder(server, scan_folder.path, subfolder_of_scan_folder);

        AddPresetToFolder(*preset_folder,
                          presets,
                          scratch_arena,
                          entry,
                          snapshot,
                          file_hash,
                          Hash(full_path),
                          *preset_format);
    }

    if (preset_folder) {
        preset_folder->presets = preset_folder->arena.Alloc<PresetFolder::Preset>(presets.size);
        usize preset_index = 0;
        for (auto const& preset : presets)
            preset_folder->presets[preset_index++] = preset;

        Sort(preset_folder->presets,
             [](PresetFolder::Preset const& a, PresetFolder::Preset const& b) { return a.name < b.name; });

        // After sorting, we can compute the overall hash.
        preset_folder->all_presets_hash = HashInitFnv1a();
        for (auto const& preset : preset_folder->presets)
            HashUpdateFnv1a(preset_folder->all_presets_hash, preset.file_hash);

        // Check if there's an existing folder with the same scan_folder and folder path.
        Optional<usize> existing_folder_index {};
        for (auto const i : Range(server.folders.size)) {
            auto const& existing = *server.folders[i];
            if (existing.scan_folder == preset_folder->scan_folder &&
                existing.folder == preset_folder->folder) {
                existing_folder_index = i;
                break;
            }
        }

        if (existing_folder_index)
            ReplaceAndPublish(server, *existing_folder_index, preset_folder, scratch_arena);
        else
            AppendFolderAndPublish(server, preset_folder, scratch_arena);
    }

    if (folder_identity) Append(ancestor_folders, *folder_identity);
    DEFER {
        if (folder_identity) Pop(ancestor_folders);
    };

    for (auto const& entry : entries) {
        if (entry.type == FileType::Directory) {
            TRY(ScanFolder(server,
                           path::Join(scratch_arena, Array {subfolder_of_scan_folder, entry.subpath}),
                           scratch_arena,
                           scan_folder,
                           ancestor_folders,
                           depth + 1));
        }
    }

    return k_success;
}

static ErrorCodeOr<void>
ScanFolder(PresetServer& server, ArenaAllocator& scratch_arena, PresetServer::ScanFolder& scan_folder) {
    ASSERT(CurrentThreadId() == server.server_thread_id);
    if (scan_folder.scanned) return k_success;
    scan_folder.scanned = true;
    AncestorFolderIdentities ancestor_folders;
    TRY(ScanFolder(server, "", scratch_arena, scan_folder, ancestor_folders));
    return k_success;
}

static void ServerThread(PresetServer& server) {
    server.server_thread_id = CurrentThreadId();

    auto watcher = ({
        Optional<DirectoryWatcher> w {};
        auto o = CreateDirectoryWatcher(PageAllocator::Instance());
        if (o.HasValue()) w = o.ReleaseValue();
        Move(w);
    });
    DEFER {
        if (PanicOccurred()) return;
        if (watcher) DestoryDirectoryWatcher(*watcher);
    };

    ArenaAllocator scratch_arena {PageAllocator::Instance()};

    while (!server.end_thread.Load(LoadMemoryOrder::Acquire)) {
        scratch_arena.Reset();

        server.work_signaller.WaitUntilSignalledOrSpurious(250u);

        if (!server.enable_scanning.Load(LoadMemoryOrder::Relaxed)) continue;

        // Batch up changes.
        ArrayList<PresetServer::ScanFolder*> rescan_folders {};

        // Consume requests
        {
            server.requests_mutex.Lock();
            DEFER { server.requests_mutex.Unlock(); };

            if (server.scan_folders_request) {
                RemoveValueIfSwapLast(server.scan_folders, [&](PresetServer::ScanFolder const& scan_folder) {
                    // Never remove the always scanned folder.
                    if (scan_folder.always_scanned_folder) return false;

                    // We don't remove the folder if it's in the new set of folders.
                    if (path::Contains(*server.scan_folders_request, scan_folder.path)) return false;

                    // The folder is not in the new set of folders. We should remove the preset
                    // folders that relate to it so they disappear from the listing.
                    for (usize i = 0; i < server.folders.size;) {
                        auto& preset_folder = *server.folders[i];
                        if (preset_folder.scan_folder == scan_folder.path)
                            RemoveFolderAndPublish(server, i, scratch_arena);
                        else
                            ++i;
                    }

                    server.scan_folder_path_pool.Free(scan_folder.path);
                    return true;
                });

                for (auto const& path : *server.scan_folders_request) {
                    bool already_exists = false;
                    for (auto& f : server.scan_folders) {
                        if (path::Equal(f.path, path)) {
                            already_exists = true;
                            break;
                        }
                    }

                    if (already_exists) continue;

                    Append(server.scan_folders,
                           PresetServer::ScanFolder {
                               .path = server.scan_folder_path_pool.Clone(path, server.arena),
                               .always_scanned_folder = false,
                               .scanned = false,
                           });
                }

                server.scan_folders_request = k_nullopt;
            }

            for (auto const rescan_folder : server.rescan_folder_requests)
                for (auto& f : server.scan_folders)
                    if (path::Equal(f.path, rescan_folder) || path::IsWithinDirectory(rescan_folder, f.path))
                        AppendIfNotAlreadyThere(rescan_folders, scratch_arena, &f);
            server.rescan_folder_requests.Clear();

            server.requests_arena.FreeAll();
        }

        if (server.rescan_all_requested.Exchange(false, RmwMemoryOrder::AcquireRelease))
            for (auto& f : server.scan_folders)
                AppendIfNotAlreadyThere(rescan_folders, scratch_arena, &f);

        if (watcher) {
            auto const dirs_to_watch = ({
                auto dirs = scratch_arena.Alloc<DirectoryToWatch>(server.scan_folders.size);
                for (auto const [folder_index, f] : Enumerate(server.scan_folders)) {
                    dirs[folder_index] = {
                        .path = f.path,
                        .recursive = true,
                        .user_data = &f,
                    };
                }
                dirs;
            });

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
            } else {
                auto const dir_changes_span = outcome.Value();
                for (auto const& dir_changes : dir_changes_span) {
                    bool found = false;
                    for (auto& f : server.scan_folders) {
                        if ((void*)&f == dir_changes.linked_dir_to_watch->user_data) {
                            found = true;
                            break;
                        }
                    }
                    ASSERT(found);

                    auto& scan_folder =
                        *(PresetServer::ScanFolder*)dir_changes.linked_dir_to_watch->user_data;

                    if (dir_changes.error) {
                        // IMPROVE: handle this
                        LogDebug(ModuleName::SampleLibraryServer,
                                 "Reading directory changes failed for {}: {}",
                                 scan_folder.path,
                                 dir_changes.error);
                        continue;
                    }

                    for (auto const& subpath_changeset : dir_changes.subpath_changesets) {
                        // Changes to the watched directory itself.
                        if (subpath_changeset.subpath.size == 0) continue;

                        // For now, we ignore the granularity of the changes and just rescan the whole
                        // folder. IMPROVE: handle changes more granularly.
                        AppendIfNotAlreadyThere(rescan_folders, scratch_arena, &scan_folder);
                    }
                }
            }
        }

        // Mark rescan for any requested.
        for (auto scan_folder : rescan_folders) {
            for (auto f : server.folders)
                if (f->scan_folder == scan_folder->path) f->awaiting_rescan = true;

            scan_folder->scanned = false; // Force a rescan.
        }

        for (auto& scan_folder : server.scan_folders) {
            auto const o = ScanFolder(server, scratch_arena, scan_folder);
            auto const error_id = HashMultiple(Array {"preset-server"_s, scan_folder.path});
            if (o.HasError()) {
                if (!scan_folder.always_scanned_folder) {
                    if (auto err = server.error_notifications.BeginWriteError(error_id)) {
                        DEFER { server.error_notifications.EndWriteError(*err); };
                        WriteAdvanceTruncating(err->title, "Failed to scan presets folder"_s);
                        WriteAdvanceTruncating(err->message, scan_folder.path);
                        err->error_code = o.Error();
                    }
                }
            } else {
                server.error_notifications.RemoveError(error_id);
            }
        }

        // Scanning never updates a folder in place: each folder it finds becomes a new, unmarked object that
        // replaces the old one. So any folder still marked wasn't found and no longer exists. Iterate
        // backwards because removal shifts later elements.
        for (usize index = server.folders.size; index-- > 0;)
            if (server.folders[index]->awaiting_rescan) RemoveFolderAndPublish(server, index, scratch_arena);

        // At the end of the tick, check if we can set is_scanning to false.
        bool wake_is_scanning = false;
        {
            server.requests_mutex.Lock();
            DEFER { server.requests_mutex.Unlock(); };

            if (!server.scan_folders_request && !server.rescan_folder_requests.size) {
                if (server.is_scanning.Exchange(false, RmwMemoryOrder::AcquireRelease))
                    wake_is_scanning = true;
            }
        }
        if (wake_is_scanning) WakeWaitingThreads(server.is_scanning, NumWaitingThreads::All);

        DeleteUnusedFolders(server);
    }

    ASSERT(server.oldest_version_in_use.Load(LoadMemoryOrder::Relaxed) == PresetServer::k_no_version);
    server.folder_pool.Clear();
}

bool WaitIfFoldersAreScanning(PresetServer& server, Optional<u32> timeout) {
    ASSERT(server.enable_scanning.Load(LoadMemoryOrder::Acquire));

    Stopwatch stopwatch;
    while (true) {
        auto const elapsed = stopwatch.MillisecondsElapsed();
        if (timeout && *timeout != 0 && elapsed >= *timeout) return false;

        if (server.is_scanning.Load(LoadMemoryOrder::Acquire)) {
            if (timeout && *timeout == 0) return false;
            WaitIfValueIsExpected(server.is_scanning,
                                  true,
                                  timeout ? CheckedCast<u32>(*timeout - elapsed) : k_nullopt);
            continue;
        } else {
            break;
        }
    }

    return true;
}

bool AreFoldersScanning(PresetServer& server) { return !WaitIfFoldersAreScanning(server, 0u); }

void RescanFolder(PresetServer& server, String folder) {
    {
        server.requests_mutex.Lock();
        DEFER { server.requests_mutex.Unlock(); };

        server.rescan_folder_requests.Append(server.requests_arena, server.requests_arena.Clone(folder));
        server.is_scanning.Store(true, StoreMemoryOrder::Release);
    }
    server.work_signaller.Signal();
}

void RescanAllFolders(PresetServer& server) {
    server.rescan_all_requested.Store(true, StoreMemoryOrder::Release);
    server.is_scanning.Store(true, StoreMemoryOrder::Release);
    server.work_signaller.Signal();
}

void SetExtraScanFolders(PresetServer& server, Span<String const> folders) {
    ASSERT(folders.size <= k_max_extra_scan_folders);
    {
        server.requests_mutex.Lock();
        DEFER { server.requests_mutex.Unlock(); };

        server.scan_folders_request = server.requests_arena.Clone(folders, CloneType::Deep);
        server.is_scanning.Store(true, StoreMemoryOrder::Release);
    }
    server.work_signaller.Signal();
}

void InitPresetServer(PresetServer& server, String always_scanned_folder) {
    Append(server.scan_folders,
           {
               // We can use the server arena directly because the server thread isn't running yet.
               .path = server.scan_folder_path_pool.Clone(always_scanned_folder, server.arena),
               .always_scanned_folder = true,
           });
    server.is_scanning.Store(true, StoreMemoryOrder::Release);

    server.thread.Start([&server]() { ServerThread(server); }, "presets");
}

void ShutdownPresetServer(PresetServer& server) {
    server.end_thread.Store(true, StoreMemoryOrder::Release);
    server.work_signaller.Signal();
    server.thread.Join();
    if (server.is_scanning.Exchange(false, RmwMemoryOrder::AcquireRelease))
        WakeWaitingThreads(server.is_scanning, NumWaitingThreads::All);
}

TEST_CASE(TestPresetServer) {
    auto const folder =
        (String)path::Join(tester.scratch_arena,
                           Array {tests::TestFilesFolder(tester), tests::k_preset_test_files_subdir});

    ThreadsafeErrorNotifications errors;
    PresetServer server {.error_notifications = errors};

    InitPresetServer(server, folder);
    DEFER { ShutdownPresetServer(server); };

    SUBCASE("instant shutdown") {}

    SUBCASE("enable and shutdown") { StartScanningIfNeeded(server); }

    SUBCASE("wait") {
        StartScanningIfNeeded(server);
        CHECK(WaitIfFoldersAreScanning(server, k_nullopt));

        CHECK(!AreFoldersScanning(server));

        // We should now have some folders.
        auto const [snapshot, handle] = BeginReadFolders(server, tester.scratch_arena);
        DEFER { EndReadFolders(server, handle); };

        CHECK_EQ(snapshot.folders.size, 1u);
        CHECK_EQ(snapshot.banks.size, 1u);

        auto const& bank_listing = REQUIRE_DEREF(snapshot.banks[0]);
        auto const bank = PresetBankAtNode(bank_listing.node);
        REQUIRE(bank);

        auto const root_folder = ({
            PresetFolderListing const* found = nullptr;
            for (auto const folder_listing : snapshot.folders) {
                if (FolderPath(&folder_listing->node, tester.scratch_arena) == folder) {
                    found = folder_listing;
                    break;
                }
            }
            found;
        });
        auto const& f = REQUIRE_DEREF(root_folder);
        REQUIRE(f.folder);
        CHECK(ContainingPresetBank(&f.node) == bank);
    }

    return k_success;
}

TEST_CASE(TestIsFullPathForPreset) {
    auto& scratch_arena = tester.scratch_arena;

    for (auto const subfolder : Array {"sub/folder"_s, ""_s}) {
        PresetFolder folder {};
        folder.scan_folder = IS_WINDOWS ? "C:\\presets"_s : "/presets"_s;
        folder.folder = subfolder;

        PresetFolder::Preset const floe_preset {.name = "My Preset"_s, .file_format = PresetFormat::Floe};
        PresetFolder::Preset const mirage_preset {
            .name = "Old"_s,
            .file_extension = ".mirage-wraith"_s,
            .file_format = PresetFormat::Mirage,
        };

        for (auto const& preset : Array {floe_preset, mirage_preset}) {
            auto const full_path = folder.FullPathForPreset(preset, scratch_arena);
            CAPTURE(full_path);
            CHECK(folder.IsFullPathForPreset(preset, full_path));
            CHECK(!folder.IsFullPathForPreset(preset, full_path.SubSpan(0, full_path.size - 1)));
            CHECK(!folder.IsFullPathForPreset(preset, full_path.SubSpan(1)));
            CHECK(!folder.IsFullPathForPreset(preset, Format(scratch_arena, "{}x", full_path)));
            CHECK(!folder.IsFullPathForPreset(preset, ""_s));

            auto const uppercased = scratch_arena.Clone(full_path);
            for (auto& c : uppercased)
                c = ToUppercaseAscii(c);
            CHECK_EQ(folder.IsFullPathForPreset(preset, uppercased), (bool)IS_WINDOWS);
        }
        CHECK(
            !folder.IsFullPathForPreset(floe_preset, folder.FullPathForPreset(mirage_preset, scratch_arena)));
    }

    return k_success;
}

TEST_REGISTRATION(RegisterPresetServerTests) {
    REGISTER_TEST(TestPresetServer);
    REGISTER_TEST(TestIsFullPathForPreset);
}
