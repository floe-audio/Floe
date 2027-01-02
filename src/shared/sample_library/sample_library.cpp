// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sample_library.hpp"

#include "base/os/threading.hpp"
#include "base/testing/test_framework.hpp"

#include "shared/descriptors/constants.hpp"

namespace sample_lib {

struct LibraryIdStringRegistryData {
    ArenaStartingFixed<256> arena;
    HashTable<LibraryId, String, NoHash> table;
};

alignas(LibraryIdStringRegistryData) static u8 g_registry_storage[sizeof(LibraryIdStringRegistryData)];
static LibraryIdStringRegistryData* g_registry {};
static MutexThin g_registry_mutex {};

static LibraryIdStringRegistryData& LibraryIdStringRegistry() {
    if (!g_registry) {
        g_registry =
            PLACEMENT_NEW(g_registry_storage) LibraryIdStringRegistryData {.arena = {Malloc::Instance()}};
        g_registry->table.InsertGrowIfNeeded(g_registry->arena,
                                             k_builtin_library_id,
                                             k_builtin_library_id_string);
        g_registry->table.InsertGrowIfNeeded(g_registry->arena,
                                             k_mirage_compat_library_id,
                                             k_mirage_compat_library_id_string);
    }
    return *g_registry;
}

static void RegisterLibraryIdString(LibraryId id, String id_string) {
    if (!id || !id_string.size) return;
    g_registry_mutex.Lock();
    DEFER { g_registry_mutex.Unlock(); };
    auto& reg = LibraryIdStringRegistry();
    auto result = reg.table.FindOrInsertGrowIfNeeded(reg.arena, id, {});
    if (result.inserted) result.element.data = reg.arena.Clone(id_string);
}

Optional<String> LookupLibraryIdString(LibraryId id) {
    g_registry_mutex.Lock();
    DEFER { g_registry_mutex.Unlock(); };
    auto& reg = LibraryIdStringRegistry();
    if (auto s = reg.table.Find(id)) return *s;
    return k_nullopt;
}

bool LibraryIdLessThan(LibraryId a, LibraryId b) {
    auto const [str_a, str_b] = [&]() {
        g_registry_mutex.Lock();
        DEFER { g_registry_mutex.Unlock(); };
        auto& reg = LibraryIdStringRegistry();
        // We copy the strings out because the table can move its elements when another thread registers an
        // ID. The characters themselves are never moved or freed.
        auto const find = [&](LibraryId id) -> Optional<String> {
            if (auto const s = reg.table.Find(id)) return *s;
            return k_nullopt;
        };
        return Pair<Optional<String>, Optional<String>> {
            find(a),
            find(b),
        };
    }();
    if (str_a && str_b) return *str_a < *str_b;
    if (str_a) return true;
    if (str_b) return false;
    return a < b;
}

LibraryId HashLibraryIdString(String id_string) {
    auto const id = HashLibraryIdStringWithoutRegistration(id_string);
    RegisterLibraryIdString(id, id_string);
    return id;
}

bool LibraryIdLessThanSet(LibraryId const& a,
                          DummyValueType const&,
                          LibraryId const& b,
                          DummyValueType const&) {
    return LibraryIdLessThan(a, b);
}

static usize IdStringFromAuthorAndName(String author, String name, MutableString out) {
    ASSERT(author.size <= k_max_library_author_size);
    ASSERT(name.size <= k_max_library_name_size);
    ASSERT(out.size >= author.size + name.size + k_default_library_id_separator.size);
    usize pos = 0;
    WriteAdvance(pos, out, name);
    WriteAdvance(pos, out, " - "_s);
    WriteAdvance(pos, out, author);
    return pos;
}

String IdStringFromAuthorAndNameAlloc(String author, String name, Allocator& allocator) {
    auto const result = allocator.Alloc<char>(author.size + name.size + k_default_library_id_separator.size);
    IdStringFromAuthorAndName(author, name, result);
    return result;
}

LibraryId IdFromAuthorAndName(String author, String name) {
    Array<char, k_max_library_id_size> buffer;
    return HashLibraryIdString({buffer.data, IdStringFromAuthorAndName(author, name, buffer)});
}

constexpr auto k_mirage_library_id_suffix = " - FrozenPlain - OG"_s;

static usize IdStringForMdataLibrary(String name, MutableString out) {
    ASSERT(name.size + k_mirage_library_id_suffix.size <= k_max_library_id_size);
    usize pos = 0;
    WriteAdvance(pos, out, name);
    WriteAdvance(pos, out, k_mirage_library_id_suffix);
    return pos;
}

String IdStringForMdataLibraryAlloc(String name, Allocator& arena) {
    auto const result = arena.Alloc<char>(name.size + k_mirage_library_id_suffix.size);
    IdStringForMdataLibrary(name, result);
    return result;
}

LibraryId IdForMdataLibrary(String name) {
    Array<char, k_max_library_id_size> buffer;
    return HashLibraryIdString({buffer.data, IdStringForMdataLibrary(name, buffer)});
}

ErrorCodeOr<u64> Hash(String path, Reader& reader, FileFormat format) {
    switch (format) {
        case FileFormat::Mdata: return MdataHash(path, reader);
        case FileFormat::Lua: return LuaHash(path, reader);
    }
    PanicIfReached();
    return {};
}

u64 LegacyPersistentInstHash(Instrument const& inst) {
    return HashMultipleFnv1a(Array {inst.name,
                                    inst.library.file_format_specifics.tag == FileFormat::Mdata
                                        ? k_old_mirage_author
                                        : inst.library.author,
                                    inst.library.name});
}

u64 LegacyPersistentIrHash(ImpulseResponse const& ir) {
    return HashMultipleFnv1a(Array {
        ir.name,
        ir.library.file_format_specifics.tag == FileFormat::Mdata ? k_old_mirage_author : ir.library.author,
        ir.library.name});
}

u64 PersistentInstHash(Instrument const& inst) {
    return HashMultipleFnv1a(Array {inst.library.id_string, inst.id});
}

u64 PersistentIrHash(ImpulseResponse const& ir) {
    return HashMultipleFnv1a(Array {ir.library.id_string, ir.id});
}

bool FilenameIsFloeLuaFile(String filename) {
    return IsEqualToCaseInsensitiveAscii(filename, "floe.lua") ||
           EndsWithCaseInsensitiveAscii(filename, ".floe.lua"_s);
}

bool FilenameIsMdataFile(String filename) { return EndsWithCaseInsensitiveAscii(filename, ".mdata"_s); }

bool FilenameIsLibraryLicenseFile(String filename) {
    auto const stem = path::FilenameWithoutExtension(filename);
    return IsEqualToCaseInsensitiveAscii(stem, "licence") || IsEqualToCaseInsensitiveAscii(stem, "license");
}

bool IsFolderFormat(FileFormat format) {
    switch (format) {
        case FileFormat::Mdata: return false;
        case FileFormat::Lua: return true;
    }
    PanicIfReached();
}

Optional<String> LibraryFolder(Library const& lib) {
    if (!IsFolderFormat(lib.file_format_specifics.tag)) return k_nullopt;
    return path::Directory(lib.path);
}

Optional<String> ManualFilesystemPath(Library const& lib, Allocator& allocator) {
    if (!lib.manual_path) return k_nullopt;
    auto const dir = LibraryFolder(lib);
    if (!dir) return k_nullopt;
    auto result = path::Join(allocator, Array {*dir, lib.manual_path->str});
    if constexpr (IS_WINDOWS) Replace(result, '/', '\\');
    return result;
}

Optional<FileFormat> DetermineFileFormat(String path) {
    auto const filename = path::Filename(path);
    if (FilenameIsFloeLuaFile(filename)) return FileFormat::Lua;
    if (FilenameIsMdataFile(filename)) return FileFormat::Mdata;
    return k_nullopt;
}

LibraryPtrOrError Read(Reader& reader,
                       FileFormat format,
                       String filepath,
                       Arena& result_arena,
                       Arena& scatch_arena,
                       Options options) {
    switch (format) {
        case FileFormat::Mdata: return ReadMdata(reader, filepath, result_arena, scatch_arena);
        case FileFormat::Lua: return ReadLua(reader, filepath, result_arena, scatch_arena, options);
    }
    PanicIfReached();
}

static bool IsEquivalent(AudioData const& a, AudioData const& b) {
    return a.hash == b.hash && a.channels == b.channels && a.sample_rate == b.sample_rate &&
           a.num_frames == b.num_frames && a.format == b.format;
}

static bool IsEquivalent(FolderNode const* a, FolderNode const* b) {
    for (; a && b; a = a->parent, b = b->parent)
        if (a->name != b->name) return false;
    return a == b;
}

// Only what can be reached from an instrument or IR that's in use.
static bool HasEquivalentDetails(Library const& a, Library const& b) {
    if (a.id != b.id || a.name != b.name || a.author != b.author || a.path != b.path) return false;

    if (a.files_requiring_attribution.size != b.files_requiring_attribution.size) return false;
    for (auto const& [path, attribution, _] : a.files_requiring_attribution) {
        auto const other = b.files_requiring_attribution.Find(path);
        if (!other || *other != attribution) return false;
    }
    return true;
}

bool IsEquivalent(LoadedInstrument const& loaded_a, LoadedInstrument const& loaded_b) {
    if (&loaded_a == &loaded_b) return true;

    // Fields that are worked out from the regions don't need checking.
    auto const& a = loaded_a.instrument;
    auto const& b = loaded_b.instrument;
    if (a.id != b.id || a.name != b.name || a.description != b.description || a.tags != b.tags ||
        a.audio_file_path_for_waveform != b.audio_file_path_for_waveform || a.regions != b.regions ||
        a.named_key_ranges != b.named_key_ranges)
        return false;
    if (!IsEquivalent(a.folder, b.folder)) return false;
    if (!HasEquivalentDetails(a.library, b.library)) return false;

    if (loaded_a.audio_datas.size != loaded_b.audio_datas.size) return false;
    for (auto const region_index : ::Range(loaded_a.audio_datas.size))
        if (!IsEquivalent(*loaded_a.audio_datas[region_index], *loaded_b.audio_datas[region_index]))
            return false;
    return true;
}

bool IsEquivalent(LoadedIr const& loaded_a, LoadedIr const& loaded_b) {
    if (&loaded_a == &loaded_b) return true;

    auto const& a = loaded_a.ir;
    auto const& b = loaded_b.ir;
    return a.id == b.id && a.name == b.name && a.path == b.path && a.tags == b.tags &&
           a.description == b.description && a.audio_props == b.audio_props &&
           IsEquivalent(a.folder, b.folder) && HasEquivalentDetails(a.library, b.library) &&
           IsEquivalent(*loaded_a.audio_data, *loaded_b.audio_data);
}

bool LibraryDependsOnAudioFile(Library const& library, String full_audio_path, Arena& scratch_arena) {
    auto const folder = TRY_OPT_OR(LibraryFolder(library), return false);
    for (auto const [_, inst, _] : library.insts_by_id) {
        for (auto const& region : inst->regions) {
            if (!region.loop.builtin_loop_from_file) continue;
            auto const arena_pos = scratch_arena.TotalUsed();
            DEFER { scratch_arena.RewindTo(arena_pos); };
            if (path::Equal(path::Join(scratch_arena, Array {folder, region.path.str}), full_audio_path))
                return true;
        }
    }
    return false;
}

AudioData TrimmedAudioData(AudioData const& whole, Region::Trim trim) {
    ASSERT(whole.num_frames);
    auto const start_frame = Min(trim.start_frame, whole.num_frames - 1);
    auto const end_frame = Clamp(trim.end_frame.ValueOr(whole.num_frames), start_frame + 1, whole.num_frames);
    auto const bytes_per_frame = BytesPerSample(whole.format) * whole.channels;

    auto result = whole;
    result.hash = ({
        auto hash = HashInit();
        HashUpdate(hash, whole.hash);
        HashUpdate(hash, start_frame);
        HashUpdate(hash, end_frame);
        hash;
    });
    result.num_frames = end_frame - start_frame;
    result.interleaved_samples = {
        whole.interleaved_samples.data + ((usize)start_frame * bytes_per_frame),
        (usize)result.num_frames * bytes_per_frame,
    };
    return result;
}

namespace detail {

void InitialiseRootFolders(Library& lib, Allocator& arena) {
    auto root_name = Format(arena, "{} - {}", lib.name, lib.author);
    for (auto& folder : lib.root_folders) {
        folder.name = root_name;
        folder.display_name = lib.name;
    }
}

static void FinaliseFolderTree(FolderNode* root, auto const& items) {
    for (auto const [_, item, _] : items)
        if (!item->folder)
            item->folder = root;
        else {
            auto top_folder = item->folder;
            while (top_folder->parent)
                top_folder = top_folder->parent;
            ASSERT(top_folder == root);
        }

    SortFolderTree(root);
}

static void AddItemFromFolder(FolderNode const* node, auto output_items, usize& index, auto hash_table) {
    auto const start_index = index;

    for (auto const& [key, item, _] : hash_table)
        if (item->folder == node) output_items[index++] = item;

    Sort(Span {output_items}.SubSpan(start_index, index - start_index),
         [](auto const& a, auto const& b) { return a->name < b->name; });

    for (auto child = node->first_child; child; child = child->next)
        AddItemFromFolder(child, output_items, index, hash_table);
}

static auto BuildSorted(Allocator& arena, auto hash_table, FolderNode const* root_folder) {
    using ValueType = typename decltype(hash_table)::ValueType;
    auto result = arena.Alloc<ValueType>(hash_table.size);
    if (result.size) ASSERT(result.data);
    usize index = 0;

    AddItemFromFolder(root_folder, result, index, hash_table);

    ASSERT(index == hash_table.size);

    return result;
}

// A note is either a first note or a legato note with one interval, never both.
static bool LegatoTriggersCanCoincide(Region const& a, Region const& b) {
    if (a.trigger.legato_trigger == LegatoTrigger::Always) return true;
    if (b.trigger.legato_trigger == LegatoTrigger::Always) return true;
    if (a.trigger.legato_trigger != b.trigger.legato_trigger) return false;
    if (!a.trigger.legato_interval_range || !b.trigger.legato_interval_range) return true;
    return a.trigger.legato_interval_range->Overlaps(*b.trigger.legato_interval_range);
}

static bool CanTriggerTogether(Region const& a, Region const& b) {
    if (a.trigger.trigger_event != b.trigger.trigger_event) return false;
    if (!LegatoTriggersCanCoincide(a, b)) return false;
    if (!a.trigger.key_range.Overlaps(b.trigger.key_range)) return false;
    if (!a.trigger.velocity_range.Overlaps(b.trigger.velocity_range)) return false;
    if (a.trigger.round_robin_index && b.trigger.round_robin_index &&
        a.trigger.round_robin_sequencing_group == b.trigger.round_robin_sequencing_group &&
        *a.trigger.round_robin_index != *b.trigger.round_robin_index)
        return false;
    if (!a.trigger.random_range.Overlaps(b.trigger.random_range)) return false;
    return true;
}

struct CrossfadeAxisText {
    String range;
    String ranges;
    String value;
};

struct PerAxisCrossfadeRules {
    String subject;
    Span<CrossfadeAxisText const> axes;
    Optional<Range<u16>> (*range_on_axis)(Region const& region, u8 axis_index);
    bool (*can_sound_together)(Region const& a, Region const& b);
};

struct CrossfadePartner {
    Region const* region;
    Range<u16> range;
};

// Checks what per-axis crossfades rely on: whenever regions sound together, each has only one other range to
// crossfade with on an axis, and that range starts and ends on the same side of it.
static Optional<String> PerAxisCrossfadeError(Span<Region const> regions,
                                              Allocator& arena,
                                              Arena& scratch_arena,
                                              PerAxisCrossfadeRules const& rules) {
    for (auto const& region : regions) {
        for (auto const axis_index : ::Range((u8)rules.axes.size)) {
            auto const range = TRY_OPT_OR(rules.range_on_axis(region, axis_index), continue);
            auto const& text = rules.axes[axis_index];

            ArrayList<CrossfadePartner> partners {};
            for (auto const& other : regions) {
                if (&other == &region) continue;
                if (!rules.can_sound_together(region, other)) continue;
                auto const other_range = TRY_OPT_OR(rules.range_on_axis(other, axis_index), continue);
                if (other_range == range) continue;

                auto const starts_and_ends_lower =
                    other_range.start < range.start && other_range.end < range.end;
                auto const starts_and_ends_higher =
                    other_range.start > range.start && other_range.end > range.end;
                if (!starts_and_ends_lower && !starts_and_ends_higher)
                    return (String)Format(arena,
                                          "{} that overlap must either have the same {}, or one must "
                                          "start and end lower than the other.\n"
                                          "{} ({}, {}) and:\n"
                                          "{} ({}, {})",
                                          rules.subject,
                                          text.range,
                                          path::Filename(region.path.str),
                                          range.start,
                                          range.end,
                                          path::Filename(other.path.str),
                                          other_range.start,
                                          other_range.end);

                Append(partners, scratch_arena, CrossfadePartner {&other, other_range});
            }

            for (auto const partner_index : ::Range(partners.size)) {
                auto const& a = partners[partner_index];
                for (auto const& b : partners.Items().SubSpan(partner_index + 1)) {
                    if (a.range == b.range) continue;
                    if (!rules.can_sound_together(*a.region, *b.region)) continue;

                    return (String)Format(arena,
                                          "Only 2 {} can be present on a given {}.\n"
                                          "{} ({}, {}) overlaps:\n"
                                          "{} ({}, {}) and:\n"
                                          "{} ({}, {})",
                                          text.ranges,
                                          text.value,
                                          path::Filename(region.path.str),
                                          range.start,
                                          range.end,
                                          path::Filename(a.region->path.str),
                                          a.range.start,
                                          a.range.end,
                                          path::Filename(b.region->path.str),
                                          b.range.start,
                                          b.range.end);
                }
            }
        }
    }
    return k_nullopt;
}

static Optional<String>
PerAxisFeatheringError(Span<Region const> regions, Allocator& arena, Arena& scratch_arena) {
    static constexpr auto k_axes = ArrayT<CrossfadeAxisText>({
        {"velocity range"_s, "feathered velocity ranges"_s, "velocity value"_s},
        {"key range"_s, "feathered key ranges"_s, "key value"_s},
    });
    static_assert(k_axes.size == ToInt(FeatherAxis::Count));
    static_assert(ToInt(FeatherAxis::Velocity) == 0 && ToInt(FeatherAxis::Key) == 1);
    return PerAxisCrossfadeError(
        regions,
        arena,
        scratch_arena,
        {
            .subject = "Feathered regions"_s,
            .axes = k_axes,
            .range_on_axis = [](Region const& region,
                                u8 axis_index) { return FeatherRange(region, (FeatherAxis)axis_index); },
            .can_sound_together =
                [](Region const& a, Region const& b) {
                    return a.trigger.feather_group == b.trigger.feather_group && CanTriggerTogether(a, b);
                },
        });
}

static Optional<String>
PerAxisTimbreLayeringError(Span<Region const> regions, Allocator& arena, Arena& scratch_arena) {
    static constexpr auto k_axes = ArrayT<CrossfadeAxisText>({
        {"layer_range"_s, "overlapping layer_range values"_s, "position of the Timbre knob"_s},
        {"layer_range_2"_s, "overlapping layer_range_2 values"_s, "position of the Timbre 2 knob"_s},
    });
    static_assert(k_axes.size == ToInt(TimbreAxis::Count));
    static_assert(ToInt(TimbreAxis::First) == 0 && ToInt(TimbreAxis::Second) == 1);
    return PerAxisCrossfadeError(
        regions,
        arena,
        scratch_arena,
        {
            .subject = "Timbre layers"_s,
            .axes = k_axes,
            .range_on_axis = [](Region const& region, u8 axis_index) -> Optional<Range<u16>> {
                auto const range = TRY_OPT_OR(TimbreRange(region, (TimbreAxis)axis_index), return k_nullopt);
                return Range<u16> {range.start, range.end};
            },
            .can_sound_together =
                [](Region const& a, Region const& b) {
                    if (!CanTriggerTogether(a, b)) return false;
                    for (auto const axis : Array {TimbreAxis::First, TimbreAxis::Second}) {
                        auto const range_a = TRY_OPT_OR(TimbreRange(a, axis), continue);
                        auto const range_b = TRY_OPT_OR(TimbreRange(b, axis), continue);
                        if (!range_a.Overlaps(range_b)) return false;
                    }
                    return true;
                },
        });
}

// Regions that can each trigger with every other one of a set can all trigger on one note, because every
// trigger criterion is a range or an exact match.
static bool CanGrowToTooManyForOneNote(Span<Region const> candidates,
                                       BoundedArray<Region const*, k_max_num_voice_sound_sources>& set) {
    for (auto const candidate_index : ::Range(candidates.size)) {
        auto const& candidate = candidates[candidate_index];
        if (!AllOf(set, [&](Region const* r) { return CanTriggerTogether(*r, candidate); })) continue;
        if (set.size == k_max_num_voice_sound_sources) return true;
        AppendAssumeCapacity(set, &candidate);
        if (CanGrowToTooManyForOneNote(candidates.SubSpan(candidate_index + 1), set)) return true;
        Pop(set);
    }
    return false;
}

static Region const* RegionOfTooManyForOneNote(Span<Region const> regions) {
    BoundedArray<Region const*, k_max_num_voice_sound_sources> set {};
    if (!CanGrowToTooManyForOneNote(regions, set)) return nullptr;
    return set[0];
}

VoidOrError<String> PostReadBookkeeping(Library& lib, Allocator& arena, Arena& scratch_arena) {
    if (lib.insts_by_id.size)
        FinaliseFolderTree(&lib.root_folders[ToInt(ResourceType::Instrument)], lib.insts_by_id);
    if (lib.irs_by_id.size) FinaliseFolderTree(&lib.root_folders[ToInt(ResourceType::Ir)], lib.irs_by_id);

    if (!lib.id) {
        lib.id_string = IdStringFromAuthorAndNameAlloc(lib.author, lib.name, arena);
        lib.id = HashLibraryIdString(lib.id_string);
    }

    lib.author_hash = Hash(lib.author);

    lib.sorted_instruments =
        BuildSorted(arena, lib.insts_by_id, &lib.root_folders[ToInt(ResourceType::Instrument)]);
    lib.sorted_irs = BuildSorted(arena, lib.irs_by_id, &lib.root_folders[ToInt(ResourceType::Ir)]);

    for (auto [key, value, _] : lib.insts_by_id) {
        auto& inst = *value;

        for (auto& region : inst.regions) {
            if (region.slices.size && inst.regions.size > 1)
                return String(
                    Format(scratch_arena,
                           "Instrument '{}': regions with slices must be the only region on the instrument",
                           inst.name));
            if (region.slices.size) {
                if (region.loop_beats == 0)
                    return String(Format(scratch_arena,
                                         "Instrument '{}': regions with slices must specify loop_beats",
                                         inst.name));
                if (region.native_bpm <= 0)
                    return String(Format(scratch_arena,
                                         "Instrument '{}': regions with slices must specify native_bpm",
                                         inst.name));
                // Simplify by the greatest common divisor of all length_proportions so that e.g. {4, 4, 2, 6}
                // becomes {2, 2, 1, 3}. This gives more headroom against k_arp_max_steps.
                auto const gcd_of_all = ({
                    u32 g = region.slices[0].length_proportion;
                    for (auto const& slice : region.slices.SubSpan(1)) {
                        auto a = g;
                        auto b = slice.length_proportion;
                        while (b) {
                            auto const t = b;
                            b = a % b;
                            a = t;
                        }
                        g = a;
                        if (g == 1) break;
                    }
                    g;
                });
                if (gcd_of_all > 1)
                    for (auto& slice : region.slices)
                        slice.length_proportion /= gcd_of_all;

                u32 total_proportion = 0;
                for (auto const& slice : region.slices)
                    total_proportion += slice.length_proportion;
                ASSERT(total_proportion);

                if (total_proportion > k_arp_max_steps)
                    return String(Format(
                        scratch_arena,
                        "Instrument '{}': sum of slice length_proportion ({}) exceeds maximum steps ({})",
                        inst.name,
                        total_proportion,
                        k_arp_max_steps));
            }
        }

        inst.loop_overview.all_regions_require_looping = true;

        for (auto const i : ::Range(ToInt(LoopMode::Count)))
            inst.loop_overview.all_loops_convertible_to_mode[i] = true;

        Array<usize, ToInt(LoopMode::Count)> num_loops_per_mode {};
        Array<usize, ToInt(LoopMode::Count)> num_loops_per_mode_with_locked_points {};

        bool all_regions_never_loop = true;

        HashTable<String, u8> feather_groups {};
        HashTable<String, u8> choke_groups {};

        for (auto& region : inst.regions) {
            if (auto const name = region.trigger.choke_group_name) {
                inst.uses_choke_groups = true;
                // 0 is for the regions that don't name one.
                auto const e =
                    choke_groups.FindOrInsertGrowIfNeeded(scratch_arena, *name, (u8)(choke_groups.size + 1));
                if (choke_groups.size > LargestRepresentableValue<u8>())
                    return String(Format(scratch_arena,
                                         "Instrument '{}': more than {} choke groups",
                                         inst.name,
                                         LargestRepresentableValue<u8>()));
                region.trigger.choke_group = e.element.data;
            }
        }

        for (auto& region : inst.regions) {
            if (auto const name = region.trigger.choked_by_name) {
                auto const group = choke_groups.Find(*name);
                if (!group)
                    return String(Format(
                        scratch_arena,
                        "Instrument '{}': {} has choked_by \"{}\" but no region has that as its choke_group",
                        inst.name,
                        path::Filename(region.path.str),
                        *name));
                region.trigger.choked_by_group = *group;
            }

            switch (region.trigger.legato_trigger) {
                case LegatoTrigger::Always: break;
                case LegatoTrigger::FirstNote:
                case LegatoTrigger::LegatoNote:
                    inst.uses_legato_triggers = true;
                    if (region.trigger.trigger_event != TriggerEvent::NoteOn)
                        return String(
                            Format(scratch_arena,
                                   "Instrument '{}': {} has a legato_trigger but only note-on regions can",
                                   inst.name,
                                   path::Filename(region.path.str)));
                    break;
                case LegatoTrigger::Count: PanicIfReached();
            }
            if (region.trigger.legato_interval_range &&
                region.trigger.legato_trigger != LegatoTrigger::LegatoNote)
                return String(Format(scratch_arena,
                                     "Instrument '{}': {} has a legato_interval_range but its legato_trigger "
                                     "isn't legato-note",
                                     inst.name,
                                     path::Filename(region.path.str)));
            if (region.trigger.legato_crossfade_ms &&
                region.trigger.legato_trigger != LegatoTrigger::LegatoNote)
                return String(Format(scratch_arena,
                                     "Instrument '{}': {} has a legato_crossfade_ms but its legato_trigger "
                                     "isn't legato-note",
                                     inst.name,
                                     path::Filename(region.path.str)));

            if (auto const& l = region.loop.builtin_loop) {
                ++num_loops_per_mode[ToInt(l->mode)];

                if (l->lock_mode) {
                    // This loop mode is locked, therefore all other modes in the
                    // all_loops_convertible_to_mode array should be false.
                    for (auto const i : ::Range(ToInt(LoopMode::Count)))
                        if (i != ToInt(l->mode)) inst.loop_overview.all_loops_convertible_to_mode[i] = false;
                }

                if (l->lock_loop_points) ++num_loops_per_mode_with_locked_points[ToInt(l->mode)];
            }

            if (region.loop.loop_requirement != LoopRequirement::AlwaysLoop)
                inst.loop_overview.all_regions_require_looping = false;
            if (region.loop.loop_requirement != LoopRequirement::NeverLoop) all_regions_never_loop = false;

            if (region.timbre_layering.layer_range) inst.uses_timbre_layering = true;
            if (region.timbre_layering.layer_range_2) inst.uses_timbre_layering_2 = true;
            if (region.trigger.feather_overlapping_key_ranges)
                inst.feather_algorithm = FeatherAlgorithm::PerAxis;
            if (auto const name = region.trigger.feather_group_name) {
                inst.feather_algorithm = FeatherAlgorithm::PerAxis;
                // 0 is the group of the regions that don't name one.
                auto const e = feather_groups.FindOrInsertGrowIfNeeded(scratch_arena,
                                                                       *name,
                                                                       (u8)(feather_groups.size + 1));
                if (feather_groups.size > LargestRepresentableValue<u8>())
                    return String(Format(scratch_arena,
                                         "Instrument '{}': more than {} feather groups",
                                         inst.name,
                                         LargestRepresentableValue<u8>()));
                region.trigger.feather_group = e.element.data;
            }
        }

        auto const num_loops = Sum(num_loops_per_mode);

        if (num_loops) inst.loop_overview.has_loops = true;
        if (num_loops != inst.regions.size) inst.loop_overview.has_non_loops = true;

        inst.loop_overview.all_loops_mode = k_nullopt;
        for (auto const i : ::Range(ToInt(LoopMode::Count))) {
            if (num_loops_per_mode[i] == num_loops) {
                inst.loop_overview.all_loops_mode = LoopMode(i);
                break;
            }
        }

        {
            inst.loop_overview.user_defined_loops_allowed = true;

            // If all regions have loops, and they all have locked loop points, then user-defined loops are
            // not allowed.
            if (num_loops && Sum(num_loops_per_mode_with_locked_points) == num_loops)
                inst.loop_overview.user_defined_loops_allowed = false;

            // If all regions never loop, then user-defined loops are not allowed.
            if (all_regions_never_loop) inst.loop_overview.user_defined_loops_allowed = false;
        }

        if (inst.regions.size == 0)
            inst.category = SamplerCategory::Empty;
        else if (inst.regions.size == 1 && inst.regions[0].slices.size) {
            inst.category = SamplerCategory::Sliced;
            ASSERT(inst.regions[0].native_bpm > 0);
            ASSERT(inst.regions[0].loop_beats);
        } else if (inst.regions.size == 1)
            inst.category = SamplerCategory::SingleSample;
        else
            inst.category = SamplerCategory::Multisample;
    }

    for (auto [key, inst_ptr, _] : lib.insts_by_id) {
        auto& inst = *inst_ptr;
        struct RoundRobinGroupInfo {
            u8 max_rr_pos;
            u8 sequencing_group;
        };
        Array<HashTable<String, RoundRobinGroupInfo>, ToInt(TriggerEvent::Count)> round_robin_group_infos {};

        Array<u8, ToInt(TriggerEvent::Count)> sequencing_group_counters {};

        for (auto& region : inst.regions) {
            if (!region.trigger.round_robin_index) continue;

            if (auto const e =
                    round_robin_group_infos[ToInt(region.trigger.trigger_event)].FindOrInsertGrowIfNeeded(
                        scratch_arena,
                        region.trigger.round_robin_sequencing_group_name,
                        {});
                !e.inserted) {
                // This group already exists, so we need to update the max_rr_pos.

                auto& existing = e.element.data;
                existing.max_rr_pos = Max(existing.max_rr_pos, *region.trigger.round_robin_index);

                region.trigger.round_robin_sequencing_group = existing.sequencing_group;
            } else {
                // We've inserted it, so we need to set the actual values.

                auto& counter = sequencing_group_counters[ToInt(region.trigger.trigger_event)];
                if (counter == k_max_round_robin_sequence_groups) {
                    return (String)Format(arena,
                                          "More than {} round robin groups in instrument {}",
                                          k_max_round_robin_sequence_groups,
                                          inst.id);
                }

                auto& new_group = e.element.data;
                new_group = {
                    .max_rr_pos = *region.trigger.round_robin_index,
                    .sequencing_group = counter++,
                };

                region.trigger.round_robin_sequencing_group = new_group.sequencing_group;
            }
        }

        for (auto const i : ::Range(ToInt(TriggerEvent::Count))) {
            inst.round_robin_sequence_groups[i] =
                arena.NewMultiple<RoundRobinGroup>(sequencing_group_counters[i]);
            for (auto const& [group_key, group_info, _] : round_robin_group_infos[i]) {
                auto& group = inst.round_robin_sequence_groups[i][group_info.sequencing_group];
                group = {
                    .max_rr_pos = group_info.max_rr_pos,
                };
            }
        }
    }

    for (auto [key, inst_ptr, _] : lib.insts_by_id) {
        auto const& inst = *inst_ptr;
        switch (inst.feather_algorithm) {
            case FeatherAlgorithm::VelocityPair: break;
            case FeatherAlgorithm::PerAxis: {
                if (auto const error = PerAxisFeatheringError(inst.regions, arena, scratch_arena))
                    return *error;
                continue;
            }
            case FeatherAlgorithm::Count: PanicIfReached();
        }
        for (auto const& region : inst.regions) {
            if (!region.trigger.feather_overlapping_velocity_layers) continue;
            usize num_overlaps = 0;
            Region const* first_overlap {};
            Region const* second_overlap {};
            for (auto const& other_region : inst.regions) {
                if (&region == &other_region) continue;
                if (!other_region.trigger.feather_overlapping_velocity_layers) continue;
                if (region.trigger.trigger_event == other_region.trigger.trigger_event &&
                    region.trigger.round_robin_index == other_region.trigger.round_robin_index &&
                    region.trigger.round_robin_sequencing_group ==
                        other_region.trigger.round_robin_sequencing_group &&
                    region.trigger.key_range.Overlaps(other_region.trigger.key_range) &&
                    region.trigger.velocity_range.Overlaps(other_region.trigger.velocity_range) &&
                    region.trigger.random_range.Overlaps(other_region.trigger.random_range) &&
                    LegatoTriggersCanCoincide(region, other_region)) {
                    if (num_overlaps == 0)
                        first_overlap = &other_region;
                    else if (num_overlaps == 1)
                        second_overlap = &other_region;
                    num_overlaps++;

                    // IMPROVE: we could possibly support more than 1 but we'd need to implement a
                    // different kind of feathering algorithm.
                    if (num_overlaps > 2) {
                        return (String)Format(
                            arena,
                            "Only 2 feathered velocity regions can be present on a given velocity value.\n"
                            "{} ({}, {}) overlaps:\n"
                            "{} ({}, {}) and:\n"
                            "{} ({}, {}) and:\n"
                            "{} ({}, {})",
                            path::Filename(region.path.str),
                            region.trigger.velocity_range.start,
                            region.trigger.velocity_range.end,
                            path::Filename(first_overlap->path.str),
                            first_overlap->trigger.velocity_range.start,
                            first_overlap->trigger.velocity_range.end,
                            path::Filename(second_overlap->path.str),
                            second_overlap->trigger.velocity_range.start,
                            second_overlap->trigger.velocity_range.end,
                            path::Filename(other_region.path.str),
                            other_region.trigger.velocity_range.start,
                            other_region.trigger.velocity_range.end);
                    }
                }
            }
        }
    }
    for (auto [key, inst_ptr, _] : lib.insts_by_id) {
        auto const& inst = *inst_ptr;
        if (inst.uses_timbre_layering_2) {
            if (auto const error = PerAxisTimbreLayeringError(inst.regions, arena, scratch_arena))
                return *error;
            if (auto const region = RegionOfTooManyForOneNote(inst.regions))
                return (String)Format(
                    arena,
                    "Instrument {}: more than {} regions can be triggered by one note, including {}. "
                    "Floe plays at most {} samples per note, and every timbre layer of a note counts "
                    "towards that",
                    inst.name,
                    k_max_num_voice_sound_sources,
                    path::Filename(region->path.str),
                    k_max_num_voice_sound_sources);
            continue;
        }
        for (auto const& region : inst.regions) {
            if (!region.timbre_layering.layer_range) continue;
            usize num_overlaps = 0;
            Region const* first_overlap {};
            Region const* second_overlap {};
            for (auto const& other_region : inst.regions) {
                if (&region == &other_region) continue;
                if (!other_region.timbre_layering.layer_range) continue;
                if (region.trigger.trigger_event == other_region.trigger.trigger_event &&
                    region.trigger.round_robin_index == other_region.trigger.round_robin_index &&
                    region.trigger.round_robin_sequencing_group ==
                        other_region.trigger.round_robin_sequencing_group &&
                    region.trigger.key_range.Overlaps(other_region.trigger.key_range) &&
                    region.trigger.velocity_range.Overlaps(other_region.trigger.velocity_range) &&
                    region.trigger.random_range.Overlaps(other_region.trigger.random_range) &&
                    region.timbre_layering.layer_range->Overlaps(*other_region.timbre_layering.layer_range)) {
                    if (num_overlaps == 0)
                        first_overlap = &other_region;
                    else if (num_overlaps == 1)
                        second_overlap = &other_region;
                    num_overlaps++;

                    // IMPROVE: we could possibly support more than 1 but we'd need to implement a
                    // different kind of algorithm.
                    if (num_overlaps > 2) {
                        return (String)Format(arena,
                                              "Only 2 timbre layers can be present on a given timbre value.\n"
                                              "{} ({}, {}) overlaps:\n"
                                              "{} ({}, {}) and:\n"
                                              "{} ({}, {}) and:\n"
                                              "{} ({}, {})",
                                              path::Filename(region.path.str),
                                              region.timbre_layering.layer_range->start,
                                              region.timbre_layering.layer_range->end,
                                              path::Filename(first_overlap->path.str),
                                              first_overlap->timbre_layering.layer_range->start,
                                              first_overlap->timbre_layering.layer_range->end,
                                              path::Filename(second_overlap->path.str),
                                              second_overlap->timbre_layering.layer_range->start,
                                              second_overlap->timbre_layering.layer_range->end,
                                              path::Filename(other_region.path.str),
                                              other_region.timbre_layering.layer_range->start,
                                              other_region.timbre_layering.layer_range->end);
                    }
                }
            }
        }
    }

    return k_success;
}

TEST_CASE(TestTrimmedAudioData) {
    Array<f32, 20> samples {};
    AudioData const whole {
        .hash = 1234,
        .channels = 2,
        .sample_rate = 44100,
        .num_frames = 10,
        .format = AudioSampleFormat::Float32,
        .interleaved_samples = {(u8 const*)samples.data, sizeof(samples)},
    };

    SUBCASE("start and end") {
        auto const trimmed = TrimmedAudioData(whole, {.start_frame = 2, .end_frame = 6u});
        CHECK_EQ(trimmed.num_frames, 4u);
        CHECK(trimmed.interleaved_samples.data == (u8 const*)&samples[4]);
        CHECK_EQ(trimmed.interleaved_samples.size, 4 * 2 * sizeof(f32));
        CHECK_EQ(trimmed.channels, whole.channels);
        CHECK_EQ(trimmed.sample_rate, whole.sample_rate);
        CHECK_NEQ(trimmed.hash, whole.hash);
        CHECK_NEQ(trimmed.hash, TrimmedAudioData(whole, {.start_frame = 2, .end_frame = 7u}).hash);
    }

    SUBCASE("no end means the end of the file") {
        auto const trimmed = TrimmedAudioData(whole, {.start_frame = 7});
        CHECK_EQ(trimmed.num_frames, 3u);
        CHECK(trimmed.interleaved_samples.data == (u8 const*)&samples[14]);
    }

    SUBCASE("out of range values are clamped leaving at least one frame") {
        CHECK_EQ(TrimmedAudioData(whole, {.start_frame = 4, .end_frame = 500u}).num_frames, 6u);

        auto const past_end = TrimmedAudioData(whole, {.start_frame = 500, .end_frame = 600u});
        CHECK_EQ(past_end.num_frames, 1u);
        CHECK(past_end.interleaved_samples.data == (u8 const*)&samples[18]);
    }

    return k_success;
}

TEST_CASE(TestPerAxisFeatheringError) {
    auto& arena = tester.scratch_arena;

    struct Feather {
        bool velocity;
        bool key;
    };
    auto const region =
        [](Range<u8> key_range, Range<u16> velocity_range, Feather feather, Optional<u8> round_robin_index) {
            return Region {
                .trigger =
                    {
                        .key_range = key_range,
                        .velocity_range = velocity_range,
                        .round_robin_index = round_robin_index,
                        .feather_overlapping_velocity_layers = feather.velocity,
                        .feather_overlapping_key_ranges = feather.key,
                    },
            };
        };
    auto const has_error = [&](Span<Region const> regions) {
        auto const error = PerAxisFeatheringError(regions, arena, arena);
        if (error) tester.log.Debug("{}", *error);
        return error.HasValue();
    };

    constexpr Feather k_velocity {.velocity = true};
    constexpr Feather k_both {.velocity = true, .key = true};

    SUBCASE("a chain of velocity layers is valid") {
        CHECK(!has_error(Array {
            region({0, 128}, {0, 400}, k_velocity, k_nullopt),
            region({0, 128}, {300, 700}, k_velocity, k_nullopt),
            region({0, 128}, {600, 1000}, k_velocity, k_nullopt),
        }));
    }

    SUBCASE("a grid of key ranges and velocity layers is valid") {
        CHECK(!has_error(Array {
            region({0, 60}, {0, 600}, k_both, k_nullopt),
            region({0, 60}, {400, 1000}, k_both, k_nullopt),
            region({50, 128}, {0, 600}, k_both, k_nullopt),
            region({50, 128}, {400, 1000}, k_both, k_nullopt),
        }));
    }

    SUBCASE("3 layers on one velocity is an error") {
        CHECK(has_error(Array {
            region({0, 128}, {0, 500}, k_velocity, k_nullopt),
            region({0, 128}, {300, 700}, k_velocity, k_nullopt),
            region({0, 128}, {400, 1000}, k_velocity, k_nullopt),
        }));
    }

    SUBCASE("3 ranges on one key is an error") {
        CHECK(has_error(Array {
            region({0, 50}, {0, 1000}, k_both, k_nullopt),
            region({30, 70}, {0, 1000}, k_both, k_nullopt),
            region({40, 128}, {0, 1000}, k_both, k_nullopt),
        }));
    }

    SUBCASE("a range inside another is an error") {
        CHECK(has_error(Array {
            region({0, 128}, {0, 1000}, k_velocity, k_nullopt),
            region({0, 128}, {200, 500}, k_velocity, k_nullopt),
        }));
    }

    SUBCASE("key ranges that crossfade need matching velocity layers") {
        CHECK(has_error(Array {
            region({0, 60}, {0, 500}, k_both, k_nullopt),
            region({0, 60}, {400, 1000}, k_both, k_nullopt),
            region({50, 128}, {0, 700}, k_both, k_nullopt),
            region({50, 128}, {600, 1000}, k_both, k_nullopt),
        }));
    }

    SUBCASE("a layer can overlap differently with regions that never play together") {
        CHECK(!has_error(Array {
            region({0, 128}, {400, 1000}, k_velocity, k_nullopt),
            region({0, 60}, {0, 500}, k_velocity, k_nullopt),
            region({60, 128}, {0, 600}, k_velocity, k_nullopt),
        }));
    }

    SUBCASE("round robin alternatives never play together") {
        CHECK(!has_error(Array {
            region({0, 128}, {0, 500}, k_velocity, (u8)0),
            region({0, 128}, {300, 1000}, k_velocity, (u8)0),
            region({0, 128}, {0, 600}, k_velocity, (u8)1),
            region({0, 128}, {400, 1000}, k_velocity, (u8)1),
        }));
    }

    SUBCASE("feather groups") {
        auto const in_group = [](Region region, u8 feather_group) {
            region.trigger.feather_group = feather_group;
            return region;
        };

        SUBCASE("sets of layers that overlap at different velocities need their own groups") {
            CHECK(has_error(Array {
                region({0, 128}, {0, 600}, k_velocity, k_nullopt),
                region({0, 128}, {400, 1000}, k_velocity, k_nullopt),
                region({0, 128}, {0, 500}, k_velocity, k_nullopt),
                region({0, 128}, {300, 1000}, k_velocity, k_nullopt),
            }));
            CHECK(!has_error(Array {
                in_group(region({0, 128}, {0, 600}, k_velocity, k_nullopt), 1),
                in_group(region({0, 128}, {400, 1000}, k_velocity, k_nullopt), 1),
                in_group(region({0, 128}, {0, 500}, k_velocity, k_nullopt), 2),
                in_group(region({0, 128}, {300, 1000}, k_velocity, k_nullopt), 2),
            }));
        }

        SUBCASE("only 2 layers can share a velocity within a group") {
            CHECK(has_error(Array {
                in_group(region({0, 128}, {0, 500}, k_velocity, k_nullopt), 1),
                in_group(region({0, 128}, {300, 700}, k_velocity, k_nullopt), 1),
                in_group(region({0, 128}, {400, 1000}, k_velocity, k_nullopt), 1),
                in_group(region({0, 128}, {0, 1000}, k_velocity, k_nullopt), 2),
            }));
        }
    }

    SUBCASE("regions that don't feather can overlap freely") {
        CHECK(!has_error(Array {
            region({0, 128}, {0, 500}, {}, k_nullopt),
            region({0, 128}, {300, 700}, {}, k_nullopt),
            region({0, 128}, {400, 1000}, {}, k_nullopt),
            region({0, 128}, {0, 1000}, k_velocity, k_nullopt),
        }));
    }

    return k_success;
}

TEST_CASE(TestConvertVelocityRange) {
    auto check = [&](s8 low_velo, s8 high_velo, Range<u16> expected_out) {
        auto const out = MapMidiVelocityRangeToNewRange<u16>(low_velo, high_velo);
        CHECK_EQ(out.start, expected_out.start);
        CHECK_EQ(out.end, expected_out.end);
    };

    check(1, 127, {0, 1000});
    check(64, 127, {500, 1000});
    check(1, 10, {0, 79});
    check(11, 20, {79, 159});
    check(21, 30, {159, 238});
    check(31, 40, {238, 317});
    check(41, 50, {317, 396});
    check(51, 60, {396, 476});
    check(61, 70, {476, 555});
    check(71, 80, {555, 634});
    check(81, 90, {634, 714});
    check(91, 100, {714, 793});
    check(101, 110, {793, 872});
    check(111, 120, {872, 951});
    check(121, 127, {951, 1000});

    return k_success;
}

TEST_CASE(TestLibraryFolder) {
    auto const root = IS_WINDOWS ? "C:\\Libraries"_s : "/Libraries"_s;
    auto& arena = tester.scratch_arena;

    Library const folder_library {
        .manual_path = LibraryPath {"Docs/manual.pdf"_s},
        .path = path::Join(arena, Array {root, "Piano"_s, "floe.lua"_s}),
        .file_format_specifics = LuaSpecifics {},
    };
    REQUIRE(LibraryFolder(folder_library));
    CHECK_EQ(*LibraryFolder(folder_library), (String)path::Join(arena, Array {root, "Piano"_s}));
    CHECK(ManualFilesystemPath(folder_library, arena));

    Library const single_file_library {
        .manual_path = LibraryPath {"Docs/manual.pdf"_s},
        .path = path::Join(arena, Array {root, "piano.mdata"_s}),
        .file_format_specifics = MdataSpecifics {},
    };
    CHECK(!LibraryFolder(single_file_library));
    CHECK(!ManualFilesystemPath(single_file_library, arena));

    return k_success;
}

TEST_CASE(TestLibraryLicenseFilename) {
    CHECK(FilenameIsLibraryLicenseFile("licence"));
    CHECK(FilenameIsLibraryLicenseFile("License.txt"));
    CHECK(FilenameIsLibraryLicenseFile("LICENCE.pdf"));
    CHECK(FilenameIsLibraryLicenseFile("license.md"));
    CHECK(!FilenameIsLibraryLicenseFile("licenses.txt"));
    CHECK(!FilenameIsLibraryLicenseFile("my-license.txt"));
    CHECK(!FilenameIsLibraryLicenseFile("floe.lua"));
    return k_success;
}

} // namespace detail

} // namespace sample_lib

TEST_REGISTRATION(RegisterLibraryTests) {
    REGISTER_TEST(sample_lib::detail::TestTrimmedAudioData);
    REGISTER_TEST(sample_lib::detail::TestPerAxisFeatheringError);
    REGISTER_TEST(sample_lib::detail::TestConvertVelocityRange);
    REGISTER_TEST(sample_lib::detail::TestLibraryLicenseFilename);
    REGISTER_TEST(sample_lib::detail::TestLibraryFolder);
}
