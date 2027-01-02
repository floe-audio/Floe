// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/reader.hpp"

#include "shared/audio/audio_data.hpp"
#include "shared/sample_library/folder_node.hpp"
#include "shared/sample_library/tags.hpp"

#include "mdata.hpp"

constexpr usize k_max_library_author_size = 64;
constexpr usize k_max_library_name_size = 64;
constexpr usize k_max_instrument_name_size = 64;
constexpr usize k_max_ir_name_size = 64;

constexpr String k_default_library_id_separator = " - "_s;
constexpr usize k_max_library_id_size =
    k_max_library_author_size + k_max_library_name_size + k_default_library_id_separator.size;
constexpr usize k_max_instrument_id_size = k_max_instrument_name_size;
constexpr usize k_max_ir_id_size = k_max_ir_name_size;

namespace sample_lib {

constexpr usize k_max_folders = 4;
constexpr usize k_max_folder_string_length = 200;

// A type-safe wrapper to hold a relative path inside a library. This is used to refer to audio files, images,
// etc. It might not represent an actual file on disk. Give these to the library to get Reader.
struct LibraryPath {
    String str;
    constexpr bool operator==(LibraryPath const& other) const { return str == other.str; }
    constexpr bool operator==(String const& other) const { return str == other; }
    explicit operator String() const { return str; }
};

u64 Hash(LibraryPath const& path);

template <Arithmetic T>
struct Range {
    constexpr bool operator==(Range const& other) const = default;
    constexpr T Size() const {
        ASSERT(end >= start);
        return end - start;
    }
    constexpr bool Contains(T v) const { return v >= start && v < end; }
    constexpr bool Overlaps(Range const& other) const { return start < other.end && other.start < end; }
    T start;
    T end; // non-inclusive, A.K.A. one-past the last
};

enum class TriggerEvent : u8 { NoteOn, NoteOff, NoteEnd, Count };

// One-shot regions have no volume envelope, never loop, and play out entirely.
constexpr bool IsOneShotTriggerEvent(TriggerEvent e) {
    switch (e) {
        case TriggerEvent::NoteOn: return false;
        case TriggerEvent::NoteOff:
        case TriggerEvent::NoteEnd: return true;
        case TriggerEvent::Count: break;
    }
    return false;
}

// Which note-ons play a region, relative to the notes already held. The layer only tells first notes and
// legato notes apart when its monophonic mode is legato; otherwise every note is a first note.
enum class LegatoTrigger : u8 { Always, FirstNote, LegatoNote, Count };

enum class LoopMode : u8 { Standard, PingPong, Count };

enum class LoopRequirement : u8 { Default, AlwaysLoop, NeverLoop, Count };
enum class KeytrackRequirement : u8 { Default, Always, Never, Count };

// start and end can be negative meaning they're indexed from the end of the sample.
struct BuiltinLoop {
    bool operator==(BuiltinLoop const&) const = default;

    s64 start_frame {};
    s64 end_frame {};
    u32 crossfade_frames {};
    LoopMode mode {};

    bool8 lock_loop_points : 1 {}; // Don't allow start, end or crossfade to be overridden.
    bool8 lock_mode : 1 {}; // Don't allow mode to be changed.
};

struct Region {
    bool operator==(Region const&) const = default;

    LibraryPath path {};
    u8 root_key {};

    struct Loop {
        bool operator==(Loop const&) const = default;

        Optional<BuiltinLoop> builtin_loop {};
        bool builtin_loop_from_file {}; // builtin_loop was filled in from the audio file, if it had a loop.
        LoopRequirement loop_requirement {LoopRequirement::Default};
    } loop;

    struct TriggerCriteria {
        bool operator==(TriggerCriteria const&) const = default;

        TriggerEvent trigger_event {TriggerEvent::NoteOn};
        Range<u8> key_range {0, 128};
        Range<u16> velocity_range {0, 1000};

        Optional<u8> round_robin_index {};
        u8 round_robin_sequencing_group {}; // Index into Instrument::round_robin_sequence_groups.

        // Every note picks one number in [0, 1) for the whole instrument. The region only plays if its range
        // contains it.
        Range<f32> random_range {0, 1};

        bool feather_overlapping_velocity_layers {};
        // IMPROVE: add feather_overlapping_velocity_layers_curve: enum: equal-power, quarter-sine, linear

        bool feather_overlapping_key_ranges {};
        // IMPROVE: add feather_overlapping_key_ranges_curve: enum: equal-power, quarter-sine, linear

        u8 feather_group {}; // Regions only feather with regions that have the same value.

        // 0 means none. Starting a region in a choke group ends the voices of the regions choked by it.
        u8 choke_group {};
        u8 choked_by_group {};

        LegatoTrigger legato_trigger {LegatoTrigger::Always};
        // Semitones from the previous note to the new one. Only for LegatoNote regions; nullopt is any.
        Optional<Range<s16>> legato_interval_range {};
        // How long the previous note takes to crossfade into this one. Only for LegatoNote regions; nullopt
        // leaves it to the layer.
        Optional<u16> legato_crossfade_ms {};

        // private
        String round_robin_sequencing_group_name {"default-rr-group"};
        Optional<String> auto_map_key_range_group {};
        Optional<String> feather_group_name {};
        Optional<String> choke_group_name {};
        Optional<String> choked_by_name {};
    } trigger;

    struct AudioProperties {
        bool operator==(AudioProperties const&) const = default;

        f32 gain_db {0};
        f32 pan {0}; // -1 is hard left, 1 is hard right
        f32 tune_cents {0};
        u32 start_offset_frames {};
        u32 fade_in_frames {};
        u32 fade_out_frames {};
        Optional<u32> end_frame {}; // Exclusive. Where non-looping playback stops.

        // IMPROVE: add tune
        // struct Fade {
        //    Duration duration {}; // either samples, ms or %
        //    Curve curve {}; // enum: linear, exponential, quarter-sine, etc.
        // };
    } audio_props;

    struct Playback {
        bool operator==(Playback const&) const = default;

        KeytrackRequirement keytrack_requirement {KeytrackRequirement::Default};
        // IMPROVE: add monophonic_requirement: enum: default, always, never
        // IMPROVE: add volume_envelope_requirement?
    } playback;

    struct TimbreLayering {
        bool operator==(TimbreLayering const&) const = default;

        Optional<Range<u8>> layer_range {};
        Optional<Range<u8>> layer_range_2 {};
        // IMPROVE: add layer_range_curve: enum: equal-power, quarter-sine, linear
    } timbre_layering;

    struct Slice {
        bool operator==(Slice const&) const = default;

        u32 start_frame {};
        u32 length_proportion {};
    };

    Span<Slice> slices {};
    u8 loop_beats {};
    f32 native_bpm {};

    // The region only uses this part of the audio file. Every other frame value in the region is relative
    // to the trimmed audio.
    struct Trim {
        bool operator==(Trim const&) const = default;

        u32 start_frame {};
        Optional<u32> end_frame {}; // Exclusive. nullopt = end of the file.
    };
    Optional<Trim> trim {};
};

// A view into the given audio; no samples are copied.
AudioData TrimmedAudioData(AudioData const& whole, Region::Trim trim);

enum class TimbreAxis : u8 { First, Second, Count };

inline Optional<Range<u8>> TimbreRange(Region const& region, TimbreAxis axis) {
    switch (axis) {
        case TimbreAxis::First: return region.timbre_layering.layer_range;
        case TimbreAxis::Second: return region.timbre_layering.layer_range_2;
        case TimbreAxis::Count: break;
    }
    PanicIfReached();
}

inline bool HasTimbreRange(Region const& region) {
    return region.timbre_layering.layer_range || region.timbre_layering.layer_range_2;
}

enum class FeatherAxis : u8 { Velocity, Key, Count };

// The region's range on the axis, if it feathers on that axis.
inline Optional<Range<u16>> FeatherRange(Region const& region, FeatherAxis axis) {
    switch (axis) {
        case FeatherAxis::Velocity:
            if (!region.trigger.feather_overlapping_velocity_layers) return k_nullopt;
            return region.trigger.velocity_range;
        case FeatherAxis::Key:
            if (!region.trigger.feather_overlapping_key_ranges) return k_nullopt;
            return Range<u16> {region.trigger.key_range.start, region.trigger.key_range.end};
        case FeatherAxis::Count: break;
    }
    PanicIfReached();
}

// VelocityPair is how instruments feather when no region feathers its key range or names a feather group. It
// crossfades one pair of regions by velocity, and its results are fixed for backwards compatibility. PerAxis
// gives every region its own fade on each axis that it feathers.
enum class FeatherAlgorithm : u8 { VelocityPair, PerAxis, Count };

struct Library;

struct LoopOverview {
    Array<bool, ToInt(LoopMode::Count)> all_loops_convertible_to_mode {}; // Convertible or already in mode.
    Optional<LoopMode> all_loops_mode {}; // If all loop modes are the same mode, this will be set.
    bool8 has_loops : 1 {};
    bool8 has_non_loops : 1 {};
    bool8 user_defined_loops_allowed : 1 {};
    bool8 all_regions_require_looping : 1 {}; // Legacy option. If true, looping shouldn't be turned off.
};

struct RoundRobinGroup {
    u8 max_rr_pos {};
};

constexpr auto k_max_round_robin_sequence_groups = 64;

struct NamedKeyRange {
    bool operator==(NamedKeyRange const&) const = default;

    String name {};
    Range<u8> key_range {};
};

enum class SamplerCategory : u8 { Empty, Sliced, SingleSample, Multisample };

struct Instrument {
    Library const& library;

    String name {};
    String id {};
    FolderNode* folder {};
    Optional<String> description {};
    TagsBitset tags {};
    LibraryPath audio_file_path_for_waveform {};
    Span<Region> regions {};
    Span<NamedKeyRange> named_key_ranges {};

    // IMPROVE: add options to always or never use Floe's volume envelope

    SamplerCategory category {};
    LoopOverview loop_overview {}; // Cached info about the loops in the regions.
    bool uses_timbre_layering {};
    bool uses_timbre_layering_2 {};
    FeatherAlgorithm feather_algorithm {};
    bool uses_choke_groups {};
    bool uses_legato_triggers {};
    Array<Span<RoundRobinGroup>, ToInt(TriggerEvent::Count)> round_robin_sequence_groups {};
};

// An instrument that has all its audio data loaded into memory.
struct LoadedInstrument {
    Instrument const& instrument;
    Span<AudioData const*> audio_datas {}; // parallel to instrument.regions
    AudioData const* file_for_gui_waveform {};
};

struct ImpulseResponse {
    Library const& library;

    String name {};
    String id {};
    LibraryPath path {};
    FolderNode* folder {};
    TagsBitset tags {};
    Optional<String> description {};

    struct AudioProperties {
        bool operator==(AudioProperties const&) const = default;

        f32 gain_db {0};
    } audio_props;
};

// An impulse response that has its audio data loaded into memory.
struct LoadedIr {
    ImpulseResponse const& ir;
    AudioData const* audio_data;
};

enum class FileFormat : u8 { Mdata, Lua };

struct MdataSpecifics {
    HashTable<String, mdata::FileInfo const*> files_by_path;
    Span<mdata::FileInfo> file_infos {};
    String string_pool {};
    u64 file_data_pool_offset {}; // byte offset within the whole file
    Span<u8 const> file_data {}; // if the file from in-memory
};

struct LuaSpecifics {};

using FileFormatSpecifics = TaggedUnion<FileFormat,
                                        TypeAndTag<MdataSpecifics, FileFormat::Mdata>,
                                        TypeAndTag<LuaSpecifics, FileFormat::Lua>>;

struct FileAttribution {
    bool operator==(FileAttribution const&) const = default;

    String title {}; // title of the work
    String license_name {};
    String license_url {};
    String attributed_to {};
    Optional<String> attribution_url {};
};

enum class ResourceType : u8 { Instrument, Ir, Count };

// Library IDs are typically a hash of an ID string.
using LibraryId = u64;

constexpr LibraryId HashLibraryIdStringWithoutRegistration(String s) { return HashFnv1a(s); }

// Hashes the string and also registers the String in the registry so it can be later accessed via
// LookupLibraryIdString.
LibraryId HashLibraryIdString(String id_string);

// Threadsafe. Get the string ID associated with the hash, if previous registered.
Optional<String> LookupLibraryIdString(LibraryId id);

// Compares by looking up their string IDs alphabetically, not hashes.
bool LibraryIdLessThan(LibraryId a, LibraryId b);
bool LibraryIdLessThanSet(LibraryId const& a,
                          DummyValueType const&,
                          LibraryId const& b,
                          DummyValueType const&);

struct Library {
    String name {};
    LibraryId id {};
    String id_string {}; // the original string form of the ID, for display
    String tagline {};
    Optional<String> library_url {};
    Optional<String> description {};
    String author {};
    u64 author_hash {}; // cached Hash(author)
    Optional<String> author_url {};
    u32 revision {1};
    Optional<LibraryPath> background_image_path {};
    Optional<LibraryPath> icon_image_path {};
    Optional<LibraryPath> manual_path {};
    struct BackgroundOverlay {
        struct Vignette {
            u32 colour {}; // ABGR, alpha encodes strength; 0 disables
            f32 inner_radius {0.20f};
        } vignette;
        struct PanelTint {
            u32 colour {}; // ABGR, applied flat over the blurred mid-panel surface
        } panel_tint;
    } background_overlay;
    HashTable<String, Instrument*> insts_by_id {};
    Span<Instrument*> sorted_instruments {};
    Array<FolderNode, ToInt(ResourceType::Count)> root_folders {};
    HashTable<String, ImpulseResponse*> irs_by_id {};
    Span<ImpulseResponse*> sorted_irs {};
    HashTable<LibraryPath, FileAttribution, sample_lib::Hash> files_requiring_attribution {};
    u32 num_instrument_samples {};
    u32 num_regions {};
    String path {}; // real filesystem path to mdata or lua file, see also LibraryFolder()
    Optional<String> license_path {}; // real filesystem path, folder libraries only
    u64 file_hash {};
    ErrorCodeOr<Reader> (*create_file_reader)(Library const&, LibraryPath path) {};
    FileFormatSpecifics file_format_specifics;
};

// Whether the library was read using something from inside the audio file, rather than just its path, so it
// needs to be read again if the file changes.
bool LibraryDependsOnAudioFile(Library const& library, String full_audio_path, Arena& scratch_arena);

// Whether it makes no difference which of the two is used, such as when a library has been read again after
// changing something unrelated. They can be from different reads of the same library.
bool IsEquivalent(LoadedInstrument const& a, LoadedInstrument const& b);
bool IsEquivalent(LoadedIr const& a, LoadedIr const& b);

String IdStringFromAuthorAndNameAlloc(String author, String name, Allocator& allocator);
LibraryId IdFromAuthorAndName(String author, String name);

String IdStringForMdataLibraryAlloc(String name, Allocator& arena);
LibraryId IdForMdataLibrary(String name);

constexpr String k_builtin_library_id_string = "Built-in - " FLOE_VENDOR;
constexpr String k_mirage_compat_library_id_string = "Mirage Compatibility - FrozenPlain";
constexpr LibraryId k_builtin_library_id =
    HashLibraryIdStringWithoutRegistration(k_builtin_library_id_string);
constexpr LibraryId k_mirage_compat_library_id =
    HashLibraryIdStringWithoutRegistration(k_mirage_compat_library_id_string);

// Floe's built-in waveforms are presented in the GUI as a pseudo library. It's never registered with the
// library server.
constexpr String k_waveform_library_id_string = "Waveforms - " FLOE_VENDOR;
constexpr LibraryId k_waveform_library_id =
    HashLibraryIdStringWithoutRegistration(k_waveform_library_id_string);

// Prior to Floe 1.1.1, all Mirage libraries had this author. We changed this when we added separate library
// IDs.
constexpr String k_old_mirage_author = "FrozenPlain (Mirage)"_s;

struct InstrumentId {
    bool operator==(InstrumentId const& other) const = default;
    bool operator==(LoadedInstrument const& inst) const {
        return inst_id == inst.instrument.id && library == inst.instrument.library.id;
    }
    u64 Hash() const { return RapidHash64(library, inst_id.data.data, inst_id.size); }
    LibraryId library;
    BoundedString<k_max_instrument_id_size> inst_id;
};

struct IrId {
    bool operator==(IrId const& other) const = default;
    bool operator==(LoadedIr const& ir) const { return library == ir.ir.library.id && ir_id == ir.ir.id; }
    u64 Hash() const { return RapidHash64(library, ir_id.data.data, ir_id.size); }
    LibraryId library;
    BoundedString<k_max_ir_id_size> ir_id;
};

enum class LuaErrorCode : u8 {
    Memory,
    Syntax,
    Runtime,
    Timeout,
    Unexpected,
};
extern ErrorCodeCategory const lua_error_category;
inline ErrorCodeCategory const& ErrorCategoryForEnum(LuaErrorCode) { return lua_error_category; }

ErrorCodeOr<u64> MdataHash(String path, Reader& reader);
ErrorCodeOr<u64> LuaHash(String path, Reader& reader);
ErrorCodeOr<u64> Hash(String path, Reader& reader, FileFormat format);

u64 PersistentInstHash(Instrument const& inst);
u64 PersistentIrHash(ImpulseResponse const& ir);

// Legacy and only for backwards compatibility.
u64 LegacyPersistentInstHash(Instrument const& inst);
u64 LegacyPersistentIrHash(ImpulseResponse const& ir);

struct Error {
    ErrorCode code;
    String message;
};

struct TryHelpersOutcomeToError {
    TRY_HELPER_INHERIT(IsError, TryHelpers)
    TRY_HELPER_INHERIT(ExtractValue, TryHelpers)
    template <typename T>
    static sample_lib::Error ExtractError(ErrorCodeOr<T> const& o) {
        return {o.Error(), ""_s};
    }
};

using LibraryPtrOrError = ValueOrError<Library*, Error>;

bool FilenameIsFloeLuaFile(String filename);
bool FilenameIsMdataFile(String filename);
bool FilenameIsLibraryLicenseFile(String filename);
Optional<FileFormat> DetermineFileFormat(String path);

// Whether libraries of this format are a folder of files, rather than one file that contains everything.
bool IsFolderFormat(FileFormat format);

// Real filesystem path to the folder that is the library, or nullopt if the library is a single file.
Optional<String> LibraryFolder(Library const& lib);

// Real filesystem path to the library's manual, folder libraries only.
Optional<String> ManualFilesystemPath(Library const& lib, Allocator& allocator);

// only honoured by the lua system
struct Options {
    usize max_memory_allowed = Mb(128);
    f64 max_seconds_allowed = 20;
    Writer* print_capture {}; // If set, print() output is written here instead of stdout.
};

namespace detail {
VoidOrError<String> PostReadBookkeeping(Library& lib, Allocator& arena, Arena& scratch_arena);
MutableString LibraryNodePath(Library const& lib, Allocator& arena);
void InitialiseRootFolders(Library& lib, Allocator& arena);

// Converts from inclusive MIDI-1 style velocity range, for example 0-127, to the new 100 or 1000 exclusive
// range (the second number is one past the last).
template <typename T>
PUBLIC Range<T> MapMidiVelocityRangeToNewRange(s8 low_velo, s8 high_velo) {
    auto const lo = Max((s8)1, low_velo) - 1;
    auto const hi = high_velo - 1;

    constexpr auto k_existing_steps = 126.0;
    constexpr auto k_new_steps = Same<T, u8> ? 99.0 : 999.0;

    auto const start = RoundPositiveFloat((lo / k_existing_steps) * k_new_steps);
    auto const end = RoundPositiveFloat(Min(((hi + 1) / k_existing_steps) * k_new_steps, k_new_steps + 1));

    return {(T)start, (T)end};
}
} // namespace detail

LibraryPtrOrError
ReadLua(Reader& reader, String lua_filepath, Arena& result_arena, Arena& scatch_arena, Options options = {});

LibraryPtrOrError ReadMdata(Reader& reader, String filepath, Arena& result_arena, Arena& scratch_arena);

LibraryPtrOrError Read(Reader& reader,
                       FileFormat format,
                       String filepath,
                       Arena& result_arena,
                       Arena& scatch_arena,
                       Options options = {});

// Lua only
ErrorCodeOr<void> WriteDocumentedLuaExample(Writer& writer, bool include_comments = true);
ErrorCodeOr<void> WriteLuaLspDefintionsFile(Writer& writer);
String LuaDefinitionsFilepath(Arena& arena);
ErrorCodeOr<void> WriteLuaLspDefintionsFile(Arena& scratch); // writes to standard location
void ForEachReferencedFile(Library const& lib, FunctionRef<void(LibraryPath)> callback);
bool CheckAllReferencedFilesExist(Library const& lib, Writer& error_writer);

} // namespace sample_lib
