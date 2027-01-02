// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include <lauxlib.h>
#include <lobject.h>
#include <lua.h>
#include <lualib.h>
#include <xxhash.h>

#include "base/diagnostics/logger.hpp"
#include "base/foundation/container/arena_append_list.hpp"
#include "base/foundation/container/hash_table.hpp"
#include "base/foundation/foundation.hpp"
#include "base/foundation/utils/format.hpp"
#include "base/os/filesystem.hpp"
#include "base/os/misc.hpp"
#include "base/testing/test_framework.hpp"

#include "audio_file.hpp"
#include "sample_library.hpp"

namespace sample_lib {

u64 Hash(LibraryPath const& path) { return HashFnv1a(path.str); }

ErrorCodeCategory const lua_error_category {
    .category_id = "LUA",
    .message = [](Writer& writer, ErrorCode code) -> ErrorCodeOr<void> {
        String str {};
        switch ((LuaErrorCode)code.code) {
            case LuaErrorCode::Memory: str = "Lua script uses too much memory"; break;
            case LuaErrorCode::Syntax: str = "Lua syntax error"; break;
            case LuaErrorCode::Runtime: str = "Lua runtime error"; break;
            case LuaErrorCode::Timeout: str = "Lua script took too long"; break;
            case LuaErrorCode::Unexpected: str = "something unexpected happened"; break;
        }
        return writer.WriteChars(str);
    },
};

static String LuaString(lua_State* lua, int stack_index) {
    usize size {};
    auto ptr = lua_tolstring(lua, stack_index, &size);
    return {ptr, size};
}

static String LuaTypeName(lua_State* lua, int type) { return FromNullTerminated(lua_typename(lua, type)); }

static MutableString LuaValueToString(lua_State* lua, int stack_index, Arena& arena) {
    auto const type = lua_type(lua, stack_index);
    AllocatingWriter result {arena};
    switch (type) {
        case LUA_TNUMBER: {
            FormatAppend(result, "{g}: ", lua_tonumber(lua, stack_index));
            break;
        }
        case LUA_TBOOLEAN: {
            FormatAppend(result, "{}: ", (bool)lua_toboolean(lua, stack_index));
            break;
        }
        case LUA_TSTRING: {
            FormatAppend(result, "\"{}\": ", LuaString(lua, stack_index));
            break;
        }
        case LUA_TTABLE: break;
        case LUA_TFUNCTION: break;
        case LUA_TUSERDATA: break;
        case LUA_TTHREAD: break;
        case LUA_TLIGHTUSERDATA: break;
    }
    FormatAppend(result, "a {}", LuaTypeName(lua, type));
    return result.ToOwnedString();
}

struct LuaAllocator {
    // When an allocation has been freed, we can use the contents of the bucket as a FreeBucket, allowing us
    // to make a linked list of free buckets.
    struct FreeBucket {
        FreeBucket* next;
    };

    constexpr static usize BucketSizeIndex(usize size) {
        for (auto const i : ::Range(k_bucket_sizes.size))
            if (size <= k_bucket_sizes[i]) return i;
        return k_invalid_bucket;
    }

    void* Allocate(Arena& arena, usize size) {
        max_allocation_size = Max(max_allocation_size, size);
        auto const bucket_index = BucketSizeIndex(size);

        if (bucket_index == k_invalid_bucket) return arena.AllocBytes(size, k_max_alignment).data;

        auto& free_list = free_lists[bucket_index];
        if (free_list != nullptr) {
            auto result = SinglyLinkedListPop(free_list);
            ASSERT_HOT(result != nullptr);
            return result;
        }

        return arena.AllocBytes(k_bucket_sizes[bucket_index], k_max_alignment).data;
    }

    void Free(Arena& arena, void* ptr, usize size) {
        ASSERT_HOT(ptr != nullptr);

        auto const bucket_index = BucketSizeIndex(size);
        if (bucket_index == k_invalid_bucket) {
            arena.Free(Span {(u8*)ptr, size});
            return;
        }

        SinglyLinkedListPrepend(free_lists[bucket_index], (FreeBucket*)ptr);
    }

    void* Reallocate(Arena& arena, void* ptr, usize old_size, usize new_size) {
        max_allocation_size = Max(max_allocation_size, new_size);
        ASSERT_HOT(ptr != nullptr);

        auto const old_bucket = BucketSizeIndex(old_size);
        auto const new_bucket = BucketSizeIndex(new_size);

        if (old_bucket == k_invalid_bucket)
            return arena
                .ReallocBytesOversized({(u8*)ptr, old_size},
                                       k_max_alignment,
                                       new_size,
                                       Min(old_size, new_size))
                .data;

        if (old_bucket == new_bucket) return ptr;

        auto new_ptr = Allocate(arena, new_size);
        CopyMemory(new_ptr, ptr, Min(old_size, new_size));
        Free(arena, ptr, old_size);
        return new_ptr;
    }

    static constexpr auto k_bucket_sizes =
        Array {32uz, 48, sizeof(Table), 96, 128, 256, 512, 1024, 4096, Kb(32)};
    static constexpr usize k_invalid_bucket = (usize)-1;

    usize max_allocation_size {};
    Array<FreeBucket*, k_bucket_sizes.size> free_lists {};
};

// Instruments get their items one at a time, with other allocations in between. The items are collected
// here, and then copied to an exactly-sized span on each instrument when the script has finished.
template <typename Type>
struct PendingInstrumentItem {
    Instrument* instrument;
    Type item;
};

struct LuaState {
    lua_State* lua;
    Arena& result_arena;
    Arena& lua_arena;
    LuaAllocator lua_allocator;
    usize initial_lua_arena_size;
    Options const& options;
    TimePoint const start_time;
    String filepath;
    DynamicHashTable<LibraryPath, FileAttribution, Hash> files_requiring_attribution {result_arena};
    Library* library; // Null before new_library is called.
    PathPool folders_path_pool;
    Arena pending_items_arena {PageAllocator::Instance()};
    ArenaAppendList<PendingInstrumentItem<Region>> pending_regions {};
    ArenaAppendList<PendingInstrumentItem<NamedKeyRange>> pending_named_key_ranges {};
};

template <typename Type>
static void MovePendingItemsToInstruments(ArenaAppendList<PendingInstrumentItem<Type>> const& pending_items,
                                          Span<Type> Instrument::* instrument_items,
                                          Arena& result_arena) {
    for (auto const& pending : pending_items)
        ++(pending.instrument->*instrument_items).size;

    for (auto const& pending : pending_items) {
        auto& items = pending.instrument->*instrument_items;
        if (!items.data) items = {result_arena.Alloc<Type>(items.size).data, 0};
        items.data[items.size++] = pending.item;
    }
}

#define SET_FIELD_VALUE_ARGS                                                                                 \
    [[maybe_unused]] LuaState &ctx, [[maybe_unused]] void *obj, [[maybe_unused]] const struct FieldInfo &info
#define FIELD_OBJ (*(Type*)obj)

enum class InterpretedTypes : u8 {
    Library,
    Instrument,
    ImpulseResponse,
    ImpulseResponseAudioProps,
    Region,
    BuiltinLoop,
    RegionLoop,
    RegionAudioProps,
    RegionTimbreLayering,
    RegionPlayback,
    RegionSlice,
    RegionTrim,
    TriggerCriteria,
    FileAttribution,
    NamedKeyRange,
    BackgroundOverlay,
    BackgroundOverlayVignette,
    BackgroundOverlayPanelTint,
    Count,
};

struct FieldInfo {
    struct Range {
        constexpr bool Active() const { return min != max; }
        f64 min;
        f64 max;
    };

    void AppendDescription(MemoryWriter& writer, bool verbose) const {
        writer.Append(description_sentence);

        if (range.Active()) FormatAppend(writer, " On a range from {.0} to {.0}.", range.min, range.max);

        if (enum_options.size) {
            auto const multiline = verbose && enum_descriptions.size;
            FormatAppend(writer, " Must be one of: ");
            if (multiline) writer.AppendChar('\n');
            for (auto const enum_index : ::Range(enum_options.size)) {
                auto& option = enum_options[enum_index];
                if (option == nullptr) break;
                if (enum_options.size != 1 && (&option != Begin(enum_options))) {
                    if (!multiline) {
                        if (&option == (End(enum_options) - 2))
                            writer.Append(" or "_s);
                        else
                            writer.Append(", "_s);
                    }
                }
                FormatAppend(writer, "\"{}\"", option);
                if (multiline) {
                    ASSERT_EQ(enum_options.size, enum_descriptions.size);
                    FormatAppend(writer, " => {}", enum_descriptions[enum_index]);
                    if (&option != (End(enum_options) - 2)) writer.AppendChar('\n');
                }
            }
            if (!multiline) writer.AppendChar('.');
        }

        if (verbose) {
            if (required)
                FormatAppend(writer, " [required]");
            else
                FormatAppend(writer, "\n[optional, default: {}]", default_value);
        }
    }

    String name;
    String alias_name {};
    String description_sentence;
    String example;
    String default_value;
    int lua_type;
    Optional<InterpretedTypes> subtype {};
    bool required;
    Optional<int> is_array; // if set, lua_type of array elements
    Range range {};
    Span<char const* const> enum_options {};
    Span<char const* const> enum_descriptions {};
    void (*set)(SET_FIELD_VALUE_ARGS);
};

using ErrorString = MutableString;

template <typename T>
struct TableFields;

template <typename Type>
concept InterpretableType = requires {
    Enum<typename TableFields<Type>::Field>;
    // There's other requirements too but this will do for now.
};

enum class UserdataTypes : u8 { Library, Instrument, SoundSource, Ir, Count };
static constexpr char const* k_userdata_type_names[] = {
    "library",
    "instrument",
    "sound_source",
    "ir",
};
static_assert(ArraySize(k_userdata_type_names) == ToInt(UserdataTypes::Count));
static auto TypeName(auto e) { return k_userdata_type_names[ToInt(e)]; }

template <typename Type>
struct LightUserDataWrapper {
    UserdataTypes type;
    Type obj;
};

template <typename Type>
static Type* LuaUserdataOrNull(lua_State* lua, int stack_index, UserdataTypes t) {
    if (!lua_islightuserdata(lua, stack_index)) return nullptr;
    auto d = (LightUserDataWrapper<Type>*)lua_touserdata(lua, stack_index);
    if (d->type != t) return nullptr;
    return &d->obj;
}

template <typename Type>
static Type* LuaCheckUserdata(lua_State* lua, int stack_index, UserdataTypes t) {
    auto ud = LuaUserdataOrNull<Type>(lua, stack_index, t);
    if (ud == nullptr) {
        auto const msg = FormatInline<64>("'{}' expected\0", TypeName(t));
        luaL_argcheck(lua, false, stack_index, msg.data.data);
    }
    return ud;
}

template <typename... Args>
static Error ErrorAndNotify(LuaState& ctx, ErrorCode error, String format, Args const&... args) {
    return {error, Format(ctx.result_arena, format, args...)};
}

template <InterpretableType Type>
void InterpretTable(LuaState& ctx, int stack_index, Type& type);

static void IterateTableAtTop(LuaState& ctx, auto&& table_pair_callback) {
    if (lua_checkstack(ctx.lua, 3) == false) luaL_error(ctx.lua, "out of memory");

    auto const table_index = lua_gettop(ctx.lua);
    lua_pushnil(ctx.lua); // first key
    while (lua_next(ctx.lua, table_index) != 0) {
        DEFER {
            // Removes 'value'; keeps 'key' for next iteration.
            lua_pop(ctx.lua, 1);
        };

        // 'key' (at index -2) and 'value' (at index -1).
        table_pair_callback();
    }
}

static String StringRefFromTop(LuaState& ctx) { return FromNullTerminated(luaL_checkstring(ctx.lua, -1)); }
static MutableString StringFromTop(LuaState& ctx) { return ctx.result_arena.Clone(StringRefFromTop(ctx)); }

static LibraryPath PathFromTop(LuaState& ctx) {
    auto const path_c_str = luaL_checkstring(ctx.lua, -1);
    auto const path = FromNullTerminated(path_c_str);
    // We want Floe libraries to be portable and therefore they shouldn't reference files outside the library.
    if (path::IsAbsolute(path) || StartsWithSpan(path, ".."_s))
        luaL_error(ctx.lua, "Path '%s' must be a relative path to within the folder of floe.lua", path_c_str);
    return {ctx.result_arena.Clone(path)};
}

// Lua exposes colours as 0xRRGGBBAA integers; internally Floe stores ABGR u32.
static u32 ColourFromTop(LuaState& ctx, FieldInfo field_info) {
    auto const val = luaL_checkinteger(ctx.lua, -1);
    if (val < 0 || val > 0xFFFFFFFFLL)
        luaL_error(ctx.lua, "'%s' must be in the range 0x00000000 to 0xFFFFFFFF", field_info.name.data);
    auto const rgba = (u32)val;
    auto const r = (u8)((rgba >> 24) & 0xFF);
    auto const g = (u8)((rgba >> 16) & 0xFF);
    auto const b = (u8)((rgba >> 8) & 0xFF);
    auto const a = (u8)(rgba & 0xFF);
    return ((u32)a << 24) | ((u32)b << 16) | ((u32)g << 8) | (u32)r;
}

template <typename Type>
static Type NumberFromTop(LuaState& ctx, FieldInfo field_info) {
    f64 const val = Integral<Type> ? (f64)luaL_checkinteger(ctx.lua, -1) : luaL_checknumber(ctx.lua, -1);
    if (field_info.range.Active()) {
        if (val < field_info.range.min || val > field_info.range.max) {
            luaL_error(ctx.lua,
                       "%d is not within the range %d to %d",
                       (int)val,
                       (int)field_info.range.min,
                       (int)field_info.range.max);
        }
    }
    return (Type)val;
}

static BoundedArray<long long, 4> ListOfInts(LuaState& ctx, usize num_expected, FieldInfo field_info) {
    BoundedArray<long long, 4> result;
    for (auto const i : ::Range(num_expected)) {
        bool success = false;
        lua_geti(ctx.lua, -1, (int)i + 1);
        if (lua_isinteger(ctx.lua, -1)) {
            Append(result, lua_tointeger(ctx.lua, -1));
            success = true;
        }
        lua_pop(ctx.lua, 1);
        if (!success)
            luaL_error(ctx.lua,
                       "wrong values for '%s' (expecting an array of %d numbers)",
                       field_info.name.data,
                       (int)num_expected);
    }
    return result;
}

static Array<f64, 2> PairOfNumbers(LuaState& ctx, FieldInfo field_info) {
    Array<f64, 2> result {};
    for (auto const index : ::Range(result.size)) {
        auto const is_number = lua_geti(ctx.lua, -1, (int)index + 1) == LUA_TNUMBER;
        if (is_number) result[index] = lua_tonumber(ctx.lua, -1);
        lua_pop(ctx.lua, 1);
        if (!is_number)
            luaL_error(ctx.lua,
                       "wrong values for '%s' (expecting an array of 2 numbers)",
                       field_info.name.data);
    }
    return result;
}

static Span<String> SetArrayOfStrings(LuaState& ctx, FieldInfo field_info, bool case_insentive) {
    ArrayList<String> list {};
    {
        lua_len(ctx.lua, -1);
        Reserve(list, ctx.result_arena, CheckedCast<usize>(lua_tointeger(ctx.lua, -1)));
        lua_pop(ctx.lua, 1);
    }

    IterateTableAtTop(ctx, [&]() {
        if (auto const type = lua_type(ctx.lua, -2); type != LUA_TNUMBER) {
            auto const err_message = Format(ctx.lua_arena,
                                            "{}: expecting a list; keys should be numbers, not {}",
                                            field_info.name,
                                            LuaValueToString(ctx.lua, -2, ctx.lua_arena));
            lua_pushlstring(ctx.lua, err_message.data, err_message.size);
            lua_error(ctx.lua);
        }

        if (auto const type = lua_type(ctx.lua, -1); type != LUA_TSTRING) {
            auto const err_message = Format(ctx.lua_arena,
                                            "{}: expecting a list of strings, not {}"_s,
                                            field_info.name,
                                            LuaTypeName(ctx.lua, type));
            lua_pushlstring(ctx.lua, err_message.data, err_message.size);
            lua_error(ctx.lua);
        }

        auto str = StringFromTop(ctx);
        if (case_insentive)
            for (auto& c : str)
                c = ToLowercaseAscii(c);
        Append(list, ctx.result_arena, str);
    });

    return ToOwnedSpan(list, ctx.result_arena);
}

static void SetTagsFromStrings(LuaState& ctx, FieldInfo const& info, TagsBitset& tags) {
    auto const strings = SetArrayOfStrings(ctx, info, true);
    for (auto const& s : strings)
        if (auto const tag = LookupTagName(s))
            tags.Set(ToInt(tag->tag));
        else
            LogWarning(ModuleName::SampleLibrary,
                       "Unrecognised tag '{}' in {}",
                       s,
                       path::Filename(ctx.filepath));
}

template <>
struct TableFields<ImpulseResponse::AudioProperties> {
    using Type = ImpulseResponse::AudioProperties;

    enum class Field : u8 {
        GainDb,
        Count,
    };
    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::GainDb:
                return {
                    .name = "gain_db",
                    .description_sentence = "Apply a gain to the audio data in decibels.",
                    .example = "-3",
                    .default_value = "0",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.gain_db = (f32)luaL_checknumber(ctx.lua, -1); },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<Region::AudioProperties> {
    using Type = Region::AudioProperties;

    enum class Field : u8 {
        GainDb,
        Pan,
        StartOffsetFrames,
        TuneCents,
        FadeInFrames,
        FadeOutFrames,
        EndFrame,
        Count,
    };
    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::GainDb:
                return {
                    .name = "gain_db",
                    .description_sentence = "Apply a gain to the audio data in decibels.",
                    .example = "-3",
                    .default_value = "0",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.gain_db = (f32)luaL_checknumber(ctx.lua, -1); },
                };
            case Field::Pan:
                return {
                    .name = "pan",
                    .description_sentence =
                        "Balance the audio data between left and right, from -1 (hard left) to 1 (hard right). The side being panned away from is turned down while the other side stays at full volume.",
                    .example = "0",
                    .default_value = "0",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const val = luaL_checknumber(ctx.lua, -1);
                            if (val < -1 || val > 1)
                                luaL_error(ctx.lua, "'%s' should be between -1 and 1", info.name.data);
                            FIELD_OBJ.pan = (f32)val;
                        },
                };
            case Field::StartOffsetFrames:
                return {
                    .name = "start_offset_frames",
                    .description_sentence =
                        "The frame that playback starts from. The audio before it is still part of the sample, so a loop can extend back into it. To cut audio out altogether, use the region's trim instead.",
                    .example = "0",
                    .default_value = "0",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const val = luaL_checkinteger(ctx.lua, -1);
                            if (val < 0)
                                luaL_error(ctx.lua, "'%s' should be a positive integer", info.name.data);
                            FIELD_OBJ.start_offset_frames = (u32)val;
                        },
                };
            case Field::TuneCents:
                return {
                    .name = "tune_cents",
                    .description_sentence = "Tune the audio data in cents.",
                    .example = "0",
                    .default_value = "0",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.tune_cents = (f32)luaL_checknumber(ctx.lua, -1);
                        },
                };
            case Field::FadeInFrames:
                return {
                    .name = "fade_in_frames",
                    .description_sentence =
                        "The number of frames to fade in the audio data, applied at the start after any start_offset_frames. If the region has slices, the fade is applied at the start of each slice instead.",
                    .example = "0",
                    .default_value = "0",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const val = luaL_checkinteger(ctx.lua, -1);
                            if (val < 0)
                                luaL_error(ctx.lua, "'%s' should be a positive integer", info.name.data);
                            FIELD_OBJ.fade_in_frames = (u32)val;
                        },
                };
            case Field::FadeOutFrames:
                return {
                    .name = "fade_out_frames",
                    .description_sentence =
                        "The number of frames to fade out the audio data, applied at the end of the sample. If the region has slices, the fade is applied at the end of each slice instead.",
                    .example = "0",
                    .default_value = "0",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const val = luaL_checkinteger(ctx.lua, -1);
                            if (val < 0)
                                luaL_error(ctx.lua, "'%s' should be a positive integer", info.name.data);
                            FIELD_OBJ.fade_out_frames = (u32)val;
                        },
                };
            case Field::EndFrame:
                return {
                    .name = "end_frame",
                    .description_sentence =
                        "The frame that playback stops at when the region isn't looping. Exclusive. Must be greater than start_offset_frames. The audio after it is still part of the sample, so a loop can extend past it. Any fade_out_frames fade out to this point. To cut audio out altogether, use the region's trim instead.",
                    .example = "48000",
                    .default_value = "the end of the sample",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const val = luaL_checkinteger(ctx.lua, -1);
                            if (val < 1) luaL_error(ctx.lua, "'%s' must be at least 1", info.name.data);
                            FIELD_OBJ.end_frame = (u32)val;
                        },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<Library::BackgroundOverlay::Vignette> {
    using Type = Library::BackgroundOverlay::Vignette;

    enum class Field : u8 {
        Colour,
        InnerRadius,
        Count,
    };
    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::Colour:
                return {
                    .name = "colour",
                    .description_sentence =
                        "Edge colour of the vignette as a 0xRRGGBBAA integer. The alpha component controls the strength of the effect; set it to 0 to disable.",
                    .example = "0x00000066",
                    .default_value = "0x00000000",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.colour = ColourFromTop(ctx, info); },
                };
            case Field::InnerRadius:
                return {
                    .name = "inner_radius",
                    .description_sentence =
                        "Radius of the unaffected centre area, as a proportion of the panel's smaller dimension. 0 means the vignette starts at the centre; values near 1 confine it to the very edges.",
                    .example = "0.2",
                    .default_value = "0.2",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .range = {.min = 0, .max = 1},
                    .set =
                        [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.inner_radius = NumberFromTop<f32>(ctx, info); },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<Library::BackgroundOverlay::PanelTint> {
    using Type = Library::BackgroundOverlay::PanelTint;

    enum class Field : u8 {
        Colour,
        Count,
    };
    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::Colour:
                return {
                    .name = "colour",
                    .description_sentence =
                        "A flat tint drawn over the blurred mid-panel surfaces, as a 0xRRGGBBAA integer. Set alpha to 0 to disable.",
                    .example = "0x0000000D",
                    .default_value = "0x00000000",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.colour = ColourFromTop(ctx, info); },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<Library::BackgroundOverlay> {
    using Type = Library::BackgroundOverlay;

    enum class Field : u8 {
        Vignette,
        PanelTint,
        Count,
    };
    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::Vignette:
                return {
                    .name = "vignette",
                    .description_sentence =
                        "Configures the radial vignette drawn over the background image when this library is the active background.",
                    .default_value = "defaults",
                    .lua_type = LUA_TTABLE,
                    .subtype = InterpretedTypes::BackgroundOverlayVignette,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { InterpretTable(ctx, -1, FIELD_OBJ.vignette); },
                };
            case Field::PanelTint:
                return {
                    .name = "panel_tint",
                    .description_sentence =
                        "Configures a flat colour tint drawn over the blurred mid-panel surface. Independent of the vignette.",
                    .default_value = "no tint",
                    .lua_type = LUA_TTABLE,
                    .subtype = InterpretedTypes::BackgroundOverlayPanelTint,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { InterpretTable(ctx, -1, FIELD_OBJ.panel_tint); },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<Region::Playback> {
    using Type = Region::Playback;

    enum class Field : u8 {
        KeytrackRequirement,
        Count,
    };

    static constexpr char const* k_keytrack_requirement_names[] = {"default", "always", "never", nullptr};
    static_assert(ArraySize(k_keytrack_requirement_names) == ToInt(KeytrackRequirement::Count) + 1);

    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::KeytrackRequirement:
                return {
                    .name = "keytrack_requirement",
                    .description_sentence = "The requirement for keytracking.",
                    .example = FromNullTerminated(k_keytrack_requirement_names[0]),
                    .default_value = FromNullTerminated(k_keytrack_requirement_names[0]),
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .enum_options = k_keytrack_requirement_names,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.keytrack_requirement = (KeytrackRequirement)
                                luaL_checkoption(ctx.lua, -1, nullptr, k_keytrack_requirement_names);
                        },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<Region::TimbreLayering> {
    using Type = Region::TimbreLayering;

    enum class Field : u8 {
        LayerRange,
        LayerRange2,
        Count,
    };

    static Range<u8> LayerRangeFromTop(LuaState& ctx, struct FieldInfo const& info) {
        auto const vals = ListOfInts(ctx, 2, info);
        if (vals[0] < 0 || vals[1] > 100 || vals[1] < 1 || vals[1] > 101)
            luaL_error(ctx.lua,
                       "'%s' should be in the range [0, 99] the first number and [1, 100] for the second",
                       info.name.data);
        return {(u8)vals[0], (u8)vals[1]};
    }

    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::LayerRange:
                return {
                    .name = "layer_range",
                    .description_sentence =
                        "The start and end point, from 0 to 100, of the Timbre knob on Floe's GUI that this region should be heard. You should overlap this range with other timbre layer ranges. Floe will create an even crossfade of all overlapping sounds. The start number is inclusive, end is exclusive. This region's velocity_range should be the full range.",
                    .example = "{ 0, 50 }",
                    .default_value = "no timbre layering",
                    .lua_type = LUA_TTABLE,
                    .required = false,
                    .is_array = LUA_TNUMBER,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.layer_range = LayerRangeFromTop(ctx, info); },
                };
            case Field::LayerRange2:
                return {
                    .name = "layer_range_2",
                    .description_sentence =
                        "The same as layer_range, but for the Timbre 2 knob on Floe's GUI: a second, independent set of crossfade layers. A region can have either range or both. With both, the 2 crossfades are multiplied together, so layers can be arranged in a grid with a different quality on each knob. All timbre layers of a note are loaded when the note starts and Floe plays at most 4 samples per note, so a grid can be at most 2 by 2.",
                    .example = "{ 0, 50 }",
                    .default_value = "no second timbre layering",
                    .lua_type = LUA_TTABLE,
                    .required = false,
                    .is_array = LUA_TNUMBER,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.layer_range_2 = LayerRangeFromTop(ctx, info); },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<Region::Slice> {
    using Type = Region::Slice;

    enum class Field : u8 {
        StartFrame,
        IntendedLength,
        Count,
    };
    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::StartFrame:
                return {
                    .name = "start_frame",
                    .description_sentence = "The frame position in the audio file where this slice begins.",
                    .example = "0",
                    .lua_type = LUA_TNUMBER,
                    .required = true,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const val = luaL_checkinteger(ctx.lua, -1);
                            if (val < 0)
                                luaL_error(ctx.lua, "'%s' should be a positive integer", info.name.data);
                            FIELD_OBJ.start_frame = (u32)val;
                        },
                };
            case Field::IntendedLength:
                return {
                    .name = "length_proportion",
                    .description_sentence =
                        "A unitless value representing the relative duration of this slice when played in a tempo-synced sequence, similar to CSS flex-grow. The system sums all length_proportion values to determine the total number of steps, and each slice's proportion determines its playback duration.",
                    .example = "4",
                    .lua_type = LUA_TNUMBER,
                    .required = true,
                    .range = {1, 1000000},
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const val = luaL_checkinteger(ctx.lua, -1);
                            if (val < 1) luaL_error(ctx.lua, "'%s' must be at least 1", info.name.data);
                            FIELD_OBJ.length_proportion = (u32)val;
                        },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<Region::Trim> {
    using Type = Region::Trim;

    enum class Field : u8 {
        StartFrame,
        EndFrame,
        Count,
    };
    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::StartFrame:
                return {
                    .name = "start_frame",
                    .description_sentence = "The first frame of the audio file to use.",
                    .example = "48000",
                    .default_value = "0",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const val = luaL_checkinteger(ctx.lua, -1);
                            if (val < 0)
                                luaL_error(ctx.lua, "'%s' should be a positive integer", info.name.data);
                            FIELD_OBJ.start_frame = (u32)val;
                        },
                };
            case Field::EndFrame:
                return {
                    .name = "end_frame",
                    .description_sentence =
                        "The frame of the audio file to stop at. Exclusive. Must be greater than start_frame.",
                    .example = "96000",
                    .default_value = "the end of the file",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const val = luaL_checkinteger(ctx.lua, -1);
                            if (val < 1) luaL_error(ctx.lua, "'%s' must be at least 1", info.name.data);
                            FIELD_OBJ.end_frame = (u32)val;
                        },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<Region::TriggerCriteria> {
    using Type = Region::TriggerCriteria;

    enum class Field : u8 {
        Event,
        KeyRange,
        VelocityRange,
        VelocityRangeHighResolution,
        RoundRobinIndex,
        RoundRobinGroup,
        RandomRange,
        FeatherOverlappingVelocityLayers,
        FeatherOverlappingKeyRanges,
        FeatherGroup,
        ChokeGroup,
        ChokedBy,
        LegatoTrigger,
        LegatoIntervalRange,
        LegatoCrossfadeMs,
        AutoMapKeyRangeGroup,
        Count,
    };

    static constexpr char const* k_trigger_event_names[] = {"note-on", "note-off", "note-end", nullptr};
    static_assert(ArraySize(k_trigger_event_names) == ToInt(TriggerEvent::Count) + 1);

    static constexpr char const* k_legato_trigger_names[] = {"always", "first-note", "legato-note", nullptr};
    static_assert(ArraySize(k_legato_trigger_names) == ToInt(LegatoTrigger::Count) + 1);

    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::Event:
                return {
                    .name = "trigger_event",
                    .description_sentence =
                        "What event triggers this region. note-on triggers when a key is pressed. note-off triggers whenever a key is released, regardless of the sustain pedal - suitable for key mechanism sounds. note-end triggers when the note stops being sustained: on key release if the sustain pedal is up, otherwise when the pedal is released (for keys no longer held) - suitable for damper or release sounds. note-end uses the note's note-on velocity. note-off and note-end regions are one-shots: they have no volume envelope, never loop, and play out entirely.",
                    .example = FromNullTerminated(k_trigger_event_names[0]),
                    .default_value = FromNullTerminated(k_trigger_event_names[0]),
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .enum_options = k_trigger_event_names,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.trigger_event =
                                (TriggerEvent)luaL_checkoption(ctx.lua, -1, nullptr, k_trigger_event_names);
                        },
                };
            case Field::KeyRange:
                return {
                    .name = "key_range",
                    .description_sentence =
                        "The pitch range of the keyboard that this region is mapped to. These should be MIDI note numbers, from 0 to 128. The start number is inclusive, the end is exclusive.",
                    .example = "{ 60, 64 }",
                    .default_value = "{ 60, 64 }",
                    .lua_type = LUA_TTABLE,
                    .required = false,
                    .is_array = LUA_TNUMBER,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const vals = ListOfInts(ctx, 2, info);
                            if (vals[0] < 0 || vals[1] > 128 || vals[1] < 1 || vals[1] > 129)
                                luaL_error(
                                    ctx.lua,
                                    "'%s' should be in the range [0, 127] the first number and [1, 128] for the second",
                                    info.name.data);

                            FIELD_OBJ.key_range = {
                                .start = (u8)vals[0],
                                .end = (u8)vals[1],
                            };
                        },
                };
            case Field::VelocityRange:
                return {
                    .name = "velocity_range",
                    .description_sentence =
                        "The velocity range of the keyboard that this region is mapped to. This should be an array of 2 numbers ranging from 0 to 100. The start number is inclusive, the end is exclusive. Use the velocity_range_high_resolution instead if you need more than 100 velocity layers.",
                    .example = "{ 0, 100 }",
                    .default_value = "{ 0, 100 }",
                    .lua_type = LUA_TTABLE,
                    .required = false,
                    .is_array = LUA_TNUMBER,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            // IMPROVE: support floats
                            auto const vals = ListOfInts(ctx, 2, info);
                            if (vals[0] < 0 || vals[1] > 100 || vals[1] < 1 || vals[1] > 101)
                                luaL_error(
                                    ctx.lua,
                                    "'%s' should be in the range [0, 99] the first number and [1, 100] for the second",
                                    info.name.data);
                            FIELD_OBJ.velocity_range = {
                                .start = (u16)(vals[0] * 10),
                                .end = (u16)(vals[1] * 10),
                            };
                        },
                };
            case Field::VelocityRangeHighResolution:
                return {
                    .name = "velocity_range_high_resolution",
                    .description_sentence =
                        "Alternative to velocity_range that allows for 1000 velocity layers instead of 100.",
                    .example = "{ 0, 1000 }",
                    .default_value = "{ 0, 1000 }",
                    .lua_type = LUA_TTABLE,
                    .required = false,
                    .is_array = LUA_TNUMBER,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            // IMPROVE: support floats
                            auto const vals = ListOfInts(ctx, 2, info);
                            if (vals[0] < 0 || vals[1] > 1000 || vals[1] < 1 || vals[1] > 1001)
                                luaL_error(
                                    ctx.lua,
                                    "'%s' should be in the range [0, 999] the first number and [1, 1000] for the second",
                                    info.name.data);
                            FIELD_OBJ.velocity_range = {
                                .start = (u16)vals[0],
                                .end = (u16)vals[1],
                            };
                        },
                };

            case Field::RoundRobinIndex:
                return {
                    .name = "round_robin_index",
                    .description_sentence =
                        "Trigger this region only on this round-robin index. For example, if this index is 0 and there are 2 other groups with round-robin indices of 1 and 2 with the same round_robin_sequencing_group and trigger_event, then this region will trigger on every third press of a key only. round_robin_index should begin at 0 and be consecutive. The total number of round-robins is calculated automatically.",
                    .example = "0",
                    .default_value = "no round-robin",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const val = luaL_checkinteger(ctx.lua, -1);
                            constexpr auto k_max =
                                LargestRepresentableValue<decltype(FIELD_OBJ.round_robin_index.value)>();
                            if (val < 0)
                                luaL_error(ctx.lua, "'%s' should be a positive integer", info.name.data);
                            else if (val > k_max)
                                luaL_error(ctx.lua, "'%s' should be <= %d", info.name.data, k_max);
                            FIELD_OBJ.round_robin_index = (u8)val;
                        },
                };
            case Field::RoundRobinGroup:
                return {
                    .name = "round_robin_sequencing_group",
                    .description_sentence =
                        "Group together regions that have this same string, so that their round_robin_index is part of a separate sequence to other round_robin_sequencing_groups. Use this when you have multiple sets of regions that have a different number of round-robins with the same trigger_event.",
                    .example = "group1",
                    .default_value = "instrument-wide group",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.round_robin_sequencing_group_name = StringFromTop(ctx);
                        },
                };
            case Field::RandomRange:
                return {
                    .name = "random_range",
                    .description_sentence =
                        "Play this region on a random selection of notes, as an alternative to round-robin. Every note picks one random number from 0 up to (but not including) 1, shared by all the regions in the instrument. This region only plays if the number is in this range. The start number is inclusive, the end is exclusive. The size of the range is therefore the chance of playing: for 2 equally likely samples use { 0, 0.5 } and { 0.5, 1 }, or for one that plays a quarter of the time use { 0, 0.25 } and { 0.25, 1 }. If a number isn't in the range of any region, the note is silent. The same region can play several times in a row. If round_robin_index is also set, both must match.",
                    .example = "{ 0, 0.5 }",
                    .default_value = "{ 0, 1 }",
                    .lua_type = LUA_TTABLE,
                    .required = false,
                    .is_array = LUA_TNUMBER,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const vals = PairOfNumbers(ctx, info);
                            // Written so that NaN is an error too.
                            if (!(vals[0] >= 0 && vals[0] < vals[1] && vals[1] <= 1))
                                luaL_error(
                                    ctx.lua,
                                    "'%s' should be 2 numbers from 0 to 1, with the first less than the second",
                                    info.name.data);
                            FIELD_OBJ.random_range = {
                                .start = (f32)vals[0],
                                .end = (f32)vals[1],
                            };
                        },
                };
            case Field::FeatherOverlappingVelocityLayers:
                return {
                    .name = "feather_overlapping_velocity_layers",
                    .description_sentence =
                        "If another region in this instrument is triggered at the same time as this one and is overlapping this, and also has this option enabled, then both regions will play crossfaded in a proportional amount for the overlapping area, creating a smooth transition between velocity layers. A region can overlap one layer below it and another above it, so any number of layers can be chained, but only 2 layers can overlap at any given velocity.",
                    .example = "false",
                    .default_value = "false",
                    .lua_type = LUA_TBOOLEAN,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.feather_overlapping_velocity_layers = lua_toboolean(ctx.lua, -1);
                        },
                };
            case Field::FeatherOverlappingKeyRanges:
                return {
                    .name = "feather_overlapping_key_ranges",
                    .description_sentence =
                        "The same as feather_overlapping_velocity_layers, but for key ranges: if another region with this option enabled is triggered at the same time and its key_range partially overlaps this one, the 2 regions crossfade across the keys that they share, creating a smooth transition from one sample to the next along the keyboard. Only 2 regions can overlap at any given key. Can be combined with feather_overlapping_velocity_layers, in which case regions that crossfade across keys must have the same velocity_range, and regions that crossfade across velocities must have the same key_range.",
                    .example = "false",
                    .default_value = "false",
                    .lua_type = LUA_TBOOLEAN,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.feather_overlapping_key_ranges = lua_toboolean(ctx.lua, -1);
                        },
                };
            case Field::FeatherGroup:
                return {
                    .name = "feather_group",
                    .description_sentence =
                        "Regions only feather with other regions that have this same string. Use this when an instrument stacks sets of regions that should each crossfade among themselves, such as separate microphone positions whose velocity layers overlap at different places. Applies to both feather_overlapping_velocity_layers and feather_overlapping_key_ranges.",
                    .example = "close-mic",
                    .default_value = "instrument-wide group",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.feather_group_name = StringFromTop(ctx); },
                };
            case Field::ChokeGroup:
                return {
                    .name = "choke_group",
                    .description_sentence =
                        "The choke group that this region belongs to. When this region starts playing, it silences the regions in this instrument whose choked_by is this same string. For a group whose members all silence each other, give them all the same choke_group and choked_by.",
                    .example = "closed-hat",
                    .default_value = "no choke group",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.choke_group_name = StringFromTop(ctx); },
                };
            case Field::ChokedBy:
                return {
                    .name = "choked_by",
                    .description_sentence =
                        "The choke group that silences this region: if this region is playing when a region with this string as its choke_group starts, this region is stopped. At least one region in the instrument must have this string as its choke_group.",
                    .example = "closed-hat",
                    .default_value = "not choked",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.choked_by_name = StringFromTop(ctx); },
                };
            case Field::LegatoTrigger:
                return {
                    .name = "legato_trigger",
                    .description_sentence =
                        "Which notes play this region when the layer's Monophonic mode in Floe's GUI is set to Legato. always plays on every note. first-note plays only when no other key is held, so it suits samples that have the attack of a new phrase. legato-note plays only when another key is still held, so it suits samples of the transition from one note to the next. In any other Monophonic mode, every note is treated as a first note: first-note regions always play and legato-note regions never do. If a legato note finds no region to play, it plays as a first note. Only for note-on regions.",
                    .example = FromNullTerminated(k_legato_trigger_names[2]),
                    .default_value = FromNullTerminated(k_legato_trigger_names[0]),
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .enum_options = k_legato_trigger_names,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.legato_trigger =
                                (LegatoTrigger)luaL_checkoption(ctx.lua, -1, nullptr, k_legato_trigger_names);
                        },
                };
            case Field::LegatoIntervalRange:
                return {
                    .name = "legato_interval_range",
                    .description_sentence =
                        "Limits a legato-note region to transitions of a particular size. The interval is the number of semitones from the previous note to the new note: positive when moving up the keyboard, negative when moving down. The start number is inclusive, the end is exclusive, so { 1, 3 } is a rise of 1 or 2 semitones and { -2, 0 } is a fall of 1 or 2 semitones. Combine with key_range, which is matched against the new note, to supply a different transition sample for each interval. Only for regions whose legato_trigger is legato-note.",
                    .example = "{ 1, 3 }",
                    .default_value = "any interval",
                    .lua_type = LUA_TTABLE,
                    .required = false,
                    .is_array = LUA_TNUMBER,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const vals = ListOfInts(ctx, 2, info);
                            if (vals[0] < -127 || vals[1] > 128 || vals[0] >= vals[1])
                                luaL_error(
                                    ctx.lua,
                                    "'%s' should be 2 numbers in the range [-127, 128], the first lower than the second",
                                    info.name.data);
                            FIELD_OBJ.legato_interval_range = Range<s16> {
                                .start = (s16)vals[0],
                                .end = (s16)vals[1],
                            };
                        },
                };
            case Field::LegatoCrossfadeMs:
                return {
                    .name = "legato_crossfade_ms",
                    .description_sentence =
                        "How long, in milliseconds, the previous note takes to crossfade into this legato-note region. Set it to suit how the transition was recorded. When set, it's used in place of the Legato Time control in Floe's GUI. If the regions triggered by a note have different values, the shortest is used. Only valid when legato_trigger is legato-note.",
                    .example = "80",
                    .default_value = "the Legato Time control in Floe's GUI",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const val = luaL_checkinteger(ctx.lua, -1);
                            if (val < 1 || val > 10000)
                                luaL_error(ctx.lua,
                                           "'%s' should be a whole number in the range [1, 10000]",
                                           info.name.data);
                            FIELD_OBJ.legato_crossfade_ms = (u16)val;
                        },
                };
            case Field::AutoMapKeyRangeGroup:
                return {
                    .name = "auto_map_key_range_group",
                    .description_sentence =
                        "For every region that has this same string, automatically set the start and end values for each region's key range based on its root key.",
                    .example = "group1",
                    .default_value = "no auto-map",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.auto_map_key_range_group = StringFromTop(ctx); },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<BuiltinLoop> {
    using Type = BuiltinLoop;

    enum class Field : u8 {
        Start,
        End,
        Crossfade,
        Mode,
        LockLoopPoints,
        LockMode,
        Count,
    };

    static constexpr char const* k_loop_mode_names[] = {"standard", "ping-pong", nullptr};
    static_assert(ArraySize(k_loop_mode_names) == ToInt(LoopMode::Count) + 1);

    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::Start:
                return {
                    .name = "start_frame",
                    .description_sentence =
                        "The start of the loop in frames. Inclusive. It can be negative meaning index the file from the end rather than the start.",
                    .example = "24",
                    .lua_type = LUA_TNUMBER,
                    .required = true,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.start_frame = NumberFromTop<s64>(ctx, info); },
                };
            case Field::End:
                return {
                    .name = "end_frame",
                    .description_sentence =
                        "The end of the loop in frames. Exclusive. It can be negative meaning index the file from the end rather than the start. 0 means the end of the file.",
                    .example = "6600",
                    .lua_type = LUA_TNUMBER,
                    .required = true,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.end_frame = NumberFromTop<s64>(ctx, info); },
                };
            case Field::Crossfade:
                return {
                    .name = "crossfade",
                    .description_sentence = "The number of frames to crossfade.",
                    .example = "100",
                    .lua_type = LUA_TNUMBER,
                    .required = true,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.crossfade_frames = NumberFromTop<u32>(ctx, info);
                        },
                };
            case Field::Mode:
                return {
                    .name = "mode",
                    .description_sentence = "The mode of the loop.",
                    .example = FromNullTerminated(k_loop_mode_names[ToInt(LoopMode::Standard)]),
                    .default_value = FromNullTerminated(k_loop_mode_names[ToInt(LoopMode::Standard)]),
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .enum_options = k_loop_mode_names,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.mode =
                                (LoopMode)luaL_checkoption(ctx.lua, -1, nullptr, k_loop_mode_names);
                        },
                };
            case Field::LockLoopPoints:
                return {
                    .name = "lock_loop_points",
                    .description_sentence =
                        "If true, the start, end and crossfade values cannot be overriden by a custom loop from Floe's GUI.",
                    .example = "false",
                    .lua_type = LUA_TBOOLEAN,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.lock_loop_points = lua_toboolean(ctx.lua, -1) != 0;
                        },
                };
            case Field::LockMode:
                return {
                    .name = "lock_mode",
                    .description_sentence =
                        "If true, the loop mode value cannot be overriden by a custom mode from Floe's GUI.",
                    .example = "false",
                    .lua_type = LUA_TBOOLEAN,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.lock_mode = lua_toboolean(ctx.lua, -1) != 0; },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<Region::Loop> {
    using Type = Region::Loop;

    enum class Field : u8 {
        BuiltinLoop,
        BuiltinLoopFromFile,
        LoopRequirement,
        Count,
    };

    static constexpr char const* k_loop_requirement_names[] = {"default",
                                                               "always-loop",
                                                               "never-loop",
                                                               nullptr};
    static constexpr char const* k_loop_requirement_descriptions[] = {
        "Default looping behaviour.",
        "This region will always loop - either using the built in loop, a user defined loop, or a default built-in loop.",
        "This region will never loop even if there is a user-defined loop. Set all regions of an instrument to this to entirely disable looping for the instrument.",
        nullptr,
    };
    static_assert(ArraySize(k_loop_requirement_names) == ToInt(LoopRequirement::Count) + 1);
    static_assert(ArraySize(k_loop_requirement_descriptions) == ToInt(LoopRequirement::Count) + 1);

    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::BuiltinLoop:
                return {
                    .name = "builtin_loop",
                    .description_sentence = "Define a built-in loop.",
                    .default_value = "no built-in loop",
                    .lua_type = LUA_TTABLE,
                    .subtype = InterpretedTypes::BuiltinLoop,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            BuiltinLoop loop;
                            InterpretTable(ctx, -1, loop);
                            FIELD_OBJ.builtin_loop = loop;
                        },
                };
            case Field::BuiltinLoopFromFile:
                return {
                    .name = "builtin_loop_from_file",
                    .description_sentence =
                        "If true, the built-in loop is read from the audio file, so you don't need to type the frame numbers. The file must be a WAV. The loop is the first one in its sampler (smpl) chunk, which is where many audio editors save loop points. It has no crossfade, and ping-pong loops stay ping-pong; backward loops are played as standard loops. The loop points and mode can be overridden from Floe's GUI. If the file has no loop, the region has no built-in loop. If the region has a trim, the loop must be inside it. Can't be used with builtin_loop.",
                    .example = "false",
                    .default_value = "false",
                    .lua_type = LUA_TBOOLEAN,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.builtin_loop_from_file = lua_toboolean(ctx.lua, -1) != 0;
                        },
                };
            case Field::LoopRequirement:
                return {
                    .name = "loop_requirement",
                    .description_sentence = "The requirement for this region to loop.",
                    .example = FromNullTerminated(k_loop_requirement_names[1]),
                    .default_value = FromNullTerminated(k_loop_requirement_names[0]),
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .enum_options = k_loop_requirement_names,
                    .enum_descriptions = k_loop_requirement_descriptions,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.loop_requirement = (LoopRequirement)
                                luaL_checkoption(ctx.lua, -1, nullptr, k_loop_requirement_names);
                        },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<Region> {
    using Type = Region;

    static constexpr char const* k_trigger_event_names[] = {"note-on", "note-off", "note-end", nullptr};
    static constexpr char const* k_trigger_event_descriptions[] = {
        "key is pressed down",
        "key is released - note-off regions are one-shots: they have no volume envelope, never loop, and play out entirely",
        "note stops being sustained: key release while the sustain pedal is up, or pedal release for keys no longer held - note-end regions are one-shots like note-off",
        nullptr};
    static_assert(ArraySize(k_trigger_event_names) == ToInt(TriggerEvent::Count) + 1);
    static_assert(ArraySize(k_trigger_event_descriptions) == ToInt(TriggerEvent::Count) + 1);

    enum class Field : u8 {
        Path,
        RootKey,
        TriggerCriteria,
        Loop,
        TimbreLayering,
        AudioProperties,
        Playback,
        Slices,
        LoopBeats,
        NativeBpm,
        Trim,
        Count,
    };

    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::Path:
                return {
                    .name = "path",
                    .description_sentence =
                        "A path to an audio file, relative to this current lua file. It can be FLAC, WAV, AIFF, MP3 or OGG (Vorbis).",
                    .example = "Samples/One-shots/Resonating String.flac",
                    .lua_type = LUA_TSTRING,
                    .required = true,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.path = PathFromTop(ctx); },
                };
            case Field::RootKey:
                return {
                    .name = "root_key",
                    .description_sentence =
                        "The pitch of the audio file as a number from 0 to 127 (a MIDI note number).",
                    .example = "60",
                    .lua_type = LUA_TNUMBER,
                    .required = true,
                    .range = {0, 127},
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.root_key = NumberFromTop<u8>(ctx, info); },
                };

            case Field::TriggerCriteria:
                return {
                    .name = "trigger_criteria",
                    .description_sentence = "How this region should be triggered.",
                    .default_value = "defaults",
                    .lua_type = LUA_TTABLE,
                    .subtype = InterpretedTypes::TriggerCriteria,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { InterpretTable(ctx, -1, FIELD_OBJ.trigger); },
                };
            case Field::Loop:
                return {
                    .name = "loop",
                    .description_sentence = "Loop configuration.",
                    .default_value = "defaults",
                    .lua_type = LUA_TTABLE,
                    .subtype = InterpretedTypes::RegionLoop,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            InterpretTable(ctx, -1, FIELD_OBJ.loop);
                            if (FIELD_OBJ.loop.builtin_loop && FIELD_OBJ.loop.builtin_loop_from_file)
                                luaL_error(ctx.lua,
                                           "use either 'builtin_loop' or 'builtin_loop_from_file', not both");
                        },
                };
            case Field::TimbreLayering:
                return {
                    .name = "timbre_layering",
                    .description_sentence = "Timbre layering configuration.",
                    .default_value = "no timbre layering",
                    .lua_type = LUA_TTABLE,
                    .subtype = InterpretedTypes::RegionTimbreLayering,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { InterpretTable(ctx, -1, FIELD_OBJ.timbre_layering); },
                };
            case Field::AudioProperties:
                return {
                    .name = "audio_properties",
                    .description_sentence = "Audio properties.",
                    .default_value = "defaults",
                    .lua_type = LUA_TTABLE,
                    .subtype = InterpretedTypes::RegionAudioProps,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto& props = FIELD_OBJ.audio_props;
                            InterpretTable(ctx, -1, props);
                            if (props.end_frame && *props.end_frame <= props.start_offset_frames)
                                luaL_error(ctx.lua,
                                           "'%s': end_frame must be greater than start_offset_frames",
                                           info.name.data);
                        },
                };
            case Field::Playback:
                return {
                    .name = "playback",
                    .description_sentence = "Playback configuration.",
                    .default_value = "defaults",
                    .lua_type = LUA_TTABLE,
                    .subtype = InterpretedTypes::RegionPlayback,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { InterpretTable(ctx, -1, FIELD_OBJ.playback); },
                };
            case Field::Slices:
                return {
                    .name = "slices",
                    .description_sentence =
                        "An array of slices that divide this region's audio into segments for tempo-synced playback. Each slice defines a start frame and a relative length. The system sums all length_proportion values to determine the total number of steps; each slice's proportion of the total determines its playback duration in the sequence.",
                    .example = "{}",
                    .default_value = "no slices",
                    .lua_type = LUA_TTABLE,
                    .required = false,
                    .is_array = LUA_TTABLE,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            lua_len(ctx.lua, -1);
                            auto const len = lua_tointeger(ctx.lua, -1);
                            lua_pop(ctx.lua, 1);
                            auto const slices =
                                ctx.result_arena.Alloc<Region::Slice>(CheckedCast<usize>(len));

                            for (lua_Integer i = 1; i <= len; i++) {
                                lua_rawgeti(ctx.lua, -1, i);
                                if (lua_type(ctx.lua, -1) != LUA_TTABLE)
                                    luaL_error(ctx.lua,
                                               "'%s' element %d: expected a table",
                                               info.name.data,
                                               (int)i);
                                Region::Slice slice {};
                                InterpretTable(ctx, -1, slice);
                                slices[(usize)i - 1] = slice;
                                lua_pop(ctx.lua, 1);
                            }

                            for (usize i = 1; i < slices.size; i++)
                                if (slices[i].start_frame <= slices[i - 1].start_frame)
                                    luaL_error(ctx.lua,
                                               "'%s': slices must be in ascending order of start_frame",
                                               info.name.data);

                            FIELD_OBJ.slices = slices;
                        },
                };
            case Field::LoopBeats:
                return {
                    .name = "loop_beats",
                    .description_sentence =
                        "The musical length of the loop in beats (e.g. 4 for a 1-bar loop in 4/4, 8 for 2 bars). Required when slices are set. Used by the arpeggiator's auto-rate to pick a tempo division that matches the loop's native timing.",
                    .example = "4",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .range = {1, 255},
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const val = luaL_checkinteger(ctx.lua, -1);
                            if (val < 1 || val > 255)
                                luaL_error(ctx.lua, "'%s' must be between 1 and 255", info.name.data);
                            FIELD_OBJ.loop_beats = (u8)val;
                        },
                };
            case Field::NativeBpm:
                return {
                    .name = "native_bpm",
                    .description_sentence =
                        "The BPM the loop was recorded at. Required when slices are set. Used by the arpeggiator's auto-rate together with loop_beats to compute each step's native duration.",
                    .example = "120",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .range = {1, 999},
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const val = luaL_checknumber(ctx.lua, -1);
                            if (val < 1.0 || val > 999.0)
                                luaL_error(ctx.lua, "'%s' must be between 1 and 999", info.name.data);
                            FIELD_OBJ.native_bpm = (f32)val;
                        },
                };
            case Field::Trim:
                return {
                    .name = "trim",
                    .description_sentence =
                        "Use only part of the audio file, as if it had been trimmed in an audio editor. Every other frame value in this region (start_offset_frames, loop points, slices, fades) is relative to the trimmed audio. Many regions can each use a different part of one long file.",
                    .default_value = "the whole file",
                    .lua_type = LUA_TTABLE,
                    .subtype = InterpretedTypes::RegionTrim,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            Region::Trim trim {};
                            InterpretTable(ctx, -1, trim);
                            if (trim.end_frame && *trim.end_frame <= trim.start_frame)
                                luaL_error(ctx.lua,
                                           "'%s': end_frame must be greater than start_frame",
                                           info.name.data);
                            FIELD_OBJ.trim = trim;
                        },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<FileAttribution> {
    using Type = FileAttribution;

    enum class Field : u8 {
        Title,
        LicenseName,
        LicenseUrl,
        AttributionText,
        AttributionUrl,
        Count,
    };

    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::Title:
                return {
                    .name = "title",
                    .description_sentence = "The title of the work.",
                    .example = "Bell Strike",
                    .lua_type = LUA_TSTRING,
                    .required = true,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.title = StringFromTop(ctx); },
                };
            case Field::LicenseName:
                return {
                    .name = "license_name",
                    .description_sentence = "Name of the license.",
                    .example = "CC-BY-4.0",
                    .lua_type = LUA_TSTRING,
                    .required = true,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.license_name = StringFromTop(ctx); },
                };
            case Field::LicenseUrl:
                return {
                    .name = "license_url",
                    .description_sentence = "URL to the license.",
                    .example = "https://creativecommons.org/licenses/by/4.0/",
                    .lua_type = LUA_TSTRING,
                    .required = true,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.license_url = StringFromTop(ctx); },
                };
            case Field::AttributionText:
                return {
                    .name = "attributed_to",
                    .description_sentence =
                        "The name/identification of the persons or entities to attribute the work to.",
                    .example = "John Doe",
                    .lua_type = LUA_TSTRING,
                    .required = true,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.attributed_to = StringFromTop(ctx); },
                };
            case Field::AttributionUrl:
                return {
                    .name = "attribution_url",
                    .description_sentence = "URL to the original work if possible.",
                    .example = "https://example.com",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.attribution_url = StringFromTop(ctx); },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<NamedKeyRange> {
    using Type = NamedKeyRange;

    enum class Field : u8 {
        Name,
        KeyRange,
        Count,
    };

    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::Name:
                return {
                    .name = "name",
                    .description_sentence = "The name of the key range.",
                    .example = "Extended Notes",
                    .lua_type = LUA_TSTRING,
                    .required = true,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.name = StringFromTop(ctx); },
                };
            case Field::KeyRange:
                return {
                    .name = "key_range",
                    .description_sentence =
                        "The range of the keyboard to give a name to. These should be MIDI note numbers, from 0 to 128. The start number is inclusive, the end is exclusive.",
                    .example = "{ 80, 128 }",
                    .lua_type = LUA_TTABLE,
                    .required = true,
                    .is_array = LUA_TNUMBER,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const vals = ListOfInts(ctx, 2, info);
                            if (vals[0] < 0 || vals[1] > 128 || vals[1] < 1 || vals[1] > 129)
                                luaL_error(
                                    ctx.lua,
                                    "'%s' should be in the range [0, 127] the first number and [1, 128] for the second",
                                    info.name.data);

                            if (vals[0] >= vals[1])
                                luaL_error(ctx.lua,
                                           "'%s' should have a start value less than the end value",
                                           info.name.data);

                            FIELD_OBJ.key_range = {
                                .start = (u8)vals[0],
                                .end = (u8)vals[1],
                            };
                        },
                };
            case Field::Count: break;
        }
        return {};
    }
};

static FolderNode* SetFolderNode(lua_State* lua,
                                 String folder_str,
                                 Library& library,
                                 FolderNodeAllocators const& allocators,
                                 ResourceType resource_type) {
    constexpr usize k_max_folder_length = 200;

    auto const given_str = folder_str;
    if (given_str.size > k_max_folder_length)
        luaL_error(lua, "Folder name must be less than %d characters long.", (int)k_max_folder_length);

    auto& root = library.root_folders[ToInt(resource_type)];

    auto folder = FindOrInsertFolderNode(&root, folder_str, k_max_folders, allocators);
    if (!folder)
        luaL_error(lua,
                   "%s: folders must not be more than %d folders deep.",
                   folder_str.data,
                   (int)k_max_folders);

    return folder;
}

template <>
struct TableFields<ImpulseResponse> {
    using Type = ImpulseResponse;

    enum class Field : u8 {
        Name,
        Id,
        Path,
        Folder,
        Tags,
        Description,
        AudioProperties,
        Count,
    };

    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::Name:
                return {
                    .name = "name",
                    .description_sentence = "The name of the IR.",
                    .example = "Cathedral",
                    .lua_type = LUA_TSTRING,
                    .required = true,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.name = StringFromTop(ctx);
                            if (FIELD_OBJ.name.size > k_max_ir_name_size)
                                luaL_error(ctx.lua,
                                           "IR name must be less than %d characters long.",
                                           (int)k_max_ir_name_size);
                        },
                };
            case Field::Id:
                return {
                    .name = "id",
                    .description_sentence =
                        "A unique identifier for the IR. If not specified, it will be the name of the IR. Either way, IR IDs must be unqiue within a library. It can be any text but it's recommended to use a human-readable identifier (similar to the name). IDs are how presets and settings refer to IRs.",
                    .example = "Cathedral",
                    .default_value = "same as name",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.id = StringFromTop(ctx);
                            if (FIELD_OBJ.id.size > k_max_ir_id_size)
                                luaL_error(ctx.lua,
                                           "IR ID must be less than %d characters long.",
                                           (int)k_max_ir_id_size);
                        },
                };
            case Field::Path:
                return {
                    .name = "path",
                    .description_sentence =
                        "File path to the impulse response file, relative to this script.",
                    .example = "irs/cathedral.flac",
                    .lua_type = LUA_TSTRING,
                    .required = true,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.path = PathFromTop(ctx); },
                };
            case Field::Folder:
                return {
                    .name = "folder",
                    .description_sentence =
                        "Specify a folder to group IRs under a common heading. It may contain slashes to represent a hierarchy. See https://floe.audio/develop/tags-and-folders.html for more information.",
                    .example = "Cathedrals",
                    .default_value = "no folders",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.folder = SetFolderNode(ctx.lua,
                                                             StringRefFromTop(ctx),
                                                             *ctx.library,
                                                             {
                                                                 .node_arena = &ctx.result_arena,
                                                                 .name_allocator =
                                                                     FolderNodeAllocators::NameAllocator {
                                                                         .path_pool = ctx.folders_path_pool,
                                                                         .path_pool_arena = ctx.result_arena,
                                                                     },
                                                             },
                                                             ResourceType::Ir);
                        },
                };
            case Field::Tags:
                return {
                    .name = "tags",
                    .description_sentence =
                        "An array of strings to denote properties of the IR. See https://floe.audio/develop/tags-and-folders.html for more information.",
                    .example = "{ \"acoustic\", \"cathedral\" }",
                    .default_value = "no tags",
                    .lua_type = LUA_TTABLE,
                    .required = false,
                    .is_array = LUA_TSTRING,
                    .set = [](SET_FIELD_VALUE_ARGS) { SetTagsFromStrings(ctx, info, FIELD_OBJ.tags); },
                };
            case Field::Description:
                return {
                    .name = "description",
                    .description_sentence =
                        "A description of the IR. Start with a capital letter an end with a period.",
                    .example = "Sine sweep in St. Paul's Cathedral.",
                    .default_value = "no description",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.description = StringFromTop(ctx); },
                };
            case Field::AudioProperties:
                return {
                    .name = "audio_properties",
                    .description_sentence = "Audio properties.",
                    .default_value = "defaults",
                    .lua_type = LUA_TTABLE,
                    .subtype = InterpretedTypes::ImpulseResponseAudioProps,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { InterpretTable(ctx, -1, FIELD_OBJ.audio_props); },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<Instrument> {
    using Type = Instrument;

    enum class Field : u8 {
        Name,
        Id,
        Folder,
        Description,
        Tags,
        WaveformFilepath,
        Count,
    };

    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::Name:
                return {
                    .name = "name",
                    .description_sentence = "The name of the instrument.",
                    .example = "Metal Fence Strike",
                    .lua_type = LUA_TSTRING,
                    .required = true,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.name = StringFromTop(ctx);
                            if (FIELD_OBJ.name.size > k_max_instrument_name_size)
                                luaL_error(ctx.lua,
                                           "Instrument name must be less than %d characters long.",
                                           (int)k_max_instrument_name_size);
                        },
                };
            case Field::Id:
                return {
                    .name = "id",
                    .description_sentence =
                        "A unique identifier for the instrument. If not specified, it will be the name of the instrument. Either way, IDs must be unqiue within a library. It can be any text but it's recommended to use a human-readable identifier (similar to the name). IDs are how presets and settings refer to instruments.",
                    .example = "Metal Fence Strike",
                    .default_value = "same as name",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.id = StringFromTop(ctx);
                            if (FIELD_OBJ.id.size > k_max_instrument_id_size)
                                luaL_error(ctx.lua,
                                           "Instrument ID must be less than %d characters long.",
                                           (int)k_max_instrument_id_size);
                        },
                };
            case Field::Folder:
                return {
                    .name = "folder",
                    .description_sentence =
                        "Specify a folder to group instruments under a common heading. It may contain slashes to represent a hierarchy. See https://floe.audio/develop/tags-and-folders.html for more information.",
                    .example = "Fences/Steel",
                    .default_value = "no folders",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.folder = SetFolderNode(ctx.lua,
                                                             StringRefFromTop(ctx),
                                                             *ctx.library,
                                                             {
                                                                 .node_arena = &ctx.result_arena,
                                                                 .name_allocator =
                                                                     FolderNodeAllocators::NameAllocator {
                                                                         .path_pool = ctx.folders_path_pool,
                                                                         .path_pool_arena = ctx.result_arena,
                                                                     },
                                                             },
                                                             ResourceType::Instrument);
                        },
                };
            case Field::Description:
                return {
                    .name = "description",
                    .description_sentence =
                        "A description of the instrument. Start with a capital letter an end with a period.",
                    .example = "Tonal pluck metallic pluck made from striking a steel fence.",
                    .default_value = "no description",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.description = StringFromTop(ctx); },
                };
            case Field::Tags:
                return {
                    .name = "tags",
                    .description_sentence =
                        "An array of strings to denote properties of the instrument. See https://floe.audio/develop/tags-and-folders.html for more information.",
                    .example =
                        "{ \"found sounds\", \"tonal percussion\", \"metal\", \"keys\", \"cold\", \"ambient\", \"IDM\", \"cinematic\" }",
                    .default_value = "no tags",
                    .lua_type = LUA_TTABLE,
                    .required = false,
                    .is_array = LUA_TSTRING,
                    .set = [](SET_FIELD_VALUE_ARGS) { SetTagsFromStrings(ctx, info, FIELD_OBJ.tags); },
                };
            case Field::WaveformFilepath:
                return {
                    .name = "waveform_audio_path",
                    .description_sentence =
                        "Path to an audio file relative to this script that should be used as the waveform on Floe's GUI.",
                    .example = "Samples/file1.flac",
                    .default_value = "first region path",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.audio_file_path_for_waveform = PathFromTop(ctx);
                        },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <>
struct TableFields<Library> {
    using Type = Library;

    enum class Field : u8 {
        Name,
        Tagline,
        LibraryUrl,
        Description,
        Author,
        Id,
        AuthorUrl,
        Revision,
        BackgroundImagePath,
        IconImagePath,
        ManualPath,
        BackgroundOverlay,
        Count,
    };

    static constexpr FieldInfo FieldInfo(Field f) {
        switch (f) {
            case Field::Name:
                return {
                    .name = "name",
                    .description_sentence =
                        "The name of the library. Keep it short and use tagline for more details.",
                    .example = "Iron Vibrations",
                    .lua_type = LUA_TSTRING,
                    .required = true,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.name = StringFromTop(ctx);
                            if (FIELD_OBJ.name.size > k_max_library_name_size)
                                luaL_error(ctx.lua,
                                           "Library name must be less than %d characters long.",
                                           (int)k_max_library_name_size);
                        },
                };
            case Field::Tagline:
                return {
                    .name = "tagline",
                    .description_sentence = "A few words to describe the library.",
                    .example = "Organic sounds from resonating metal objects",
                    .lua_type = LUA_TSTRING,
                    .required = true,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.tagline = StringFromTop(ctx); },
                };
            case Field::LibraryUrl:
                return {
                    .name = "library_url",
                    .description_sentence = "The URL for this Floe library.",
                    .example = "https://example.com/iron-vibrations",
                    .default_value = "no url",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.library_url = StringFromTop(ctx); },
                };
            case Field::Description:
                return {
                    .name = "description",
                    .description_sentence =
                        "A description of the library. You can be verbose and use newlines (\\n).",
                    .example =
                        "A collection of resonating metal objects sampled using a handheld stereo recorder.",
                    .default_value = "no description",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.description = StringFromTop(ctx); },
                };
            case Field::Author:
                return {
                    .name = "author",
                    .description_sentence =
                        "Who created this library. Keep it short, use the description for more details.",
                    .example = "Found-sound Labs",
                    .lua_type = LUA_TSTRING,
                    .required = true,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            FIELD_OBJ.author = StringFromTop(ctx);
                            if (FIELD_OBJ.author.size > k_max_library_author_size)
                                luaL_error(ctx.lua,
                                           "Library author must be less than %d characters long.",
                                           (int)k_max_library_author_size);
                        },
                };
            case Field::Id:
                return {
                    .name = "id",
                    .description_sentence =
                        "A unique identifier for this library. Specifying this field overrides the default ID of \"library-name - author\". It can be any text, its only meaning is to uniquely identify this library from others. However, in rare cases it may be shown on the UI so it should be human-readable and representative of the library. This field is useful if you want to change the name of the library: set this to the previous ID (otherwise the ID will change to \"new-library-name - author\") and bump the revision field.",
                    .example = "Iron Vibrations - Found-sound Labs",
                    .default_value = "\"library-name\" - \"author\"",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) {
                            auto const id_string = StringFromTop(ctx);
                            if (id_string.size > k_max_library_id_size)
                                luaL_error(ctx.lua,
                                           "Library ID must be less than %d characters long.",
                                           (int)k_max_library_id_size);
                            FIELD_OBJ.id_string = id_string;
                            FIELD_OBJ.id = HashLibraryIdString(id_string);
                        },
                };
            case Field::AuthorUrl:
                return {
                    .name = "author_url",
                    .description_sentence = "URL relating to the author or their work.",
                    .example = "https://example.com",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.author_url = StringFromTop(ctx); },
                };
            case Field::Revision:
                return {
                    .name = "revision",
                    .alias_name = "minor_version",
                    .description_sentence =
                        "The revision number of this library. Bump this whenever you publish a backwards-compatible update (additional content, fixes, tweaks); breaking changes are not allowed - you'd need to create a new library such as: \"Strings v2\". The legacy name `minor_version` is also accepted.",
                    .example = "1",
                    .default_value = "1",
                    .lua_type = LUA_TNUMBER,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.revision = NumberFromTop<u32>(ctx, info); },
                };
            case Field::BackgroundImagePath:
                return {
                    .name = "background_image_path",
                    .description_sentence =
                        "Path relative to this script for the background image. It should be a jpg or png. Look at Floe's 'Develop Libraries' docs for recommended specs.",
                    .example = "Images/background.jpg",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.background_image_path = PathFromTop(ctx); },
                };
            case Field::IconImagePath:
                return {
                    .name = "icon_image_path",
                    .description_sentence =
                        "Path relative to this script for the icon image. It should be a square jpg or png.",
                    .example = "Images/icon.png",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.icon_image_path = PathFromTop(ctx); },
                };
            case Field::ManualPath:
                return {
                    .name = "manual_path",
                    .description_sentence =
                        "Path relative to this script for the library's user manual. Floe lists it in its Help menu and opens it in the default app for its file type, so a PDF is recommended.",
                    .example = "Slow User Manual.pdf",
                    .lua_type = LUA_TSTRING,
                    .required = false,
                    .set = [](SET_FIELD_VALUE_ARGS) { FIELD_OBJ.manual_path = PathFromTop(ctx); },
                };
            case Field::BackgroundOverlay:
                return {
                    .name = "background_overlay",
                    .description_sentence =
                        "Controls the vignette and panel-tint drawn over the background image when this library is the active background.",
                    .default_value = "defaults",
                    .lua_type = LUA_TTABLE,
                    .subtype = InterpretedTypes::BackgroundOverlay,
                    .required = false,
                    .set =
                        [](SET_FIELD_VALUE_ARGS) { InterpretTable(ctx, -1, FIELD_OBJ.background_overlay); },
                };
            case Field::Count: break;
        }
        return {};
    }
};

template <typename Type>
static constexpr auto FieldInfos() {
    using Interpreter = TableFields<Type>;
    using Field = TableFields<Type>::Field;
    constexpr auto k_infos = []() {
        Array<FieldInfo, ToInt(Field::Count)> result;
        for (auto const i : ::Range(ToInt(Field::Count)))
            result[i] = Interpreter::FieldInfo((Field)i);
        return result;
    }();
    return k_infos;
}

template <typename Type>
static Span<FieldInfo const> FieldInfosSpan() {
    static constexpr auto k_fields = FieldInfos<Type>();
    return k_fields;
}

template <InterpretableType Type>
void InterpretTable(LuaState& ctx, int stack_index, Type& result) {
    if (stack_index == -1) stack_index = lua_gettop(ctx.lua);
    for (auto [index, f] : Enumerate(FieldInfos<Type>())) {
        auto type = lua_getfield(ctx.lua, stack_index, f.name.data);
        if (type == LUA_TNIL && f.alias_name.size) {
            lua_pop(ctx.lua, 1);
            type = lua_getfield(ctx.lua, stack_index, f.alias_name.data);
        }
        if (!f.required && type == LUA_TNIL) {
            lua_pop(ctx.lua, 1);
            continue;
        }

        if (type != f.lua_type)
            luaL_error(ctx.lua,
                       "bad argument '%s' (%s expected, got %s)",
                       f.name.data,
                       lua_typename(ctx.lua, f.lua_type),
                       lua_typename(ctx.lua, type));

        f.set(ctx, &result, f);

        lua_pop(ctx.lua, 1);
    }
}

// We only add a few standard libraries at the moment because some libraries aren't useful for creating sample
// library configurations and give too much power to the lua (os.execute, etc.).
static constexpr luaL_Reg k_lua_standard_libs[] = {
    {LUA_GNAME, luaopen_base},
    {LUA_TABLIBNAME, luaopen_table},
    {LUA_STRLIBNAME, luaopen_string},
    {LUA_MATHLIBNAME, luaopen_math},
    {LUA_UTF8LIBNAME, luaopen_utf8},
};

static ErrorCodeOr<Reader> CreateLuaFileReader(Library const& library, LibraryPath path) {
    ArenaStartingFixed<2000> arena {Malloc::Instance()};
    auto const dir = ({
        auto d = path::Directory(library.path);
        if (!d) return ErrorCode {FilesystemError::PathDoesNotExist};
        ASSERT(path::IsAbsolute(*d));
        *d;
    });
    return Reader::FromFile(path::Join(arena, Array {dir, path.str}));
}

static int NewLibrary(lua_State* lua) {
    auto& ctx = **(LuaState**)lua_getextraspace(lua);

    lua_settop(lua, 1);
    luaL_checktype(lua, 1, LUA_TTABLE);

    auto ptr = ctx.result_arena.NewUninitialised<LightUserDataWrapper<Library>>();
    ptr->type = UserdataTypes::Library;
    PLACEMENT_NEW(&ptr->obj)
    Library {
        .path = ctx.result_arena.Clone(ctx.filepath),
        .create_file_reader = CreateLuaFileReader,
        .file_format_specifics = LuaSpecifics {},
    };
    lua_pushlightuserdata(ctx.lua, ptr);
    InterpretTable<Library>(ctx, 1, ptr->obj);

    ctx.library = &ptr->obj;

    detail::InitialiseRootFolders(ptr->obj, ctx.result_arena);

    return 1;
}

static int NewInstrument(lua_State* lua) {
    auto& ctx = **(LuaState**)lua_getextraspace(lua);

    lua_settop(lua, 2);
    auto library = LuaCheckUserdata<Library>(lua, 1, UserdataTypes::Library);
    luaL_checktype(lua, 2, LUA_TTABLE);

    auto ptr = ctx.result_arena.NewUninitialised<LightUserDataWrapper<Instrument>>();
    ptr->type = UserdataTypes::Instrument;
    PLACEMENT_NEW(&ptr->obj)
    Instrument {
        .library = *library,
    };
    lua_pushlightuserdata(ctx.lua, ptr);
    auto& inst = ptr->obj;
    InterpretTable<Instrument>(ctx, 2, inst);

    if (!inst.id.size) inst.id = inst.name;

    if (!library->insts_by_id.InsertGrowIfNeeded(ctx.result_arena, inst.id, &inst)) {
        auto const name = FormatInline<k_max_instrument_id_size + 1>("{}\0", inst.id);
        luaL_error(
            lua,
            "Instrument IDs must be unique within a library: %s was found twice. If you didn't specify the 'id' field, the instrument name is used as the ID. Resolve this by changing/setting the ID, or changing the name.",
            name.data.data);
    }

    return 1;
}

static int SetAttributionRequirement(lua_State* lua) {
    auto& ctx = **(LuaState**)lua_getextraspace(lua);

    // function takes 2 args, first is the path to a file, second is a table of config
    luaL_checktype(lua, 1, LUA_TSTRING);
    luaL_checktype(lua, 2, LUA_TTABLE);

    LibraryPath path = {ctx.result_arena.Clone(LuaString(lua, 1))};
    FileAttribution info {};
    InterpretTable<FileAttribution>(ctx, 2, info);
    ctx.files_requiring_attribution.Insert(path, info);

    return 0;
}

static int SetRequiredFloeVersion(lua_State* lua) {
    // function takes 1 arg, a semver string
    luaL_checktype(lua, 1, LUA_TSTRING);

    auto const semver_str = LuaString(lua, 1);
    auto const version = TRY_OPT_OR(ParseVersionString(semver_str), {
        return luaL_error(lua,
                          "Invalid version string: %s. It should be in the format 'major.minor.patch' "
                          "where major, minor and patch are integers.",
                          semver_str.data);
    });

    if (version > k_floe_version) {
        return luaL_error(lua,
                          "This library requires Floe version %s or higher, but the current version is %s.",
                          semver_str.data,
                          FLOE_VERSION_STRING);
    }

    return 0;
}

static int AddIr(lua_State* lua) {
    auto& ctx = **(LuaState**)lua_getextraspace(lua);

    lua_settop(lua, 2);
    auto library = LuaCheckUserdata<Library>(lua, 1, UserdataTypes::Library);
    luaL_checktype(lua, 2, LUA_TTABLE);

    auto ptr = ctx.result_arena.NewUninitialised<LightUserDataWrapper<ImpulseResponse>>();
    ptr->type = UserdataTypes::Ir;
    PLACEMENT_NEW(&ptr->obj)
    ImpulseResponse {
        .library = *library,
    };
    lua_pushlightuserdata(ctx.lua, ptr);
    auto& ir = ptr->obj;
    InterpretTable<ImpulseResponse>(ctx, 2, ir);

    if (!ir.id.size) ir.id = ir.name;

    if (!library->irs_by_id.InsertGrowIfNeeded(ctx.result_arena, ir.id, &ir)) {
        auto const name = FormatInline<k_max_ir_id_size + 1>("{}\0", ir.id);
        luaL_error(
            lua,
            "IR IDs must be unique: %s is found twice. If the 'id' field is not specified, the IR name is used as the ID. Resolve this by changing/setting the ID, or changing the name.",
            name.data.data);
    }

    return 0;
}

static int AddRegion(lua_State* lua) {
    auto& ctx = **(LuaState**)lua_getextraspace(lua);

    lua_settop(lua, 2);
    auto instrument = LuaCheckUserdata<Instrument>(lua, 1, UserdataTypes::Instrument);
    luaL_checktype(lua, 2, LUA_TTABLE);

    auto& region = ctx.pending_regions.Append(ctx.pending_items_arena, {.instrument = instrument})->item;

    InterpretTable(ctx, 2, region);

    if (instrument->audio_file_path_for_waveform.str.size == 0)
        instrument->audio_file_path_for_waveform = region.path;

    return 0;
}

static int AddNamedKeyRange(lua_State* lua) {
    auto& ctx = **(LuaState**)lua_getextraspace(lua);

    // This function takes 2 args, first is the instrument, second is a table of config
    lua_settop(lua, 2);
    auto instrument = LuaCheckUserdata<Instrument>(lua, 1, UserdataTypes::Instrument);
    luaL_checktype(lua, 2, LUA_TTABLE);

    auto& named_key_range =
        ctx.pending_named_key_ranges.Append(ctx.pending_items_arena, {.instrument = instrument})->item;

    InterpretTable(ctx, 2, named_key_range);

    return 0;
}

template <Integral T>
static int MidiRangeToNewRange(lua_State* lua) {
    // This function takes 1 arg, a table of 2 MIDI velocities
    luaL_checktype(lua, 1, LUA_TTABLE);
    if (lua_rawlen(lua, 1) != 2)
        return luaL_error(lua, "MIDI velocity range conversion expects a table with exactly 2 elements");
    lua_rawgeti(lua, 1, 1);
    auto const start = luaL_checkinteger(lua, -1);
    lua_pop(lua, 1);
    lua_rawgeti(lua, 1, 2);
    auto const end = luaL_checkinteger(lua, -1);
    lua_pop(lua, 1);
    if (start < 0 || start > 127 || end < 0 || end > 127)
        return luaL_error(lua, "MIDI velocity range conversion expects values from 0 to 127");
    if (start > end)
        return luaL_error(
            lua,
            "MIDI velocity range conversion expects the start to be less than or equal to the end");

    auto const new_range = detail::MapMidiVelocityRangeToNewRange<T>((s8)start, (s8)end);
    if (new_range.start >= new_range.end)
        return luaL_error(lua,
                          "MIDI velocity range { %d, %d } is too narrow to convert%s",
                          (int)start,
                          (int)end,
                          Same<T, u8> ? ", use midi_range_to_thousand_range instead" : "");
    // Returns a table with 2 elements: start and end
    lua_newtable(lua);
    lua_pushinteger(lua, new_range.start);
    lua_rawseti(lua, -2, 1);
    lua_pushinteger(lua, new_range.end);
    lua_rawseti(lua, -2, 2);
    return 1; // Return the new table
}

static VoidOrError<Error> TryRunLuaCode(LuaState& ctx, int r) {
    if (r == LUA_OK) return k_success;
    switch (r) {
        case LUA_ERRRUN: {
            if (ctx.start_time.SecondsFromNow() > ctx.options.max_seconds_allowed) {
                return ErrorAndNotify(ctx,
                                      LuaErrorCode::Timeout,
                                      "the lua script must complete within {} seconds",
                                      ctx.options.max_seconds_allowed);
            }

            if (!lua_isstring(ctx.lua, -1))
                return ErrorAndNotify(ctx, LuaErrorCode::Runtime, "\nUnknown error");

            // Because we are running from a string rather than file (we read the file into memory),
            // the chunkname is in a confusing format. We replace it will the actual filename.
            auto const filename = path::Filename(ctx.filepath);
            auto const chunk_msg = Format(ctx.lua_arena, "[string \"{}\"]", filename);
            auto const lua_error = FormatStringReplace(
                ctx.lua_arena,
                LuaString(ctx.lua, -1),
                ArrayT<StringReplacement>({{.find = chunk_msg, .replacement = filename}}));

            return ErrorAndNotify(ctx, LuaErrorCode::Runtime, "\n{}", lua_error);
        }
        case LUA_ERRMEM: {
            return Error {LuaErrorCode::Memory, {}};
        }
        case LUA_ERRERR:
            LogError(ModuleName::SampleLibrary, "error while running the Lua error handler function");
            return Error {LuaErrorCode::Unexpected, {}};
    }
    return Error {LuaErrorCode::Unexpected, {}};
}

static int ErrorHandler(lua_State* lua) {
    char const* message = nullptr;
    if (lua_isstring(lua, -1)) message = lua_tostring(lua, -1);
    luaL_traceback(lua, lua, message, 1);
    return 1;
}

static const struct luaL_Reg k_floe_lib[] = {
    {"new_library", NewLibrary},
    {"new_instrument", NewInstrument},
    {"add_region", AddRegion},
    {"add_named_key_range", AddNamedKeyRange},
    {"add_ir", AddIr},
    {"set_attribution_requirement", SetAttributionRequirement},
    {"set_required_floe_version", SetRequiredFloeVersion},
    {"midi_range_to_hundred_range", MidiRangeToNewRange<u8>},
    {"midi_range_to_thousand_range", MidiRangeToNewRange<u16>},
    {nullptr, nullptr},
};

// Lua doesn't check that precompiled chunks are well-formed, so we only ever accept source code.
constexpr char const* k_lua_text_chunks_only = "t";

static int FloeDoFile(lua_State* lua) {
    auto& ctx = **(LuaState**)lua_getextraspace(lua);

    char const* filename_c_str = luaL_checkstring(lua, 1);
    String const filename = FromNullTerminated(filename_c_str);

    if (path::IsAbsolute(filename)) return luaL_error(lua, "Floe's dofile does not support absolute paths");

    if (StartsWithSpan(filename, "../"_s))
        return luaL_error(lua, "Floe's dofile only supports paths relative to the library folder");

    auto const full_path = path::Join(ctx.lua_arena, Array {path::Directory(ctx.filepath).Value(), filename});

    auto const file_data = TRY_OR(ReadEntireFile(full_path, ctx.lua_arena), {
        return luaL_error(lua,
                          "Error reading file %s: %s",
                          NullTerminated(full_path, ctx.lua_arena),
                          Format(ctx.lua_arena, "{u}\0", error).data);
    });

    auto result =
        luaL_loadbufferx(lua, file_data.data, file_data.size, filename_c_str, k_lua_text_chunks_only);
    if (result != LUA_OK) return lua_error(lua);

    lua_call(lua, 0, LUA_MULTRET);

    return lua_gettop(lua) - 1;
}

static int FloeLoadFile(lua_State* lua) {
    return luaL_error(lua, "Floe's loadfile is not supported. Use dofile instead.");
}

static int LuaPrint(lua_State* lua) {
    auto& ctx = **(LuaState**)lua_getextraspace(lua);
    auto const nargs = lua_gettop(lua);

    auto const write_to = [&](Writer& writer) {
        for (auto const i : ::Range(1, nargs + 1)) {
            usize len = 0;
            auto const s = luaL_tolstring(lua, i, &len);
            if (i > 1) auto _ = writer.WriteChar('\t');
            if (s) auto _ = writer.WriteChars({s, len});
            lua_pop(lua, 1);
        }
        auto _ = writer.WriteChar('\n');
    };

    if (ctx.options.print_capture) {
        write_to(*ctx.options.print_capture);
    } else if (GetLogLevel() <= LogLevel::Info) {
        auto& mutex = StdStreamMutex(StdStream::Out);
        mutex.Lock();
        DEFER { mutex.Unlock(); };
        Array<u8, Kb(4)> buffer;
        auto writer = StdWriter(StdStream::Out, buffer);
        write_to(writer);
        writer.FlushOrDiscard();
    }
    lua_settop(lua, 0);
    return 0;
}

static void ReplaceBaseFunctions(lua_State* L) {
    lua_register(L, "dofile", FloeDoFile);
    lua_register(L, "loadfile", FloeLoadFile);

    static constexpr luaL_Reg k_print_lib[] = {
        {"print", LuaPrint},
        {nullptr, nullptr},
    };
    lua_getglobal(L, "_G");
    luaL_setfuncs(L, k_print_lib, 0);
    lua_pop(L, 1);
}

constexpr char const* k_floe_lua_helpers = R"aaa(
local original_load = load
load = function(chunk, chunkname, _, ...)
    return original_load(chunk, chunkname, "t", ...)
end

floe.extend_table = function(base_table, t)
    if not t then
        t = {}
    end

    for key, value in pairs(base_table) do
        if type(value) == "table" then
            -- Recursively handle sub-tables
            t[key] = floe.extend_table(value, t[key])
        else
            -- If key doesn't exist in t, copy from base_table
            if t[key] == nil then
                t[key] = value
            end
        end
    end

    return t
end
)aaa";

constexpr String k_example_extend_table_usage = R"aaa(
local group1 = {
    trigger_criteria = {
        trigger_event = "note-on",
        velocity_range = { 0, 100 },
        auto_map_key_range_group = "group1",
        feather_overlapping_velocity_regions = false,
    },
}

floe.add_region(instrument, floe.extend_table(group1, {
    path = "One-shots/Resonating String 2.flac",
    root_key = 65,
}))

floe.add_region(instrument, floe.extend_table(group1, {
    path = "One-shots/Resonating String 3.flac",
    root_key = 68,
}))
)aaa";

static VoidOrError<Error> OpenFloeLuaLibrary(LuaState& ctx) {
    // NOLINTNEXTLINE(readability-math-missing-parentheses)
    luaL_newlib(ctx.lua, k_floe_lib); // puts functions into an table on the top of the stack
    lua_setglobal(ctx.lua, "floe"); // pops top stack value and assigns it to global name

    TRY(TryRunLuaCode(ctx, luaL_dostring(ctx.lua, k_floe_lua_helpers)));

    return k_success;
}

ErrorCodeOr<u64> LuaHash(String floe_lua_path, Reader& reader) {
    reader.pos = 0;
    Arena scratch_arena {PageAllocator::Instance()};

    auto const hash_state = XXH64_createState();
    ASSERT(hash_state);
    DEFER { XXH64_freeState(hash_state); };

    ASSERT(XXH64_reset(hash_state, 0) != XXH_ERROR);

    if (auto const dir = path::Directory(floe_lua_path)) {
        auto it = TRY(dir_iterator::RecursiveCreate(scratch_arena,
                                                    *dir,
                                                    {
                                                        .wildcard = "*.lua",
                                                        .get_file_size = false,
                                                        .skip_dot_files = true,
                                                    }));
        DEFER { dir_iterator::Destroy(it); };

        while (auto const entry = TRY(dir_iterator::Next(it, scratch_arena))) {
            if (entry->type != FileType::File) continue;

            auto const file_data =
                TRY(ReadEntireFile(dir_iterator::FullPath(it, *entry, scratch_arena), scratch_arena));
            ASSERT(XXH64_update(hash_state, file_data.data, file_data.size) != XXH_ERROR);
        }
    }

    return XXH64_digest(hash_state);
}

static LoopMode LoopModeForWavLoop(WavFileLoop::Type type) {
    switch (type) {
        case WavFileLoop::Type::Forward: return LoopMode::Standard;
        case WavFileLoop::Type::PingPong: return LoopMode::PingPong;
        case WavFileLoop::Type::Backward: return LoopMode::Standard; // We have no backward-only mode.
    }
    PanicIfReached();
}

static ValueOrError<BuiltinLoop, String>
BuiltinLoopFromWavLoop(WavFileLoop const& loop, u64 num_file_frames, Optional<Region::Trim> trim) {
    // A loop of a single frame isn't a sound, it's most likely an editor's way of saying there's no loop.
    if (loop.end_frame <= loop.start_frame + 1)
        return "the loop in the file is empty or ends before it starts"_s;
    if (loop.end_frame > num_file_frames) return "the loop in the file goes past the end of the audio"_s;

    u64 first_used_frame = 0;
    if (trim) {
        first_used_frame = trim->start_frame;
        if (loop.start_frame < first_used_frame ||
            loop.end_frame > (trim->end_frame ? (u64)*trim->end_frame : num_file_frames))
            return "the loop in the file isn't inside the region's trim"_s;
    }
    return BuiltinLoop {
        .start_frame = (s64)(loop.start_frame - first_used_frame),
        .end_frame = (s64)(loop.end_frame - first_used_frame),
        .mode = LoopModeForWavLoop(loop.type),
    };
}

static VoidOrError<String>
ReadBuiltinLoopsFromFiles(Library const& library, Arena& result_arena, Arena& scratch_arena) {
    HashTable<String, WavFileLoopInfo> info_by_path {}; // Regions often share a file.

    for (auto const [_, inst, _] : library.insts_by_id) {
        for (auto& region : inst->regions) {
            if (!region.loop.builtin_loop_from_file) continue;

            auto const error_message = [&](String message) -> String {
                return Format(result_arena,
                              "Instrument '{}': {} has builtin_loop_from_file, but {}",
                              inst->name,
                              path::Filename(region.path.str),
                              message);
            };

            if (AudioFileFormatFromPath(region.path.str) != AudioFileFormat::Wav)
                return error_message("only WAV files are supported");

            auto info = info_by_path.Find(region.path.str);
            if (!info) {
                // A missing or unreadable file only matters to the instruments that use it. They report it
                // when they're loaded.
                auto reader = TRY_OR(library.create_file_reader(library, region.path), continue);
                auto const read_info = ReadWavFileLoopInfo(reader);
                if (read_info.HasError()) {
                    if (read_info.Error().category != &audio_file_error_category) continue;
                    return error_message(Format(scratch_arena, "{}", read_info.Error()));
                }
                info =
                    &info_by_path.FindOrInsertGrowIfNeeded(scratch_arena, region.path.str, read_info.Value())
                         .element.data;
            }

            if (!info->first_loop) continue;
            auto const loop = BuiltinLoopFromWavLoop(*info->first_loop, info->num_frames, region.trim);
            if (auto const e = loop.TryGet<String>()) return error_message(*e);
            region.loop.builtin_loop = loop.Get<BuiltinLoop>();
        }
    }
    return k_success;
}

LibraryPtrOrError
ReadLua(Reader& reader, String lua_filepath, Arena& result_arena, Arena& scratch_arena, Options options) {
    auto const lua_source_code = ({
        auto o = reader.ReadOrFetchAll(scratch_arena);
        if (o.HasError()) return Error {o.Error(), {}};
        o.Value();
    });

    ASSERT(path::IsAbsolute(lua_filepath));
    LuaState ctx {
        .result_arena = result_arena,
        .lua_arena = scratch_arena,
        .initial_lua_arena_size = scratch_arena.TotalUsed(),
        .options = options,
        .start_time = TimePoint::Now(),
        .filepath = lua_filepath,
    };

    static constexpr void* (*k_arena_alloc_fuction)(void*, void*, size_t, size_t) =
        [](void* user_data, void* ptr, size_t original_size, size_t new_size) -> void* {
        auto& ctx = *(LuaState*)user_data;
        if (new_size == 0) {
            if (ptr) {
                ASSERT(original_size != 0);
                ctx.lua_allocator.Free(ctx.lua_arena, ptr, original_size);
            }
            return nullptr;
        }

        if ((ctx.lua_arena.TotalUsed() - ctx.initial_lua_arena_size) > ctx.options.max_memory_allowed)
            return nullptr;

        // NOTE: When ptr is NULL, original_size encodes the kind of object that Lua is allocating.
        // original_size is any of LUA_TSTRING, LUA_TTABLE, LUA_TFUNCTION, LUA_TUSERDATA, or LUA_TTHREAD
        // when (and only when) Lua is creating a new object of that type. When original_size is some
        // other value, Lua is allocating memory for something else.
        if (ptr == nullptr) return ctx.lua_allocator.Allocate(ctx.lua_arena, new_size);

        return ctx.lua_allocator.Reallocate(ctx.lua_arena, ptr, original_size, new_size);
    };

    // We don't need a lua_close() because we use lua in a very short-lived environment and we do our memory
    // allocation into an arena. The docs say that lua_close will: "close all active to-be-closed variables in
    // the main thread, release all objects in the given Lua state (calling the corresponding
    // garbage-collection metamethods, if any), and frees all dynamic memory used by this state."
    ctx.lua = lua_newstate(k_arena_alloc_fuction, &ctx);
    if (!ctx.lua) return ErrorAndNotify(ctx, LuaErrorCode::Memory, "There's a bug. Please report this.");

    struct OutOfMemory {};
    lua_atpanic(ctx.lua, [](lua_State*) {
        throw OutOfMemory(); // IMPORTANT: the lua library must be compiled in C++ mode
        return 0;
    });

    try {
        static_assert(LUA_EXTRASPACE >= sizeof(void*));
        *(LuaState**)lua_getextraspace(ctx.lua) = &ctx;

        lua_sethook(
            ctx.lua,
            [](lua_State* lua, lua_Debug*) {
                auto const& ctx = **(LuaState**)lua_getextraspace(lua);
                ASSERT(ctx.start_time < TimePoint::Now());
                if (ctx.start_time.SecondsFromNow() > ctx.options.max_seconds_allowed)
                    luaL_error(lua, "timeout");
            },
            LUA_MASKCOUNT,
            50);

        for (auto& lib : k_lua_standard_libs) {
            luaL_requiref(ctx.lua, lib.name, lib.func, 1);
            lua_pop(ctx.lua, 1);
        }
        ReplaceBaseFunctions(ctx.lua);
        TRY(OpenFloeLuaLibrary(ctx));

        // Set up the traceback function as the error handler
        lua_pushcfunction(ctx.lua, ErrorHandler);
        int const traceback_index = lua_gettop(ctx.lua);

        if (auto const r = luaL_loadbufferx(ctx.lua,
                                            (char const*)lua_source_code.data,
                                            lua_source_code.size,
                                            NullTerminated(path::Filename(lua_filepath), scratch_arena),
                                            k_lua_text_chunks_only);
            r != LUA_OK) {
            switch (r) {
                case LUA_ERRSYNTAX: {
                    // The top of the stack will contain the error message
                    if (lua_isstring(ctx.lua, -1))
                        return ErrorAndNotify(ctx, LuaErrorCode::Syntax, "{}", LuaString(ctx.lua, -1));
                    return ErrorAndNotify(ctx, LuaErrorCode::Syntax, "unknown error");
                }
                case LUA_ERRMEM: return Error {LuaErrorCode::Memory, {}};
            }

            LogError(ModuleName::SampleLibrary, "unknown error from lua_load: {}", r);
            return Error {LuaErrorCode::Unexpected, {}};
        }

        if (!lua_isfunction(ctx.lua, -1)) {
            LogError(ModuleName::SampleLibrary, "we're expecting the Lua file to be a function");
            return Error {LuaErrorCode::Unexpected, {}};
        }

        TRY(TryRunLuaCode(ctx, lua_pcall(ctx.lua, 0, LUA_MULTRET, traceback_index)));

        Library* library {};
        if (lua_gettop(ctx.lua)) library = LuaUserdataOrNull<Library>(ctx.lua, -1, UserdataTypes::Library);
        if (!library) return ErrorAndNotify(ctx, LuaErrorCode::Runtime, "lua script didn't return a library");

        MovePendingItemsToInstruments(ctx.pending_regions, &Instrument::regions, ctx.result_arena);
        MovePendingItemsToInstruments(ctx.pending_named_key_ranges,
                                      &Instrument::named_key_ranges,
                                      ctx.result_arena);

        for (auto const [key, inst_ptr, _] : library->insts_by_id) {
            auto& inst = *inst_ptr;
            struct RegionRef {
                Region* data;
                RegionRef* next;
            };
            HashTable<String, RegionRef*> auto_map_groups {};

            for (auto& region : inst.regions) {
                if (!region.trigger.auto_map_key_range_group) continue;

                auto new_ref = scratch_arena.New<RegionRef>(RegionRef {.data = &region});
                if (auto const e =
                        auto_map_groups.FindOrInsertGrowIfNeeded(scratch_arena,
                                                                 *region.trigger.auto_map_key_range_group,
                                                                 new_ref);
                    !e.inserted) {
                    SinglyLinkedListPrepend(e.element.data, new_ref);
                }
            }

            for (auto const [_, regions, _] : auto_map_groups) {
                SinglyLinkedListSort(
                    regions,
                    SinglyLinkedListLast(regions),
                    [](Region const* a, Region const* b) { return a->root_key < b->root_key; });

                auto const map_sample = [](Region& region, u8 prev_end_before, u8 next_root) {
                    region.trigger.key_range.start = prev_end_before;
                    auto const this_root = region.root_key;
                    region.trigger.key_range.end = this_root + ((next_root - this_root) / 2) + 1;
                    if (next_root == 128) region.trigger.key_range.end = 128;
                };

                RegionRef* previous {};
                for (auto ref = regions; ref != nullptr; ref = ref->next) {
                    map_sample(*ref->data,
                               previous ? previous->data->trigger.key_range.end : 0,
                               ref->next ? ref->next->data->root_key : 128);
                    previous = ref;
                }
            };
        }

        for (auto [key, inst_ptr, _] : library->insts_by_id) {
            auto const& inst = *inst_ptr;
            if (inst.regions.size == 0)
                return ErrorAndNotify(ctx, LuaErrorCode::Runtime, "Instrument {} has no regions", inst.name);
        }

        library->num_regions = 0;
        for (auto [key, inst_ptr, _] : library->insts_by_id) {
            auto const& inst = *inst_ptr;
            library->num_regions += inst.regions.size;
        }

        {
            auto audio_paths = Set<String>::Create(scratch_arena, library->num_regions);
            for (auto [key, inst_ptr, _] : library->insts_by_id) {
                auto const& inst = *inst_ptr;
                for (auto& region : inst.regions)
                    audio_paths.InsertWithoutGrowing(region.path.str);
            }
            library->num_instrument_samples = (u32)audio_paths.size;
        }

        library->files_requiring_attribution = ctx.files_requiring_attribution.ToOwnedTable();

        if (auto const o = ReadBuiltinLoopsFromFiles(*library, ctx.result_arena, scratch_arena); o.HasError())
            return ErrorAndNotify(ctx, LuaErrorCode::Runtime, "{}", o.Error());

        if (auto const o = detail::PostReadBookkeeping(*library, ctx.result_arena, scratch_arena);
            o.HasError()) {
            return ErrorAndNotify(ctx, LuaErrorCode::Runtime, "{}", o.Error());
        }

        return library;
    } catch (OutOfMemory const& e) {
        return Error {LuaErrorCode::Memory, {}};
    }
}

static LibraryPtrOrError ReadLua(String lua_code,
                                 String lua_filepath,
                                 Arena& result_arena,
                                 Arena& scratch_arena,
                                 Options options = {}) {
    auto reader = Reader::FromMemory(lua_code);
    return ReadLua(reader, lua_filepath, result_arena, scratch_arena, options);
}

static ErrorCodeOr<void>
WordWrap(String string, Writer& writer, u32 width, Optional<String> line_prefix = {}) {
    if (!width) return k_success;

    usize col = 0;
    if (line_prefix) {
        col = line_prefix->size;
        TRY(writer.WriteChars(*line_prefix));
    }

    for (usize i = 0; i < string.size;) {
        auto next_white_space =
            FindIf(string, [](char c) { return IsWhitespace(c); }, i).ValueOr(string.size);

        auto const word = string.SubSpan(i, next_white_space - i);
        if ((col + word.size) > width) {
            if (col != 0) {
                TRY(writer.WriteChar('\n'));
                if (line_prefix) TRY(writer.WriteChars(*line_prefix));
            }
            col = line_prefix.ValueOr({}).size;
        }
        TRY(writer.WriteChars(word));
        i += word.size;
        col += word.size;
        while (i < string.size && IsWhitespace(string[i])) {
            if (string[i] == '\n') {
                if (col != 0) {
                    TRY(writer.WriteChar('\n'));
                    if (line_prefix) TRY(writer.WriteChars(*line_prefix));
                }
                col = line_prefix.ValueOr({}).size;
            } else {
                TRY(writer.WriteChar(string[i]));
                ++col;
            }
            ++i;
        }
    }
    TRY(writer.WriteChar('\n'));
    return k_success;
}

struct LuaCodePrinter {
    enum PrintModeFlags : u8 {
        PrintModeFlagsDocumentedExample = 1,
        PrintModeFlagsPlaceholderFieldValue = 2,
        PrintModeFlagsPlaceholderFieldKey = 4,
    };

    struct FieldIndex {
        InterpretedTypes type;
        usize index;
    };

    struct PrintMode {
        u32 mode_flags;
        FieldIndex placeholder_field_index;
    };

    struct Function {
        String name;
        BoundedArray<FieldInfo, 3> args;
        Optional<FieldInfo> return_type;
        String description;
    };

    static Span<Function const> Functions() {
        static auto funcs = ArrayT<Function>({
            {
                .name = "new_library",
                .args = ArrayT<FieldInfo>({
                    {
                        .name = "config",
                        .subtype = InterpretedTypes::Library,
                    },
                }),
                .return_type =
                    FieldInfo {
                        .name = "library",
                        .example = "library",
                        .lua_type = LUA_TLIGHTUSERDATA,
                    },
                .description = "Creates a new library. You should only create one library in your script. "
                               "Return the library at the end of your script.",
            },
            {
                .name = "new_instrument",
                .args = ArrayT<FieldInfo>({
                    {
                        .name = "library",
                        .example = "library",
                        .lua_type = LUA_TLIGHTUSERDATA,
                    },
                    {
                        .name = "config",
                        .subtype = InterpretedTypes::Instrument,
                    },
                }),
                .return_type =
                    FieldInfo {
                        .name = "instrument",
                        .example = "instrument",
                        .lua_type = LUA_TLIGHTUSERDATA,
                    },
                .description = "Creates a new instrument on the library. You can call this multiple times "
                               "to create multiple instruments.",
            },
            {
                .name = "add_region",
                .args = ArrayT<FieldInfo>({
                    {
                        .name = "instrument",
                        .example = "instrument",
                        .lua_type = LUA_TLIGHTUSERDATA,
                    },
                    {
                        .name = "config",
                        .subtype = InterpretedTypes::Region,
                    },
                }),
                .description = "Adds a region to an instrument. You can call this multiple times to create "
                               "multiple regions. Each instrument must have one or more regions.",
            },
            {
                .name = "add_ir",
                .args = ArrayT<FieldInfo>({
                    {
                        .name = "library",
                        .example = "library",
                        .lua_type = LUA_TLIGHTUSERDATA,
                    },
                    {
                        .name = "config",
                        .subtype = InterpretedTypes::ImpulseResponse,
                    },
                }),
                .description = "Adds a reverb impulse response to the library. You can call this multiple "
                               "times to create multiple impulse responses.",
            },
            {
                .name = "set_attribution_requirement",
                .args = ArrayT<FieldInfo>({
                    {
                        .name = "file_path",
                        .example = "\"Samples/bell.flac\"",
                        .lua_type = LUA_TSTRING,
                    },
                    {
                        .name = "config",
                        .subtype = InterpretedTypes::FileAttribution,
                    },
                }),
                .description = "Sets the attribution information for a particular file or folder. "
                               "If the path is a folder, the attribution requirement will be applied to "
                               "all audio files in that folder and its subfolders. You can also point "
                               "it at the library's background_image_path to credit the cover image — "
                               "when set, a subtle credit line appears on the Perform page.",
            },
            {
                .name = "add_named_key_range",
                .args = ArrayT<FieldInfo>({
                    {
                        .name = "instrument",
                        .example = "instrument",
                        .lua_type = LUA_TLIGHTUSERDATA,
                    },
                    {
                        .name = "config",
                        .subtype = InterpretedTypes::NamedKeyRange,
                    },
                }),
                .description =
                    "Gives a name to a key range of this instrument. For example, with a multi-sampled keyboard instrument, you might mark the ranges beyond the natural range of the real instrument as \"Extended\" ranges. You can call this multiple times to create multiple named key ranges. Alternatively, if the instrument contains multiple sounds, you can name each sound: \"Kick\", \"Snare\", etc. Don't overlap ranges.",
            },
            {
                .name = "set_required_floe_version",
                .args = ArrayT<FieldInfo>({
                    {
                        .name = "version_string",
                        .example = "\"" FLOE_VERSION_STRING "\"",
                        .lua_type = LUA_TSTRING,
                    },
                }),
                .description = "Sets the required Floe version for this library. If the current Floe version "
                               "is lower than the required version, an error will be raised.",
            },
            {
                .name = "extend_table",
                .args = ArrayT<FieldInfo>({
                    {
                        .name = "base_table",
                        .example = "{ foo = \"\" }",
                        .lua_type = LUA_TTABLE,
                    },
                    {
                        .name = "t",
                        .example = "{}",
                        .lua_type = LUA_TTABLE,
                    },
                }),
                .return_type =
                    FieldInfo {
                        .name = "extended_table",
                        .example = "{ foo = \"\" }",
                        .lua_type = LUA_TTABLE,
                    },
                .description =
                    "Extends a table with another table, including all sub-tables. The base table "
                    "is not modified. The extension table is modified and returned with all keys "
                    "from both tables. If a key exists in both, the extension table value is used.",
            },
            {
                .name = "midi_range_to_hundred_range",
                .args = ArrayT<FieldInfo>({
                    {
                        .name = "midi_range",
                        .example = "{ 0, 127 }",
                        .lua_type = LUA_TTABLE,
                    },
                }),
                .return_type =
                    FieldInfo {
                        .name = "hundred_range",
                        .example = "{ 0, 100 }",
                        .lua_type = LUA_TTABLE,
                    },
                .description =
                    "Converts a MIDI velocity range (where the end value is inclusive) to Floe's 0-100 range (where the end value is exclusive, A.K.A, one-past the last). Takes a table with two integers for start and end. Returns the same format but remapped. 0-100 can't represent every single MIDI velocity, so narrow ranges may error; use midi_range_to_thousand_range for those.",
            },
            {
                .name = "midi_range_to_thousand_range",
                .args = ArrayT<FieldInfo>({
                    {
                        .name = "midi_range",
                        .example = "{ 0, 127 }",
                        .lua_type = LUA_TTABLE,
                    },
                }),
                .return_type =
                    FieldInfo {
                        .name = "thousand_range",
                        .example = "{ 0, 1000 }",
                        .lua_type = LUA_TTABLE,
                    },
                .description =
                    "Converts a MIDI velocity range (where the end value is inclusive) to Floe's 0-1000 range "
                    "(where the end value is exclusive, A.K.A, one-past the last). Takes a table with two "
                    "integers for start and end, for example { 64, 64 } for velocity 64 only. Returns the "
                    "same format but remapped.",
            },

        });
        return funcs;
    }

    LuaCodePrinter() {
        // We use a loop and switch so we get compile-time errors if we forget to add a new InterpretedType.
        for (auto const i : ::Range(ToInt(InterpretedTypes::Count))) {
            switch ((InterpretedTypes)i) {
                case InterpretedTypes::Library: struct_fields[i] = FieldInfosSpan<Library>(); break;
                case InterpretedTypes::Instrument: struct_fields[i] = FieldInfosSpan<Instrument>(); break;
                case InterpretedTypes::ImpulseResponse:
                    struct_fields[i] = FieldInfosSpan<ImpulseResponse>();
                    break;
                case InterpretedTypes::ImpulseResponseAudioProps:
                    struct_fields[i] = FieldInfosSpan<ImpulseResponse::AudioProperties>();
                    break;
                case InterpretedTypes::BuiltinLoop: struct_fields[i] = FieldInfosSpan<BuiltinLoop>(); break;
                case InterpretedTypes::RegionLoop: struct_fields[i] = FieldInfosSpan<Region::Loop>(); break;
                case InterpretedTypes::RegionAudioProps:
                    struct_fields[i] = FieldInfosSpan<Region::AudioProperties>();
                    break;
                case InterpretedTypes::RegionPlayback:
                    struct_fields[i] = FieldInfosSpan<Region::Playback>();
                    break;
                case InterpretedTypes::RegionSlice: struct_fields[i] = FieldInfosSpan<Region::Slice>(); break;
                case InterpretedTypes::RegionTrim: struct_fields[i] = FieldInfosSpan<Region::Trim>(); break;
                case InterpretedTypes::RegionTimbreLayering:
                    struct_fields[i] = FieldInfosSpan<Region::TimbreLayering>();
                    break;
                case InterpretedTypes::TriggerCriteria:
                    struct_fields[i] = FieldInfosSpan<Region::TriggerCriteria>();
                    break;
                case InterpretedTypes::Region: struct_fields[i] = FieldInfosSpan<Region>(); break;
                case InterpretedTypes::FileAttribution:
                    struct_fields[i] = FieldInfosSpan<FileAttribution>();
                    break;
                case InterpretedTypes::NamedKeyRange:
                    struct_fields[i] = FieldInfosSpan<NamedKeyRange>();
                    break;
                case InterpretedTypes::BackgroundOverlay:
                    struct_fields[i] = FieldInfosSpan<Library::BackgroundOverlay>();
                    break;
                case InterpretedTypes::BackgroundOverlayVignette:
                    struct_fields[i] = FieldInfosSpan<Library::BackgroundOverlay::Vignette>();
                    break;
                case InterpretedTypes::BackgroundOverlayPanelTint:
                    struct_fields[i] = FieldInfosSpan<Library::BackgroundOverlay::PanelTint>();
                    break;
                case InterpretedTypes::Count: break;
            }
        }
    }

    static ErrorCodeOr<void> WriteCustomType(InterpretedTypes type, Writer& writer) {
        TRY(writer.WriteChars("Floe"));
        TRY(writer.WriteChars(EnumToString(type)));
        TRY(writer.WriteChars("Config"));
        return k_success;
    }

    static String LuaTypeName(int t) {
        switch (t) {
            case LUA_TNIL: return "nil";
            case LUA_TNUMBER: return "number";
            case LUA_TSTRING: return "string";
            case LUA_TBOOLEAN: return "boolean";
            case LUA_TTABLE: return "table";
            case LUA_TFUNCTION: return "function";
            case LUA_TUSERDATA: return "userdata";
            case LUA_TLIGHTUSERDATA: return "lightuserdata";
            case LUA_TTHREAD: return "thread";
        }
        PanicIfReached();
        return "";
    }

    static ErrorCodeOr<void> WriteFieldType(FieldInfo const& field, Writer& writer) {
        if (field.subtype) {
            TRY(WriteCustomType(*field.subtype, writer));
        } else if (field.is_array) {
            TRY(writer.WriteChars(LuaTypeName(*field.is_array)));
            TRY(writer.WriteChars("[]"));
        } else if (field.enum_options.size) {
            auto const count = ({
                usize c = 0;
                for (auto const& o : field.enum_options)
                    if (o != nullptr) ++c;
                c;
            });
            for (auto const [option_index, o] : Enumerate(field.enum_options)) {
                if (o == nullptr) continue;
                TRY(FormatToWriter(writer, "\"{}\"", o));
                if (option_index != (count - 1)) TRY(writer.WriteChar('|'));
            }
        } else {
            TRY(writer.WriteChars(LuaTypeName(field.lua_type)));
        }
        return k_success;
    }

    ErrorCodeOr<void> PrintDefinitions(Writer& writer) {
        TRY(writer.WriteChars("---@meta FloeAPI\n\n"));

        // Write the class definition for all InterpretedTypes. We need to define the classes that are used in
        // other class definitions first.
        Bitset<ToInt(InterpretedTypes::Count)> printed_types {};
        usize iterations = 0;
        while (!printed_types.AllValuesSet()) {
            for (auto const type : EnumIterator<InterpretedTypes>()) {
                if (printed_types.Get(ToInt(type))) continue;

                auto const& fields = struct_fields[ToInt(type)];

                bool skip = false;
                for (auto const& field : fields) {
                    if (field.subtype) {
                        if (!printed_types.Get(ToInt(*field.subtype))) {
                            // We haven't printed the dependency yet, so we skip this field for now.
                            skip = true;
                            break;
                        }
                    }
                }

                if (skip) continue;

                TRY(writer.WriteChars("---@class "));
                TRY(WriteCustomType(type, writer));
                TRY(writer.WriteChars("\n"));
                for (auto const& field : fields) {
                    TRY(writer.WriteChars("---@field "));
                    TRY(writer.WriteChars(field.name));
                    if (!field.required) TRY(writer.WriteChars("?"));
                    TRY(writer.WriteChars(" "));
                    TRY(WriteFieldType(field, writer));
                    if (field.description_sentence.size) {
                        TRY(writer.WriteChars(" "));
                        for (auto c : field.description_sentence) {
                            if (c == '\n') c = ' ';
                            TRY(writer.WriteChar(c));
                        }
                    }
                    TRY(writer.WriteChars("\n"));
                }
                TRY(writer.WriteChars("\n"));

                printed_types.Set(ToInt(type));
            }
            ++iterations;

            ASSERT(iterations < 100, "we don't yet handle complex dependencies");
        }

        // Write the floe table definition
        TRY(writer.WriteChars("---@class floe\n"));
        TRY(writer.WriteChars("floe = {}\n\n"));

        for (auto const& func : Functions()) {
            // print description
            if (func.description.size) TRY(PrintWordwrappedComment(writer, func.description, 0));

            // params
            for (auto const& arg : func.args) {
                TRY(FormatToWriter(writer, "---@param {} ", arg.name));
                TRY(WriteFieldType(arg, writer));
                TRY(writer.WriteChars("\n"));
            }

            // return
            if (func.return_type) {
                TRY(writer.WriteChars("---@return "));
                TRY(WriteFieldType(*func.return_type, writer));
                TRY(writer.WriteChars(" "));
                TRY(writer.WriteChars(func.return_type->name));
                TRY(writer.WriteChars("\n"));
            }

            // function def
            TRY(writer.WriteChars("function floe."));
            TRY(writer.WriteChars(func.name));
            TRY(writer.WriteChars("("));
            for (auto const [arg_index, arg] : Enumerate(func.args)) {
                TRY(writer.WriteChars(arg.name));
                if (arg_index != func.args.size - 1) TRY(writer.WriteChars(", "));
            }
            TRY(writer.WriteChars(") end\n\n"));
        }

        TRY(writer.WriteChars("_G.floe = floe\n"));

        return k_success;
    }

    static ErrorCodeOr<void> PrintIndent(Writer& writer, u32 indent) {
        String const spaces = "                                                    ";
        TRY(writer.WriteChars(spaces.SubSpan(0, indent * k_indent_spaces)));
        return k_success;
    }

    static ErrorCodeOr<void> PrintWordwrappedComment(Writer& writer, String str, u32 indent) {
        Array<char, 100> line_prefix_storage;
        FixedWriter line_prefix {line_prefix_storage};
        line_prefix.AppendCharRepeated(' ', indent * k_indent_spaces);
        line_prefix.Append("-- "_s);
        TRY(WordWrap(str, writer, k_word_wrap_width, line_prefix.WrittenString()));
        return k_success;
    }

    ErrorCodeOr<void>
    PrintField(Writer& writer, FieldIndex field, String prefix, PrintMode mode, u32 indent) {
        auto const& f = struct_fields[ToInt(field.type)][field.index];

        u32 const mode_flags = ({
            u32 flags = mode.mode_flags;
            if (!(mode.placeholder_field_index.type == field.type &&
                  mode.placeholder_field_index.index == field.index)) {
                // if the given field doesn't match the placeholder then unset the placeholder bits
                flags &= (u32)~PrintModeFlagsPlaceholderFieldKey;
                flags &= (u32)~PrintModeFlagsPlaceholderFieldValue;
            }
            flags;
        });

        if (mode_flags & PrintModeFlagsDocumentedExample) {
            Array<char, 4000> comment_storage;
            FixedWriter comment {comment_storage};
            f.AppendDescription(comment, true);
            TRY(PrintWordwrappedComment(writer, comment.WrittenString(), indent));
        }

        TRY(PrintIndent(writer, indent));

        if (!(mode_flags & PrintModeFlagsPlaceholderFieldKey &&
              mode_flags & PrintModeFlagsPlaceholderFieldValue)) {
            if (!(mode_flags & PrintModeFlagsPlaceholderFieldKey)) {
                TRY(writer.WriteChars(prefix));
                TRY(writer.WriteChars(f.name));
            } else {
                TRY(writer.WriteChars(k_placeholder));
            }

            TRY(writer.WriteChars(" = "));

            if (!(mode_flags & PrintModeFlagsPlaceholderFieldValue))
                if (f.lua_type == LUA_TSTRING)
                    TRY(FormatToWriter(writer, "\"{}\"", f.example));
                else
                    TRY(writer.WriteChars(f.example));
            else
                TRY(writer.WriteChars(k_placeholder));
        } else {
            TRY(writer.WriteChars(k_placeholder));
        }

        bool const ends_with_placeholder = mode_flags & PrintModeFlagsPlaceholderFieldValue;
        if (ends_with_placeholder || f.lua_type != LUA_TTABLE || f.example.size) {
            if (indent != 0) TRY(writer.WriteChar(','));
            TRY(writer.WriteChars("\n"));
        }
        return k_success;
    }

    ErrorCodeOr<void> PrintStruct(Writer& writer, InterpretedTypes type, PrintMode mode, u32 indent) {
        auto const fields = struct_fields[ToInt(type)];
        for (auto [index, f] : Enumerate(fields)) {
            TRY(PrintField(writer, {type, index}, "", mode, indent));

            if (f.subtype.HasValue()) {
                TRY(writer.WriteChars("{\n"));

                if (f.is_array) {
                    ++indent;
                    TRY(PrintIndent(writer, indent));
                    TRY(writer.WriteChars("{\n"));
                }

                ++indent;
                TRY(PrintStruct(writer, f.subtype.Value(), mode, indent));
                --indent;

                if (f.is_array) {
                    TRY(PrintIndent(writer, indent));
                    TRY(writer.WriteChars("},\n"));
                    --indent;
                }

                TRY(PrintIndent(writer, indent));
                if (type == InterpretedTypes::Library)
                    TRY(writer.WriteChars("}\n"));
                else
                    TRY(writer.WriteChars("},\n"));
            }

            if (index != fields.size - 1 && (mode.mode_flags & PrintModeFlagsDocumentedExample))
                TRY(writer.WriteChar('\n'));
        }
        return k_success;
    }

    ErrorCodeOr<void> PrintWholeLua(Writer& writer, PrintMode mode) {
        auto begin_function = [&](String name) -> ErrorCodeOr<void> {
            if (mode.mode_flags & PrintModeFlagsDocumentedExample)
                TRY(FormatToWriter(writer, "-- SECTION: {}\n", name));
            return k_success;
        };
        auto end_function = [&](String name) -> ErrorCodeOr<void> {
            if (mode.mode_flags & PrintModeFlagsDocumentedExample)
                TRY(FormatToWriter(writer, "-- SECTION_END: {}\n", name));
            TRY(writer.WriteChars("\n"));
            return k_success;
        };

        for (auto const& f : Functions()) {
            TRY(begin_function(f.name));

            if (mode.mode_flags & PrintModeFlagsDocumentedExample)
                TRY(PrintWordwrappedComment(writer, f.description, 0));

            if (f.name == "extend_table") {
                if (mode.mode_flags & PrintModeFlagsDocumentedExample) {
                    TRY(begin_function(f.name));
                    TRY(writer.WriteChars(k_example_extend_table_usage));
                    TRY(end_function(f.name));
                    continue;
                }
            }

            if (f.return_type) TRY(FormatToWriter(writer, "local {} = ", f.return_type->name));

            TRY(FormatToWriter(writer, "floe.{}(", f.name));

            for (auto const [arg_index, arg] : Enumerate(f.args)) {
                if (arg.subtype) {
                    TRY(writer.WriteChars("{\n"));
                    TRY(PrintStruct(writer, *arg.subtype, mode, 1));
                    TRY(writer.WriteChars("}"));
                } else {
                    TRY(writer.WriteChars(arg.example));
                }

                if (arg_index != f.args.size - 1) TRY(writer.WriteChars(", "));
            }

            TRY(writer.WriteChars(")\n"));
            TRY(end_function(f.name));
        }

        TRY(writer.WriteChars("return library\n"));

        return k_success;
    }

    static constexpr String k_placeholder = "<PLACEHOLDER>";
    static constexpr u32 k_indent_spaces = 4;
    static constexpr u32 k_word_wrap_width = 82;
    Array<Span<FieldInfo const>, ToInt(InterpretedTypes::Count)> struct_fields;
};

ErrorCodeOr<void> WriteDocumentedLuaExample(Writer& writer, bool include_comments) {
    LuaCodePrinter printer;
    TRY(printer.PrintWholeLua(
        writer,
        {
            .mode_flags = include_comments ? LuaCodePrinter::PrintModeFlagsDocumentedExample : 0u,
        }));
    return k_success;
}

String LuaDefinitionsFilepath(Arena& arena) {
    return FloeKnownDirectory(arena, FloeKnownDirectoryType::State, "floe_api.lua"_s, {.create = true});
}

ErrorCodeOr<void> WriteLuaLspDefintionsFile(Arena& scratch) {
    auto const path = LuaDefinitionsFilepath(scratch);
    auto file = TRY(OpenFile(path, FileMode::Write()));
    Array<u8, Kb(4)> buffer;
    auto writer = file.Writer(buffer);
    DEFER { writer.DiscardBuffered(); };
    TRY(WriteLuaLspDefintionsFile(writer));
    return writer.Flush();
}

ErrorCodeOr<void> WriteLuaLspDefintionsFile(Writer& writer) {
    LuaCodePrinter printer;
    TRY(printer.PrintDefinitions(writer));
    return k_success;
}

void ForEachReferencedFile(Library const& lib, FunctionRef<void(LibraryPath)> callback) {
    if (lib.background_image_path) callback(*lib.background_image_path);
    if (lib.icon_image_path) callback(*lib.icon_image_path);
    if (lib.manual_path) callback(*lib.manual_path);

    for (auto [key, inst_ptr, _] : lib.insts_by_id)
        for (auto& region : (*inst_ptr).regions)
            callback(region.path);

    for (auto [key, ir_ptr, _] : lib.irs_by_id)
        callback((*ir_ptr).path);
}

bool CheckAllReferencedFilesExist(Library const& lib, Writer& error_writer) {
    bool success = true;
    ForEachReferencedFile(lib, [&](LibraryPath path) {
        auto outcome = lib.create_file_reader(lib, path);
        if (outcome.HasError()) {
            auto _ = FormatToWriter(error_writer, "Error: file in Lua \"{}\": {}.\n", path, outcome.Error());
            success = false;
        }
    });
    return success;
}

TEST_CASE(TestWordWrap) {
    AllocatingWriter wrapped {tester.scratch_arena};
    MUST(WordWrap(
        "This is a very long sentence that will be split into multiple lines, with any luck at least.",
        wrapped.writer,
        30));
    tester.log.Debug("{}", wrapped.WrittenString());
    return k_success;
}

TEST_CASE(TestPrintDefinitions) {
    AllocatingWriter definitions {tester.scratch_arena};
    MUST(WriteLuaLspDefintionsFile(definitions.writer));
    return k_success;
}

TEST_CASE(TestDocumentedExampleIsValid) {
    auto& scratch_arena = tester.scratch_arena;
    Arena result_arena {PageAllocator::Instance()};
    AllocatingWriter lua {scratch_arena};

    LuaCodePrinter printer;
    MUST(printer.PrintWholeLua(lua.writer, {.mode_flags = LuaCodePrinter::PrintModeFlagsDocumentedExample}));
    tester.log.Debug("{}", lua.WrittenString());
    auto o = ReadLua(lua.WrittenString(), FAKE_ABSOLUTE_PATH_PREFIX "doc.lua", result_arena, scratch_arena);
    if (auto err = o.TryGet<Error>()) tester.log.Error("Error: {}, {}", err->code, err->message);
    CHECK(o.Is<Library*>());

    return k_success;
}

TEST_CASE(TestIncorrectParameters) {
    auto& arena = tester.scratch_arena;
    LuaCodePrinter printer;

    auto check_error = [&](String lua) {
        Arena result_arena {PageAllocator::Instance()};
        auto o = ReadLua(lua, FAKE_ABSOLUTE_PATH_PREFIX "test.lua", result_arena, arena);
        CHECK(o.Is<Error>());
        if (o.Is<Error>()) {
            auto const err = o.Get<Error>();
            tester.log.Debug("Success: this error was expected: {}, {}", err.code, err.message);
            CHECK(o.Get<Error>().code == LuaErrorCode::Runtime);
        } else
            tester.log.Error("Error: not expecting this code to succeed: {}", lua);
    };

    SUBCASE("all arguments are functions") {
        for (auto const type : ::Range(ToInt(InterpretedTypes::Count))) {
            for (auto const field_index : ::Range(printer.struct_fields[type].size)) {
                auto arena_pos = arena.TotalUsed();
                DEFER { arena.RewindTo(arena_pos); };

                AllocatingWriter printed {arena};
                MUST(printer.PrintWholeLua(
                    printed.writer,
                    {
                        .mode_flags = LuaCodePrinter::PrintModeFlagsPlaceholderFieldValue,
                        .placeholder_field_index = {(InterpretedTypes)type, field_index},
                    }));
                if (!ContainsSpan(printed.WrittenString(), "<PLACEHOLDER>"_s)) continue;
                auto const lua = FormatStringReplace(arena,
                                                     printed.WrittenString(),
                                                     ArrayT<StringReplacement>({
                                                         {"<PLACEHOLDER>", "function() end"},
                                                     }));
                check_error(lua);
            }
        }
    }

    SUBCASE("out of range") {
        for (auto field : ArrayT<LuaCodePrinter::FieldIndex>({
                 {InterpretedTypes::TriggerCriteria,
                  ToInt(TableFields<Region::TriggerCriteria>::Field::KeyRange)},
                 {InterpretedTypes::TriggerCriteria,
                  ToInt(TableFields<Region::TriggerCriteria>::Field::VelocityRange)},
                 {InterpretedTypes::RegionTimbreLayering,
                  ToInt(TableFields<Region::TimbreLayering>::Field::LayerRange)},
                 {InterpretedTypes::RegionTimbreLayering,
                  ToInt(TableFields<Region::TimbreLayering>::Field::LayerRange2)},
             })) {
            AllocatingWriter printed {arena};
            MUST(printer.PrintWholeLua(printed.writer,
                                       {
                                           .mode_flags = LuaCodePrinter::PrintModeFlagsPlaceholderFieldValue,
                                           .placeholder_field_index = field,
                                       }));
            auto const lua = FormatStringReplace(arena,
                                                 printed.WrittenString(),
                                                 ArrayT<StringReplacement>({
                                                     {"<PLACEHOLDER>", "{9000, -1000}"},
                                                 }));
            check_error(lua);
        }

        for (auto const value : ArrayT<String>({"1.5", "-1.5"})) {
            AllocatingWriter printed {arena};
            MUST(printer.PrintWholeLua(
                printed.writer,
                {
                    .mode_flags = LuaCodePrinter::PrintModeFlagsPlaceholderFieldValue,
                    .placeholder_field_index = {InterpretedTypes::RegionAudioProps,
                                                ToInt(TableFields<Region::AudioProperties>::Field::Pan)},
                }));
            auto const lua = FormatStringReplace(arena,
                                                 printed.WrittenString(),
                                                 ArrayT<StringReplacement>({
                                                     {"<PLACEHOLDER>", value},
                                                 }));
            check_error(lua);
        }
    }

    return k_success;
}

TEST_CASE(TestAutoMapKeyRange) {
    auto& arena = tester.scratch_arena;
    Arena result_arena {PageAllocator::Instance()};

    auto create_lua = [&](Span<int> root_notes) {
        String const lua_pattern = R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        local group = {
            trigger_criteria = { auto_map_key_range_group = "group1" },
        }
        <REGION_DEFS>
        return library)aaa";

        String const region_def_pattern = R"aaa(
        floe.add_region(instrument, floe.extend_table(group, {
            path = "f",
            root_key = <ROOT_KEY>,
        })))aaa";

        AllocatingWriter region_defs {arena};
        for (auto root : root_notes) {
            region_defs.Append(FormatStringReplace(arena,
                                                   region_def_pattern,
                                                   ArrayT<StringReplacement>({
                                                       {"<ROOT_KEY>", IntToString(root)},
                                                   })));
        }

        return FormatStringReplace(arena,
                                   lua_pattern,
                                   ArrayT<StringReplacement>({
                                       {"<REGION_DEFS>", region_defs.WrittenString()},
                                   }));
    };

    SUBCASE("2 files") {
        auto r =
            ReadLua(create_lua(Array {10, 30}), FAKE_ABSOLUTE_PATH_PREFIX "test.lua", result_arena, arena);
        if (auto err = r.TryGet<Error>()) tester.log.Error("Error: {}, {}", err->code, err->message);
        REQUIRE(!r.Is<Error>());

        auto library = r.Get<Library*>();
        REQUIRE(library->insts_by_id.size);
        auto const& inst = *(*library->insts_by_id.begin()).value;
        REQUIRE(inst.regions.size == 2);

        CHECK_EQ(inst.regions[0].root_key, 10);
        CHECK_EQ(inst.regions[0].trigger.key_range.start, 0);
        CHECK_EQ(inst.regions[0].trigger.key_range.end, 21);

        CHECK_EQ(inst.regions[1].root_key, 30);
        CHECK_EQ(inst.regions[1].trigger.key_range.start, 21);
        CHECK_EQ(inst.regions[1].trigger.key_range.end, 128);
    }

    SUBCASE("1 file") {
        auto r = ReadLua(create_lua(Array {60}), FAKE_ABSOLUTE_PATH_PREFIX "test.lua", result_arena, arena);
        if (auto err = r.TryGet<Error>()) tester.log.Error("Error: {}, {}", err->code, err->message);
        REQUIRE(!r.Is<Error>());

        auto library = r.Get<Library*>();
        REQUIRE(library->insts_by_id.size);
        auto const& inst = *(*library->insts_by_id.begin()).value;
        REQUIRE(inst.regions.size == 1);

        CHECK_EQ(inst.regions[0].trigger.key_range.start, 0);
        CHECK_EQ(inst.regions[0].trigger.key_range.end, 128);
    }

    return k_success;
}

TEST_CASE(TestBasicFile) {
    auto& arena = tester.scratch_arena;
    Arena result_arena {PageAllocator::Instance()};
    auto r = ReadLua(R"aaa(
    local library = floe.new_library({
        name = "Lib",
        tagline = "tagline",
        author = "Sam",
        background_image_path = "images/background.jpg",
        icon_image_path = "image/icon.png",
        manual_path = "docs/manual.pdf",
    })
    local instrument = floe.new_instrument(library, {
        name = "Inst1",
        tags = {"acoustic"},
        folder = "Folders/Sub",
    })
    local instrument2 = floe.new_instrument(library, {
        name = "Inst2",
        tags = {"acoustic", "warm"},
    })
    local proto = {
        trigger_criteria = { auto_map_key_range_group = "group1" },
    }
    floe.add_region(instrument, floe.extend_table(proto, {
        path = "foo/file.flac",   -- path relative to this file
        root_key = 10,            -- MIDI note number
        loop = { 
            builtin_loop = {
                start_frame = 3000, 
                end_frame = 9000, 
                crossfade = 2, 
                mode = 'standard',
            },
        },
        trigger_criteria = {
            velocity_range = floe.midi_range_to_hundred_range({ 0, 127 }),
        },
    }))
    floe.add_region(instrument2, floe.extend_table(proto, {
        path = "foo/file.flac",
        root_key = 10,
        trigger_criteria = { trigger_event = "note-end" },
    }))
    floe.add_ir(library, {
        name = "IR1",
        path = "bar/bar.flac",
    })
    return library
    )aaa",
                     FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                     result_arena,
                     arena);
    if (auto err = r.TryGet<Error>()) tester.log.Error("Error: {}, {}", err->code, err->message);
    REQUIRE(!r.Is<Error>());

    auto& lib = *r.Get<Library*>();
    CHECK_EQ(lib.name, "Lib"_s);
    CHECK_EQ(lib.tagline, "tagline"_s);
    CHECK_EQ(lib.author, "Sam"_s);
    CHECK_EQ(lib.revision, 1u);
    REQUIRE(lib.manual_path);
    CHECK_EQ(*lib.manual_path, "docs/manual.pdf"_s);
    {
        auto const manual = ManualFilesystemPath(lib, arena);
        REQUIRE(manual);
        CHECK(path::IsAbsolute(*manual));
        CHECK(EndsWithSpan(*manual, IS_WINDOWS ? "docs\\manual.pdf"_s : "docs/manual.pdf"_s));
    }

    REQUIRE(lib.insts_by_id.size);

    {
        auto inst2_ptr = lib.insts_by_id.Find("Inst2");
        REQUIRE(inst2_ptr);
        auto inst2 = *inst2_ptr;
        CHECK_EQ(inst2->name, "Inst2"_s);
        REQUIRE(inst2->tags.NumSet() == 2);
        CHECK(inst2->tags.Get(ToInt(TagType::Acoustic)));
        CHECK(inst2->tags.Get(ToInt(TagType::Warm)));
        REQUIRE(inst2->regions.size == 1);
        CHECK(inst2->regions[0].trigger.trigger_event == TriggerEvent::NoteEnd);
    }

    {
        auto inst1_ptr = lib.insts_by_id.Find("Inst1");
        REQUIRE(inst1_ptr);
        auto inst1 = *inst1_ptr;
        CHECK_EQ(inst1->name, "Inst1"_s);
        REQUIRE(inst1->folder);
        CHECK_EQ(inst1->folder->name, "Sub"_s);
        REQUIRE(inst1->folder->parent);
        CHECK_EQ(inst1->folder->parent->name, "Folders"_s);
        REQUIRE(inst1->tags.NumSet() == 1);
        CHECK(inst1->tags.Get(ToInt(TagType::Acoustic)));

        CHECK_EQ(inst1->audio_file_path_for_waveform, "foo/file.flac"_s);

        REQUIRE(inst1->regions.size == 1);
        auto const& region = inst1->regions[0];
        CHECK_EQ(region.trigger.auto_map_key_range_group, "group1"_s);
        auto& file = region;
        CHECK_EQ(file.path, "foo/file.flac"_s);
        CHECK_EQ(file.root_key, 10);
        REQUIRE(file.loop.builtin_loop);
        auto loop = file.loop.builtin_loop.Value();
        CHECK_EQ(loop.start_frame, 3000u);
        CHECK_EQ(loop.end_frame, 9000u);
        CHECK_EQ(loop.crossfade_frames, 2u);
    }

    {
        auto ir = lib.irs_by_id.Find("IR1");
        REQUIRE(ir);
        CHECK_EQ((*ir)->name, "IR1"_s);
        CHECK_EQ((*ir)->path, "bar/bar.flac"_s);
    }

    return k_success;
}

TEST_CASE(TestErrorHandling) {
    auto& scratch_arena = tester.scratch_arena;
    auto const lua_filepath = FAKE_ABSOLUTE_PATH_PREFIX "test.lua"_s;

    auto check = [&](ErrorCodeOr<void> expected, String lua_code, Options options = {}) {
        Arena result_arena {PageAllocator::Instance()};
        auto const outcome = ReadLua(lua_code, lua_filepath, result_arena, scratch_arena, options);
        if (auto err = outcome.TryGetFromTag<ResultType::Error>()) {
            if (expected.Succeeded()) {
                tester.log.Error(
                    "Error: we expected the lua code to succeed interpretation but it failed. Lua code:\n{}\nError:\n{d}, {}",
                    lua_code,
                    err->code,
                    err->message);
            } else {
                tester.log.Debug("Success: failure expected: {}", err->code);
            }

            REQUIRE(expected.HasError());
            CHECK_EQ(err->code, expected.Error());
        } else {
            if (expected.HasError()) {
                tester.log.Error(
                    "Error: we expected the lua code to fail interpretation but it succeeded. Lua code:\n{}",
                    lua_code);
            }
            REQUIRE(expected.Succeeded());
        }
    };

    SUBCASE("empty") {
        check(ErrorCode {LuaErrorCode::Syntax}, "{}");
        check(ErrorCode {LuaErrorCode::Runtime}, "return {}");
    }

    SUBCASE("wrong return type") {
        constexpr String k_lua = R"aaa(
        local file = floe.new_instrument({
            name = "",
            tagline = "",
        })
        return file 
        )aaa";
        check(ErrorCode {LuaErrorCode::Runtime}, k_lua);
    }

    SUBCASE("fails when requirements are low") {
        AllocatingWriter buf_writer {scratch_arena};
        buf_writer.Append("local tab = {}\n"_s);
        for (auto _ : ::Range(3))
            for (char c = 'a'; c <= 'z'; ++c)
                FormatAppend(buf_writer, "tab[\"{}\"] = 1\n", c);
        buf_writer.Append("return tab\n"_s);
        auto const buf = buf_writer.WrittenString();

        SUBCASE("fail with small memory") {
            for (auto size : Array {0uz, 500, Kb(1), Kb(2), Kb(4), Kb(8)}) {
                CAPTURE(size);
                check(ErrorCode {LuaErrorCode::Memory}, buf, {.max_memory_allowed = size});
            }
        }

        SUBCASE("success with large memory") {
            for (auto size : Array {Kb(800), Mb(5)}) {
                CAPTURE(size);
                check(ErrorCode {LuaErrorCode::Runtime}, buf, {.max_memory_allowed = size});
            }
        }

        SUBCASE("time") {
            f64 seconds_allowed = 0;
            SUBCASE("zero") { seconds_allowed = 0; }
            SUBCASE("really small") { seconds_allowed = 0.00001; }
            check(ErrorCode {LuaErrorCode::Timeout}, buf, {.max_seconds_allowed = seconds_allowed});
        }
    }

    SUBCASE("precompiled chunks are refused") {
        check(ErrorCode {LuaErrorCode::Syntax}, "\x1bLua"_s);

        // Hangs, and so times out, if load() accepts the precompiled chunk.
        String const lua = R"aaa(
        if load(string.dump(function() end)) ~= nil then while true do end end
        assert(load("return 1")() == 1)
        return {})aaa";
        check(ErrorCode {LuaErrorCode::Runtime}, lua, {.max_seconds_allowed = 0.5});
    }

    SUBCASE("infinite loop") {
        String const lua = R"aaa(while 1 == 1 do end)aaa";
        check(ErrorCode {LuaErrorCode::Timeout}, lua, {.max_seconds_allowed = 0.005});
    }

    SUBCASE("can use standard libs") {
        SUBCASE("string") {
            String const lua = R"aaa(
        s = "hello world"
        i, j = string.find(s, "hello")
        return s)aaa";
            check(ErrorCode {LuaErrorCode::Runtime}, lua);
        }
        SUBCASE("assert") {
            String const lua = "assert(1 == 0) return {}";
            check(ErrorCode {LuaErrorCode::Runtime}, lua);
        }
    }

    return k_success;
}

TEST_CASE(TestMidiVelocityRangeConversion) {
    auto& scratch_arena = tester.scratch_arena;
    Arena result_arena {PageAllocator::Instance()};
    AllocatingWriter printed {scratch_arena};

    auto _ = ReadLua(R"aaa(
    local function show(fn, range)
        local ok, result = pcall(fn, range)
        if ok then print(result[1], result[2]) else print("error") end
    end
    show(floe.midi_range_to_thousand_range, { 1, 64 })
    show(floe.midi_range_to_thousand_range, { 64, 64 })
    show(floe.midi_range_to_thousand_range, { 0, 0 })
    show(floe.midi_range_to_thousand_range, { 65, 64 })
    show(floe.midi_range_to_thousand_range, { 1, 128 })
    show(floe.midi_range_to_hundred_range, { 1, 64 })
    show(floe.midi_range_to_hundred_range, { 63, 63 })
    show(floe.midi_range_to_hundred_range, { 64, 64 })
    return {}
    )aaa",
                     FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                     result_arena,
                     scratch_arena,
                     {.print_capture = &printed.writer});

    CHECK_EQ(printed.WrittenString(),
             "0\t507\n"
             "500\t507\n"
             "error\n"
             "error\n"
             "error\n"
             "0\t50\n"
             "49\t50\n"
             "error\n"_s);
    return k_success;
}

TEST_CASE(TestSlices) {
    auto& arena = tester.scratch_arena;
    Arena result_arena {PageAllocator::Instance()};

    SUBCASE("valid slices") {
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Loops/drum_loop.flac",
            root_key = 60,
            loop_beats = 4,
            native_bpm = 120,
            slices = {
                { start_frame = 0, length_proportion = 4 },
                { start_frame = 22050, length_proportion = 4 },
                { start_frame = 44100, length_proportion = 2 },
                { start_frame = 66150, length_proportion = 6 },
            },
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        if (auto err = r.TryGet<Error>()) tester.log.Error("Error: {}, {}", err->code, err->message);
        REQUIRE(!r.Is<Error>());

        auto& lib = *r.Get<Library*>();
        auto inst_ptr = lib.insts_by_id.Find("Inst1");
        REQUIRE(inst_ptr);
        auto inst = *inst_ptr;
        REQUIRE(inst->regions.size == 1);
        auto const& region = inst->regions[0];

        // Original proportions {4, 4, 2, 6} have GCD 2 and are simplified to {2, 2, 1, 3}.
        REQUIRE(region.slices.size == 4);
        CHECK_EQ(region.slices[0].start_frame, 0u);
        CHECK_EQ(region.slices[0].length_proportion, 2u);
        CHECK_EQ(region.slices[1].start_frame, 22050u);
        CHECK_EQ(region.slices[1].length_proportion, 2u);
        CHECK_EQ(region.slices[2].start_frame, 44100u);
        CHECK_EQ(region.slices[2].length_proportion, 1u);
        CHECK_EQ(region.slices[3].start_frame, 66150u);
        CHECK_EQ(region.slices[3].length_proportion, 3u);
    }

    SUBCASE("no slices is valid") {
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Samples/sound.flac",
            root_key = 60,
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        REQUIRE(!r.Is<Error>());
        auto& lib = *r.Get<Library*>();
        auto inst = *lib.insts_by_id.Find("Inst1");
        CHECK_EQ(inst->regions[0].slices.size, 0u);
    }

    SUBCASE("slices not in ascending order is an error") {
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Loops/drum_loop.flac",
            root_key = 60,
            loop_beats = 4,
            native_bpm = 120,
            slices = {
                { start_frame = 44100, length_proportion = 4 },
                { start_frame = 22050, length_proportion = 4 },
            },
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        CHECK(r.Is<Error>());
    }

    SUBCASE("slices with multiple regions is an error") {
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Loops/drum_loop.flac",
            root_key = 60,
            loop_beats = 4,
            native_bpm = 120,
            slices = {
                { start_frame = 0, length_proportion = 4 },
                { start_frame = 22050, length_proportion = 4 },
            },
        })
        floe.add_region(instrument, {
            path = "Samples/other.flac",
            root_key = 64,
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        CHECK(r.Is<Error>());
    }

    SUBCASE("sum of proportions exceeds max steps is an error (coprime, not simplifiable)") {
        // 33 + 32 = 65 > k_arp_max_steps (64). GCD is 1, so no simplification saves it.
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Loops/drum_loop.flac",
            root_key = 60,
            loop_beats = 4,
            native_bpm = 120,
            slices = {
                { start_frame = 0, length_proportion = 33 },
                { start_frame = 22050, length_proportion = 32 },
            },
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        CHECK(r.Is<Error>());
    }

    SUBCASE("proportions are simplified by GCD to fit within max steps") {
        // {100, 100} would exceed max_steps, but GCD=100 simplifies to {1, 1}.
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Loops/drum_loop.flac",
            root_key = 60,
            loop_beats = 4,
            native_bpm = 120,
            slices = {
                { start_frame = 0, length_proportion = 100 },
                { start_frame = 22050, length_proportion = 100 },
            },
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        REQUIRE(!r.Is<Error>());
        auto& lib = *r.Get<Library*>();
        auto inst = *lib.insts_by_id.Find("Inst1");
        REQUIRE(inst->regions[0].slices.size == 2);
        CHECK_EQ(inst->regions[0].slices[0].length_proportion, 1u);
        CHECK_EQ(inst->regions[0].slices[1].length_proportion, 1u);
    }

    SUBCASE("single slice is valid") {
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Loops/drum_loop.flac",
            root_key = 60,
            loop_beats = 4,
            native_bpm = 120,
            slices = {
                { start_frame = 0, length_proportion = 1 },
            },
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        REQUIRE(!r.Is<Error>());
        auto& lib = *r.Get<Library*>();
        auto inst = *lib.insts_by_id.Find("Inst1");
        REQUIRE(inst->regions[0].slices.size == 1);
        CHECK_EQ(inst->regions[0].slices[0].start_frame, 0u);
        CHECK_EQ(inst->regions[0].slices[0].length_proportion, 1u);
    }

    SUBCASE("slices without loop_beats is an error") {
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Loops/drum_loop.flac",
            root_key = 60,
            native_bpm = 120,
            slices = {
                { start_frame = 0, length_proportion = 1 },
            },
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        CHECK(r.Is<Error>());
    }

    SUBCASE("slices without native_bpm is an error") {
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Loops/drum_loop.flac",
            root_key = 60,
            loop_beats = 4,
            slices = {
                { start_frame = 0, length_proportion = 1 },
            },
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        CHECK(r.Is<Error>());
    }

    return k_success;
}

TEST_CASE(TestFeathering) {
    auto& arena = tester.scratch_arena;
    Arena result_arena {PageAllocator::Instance()};

    auto const read = [&](String region_defs) {
        return ReadLua(FormatJoin(arena,
                                  Array {
                                      R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        local add = function(trigger_criteria)
            floe.add_region(instrument, {
                path = "f",
                root_key = 60,
                trigger_criteria = trigger_criteria,
            })
        end
        )aaa"_s,
                                      region_defs,
                                      "\nreturn library"_s,
                                  }),
                       FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                       result_arena,
                       arena);
    };
    auto const instrument = [&](LibraryPtrOrError const& r) -> Instrument const& {
        if (auto err = r.TryGet<Error>()) tester.log.Error("Error: {}, {}", err->code, err->message);
        REQUIRE(!r.Is<Error>());
        auto inst_ptr = r.Get<Library*>()->insts_by_id.Find("Inst1");
        REQUIRE(inst_ptr);
        return **inst_ptr;
    };

    SUBCASE("velocity layers alone keep the velocity pair algorithm") {
        auto const r = read(R"aaa(
        add({ velocity_range = { 0, 60 }, feather_overlapping_velocity_layers = true })
        add({ velocity_range = { 40, 100 }, feather_overlapping_velocity_layers = true })
        )aaa");
        auto const& inst = instrument(r);
        CHECK(inst.feather_algorithm == FeatherAlgorithm::VelocityPair);
        CHECK(!inst.regions[0].trigger.feather_overlapping_key_ranges);
    }

    SUBCASE("3 velocity layers on one velocity still load without key feathering") {
        auto const r = read(R"aaa(
        add({ velocity_range = { 0, 60 }, feather_overlapping_velocity_layers = true })
        add({ velocity_range = { 30, 80 }, feather_overlapping_velocity_layers = true })
        add({ velocity_range = { 40, 100 }, feather_overlapping_velocity_layers = true })
        )aaa");
        CHECK(instrument(r).feather_algorithm == FeatherAlgorithm::VelocityPair);
    }

    SUBCASE("key ranges") {
        auto const r = read(R"aaa(
        add({ key_range = { 0, 62 }, feather_overlapping_key_ranges = true })
        add({ key_range = { 60, 128 }, feather_overlapping_key_ranges = true })
        )aaa");
        auto const& inst = instrument(r);
        CHECK(inst.feather_algorithm == FeatherAlgorithm::PerAxis);
        REQUIRE_EQ(inst.regions.size, 2u);
        CHECK(inst.regions[0].trigger.feather_overlapping_key_ranges);
        CHECK(inst.regions[1].trigger.feather_overlapping_key_ranges);
    }

    SUBCASE("feather groups") {
        auto const r = read(R"aaa(
        add({ velocity_range = { 0, 60 }, feather_overlapping_velocity_layers = true, feather_group = "close" })
        add({ velocity_range = { 40, 100 }, feather_overlapping_velocity_layers = true, feather_group = "close" })
        add({ velocity_range = { 0, 50 }, feather_overlapping_velocity_layers = true, feather_group = "room" })
        add({ velocity_range = { 30, 100 }, feather_overlapping_velocity_layers = true, feather_group = "room" })
        add({})
        )aaa");
        auto const& inst = instrument(r);
        CHECK(inst.feather_algorithm == FeatherAlgorithm::PerAxis);
        REQUIRE_EQ(inst.regions.size, 5u);
        auto const close = inst.regions[0].trigger.feather_group;
        auto const room = inst.regions[2].trigger.feather_group;
        CHECK_EQ(inst.regions[1].trigger.feather_group, close);
        CHECK_EQ(inst.regions[3].trigger.feather_group, room);
        CHECK_NEQ(close, room);
        CHECK_NEQ(close, 0);
        CHECK_NEQ(room, 0);
        CHECK_EQ(inst.regions[4].trigger.feather_group, 0);
    }

    SUBCASE("sets of layers that overlap at different velocities are an error without feather groups") {
        auto const r = read(R"aaa(
        add({ velocity_range = { 0, 60 }, feather_overlapping_velocity_layers = true, feather_overlapping_key_ranges = true })
        add({ velocity_range = { 40, 100 }, feather_overlapping_velocity_layers = true, feather_overlapping_key_ranges = true })
        add({ velocity_range = { 0, 50 }, feather_overlapping_velocity_layers = true, feather_overlapping_key_ranges = true })
        add({ velocity_range = { 30, 100 }, feather_overlapping_velocity_layers = true, feather_overlapping_key_ranges = true })
        )aaa");
        CHECK(r.Is<Error>());
    }

    SUBCASE("3 key ranges on one key is an error") {
        auto const r = read(R"aaa(
        add({ key_range = { 0, 62 }, feather_overlapping_key_ranges = true })
        add({ key_range = { 50, 80 }, feather_overlapping_key_ranges = true })
        add({ key_range = { 60, 128 }, feather_overlapping_key_ranges = true })
        )aaa");
        CHECK(r.Is<Error>());
    }

    return k_success;
}

TEST_CASE(TestChokeGroups) {
    auto& arena = tester.scratch_arena;
    Arena result_arena {PageAllocator::Instance()};

    auto const read = [&](String region_defs) {
        return ReadLua(FormatJoin(arena,
                                  Array {
                                      R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        local add = function(trigger_criteria)
            floe.add_region(instrument, {
                path = "f",
                root_key = 60,
                trigger_criteria = trigger_criteria,
            })
        end
        )aaa"_s,
                                      region_defs,
                                      "\nreturn library"_s,
                                  }),
                       FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                       result_arena,
                       arena);
    };
    auto const instrument = [&](LibraryPtrOrError const& r) -> Instrument const& {
        if (auto err = r.TryGet<Error>()) tester.log.Error("Error: {}, {}", err->code, err->message);
        REQUIRE(!r.Is<Error>());
        auto inst_ptr = r.Get<Library*>()->insts_by_id.Find("Inst1");
        REQUIRE(inst_ptr);
        return **inst_ptr;
    };

    SUBCASE("no choke fields") {
        auto const& inst = instrument(read("add({})"));
        CHECK(!inst.uses_choke_groups);
        CHECK_EQ(inst.regions[0].trigger.choke_group, 0);
        CHECK_EQ(inst.regions[0].trigger.choked_by_group, 0);
    }

    SUBCASE("one-way") {
        auto const r = read(R"aaa(
        add({ key_range = { 42, 43 }, choke_group = "closed-hat" })
        add({ key_range = { 46, 47 }, choked_by = "closed-hat" })
        add({ key_range = { 36, 37 } })
        )aaa");
        auto const& inst = instrument(r);
        CHECK(inst.uses_choke_groups);
        REQUIRE_EQ(inst.regions.size, 3u);
        auto const closed_hat = inst.regions[0].trigger.choke_group;
        CHECK_NEQ(closed_hat, 0);
        CHECK_EQ(inst.regions[0].trigger.choked_by_group, 0);
        CHECK_EQ(inst.regions[1].trigger.choke_group, 0);
        CHECK_EQ(inst.regions[1].trigger.choked_by_group, closed_hat);
        CHECK_EQ(inst.regions[2].trigger.choke_group, 0);
        CHECK_EQ(inst.regions[2].trigger.choked_by_group, 0);
    }

    SUBCASE("a region can be choked by a group that's defined after it") {
        auto const r = read(R"aaa(
        add({ choke_group = "hats", choked_by = "cymbals" })
        add({ choke_group = "cymbals", choked_by = "cymbals" })
        )aaa");
        auto const& inst = instrument(r);
        REQUIRE_EQ(inst.regions.size, 2u);
        auto const hats = inst.regions[0].trigger.choke_group;
        auto const cymbals = inst.regions[1].trigger.choke_group;
        CHECK_NEQ(hats, 0);
        CHECK_NEQ(cymbals, 0);
        CHECK_NEQ(hats, cymbals);
        CHECK_EQ(inst.regions[0].trigger.choked_by_group, cymbals);
        CHECK_EQ(inst.regions[1].trigger.choked_by_group, cymbals);
    }

    SUBCASE("choked_by a group that no region belongs to is an error") {
        auto const r = read(R"aaa(
        add({ choke_group = "hat" })
        add({ choked_by = "hats" })
        )aaa");
        CHECK(r.Is<Error>());
    }

    return k_success;
}

TEST_CASE(TestTimbreLayering) {
    auto& arena = tester.scratch_arena;
    Arena result_arena {PageAllocator::Instance()};

    auto const read = [&](String region_defs) {
        return ReadLua(FormatJoin(arena,
                                  Array {
                                      R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        local add = function(timbre_layering, trigger_criteria)
            floe.add_region(instrument, {
                path = "f",
                root_key = 60,
                trigger_criteria = trigger_criteria,
                timbre_layering = timbre_layering,
            })
        end
        )aaa"_s,
                                      region_defs,
                                      "\nreturn library"_s,
                                  }),
                       FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                       result_arena,
                       arena);
    };
    auto const instrument = [&](LibraryPtrOrError const& r) -> Instrument const& {
        if (auto err = r.TryGet<Error>()) tester.log.Error("Error: {}, {}", err->code, err->message);
        REQUIRE(!r.Is<Error>());
        auto inst_ptr = r.Get<Library*>()->insts_by_id.Find("Inst1");
        REQUIRE(inst_ptr);
        return **inst_ptr;
    };

    SUBCASE("one dimension") {
        auto const& inst = instrument(read(R"aaa(
        add({ layer_range = { 0, 60 } })
        add({ layer_range = { 40, 100 } })
        )aaa"));
        CHECK(inst.uses_timbre_layering);
        CHECK(!inst.uses_timbre_layering_2);
        CHECK(!inst.regions[0].timbre_layering.layer_range_2);
    }

    SUBCASE("3 layers on one timbre value still load with one dimension") {
        CHECK(!read(R"aaa(
        add({ layer_range = { 0, 60 } })
        add({ layer_range = { 30, 80 } })
        add({ layer_range = { 40, 100 } })
        )aaa")
                   .Is<Error>());
    }

    SUBCASE("2 by 2 grid") {
        auto const& inst = instrument(read(R"aaa(
        add({ layer_range = { 0, 60 }, layer_range_2 = { 0, 70 } })
        add({ layer_range = { 40, 100 }, layer_range_2 = { 0, 70 } })
        add({ layer_range = { 0, 60 }, layer_range_2 = { 30, 100 } })
        add({ layer_range = { 40, 100 }, layer_range_2 = { 30, 100 } })
        )aaa"));
        CHECK(inst.uses_timbre_layering);
        CHECK(inst.uses_timbre_layering_2);
        REQUIRE_EQ(inst.regions.size, 4u);
        CHECK(inst.regions[2].timbre_layering.layer_range == Range<u8> {0, 60});
        CHECK(inst.regions[2].timbre_layering.layer_range_2 == Range<u8> {30, 100});
    }

    SUBCASE("only the second dimension") {
        auto const& inst = instrument(read(R"aaa(
        add({ layer_range_2 = { 0, 60 } })
        add({ layer_range_2 = { 40, 100 } })
        add({})
        )aaa"));
        CHECK(!inst.uses_timbre_layering);
        CHECK(inst.uses_timbre_layering_2);
        CHECK(!inst.regions[0].timbre_layering.layer_range);
        CHECK(!HasTimbreRange(inst.regions[2]));
    }

    SUBCASE("a chain of layers on one dimension, each on its own keys in the other") {
        CHECK(!read(R"aaa(
        add({ layer_range = { 0, 40 }, layer_range_2 = { 0, 100 } }, { key_range = { 0, 60 } })
        add({ layer_range = { 30, 70 }, layer_range_2 = { 0, 100 } }, { key_range = { 0, 60 } })
        add({ layer_range = { 60, 100 }, layer_range_2 = { 0, 100 } }, { key_range = { 0, 60 } })
        add({ layer_range_2 = { 0, 60 } }, { key_range = { 60, 128 } })
        add({ layer_range_2 = { 40, 100 } }, { key_range = { 60, 128 } })
        )aaa")
                   .Is<Error>());
    }

    SUBCASE("an uneven grid is an error") {
        CHECK(read(R"aaa(
        add({ layer_range = { 0, 60 }, layer_range_2 = { 0, 70 } })
        add({ layer_range = { 40, 100 }, layer_range_2 = { 0, 70 } })
        add({ layer_range = { 0, 100 }, layer_range_2 = { 30, 100 } })
        )aaa")
                  .Is<Error>());
    }

    SUBCASE("3 layers on one timbre value is an error with a second dimension") {
        CHECK(read(R"aaa(
        add({ layer_range = { 0, 60 } })
        add({ layer_range = { 30, 80 } })
        add({ layer_range = { 40, 100 } })
        add({ layer_range_2 = { 0, 100 } }, { key_range = { 100, 128 } })
        )aaa")
                  .Is<Error>());
    }

    SUBCASE("more regions on a note than a voice can play is an error") {
        CHECK(read(R"aaa(
        add({ layer_range = { 0, 60 }, layer_range_2 = { 0, 70 } })
        add({ layer_range = { 40, 100 }, layer_range_2 = { 0, 70 } })
        add({ layer_range = { 0, 60 }, layer_range_2 = { 30, 100 } })
        add({ layer_range = { 40, 100 }, layer_range_2 = { 30, 100 } })
        add({})
        )aaa")
                  .Is<Error>());

        // Round-robin alternatives never play on the same note.
        CHECK(!read(R"aaa(
        for round_robin_index = 0, 2 do
            local trigger_criteria = { round_robin_index = round_robin_index }
            add({ layer_range = { 0, 60 }, layer_range_2 = { 0, 70 } }, trigger_criteria)
            add({ layer_range = { 40, 100 }, layer_range_2 = { 0, 70 } }, trigger_criteria)
            add({ layer_range = { 0, 60 }, layer_range_2 = { 30, 100 } }, trigger_criteria)
            add({ layer_range = { 40, 100 }, layer_range_2 = { 30, 100 } }, trigger_criteria)
        end
        )aaa")
                   .Is<Error>());
    }

    SUBCASE("invalid values") {
        CHECK(read("add({ layer_range_2 = { 0, 200 } })"_s).Is<Error>());
        CHECK(read("add({ layer_range_2 = { 0 } })"_s).Is<Error>());
    }

    return k_success;
}

TEST_CASE(TestLegatoTriggers) {
    auto& arena = tester.scratch_arena;
    Arena result_arena {PageAllocator::Instance()};

    auto const read = [&](String region_defs) {
        return ReadLua(FormatJoin(arena,
                                  Array {
                                      R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        local add = function(trigger_criteria)
            floe.add_region(instrument, {
                path = "f",
                root_key = 60,
                trigger_criteria = trigger_criteria,
            })
        end
        )aaa"_s,
                                      region_defs,
                                      "\nreturn library"_s,
                                  }),
                       FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                       result_arena,
                       arena);
    };
    auto const instrument = [&](LibraryPtrOrError const& r) -> Instrument const& {
        if (auto err = r.TryGet<Error>()) tester.log.Error("Error: {}, {}", err->code, err->message);
        REQUIRE(!r.Is<Error>());
        auto inst_ptr = r.Get<Library*>()->insts_by_id.Find("Inst1");
        REQUIRE(inst_ptr);
        return **inst_ptr;
    };

    SUBCASE("no legato fields") {
        auto const& inst = instrument(read("add({})"_s));
        CHECK(!inst.uses_legato_triggers);
        CHECK(inst.regions[0].trigger.legato_trigger == LegatoTrigger::Always);
        CHECK(!inst.regions[0].trigger.legato_interval_range);
    }

    SUBCASE("first notes and legato notes with intervals") {
        auto const& inst = instrument(read(R"aaa(
        add({ legato_trigger = "always" })
        add({ legato_trigger = "first-note" })
        add({ legato_trigger = "legato-note" })
        add({ legato_trigger = "legato-note", legato_interval_range = { 1, 3 } })
        add({ legato_trigger = "legato-note", legato_interval_range = { -12, 0 } })
        )aaa"));
        CHECK(inst.uses_legato_triggers);
        REQUIRE_EQ(inst.regions.size, 5u);
        CHECK(inst.regions[0].trigger.legato_trigger == LegatoTrigger::Always);
        CHECK(inst.regions[1].trigger.legato_trigger == LegatoTrigger::FirstNote);
        CHECK(inst.regions[2].trigger.legato_trigger == LegatoTrigger::LegatoNote);
        CHECK(!inst.regions[2].trigger.legato_interval_range);
        CHECK(inst.regions[3].trigger.legato_interval_range == Range<s16> {1, 3});
        CHECK(inst.regions[4].trigger.legato_interval_range == Range<s16> {-12, 0});
    }

    SUBCASE("a legato note can state its crossfade time") {
        auto const& inst = instrument(read(R"aaa(
        add({ legato_trigger = "legato-note" })
        add({ legato_trigger = "legato-note", legato_crossfade_ms = 80 })
        )aaa"));
        CHECK(!inst.regions[0].trigger.legato_crossfade_ms);
        CHECK(inst.regions[1].trigger.legato_crossfade_ms == Optional<u16> {(u16)80});

        CHECK(read("add({ legato_crossfade_ms = 80 })"_s).Is<Error>());
        CHECK(
            read(R"aaa(add({ legato_trigger = "first-note", legato_crossfade_ms = 80 }))aaa"_s).Is<Error>());
        CHECK(
            read(R"aaa(add({ legato_trigger = "legato-note", legato_crossfade_ms = 0 }))aaa"_s).Is<Error>());
        CHECK(read(R"aaa(add({ legato_trigger = "legato-note", legato_crossfade_ms = 10001 }))aaa"_s)
                  .Is<Error>());
    }

    SUBCASE("only note-on regions can have a legato trigger") {
        CHECK(read(R"aaa(add({ trigger_event = "note-off", legato_trigger = "first-note" }))aaa"_s)
                  .Is<Error>());
        CHECK(read(R"aaa(add({ trigger_event = "note-end", legato_trigger = "legato-note" }))aaa"_s)
                  .Is<Error>());
        CHECK(!read(R"aaa(add({ trigger_event = "note-off", legato_trigger = "always" }))aaa"_s).Is<Error>());
    }

    SUBCASE("an interval range needs a legato-note region") {
        CHECK(read("add({ legato_interval_range = { 1, 3 } })"_s).Is<Error>());
        CHECK(read(R"aaa(add({ legato_trigger = "first-note", legato_interval_range = { 1, 3 } }))aaa"_s)
                  .Is<Error>());
    }

    SUBCASE("invalid values") {
        CHECK(read(R"aaa(add({ legato_trigger = "legato" }))aaa"_s).Is<Error>());
        CHECK(read(R"aaa(add({ legato_trigger = "legato-note", legato_interval_range = { 3, 3 } }))aaa"_s)
                  .Is<Error>());
        CHECK(read(R"aaa(add({ legato_trigger = "legato-note", legato_interval_range = { -128, 0 } }))aaa"_s)
                  .Is<Error>());
        CHECK(read(R"aaa(add({ legato_trigger = "legato-note", legato_interval_range = { 0, 129 } }))aaa"_s)
                  .Is<Error>());
    }

    // First-note and legato-note regions never play on the same note, so they aren't counted as overlapping
    // each other.
    SUBCASE("feathered velocity layers can be repeated for first notes and legato notes") {
        auto const r = read(R"aaa(
        for _, legato_trigger in ipairs({ "first-note", "legato-note" }) do
            add({
                velocity_range = { 0, 60 },
                feather_overlapping_velocity_layers = true,
                legato_trigger = legato_trigger,
            })
            add({
                velocity_range = { 40, 100 },
                feather_overlapping_velocity_layers = true,
                legato_trigger = legato_trigger,
            })
        end
        )aaa");
        CHECK(!r.Is<Error>());
    }

    SUBCASE("the same velocity layers without legato triggers overlap too many times") {
        auto const r = read(R"aaa(
        for _ = 1, 2 do
            add({ velocity_range = { 0, 60 }, feather_overlapping_velocity_layers = true })
            add({ velocity_range = { 40, 100 }, feather_overlapping_velocity_layers = true })
        end
        )aaa");
        CHECK(r.Is<Error>());
    }

    return k_success;
}

TEST_CASE(TestRandomRange) {
    auto& arena = tester.scratch_arena;
    Arena result_arena {PageAllocator::Instance()};

    auto const read = [&](String region_defs) {
        return ReadLua(FormatJoin(arena,
                                  Array {
                                      R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        local add = function(trigger_criteria, timbre_layering)
            floe.add_region(instrument, {
                path = "f",
                root_key = 60,
                trigger_criteria = trigger_criteria,
                timbre_layering = timbre_layering,
            })
        end
        )aaa"_s,
                                      region_defs,
                                      "\nreturn library"_s,
                                  }),
                       FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                       result_arena,
                       arena);
    };

    SUBCASE("valid ranges") {
        auto const r = read(R"aaa(
        add({})
        add({ random_range = { 0, 0.25 } })
        add({ random_range = { 0.25, 1 } })
        )aaa");
        if (auto err = r.TryGet<Error>()) tester.log.Error("Error: {}, {}", err->code, err->message);
        REQUIRE(!r.Is<Error>());
        auto const inst_ptr = r.Get<Library*>()->insts_by_id.Find("Inst1");
        REQUIRE(inst_ptr);
        auto const& regions = (*inst_ptr)->regions;
        REQUIRE_EQ(regions.size, 3u);
        CHECK(regions[0].trigger.random_range == Range<f32> {0, 1});
        CHECK(regions[1].trigger.random_range == Range<f32> {0, 0.25f});
        CHECK(regions[2].trigger.random_range == Range<f32> {0.25f, 1});
    }

    SUBCASE("invalid ranges") {
        for (auto const value : Array {
                 "{ -0.1, 0.5 }"_s,
                 "{ 0.5, 1.1 }",
                 "{ 0.5, 0.5 }",
                 "{ 0.7, 0.2 }",
                 "{ 0.5 }",
                 "{}",
                 "{ \"0\", \"1\" }",
                 "{ 0/0, 1 }",
                 "{ 0, 0/0 }",
                 "0.5",
             }) {
            CAPTURE(value);
            CHECK(read(Format(arena, "add({{ random_range = {} }})", value)).Is<Error>());
        }
    }

    // Regions whose ranges don't overlap never play on the same note, so they aren't counted as overlapping
    // each other.
    SUBCASE("crossfading regions can be repeated for each random choice") {
        for (auto const regions : Array {
                 R"aaa(
            add({ random_range = range, velocity_range = { 0, 60 }, feather_overlapping_velocity_layers = true })
            add({ random_range = range, velocity_range = { 40, 100 }, feather_overlapping_velocity_layers = true })
            )aaa"_s,
                 R"aaa(
            add({ random_range = range, key_range = { 0, 62 }, feather_overlapping_key_ranges = true })
            add({ random_range = range, key_range = { 58, 128 }, feather_overlapping_key_ranges = true })
            )aaa",
                 R"aaa(
            add({ random_range = range }, { layer_range = { 0, 60 } })
            add({ random_range = range }, { layer_range = { 40, 100 } })
            )aaa",
                 R"aaa(
            add({ random_range = range }, { layer_range = { 0, 60 }, layer_range_2 = { 0, 100 } })
            add({ random_range = range }, { layer_range = { 40, 100 }, layer_range_2 = { 0, 100 } })
            )aaa",
             }) {
            CAPTURE(regions);
            auto const r = read(
                FormatJoin(arena,
                           Array {"for _, range in ipairs({ { 0, 0.2 }, { 0.2, 0.7 }, { 0.7, 1 } }) do"_s,
                                  regions,
                                  "end"}));
            if (auto err = r.TryGet<Error>()) tester.log.Error("Error: {}, {}", err->code, err->message);
            CHECK(!r.Is<Error>());
        }

        CHECK(read(R"aaa(
        for _, range in ipairs({ { 0, 0.6 }, { 0.4, 1 } }) do
            add({ random_range = range, velocity_range = { 0, 60 }, feather_overlapping_velocity_layers = true })
            add({ random_range = range, velocity_range = { 40, 100 }, feather_overlapping_velocity_layers = true })
        end
        )aaa")
                  .Is<Error>());
    }

    return k_success;
}

TEST_CASE(TestBuiltinLoopFromFile) {
    auto& arena = tester.scratch_arena;
    Arena result_arena {PageAllocator::Instance()};
    using WavLoop = tests::WavLoopChunkEntry;

    auto const folder = tests::TempFolderUnique(tester);
    auto const write_wav = [&](String filename, Span<WavLoop const> loops) {
        return WriteFile(path::Join(arena, Array {folder, filename}), tests::MakeWav(1000, loops, arena));
    };
    TRY(write_wav("no-loop.wav", {}));
    TRY(write_wav("forward.wav", Array {WavLoop {0, 200, 599}}));
    TRY(write_wav("ping-pong.wav", Array {WavLoop {1, 200, 599}, WavLoop {0, 0, 999}}));
    TRY(write_wav("backward.wav", Array {WavLoop {2, 200, 599}}));
    TRY(write_wav("whole-file.wav", Array {WavLoop {0, 0, 999}}));
    TRY(write_wav("past-end.wav", Array {WavLoop {0, 0, 1000}}));
    TRY(write_wav("reversed.wav", Array {WavLoop {0, 600, 200}}));
    TRY(write_wav("empty.wav", Array {WavLoop {0, 0, 0}}));
    TRY(WriteFile(path::Join(arena, Array {folder, "corrupt.wav"_s}), "not audio"_s));
    TRY(WriteFile(path::Join(arena, Array {folder, "audio.flac"_s}), "not checked"_s));

    auto const read = [&](String regions) {
        return ReadLua(FormatJoin(arena,
                                  Array {
                                      R"aaa(
        local library = floe.new_library({ name = "Lib", tagline = "tagline", author = "Sam" })
        local instrument = floe.new_instrument(library, { name = "Inst1" })
        local add = function(path, loop, trim)
            floe.add_region(instrument, { path = path, root_key = 60, loop = loop, trim = trim })
        end
        local from_file = { builtin_loop_from_file = true }
        )aaa"_s,
                                      regions,
                                      "\nreturn library"_s,
                                  }),
                       path::Join(arena, Array {folder, "floe.lua"_s}),
                       result_arena,
                       arena);
    };
    auto const instrument = [&](LibraryPtrOrError const& r) -> Instrument const& {
        if (auto err = r.TryGet<Error>()) tester.log.Error("Error: {}, {}", err->code, err->message);
        REQUIRE(!r.Is<Error>());
        auto inst_ptr = r.Get<Library*>()->insts_by_id.Find("Inst1");
        REQUIRE(inst_ptr);
        return **inst_ptr;
    };
    auto const check_loop = [&](Region const& region, s64 start_frame, s64 end_frame, LoopMode mode) {
        REQUIRE(region.loop.builtin_loop);
        CHECK(*region.loop.builtin_loop ==
              (BuiltinLoop {.start_frame = start_frame, .end_frame = end_frame, .mode = mode}));
    };

    SUBCASE("loops in files are ignored by default") {
        auto const& inst = instrument(read("add('forward.wav')"));
        CHECK(!inst.regions[0].loop.builtin_loop);
        CHECK(!inst.loop_overview.has_loops);
    }

    SUBCASE("loops become builtin loops") {
        auto const& inst = instrument(read(R"aaa(
        add("forward.wav", from_file)
        add("ping-pong.wav", from_file)
        add("backward.wav", from_file)
        add("whole-file.wav", from_file)
        add("forward.wav", from_file)
        )aaa"));
        REQUIRE_EQ(inst.regions.size, 5u);
        check_loop(inst.regions[0], 200, 600, LoopMode::Standard);
        check_loop(inst.regions[1], 200, 600, LoopMode::PingPong);
        check_loop(inst.regions[2], 200, 600, LoopMode::Standard);
        check_loop(inst.regions[3], 0, 1000, LoopMode::Standard);
        check_loop(inst.regions[4], 200, 600, LoopMode::Standard);
        CHECK(inst.loop_overview.has_loops);
        CHECK(!inst.loop_overview.has_non_loops);
        CHECK(inst.loop_overview.user_defined_loops_allowed);
    }

    SUBCASE("a file without a loop gives no builtin loop") {
        auto const& inst = instrument(read("add('no-loop.wav', from_file)"));
        CHECK(!inst.regions[0].loop.builtin_loop);
        CHECK(!inst.loop_overview.has_loops);
    }

    SUBCASE("a missing file is left for when the instrument is loaded") {
        CHECK(!instrument(read("add('missing.wav', from_file)")).regions[0].loop.builtin_loop);
    }

    SUBCASE("the loop is relative to the trimmed audio") {
        auto const& inst = instrument(read(R"aaa(
        add("forward.wav", from_file, { start_frame = 150 })
        add("forward.wav", from_file, { start_frame = 200, end_frame = 600 })
        add("no-loop.wav", from_file, { start_frame = 200, end_frame = 600 })
        )aaa"));
        check_loop(inst.regions[0], 50, 450, LoopMode::Standard);
        check_loop(inst.regions[1], 0, 400, LoopMode::Standard);
        CHECK(!inst.regions[2].loop.builtin_loop);
    }

    SUBCASE("errors") {
        struct ErrorCase {
            String region;
            String message;
        };
        for (
            auto const& c : ArrayT<ErrorCase>({
                {"add('forward.wav', from_file, { start_frame = 201 })", "trim"},
                {"add('forward.wav', from_file, { end_frame = 599 })", "trim"},
                {"add('past-end.wav', from_file)", "past the end"},
                {"add('reversed.wav', from_file)", "ends before it starts"},
                {"add('empty.wav', from_file)", "ends before it starts"},
                {"add('corrupt.wav', from_file)", "valid data"},
                {"add('audio.flac', from_file)", "only WAV"},
                {"add('forward.wav', { builtin_loop_from_file = true, builtin_loop = { start_frame = 1, end_frame = 9, crossfade = 0 } })",
                 "not both"},
                {"add('forward.wav', { builtin_loop_from_file = 1 })", "boolean expected"},
            })) {
            CAPTURE(c.region);
            auto const r = read(c.region);
            REQUIRE(r.Is<Error>());
            CHECK(ContainsSpan(r.Get<Error>().message, c.message));
        }
    }

    SUBCASE("the library depends on the files whose loops it reads") {
        auto const r = read("add('forward.wav', from_file) add('no-loop.wav')");
        REQUIRE(!r.Is<Error>());
        auto const depends_on = [&](String filename) {
            return LibraryDependsOnAudioFile(*r.Get<Library*>(),
                                             path::Join(arena, Array {folder, filename}),
                                             arena);
        };
        CHECK(depends_on("forward.wav"));
        CHECK(!depends_on("no-loop.wav"));
    }

    return k_success;
}

TEST_CASE(TestRegionTrim) {
    auto& arena = tester.scratch_arena;
    Arena result_arena {PageAllocator::Instance()};

    auto const first_region = [&](LibraryPtrOrError const& r) -> Region const& {
        if (auto err = r.TryGet<Error>()) tester.log.Error("Error: {}, {}", err->code, err->message);
        REQUIRE(!r.Is<Error>());
        auto inst_ptr = r.Get<Library*>()->insts_by_id.Find("Inst1");
        REQUIRE(inst_ptr);
        REQUIRE((*inst_ptr)->regions.size == 1);
        return (*inst_ptr)->regions[0];
    };

    SUBCASE("no trim by default") {
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Samples/long.flac",
            root_key = 60,
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        CHECK(!first_region(r).trim);
    }

    SUBCASE("start and end") {
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Samples/long.flac",
            root_key = 60,
            trim = { start_frame = 48000, end_frame = 96000 },
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        auto const& region = first_region(r);
        REQUIRE(region.trim);
        CHECK_EQ(region.trim->start_frame, 48000u);
        REQUIRE(region.trim->end_frame);
        CHECK_EQ(*region.trim->end_frame, 96000u);
    }

    SUBCASE("end defaults to the end of the file") {
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Samples/long.flac",
            root_key = 60,
            trim = { start_frame = 48000 },
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        auto const& region = first_region(r);
        REQUIRE(region.trim);
        CHECK_EQ(region.trim->start_frame, 48000u);
        CHECK(!region.trim->end_frame);
    }

    SUBCASE("end not after start is an error") {
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Samples/long.flac",
            root_key = 60,
            trim = { start_frame = 48000, end_frame = 48000 },
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        CHECK(r.Is<Error>());
    }

    SUBCASE("negative start is an error") {
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Samples/long.flac",
            root_key = 60,
            trim = { start_frame = -1 },
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        CHECK(r.Is<Error>());
    }

    return k_success;
}

TEST_CASE(TestRegionEndFrame) {
    auto& arena = tester.scratch_arena;
    Arena result_arena {PageAllocator::Instance()};

    SUBCASE("end frame is read") {
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Samples/long.flac",
            root_key = 60,
            audio_properties = { start_offset_frames = 100, end_frame = 48000 },
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        if (auto err = r.TryGet<Error>()) tester.log.Error("Error: {}, {}", err->code, err->message);
        REQUIRE(!r.Is<Error>());
        auto inst_ptr = r.Get<Library*>()->insts_by_id.Find("Inst1");
        REQUIRE(inst_ptr);
        REQUIRE((*inst_ptr)->regions.size == 1);
        auto const& props = (*inst_ptr)->regions[0].audio_props;
        CHECK_EQ(props.start_offset_frames, 100u);
        REQUIRE(props.end_frame);
        CHECK_EQ(*props.end_frame, 48000u);
    }

    SUBCASE("end frame not after the start offset is an error") {
        auto r = ReadLua(R"aaa(
        local library = floe.new_library({
            name = "Lib",
            tagline = "tagline",
            author = "Sam",
            background_image_path = "",
            icon_image_path = "",
        })
        local instrument = floe.new_instrument(library, {
            name = "Inst1",
        })
        floe.add_region(instrument, {
            path = "Samples/long.flac",
            root_key = 60,
            audio_properties = { start_offset_frames = 100, end_frame = 100 },
        })
        return library
        )aaa",
                         FAKE_ABSOLUTE_PATH_PREFIX "test.lua",
                         result_arena,
                         arena);
        CHECK(r.Is<Error>());
    }

    return k_success;
}

} // namespace sample_lib

TEST_REGISTRATION(RegisterLibraryLuaTests) {
    REGISTER_TEST(sample_lib::TestDocumentedExampleIsValid);
    REGISTER_TEST(sample_lib::TestPrintDefinitions);
    REGISTER_TEST(sample_lib::TestWordWrap);
    REGISTER_TEST(sample_lib::TestBasicFile);
    REGISTER_TEST(sample_lib::TestIncorrectParameters);
    REGISTER_TEST(sample_lib::TestErrorHandling);
    REGISTER_TEST(sample_lib::TestAutoMapKeyRange);
    REGISTER_TEST(sample_lib::TestMidiVelocityRangeConversion);
    REGISTER_TEST(sample_lib::TestSlices);
    REGISTER_TEST(sample_lib::TestFeathering);
    REGISTER_TEST(sample_lib::TestChokeGroups);
    REGISTER_TEST(sample_lib::TestLegatoTriggers);
    REGISTER_TEST(sample_lib::TestTimbreLayering);
    REGISTER_TEST(sample_lib::TestRandomRange);
    REGISTER_TEST(sample_lib::TestBuiltinLoopFromFile);
    REGISTER_TEST(sample_lib::TestRegionTrim);
    REGISTER_TEST(sample_lib::TestRegionEndFrame);
}
