// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "preset_tool_lua_codec.hpp"

#include <lauxlib.h>
#include <lobject.h>
#include <lua.h>
#include <lualib.h>

#include "foundation/foundation.hpp"
#include "tests/framework.hpp"
#include "utils/json/json_writer.hpp"

#include "common_infrastructure/audio_utils.hpp"
#include "common_infrastructure/common_errors.hpp"
#include "common_infrastructure/descriptors/effect_descriptors.hpp"
#include "common_infrastructure/state/state_coding.hpp"

#include "build_resources/embedded_files.h"

// Two-way Lua <-> StateSnapshot codec.
//
// The schema lives in one place (VisitPreset). LuaWriter pushes the preset into a new table; LuaReader
// extracts back into a StateSnapshot. Each handler owns both directions for one field-kind, so the read and
// write sides cannot drift. Per-type readability choices (set-of-strings for tags, 1-indexed array for
// fx_order, sub-table for ir_id, etc.) stay private to the handler.

struct LuaWriter {
    lua_State* lua;

    template <typename T, typename H>
    void Field(char const* name, T const& value, H) {
        H::Write(lua, value);
        lua_setfield(lua, -2, name);
    }
};

struct LuaReader {
    lua_State* lua;

    template <typename T, typename H>
    void Field(char const* name, T& value, H) {
        lua_getfield(lua, -1, name);
        H::Read(lua, value);
        lua_pop(lua, 1);
    }
};

static Optional<ParamIndex> FindParamByIdString(String key) {
    for (auto const i : Range<u16>(k_num_parameters))
        if (k_param_descriptors[i].id_string == key) return ParamIndex {i};
    return k_nullopt;
}

// Accepts a formatted display string or a projected number.
static Optional<f32> LinearValueFromLua(lua_State* lua, int stack_index, ParamDescriptor const& descriptor) {
    // lua_isstring is true for numbers (auto-coerce), so check the exact type via lua_type.
    switch (lua_type(lua, stack_index)) {
        case LUA_TNUMBER: return descriptor.LineariseValue((f32)lua_tonumber(lua, stack_index), true);
        case LUA_TSTRING: {
            size_t size;
            auto const str = lua_tolstring(lua, stack_index, &size);
            return descriptor.StringToLinearValue({str, size});
        }
        default: return k_nullopt;
    }
}

static ParamDescriptor const& CheckParamArg(lua_State* lua, int arg) {
    size_t size;
    auto const id_string = luaL_checklstring(lua, arg, &size);
    auto const param_index = FindParamByIdString({id_string, size});
    if (!param_index) luaL_error(lua, "unknown param id_string: %s", id_string);
    return k_param_descriptors[ToInt(*param_index)];
}

static f32 CheckParamValueArg(lua_State* lua, int arg, ParamDescriptor const& descriptor) {
    luaL_checkany(lua, arg);
    auto const linear_value = LinearValueFromLua(lua, arg, descriptor);
    if (!linear_value) {
        auto const value_string = luaL_tolstring(lua, arg, nullptr);
        lua_pushlstring(lua, descriptor.id_string.data, descriptor.id_string.size);
        luaL_error(lua, "invalid value for %s: %s", lua_tostring(lua, -1), value_string);
    }
    return *linear_value;
}

// param_to_linear(id_string, value) -> number
static int LuaParamToLinear(lua_State* lua) {
    auto const& descriptor = CheckParamArg(lua, 1);
    lua_pushnumber(lua, (f64)CheckParamValueArg(lua, 2, descriptor));
    return 1;
}

// The same form param_values holds.
static void PushParamValue(lua_State* lua, ParamDescriptor const& descriptor, f32 linear_value) {
    if (auto const formatted = descriptor.LinearValueToString(linear_value, {.full_precision = true}))
        lua_pushlstring(lua, formatted->data, formatted->size);
    else
        lua_pushnumber(lua, (f64)descriptor.ProjectValue(linear_value));
}

// param_from_linear(id_string, linear) -> value, clamped to the linear range
static int LuaParamFromLinear(lua_State* lua) {
    auto const& descriptor = CheckParamArg(lua, 1);
    auto const linear_value =
        Clamp((f32)luaL_checknumber(lua, 2), descriptor.linear_range.min, descriptor.linear_range.max);
    PushParamValue(lua, descriptor, linear_value);
    return 1;
}

// param_linear_range(id_string) -> {min = number, max = number}
static int LuaParamLinearRange(lua_State* lua) {
    auto const& descriptor = CheckParamArg(lua, 1);
    lua_newtable(lua);
    lua_pushnumber(lua, (f64)descriptor.linear_range.min);
    lua_setfield(lua, -2, "min");
    lua_pushnumber(lua, (f64)descriptor.linear_range.max);
    lua_setfield(lua, -2, "max");
    return 1;
}

// In Read functions, the value is on top of the stack on entry. The caller pops it.

struct StringH {
    template <typename DA>
    static void Write(lua_State* lua, DA const& s) {
        lua_pushlstring(lua, s.data, s.size);
    }
    template <typename DA>
    static void Read(lua_State* lua, DA& s) {
        if (!lua_isstring(lua, -1)) return;
        size_t len;
        auto str = lua_tolstring(lua, -1, &len);
        auto copy_len = Min(len, s.Capacity());
        dyn::Assign(s, {str, copy_len});
    }
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        return fmt::FormatToWriter(out,
                                   "  {} = \"...\"   string (truncated to fixed capacity on read)\n",
                                   name);
    }
};

struct BoolH {
    static void Write(lua_State* lua, bool v) { lua_pushboolean(lua, v); }
    static void Read(lua_State* lua, bool& v) {
        if (lua_isboolean(lua, -1)) v = lua_toboolean(lua, -1);
    }
};

template <typename T>
struct IntH {
    static void Write(lua_State* lua, T v) { lua_pushinteger(lua, (lua_Integer)v); }
    static void Read(lua_State* lua, T& v) {
        if (lua_isinteger(lua, -1)) v = (T)lua_tointeger(lua, -1);
    }
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        return fmt::FormatToWriter(out, "  {} = 0   integer\n", name);
    }
};

struct ParamValuesH {
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        TRY(fmt::FormatToWriter(out, "  {} = {{ }}\n", name));
        return fmt::FormatToWriter(
            out,
            "    Keyed by stable id_string (e.g. \"fx.distortion.drive\", \"l1.volume\").\n"
            "    Writes emit formatted display strings with about 7 significant figures\n"
            "    (\"50.00000%\", \"-12.00000 dB\", \"Sine\"); reads\n"
            "    accept either a string or the underlying projected number. Run\n"
            "    `preset-tool --print-params-json` for the full id_string + range catalog.\n");
    }
    static void Write(lua_State* lua, Array<f32, k_num_parameters> const& vals) {
        lua_newtable(lua);
        for (auto const i : Range<u16>(vals.size)) {
            auto const& d = k_param_descriptors[i];
            lua_pushlstring(lua, d.id_string.data, d.id_string.size);
            PushParamValue(lua, d, vals[i]);
            lua_settable(lua, -3);
        }
    }
    static void Read(lua_State* lua, Array<f32, k_num_parameters>& vals) {
        if (!lua_istable(lua, -1)) return;
        lua_pushnil(lua);
        while (lua_next(lua, -2) != 0) {
            Optional<ParamIndex> param_index;
            Optional<f32> new_linear;
            // lua_tolstring on a number key converts it in place, which breaks lua_next.
            if (lua_type(lua, -2) == LUA_TSTRING) {
                size_t key_len;
                auto const key_str = lua_tolstring(lua, -2, &key_len);
                param_index = FindParamByIdString({key_str, key_len});
                if (param_index)
                    new_linear = LinearValueFromLua(lua, -1, k_param_descriptors[ToInt(*param_index)]);
            }
            if (param_index && new_linear) {
                // Don't write if only changed by rounding error.
                constexpr f32 k_epsilon = 0.0001f;
                auto& cur = vals[ToInt(*param_index)];
                if (Abs(cur - *new_linear) >= k_epsilon) cur = *new_linear;
            }
            lua_pop(lua, 1);
        }
    }
};

struct InstIdsH {
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        TRY(fmt::FormatToWriter(out, "  {} = {{ [1] = {{...}}, ... }}\n", name));
        return fmt::FormatToWriter(
            out,
            "    1-indexed, one entry per layer ({} layers). Each entry is a table:\n"
            "      .type = InstrumentType integer ({} = None, {} = WaveformSynth, {} = Sampler).\n"
            "    Then, depending on type:\n"
            "      None:          (no extra fields)\n"
            "      WaveformSynth: .waveform_type = WaveformType integer.\n"
            "      Sampler:       .library_id    = \"Author/Library\" string or hashed integer.\n"
            "                     .instrument_id = \"id\" string.\n"
            "    See --print-params-json for the InstrumentType / WaveformType integer values.\n",
            k_num_layers,
            (int)InstrumentType::None,
            (int)InstrumentType::WaveformSynth,
            (int)InstrumentType::Sampler);
    }
    static void Write(lua_State* lua, InitialisedArray<InstrumentId, k_num_layers> const& ids) {
        lua_newtable(lua);
        for (u16 i = 0u; i < k_num_layers; ++i) {
            lua_pushinteger(lua, i + 1);
            lua_newtable(lua);
            auto const& inst_id = ids[i];
            lua_pushinteger(lua, (lua_Integer)inst_id.tag);
            lua_setfield(lua, -2, "type");
            switch (inst_id.tag) {
                case InstrumentType::None: break;
                case InstrumentType::WaveformSynth: {
                    auto const wt = inst_id.Get<WaveformType>();
                    lua_pushinteger(lua, (lua_Integer)wt);
                    lua_setfield(lua, -2, "waveform_type");
                    break;
                }
                case InstrumentType::Sampler: {
                    auto const& sid = inst_id.Get<sample_lib::InstrumentId>();
                    if (auto const lib = sample_lib::LookupLibraryIdString(sid.library))
                        lua_pushlstring(lua, lib->data, lib->size);
                    else
                        lua_pushinteger(lua, (lua_Integer)sid.library);
                    lua_setfield(lua, -2, "library_id");
                    lua_pushlstring(lua, sid.inst_id.data, sid.inst_id.size);
                    lua_setfield(lua, -2, "instrument_id");
                    break;
                }
            }
            lua_settable(lua, -3);
        }
    }
    static void Read(lua_State* lua, InitialisedArray<InstrumentId, k_num_layers>& ids) {
        if (!lua_istable(lua, -1)) return;
        lua_pushnil(lua);
        while (lua_next(lua, -2) != 0) {
            if (lua_isinteger(lua, -2) && lua_istable(lua, -1)) {
                auto const layer_index = (u32)lua_tointeger(lua, -2) - 1;
                if (layer_index < k_num_layers) {
                    lua_getfield(lua, -1, "type");
                    if (lua_isinteger(lua, -1)) {
                        auto const inst_type = (InstrumentType)lua_tointeger(lua, -1);
                        switch (inst_type) {
                            case InstrumentType::None:
                                ids[layer_index] = InstrumentId {InstrumentType::None};
                                break;
                            case InstrumentType::WaveformSynth: {
                                lua_getfield(lua, -2, "waveform_type");
                                if (lua_isinteger(lua, -1)) {
                                    auto const wt = (WaveformType)lua_tointeger(lua, -1);
                                    ids[layer_index] = InstrumentId {wt};
                                }
                                lua_pop(lua, 1);
                                break;
                            }
                            case InstrumentType::Sampler: {
                                sample_lib::InstrumentId sid;
                                lua_getfield(lua, -2, "library_id");
                                if (lua_isinteger(lua, -1)) {
                                    sid.library = (sample_lib::LibraryId)lua_tointeger(lua, -1);
                                } else if (lua_isstring(lua, -1)) {
                                    size_t len;
                                    auto str = lua_tolstring(lua, -1, &len);
                                    sid.library = sample_lib::HashLibraryIdString({str, len});
                                }
                                lua_pop(lua, 1);
                                lua_getfield(lua, -2, "instrument_id");
                                if (lua_isstring(lua, -1)) {
                                    size_t len;
                                    auto str = lua_tolstring(lua, -1, &len);
                                    auto copy_len = Min(len, sid.inst_id.Capacity());
                                    dyn::Assign(sid.inst_id, {str, copy_len});
                                }
                                lua_pop(lua, 1);
                                ids[layer_index] = InstrumentId {Move(sid)};
                                break;
                            }
                        }
                    }
                    lua_pop(lua, 1);
                }
            }
            lua_pop(lua, 1);
        }
    }
};

struct FxOrderH {
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        TRY(fmt::FormatToWriter(out, "  {} = {{ [1] = EffectType, ... }}\n", name));
        return fmt::FormatToWriter(
            out,
            "    1-indexed list of {} EffectType integers, one per effect slot. The order of\n"
            "    integers in this list is the audio processing order. See --print-params-json\n"
            "    for the EffectType integer values.\n",
            k_num_effect_types);
    }
    static void Write(lua_State* lua, Array<EffectType, k_num_effect_types> const& order) {
        lua_newtable(lua);
        for (u16 i = 0u; i < k_num_effect_types; ++i) {
            lua_pushinteger(lua, i + 1);
            lua_pushinteger(lua, (lua_Integer)order[i]);
            lua_settable(lua, -3);
        }
    }
    static void Read(lua_State* lua, Array<EffectType, k_num_effect_types>& order) {
        if (!lua_istable(lua, -1)) return;
        lua_pushnil(lua);
        while (lua_next(lua, -2) != 0) {
            if (lua_isinteger(lua, -2) && lua_isinteger(lua, -1)) {
                auto const index = (u32)lua_tointeger(lua, -2) - 1;
                auto const fx = (u64)lua_tointeger(lua, -1);
                if (index < k_num_effect_types && fx < k_num_effect_types) order[index] = (EffectType)fx;
            }
            lua_pop(lua, 1);
        }
    }
};

struct FxVisibleH {
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        TRY(fmt::FormatToWriter(out, "  {} = {{ [1] = bool, ... }}\n", name));
        return fmt::FormatToWriter(
            out,
            "    1-indexed list of {} booleans, indexed by the EffectType integer (not by\n"
            "    slot position). True = effect's UI panel is visible.\n",
            k_num_effect_types);
    }
    static void Write(lua_State* lua, Bitset<k_num_effect_types> const& bits) {
        lua_newtable(lua);
        for (u16 i = 0u; i < k_num_effect_types; ++i) {
            lua_pushinteger(lua, i + 1);
            lua_pushboolean(lua, bits.Get(i));
            lua_settable(lua, -3);
        }
    }
    static void Read(lua_State* lua, Bitset<k_num_effect_types>& bits) {
        if (!lua_istable(lua, -1)) return;
        bits.ClearAll();
        lua_pushnil(lua);
        while (lua_next(lua, -2) != 0) {
            if (lua_isinteger(lua, -2) && lua_isboolean(lua, -1)) {
                auto const index = (u32)lua_tointeger(lua, -2) - 1;
                if (index < k_num_effect_types && lua_toboolean(lua, -1)) bits.Set(index);
            }
            lua_pop(lua, 1);
        }
    }
};

struct TagsH {
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        TRY(fmt::FormatToWriter(out, "  {} = {{ \"tag-name\", ... }}\n", name));
        return fmt::FormatToWriter(
            out,
            "    List of tag-name strings drawn from Floe's tag catalog. Unknown names are\n"
            "    silently ignored on read.\n");
    }
    static void Write(lua_State* lua, TagsBitset const& tags) {
        lua_newtable(lua);
        int tag_index = 1;
        tags.ForEachSetBit([&](usize bit) {
            auto const name = GetTagInfo((TagType)bit).name;
            lua_pushinteger(lua, tag_index++);
            lua_pushlstring(lua, name.data, name.size);
            lua_settable(lua, -3);
        });
    }
    static void Read(lua_State* lua, TagsBitset& tags) {
        if (!lua_istable(lua, -1)) return;
        tags.ClearAll();
        lua_pushnil(lua);
        while (lua_next(lua, -2) != 0) {
            if (lua_isstring(lua, -1)) {
                size_t len;
                auto str = lua_tolstring(lua, -1, &len);
                if (auto const t = LookupTagName({str, len})) tags.Set(ToInt(t->tag));
            }
            lua_pop(lua, 1);
        }
    }
};

struct MetadataH {
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        TRY(fmt::FormatToWriter(out, "  {} = {{ author = ..., description = ..., tags = ... }}\n", name));
        return fmt::FormatToWriter(out,
                                   "    .author      string\n"
                                   "    .description string\n"
                                   "    .tags        list of tag-name strings (see Floe's tag catalog)\n");
    }
    static void Write(lua_State* lua, StateMetadata const& m) {
        lua_newtable(lua);
        LuaWriter w {lua};
        w.Field("author", m.author, StringH {});
        w.Field("description", m.description, StringH {});
        w.Field("tags", m.tags, TagsH {});
    }
    static void Read(lua_State* lua, StateMetadata& m) {
        if (!lua_istable(lua, -1)) return;
        LuaReader r {lua};
        r.Field("author", m.author, StringH {});
        r.Field("description", m.description, StringH {});
        r.Field("tags", m.tags, TagsH {});
    }
};

struct IrIdH {
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        TRY(fmt::FormatToWriter(out, "  {} = nil  or  {{ library_id = ..., ir_id = \"...\" }}\n", name));
        return fmt::FormatToWriter(out,
                                   "    nil means no impulse response. Otherwise:\n"
                                   "      .library_id = \"Author/Library\" string or hashed integer.\n"
                                   "      .ir_id      = \"id\" string.\n");
    }
    static void Write(lua_State* lua, Optional<sample_lib::IrId> const& opt) {
        if (!opt.HasValue()) {
            lua_pushnil(lua);
            return;
        }
        auto const& ir_id = opt.Value();
        lua_newtable(lua);
        if (auto const lib = sample_lib::LookupLibraryIdString(ir_id.library))
            lua_pushlstring(lua, lib->data, lib->size);
        else
            lua_pushinteger(lua, (lua_Integer)ir_id.library);
        lua_setfield(lua, -2, "library_id");
        lua_pushlstring(lua, ir_id.ir_id.data, ir_id.ir_id.size);
        lua_setfield(lua, -2, "ir_id");
    }
    static void Read(lua_State* lua, Optional<sample_lib::IrId>& opt) {
        if (!lua_istable(lua, -1)) {
            opt = k_nullopt;
            return;
        }
        sample_lib::IrId ir_id;
        lua_getfield(lua, -1, "library_id");
        if (lua_isinteger(lua, -1)) {
            ir_id.library = (sample_lib::LibraryId)lua_tointeger(lua, -1);
        } else if (lua_isstring(lua, -1)) {
            size_t len;
            auto str = lua_tolstring(lua, -1, &len);
            ir_id.library = sample_lib::HashLibraryIdString({str, len});
        }
        lua_pop(lua, 1);
        lua_getfield(lua, -1, "ir_id");
        if (lua_isstring(lua, -1)) {
            size_t len;
            auto str = lua_tolstring(lua, -1, &len);
            auto copy_len = Min(len, ir_id.ir_id.Capacity());
            dyn::Assign(ir_id.ir_id, {str, copy_len});
        }
        lua_pop(lua, 1);
        opt = Move(ir_id);
    }
};

struct VelocityCurvePointsH {
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        TRY(fmt::FormatToWriter(out, "  {} = {{ [1] = {{ {{x=, y=, curve=}}, ... }}, ... }}\n", name));
        return fmt::FormatToWriter(
            out,
            "    1-indexed per layer ({} layers). Each layer holds an ordered list of\n"
            "    {{x, y, curve}} points defining the velocity-to-volume response curve.\n"
            "    Read clears and replaces the layer's points.\n",
            k_num_layers);
    }
    static void Write(lua_State* lua, Array<CurveMap::Points, k_num_layers> const& curves) {
        lua_newtable(lua);
        for (u16 i = 0u; i < k_num_layers; ++i) {
            lua_pushinteger(lua, i + 1);
            lua_newtable(lua);
            for (u16 j = 0u; j < curves[i].size; ++j) {
                lua_pushinteger(lua, j + 1);
                lua_newtable(lua);
                auto const& p = curves[i][j];
                lua_pushnumber(lua, (f64)p.x);
                lua_setfield(lua, -2, "x");
                lua_pushnumber(lua, (f64)p.y);
                lua_setfield(lua, -2, "y");
                lua_pushnumber(lua, (f64)p.curve);
                lua_setfield(lua, -2, "curve");
                lua_settable(lua, -3);
            }
            lua_settable(lua, -3);
        }
    }
    static void Read(lua_State* lua, Array<CurveMap::Points, k_num_layers>& curves) {
        if (!lua_istable(lua, -1)) return;
        lua_pushnil(lua);
        while (lua_next(lua, -2) != 0) {
            if (lua_isinteger(lua, -2) && lua_istable(lua, -1)) {
                auto const layer_index = (u32)lua_tointeger(lua, -2) - 1;
                if (layer_index < k_num_layers) {
                    dyn::Clear(curves[layer_index]);
                    lua_pushnil(lua);
                    while (lua_next(lua, -2) != 0) {
                        if (lua_istable(lua, -1)) {
                            CurveMap::Point point {};
                            lua_getfield(lua, -1, "x");
                            if (lua_isnumber(lua, -1)) point.x = (f32)lua_tonumber(lua, -1);
                            lua_pop(lua, 1);
                            lua_getfield(lua, -1, "y");
                            if (lua_isnumber(lua, -1)) point.y = (f32)lua_tonumber(lua, -1);
                            lua_pop(lua, 1);
                            lua_getfield(lua, -1, "curve");
                            if (lua_isnumber(lua, -1)) point.curve = (f32)lua_tonumber(lua, -1);
                            lua_pop(lua, 1);
                            if (curves[layer_index].size < curves[layer_index].Capacity())
                                dyn::AppendAssumeCapacity(curves[layer_index], point);
                        }
                        lua_pop(lua, 1);
                    }
                }
            }
            lua_pop(lua, 1);
        }
    }
};

struct HarmonyIntervalsH {
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        TRY(fmt::FormatToWriter(out, "  {} = {{ [1] = {{ semitone, ... }}, ... }}\n", name));
        return fmt::FormatToWriter(
            out,
            "    1-indexed per layer ({} layers). Each layer is a list of semitone integers\n"
            "    in the range [{}, {}]; out-of-range values are silently ignored on read.\n",
            k_num_layers,
            k_harmony_interval_min_semitone,
            k_harmony_interval_max_semitone);
    }
    static void Write(lua_State* lua, Array<HarmonyIntervalsBitset, k_num_layers> const& bits) {
        lua_newtable(lua);
        for (u16 i = 0u; i < k_num_layers; ++i) {
            lua_pushinteger(lua, i + 1);
            lua_newtable(lua);
            u16 entry_index = 1;
            bits[i].ForEachSetBit([&](usize bit) {
                lua_pushinteger(lua, entry_index++);
                lua_pushinteger(lua, HarmonyIntervalSemitones(bit));
                lua_settable(lua, -3);
            });
            lua_settable(lua, -3);
        }
    }
    static void Read(lua_State* lua, Array<HarmonyIntervalsBitset, k_num_layers>& bits) {
        if (!lua_istable(lua, -1)) return;
        lua_pushnil(lua);
        while (lua_next(lua, -2) != 0) {
            if (lua_isinteger(lua, -2) && lua_istable(lua, -1)) {
                auto const layer_index = (u32)lua_tointeger(lua, -2) - 1;
                if (layer_index < k_num_layers) {
                    bits[layer_index].ClearAll();
                    lua_pushnil(lua);
                    while (lua_next(lua, -2) != 0) {
                        if (lua_isinteger(lua, -1)) {
                            auto const semitone = (int)lua_tointeger(lua, -1);
                            if (semitone >= k_harmony_interval_min_semitone &&
                                semitone <= k_harmony_interval_max_semitone) {
                                bits[layer_index].Set(HarmonyIntervalBitIndex(semitone));
                            }
                        }
                        lua_pop(lua, 1);
                    }
                }
            }
            lua_pop(lua, 1);
        }
    }
};

struct ArpStepsH {
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        TRY(fmt::FormatToWriter(
            out,
            "  {} = {{ [1] = {{ [1] = {{velocity=, gate=, on=, tie=, interval=, note=}}, ... }}, ... }}\n",
            name));
        return fmt::FormatToWriter(
            out,
            "    1-indexed per layer ({} layers). Each layer is a 1-indexed list of exactly\n"
            "    {} step tables:\n"
            "      .velocity = number in [0,1]\n"
            "      .gate     = number in [0,1]\n"
            "      .on       = bool\n"
            "      .tie      = bool\n"
            "      .interval = signed integer (semitones)\n"
            "      .note     = integer in [0,127] (MIDI note)\n",
            k_num_layers,
            k_arp_max_steps);
    }
    static void Write(lua_State* lua, Array<Array<ArpStep, k_arp_max_steps>, k_num_layers> const& steps) {
        lua_newtable(lua);
        for (u16 i = 0u; i < k_num_layers; ++i) {
            lua_pushinteger(lua, i + 1);
            lua_newtable(lua);
            for (u16 j = 0u; j < k_arp_max_steps; ++j) {
                lua_pushinteger(lua, j + 1);
                lua_newtable(lua);
                auto const& step = steps[i][j];
                lua_pushnumber(lua, (f64)step.Velocity01());
                lua_setfield(lua, -2, "velocity");
                lua_pushnumber(lua, (f64)step.Gate01());
                lua_setfield(lua, -2, "gate");
                lua_pushboolean(lua, step.on);
                lua_setfield(lua, -2, "on");
                lua_pushboolean(lua, step.tie);
                lua_setfield(lua, -2, "tie");
                lua_pushinteger(lua, (lua_Integer)step.interval);
                lua_setfield(lua, -2, "interval");
                lua_pushinteger(lua, (lua_Integer)step.note);
                lua_setfield(lua, -2, "note");
                lua_settable(lua, -3);
            }
            lua_settable(lua, -3);
        }
    }
    static void Read(lua_State* lua, Array<Array<ArpStep, k_arp_max_steps>, k_num_layers>& steps) {
        if (!lua_istable(lua, -1)) return;
        lua_pushnil(lua);
        while (lua_next(lua, -2) != 0) {
            if (lua_isinteger(lua, -2) && lua_istable(lua, -1)) {
                auto const layer_index = (u32)lua_tointeger(lua, -2) - 1;
                if (layer_index < k_num_layers) {
                    lua_pushnil(lua);
                    while (lua_next(lua, -2) != 0) {
                        if (lua_isinteger(lua, -2) && lua_istable(lua, -1)) {
                            auto const step_index = (u32)lua_tointeger(lua, -2) - 1;
                            if (step_index < k_arp_max_steps) {
                                auto& step = steps[layer_index][step_index];
                                lua_getfield(lua, -1, "velocity");
                                if (lua_isnumber(lua, -1))
                                    step.velocity = ArpStep::From01((f32)lua_tonumber(lua, -1));
                                lua_pop(lua, 1);
                                lua_getfield(lua, -1, "gate");
                                if (lua_isnumber(lua, -1))
                                    step.gate = ArpStep::From01((f32)lua_tonumber(lua, -1));
                                lua_pop(lua, 1);
                                lua_getfield(lua, -1, "on");
                                if (lua_isboolean(lua, -1)) step.on = lua_toboolean(lua, -1);
                                lua_pop(lua, 1);
                                lua_getfield(lua, -1, "tie");
                                if (lua_isboolean(lua, -1)) step.tie = lua_toboolean(lua, -1);
                                lua_pop(lua, 1);
                                lua_getfield(lua, -1, "interval");
                                if (lua_isinteger(lua, -1)) step.interval = (s8)lua_tointeger(lua, -1);
                                lua_pop(lua, 1);
                                lua_getfield(lua, -1, "note");
                                if (lua_isinteger(lua, -1)) {
                                    auto const n = lua_tointeger(lua, -1);
                                    if (n >= 0 && n <= 127) step.note = (u7)n;
                                }
                                lua_pop(lua, 1);
                            }
                        }
                        lua_pop(lua, 1);
                    }
                }
            }
            lua_pop(lua, 1);
        }
    }
};

struct SliceArpConfigsH {
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        TRY(fmt::FormatToWriter(out, "  {} = {{ [1] = {{start_offset=, loop_length=}}, ... }}\n", name));
        return fmt::FormatToWriter(out,
                                   "    1-indexed per layer ({} layers). Slice arpeggiator config:\n"
                                   "      .start_offset = u8\n"
                                   "      .loop_length  = u8\n",
                                   k_num_layers);
    }
    static void Write(lua_State* lua, Array<SliceArpConfig, k_num_layers> const& cfgs) {
        lua_newtable(lua);
        for (u16 i = 0u; i < k_num_layers; ++i) {
            lua_pushinteger(lua, i + 1);
            lua_newtable(lua);
            auto const& cfg = cfgs[i];
            lua_pushinteger(lua, (lua_Integer)cfg.start_offset);
            lua_setfield(lua, -2, "start_offset");
            lua_pushinteger(lua, (lua_Integer)cfg.loop_length);
            lua_setfield(lua, -2, "loop_length");
            lua_settable(lua, -3);
        }
    }
    static void Read(lua_State* lua, Array<SliceArpConfig, k_num_layers>& cfgs) {
        if (!lua_istable(lua, -1)) return;
        lua_pushnil(lua);
        while (lua_next(lua, -2) != 0) {
            if (lua_isinteger(lua, -2) && lua_istable(lua, -1)) {
                auto const layer_index = (u32)lua_tointeger(lua, -2) - 1;
                if (layer_index < k_num_layers) {
                    auto& cfg = cfgs[layer_index];
                    lua_getfield(lua, -1, "start_offset");
                    if (lua_isinteger(lua, -1)) cfg.start_offset = (u8)lua_tointeger(lua, -1);
                    lua_pop(lua, 1);
                    lua_getfield(lua, -1, "loop_length");
                    if (lua_isinteger(lua, -1)) cfg.loop_length = (u8)lua_tointeger(lua, -1);
                    lua_pop(lua, 1);
                }
            }
            lua_pop(lua, 1);
        }
    }
};

struct MacroNamesH {
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        TRY(fmt::FormatToWriter(out, "  {} = {{ [1] = \"...\", ... }}\n", name));
        return fmt::FormatToWriter(out,
                                   "    1-indexed list of {} macro display-name strings.\n",
                                   k_num_macros);
    }
    static void Write(lua_State* lua, MacroNames const& names) {
        lua_newtable(lua);
        for (u16 i = 0u; i < k_num_macros; ++i) {
            lua_pushinteger(lua, i + 1);
            lua_pushlstring(lua, names[i].data, names[i].size);
            lua_settable(lua, -3);
        }
    }
    static void Read(lua_State* lua, MacroNames& names) {
        if (!lua_istable(lua, -1)) return;
        lua_pushnil(lua);
        while (lua_next(lua, -2) != 0) {
            if (lua_isinteger(lua, -2) && lua_isstring(lua, -1)) {
                auto const macro_index = (u32)lua_tointeger(lua, -2) - 1;
                if (macro_index < k_num_macros) {
                    size_t len;
                    auto str = lua_tolstring(lua, -1, &len);
                    auto copy_len = Min(len, names[macro_index].Capacity());
                    dyn::Assign(names[macro_index], {str, copy_len});
                }
            }
            lua_pop(lua, 1);
        }
    }
};

struct MacroDestinationsH {
    static ErrorCodeOr<void> WriteHelp(Writer& out, String name) {
        TRY(fmt::FormatToWriter(out,
                                "  {} = {{ [1] = {{ {{param_index=\"...\", value=}}, ... }}, ... }}\n",
                                name));
        return fmt::FormatToWriter(
            out,
            "    1-indexed per macro ({} macros). Each macro is a packed list of up to {}\n"
            "    destination tables:\n"
            "      .param_index = stable id_string (same key as in param_values)\n"
            "      .value       = number from -1 to 1. With the macro at m (0 to 1), the param's\n"
            "                     linear value gets sign(value) * value^2 * (linear max - min) * m\n"
            "                     added, then is clamped to its linear range. Contributions from\n"
            "                     every destination on the same param add together. Use\n"
            "                     macro_destination_range() and macro_destination_value() rather\n"
            "                     than computing this by hand.\n",
            k_num_macros,
            k_max_macro_destinations);
    }
    static void Write(lua_State* lua, MacroDestinations const& dests) {
        lua_newtable(lua);
        for (u16 i = 0u; i < k_num_macros; ++i) {
            lua_pushinteger(lua, i + 1);
            lua_newtable(lua);
            // Array is null-terminated and packed.
            for (u16 j = 0u; j < dests[i].Size(); ++j) {
                auto const& dest = dests[i].items[j];
                lua_pushinteger(lua, j + 1);
                lua_newtable(lua);
                auto const& id_str = k_param_descriptors[ToInt(*dest.param_index)].id_string;
                lua_pushlstring(lua, id_str.data, id_str.size);
                lua_setfield(lua, -2, "param_index");
                lua_pushnumber(lua, (f64)dest.value);
                lua_setfield(lua, -2, "value");
                lua_settable(lua, -3);
            }
            lua_settable(lua, -3);
        }
    }
    static void Read(lua_State* lua, MacroDestinations& dests) {
        if (!lua_istable(lua, -1)) return;
        lua_pushnil(lua);
        while (lua_next(lua, -2) != 0) {
            if (lua_isinteger(lua, -2) && lua_istable(lua, -1)) {
                auto const macro_index = (u32)lua_tointeger(lua, -2) - 1;
                if (macro_index < k_num_macros) {
                    dests[macro_index] = {};
                    usize dest_index = 0;
                    lua_pushnil(lua);
                    while (lua_next(lua, -2) != 0) {
                        if (lua_istable(lua, -1) && dest_index < k_max_macro_destinations) {
                            MacroDestination dest {};
                            lua_getfield(lua, -1, "param_index");
                            if (lua_isstring(lua, -1)) {
                                size_t len;
                                auto const str = lua_tolstring(lua, -1, &len);
                                if (auto const param_index = FindParamByIdString({str, len}))
                                    dest.param_index = *param_index;
                            }
                            lua_pop(lua, 1);
                            lua_getfield(lua, -1, "value");
                            if (lua_isnumber(lua, -1)) dest.value = (f32)lua_tonumber(lua, -1);
                            lua_pop(lua, 1);
                            dests[macro_index].items[dest_index++] = dest;
                        }
                        lua_pop(lua, 1);
                    }
                }
            }
            lua_pop(lua, 1);
        }
    }
};

// macro_destination_range(preset, macro, destination) -> {at_0 = value, at_100 = value}
static int LuaMacroDestinationRange(lua_State* lua) {
    luaL_checktype(lua, 1, LUA_TTABLE);
    auto const macro_number = luaL_checkinteger(lua, 2);
    auto const destination_number = luaL_checkinteger(lua, 3);

    auto param_values = DefaultStateSnapshot().param_values;
    lua_getfield(lua, 1, "param_values");
    ParamValuesH::Read(lua, param_values);
    lua_pop(lua, 1);

    MacroDestinations macro_destinations {};
    lua_getfield(lua, 1, "macro_destinations");
    MacroDestinationsH::Read(lua, macro_destinations);
    lua_pop(lua, 1);

    if (macro_number < 1 || macro_number > k_num_macros)
        return luaL_error(lua, "macro out of range: %d", (int)macro_number);
    auto const macro_index = (u8)(macro_number - 1);
    if (destination_number < 1 || (usize)destination_number > macro_destinations[macro_index].Size())
        return luaL_error(lua, "macro %d has no destination %d", (int)macro_number, (int)destination_number);
    auto const destination_index = (u8)(destination_number - 1);

    auto const range =
        UnclampedMacroDestinationRange(param_values, macro_destinations, macro_index, destination_index);
    auto const& descriptor =
        k_param_descriptors[ToInt(*macro_destinations[macro_index].items[destination_index].param_index)];
    auto const& linear_range = descriptor.linear_range;

    lua_newtable(lua);
    PushParamValue(lua, descriptor, Clamp(range.at_0, linear_range.min, linear_range.max));
    lua_setfield(lua, -2, "at_0");
    PushParamValue(lua, descriptor, Clamp(range.at_100, linear_range.min, linear_range.max));
    lua_setfield(lua, -2, "at_100");
    return 1;
}

// macro_destination_value(id_string, from, to) -> number
static int LuaMacroDestinationValue(lua_State* lua) {
    auto const& descriptor = CheckParamArg(lua, 1);
    auto const from = CheckParamValueArg(lua, 2, descriptor);
    auto const to = CheckParamValueArg(lua, 3, descriptor);
    auto const amount = (to - from) / descriptor.linear_range.Delta();
    lua_pushnumber(lua, (f64)MacroDestination::ValueFromProjected(amount));
    return 1;
}

void RegisterParamLuaFunctions(lua_State* lua) {
    lua_register(lua, "param_to_linear", LuaParamToLinear);
    lua_register(lua, "param_from_linear", LuaParamFromLinear);
    lua_register(lua, "param_linear_range", LuaParamLinearRange);
    lua_register(lua, "macro_destination_range", LuaMacroDestinationRange);
    lua_register(lua, "macro_destination_value", LuaMacroDestinationValue);
}

String LuaErrorMessage(lua_State* lua) {
    if (lua_type(lua, -1) != LUA_TSTRING) return "(non-string error value)"_s;
    size_t size;
    auto const str = lua_tolstring(lua, -1, &size);
    return {str, size};
}

ErrorCodeOr<void> RegisterJsonGlobal(lua_State* lua) {
    auto const data = EmbeddedJsonLua();
    if (luaL_loadbuffer(lua, (char const*)data.data, data.size, "json.lua") != LUA_OK) {
        StdPrintF(StdStream::Err, "Error: failed to load json.lua: {}\n", LuaErrorMessage(lua));
        return ErrorCode {CommonError::InvalidFileFormat};
    }
    if (lua_pcall(lua, 0, 1, 0) != LUA_OK) {
        StdPrintF(StdStream::Err, "Error: failed to run json.lua: {}\n", LuaErrorMessage(lua));
        return ErrorCode {CommonError::InvalidFileFormat};
    }
    lua_setglobal(lua, "json");
    return k_success;
}

// One declaration drives both directions. Adding a new field means: write one handler, add one line here.
template <typename V, typename S>
static void VisitPreset(V& v, S& s) {
    v.Field("param_values", s.param_values, ParamValuesH {});
    v.Field("inst_ids", s.inst_ids, InstIdsH {});
    v.Field("fx_order", s.fx_order, FxOrderH {});
    v.Field("fx_visible", s.fx_visible, FxVisibleH {});
    v.Field("metadata", s.metadata, MetadataH {});
    v.Field("instance_id", s.extras.instance_id, StringH {});
    v.Field("preset_uuid", s.extras.preset_uuid, IntH<u64> {});
    v.Field("ir_id", s.ir_id, IrIdH {});
    v.Field("velocity_curve_points", s.velocity_curve_points, VelocityCurvePointsH {});
    v.Field("harmony_intervals", s.harmony_intervals, HarmonyIntervalsH {});
    v.Field("arp_steps", s.arp_steps, ArpStepsH {});
    v.Field("slice_arp_configs", s.slice_arp_configs, SliceArpConfigsH {});
    v.Field("macro_names", s.macro_names, MacroNamesH {});
    v.Field("macro_destinations", s.macro_destinations, MacroDestinationsH {});
}

void BuildPresetLuaTable(lua_State* lua,
                         StateSnapshot const& preset_state,
                         BuildPresetLuaTableOptions options) {
    lua_newtable(lua);
    LuaWriter w {lua};
    VisitPreset(w, preset_state);
    if (options.file_versions.HasValue()) {
        ArenaAllocatorWithInlineStorage<64> arena {Malloc::Instance()};
        auto const floe_str = fmt::Format(arena, "{}", options.file_versions->floe_version);
        lua_pushlstring(lua, floe_str.data, floe_str.size);
        lua_setfield(lua, -2, "floe_version");
        lua_pushinteger(lua, options.file_versions->state_version);
        lua_setfield(lua, -2, "state_version");
    }
    lua_setglobal(lua, options.global_name);
}

void ExtractPresetFromLuaTable(lua_State* lua, int table_index, StateSnapshot& preset_state) {
    lua_pushvalue(lua, table_index); // duplicate the preset table to the top so Field reads from -1
    LuaReader r {lua};
    VisitPreset(r, preset_state);
    lua_pop(lua, 1);
}

// Help visitor: each Field call dispatches to the handler's WriteHelp, which writes a section
// describing that field's shape. The value argument is required by the Visit template but ignored. The
// visitor can't return errors, so the first one is kept and later fields are skipped.
struct LuaHelpWriter {
    Writer& out;
    ErrorCodeOr<void> result = k_success;
    template <typename T, typename H>
    void Field(char const* name, T const&, H) {
        if (result.HasError()) return;
        result = H::WriteHelp(out, FromNullTerminated(name));
        if (result.HasError()) return;
        result = out.WriteChar('\n');
    }
};

ErrorCodeOr<void> WritePresetLuaTableShape(Writer& out) {
    TRY(fmt::FormatToWriter(
        out,
        "The 'preset' Lua table has the following top-level fields. Read access returns the\n"
        "current value; write access updates the preset when --script-file runs without\n"
        "--read-only. Tables are 1-indexed (Lua convention). Unknown keys are ignored.\n\n"));
    auto dummy = DefaultStateSnapshot();
    LuaHelpWriter w {out};
    VisitPreset(w, dummy);
    TRY(w.result);
    return fmt::FormatToWriter(
        out,
        "floe_version (string, read-only): the Floe version that wrote the file (e.g.\n"
        "  \"1.4.2\"). \"0.0.0\" for very old files written before this was recorded, and\n"
        "  for files written by Mirage.\n"
        "state_version (integer, read-only): the underlying state schema version. Writes\n"
        "  to either field are ignored.\n\n");
}

ErrorCodeOr<void> WriteParamsJson(Writer& out) {
    ArenaAllocatorWithInlineStorage<512> arena {PageAllocator::Instance()};
    json::WriteContext ctx {.out = out, .add_whitespace = true};
    TRY(json::WriteObjectBegin(ctx));

    TRY(json::WriteKeyArrayBegin(ctx, "params"));
    for (auto const i : Range<u16>(k_num_parameters)) {
        auto const& d = k_param_descriptors[i];
        TRY(json::WriteObjectBegin(ctx));
        TRY(json::WriteKeyValue(ctx, "id_string", d.id_string));
        TRY(json::WriteKeyValue(ctx, "name", d.name));
        if (d.tooltip.size) TRY(json::WriteKeyValue(ctx, "description", d.tooltip));
        if (d.flags.legacy) TRY(json::WriteKeyValue(ctx, "legacy", true));

        auto write_display = [&](String key, f32 linear) -> ErrorCodeOr<void> {
            if (auto const formatted = d.LinearValueToString(linear))
                TRY(json::WriteKeyValue(ctx, key, (String)*formatted));
            else
                TRY(json::WriteKeyValue(ctx, key, fmt::Format(arena, "{g}", d.ProjectValue(linear))));
            return k_success;
        };
        TRY(write_display("default", d.default_linear_value));
        TRY(write_display("min", d.linear_range.min));
        TRY(write_display("max", d.linear_range.max));

        TRY(json::WriteObjectEnd(ctx));
    }
    TRY(json::WriteArrayEnd(ctx));

    TRY(json::WriteKeyObjectBegin(ctx, "enums"));

    TRY(json::WriteKeyArrayBegin(ctx, "InstrumentType"));
    for (auto const v :
         Array {InstrumentType::None, InstrumentType::WaveformSynth, InstrumentType::Sampler}) {
        TRY(json::WriteObjectBegin(ctx));
        TRY(json::WriteKeyValue(ctx, "value", (int)v));
        String name = "";
        switch (v) {
            case InstrumentType::None: name = "None"_s; break;
            case InstrumentType::WaveformSynth: name = "WaveformSynth"_s; break;
            case InstrumentType::Sampler: name = "Sampler"_s; break;
        }
        TRY(json::WriteKeyValue(ctx, "name", name));
        TRY(json::WriteObjectEnd(ctx));
    }
    TRY(json::WriteArrayEnd(ctx));

    TRY(json::WriteKeyArrayBegin(ctx, "WaveformType"));
    for (auto const wt : Range<u16>((u16)WaveformType::Count)) {
        TRY(json::WriteObjectBegin(ctx));
        TRY(json::WriteKeyValue(ctx, "value", (int)wt));
        TRY(json::WriteKeyValue(ctx, "name", k_waveform_type_names[wt]));
        TRY(json::WriteObjectEnd(ctx));
    }
    TRY(json::WriteArrayEnd(ctx));

    TRY(json::WriteKeyArrayBegin(ctx, "EffectType"));
    for (auto const fx : Range<u16>(k_num_effect_types)) {
        TRY(json::WriteObjectBegin(ctx));
        TRY(json::WriteKeyValue(ctx, "value", (int)fx));
        TRY(json::WriteKeyValue(ctx, "name", k_effect_info[fx].name));
        TRY(json::WriteObjectEnd(ctx));
    }
    TRY(json::WriteArrayEnd(ctx));

    TRY(json::WriteObjectEnd(ctx));
    TRY(json::WriteObjectEnd(ctx));
    return k_success;
}

// Tests
// ============================================================

// The codec uses stable id_string keys with full-precision display-string values ("-12.00000 dB",
// "50.00000%", "Sine"), so round-trips are lossless in projected-value space.
//
// These tests bypass file I/O, so legacy→modern adaptation (AdaptNewerParams) does not apply; they verify
// the codec layer in isolation.

enum class RoundTripVia : u8 { LuaTable, Json };

static ErrorCodeOr<void>
RoundTrip(tests::Tester& tester, StateSnapshot const& original, RoundTripVia via = RoundTripVia::LuaTable) {
    auto lua = luaL_newstate();
    DEFER { lua_close(lua); };

    BuildPresetLuaTable(lua, original, {});

    switch (via) {
        case RoundTripVia::LuaTable: break;
        case RoundTripVia::Json: {
            luaL_openlibs(lua);
            TRY(RegisterJsonGlobal(lua));
            constexpr auto k_script = "preset = json.decode(json.encode(preset))"_s;
            if (luaL_loadbuffer(lua, k_script.data, k_script.size, "json-round-trip") != LUA_OK ||
                lua_pcall(lua, 0, 0, 0) != LUA_OK) {
                tester.log.Error("json round-trip failed: {}", LuaErrorMessage(lua));
                return ErrorCode {CommonError::InvalidFileFormat};
            }
            break;
        }
    }

    // Starting from defaults (as apply-json does) means a field the reader skips shows up as a diff.
    auto roundtripped = ({
        StateSnapshot s;
        switch (via) {
            case RoundTripVia::LuaTable: s = original; break;
            case RoundTripVia::Json:
                s = DefaultStateSnapshot();
                // Param display strings are rounded; the reader's epsilon guard only absorbs that when
                // compared against the original values.
                s.param_values = original.param_values;
                break;
        }
        s;
    });
    lua_getglobal(lua, "preset");
    ExtractPresetFromLuaTable(lua, -1, roundtripped);
    lua_pop(lua, 1);

    // Params are stored as ~7 significant figure projected values, so distinct linear values that project
    // to nearly the same value (e.g. near the flat split of a LinearThenExponential curve) legitimately
    // collapse. Likewise, volumes below the -80 dB silence floor are written as "-∞" and read back as 0.
    for (auto const i : Range<u16>(k_num_parameters)) {
        auto const& d = k_param_descriptors[i];
        auto const original_projected = d.ProjectValue(original.param_values[i]);
        auto const roundtripped_projected = d.ProjectValue(roundtripped.param_values[i]);
        auto const projected_range_delta =
            d.projection ? d.projection->range.Delta() : d.linear_range.Delta();
        auto const collapsed_to_silence = d.display_format == ParamDisplayFormat::VolumeAmp &&
                                          original_projected <= k_silence_amp_80 &&
                                          roundtripped_projected == 0;
        if (Abs(roundtripped_projected - original_projected) <= projected_range_delta * 0.00001f ||
            collapsed_to_silence)
            roundtripped.param_values[i] = original.param_values[i];
    }

    if (roundtripped != original) {
        AllocatingWriter diff {tester.scratch_arena};
        TRY(WriteDiffDescription(diff.writer, original, roundtripped));
        tester.log.Error("round-trip diff:\n{}", diff.WrittenString());
        for (auto const i : Range<u16>(k_num_parameters)) {
            if (roundtripped.param_values[i] != original.param_values[i]) {
                auto const& d = k_param_descriptors[i];
                tester.log.Error("  {} orig={} round={}",
                                 d.id_string,
                                 original.param_values[i],
                                 roundtripped.param_values[i]);
            }
        }
        return ErrorCode {CommonError::InvalidFileFormat};
    }
    return k_success;
}

TEST_CASE(TestPresetLuaCodecRoundTripDefault) {
    auto const original = DefaultStateSnapshot();
    TRY(RoundTrip(tester, original));
    return k_success;
}

static StateSnapshot PopulatedSnapshot(u64 seed) {
    auto s = DefaultStateSnapshot();
    auto random_seed = seed;

    // Vary every parameter to a non-default linear value within its declared range.
    for (auto const i : Range<u16>(k_num_parameters)) {
        auto const& d = k_param_descriptors[i];
        auto const mix = RandomFloat01<f32>(random_seed);
        auto const range = d.linear_range;
        auto const span = range.max - range.min;
        auto const target_linear = ({
            auto v = Clamp(d.default_linear_value + ((mix - 0.5f) * 0.4f * span), range.min, range.max);
            switch (d.value_type) {
                case ParamValueType::Float: break;
                case ParamValueType::Menu:
                case ParamValueType::Bool:
                case ParamValueType::Int: v = Round(v); break;
            }
            v;
        });
        s.param_values[i] = target_linear;
    }

    // fx_order: reverse so it's not the default identity.
    for (auto const i : Range<u16>(k_num_effect_types))
        s.fx_order[i] = (EffectType)((k_num_effect_types - 1) - i);
    for (auto const i : Range<u16>(k_num_effect_types))
        if ((i & 1) == 0) s.fx_visible.Set(i);

    // instruments: one None, one WaveformSynth, then alternate by layer count.
    for (auto const layer : Range<u16>(k_num_layers)) {
        switch (layer % 3) {
            case 0: s.inst_ids[layer] = InstrumentId {InstrumentType::None}; break;
            case 1: s.inst_ids[layer] = InstrumentId {WaveformType::Sine}; break;
            case 2: {
                sample_lib::InstrumentId sid;
                sid.library = sample_lib::HashLibraryIdString("Test Author/Test Library"_s);
                dyn::Assign(sid.inst_id, "test_instrument"_s);
                s.inst_ids[layer] = InstrumentId {Move(sid)};
                break;
            }
        }
    }

    // metadata
    dyn::Assign(s.metadata.author, "Author Name"_s);
    dyn::Assign(s.metadata.description, "A description with unicode: \xe2\x9c\x93"_s);
    s.metadata.tags.Set(0);
    if (ToInt(TagType::Count) > 4) s.metadata.tags.Set(4);

    dyn::Assign(s.extras.instance_id, "instance-123"_s);
    s.extras.preset_uuid = 0x0123456789abcdefull;

    // ir_id
    {
        sample_lib::IrId ir;
        // Unregistered, so it's written as a raw 64-bit integer rather than an "Author/Library" string.
        ir.library = sample_lib::HashLibraryIdStringWithoutRegistration("Unregistered Reverb Library"_s);
        dyn::Assign(ir.ir_id, "hall1"_s);
        s.ir_id = Move(ir);
    }

    // velocity curve points
    for (auto const layer : Range<u16>(k_num_layers)) {
        dyn::Clear(s.velocity_curve_points[layer]);
        dyn::Append(s.velocity_curve_points[layer], CurveMap::Point {0.0f, 0.0f, 0.0f});
        dyn::Append(s.velocity_curve_points[layer], CurveMap::Point {0.5f, 0.7f, 0.25f});
        dyn::Append(s.velocity_curve_points[layer], CurveMap::Point {1.0f, 1.0f, -0.1f});
    }

    // harmony intervals
    for (auto const layer : Range<u16>(k_num_layers)) {
        s.harmony_intervals[layer].ClearAll();
        s.harmony_intervals[layer].Set(HarmonyIntervalBitIndex(0));
        s.harmony_intervals[layer].Set(HarmonyIntervalBitIndex(7));
        s.harmony_intervals[layer].Set(HarmonyIntervalBitIndex(-5));
    }

    // arp steps
    for (auto const layer : Range<u16>(k_num_layers)) {
        for (auto const step : Range<u16>(k_arp_max_steps)) {
            auto& a = s.arp_steps[layer][step];
            a.velocity = ArpStep::From01(0.5f + ((step % 5) * 0.07f));
            a.gate = ArpStep::From01(0.3f + ((step % 3) * 0.2f));
            a.on = (step % 2) == 0;
            a.tie = (step % 4) == 3;
            a.interval = (s8)((step % 7) - 3);
            a.note = (u7)((60 + step) & 0x7f);
        }
    }

    // slice arp configs
    for (auto const layer : Range<u16>(k_num_layers)) {
        s.slice_arp_configs[layer].start_offset = (u8)(2 + layer);
        s.slice_arp_configs[layer].loop_length = (u8)(4 + layer);
    }

    // macro names
    for (auto const i : Range<u16>(k_num_macros))
        fmt::Assign(s.macro_names[i], "macro-{}"_s, i);

    // macro destinations: route macro 0 to first two non-legacy params.
    {
        u16 placed = 0;
        for (auto const i : Range<u16>(k_num_parameters)) {
            if (placed >= 2) break;
            auto const& d = k_param_descriptors[i];
            if (ContainsSpan(d.id_string, "legacy"_s)) continue;
            s.macro_destinations[0].items[placed] = MacroDestination {
                .param_index = ParamIndex {i},
                .value = 0.5f + ((f32)placed * 0.1f),
            };
            ++placed;
        }
    }

    return s;
}

TEST_CASE(TestPresetLuaCodecRoundTripPopulated) {
    auto const original = PopulatedSnapshot(tester.random_seed);
    TRY(RoundTrip(tester, original));
    return k_success;
}

TEST_CASE(TestPresetLuaCodecRoundTripJson) {
    auto const original = PopulatedSnapshot(tester.random_seed);
    TRY(RoundTrip(tester, original, RoundTripVia::Json));
    return k_success;
}

static Optional<f64> EvalLuaNumber(tests::Tester& tester, lua_State* lua, char const* expression) {
    Array<char, 512> source_storage;
    FixedWriter source_writer {source_storage};
    auto _ = fmt::FormatToWriter(source_writer.writer, "return {}", FromNullTerminated(expression));
    auto const source = source_writer.WrittenString();
    if (luaL_loadbuffer(lua, source.data, source.size, "test") != LUA_OK ||
        lua_pcall(lua, 0, 1, 0) != LUA_OK) {
        tester.log.Debug("{}: {}", expression, LuaErrorMessage(lua));
        lua_pop(lua, 1);
        return k_nullopt;
    }
    auto const result = lua_tonumber(lua, -1);
    lua_pop(lua, 1);
    return result;
}

TEST_CASE(TestParamLuaFunctions) {
    auto lua = luaL_newstate();
    DEFER { lua_close(lua); };
    luaL_openlibs(lua);
    RegisterParamLuaFunctions(lua);

    auto const eval_number = [&](char const* expression) { return EvalLuaNumber(tester, lua, expression); };

    auto const& cutoff =
        k_param_descriptors[ToInt(ParamIndexFromLayerParamIndex(0, LayerParamIndex::FilterCutoff))];
    auto const expected = *cutoff.LineariseValue(60, true);

    auto const from_string = eval_number("param_to_linear('layer1.filter.cutoff', '60 Hz')");
    REQUIRE(from_string);
    CHECK_APPROX_EQ(*from_string, (f64)expected, 0.00001);

    auto const from_number = eval_number("param_to_linear('layer1.filter.cutoff', 60)");
    REQUIRE(from_number);
    CHECK_APPROX_EQ(*from_number, (f64)expected, 0.00001);

    auto const range_max = eval_number("param_linear_range('layer1.filter.cutoff').max");
    REQUIRE(range_max);
    CHECK_EQ(*range_max, (f64)cutoff.linear_range.max);

    auto const round_trip = eval_number(
        "param_to_linear('layer1.filter.cutoff', param_from_linear('layer1.filter.cutoff', 0.3))");
    REQUIRE(round_trip);
    CHECK_APPROX_EQ(*round_trip, 0.3, 0.00001);

    auto const clamped =
        eval_number("param_to_linear('layer1.filter.cutoff', param_from_linear('layer1.filter.cutoff', 5))");
    REQUIRE(clamped);
    CHECK_APPROX_EQ(*clamped, (f64)cutoff.linear_range.max, 0.00001);

    CHECK(!eval_number("param_from_linear('layer1.filter.cutoff', 'not a number')"));
    CHECK(!eval_number("param_to_linear('no.such.param', 1)"));
    CHECK(!eval_number("param_to_linear('layer1.filter.cutoff', 'not a value')"));
    CHECK(!eval_number("param_linear_range('no.such.param')"));
    return k_success;
}

TEST_CASE(TestMacroLuaFunctions) {
    auto lua = luaL_newstate();
    DEFER { lua_close(lua); };
    luaL_openlibs(lua);
    RegisterParamLuaFunctions(lua);

    auto const eval_number = [&](char const* expression) { return EvalLuaNumber(tester, lua, expression); };

    auto const lfo_amount = ParamIndexFromLayerParamIndex(0, LayerParamIndex::LfoAmount);
    auto const volume = ParamIndexFromLayerParamIndex(0, LayerParamIndex::Volume);

    auto state = DefaultStateSnapshot();
    state.LinearParam(lfo_amount) = 0.3f;
    state.LinearParam(k_macro_params[0]) = 0;
    state.macro_destinations[0].items[0] = {.param_index = volume, .value = 0.5f};
    state.macro_destinations[0].items[1] = {.param_index = lfo_amount,
                                            .value = MacroDestination::ValueFromProjected(-0.4f)};
    state.macro_destinations[1].items[0] = {.param_index = lfo_amount,
                                            .value = MacroDestination::ValueFromProjected(0.4f)};
    BuildPresetLuaTable(lua, state, {});

    // The sweep is scaled by the linear range width (2 for a bidirectional percent).
    auto const at_0 =
        eval_number("param_to_linear('layer1.lfo.amount', macro_destination_range(preset, 1, 2).at_0)");
    REQUIRE(at_0);
    CHECK_APPROX_EQ(*at_0, 0.3, 0.0001);
    auto const at_100 =
        eval_number("param_to_linear('layer1.lfo.amount', macro_destination_range(preset, 1, 2).at_100)");
    REQUIRE(at_100);
    CHECK_APPROX_EQ(*at_100, -0.5, 0.0001);

    // Other macros are held at their current position.
    auto const offset_at_0 = eval_number("(function() preset.param_values['macro.1'] = 0.5 "
                                         "return param_to_linear('layer1.lfo.amount', "
                                         "macro_destination_range(preset, 2, 1).at_0) end)()");
    REQUIRE(offset_at_0);
    CHECK_APPROX_EQ(*offset_at_0, -0.1, 0.0001);

    // Clamped to the param's range.
    auto const fully_clamped = eval_number("(function() preset.param_values['layer1.lfo.amount'] = '80%' "
                                           "return param_to_linear('layer1.lfo.amount', "
                                           "macro_destination_range(preset, 2, 1).at_100) end)()");
    REQUIRE(fully_clamped);
    CHECK_APPROX_EQ(*fully_clamped, 1.0, 0.0001);

    auto const value = eval_number("macro_destination_value('layer1.lfo.amount', '30%', -0.5)");
    REQUIRE(value);
    CHECK_APPROX_EQ(*value, (f64)MacroDestination::ValueFromProjected(-0.4f), 0.0001);

    CHECK(!eval_number("macro_destination_range(preset, 0, 1).at_0"));
    CHECK(!eval_number("macro_destination_range(preset, 5, 1).at_0"));
    CHECK(!eval_number("macro_destination_range(preset, 1, 3).at_0"));
    CHECK(!eval_number("macro_destination_range(nil, 1, 1).at_0"));
    CHECK(!eval_number("macro_destination_value('no.such.param', 0, 1)"));
    CHECK(!eval_number("macro_destination_value('layer1.lfo.amount', 'not a value', 1)"));
    return k_success;
}

TEST_REGISTRATION(RegisterPresetLuaCodecTests) {
    REGISTER_TEST(TestPresetLuaCodecRoundTripDefault);
    REGISTER_TEST(TestPresetLuaCodecRoundTripPopulated);
    REGISTER_TEST(TestPresetLuaCodecRoundTripJson);
    REGISTER_TEST(TestParamLuaFunctions);
    REGISTER_TEST(TestMacroLuaFunctions);
}
