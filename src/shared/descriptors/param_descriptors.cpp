// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "param_descriptors.hpp"

#include <vitfx/wrapper.hpp>

#include "base/foundation/foundation.hpp"
#include "base/testing/test_framework.hpp"

#include "shared/audio/audio_utils.hpp"
#include "shared/state/macros.hpp"

namespace val_config_helpers {

using ValConfig = ParamDescriptor::ConstructorArgs::ValueConfig;

constexpr f32 DbToAmp(f32 db) { return (f32)constexpr_math::Pow(10.0, (f64)db / 20.0); }
constexpr f32 LogWithBase(f32 base, f32 x) {
    return (f32)(constexpr_math::Log((f64)x) / constexpr_math::Log((f64)base));
}

struct PercentOptions {
    f32 default_percent;
    ParamDisplayFormat display_format = ParamDisplayFormat::Percent;
};
constexpr ValConfig Percent(PercentOptions opts) {
    return ValConfig {
        .linear_range = {0, 1},
        .default_linear_value = opts.default_percent / 100,
        .display_format = opts.display_format,
    };
}

struct BidirectionalPercentOptions {
    f32 default_percent;
    ParamDisplayFormat display_format;
    f32 max_percent = 100;
};
constexpr ValConfig BidirectionalPercent(BidirectionalPercentOptions opts) {
    return ValConfig {
        .linear_range = {-opts.max_percent / 100, opts.max_percent / 100},
        .default_linear_value = opts.default_percent / 100,
        .display_format = opts.display_format,
    };
}

struct CustomLinearOptions {
    ParamValueType value_type = ParamValueType::Float;
    ParamDescriptor::Range range;
    f32 default_val;
};
constexpr ValConfig CustomLinear(CustomLinearOptions opts) {
    return ValConfig {
        .linear_range = opts.range,
        .projection = k_nullopt,
        .default_linear_value = opts.default_val,
        .value_type = opts.value_type,
    };
}

struct SemitonesOptions {
    f32 default_val;
    ParamDescriptor::Range range = {0, 128};
};
constexpr ValConfig Semitones(SemitonesOptions opts) {
    return ValConfig {
        .linear_range = opts.range,
        .projection = k_nullopt,
        .default_linear_value = opts.default_val,
        .display_format = ParamDisplayFormat::Semitones,
    };
}

struct IntOptions {
    ParamDescriptor::Range range;
    f32 default_val;
};
constexpr ValConfig Int(IntOptions opts) {
    return CustomLinear({
        .value_type = ParamValueType::Int,
        .range = opts.range,
        .default_val = opts.default_val,
    });
}

struct BoolOptions {
    bool default_state;
};
constexpr ValConfig Bool(BoolOptions opts) {
    return CustomLinear({
        .value_type = ParamValueType::Bool,
        .range = {0, 1},
        .default_val = (f32)opts.default_state,
    });
}

struct MenuOptions {
    ParamDescriptor::MenuType type;
    u32 default_val;
};
constexpr ValConfig Menu(MenuOptions opts) {
    auto const items = MenuItems(opts.type);
    auto const range = ParamDescriptor::Range {0, (f32)items.size - 1};
    return ValConfig {
        .linear_range = range,
        .projection = k_nullopt,
        .default_linear_value = (f32)opts.default_val,
        .value_type = ParamValueType::Menu,
        .menu_type = opts.type,
    };
}

struct VolumeOptions {
    f32 default_db;
    f32 max_db = 12;
    Optional<f32> exponent = k_nullopt;
};
constexpr ValConfig Volume(VolumeOptions opts) {
    auto const max_amp = DbToAmp(opts.max_db);

    // By default, make it so that 0.5 linear value (the middle) maps to -6dB.
    if (!opts.exponent) opts.exponent = LogWithBase(0.5f, DbToAmp(-6) / max_amp);

    ParamDescriptor::Projection const p {{0, max_amp}, *opts.exponent};
    ParamDescriptor::Range const linear_range = {0, 1};
    return ValConfig {
        .linear_range = linear_range,
        .projection = p,
        .default_linear_value = p.LineariseValue(linear_range, DbToAmp(opts.default_db)),
        .display_format = ParamDisplayFormat::VolumeAmp,
    };
}

struct SustainOptions {
    f32 default_db;
};
constexpr ValConfig Sustain(SustainOptions opts) {
    return Volume({
        .default_db = opts.default_db,
        .max_db = 0,
        .exponent = 1.3f,
    });
}

struct GainOptions {
    f32 default_db;
};
constexpr ValConfig Gain(GainOptions opts) {
    ParamDescriptor::Projection const projection {{-30, 30}, 1.6f};
    ParamDescriptor::Range const linear_range = {-1, 1};
    return ValConfig {
        .linear_range = linear_range,
        .projection = projection,
        .default_linear_value = projection.LineariseValue(linear_range, opts.default_db),
        .display_format = ParamDisplayFormat::VolumeDbRange,
    };
}

struct MsOptions {
    ParamDescriptor::Projection projection;
    f32 default_ms;
};
constexpr ValConfig Ms(MsOptions opts) {
    ParamDescriptor::Range const linear_range = {0, 1};
    return ValConfig {
        .linear_range = linear_range,
        .projection = opts.projection,
        .default_linear_value = opts.projection.LineariseValue(linear_range, opts.default_ms),
        .display_format = ParamDisplayFormat::Ms,
    };
}

struct MsHelperOptions {
    f32 default_ms;
};
constexpr ValConfig DelayNewMs(MsHelperOptions opts) {
    return Ms({
        .projection = {{15, 8000}, 2.5f},
        .default_ms = opts.default_ms,
    });
}

constexpr ValConfig DelayOldMs(MsHelperOptions opts) {
    return Ms({
        .projection = {{15, 1000}, 1.25f},
        .default_ms = opts.default_ms,
    });
}

constexpr ValConfig EnvelopeMs(MsHelperOptions opts) {
    return Ms({
        .projection = {{0, 10000}, 3},
        .default_ms = opts.default_ms,
    });
}

struct HzOptions {
    ParamDescriptor::Projection projection;
    f32 default_hz;
};
constexpr ValConfig Hz(HzOptions opts) {
    ParamDescriptor::Range const linear_range {0, 1};
    return ValConfig {
        .linear_range = linear_range,
        .projection = opts.projection,
        .default_linear_value = opts.projection.LineariseValue(linear_range, opts.default_hz),
        .display_format = ParamDisplayFormat::Hz,
    };
}

struct FilterOptions {
    f32 default_hz;
};
constexpr ValConfig Filter(FilterOptions opts) {
    return Hz({
        .projection = {.range = {15, 20000}, .exponent = 0, .type = ParamDescriptor::Projection::Type::Log},
        .default_hz = opts.default_hz,
    });
}
// Old pow-skewed mapping, retained only for backwards-compatibility shadow params that read DAW
// automation written before the switch to log mapping.
constexpr ValConfig LegacyFilter(FilterOptions opts) {
    return Hz({
        .projection = {{15, 20000}, 2.8f},
        .default_hz = opts.default_hz,
    });
}

struct HzSlowOptions {
    f32 default_hz;
    f32 exponent = 1.8f;
    ParamDescriptor::Range range = {0.1f, 20};
};
constexpr ValConfig HzSlow(HzSlowOptions opts) {
    return Hz({
        .projection = {opts.range, opts.exponent},
        .default_hz = opts.default_hz,
    });
}

struct CustomProjectedOptions {
    ParamDisplayFormat display_format;
    f32 default_val;
    ParamDescriptor::Projection projection;
};
constexpr ValConfig CustomProjected(CustomProjectedOptions opts) {
    ParamDescriptor::Range const linear_range {0, 1};
    return ValConfig {
        .linear_range = linear_range,
        .projection = opts.projection,
        .default_linear_value = opts.projection.LineariseValue(linear_range, opts.default_val),
        .display_format = opts.display_format,
    };
}
} // namespace val_config_helpers

using IdMapIntType = u16;
constexpr IdMapIntType k_invalid_param_id = LargestRepresentableValue<IdMapIntType>();
constexpr u32 k_param_ids_per_region = 160; // never change

static consteval auto CreateParams() {
    // =====================================================================================================
    enum class IdRegion : u8 {
        Master = 0, // never change
        Layer1 = 1, // never change
        Layer2 = 2, // never change
        Layer3 = 3, // never change

        // You can add more regions here
        Count,
    };

    auto const id = [](IdRegion region, u32 index) {
        if (index >= k_param_ids_per_region) throw "region overflow";
        return ((u32)region * k_param_ids_per_region) + index;
    };

    // =====================================================================================================
    struct Result {
        Array<ParamDescriptor, k_num_parameters> params;

        // index is an ID, value is a ParamIndex
        Array<IdMapIntType, k_param_ids_per_region * u32(IdRegion::Count)> id_map;
    };
    Result result {};
    for (auto& i : result.id_map)
        i = k_invalid_param_id;

    // =====================================================================================================
    auto mp = [&result](ParamIndex index) -> ParamDescriptor& { return result.params[ToInt(index)]; };

    using enum ParamIndex;
    using namespace param_values;
    using Args = ParamDescriptor::ConstructorArgs;

    // =====================================================================================================
    mp(MasterVolume) = Args {
        .id = id(IdRegion::Master, 0), // never change
        .id_string = "master.volume"_s,
        .value_config = val_config_helpers::Volume({.default_db = 0}),
        .modules = {ParameterModule::Master},
        .name = "Volume"_s,
        .gui_label = "Vol"_s,
        .tooltip =
            "The Master Volume is the final stage of Floe's signal chain: it sits after the effects rack, so it sets the overall level of everything just before the audio leaves Floe."_s,
    };

    mp(LegacyMasterVelocity) = Args {
        .id = id(IdRegion::Master, 1), // never change
        .id_string = "master.legacy_velocity"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 0}),
        .modules = {ParameterModule::Master},
        .name = "Legacy Velocity To Volume Strength"_s,
        .gui_label = "Velo"_s,
        .tooltip =
            "Legacy parameter. The amount that the MIDI velocity affects the volume of notes; 100% means notes will be silent when the velocity is very soft, and 0% means that notes will play full volume regardless of the velocity"_s,
        .flags = {.legacy = true},
    };
    mp(MasterTimbre) = Args {
        .id = id(IdRegion::Master, 2), // never change
        .id_string = "master.timbre"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 80}),
        .modules = {ParameterModule::Master},
        .name = "Timbre"_s,
        .gui_label = "Timbre"_s,
        .tooltip =
            "Sweep between an instrument's crossfade layers, such as soft-to-hard or dark-to-bright variations of the same sound.\n\nOnly instruments that were built with crossfade layers respond to this knob; they are highlighted while you drag it. If none of the loaded instruments have crossfade layers, the knob is inactive."_s,
    };
    mp(MasterTimbre2) = Args {
        .id = id(IdRegion::Master, 155), // never change
        .id_string = "master.timbre_2"_s,
        .added_in_generation = 10,
        .value_config = val_config_helpers::Percent({.default_percent = 80}),
        .modules = {ParameterModule::Master},
        .name = "Timbre 2"_s,
        .gui_label = "Timbre 2"_s,
        .tooltip =
            "Sweep between a second set of an Instrument's crossfade layers. It works alongside Timbre, so two qualities of the same sound can be shaped separately.\n\nOnly Instruments that were built with a second set of crossfade layers respond to this knob; they are highlighted while you drag it."_s,
    };

    constexpr String k_macro_tooltip =
        "A macro is a single knob that moves one or more other parameters at once. Preset authors usually set these up and give them custom names, so each macro shapes the sound in a way that's tailored to that particular preset.\n\n"
        "If you want to set up your own, go to the Layers or Effects page and open the MACROS tab in the bottom panel. There you can choose what each macro controls and rename it.";

    mp(Macro1) = Args {
        .id = id(IdRegion::Master, 101), // never change
        .id_string = "macro.1"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 0}),
        .modules = {ParameterModule::Macro},
        .name = "1"_s,
        .gui_label = "Macro 1"_s,
        .tooltip = k_macro_tooltip,
    };
    mp(Macro2) = Args {
        .id = id(IdRegion::Master, 102), // never change
        .id_string = "macro.2"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 0}),
        .modules = {ParameterModule::Macro},
        .name = "2"_s,
        .gui_label = "Macro 2"_s,
        .tooltip = k_macro_tooltip,
    };
    mp(Macro3) = Args {
        .id = id(IdRegion::Master, 103), // never change
        .id_string = "macro.3"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 0}),
        .modules = {ParameterModule::Macro},
        .name = "3"_s,
        .gui_label = "Macro 3"_s,
        .tooltip = k_macro_tooltip,
    };
    mp(Macro4) = Args {
        .id = id(IdRegion::Master, 104), // never change
        .id_string = "macro.4"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 0}),
        .modules = {ParameterModule::Macro},
        .name = "4"_s,
        .gui_label = "Macro 4"_s,
        .tooltip = k_macro_tooltip,
    };

#define ADDITIONAL_MACRO(number, id_in_region)                                                               \
    mp(Macro##number) = Args {                                                                               \
        .id = id(IdRegion::Master, id_in_region), /* never change */                                         \
        .id_string = "macro." #number##_s,                                                                   \
        .added_in_generation = 10,                                                                           \
        .value_config = val_config_helpers::Percent({.default_percent = 0}),                                 \
        .modules = {ParameterModule::Macro},                                                                 \
        .name = #number##_s,                                                                                 \
        .gui_label = "Macro " #number##_s,                                                                   \
        .tooltip = k_macro_tooltip,                                                                          \
    }
    ADDITIONAL_MACRO(5, 40);
    ADDITIONAL_MACRO(6, 41);
    ADDITIONAL_MACRO(7, 42);
    ADDITIONAL_MACRO(8, 43);
    ADDITIONAL_MACRO(9, 44);
    ADDITIONAL_MACRO(10, 45);
    ADDITIONAL_MACRO(11, 46);
    ADDITIONAL_MACRO(12, 47);
    ADDITIONAL_MACRO(13, 48);
    ADDITIONAL_MACRO(14, 49);
    ADDITIONAL_MACRO(15, 50);
    ADDITIONAL_MACRO(16, 51);
#undef ADDITIONAL_MACRO

    // =====================================================================================================
    mp(LegacyDistortionType) = Args {
        .id = id(IdRegion::Master, 3), // never change
        .id_string = "fx.distortion.legacy_type"_s,
        .value_config = val_config_helpers::Menu({
            .type = ParamDescriptor::MenuType::LegacyDistortionType,
            .default_val = (u32)LegacyDistortionType::TubeLog,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Distortion},
        .name = "Legacy Type"_s,
        .gui_label = "Type"_s,
        .tooltip = "Legacy type parameter. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(DistortionType) = Args {
        .id = id(IdRegion::Master, 151), // never change
        .id_string = "fx.distortion.type"_s,
        .added_in_generation = 6,
        .value_config = val_config_helpers::Menu({
            .type = ParamDescriptor::MenuType::DistortionType,
            .default_val = (u32)DistortionType::Tape,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Distortion},
        .name = "Type"_s,
        .gui_label = "Type"_s,
        .tooltip =
            "The Type sets the character and flavour of the distortion. The Bite types saturate and thicken the sound; the Mangle types tear it apart into something more extreme.\n\nThe Legacy types are the original algorithms from Floe's early days, kept so that older presets still sound as they were made."_s,
    };
    mp(DistortionDrive) = Args {
        .id = id(IdRegion::Master, 4), // never change
        .id_string = "fx.distortion.drive"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 0}),
        .modules = {ParameterModule::Effect, ParameterModule::Distortion},
        .name = "Drive"_s,
        .gui_label = "Drive"_s,
        .tooltip =
            "Drive sets how hard the signal is pushed into the Type's shaping curve, and is the main control for how much distortion you hear. For the Mangle types it also moves the effect itself, so the character changes as well as the intensity."_s,
    };
    mp(DistortionMix) = Args {
        .id = id(IdRegion::Master, 115), // never change
        .id_string = "fx.distortion.mix"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Percent({.default_percent = 100}),
        .modules = {ParameterModule::Effect, ParameterModule::Distortion},
        .name = "Mix"_s,
        .gui_label = "Mix"_s,
        .tooltip =
            "Blend between the dry input and the distorted signal. Backing it off keeps the clarity of the original sound with the distortion sitting underneath it."_s,
    };
    mp(DistortionOn) = Args {
        .id = id(IdRegion::Master, 5), // never change
        .id_string = "fx.distortion.on"_s,
        .value_config = val_config_helpers::Bool({.default_state = false}),
        .modules = {ParameterModule::Effect, ParameterModule::Distortion},
        .name = "On"_s,
        .gui_label = "Distortion"_s,
        .tooltip = "Enable/disable this effect."_s,
    };
    mp(DistortionPunish) = Args {
        .id = id(IdRegion::Master, 149), // never change
        .id_string = "fx.distortion.punish"_s,
        .added_in_generation = 6,
        .value_config = val_config_helpers::Percent({.default_percent = 0}),
        .modules = {ParameterModule::Effect, ParameterModule::Distortion},
        .name = "Punish"_s,
        .gui_label = "Punish"_s,
        .tooltip =
            "Punish stacks extra distortion stages after the first, each one driven harder than the last, for a denser, grittier, more compressed edge. Drive sets how hard the signal hits the first stage; Punish sets how much is piled on top."_s,
    };
    mp(DistortionTilt) = Args {
        .id = id(IdRegion::Master, 150), // never change
        .id_string = "fx.distortion.tilt"_s,
        .added_in_generation = 6,
        .value_config = val_config_helpers::BidirectionalPercent({
            .default_percent = 0,
            .display_format = ParamDisplayFormat::Percent,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Distortion},
        .name = "Tilt EQ"_s,
        .gui_label = "Tilt EQ"_s,
        .tooltip =
            "Tilt the tone going into the distortion. Positive lifts the highs so they saturate more for a brighter result; negative lifts the lows for a warmer, fatter drive."_s,
    };
    mp(DistortionGain) = Args {
        .id = id(IdRegion::Master, 152), // never change
        .id_string = "fx.distortion.gain"_s,
        .added_in_generation = 6,
        .value_config = val_config_helpers::Gain({.default_db = 0}),
        .modules = {ParameterModule::Effect, ParameterModule::Distortion},
        .name = "Gain"_s,
        .gui_label = "Gain"_s,
        .tooltip =
            "If needed, you can adjust the level of the distorted signal, applied after all the shaping and before the Mix blend. This is a flat adjustment separate from 'Auto Gain' — which smartly counteracts any change in perceived loudness as you turn up the Drive or Punish."_s,
    };
    mp(DistortionAutoGain) = Args {
        .id = id(IdRegion::Master, 148), // never change
        .id_string = "fx.distortion.auto_gain"_s,
        .added_in_generation = 6,
        .value_config = val_config_helpers::Bool({.default_state = true}),
        .modules = {ParameterModule::Effect, ParameterModule::Distortion},
        .name = "Auto Gain"_s,
        .gui_label = "Auto Gain"_s,
        .tooltip =
            "Enable Auto Gain to hold this Legacy type's loudness steady as Drive is increased; it's the same compensation that the Bite and Mangle types always use. Presets made before Floe had this switch load with it off, so they sound just as they were made."_s,
    };

    // =====================================================================================================
    mp(LegacyBitCrushBits) = Args {
        .id = id(IdRegion::Master, 6), // never change
        .id_string = "fx.bitcrush.legacy_bits"_s,
        .value_config = val_config_helpers::Int({.range = {2, 32}, .default_val = 32}),
        .modules = {ParameterModule::Effect, ParameterModule::Bitcrush},
        .name = "Legacy Bits"_s,
        .gui_label = "Bits"_s,
        .tooltip = "Legacy bits parameter. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(BitCrushBits) = Args {
        .id = id(IdRegion::Master, 153), // never change
        .id_string = "fx.bitcrush.bits"_s,
        .added_in_generation = 7,
        .value_config = val_config_helpers::CustomProjected({
            .display_format = ParamDisplayFormat::Float2dp,
            .default_val = 32,
            // Linear in bits (each bit is a fixed 6 dB step in quantisation noise) across the useful range,
            // then accelerating away to the transparent end in the last fifth of the travel.
            .projection = {.range = {1, 32},
                           .exponent = 2.5f,
                           .type = ParamDescriptor::Projection::Type::LinearThenExponential,
                           .split_01 = 0.8f,
                           .split_value = 10},
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Bitcrush},
        .name = "Bits"_s,
        .gui_label = "Bits"_s,
        .tooltip =
            "Reduce the bit depth of the signal, adding a gritty digital noise that's most obvious in quiet passages and tails. At the lowest settings quiet signals quantise to silence, so feed the effect hot."_s,
    };
    mp(LegacyBitCrushBitRate) = Args {
        .id = id(IdRegion::Master, 7), // never change
        .id_string = "fx.bitcrush.legacy_bit_rate"_s,
        .value_config = val_config_helpers::CustomProjected({
            .display_format = ParamDisplayFormat::Hz,
            .default_val = 44100,
            .projection = {{256, 44100}, 3.0f},
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Bitcrush},
        .name = "Legacy Sample Rate"_s,
        .gui_label = "Samp Rate"_s,
        .tooltip = "Legacy sample rate parameter. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(BitCrushBitRate) = Args {
        .id = id(IdRegion::Master, 154), // never change
        .id_string = "fx.bitcrush.bit_rate"_s,
        .added_in_generation = 7,
        .value_config = val_config_helpers::CustomProjected({
            .display_format = ParamDisplayFormat::Hz,
            .default_val = 44100,
            .projection = {{256, 44100}, 3.0f},
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Bitcrush},
        .name = "Sample Rate"_s,
        .gui_label = "Samp Rate"_s,
        .tooltip =
            "Reduce the sample rate by holding each sample for longer. Lower rates fold high frequencies back down into ringing, metallic aliasing - the sound of early samplers and retro hardware."_s,
    };
    mp(LegacyBitCrushWet) = Args {
        .id = id(IdRegion::Master, 8), // never change
        .id_string = "fx.bitcrush.legacy_wet"_s,
        .value_config = val_config_helpers::Volume({.default_db = -6}),
        .modules = {ParameterModule::Effect, ParameterModule::Bitcrush},
        .name = "Legacy Wet"_s,
        .gui_label = "Wet"_s,
        .tooltip = "Legacy processed-signal volume. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(LegacyBitCrushDry) = Args {
        .id = id(IdRegion::Master, 9), // never change
        .id_string = "fx.bitcrush.legacy_dry"_s,
        .value_config = val_config_helpers::Volume({.default_db = -6}),
        .modules = {ParameterModule::Effect, ParameterModule::Bitcrush},
        .name = "Legacy Dry"_s,
        .gui_label = "Dry"_s,
        .tooltip = "Legacy unprocessed-signal volume. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(BitCrushMix) = Args {
        .id = id(IdRegion::Master, 109), // never change
        .id_string = "fx.bitcrush.mix"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Percent({.default_percent = 50}),
        .modules = {ParameterModule::Effect, ParameterModule::Bitcrush},
        .name = "Mix"_s,
        .gui_label = "Mix"_s,
        .tooltip = "Blend between the dry input and the bitcrushed signal."_s,
    };
    mp(BitCrushOutput) = Args {
        .id = id(IdRegion::Master, 110), // never change
        .id_string = "fx.bitcrush.output"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Volume({.default_db = 0, .max_db = 18}),
        .modules = {ParameterModule::Effect, ParameterModule::Bitcrush},
        .name = "Output"_s,
        .gui_label = "Output"_s,
        .tooltip = "Output level after the mix."_s,
    };
    mp(BitCrushOn) = Args {
        .id = id(IdRegion::Master, 10), // never change
        .id_string = "fx.bitcrush.on"_s,
        .value_config = val_config_helpers::Bool({.default_state = false}),
        .modules = {ParameterModule::Effect, ParameterModule::Bitcrush},
        .name = "On"_s,
        .gui_label = "Bit Crush"_s,
        .tooltip = "Enable/disable this effect."_s,
    };

    // =====================================================================================================
    mp(LegacyCompressorThreshold) = Args {
        .id = id(IdRegion::Master, 11), // never change
        .id_string = "fx.compressor.legacy_threshold"_s,
        .value_config = val_config_helpers::Volume({.default_db = 0, .max_db = 0}),
        .modules = {ParameterModule::Effect, ParameterModule::Compressor},
        .name = "Legacy Threshold"_s,
        .gui_label = "Threshold"_s,
        .tooltip = "Legacy threshold parameter. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(CompressorThreshold) = Args {
        .id = id(IdRegion::Master, 118), // never change
        .id_string = "fx.compressor.threshold"_s,
        .added_in_generation = 1,
        .value_config =
            ParamDescriptor::ConstructorArgs::ValueConfig {
                .linear_range = {-60, 0},
                .projection = k_nullopt,
                .default_linear_value = 0,
                .display_format = ParamDisplayFormat::VolumeDbRange,
            },
        .modules = {ParameterModule::Effect, ParameterModule::Compressor},
        .name = "Threshold"_s,
        .gui_label = "Threshold"_s,
        .tooltip =
            "The threshold that the audio has to pass above before the compression should start taking place."_s,
    };
    mp(LegacyCompressorRatio) = Args {
        .id = id(IdRegion::Master, 12), // never change
        .id_string = "fx.compressor.legacy_ratio"_s,
        .value_config = val_config_helpers::CustomLinear({
            .range = {1, 20},
            .default_val = 2,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Compressor},
        .name = "Legacy Ratio"_s,
        .gui_label = "Ratio"_s,
        .tooltip = "Legacy ratio parameter. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(CompressorRatio) = Args {
        .id = id(IdRegion::Master, 119), // never change
        .id_string = "fx.compressor.ratio"_s,
        .added_in_generation = 1,
        .value_config = ({
            ParamDescriptor::Projection const projection {{1.0f, 20.0f}, 2.66f};
            ParamDescriptor::Range const linear_range = {0, 1};
            ParamDescriptor::ConstructorArgs::ValueConfig {
                .linear_range = linear_range,
                .projection = projection,
                .default_linear_value = projection.LineariseValue(linear_range, 2.0f),
                .display_format = ParamDisplayFormat::Ratio,
            };
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Compressor},
        .name = "Ratio"_s,
        .gui_label = "Ratio"_s,
        .tooltip =
            "The intensity of compression (high ratios mean more compression). Above around 2:1 begins to make the pumping effect much more noticable."_s,
    };
    mp(CompressorGain) = Args {
        .id = id(IdRegion::Master, 13), // never change
        .id_string = "fx.compressor.gain"_s,
        .value_config = val_config_helpers::Gain({.default_db = 0}),
        .modules = {ParameterModule::Effect, ParameterModule::Compressor},
        .name = "Gain"_s,
        .gui_label = "Gain"_s,
        .tooltip = "An additional control for volume after compression."_s,
    };
    mp(CompressorAutoGain) = Args {
        .id = id(IdRegion::Master, 14), // never change
        .id_string = "fx.compressor.auto_gain"_s,
        .value_config = val_config_helpers::Bool({.default_state = true}),
        .modules = {ParameterModule::Effect, ParameterModule::Compressor},
        .name = "Auto Gain"_s,
        .gui_label = "Auto Gain"_s,
        .tooltip =
            "Automatically re-adjust the gain to stay consistent regardless of compression intensity."_s,
    };
    mp(CompressorOn) = Args {
        .id = id(IdRegion::Master, 15), // never change
        .id_string = "fx.compressor.on"_s,
        .value_config = val_config_helpers::Bool({.default_state = false}),
        .modules = {ParameterModule::Effect, ParameterModule::Compressor},
        .name = "On"_s,
        .gui_label = "Compressor",
        .tooltip = "Enable/disable this effect."_s,
    };
    mp(CompressorType) = Args {
        .id = id(IdRegion::Master, 33), // never change
        .id_string = "fx.compressor.type"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Menu({
            .type = ParamDescriptor::MenuType::CompressorType,
            .default_val = (u32)CompressorType::Modern,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Compressor},
        .name = "Type"_s,
        .gui_label = "Type"_s,
        .tooltip =
            "The compressor algorithm to use. The Vintage type has a bit of character, and automatically sets the attack and release. The Modern type offers more precision."_s,
    };
    mp(CompressorAttack) = Args {
        .id = id(IdRegion::Master, 34), // never change
        .id_string = "fx.compressor.attack"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Percent({
            .default_percent = 50,
            .display_format = ParamDisplayFormat::CompressorAttackMs,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Compressor},
        .name = "Attack"_s,
        .gui_label = "Attack"_s,
        .tooltip = "How quickly the compressor responds to a rise in level."_s,
    };
    mp(CompressorRelease) = Args {
        .id = id(IdRegion::Master, 35), // never change
        .id_string = "fx.compressor.release"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Percent({
            .default_percent = 50,
            .display_format = ParamDisplayFormat::CompressorReleaseMs,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Compressor},
        .name = "Release"_s,
        .gui_label = "Release"_s,
        .tooltip = "How quickly the compressor recovers after the level drops."_s,
    };
    mp(CompressorMix) = Args {
        .id = id(IdRegion::Master, 36), // never change
        .id_string = "fx.compressor.mix"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Percent({.default_percent = 100}),
        .modules = {ParameterModule::Effect, ParameterModule::Compressor},
        .name = "Mix"_s,
        .gui_label = "Mix"_s,
        .tooltip = "Blend between the dry input and the compressed signal."_s,
    };

    // =====================================================================================================
    mp(FilterOn) = Args {
        .id = id(IdRegion::Master, 16), // never change
        .id_string = "fx.filter.on"_s,
        .value_config = val_config_helpers::Bool({.default_state = false}),
        .modules = {ParameterModule::Effect, ParameterModule::Filter},
        .name = "On"_s,
        .gui_label = "Filter"_s,
        .tooltip = "Enable/disable this effect."_s,
    };
    mp(LegacyFilterCutoff) = Args {
        .id = id(IdRegion::Master, 17), // never change
        .id_string = "fx.filter.legacy_cutoff"_s,
        .value_config = val_config_helpers::LegacyFilter({.default_hz = 5000}),
        .modules = {ParameterModule::Effect, ParameterModule::Filter},
        .name = "Legacy Cutoff Frequency"_s,
        .gui_label = "Cutoff"_s,
        .tooltip = "Legacy cutoff parameter. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(FilterCutoff) = Args {
        .id = id(IdRegion::Master, 106), // never change
        .id_string = "fx.filter.cutoff"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Filter({.default_hz = 5000}),
        .modules = {ParameterModule::Effect, ParameterModule::Filter},
        .name = "Cutoff Frequency"_s,
        .gui_label = "Cutoff"_s,
        .tooltip =
            "Cutoff sets where the filter does its work: the point the pass filters roll off from, the centre of the band for Band-pass and Notch, or the corner for the shelves."_s,
        .flags = {.cutoff_frequency = true},
    };
    mp(LegacyFilterResonance) = Args {
        .id = id(IdRegion::Master, 18), // never change
        .id_string = "fx.filter.legacy_resonance"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 30}),
        .modules = {ParameterModule::Effect, ParameterModule::Filter},
        .name = "Legacy Resonance"_s,
        .gui_label = "Reso"_s,
        .tooltip = "Legacy resonance parameter. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(FilterResonance) = Args {
        .id = id(IdRegion::Master, 29), // never change
        .id_string = "fx.filter.resonance"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Percent({.default_percent = 0}),
        .modules = {ParameterModule::Effect, ParameterModule::Filter},
        .name = "Resonance"_s,
        .gui_label = "Reso"_s,
        .tooltip =
            "Resonance emphasises the frequencies right at the cutoff, adding a peak there on the pass filters. For Band-pass and Notch it narrows the band, for Peak it tightens the boost, and for the shelves it steepens the corner."_s,
    };
    mp(LegacyFilterGain) = Args {
        .id = id(IdRegion::Master, 19), // never change
        .id_string = "fx.filter.legacy_gain"_s,
        .value_config = val_config_helpers::Gain({.default_db = 0}),
        .modules = {ParameterModule::Effect, ParameterModule::Filter},
        .name = "Legacy Gain"_s,
        .gui_label = "Gain"_s,
        .tooltip = "Legacy gain parameter. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(FilterGain) = Args {
        .id = id(IdRegion::Master, 30), // never change
        .id_string = "fx.filter.gain"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Gain({.default_db = 0}),
        .modules = {ParameterModule::Effect, ParameterModule::Filter},
        .name = "Gain"_s,
        .gui_label = "Gain"_s,
        .tooltip = "Gain sets how far the Peak and shelf types boost or cut around the cutoff."_s,
    };
    mp(LegacyFilterType) = Args {
        .id = id(IdRegion::Master, 20), // never change
        .id_string = "fx.filter.legacy_type"_s,
        .value_config = val_config_helpers::Menu({
            .type = ParamDescriptor::MenuType::LegacyEffectFilterType,
            .default_val = (u32)LegacyEffectFilterType::LowPass,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Filter},
        .name = "Legacy Type"_s,
        .gui_label = "Type"_s,
        .tooltip = "Legacy type parameter. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(FilterType) = Args {
        .id = id(IdRegion::Master, 105), // never change
        .id_string = "fx.filter.type"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Menu({
            .type = ParamDescriptor::MenuType::EffectFilterType,
            .default_val = (u32)EffectFilterType::LowPass24,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Filter},
        .name = "Type"_s,
        .gui_label = "Type"_s,
        .tooltip =
            "Select the filter type. Peak, Low-shelf and High-shelf bring in the Gain knob, letting you boost as well as cut."_s,
    };
    mp(FilterMix) = Args {
        .id = id(IdRegion::Master, 117), // never change
        .id_string = "fx.filter.mix"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Percent({.default_percent = 100}),
        .modules = {ParameterModule::Effect, ParameterModule::Filter},
        .name = "Mix"_s,
        .gui_label = "Mix"_s,
        .tooltip = "Blend between the dry input and the filtered signal."_s,
    };

    // =====================================================================================================
    mp(StereoWidenWidth) = Args {
        .id = id(IdRegion::Master, 21), // never change
        .id_string = "fx.stereo_widen.width"_s,
        .value_config = val_config_helpers::BidirectionalPercent({
            .default_percent = 15,
            .display_format = ParamDisplayFormat::Percent,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::StereoWiden},
        .name = "Width"_s,
        .gui_label = "Width"_s,
        .tooltip =
            "Width narrows or widens the stereo image. Negative values pull the sound towards mono, positive values push it wider, and 0% leaves it as it is.\n\n"
            "It rebalances the mid (what both channels share) against the side (what differs between them), so at -100% only the mid is left, and at +100% only the side, which makes anything dead centre disappear.\n\n"
            "Tip: each layer has its own Stereo control if you want to widen just one of them."_s,
    };
    mp(StereoWidenOn) = Args {
        .id = id(IdRegion::Master, 22), // never change
        .id_string = "fx.stereo_widen.on"_s,
        .value_config = val_config_helpers::Bool({.default_state = false}),
        .modules = {ParameterModule::Effect, ParameterModule::StereoWiden},
        .name = "On"_s,
        .gui_label = "Stereo Widen On"_s,
        .tooltip = "Enable/disable this effect."_s,
    };
    mp(StereoWidenMode) = Args {
        .id = id(IdRegion::Master, 31), // never change
        .id_string = "fx.stereo_widen.mode"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Menu({
            .type = ParamDescriptor::MenuType::StereoWidenMode,
            .default_val = (u32)param_values::StereoWidenMode::Balanced,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::StereoWiden},
        .name = "Mode"_s,
        .gui_label = "Mode"_s,
        .tooltip =
            "Mode sets how the widening is done. Hover over the options in the menu for a description of each."_s,
    };
    mp(StereoWidenBassMono) = Args {
        .id = id(IdRegion::Master, 32), // never change
        .id_string = "fx.stereo_widen.bass_mono"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Hz({
            .projection = {.range = {20, 1000},
                           .exponent = 0,
                           .type = ParamDescriptor::Projection::Type::Log},
            .default_hz = 120,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::StereoWiden},
        .name = "Bass Mono"_s,
        .gui_label = "Bass Mono"_s,
        .tooltip =
            "Bass Mono sets the point below which the sound is summed to the centre. Holding the low end in the middle keeps kicks and basslines solid, and stops them losing power on mono systems.\n\n"
            "The two bands are split with a 24 dB per octave Linkwitz-Riley crossover, so they recombine without a dip around the crossover point."_s,
    };
    mp(StereoWidenMix) = Args {
        .id = id(IdRegion::Master, 116), // never change
        .id_string = "fx.stereo_widen.mix"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Percent({.default_percent = 100}),
        .modules = {ParameterModule::Effect, ParameterModule::StereoWiden},
        .name = "Mix"_s,
        .gui_label = "Mix"_s,
        .tooltip = "Blend between the dry input and the stereo-widened signal."_s,
    };

    // =====================================================================================================
    mp(ChorusRate) = Args {
        .id = id(IdRegion::Master, 23), // never change
        .id_string = "fx.chorus.rate"_s,
        .value_config = val_config_helpers::HzSlow({.default_hz = 5}),
        .modules = {ParameterModule::Effect, ParameterModule::Chorus},
        .name = "Rate"_s,
        .gui_label = "Rate"_s,
        .tooltip =
            "The Rate sets how quickly the pitch drifts up and down. Slow rates give a gentle swelling movement, while faster rates become a shimmering warble."_s,
    };
    mp(LegacyChorusHighpass) = Args {
        .id = id(IdRegion::Master, 24), // never change
        .id_string = "fx.chorus.legacy_highpass"_s,
        .value_config = val_config_helpers::LegacyFilter({.default_hz = 1000}),
        .modules = {ParameterModule::Effect, ParameterModule::Chorus},
        .name = "Legacy High-pass"_s,
        .gui_label = "High-pass"_s,
        .tooltip = "Legacy high-pass parameter. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(ChorusHighpass) = Args {
        .id = id(IdRegion::Master, 107), // never change
        .id_string = "fx.chorus.highpass"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Filter({.default_hz = 1000}),
        .modules = {ParameterModule::Effect, ParameterModule::Chorus},
        .name = "High-pass"_s,
        .gui_label = "High-pass"_s,
        .tooltip =
            "Remove low frequencies from the chorused copies. The dry signal is unaffected. Raise this to keep the bass tight and free from movement."_s,
        .flags = {.cutoff_frequency = true},
    };
    mp(ChorusDepth) = Args {
        .id = id(IdRegion::Master, 25), // never change
        .id_string = "fx.chorus.depth"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 10}),
        .modules = {ParameterModule::Effect, ParameterModule::Chorus},
        .name = "Depth"_s,
        .gui_label = "Depth"_s,
        .tooltip =
            "The Depth sets how far the pitch drifts away from the original. Small amounts thicken the sound, while larger amounts give an obvious, tape-like wobble. At zero, the delayed copies are still there, adding a static colouration."_s,
    };
    mp(LegacyChorusWet) = Args {
        .id = id(IdRegion::Master, 26), // never change
        .id_string = "fx.chorus.legacy_wet"_s,
        .value_config = val_config_helpers::Volume({.default_db = -6}),
        .modules = {ParameterModule::Effect, ParameterModule::Chorus},
        .name = "Legacy Wet"_s,
        .gui_label = "Wet"_s,
        .tooltip = "Legacy processed-signal volume. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(LegacyChorusDry) = Args {
        .id = id(IdRegion::Master, 27), // never change
        .id_string = "fx.chorus.legacy_dry"_s,
        .value_config = val_config_helpers::Volume({.default_db = -6}),
        .modules = {ParameterModule::Effect, ParameterModule::Chorus},
        .name = "Legacy Dry"_s,
        .gui_label = "Dry"_s,
        .tooltip = "Legacy unprocessed-signal volume. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(ChorusMix) = Args {
        .id = id(IdRegion::Master, 111), // never change
        .id_string = "fx.chorus.mix"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Percent({.default_percent = 50}),
        .modules = {ParameterModule::Effect, ParameterModule::Chorus},
        .name = "Mix"_s,
        .gui_label = "Mix"_s,
        .tooltip = "Blend between the dry input and the chorused signal."_s,
    };
    mp(ChorusOutput) = Args {
        .id = id(IdRegion::Master, 112), // never change
        .id_string = "fx.chorus.output"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Volume({.default_db = 0, .max_db = 18}),
        .modules = {ParameterModule::Effect, ParameterModule::Chorus},
        .name = "Output"_s,
        .gui_label = "Output"_s,
        .tooltip = "Output level after the mix."_s,
    };
    mp(ChorusOn) = Args {
        .id = id(IdRegion::Master, 28), // never change
        .id_string = "fx.chorus.on"_s,
        .value_config = val_config_helpers::Bool({.default_state = false}),
        .modules = {ParameterModule::Effect, ParameterModule::Chorus},
        .name = "On"_s,
        .gui_label = "Chorus"_s,
        .tooltip = "Enable/disable this effect."_s,
    };

    // =====================================================================================================
    mp(DelayMode) = Args {
        .id = id(IdRegion::Master, 90), // never change
        .id_string = "fx.delay.mode"_s,
        .value_config = val_config_helpers::Menu({
            .type = ParamDescriptor::MenuType::DelayMode,
            .default_val = (u32)DelayMode::Stereo,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Delay},
        .name = "Mode"_s,
        .gui_label = "Mode"_s,
        .tooltip =
            "Mode sets how the repeats move around the stereo image. Hover over the options in the menu for a description of each."_s,
    };

    mp(DelayFilterCutoffSemitones) = Args {
        .id = id(IdRegion::Master, 91), // never change
        .id_string = "fx.delay.filter_cutoff"_s,
        .value_config = val_config_helpers::Semitones({.default_val = 60}),
        .modules = {ParameterModule::Effect, ParameterModule::Delay},
        .name = "Filter Cutoff"_s,
        .gui_label = "Filter"_s,
        .tooltip =
            "Filter sets the centre of a band-pass that the repeats run through, with Spread setting how wide that band is. The dry signal is left untouched.\n\n"
            "It sits inside the feedback loop, so every repeat is filtered again and the echoes thin out as they fade."_s,
        .flags = {.cutoff_frequency = true},
    };

    mp(DelayFilterSpread) = Args {
        .id = id(IdRegion::Master, 92), // never change
        .id_string = "fx.delay.filter_spread"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 50}),
        .modules = {ParameterModule::Effect, ParameterModule::Delay},
        .name = "Filter Spread"_s,
        .gui_label = "Spread"_s,
        .tooltip =
            "Spread sets how wide the repeats' filter band is. Wide open leaves them close to the original sound; narrowed, they squeeze towards the Filter frequency, losing a little more of the top and bottom ends with every pass."_s,
    };
    mp(DelayTimeLMs) = Args {
        .id = id(IdRegion::Master, 93), // never change
        .id_string = "fx.delay.time_l_ms"_s,
        .value_config = val_config_helpers::Ms({.projection = {{15, 4000}, 2.0f}, .default_ms = 470}),
        .modules = {ParameterModule::Effect, ParameterModule::Delay},
        .name = "Time Left (ms)"_s,
        .gui_label = "Time L"_s,
        .tooltip =
            "The gap between the repeats in the left channel, set freely in milliseconds.\n\nTip: very short times stop sounding like separate echoes and become a metallic, resonant tone instead."_s,
    };
    mp(DelayTimeRMs) = Args {
        .id = id(IdRegion::Master, 94), // never change
        .id_string = "fx.delay.time_r_ms"_s,
        .value_config = val_config_helpers::Ms({.projection = {{15, 4000}, 2.0f}, .default_ms = 470}),
        .modules = {ParameterModule::Effect, ParameterModule::Delay},
        .name = "Legacy Time Right (ms)"_s,
        .gui_label = "Time R"_s,
        .tooltip =
            "The gap between the repeats in the right channel, set freely in milliseconds. It's unused in Mono mode, where both channels follow Time L."_s,
    };
    mp(LegacyDelayTimeSyncedL) = Args {
        .id = id(IdRegion::Master, 95), // never change
        .id_string = "fx.delay.time_synced_l"_s,
        .value_config = val_config_helpers::Menu({
            .type = ParamDescriptor::MenuType::LegacyDelaySyncedTime,
            .default_val = (u32)LegacyDelaySyncedTime::_1_4,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Delay},
        .name = "Time Left (Tempo Synced) (Legacy)"_s,
        .gui_label = "Time L"_s,
        .tooltip = "Legacy left delay time. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(LegacyDelayTimeSyncedR) = Args {
        .id = id(IdRegion::Master, 96), // never change
        .id_string = "fx.delay.time_synced_r"_s,
        .value_config = val_config_helpers::Menu({
            .type = ParamDescriptor::MenuType::LegacyDelaySyncedTime,
            .default_val = (u32)LegacyDelaySyncedTime::_1_8,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Delay},
        .name = "Time Right (Tempo Synced) (Legacy)"_s,
        .gui_label = "Time R"_s,
        .tooltip = "Legacy right delay time. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(DelayTimeSyncedL) = Args {
        .id = id(IdRegion::Master, 146), // never change
        .id_string = "fx.delay.time_synced_l_v2"_s,
        .added_in_generation = 5,
        .value_config = val_config_helpers::Menu({
            .type = ParamDescriptor::MenuType::DelaySyncedTime,
            .default_val = (u32)DelaySyncedTime::_1_4,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Delay},
        .name = "Time Left (Tempo Synced)"_s,
        .gui_label = "Time L"_s,
        .tooltip =
            "The gap between the repeats in the left channel, as a note length that follows the host's tempo."_s,
    };
    mp(DelayTimeSyncedR) = Args {
        .id = id(IdRegion::Master, 147), // never change
        .id_string = "fx.delay.time_synced_r_v2"_s,
        .added_in_generation = 5,
        .value_config = val_config_helpers::Menu({
            .type = ParamDescriptor::MenuType::DelaySyncedTime,
            .default_val = (u32)DelaySyncedTime::_1_8,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Delay},
        .name = "Time Right (Tempo Synced)"_s,
        .gui_label = "Time R"_s,
        .tooltip =
            "The gap between the repeats in the right channel, as a note length that follows the host's tempo. It's unused in Mono mode, where both channels follow Time L."_s,
    };
    mp(DelayTimeSyncSwitch) = Args {
        .id = id(IdRegion::Master, 97), // never change
        .id_string = "fx.delay.time_sync"_s,
        .value_config = val_config_helpers::Bool({.default_state = true}),
        .modules = {ParameterModule::Effect, ParameterModule::Delay},
        .name = "On"_s,
        .gui_label = "Tempo Sync"_s,
        .tooltip =
            "Enable Tempo Sync to set the delay times as note lengths that follow the host's tempo, keeping the repeats in time with your track. With it off, the times are dialled in freely in milliseconds."_s,
    };
    mp(DelayMix) = Args {
        .id = id(IdRegion::Master, 98), // never change
        .id_string = "fx.delay.mix"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 50}),
        .modules = {ParameterModule::Effect, ParameterModule::Delay},
        .name = "Mix"_s,
        .gui_label = "Mix"_s,
        .tooltip = "Blend between the dry input and the delayed signal."_s,
    };
    mp(DelayOn) = Args {
        .id = id(IdRegion::Master, 99), // never change
        .id_string = "fx.delay.on"_s,
        .value_config = val_config_helpers::Bool({.default_state = false}),
        .modules = {ParameterModule::Effect, ParameterModule::Delay},
        .name = "On"_s,
        .gui_label = "Delay"_s,
        .tooltip = "Enable/disable this effect."_s,
    };
    mp(DelayFeedback) = Args {
        .id = id(IdRegion::Master, 100), // never change
        .id_string = "fx.delay.feedback"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 50}),
        .modules = {ParameterModule::Effect, ParameterModule::Delay},
        .name = "Feedback"_s,
        .gui_label = "Feedback"_s,
        .tooltip =
            "Feedback sets how long the echoes trail on for: low amounts give a handful of repeats, while high amounts carry on long after the note has gone. It works by feeding each repeat back in to make the next one."_s,
    };

    // =====================================================================================================
    mp(PhaserFeedback) = Args {
        .id = id(IdRegion::Master, 82), // never change
        .id_string = "fx.phaser.feedback"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 40}),
        .modules = {ParameterModule::Effect, ParameterModule::Phaser},
        .name = "Feedback"_s,
        .gui_label = "Feedback"_s,
        .tooltip =
            "Feedback routes the phased signal back into the filters, sharpening the peaks and deepening the notches. Small amounts keep it as a gentle swoosh, while higher amounts give the sweep a resonant, whistling edge."_s,
        .related_params_group = 1,
    };
    mp(PhaserModFreqHz) = Args {
        .id = id(IdRegion::Master, 83), // never change
        .id_string = "fx.phaser.mod_freq"_s,
        .value_config = val_config_helpers::HzSlow({
            .default_hz = 0.2f,
            .exponent = 2.5f,
            .range = {0.01f, 20},
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Phaser},
        .name = "Mod Rate"_s,
        .gui_label = "Rate"_s,
        .tooltip =
            "The Rate sets how quickly the peaks sweep up and down the frequency range. Slow rates give a gentle, drifting movement, while faster rates turn the sweep into a warble."_s,
        .related_params_group = 3,
    };
    mp(PhaserCenterSemitones) = Args {
        .id = id(IdRegion::Master, 84), // never change
        .id_string = "fx.phaser.center"_s,
        .value_config = val_config_helpers::Semitones({
            .default_val = 60,
            .range = {8, 136},
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Phaser},
        .name = "Center Frequency"_s,
        .gui_label = "Freq"_s,
        .tooltip =
            "Freq sets the centre of the sweep: the frequency that the peaks and notches travel around. Keep it low for a deep, throaty movement, or raise it to place the phasing amongst the brighter harmonics."_s,
        .related_params_group = 0,
        .flags = {.cutoff_frequency = true},
    };
    mp(PhaserShape) = Args {
        .id = id(IdRegion::Master, 85), // never change
        .id_string = "fx.phaser.shape"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 50}),
        .modules = {ParameterModule::Effect, ParameterModule::Phaser},
        .name = "Shape"_s,
        .gui_label = "Shape"_s,
        .tooltip =
            "Shape sets how many peaks and notches are carved into the sound. Turned down there's a single broad one for a soft, vowel-like sweep; turned up there are more of them stacked up the spectrum for a richer, more obvious phasing."_s,
        .related_params_group = 2,
    };
    mp(PhaserModDepth) = Args {
        .id = id(IdRegion::Master, 86), // never change
        .id_string = "fx.phaser.mod_depth"_s,
        .value_config = val_config_helpers::Semitones({.default_val = 20, .range = {0, 48}}),
        .modules = {ParameterModule::Effect, ParameterModule::Phaser},
        .name = "Mod Depth"_s,
        .gui_label = "Depth"_s,
        .tooltip =
            "The Depth sets how far the peaks travel either side of the Freq setting. Small amounts give a narrow, shimmering movement, while larger amounts sweep across the whole spectrum.\n\nTip: with Depth all the way down the peaks hold still, leaving a fixed colouration that you can sweep by hand with Freq."_s,
        .related_params_group = 3,
    };
    mp(PhaserStereoAmount) = Args {
        .id = id(IdRegion::Master, 87), // never change
        .id_string = "fx.phaser.stereo_amount"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 5}),
        .modules = {ParameterModule::Effect, ParameterModule::Phaser},
        .name = "Stereo Amount"_s,
        .gui_label = "Stereo"_s,
        .tooltip =
            "Stereo offsets the left and right sweeps from each other so the movement drifts across the stereo image. At zero both channels sweep together; at maximum they sweep in opposite directions, for a wide, swirling feel."_s,
        .related_params_group = 4,
    };
    mp(PhaserMix) = Args {
        .id = id(IdRegion::Master, 88), // never change
        .id_string = "fx.phaser.mix"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 50}),
        .modules = {ParameterModule::Effect, ParameterModule::Phaser},
        .name = "Mix"_s,
        .gui_label = "Mix"_s,
        .tooltip = "Blend between the dry input and the phased signal."_s,
        .related_params_group = 5,
    };
    mp(PhaserOn) = Args {
        .id = id(IdRegion::Master, 89), // never change
        .id_string = "fx.phaser.on"_s,
        .value_config = val_config_helpers::Bool({.default_state = false}),
        .modules = {ParameterModule::Effect, ParameterModule::Phaser},
        .name = "On"_s,
        .gui_label = "Phaser"_s,
        .tooltip = "Enable/disable this effect."_s,
    };

    // =====================================================================================================
    // Shared with each layer's EQ, which has the same bands and types.
    constexpr String k_eq_type_tooltip =
        "Choose the shape of this band: a peak or shelf for boosting and cutting, a notch for removing a narrow slice, or a pass filter for rolling off one end of the spectrum.\n\n"
        "Only the Peak, Low-shelf and High-shelf types use the Gain knob; with the others it's inactive.";
    constexpr String k_eq_freq_tooltip =
        "Frequency sets where this band does its work: the centre of a peak or notch, the corner of a shelf, or the cutoff of a pass filter.";
    constexpr String k_eq_resonance_tooltip =
        "Resonance sets how tightly the band is focused. For the Peak and Notch types it's the width, going from broad and gentle to tight and focused. The shelves use it to steepen the transition at their corner, and the pass filters use it to add a peak at the cutoff.";
    constexpr String k_eq_gain_tooltip =
        "Gain sets how far this band boosts or cuts at its frequency.\n\n"
        "Only the Peak, Low-shelf and High-shelf types use Gain. The notch and pass filters always cut by their own fixed shape, so with those the knob is inactive.";

    mp(EqOn) = Args {
        .id = id(IdRegion::Master, 120), // never change
        .id_string = "fx.eq.on"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Bool({.default_state = false}),
        .modules = {ParameterModule::Effect, ParameterModule::Eq},
        .name = "On"_s,
        .gui_label = "EQ"_s,
        .tooltip = "Enable/disable this effect."_s,
    };
    mp(EqMix) = Args {
        .id = id(IdRegion::Master, 121), // never change
        .id_string = "fx.eq.mix"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Percent({.default_percent = 100}),
        .modules = {ParameterModule::Effect, ParameterModule::Eq},
        .name = "Mix"_s,
        .gui_label = "Mix"_s,
        .tooltip = "Blend between the dry input and the equalised signal."_s,
    };
    mp(EqType1) = Args {
        .id = id(IdRegion::Master, 122), // never change
        .id_string = "fx.eq.band1.type"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Menu(
            {.type = ParamDescriptor::MenuType::EqType, .default_val = (u32)EqType::LowShelf}),
        .modules = {ParameterModule::Effect, ParameterModule::Eq, ParameterModule::Band1},
        .name = "Type"_s,
        .gui_label = "Type"_s,
        .tooltip = k_eq_type_tooltip,
    };
    mp(EqFreq1) = Args {
        .id = id(IdRegion::Master, 123), // never change
        .id_string = "fx.eq.band1.freq"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Filter({.default_hz = 100}),
        .modules = {ParameterModule::Effect, ParameterModule::Eq, ParameterModule::Band1},
        .name = "Frequency"_s,
        .gui_label = "Freq"_s,
        .tooltip = k_eq_freq_tooltip,
        .flags = {.cutoff_frequency = true},
    };
    mp(EqResonance1) = Args {
        .id = id(IdRegion::Master, 124), // never change
        .id_string = "fx.eq.band1.resonance"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Percent({.default_percent = 20}),
        .modules = {ParameterModule::Effect, ParameterModule::Eq, ParameterModule::Band1},
        .name = "Resonance"_s,
        .gui_label = "Reso"_s,
        .tooltip = k_eq_resonance_tooltip,
    };
    mp(EqGain1) = Args {
        .id = id(IdRegion::Master, 125), // never change
        .id_string = "fx.eq.band1.gain"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Gain({.default_db = 0}),
        .modules = {ParameterModule::Effect, ParameterModule::Eq, ParameterModule::Band1},
        .name = "Gain"_s,
        .gui_label = "Gain"_s,
        .tooltip = k_eq_gain_tooltip,
    };
    mp(EqType2) = Args {
        .id = id(IdRegion::Master, 126), // never change
        .id_string = "fx.eq.band2.type"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Menu(
            {.type = ParamDescriptor::MenuType::EqType, .default_val = (u32)EqType::Peak}),
        .modules = {ParameterModule::Effect, ParameterModule::Eq, ParameterModule::Band2},
        .name = "Type"_s,
        .gui_label = "Type"_s,
        .tooltip = k_eq_type_tooltip,
    };
    mp(EqFreq2) = Args {
        .id = id(IdRegion::Master, 127), // never change
        .id_string = "fx.eq.band2.freq"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Filter({.default_hz = 1000}),
        .modules = {ParameterModule::Effect, ParameterModule::Eq, ParameterModule::Band2},
        .name = "Frequency"_s,
        .gui_label = "Freq"_s,
        .tooltip = k_eq_freq_tooltip,
        .flags = {.cutoff_frequency = true},
    };
    mp(EqResonance2) = Args {
        .id = id(IdRegion::Master, 128), // never change
        .id_string = "fx.eq.band2.resonance"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Percent({.default_percent = 20}),
        .modules = {ParameterModule::Effect, ParameterModule::Eq, ParameterModule::Band2},
        .name = "Resonance"_s,
        .gui_label = "Reso"_s,
        .tooltip = k_eq_resonance_tooltip,
    };
    mp(EqGain2) = Args {
        .id = id(IdRegion::Master, 129), // never change
        .id_string = "fx.eq.band2.gain"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Gain({.default_db = 0}),
        .modules = {ParameterModule::Effect, ParameterModule::Eq, ParameterModule::Band2},
        .name = "Gain"_s,
        .gui_label = "Gain"_s,
        .tooltip = k_eq_gain_tooltip,
    };
    mp(EqType3) = Args {
        .id = id(IdRegion::Master, 130), // never change
        .id_string = "fx.eq.band3.type"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Menu(
            {.type = ParamDescriptor::MenuType::EqType, .default_val = (u32)EqType::HighShelf}),
        .modules = {ParameterModule::Effect, ParameterModule::Eq, ParameterModule::Band3},
        .name = "Type"_s,
        .gui_label = "Type"_s,
        .tooltip = k_eq_type_tooltip,
    };
    mp(EqFreq3) = Args {
        .id = id(IdRegion::Master, 131), // never change
        .id_string = "fx.eq.band3.freq"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Filter({.default_hz = 8000}),
        .modules = {ParameterModule::Effect, ParameterModule::Eq, ParameterModule::Band3},
        .name = "Frequency"_s,
        .gui_label = "Freq"_s,
        .tooltip = k_eq_freq_tooltip,
        .flags = {.cutoff_frequency = true},
    };
    mp(EqResonance3) = Args {
        .id = id(IdRegion::Master, 132), // never change
        .id_string = "fx.eq.band3.resonance"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Percent({.default_percent = 20}),
        .modules = {ParameterModule::Effect, ParameterModule::Eq, ParameterModule::Band3},
        .name = "Resonance"_s,
        .gui_label = "Reso"_s,
        .tooltip = k_eq_resonance_tooltip,
    };
    mp(EqGain3) = Args {
        .id = id(IdRegion::Master, 133), // never change
        .id_string = "fx.eq.band3.gain"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Gain({.default_db = 0}),
        .modules = {ParameterModule::Effect, ParameterModule::Eq, ParameterModule::Band3},
        .name = "Gain"_s,
        .gui_label = "Gain"_s,
        .tooltip = k_eq_gain_tooltip,
    };

    // =====================================================================================================
    mp(LegacyConvolutionReverbHighpass) = Args {
        .id = id(IdRegion::Master, 65), // never change
        .id_string = "fx.convolution_reverb.legacy_highpass"_s,
        .value_config = val_config_helpers::LegacyFilter({.default_hz = 30}),
        .modules = {ParameterModule::Effect, ParameterModule::ConvolutionReverb},
        .name = "Legacy High-pass"_s,
        .gui_label = "High-pass"_s,
        .tooltip = "Legacy high-pass parameter. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(ConvolutionReverbHighpass) = Args {
        .id = id(IdRegion::Master, 108), // never change
        .id_string = "fx.convolution_reverb.highpass"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Filter({.default_hz = 30}),
        .modules = {ParameterModule::Effect, ParameterModule::ConvolutionReverb},
        .name = "High-pass"_s,
        .gui_label = "High-pass"_s,
        .tooltip =
            "Use the high-pass to roll off the low end of the reverb to avoid muddy bass. It applies to the reverbed signal alone, before the Mix blend."_s,
        .flags = {.cutoff_frequency = true},
    };
    mp(LegacyConvolutionReverbWet) = Args {
        .id = id(IdRegion::Master, 66), // never change
        .id_string = "fx.convolution_reverb.legacy_wet"_s,
        .value_config = val_config_helpers::Volume({.default_db = -30}),
        .modules = {ParameterModule::Effect, ParameterModule::ConvolutionReverb},
        .name = "Legacy Wet"_s,
        .gui_label = "Wet"_s,
        .tooltip = "Legacy processed-signal volume. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(LegacyConvolutionReverbDry) = Args {
        .id = id(IdRegion::Master, 67), // never change
        .id_string = "fx.convolution_reverb.legacy_dry"_s,
        .value_config = val_config_helpers::Volume({.default_db = 0}),
        .modules = {ParameterModule::Effect, ParameterModule::ConvolutionReverb},
        .name = "Legacy Dry"_s,
        .gui_label = "Dry"_s,
        .tooltip = "Legacy unprocessed-signal volume. Kept for backwards-compatibility with DAW automation"_s,
        .flags = {.legacy = true},
    };
    mp(ConvolutionReverbMix) = Args {
        .id = id(IdRegion::Master, 113), // never change
        .id_string = "fx.convolution_reverb.mix"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Percent({.default_percent = 25}),
        .modules = {ParameterModule::Effect, ParameterModule::ConvolutionReverb},
        .name = "Mix"_s,
        .gui_label = "Mix"_s,
        .tooltip = "Blend between the dry input and the reverb signal."_s,
    };
    mp(ConvolutionReverbOutput) = Args {
        .id = id(IdRegion::Master, 114), // never change
        .id_string = "fx.convolution_reverb.output"_s,
        .added_in_generation = 1,
        .value_config = val_config_helpers::Volume({.default_db = 0, .max_db = 18}),
        .modules = {ParameterModule::Effect, ParameterModule::ConvolutionReverb},
        .name = "Output"_s,
        .gui_label = "Output"_s,
        .tooltip = "The effect's output level, applied after the Mix blend."_s,
    };
    mp(ConvolutionReverbOn) = Args {
        .id = id(IdRegion::Master, 68), // never change
        .id_string = "fx.convolution_reverb.on"_s,
        .value_config = val_config_helpers::Bool({.default_state = false}),
        .modules = {ParameterModule::Effect, ParameterModule::ConvolutionReverb},
        .name = "On"_s,
        .gui_label = "Convol Reverb"_s,
        .tooltip = "Enable/disable this effect."_s,
    };

    // =====================================================================================================
    mp(ReverbDecayTimeMs) = Args {
        .id = id(IdRegion::Master, 69), // never change
        .id_string = "fx.reverb.decay_time"_s,
        .value_config = val_config_helpers::Ms({
            .projection = {{10, 60000}, 5},
            .default_ms = 1000,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Reverb},
        .name = "Decay Time"_s,
        .gui_label = "Decay"_s,
        .tooltip =
            "The Decay Time sets how long the tail takes to fade away once a sound stops. It holds steady whatever the Size, so you can choose the length of the reverb and the character of the space separately."_s,
        .related_params_group = 0,
    };

    mp(ReverbPreLowPassCutoff) = Args {
        .id = id(IdRegion::Master, 70), // never change
        .id_string = "fx.reverb.pre_lowpass_cutoff"_s,
        .value_config = val_config_helpers::Semitones({.default_val = 128}),
        .modules = {ParameterModule::Effect, ParameterModule::Reverb},
        .name = "Pre Low-pass Cutoff"_s,
        .gui_label = "Pre LP"_s,
        .tooltip =
            "The Pre LP is a low-pass filter cutoff for rolling the highs off the signal on its way into the reverb, for a darker, more distant space. The dry signal keeps its full range."_s,
        .related_params_group = 2,
        .flags = {.cutoff_frequency = true},
    };

    mp(ReverbPreHighPassCutoff) = Args {
        .id = id(IdRegion::Master, 71), // never change
        .id_string = "fx.reverb.pre_highpass_cutoff"_s,
        .value_config = val_config_helpers::Semitones({.default_val = 0}),
        .modules = {ParameterModule::Effect, ParameterModule::Reverb},
        .name = "Pre High-pass Cutoff"_s,
        .gui_label = "Pre HP"_s,
        .tooltip =
            "The Pre HP is a high-pass filter cutoff for rolling the lows off the signal on its way into the reverb, keeping the tail clear so the bass stays tight and centred. The dry signal keeps its full range."_s,
        .related_params_group = 2,
        .flags = {.cutoff_frequency = true},
    };

    mp(ReverbLowShelfCutoff) = Args {
        .id = id(IdRegion::Master, 72), // never change
        .id_string = "fx.reverb.low_shelf_cutoff"_s,
        .value_config = val_config_helpers::Semitones({.default_val = 40}),
        .modules = {ParameterModule::Effect, ParameterModule::Reverb},
        .name = "Low-shelf Cutoff"_s,
        .gui_label = "Lo-Shelf"_s,
        .tooltip =
            "The Lo-Shelf sets the frequency below which the reverb tail is cut by the Lo-Gain amount. Turn Lo-Gain down to hear it work."_s,
        .related_params_group = 3,
        .flags = {.cutoff_frequency = true},
    };

    auto const shelf_gain_value_config = ParamDescriptor::ConstructorArgs::ValueConfig {
        .linear_range = {0, 1},
        .projection = ParamDescriptor::Projection {.range = {-24, 0}, .exponent = 0.5f},
        .default_linear_value = 1,
        .display_format = ParamDisplayFormat::VolumeDbRange,
    };

    mp(ReverbLowShelfGain) = Args {
        .id = id(IdRegion::Master, 73), // never change
        .id_string = "fx.reverb.low_shelf_gain"_s,
        .value_config = shelf_gain_value_config,
        .modules = {ParameterModule::Effect, ParameterModule::Reverb},
        .name = "Low Gain"_s,
        .gui_label = "Lo-Gain"_s,
        .tooltip =
            "The Lo-Gain sets how much the reverb tail is cut below the Lo-Shelf frequency. The cut builds up as the tail recirculates, so the low end thins out as the reverb fades - handy for stopping long tails clouding the bass.",
        .related_params_group = 3,
    };

    mp(ReverbHighShelfCutoff) = Args {
        .id = id(IdRegion::Master, 74), // never change
        .id_string = "fx.reverb.high_shelf_cutoff"_s,
        .value_config = val_config_helpers::Semitones({.default_val = 128}),
        .modules = {ParameterModule::Effect, ParameterModule::Reverb},
        .name = "High-shelf Cutoff"_s,
        .gui_label = "Hi-Shelf"_s,
        .tooltip =
            "The Hi-Shelf sets the frequency above which the reverb tail is cut by the Hi-Gain amount. Turn Hi-Gain down to hear it work."_s,
        .related_params_group = 4,
        .flags = {.cutoff_frequency = true},
    };

    mp(ReverbHighShelfGain) = Args {
        .id = id(IdRegion::Master, 75), // never change
        .id_string = "fx.reverb.high_shelf_gain"_s,
        .value_config = shelf_gain_value_config,
        .modules = {ParameterModule::Effect, ParameterModule::Reverb},
        .name = "High Gain"_s,
        .gui_label = "Hi-Gain"_s,
        .tooltip =
            "The Hi-Gain sets how much the reverb tail is cut above the Hi-Shelf frequency. The cut builds up as the tail recirculates, so the highs die away first, just as soft furnishings absorb them in a real room.",
        .related_params_group = 4,
    };

    mp(ReverbChorusAmount) = Args {
        .id = id(IdRegion::Master, 76), // never change
        .id_string = "fx.reverb.chorus_amount"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 50}),
        .modules = {ParameterModule::Effect, ParameterModule::Reverb},
        .name = "Chorus Amount"_s,
        .gui_label = "Depth"_s,
        .tooltip =
            "The Depth sets how far the reverb's reflections drift, smearing the resonances that build up in the tail. A little stops long tails ringing; more gives an obvious shimmer and movement."_s,
        .related_params_group = 1,
    };

    mp(ReverbChorusFrequency) = Args {
        .id = id(IdRegion::Master, 77), // never change
        .id_string = "fx.reverb.chorus_freq"_s,
        .value_config = val_config_helpers::Hz({
            .projection = {.range = {0.003f, 2}, .exponent = 4.5f},
            .default_hz = 0.01f,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Reverb},
        .name = "Chorus Frequency"_s,
        .gui_label = "Mod Rate"_s,
        .tooltip =
            "The Mod Rate sets how quickly the drift set by Depth moves through the tail. Very slow rates give a gentle, breathing wash, while faster rates add a distinct warble."_s,
        .related_params_group = 1,
    };

    mp(ReverbSize) = Args {
        .id = id(IdRegion::Master, 78), // never change
        .id_string = "fx.reverb.size"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 50}),
        .modules = {ParameterModule::Effect, ParameterModule::Reverb},
        .name = "Size"_s,
        .gui_label = "Size"_s,
        .tooltip =
            "The Size scales the spacing of the simulated reflections, setting how large the space feels. Small values pack them together for a boxy, coloured character; large values spread them out for something open and airy."_s,
        .related_params_group = 0,
    };

    mp(ReverbDelay) = Args {
        .id = id(IdRegion::Master, 79), // never change
        .id_string = "fx.reverb.delay"_s,
        .value_config = val_config_helpers::Ms({
            .projection = {{0, 1000}, 1.5f},
            .default_ms = 0,
        }),
        .modules = {ParameterModule::Effect, ParameterModule::Reverb},
        .name = "Delay"_s,
        .gui_label = "Predelay"_s,
        .tooltip =
            "The Predelay holds the reverb back for a moment so the dry sound is heard on its own first. Short amounts keep the sound upfront and defined, while longer amounts push the walls further away."_s,
        .related_params_group = 0,
    };

    mp(ReverbMix) = Args {
        .id = id(IdRegion::Master, 80), // never change
        .id_string = "fx.reverb.mix"_s,
        .value_config = val_config_helpers::Percent({.default_percent = 50}),
        .modules = {ParameterModule::Effect, ParameterModule::Reverb},
        .name = "Mix"_s,
        .gui_label = "Mix"_s,
        .tooltip = "Blend between the dry input and the reverb signal."_s,
        .related_params_group = 8,
    };

    mp(ReverbOn) = Args {
        .id = id(IdRegion::Master, 81), // never change
        .id_string = "fx.reverb.on"_s,
        .value_config = val_config_helpers::Bool({.default_state = false}),
        .modules = {ParameterModule::Effect, ParameterModule::Reverb},
        .name = "On"_s,
        .gui_label = "Reverb"_s,
        .tooltip = "Enable/disable this effect."_s,
    };

    mp(LimiterOn) = Args {
        .id = id(IdRegion::Master, 140), // never change
        .id_string = "fx.limiter.on"_s,
        .added_in_generation = 6,
        .value_config = val_config_helpers::Bool({.default_state = false}),
        .modules = {ParameterModule::Effect, ParameterModule::Limiter},
        .name = "On"_s,
        .gui_label = "Limiter"_s,
        .tooltip = "Enable/disable this effect."_s,
    };
    mp(LimiterMix) = Args {
        .id = id(IdRegion::Master, 141), // never change
        .id_string = "fx.limiter.mix"_s,
        .added_in_generation = 6,
        .value_config = val_config_helpers::Percent({.default_percent = 100}),
        .modules = {ParameterModule::Effect, ParameterModule::Limiter},
        .name = "Mix"_s,
        .gui_label = "Mix"_s,
        .tooltip = "Blend between the dry input and the limited signal."_s,
    };
    mp(LimiterGain) = Args {
        .id = id(IdRegion::Master, 142), // never change
        .id_string = "fx.limiter.gain"_s,
        .added_in_generation = 6,
        .value_config = val_config_helpers::Gain({.default_db = 0}),
        .modules = {ParameterModule::Effect, ParameterModule::Limiter},
        .name = "Gain"_s,
        .gui_label = "Gain"_s,
        .tooltip =
            "Boost the level going into the limiter. The harder you push, the more it's limited, making the sound louder and denser."_s,
    };
    mp(LimiterCeiling) = Args {
        .id = id(IdRegion::Master, 143), // never change
        .id_string = "fx.limiter.ceiling"_s,
        .added_in_generation = 6,
        .value_config =
            ParamDescriptor::ConstructorArgs::ValueConfig {
                .linear_range = {-12, 0},
                .projection = k_nullopt,
                .default_linear_value = -1.0f,
                .display_format = ParamDisplayFormat::VolumeDbRange,
            },
        .modules = {ParameterModule::Effect, ParameterModule::Limiter},
        .name = "Ceiling"_s,
        .gui_label = "Ceiling"_s,
        .tooltip =
            "The level the output is never allowed to exceed. Leaving a small margin below 0 dB gives headroom for whatever comes after Floe."_s,
    };

    // =====================================================================================================
    for (auto const layer_index : Range(k_num_layers)) {
        using enum LayerParamIndex;

        auto lp = [&result, layer_index](LayerParamIndex index) -> ParamDescriptor& {
            auto const global_index = ParamIndexFromLayerParamIndex(layer_index, index);
            return result.params[ToInt(global_index)];
        };

        IdRegion region {};
        ParameterModule layer_module {};
        switch (layer_index) {
            case 0:
                region = IdRegion::Layer1;
                layer_module = ParameterModule::Layer1;
                break;
            case 1:
                region = IdRegion::Layer2;
                layer_module = ParameterModule::Layer2;
                break;
            case 2:
                region = IdRegion::Layer3;
                layer_module = ParameterModule::Layer3;
                break;
            default: throw "create a new region & module for this layer";
        }

        // Picks one of three id_string literals based on the current layer. Use the LAYER_ID(suffix) macro
        // below to expand a single suffix into three "layerN.<suffix>" literals via preprocessor string
        // concatenation - this keeps id_strings as views into static string-literal storage.
        auto layer_id = [layer_index](String l1, String l2, String l3) -> String {
            switch (layer_index) {
                case 0: return l1;
                case 1: return l2;
                case 2: return l3;
            }
            return {};
        };
#define LAYER_ID(suffix) layer_id("layer1." suffix ""_s, "layer2." suffix ""_s, "layer3." suffix ""_s)

        // =================================================================================================
        lp(Volume) = Args {
            .id = id(region, 0), // never change
            .id_string = LAYER_ID("volume"),
            .value_config = val_config_helpers::Volume({.default_db = -6}),
            .modules = {layer_module},
            .name = "Volume"_s,
            .gui_label = "Volume"_s,
            .tooltip =
                "The Layer Volume sets the level of this layer.\n\n"
                "The marks on the slider show the level of each sounding voice: its velocity, key range fade and any MPE volume expression.\n\n"
                "Tip: to change how velocity relates to volume, edit the velocity to volume curve on the CONFIG tab."_s,
        };
        lp(Mute) = Args {
            .id = id(region, 1), // never change
            .id_string = LAYER_ID("mute"),
            .value_config = val_config_helpers::Bool({.default_state = false}),
            .modules = {layer_module},
            .name = "Mute"_s,
            .gui_label = "Mute"_s,
            .tooltip =
                "Mute silences this layer. Handy for hearing how the other layers sit together while you're designing a sound.\n\n"
                "A muted layer keeps running in the background exactly as if you could hear it, so when you unmute, the sound carries on seamlessly from wherever it has naturally got to. If you're trying to save CPU, unload the Instrument instead.\n\n"
                "If a layer is still audible after muting it, check whether it's also soloed: Solo takes priority over Mute."_s,
        };
        lp(Solo) = Args {
            .id = id(region, 2), // never change
            .id_string = LAYER_ID("solo"),
            .value_config = val_config_helpers::Bool({.default_state = false}),
            .modules = {layer_module},
            .name = "Solo"_s,
            .gui_label = "Solo"_s,
            .tooltip =
                "Solo lets you hear this layer on its own. Any layer that isn't soloed goes quiet. Handy for focusing on one part of a sound while you're designing it.\n\n"
                "Silenced layers keep running in the background exactly as if you could hear them, so when you unsolo, they carry on seamlessly from wherever they have naturally got to. If you're trying to save CPU, unload their Instruments instead.\n\n"
                "If a layer has gone quiet unexpectedly, check whether another layer is soloed. And if a muted layer is still audible, that's because Solo takes priority over Mute."_s,
        };
        lp(Pan) = Args {
            .id = id(region, 3), // never change
            .id_string = LAYER_ID("pan"),
            .value_config = val_config_helpers::BidirectionalPercent({
                .default_percent = 0,
                .display_format = ParamDisplayFormat::Pan,
            }),
            .modules = {layer_module},
            .name = "Pan"_s,
            .gui_label = "Pan"_s,
            .tooltip =
                "Pan places this layer in the stereo field, anywhere from fully left to fully right.\n\n"
                "It uses a constant-power pan law (-3 dB at centre), so the layer stays at the same perceived loudness wherever you put it.\n\n"
                "Pan is applied after the Stereo control, so you can narrow a wide sound first and then place it as a single point."_s,
        };
        lp(StereoWidth) = Args {
            .id = id(region, 95), // never change
            .id_string = LAYER_ID("stereo_width"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::BidirectionalPercent({
                .default_percent = 0,
                .display_format = ParamDisplayFormat::Percent,
            }),
            .modules = {layer_module},
            .name = "Stereo Width"_s,
            .gui_label = "Stereo"_s,
            .tooltip =
                "Stereo narrows or widens this layer's stereo image. Negative values pull it toward mono, positive values push it wider, and 0% leaves the sound as recorded.\n\n"
                "It works by splitting the sound into mid (what both channels share) and side (what differs between them), then rebalancing the two with a constant-power crossfade. At -100% only the mid remains; at +100% only the side, so anything dead centre disappears. Mono sounds have no side, so pushing to +100% silences them."_s,
        };
        lp(TuneCents) = Args {
            .id = id(region, 4), // never change
            .id_string = LAYER_ID("tune_cents"),
            .value_config =
                {
                    .linear_range {-1, 1},
                    .projection = ParamDescriptor::Projection {{-1200, 1200}, 1.8f},
                    .default_linear_value = 0,
                    .display_format = ParamDisplayFormat::Cents,
                },
            .modules = {layer_module},
            .name = "Detune Cents"_s,
            .gui_label = "Detune"_s,
            .tooltip =
                "Detune fine-tunes this layer's pitch in cents (100 cents is one semitone). This works by speeding up or slowing down the audio."_s,
        };
        lp(LegacyTuneSemitone) = Args {
            .id = id(region, 5), // never change
            .id_string = LAYER_ID("tune_semitones"),
            .value_config = val_config_helpers::Int({.range = {-36, 36}, .default_val = 0}),
            .modules = {layer_module},
            .name = "Pitch Semitones (Legacy)"_s,
            .gui_label = "Pitch"_s,
            .tooltip =
                "Legacy layer pitch in semitones. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(TuneSemitone) = Args {
            .id = id(region, 102), // never change
            .id_string = LAYER_ID("tune_semitones_v2"),
            .added_in_generation = 6,
            .value_config = val_config_helpers::Int({.range = {-88, 88}, .default_val = 0}),
            .modules = {layer_module},
            .name = "Pitch Semitones"_s,
            .gui_label = "Pitch"_s,
            .tooltip =
                "Pitch moves this layer up or down in semitones. This works by speeding up or slowing down the audio.\n\n"
                "Tip: for a multisampled Instrument, you might get better results from Transpose on the CONFIG tab. It changes which samples are played rather than processing them, which can sound more natural."_s,
        };

        // =================================================================================================
        lp(LoopMode) = Args {
            .id = id(region, 49), // never change
            .id_string = LAYER_ID("loop.mode"),
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LoopMode,
                .default_val = (u32)LoopMode::InstrumentDefault,
            }),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Loop},
            .name = "Loop Mode"_s,
            .gui_label = "Loop"_s,
            .tooltip =
                "Select the Loop Mode for this layer. Floe can loop a portion of the sound for as long as you hold a note, so even a short sample can sustain indefinitely.\n\n"
                "Some Instruments come with loop points built in, while others let you set your own on the waveform. You can also turn looping off. There's 2 modes: 'standard' wrap-around loops jump from the loop end back to the start; 'ping-pong' loops bounce back and forth, alternating playback direction.\n\n"
                "The options that are available depend on the Instrument: library authors can provide built-in loops, allow or disallow custom loops, or require that certain sounds always loop."_s,
        };
        lp(LoopStart) = Args {
            .id = id(region, 7), // never change
            .id_string = LAYER_ID("loop.start"),
            .value_config = val_config_helpers::Percent(
                {.default_percent = 0, .display_format = ParamDisplayFormat::Percent2dp}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Loop},
            .name = "Start"_s,
            .gui_label = "Start"_s,
            .tooltip =
                "Set the loop start point, where the loop begins within the sample. While a note is held, playback loops between here and the loop end."_s,
        };
        lp(LoopEnd) = Args {
            .id = id(region, 8), // never change
            .id_string = LAYER_ID("loop.end"),
            .value_config = val_config_helpers::Percent(
                {.default_percent = 100, .display_format = ParamDisplayFormat::Percent2dp}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Loop},
            .name = "End"_s,
            .gui_label = "End"_s,
            .tooltip =
                "Set the loop end point, where the loop finishes within the sample. While a note is held, playback loops between the loop start and here."_s,
        };
        lp(LoopCrossfade) = Args {
            .id = id(region, 9), // never change
            .id_string = LAYER_ID("loop.crossfade"),
            .value_config = val_config_helpers::Percent(
                {.default_percent = 1, .display_format = ParamDisplayFormat::Percent2dp}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Loop},
            .name = "Crossfade Size"_s,
            .gui_label = "XFade"_s,
            .tooltip =
                "Set the size of the loop crossfade, which blends audio across the loop point so the loop doesn't click. A small amount usually helps, especially for sustained or tonal sounds.\n\n"
                "Floe keeps the crossfade within the loop and the sample, so it shrinks automatically if you make the loop too small for it."_s,
        };
        lp(SampleOffset) = Args {
            .id = id(region, 11), // never change
            .id_string = LAYER_ID("sample_offset"),
            .value_config = val_config_helpers::Percent(
                {.default_percent = 0, .display_format = ParamDisplayFormat::Percent2dp}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Loop},
            .name = "Sample Start Offset"_s,
            .gui_label = "Start"_s,
            .tooltip = "Change the starting point of the sample"_s,
        };
        lp(Reverse) = Args {
            .id = id(region, 12), // never change
            .id_string = LAYER_ID("reverse"),
            .value_config = val_config_helpers::Bool({.default_state = false}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Loop},
            .name = "Reverse On"_s,
            .gui_label = "Reverse"_s,
            .tooltip =
                "Play the Instrument's samples backwards, from the end to the start. It works in every play mode and whether looping is on or off. The waveform display flips to match, so playback always runs from left to right (unless in the reverse portion of a ping-pong loop)."};

        // =================================================================================================
        lp(VolEnvOn) = Args {
            .id = id(region, 13), // never change
            .id_string = LAYER_ID("vol_env.on"),
            .value_config = val_config_helpers::Bool({.default_state = true}),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::VolEnv},
            .name = "On"_s,
            .gui_label = "Volume Envelope"_s,
            .tooltip =
                "Switch the volume envelope on or off.\n\n"
                "It's typically best left on. When it's off, every note plays its sample straight through to the end, however briefly you press the key. Handy for one-shot sounds that should always be heard in full. Looping is disabled while the envelope is off, since nothing would ever bring a looping note to an end.\n\n"
                "Careful: with the envelope off, notes can't be cut short, so voices pile up if you play quickly, which costs CPU."_s,
        };
        lp(VolumeAttack) = Args {
            .id = id(region, 14), // never change
            .id_string = LAYER_ID("vol_env.attack"),
            .value_config = val_config_helpers::EnvelopeMs({.default_ms = 0}),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::VolEnv},
            .name = "Attack"_s,
            .gui_label = "Attack"_s,
            .tooltip =
                "Attack sets how long each note takes to fade in. A few milliseconds is enough to avoid clicks if you've moved the sample start point."_s,
        };
        lp(VolumeDecay) = Args {
            .id = id(region, 15), // never change
            .id_string = LAYER_ID("vol_env.decay"),
            .value_config = val_config_helpers::EnvelopeMs({.default_ms = 1000}),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::VolEnv},
            .name = "Decay"_s,
            .gui_label = "Decay"_s,
            .tooltip = "Decay sets how long the note takes to fall to the Sustain level after the attack."_s,
        };
        lp(VolumeSustain) = Args {
            .id = id(region, 16), // never change
            .id_string = LAYER_ID("vol_env.sustain"),
            .value_config = val_config_helpers::Sustain({.default_db = 0}),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::VolEnv},
            .name = "Sustain"_s,
            .gui_label = "Sustain"_s,
            .tooltip =
                "Sustain sets the level the note holds at while the key is down. At 0 dB, Decay has nothing to do."_s,
        };
        lp(VolumeRelease) = Args {
            .id = id(region, 17), // never change
            .id_string = LAYER_ID("vol_env.release"),
            .value_config = val_config_helpers::EnvelopeMs({.default_ms = 800}),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::VolEnv},
            .name = "Release"_s,
            .gui_label = "Release"_s,
            .tooltip = "Release sets how long the note takes to fade out after you lift the key."_s,
        };

        // =================================================================================================
        lp(FilterOn) = Args {
            .id = id(region, 18), // never change
            .id_string = LAYER_ID("filter.on"),
            .value_config = val_config_helpers::Bool({.default_state = false}),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::Filter},
            .name = "On"_s,
            .gui_label = "Filter"_s,
            .tooltip =
                "Switch the filter on or off.\n\n"
                "It's a clean, digital-sounding state-variable filter (12 dB per octave). Every voice gets its own copy, so the filter envelope and the LFO (on the LFO tab) can sweep each note independently.\n\n"
                "Tip: for broader tone shaping, the EQ tab has a three-band equaliser."_s,
        };
        lp(LegacyFilterCutoff) = Args {
            .id = id(region, 19), // never change
            .id_string = LAYER_ID("filter.legacy_cutoff"),
            .value_config = val_config_helpers::LegacyFilter({.default_hz = 6000}),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::Filter},
            .name = "Legacy Cutoff Frequency"_s,
            .gui_label = "Cut"_s,
            .tooltip = "Legacy cutoff parameter. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(FilterCutoff) = Args {
            .id = id(region, 90), // never change
            .id_string = LAYER_ID("filter.cutoff"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Filter({.default_hz = 6000}),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::Filter},
            .name = "Cutoff Frequency"_s,
            .gui_label = "Cut"_s,
            .tooltip =
                "Cutoff Frequency sets where the filter takes effect. The filter envelope and the LFO sweep the cutoff around this value, so it's the centre of any modulation rather than the starting point."_s,
            .flags = {.cutoff_frequency = true},
        };
        lp(LegacyFilterResonance) = Args {
            .id = id(region, 20), // never change
            .id_string = LAYER_ID("filter.legacy_resonance"),
            .value_config = val_config_helpers::Percent({.default_percent = 25}),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::Filter},
            .name = "Legacy Resonance"_s,
            .gui_label = "Res"_s,
            .tooltip = "Legacy resonance parameter. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(FilterResonance) = Args {
            .id = id(region, 69), // never change
            .id_string = LAYER_ID("filter.resonance"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Percent({.default_percent = 0}),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::Filter},
            .name = "Resonance"_s,
            .gui_label = "Res"_s,
            .tooltip =
                "Resonance emphasises the frequencies at the cutoff. At 0% the slope is smooth and rounded; at 100% it peaks by around 20 dB, without ever self-oscillating.\n\n"
                "For the band-pass, notch and band-shelving types it also narrows the band, and for Peak it sets the size of the boost."_s,
        };
        lp(LegacyFilterType) = Args {
            .id = id(region, 21), // never change
            .id_string = LAYER_ID("filter.legacy_type"),
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LegacyLayerFilterType,
                .default_val = (u32)LegacyLayerFilterType::Lowpass,
            }),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::Filter},
            .name = "Legacy Type"_s,
            .gui_label = "Type"_s,
            .tooltip = "Legacy filter type parameter. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(FilterType) = Args {
            .id = id(region, 94), // never change
            .id_string = LAYER_ID("filter.type"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LayerFilterType,
                .default_val = (u32)LayerFilterType::Lowpass,
            }),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::Filter},
            .name = "Type"_s,
            .gui_label = "Type"_s,
            .tooltip =
                "Select the filter type. Hover over the options in the menu for a description of each."_s,
        };
        lp(FilterEnvAmount) = Args {
            .id = id(region, 22), // never change
            .id_string = LAYER_ID("filter.env_amount"),
            .value_config = val_config_helpers::BidirectionalPercent({
                .default_percent = 0,
                .display_format = ParamDisplayFormat::Percent,
            }),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::Filter},
            .name = "Envelope Amount"_s,
            .gui_label = "Env"_s,
            .tooltip =
                "Envelope Amount sets how strongly the filter envelope (shown to the right) moves the cutoff on every note. At 0% the envelope does nothing. Turn it up and the cutoff follows the envelope's shape, rising and falling with it. Turn it down and the cutoff moves the opposite way, falling as the envelope rises.\n\n"
                "The envelope is centred on the Cutoff setting: the top half of the display pushes the cutoff above it, the bottom half pulls it below. A negative amount flips this.\n\n"
                "For example, with a low-pass filter, a long attack opens the sound up gradually at the start of each note."_s,
        };
        lp(FilterAttack) = Args {
            .id = id(region, 23), // never change
            .id_string = LAYER_ID("filter.attack"),
            .value_config = val_config_helpers::EnvelopeMs({.default_ms = 0}),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::Filter},
            .name = "Attack"_s,
            .gui_label = "Attack"_s,
            .tooltip = "Attack sets how long the filter envelope takes to reach its peak."_s,
        };
        lp(FilterDecay) = Args {
            .id = id(region, 24), // never change
            .id_string = LAYER_ID("filter.decay"),
            .value_config = val_config_helpers::EnvelopeMs({.default_ms = 1000}),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::Filter},
            .name = "Decay"_s,
            .gui_label = "Decay"_s,
            .tooltip =
                "Decay sets how long the filter envelope takes to fall to the Sustain level after the attack."_s,
        };
        lp(FilterSustain) = Args {
            .id = id(region, 25), // never change
            .id_string = LAYER_ID("filter.sustain"),
            .value_config = val_config_helpers::Percent({.default_percent = 100}),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::Filter},
            .name = "Sustain"_s,
            .gui_label = "Sustain"_s,
            .tooltip = "Sustain sets the level the filter envelope holds at while the key is down."_s,
        };
        lp(FilterRelease) = Args {
            .id = id(region, 26), // never change
            .id_string = LAYER_ID("filter.release"),
            .value_config = val_config_helpers::EnvelopeMs({.default_ms = 800}),
            .modules = {layer_module, ParameterModule::Main, ParameterModule::Filter},
            .name = "Release"_s,
            .gui_label = "Release"_s,
            .tooltip =
                "Release sets how long the filter envelope takes to fall back after you lift the key."_s,
        };

        // =================================================================================================
        lp(LfoOn) = Args {
            .id = id(region, 27), // never change
            .id_string = LAYER_ID("lfo.on"),
            .value_config = val_config_helpers::Bool({.default_state = false}),
            .modules = {layer_module, ParameterModule::Lfo},
            .name = "On"_s,
            .gui_label = "LFO"_s,
            .tooltip =
                "Switch this layer's LFO on or off.\n\n"
                "Enable Floe's LFO (low frequency oscillator) for adding movement to a one of this layer's controls (such as the volume or filter cutoff)."_s,
        };
        lp(LegacyLfoShape) = Args {
            .id = id(region, 28), // never change
            .id_string = LAYER_ID("lfo.legacy_shape"),
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LegacyLfoShape,
                .default_val = (u32)LegacyLfoShapeV1::Sine,
            }),
            .modules = {layer_module, ParameterModule::Lfo},
            .name = "Legacy Shape"_s,
            .gui_label = "Shape"_s,
            .tooltip = "Legacy LFO shape parameter. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(LfoRestart) = Args {
            .id = id(region, 29), // never change
            .id_string = LAYER_ID("lfo.restart"),
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LfoRestartMode,
                .default_val = (u32)LfoRestartMode::Retrigger,
            }),
            .modules = {layer_module, ParameterModule::Lfo},
            .name = "Mode"_s,
            .gui_label = "Mode"_s,
            .tooltip =
                "Choose where the LFO starts when you play a new note.\n\n"
                "With Retrigger, every note starts the LFO from the beginning of its cycle. With Free, a new note joins in wherever this layer's sounding notes have reached, so every note modulates precisely together."_s,
        };
        lp(LfoAmount) = Args {
            .id = id(region, 30), // never change
            .id_string = LAYER_ID("lfo.amount"),
            .value_config = val_config_helpers::BidirectionalPercent({
                .default_percent = 50,
                .display_format = ParamDisplayFormat::Percent,
            }),
            .modules = {layer_module, ParameterModule::Lfo},
            .name = "Amount"_s,
            .gui_label = "Amount"_s,
            .tooltip =
                "Amount sets how far the LFO moves its target. 0% is no movement at all and 100% is the full range for that target: silence to full level for Volume, a semitone either way for Pitch, and so on.\n\n"
                "Negative values flip the shape upside down, so a falling sawtooth becomes a rising one. For random Shapes this only makes a difference when Variation is set to one of the Identical options. The LFO display shows the shape at the current Amount."_s,
        };
        lp(LegacyLfoDestination) = Args {
            .id = id(region, 31), // never change
            .id_string = LAYER_ID("lfo.legacy_destination"),
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LegacyLfoDestination,
                .default_val = (u32)LegacyLfoDestination::Volume,
            }),
            .modules = {layer_module, ParameterModule::Lfo},
            .name = "Target (Legacy)"_s,
            .gui_label = "Target"_s,
            .tooltip = "Legacy LFO target parameter. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(LegacyLfoRateTempoSynced) = Args {
            .id = id(region, 32), // never change
            .id_string = LAYER_ID("lfo.rate_synced"),
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LegacyLfoSyncedRate,
                .default_val = (u32)LegacyLfoSyncedRate::_1_4,
            }),
            .modules = {layer_module, ParameterModule::Lfo},
            .name = "Time (Tempo Synced) (Legacy)"_s,
            .gui_label = "Time"_s,
            .tooltip = "Legacy LFO rate. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(LfoRateTempoSynced) = Args {
            .id = id(region, 100), // never change
            .id_string = LAYER_ID("lfo.rate_synced_v2"),
            .added_in_generation = 3,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LfoSyncedRate,
                .default_val = (u32)LfoSyncedRate::_1_4,
            }),
            .modules = {layer_module, ParameterModule::Lfo},
            .name = "Time (Tempo Synced)"_s,
            .gui_label = "Time"_s,
            .tooltip =
                "Time sets how long one LFO cycle lasts, as a note length at your DAW's tempo. 1/4 is a quarter note; a D on the end is dotted (one and a half times as long) and a T is triplet (two thirds as long).\n\n"
                "The LFO follows tempo changes, but it isn't locked to the bar: each cycle starts from the note, as set by Mode."_s,
        };
        lp(LfoRateHz) = Args {
            .id = id(region, 33), // never change
            .id_string = LAYER_ID("lfo.rate_hz"),
            .value_config = val_config_helpers::HzSlow({.default_hz = 5}),
            .modules = {layer_module, ParameterModule::Lfo},
            .name = "Time (Hz)"_s,
            .gui_label = "Time"_s,
            .tooltip =
                "Time sets how fast the LFO cycles, in Hz (cycles per second).\n\n"
                "Tip: for movement that stays in time with your track, switch Sync on and choose a note length instead."_s,
        };
        lp(LfoSyncSwitch) = Args {
            .id = id(region, 34), // never change
            .id_string = LAYER_ID("lfo.sync"),
            .value_config = val_config_helpers::Bool({.default_state = true}),
            .modules = {layer_module, ParameterModule::Lfo},
            .name = "Sync On"_s,
            .gui_label = "Sync"_s,
            .tooltip =
                "Sync ties the LFO's speed to your DAW's tempo. When it's on, Time is chosen as a note length that follows the tempo; when it's off, Time is set freely in Hz.\n\n"
                "Both settings are remembered, so you can flick between them without losing either."_s,
        };
        lp(LegacyLfoShapeV2) = Args {
            .id = id(region, 67), // never change
            .id_string = LAYER_ID("lfo.legacy_shape_v2"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LegacyLfoShapeV2,
                .default_val = (u32)LegacyLfoShapeV2::Sine,
            }),
            .modules = {layer_module, ParameterModule::Lfo},
            .name = "Legacy Shape V2"_s,
            .gui_label = "Shape"_s,
            .tooltip =
                "Legacy LFO shape parameter (v2). Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(LfoShape) = Args {
            .id = id(region, 82), // never change
            .id_string = LAYER_ID("lfo.shape"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LfoShape,
                .default_val = (u32)LfoShape::Sine,
            }),
            .modules = {layer_module, ParameterModule::Lfo},
            .name = "Shape"_s,
            .gui_label = "Shape"_s,
            .tooltip =
                "Choose the Shape of the LFO. Alongside the classics there are a few more interesting options, such as random and plucky shapes."_s,
        };
        lp(LfoDestination) = Args {
            .id = id(region, 68), // never change
            .id_string = LAYER_ID("lfo.destination"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LfoDestination,
                .default_val = (u32)LfoDestination::Volume,
            }),
            .modules = {layer_module, ParameterModule::Lfo},
            .name = "Target"_s,
            .gui_label = "Target"_s,
            .tooltip =
                "Choose the Target: what the LFO modulates.\n\n"
                "The modulation is applied relative to the target's current knob/slider. For example, when Volume is chosen, the movement will occur around wherever the layer's volume slider is currently set. Hover over each option for details."_s,
        };
        lp(LfoVariationMode) = Args {
            .id = id(region, 105), // never change
            .id_string = LAYER_ID("lfo.seed_mode"),
            .added_in_generation = 8,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LfoVariationMode,
                .default_val = (u32)param_values::VariationMode::DifferentOnEveryNote,
            }),
            .modules = {layer_module, ParameterModule::Lfo},
            .name = "Variation"_s,
            .gui_label = "Variation"_s,
            .tooltip =
                "Variation decides whether the random shapes move differently on each note or play back the exact same pattern every time. Different on every note suits most sounds, while the Identical options let you capture a particular pattern and save it with the preset.\n\nIn Free mode, a note that joins already-sounding notes follows their pattern.\n\nOpen the menu and hover over each option for details."_s,
        };
        lp(LfoSeed) = Args {
            .id = id(region, 106), // never change
            .id_string = LAYER_ID("lfo.seed"),
            .added_in_generation = 8,
            .value_config = val_config_helpers::Int({.range = {0, 99}, .default_val = 0}),
            .modules = {layer_module, ParameterModule::Lfo},
            .name = "Seed"_s,
            .gui_label = "Seed"_s,
            .tooltip =
                "Seed picks which random pattern repeats. Try a few numbers until you find one you like: it's saved with the preset, so the movement you choose is the movement everyone hears.\n\nSet Variation to one of the Identical options for this to take effect."_s,
        };

        // =================================================================================================
        lp(ResonatorOn) = Args {
            .id = id(region, 110), // never change
            .id_string = LAYER_ID("resonator.on"),
            .added_in_generation = 10,
            .value_config = val_config_helpers::Bool({.default_state = false}),
            .modules = {layer_module, ParameterModule::Resonator},
            .name = "On"_s,
            .gui_label = "Resonator"_s,
            .tooltip =
                "Switch on the Resonator to bring a musical pitch out of this layer's sound. Every note passes through narrow filters tuned to the key you play, so even noise or a recording with no pitch of its own can be played as a melody.\n\n"
                "It comes before the volume envelope and the filter, and it follows the layer's Pitch and Detune as well as pitch bend.\n\n"
                "Tip: turn off Keytrack on the CONFIG tab and the sound itself stays the same on every key, leaving the Resonator to carry the tune."_s,
            .flags = {.experimental = true},
        };
        lp(ResonatorMix) = Args {
            .id = id(region, 111), // never change
            .id_string = LAYER_ID("resonator.mix"),
            .added_in_generation = 10,
            .value_config = val_config_helpers::Percent({.default_percent = 70}),
            .modules = {layer_module, ParameterModule::Resonator},
            .name = "Mix"_s,
            .gui_label = "Mix"_s,
            .tooltip =
                "Mix blends the resonating notes with the layer's original sound. Low settings add a hint of pitch to the original; at 100% only the resonating notes are left."_s,
            .flags = {.experimental = true},
        };
        lp(ResonatorFocus) = Args {
            .id = id(region, 112), // never change
            .id_string = LAYER_ID("resonator.focus"),
            .added_in_generation = 10,
            .value_config = val_config_helpers::Percent({.default_percent = 50}),
            .modules = {layer_module, ParameterModule::Resonator},
            .name = "Focus"_s,
            .gui_label = "Focus"_s,
            .tooltip =
                "Focus sets how narrow the Resonator's filters are. Low settings are breathy and airy, with the pitch only suggested; high settings ring like a whistle or a wine glass.\n\n"
                "The volume is kept steady as you turn it. The most focused settings take a moment to speak and to die away, most of all on low notes."_s,
            .flags = {.experimental = true},
        };
        lp(ResonatorHarmonics) = Args {
            .id = id(region, 113), // never change
            .id_string = LAYER_ID("resonator.harmonics"),
            .added_in_generation = 10,
            .value_config = val_config_helpers::Percent({.default_percent = 30}),
            .modules = {layer_module, ParameterModule::Resonator},
            .name = "Harmonics"_s,
            .gui_label = "Harmonics"_s,
            .tooltip =
                "Harmonics brings in filters at the overtones above each note. At 0% only the note itself rings, which gives a pure, flute-like tone; turning it up adds up to seven overtones for a brighter, more string-like sound."_s,
            .flags = {.experimental = true},
        };
        lp(ResonatorDetune) = Args {
            .id = id(region, 114), // never change
            .id_string = LAYER_ID("resonator.detune"),
            .added_in_generation = 10,
            .value_config = val_config_helpers::Percent({.default_percent = 20}),
            .modules = {layer_module, ParameterModule::Resonator},
            .name = "Detune"_s,
            .gui_label = "Detune"_s,
            .tooltip =
                "Detune tunes the Resonator's left and right filters slightly apart and lets each one drift slowly, for a wider sound with some movement in it. At 0% every filter is exactly in tune."_s,
            .flags = {.experimental = true},
        };
        lp(ResonatorInterval) = Args {
            .id = id(region, 115), // never change
            .id_string = LAYER_ID("resonator.interval"),
            .added_in_generation = 10,
            .value_config = val_config_helpers::Int({.range = {-24, 24}, .default_val = 0}),
            .modules = {layer_module, ParameterModule::Resonator},
            .name = "Interval"_s,
            .gui_label = "Interval"_s,
            .tooltip =
                "Interval moves the Resonator's notes up or down from the keys you play, in semitones. Try 12 for an octave above, or 7 to ring a fifth above the layer's own pitch."_s,
            .flags = {.experimental = true},
        };

        // =================================================================================================
        lp(EqOn) = Args {
            .id = id(region, 35), // never change
            .id_string = LAYER_ID("eq.on"),
            .value_config = val_config_helpers::Bool({.default_state = false}),
            .modules = {layer_module, ParameterModule::Eq},
            .name = "On"_s,
            .gui_label = "EQ"_s,
            .tooltip =
                "Switch on this layer's three-band equaliser to shape its tone before it's mixed with the other layers."};
        lp(LegacyEqFreq1) = Args {
            .id = id(region, 36), // never change
            .id_string = LAYER_ID("eq.band1.legacy_freq"),
            .value_config = val_config_helpers::LegacyFilter({.default_hz = 8000}),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band1},
            .name = "Legacy Frequency"_s,
            .gui_label = "Freq"_s,
            .tooltip =
                "Legacy band 1 frequency parameter. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(EqFreq1) = Args {
            .id = id(region, 91), // never change
            .id_string = LAYER_ID("eq.band1.freq"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Filter({.default_hz = 100}),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band1},
            .name = "Frequency"_s,
            .gui_label = "Freq"_s,
            .tooltip = k_eq_freq_tooltip,
            .flags = {.cutoff_frequency = true},
        };
        lp(LegacyEqResonance1) = Args {
            .id = id(region, 37), // never change
            .id_string = LAYER_ID("eq.band1.legacy_resonance"),
            .value_config = val_config_helpers::Percent({.default_percent = 0}),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band1},
            .name = "Legacy Resonance"_s,
            .gui_label = "Reso"_s,
            .tooltip = "Legacy resonance parameter. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(EqResonance1) = Args {
            .id = id(region, 79), // never change
            .id_string = LAYER_ID("eq.band1.resonance"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Percent({.default_percent = 20}),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band1},
            .name = "Resonance"_s,
            .gui_label = "Reso"_s,
            .tooltip = k_eq_resonance_tooltip,
        };
        lp(EqGain1) = Args {
            .id = id(region, 38), // never change
            .id_string = LAYER_ID("eq.band1.gain"),
            .value_config = val_config_helpers::Gain({.default_db = 0}),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band1},
            .name = "Gain"_s,
            .gui_label = "Gain"_s,
            .tooltip = k_eq_gain_tooltip,
        };
        lp(LegacyEqType1) = Args {
            .id = id(region, 39), // never change
            .id_string = LAYER_ID("eq.band1.legacy_type"),
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LegacyEqType,
                .default_val = (u32)LegacyEqType::Peak,
            }),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band1},
            .name = "Legacy Type"_s,
            .gui_label = "Type"_s,
            .tooltip = "Legacy type parameter. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(EqType1) = Args {
            .id = id(region, 84), // never change
            .id_string = LAYER_ID("eq.band1.type"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::EqType,
                .default_val = (u32)EqType::LowShelf,
            }),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band1},
            .name = "Type"_s,
            .gui_label = "Type"_s,
            .tooltip = k_eq_type_tooltip,
        };
        lp(LegacyEqFreq2) = Args {
            .id = id(region, 40), // never change
            .id_string = LAYER_ID("eq.band2.legacy_freq"),
            .value_config = val_config_helpers::LegacyFilter({.default_hz = 500}),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band2},
            .name = "Legacy Frequency"_s,
            .gui_label = "Freq"_s,
            .tooltip =
                "Legacy band 2 frequency parameter. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(EqFreq2) = Args {
            .id = id(region, 92), // never change
            .id_string = LAYER_ID("eq.band2.freq"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Filter({.default_hz = 1000}),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band2},
            .name = "Frequency"_s,
            .gui_label = "Freq"_s,
            .tooltip = k_eq_freq_tooltip,
            .flags = {.cutoff_frequency = true},
        };
        lp(LegacyEqResonance2) = Args {
            .id = id(region, 41), // never change
            .id_string = LAYER_ID("eq.band2.legacy_resonance"),
            .value_config = val_config_helpers::Percent({.default_percent = 0}),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band2},
            .name = "Legacy Resonance"_s,
            .gui_label = "Reso"_s,
            .tooltip = "Legacy resonance parameter. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(EqResonance2) = Args {
            .id = id(region, 80), // never change
            .id_string = LAYER_ID("eq.band2.resonance"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Percent({.default_percent = 0}),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band2},
            .name = "Resonance"_s,
            .gui_label = "Reso"_s,
            .tooltip = k_eq_resonance_tooltip,
        };
        lp(EqGain2) = Args {
            .id = id(region, 42), // never change
            .id_string = LAYER_ID("eq.band2.gain"),
            .value_config = val_config_helpers::Gain({.default_db = 0}),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band2},
            .name = "Gain"_s,
            .gui_label = "Gain"_s,
            .tooltip = k_eq_gain_tooltip,
        };
        lp(LegacyEqType2) = Args {
            .id = id(region, 43), // never change
            .id_string = LAYER_ID("eq.band2.legacy_type"),
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LegacyEqType,
                .default_val = (u32)LegacyEqType::Peak,
            }),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band2},
            .name = "Legacy Type"_s,
            .gui_label = "Type"_s,
            .tooltip = "Legacy type parameter. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(EqType2) = Args {
            .id = id(region, 85), // never change
            .id_string = LAYER_ID("eq.band2.type"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::EqType,
                .default_val = (u32)EqType::Peak,
            }),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band2},
            .name = "Type"_s,
            .gui_label = "Type"_s,
            .tooltip = k_eq_type_tooltip,
        };
        lp(LegacyEqFreq3) = Args {
            .id = id(region, 86), // never change
            .id_string = LAYER_ID("eq.band3.legacy_freq"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::LegacyFilter({.default_hz = 2000}),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band3},
            .name = "Legacy Frequency"_s,
            .gui_label = "Freq"_s,
            .tooltip =
                "Legacy band 3 frequency parameter. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(EqFreq3) = Args {
            .id = id(region, 93), // never change
            .id_string = LAYER_ID("eq.band3.freq"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Filter({.default_hz = 10000}),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band3},
            .name = "Frequency"_s,
            .gui_label = "Freq"_s,
            .tooltip = k_eq_freq_tooltip,
            .flags = {.cutoff_frequency = true},
        };
        lp(EqResonance3) = Args {
            .id = id(region, 87), // never change
            .id_string = LAYER_ID("eq.band3.resonance"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Percent({.default_percent = 20}),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band3},
            .name = "Resonance"_s,
            .gui_label = "Reso"_s,
            .tooltip = k_eq_resonance_tooltip,
        };
        lp(EqGain3) = Args {
            .id = id(region, 88), // never change
            .id_string = LAYER_ID("eq.band3.gain"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Gain({.default_db = 0}),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band3},
            .name = "Gain"_s,
            .gui_label = "Gain"_s,
            .tooltip = k_eq_gain_tooltip,
        };
        lp(EqType3) = Args {
            .id = id(region, 89), // never change
            .id_string = LAYER_ID("eq.band3.type"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::EqType,
                .default_val = (u32)EqType::HighShelf,
            }),
            .modules = {layer_module, ParameterModule::Eq, ParameterModule::Band3},
            .name = "Type"_s,
            .gui_label = "Type"_s,
            .tooltip = k_eq_type_tooltip,
        };

        // =================================================================================================
        lp(LegacyVelocityMapping) = Args {
            .id = id(region, 44), // never change
            .id_string = LAYER_ID("config.legacy_velocity_mapping"),
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::VelocityMappingMode,
                .default_val = (u32)VelocityMappingMode::None,
            }),
            .modules = {layer_module, ParameterModule::Config},
            .name = "Legacy Velocity Mapping"_s,
            .gui_label = "Velocity Mapping"_s,
            .tooltip =
                "Choose how MIDI velocity should affect the volume of this layer. There are 6 modes that can be selected for this parameter via the buttons on the GUI. By setting one layer to be quiet at high velocities and another layer to be quiet at low velocities you can create an instrument that sounds different based on how hard the notes are played. (0) Ignore velocity, always play full volume. (1) Loudest at high velocity, quietist at low velocity (2) Loudest at low velocity, quietist at high velocity (3) Loudest at high velocity, quietist at middle velocity and below (4) Loudest at middle velocity, quietist at both high and low velocities (5) Loudest at bottom velocity, quietist at middle velocity and above,"_s,
            .flags = {.legacy = true},
        };
        lp(Keytrack) = Args {
            .id = id(region, 45), // never change
            .id_string = LAYER_ID("config.keytrack"),
            .value_config = val_config_helpers::Bool({.default_state = true}),
            .modules = {layer_module, ParameterModule::Config},
            .name = "Keytrack On"_s,
            .gui_label = "Keytrack"_s,
            .tooltip =
                "With Keytrack on, this layer follows the keyboard: higher keys play higher pitches. Switch it off and every key plays the sample at its recorded pitch, which might be what you want for drum hits, loops and sound effects that shouldn't be transposed.\n\n"
                "Some sample libraries may override this - marking individual samples as always or never keytracked."_s,
        };
        lp(LegacyMonophonicBool) = Args {
            .id = id(region, 46), // never change
            .id_string = LAYER_ID("config.legacy_monophonic"),
            .value_config = val_config_helpers::Bool({.default_state = false}),
            .modules = {layer_module, ParameterModule::Config},
            .name = "Legacy Monophonic On"_s,
            .gui_label = "Monophonic"_s,
            .tooltip = "Only allow one voice of each sound to play at a time"_s,
            .flags = {.legacy = true},
        };
        lp(LegacyMonophonicMode) = Args {
            .id = id(region, 55), // never change
            .id_string = LAYER_ID("config.legacy_monophonic_mode"),
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LegacyMonophonicMode,
                .default_val = (u32)LegacyMonophonicMode::Off,
            }),
            .modules = {layer_module, ParameterModule::Config},
            .name = "Legacy Monophonic Mode"_s,
            .gui_label = "Monophonic"_s,
            .tooltip =
                "Legacy monophonic mode parameter. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(MonophonicMode) = Args {
            .id = id(region, 108), // never change
            .id_string = LAYER_ID("config.monophonic"),
            .added_in_generation = 10,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::MonophonicMode,
                .default_val = (u32)MonophonicMode::Off,
            }),
            .modules = {layer_module, ParameterModule::Config},
            .name = "Monophonic Mode"_s,
            .gui_label = "Monophonic"_s,
            .tooltip =
                "Monophonic decides what happens when notes on this layer overlap. Left off, the layer is polyphonic and every note you play gets a voice of its own; the other modes hold it to one note at a time, in different ways.\n\n"
                "It's set per layer, so a monophonic lead can sit on top of a polyphonic pad in the same preset.\n\n"
                "The arpeggiator handles its own notes, so this has no effect while the arpeggiator is running on this layer."_s,
        };
        lp(LegatoTime) = Args {
            .id = id(region, 109), // never change
            .id_string = LAYER_ID("config.legato_time"),
            .added_in_generation = 10,
            .value_config =
                ParamDescriptor::ConstructorArgs::ValueConfig {
                    .linear_range = {1, 500},
                    .projection = k_nullopt,
                    .default_linear_value = 50,
                    .display_format = ParamDisplayFormat::Ms,
                    .value_type = ParamValueType::Int,
                },
            .modules = {layer_module, ParameterModule::Config},
            .name = "Legato Time"_s,
            .gui_label = "Legato Time"_s,
            .tooltip =
                "Legato Time sets how long the previous note takes to crossfade into the new one when Monophonic is set to Legato. Short times give a crisp change of note; longer times blur one note into the next.\n\n"
                "Instruments with specially recorded note transitions can set their own time for those, which is used in place of this one."_s,
        };
        lp(MidiTranspose) = Args {
            .id = id(region, 48), // never change
            .id_string = LAYER_ID("config.midi_transpose"),
            .value_config = val_config_helpers::Int({.range = {-36, 36}, .default_val = 0}),
            .modules = {layer_module, ParameterModule::Config},
            .name = "MIDI Transpose On"_s,
            .gui_label = "Transpose"_s,
            .tooltip =
                "Transpose shifts this layer up or down in semitones by changing which samples get triggered, rather than by speeding the audio up or down. On a multi-sampled Instrument that keeps the character of the sound intact, so it's the better choice for large shifts.\n\n"
                "The key range isn't affected: you play the same keys as before, they just reach for different samples.\n\n"
                "Tip: the Pitch control at the top of the layer transposes by re-pitching the audio instead. That's the one to reach for on a single-sample Instrument, and Detune beside it covers amounts smaller than a semitone."_s,
        };
        // Range and Key Fade are four parameters describing one mechanism, so each of them explains the
        // whole thing rather than just its own end of it.
#define KEY_RANGE_BAR_TIP                                                                                    \
    "\n\nTip: see each layer's range on the bar above the keyboard in the bottom panel. Hover it to "        \
    "enlarge it, and use the octave arrows beside the keyboard to scroll beyond the keys shown."

        constexpr String k_key_range_tooltip =
            "This layer only plays within the given range of keys, letting you give each layer its own portion of the keyboard.\n\n"
            "Key Fade below softens the edges of the range, so the layer eases in and out instead of switching on abruptly." KEY_RANGE_BAR_TIP;
        constexpr String k_key_fade_tooltip =
            "Key Fade eases the layer in and out at the edges of its key range instead of letting it switch on abruptly. Both values are in semitones: the left one fades up from Range Low, the right one fades down from Range High.\n\n"
            "Give two layers overlapping fades and they crossfade into one another as you play up the keyboard." KEY_RANGE_BAR_TIP;

#undef KEY_RANGE_BAR_TIP

        lp(KeyRangeLow) = Args {
            .id = id(region, 50), // never change
            .id_string = LAYER_ID("config.key_range_low"),
            .value_config = val_config_helpers::Int({.range = {0, 127}, .default_val = 0}),
            .modules = {layer_module, ParameterModule::Config},
            .name = "Key Range Low"_s,
            .gui_label = "Key Range Low"_s,
            .tooltip = k_key_range_tooltip,
        };
        lp(KeyRangeHigh) = Args {
            .id = id(region, 51), // never change
            .id_string = LAYER_ID("config.key_range_high"),
            .value_config = val_config_helpers::Int({.range = {0, 127}, .default_val = 127}),
            .modules = {layer_module, ParameterModule::Config},
            .name = "Key Range High"_s,
            .gui_label = "Key Range High"_s,
            .tooltip = k_key_range_tooltip,
        };
        lp(KeyRangeLowFade) = Args {
            .id = id(region, 52), // never change
            .id_string = LAYER_ID("config.key_range_low_fade"),
            .value_config = val_config_helpers::Int({.range = {0, 127}, .default_val = 0}),
            .modules = {layer_module, ParameterModule::Config},
            .name = "Key Range Low Fade"_s,
            .gui_label = "Key Range Low Fade"_s,
            .tooltip = k_key_fade_tooltip,
        };
        lp(KeyRangeHighFade) = Args {
            .id = id(region, 53), // never change
            .id_string = LAYER_ID("config.key_range_high_fade"),
            .value_config = val_config_helpers::Int({.range = {0, 127}, .default_val = 0}),
            .modules = {layer_module, ParameterModule::Config},
            .name = "Key Range High Fade"_s,
            .gui_label = "Key Range High Fade"_s,
            .tooltip = k_key_fade_tooltip,
        };
        lp(PitchBendRange) = Args {
            .id = id(region, 54), // never change
            .id_string = LAYER_ID("config.pitch_bend_range"),
            .value_config = val_config_helpers::Int({.range = {0, 60}, .default_val = 2}),
            .modules = {layer_module, ParameterModule::Config},
            .name = "Pitch Bend Range"_s,
            .gui_label = "Pitch Bend Range"_s,
            .tooltip =
                "Pitch Bend Range sets how far the pitch wheel bends this layer, in semitones. Each layer has its own, so for example, a lead can bend a whole tone while the pad underneath can be set to zero to ignore the wheel entirely.\n\n"
                "Bending re-pitches the audio by speeding it up or slowing it down, so large bends will noticeably change the character of the sound.\n\n"
                "With MPE enabled, this governs the wheel on the master channel; the per-note bend of each individual note follows the range the controller asks for."_s,
        };
        lp(PlayMode) = Args {
            .id = id(region, 56), // never change
            .id_string = LAYER_ID("playback.mode"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::PlayMode,
                .default_val = (u32)param_values::PlayMode::Standard,
            }),
            .modules = {layer_module, ParameterModule::Playback},
            .name = "Play Mode"_s,
            .gui_label = "Mode"_s,
            .tooltip =
                "Select the Play Mode for this layer: the engine it uses to play its Instrument.\n\n"
                "Standard Playback plays each sample straight through: the playhead moves steadily from start to end, with options for looping and reversing along the way.\n\n"
                "The granular modes instead rebuild the sound from a stream of tiny snippets called grains. In Granular Playback, the point grains are drawn from moves through the sample at a rate you set with Speed, giving a time-stretch-like effect. In Granular Fixed, you place that point yourself with Position, letting you freeze on one part of the sample and explore its texture."_s,
        };
        lp(GranularSpeed) = Args {
            .id = id(region, 58), // never change
            .id_string = LAYER_ID("granular.speed"),
            .added_in_generation = 1,
            .value_config = ({
                ParamDescriptor::Range const linear_range = {0, 1};
                ParamDescriptor::Projection const projection {
                    .range = {0, 8},
                    .exponent = 3.0f,
                    .type = ParamDescriptor::Projection::Type::LinearThenExponential,
                    .split_01 = 0.5f,
                    .split_value = 1.0f,
                };
                val_config_helpers::ValConfig {
                    .linear_range = linear_range,
                    .projection = projection,
                    .default_linear_value = projection.LineariseValue(linear_range, 1),
                    .display_format = ParamDisplayFormat::Percent,
                };
            }),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Granular},
            .name = "Speed"_s,
            .gui_label = "Speed"_s,
            .tooltip =
                "Speed sets how fast the playhead travels through the sample in Granular Playback mode. Grains are drawn from wherever the playhead is.\n\n"
                "100% is the sample's original speed. Turn it down to slow the sound to a crawl or stop it altogether, or up to race through at up to eight times normal speed. The playhead still respects the sample start, looping and Reverse settings.\n\n"
                "In Granular Fixed, this knob is replaced by Position."_s,
        };
        lp(GranularPosition) = Args {
            .id = id(region, 59), // never change
            .id_string = LAYER_ID("granular.position"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Percent({.default_percent = 0}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Granular},
            .name = "Position"_s,
            .gui_label = "Position"_s,
            .tooltip =
                "Position chooses where in the sample grains are drawn from, shown as the highlighted region on the waveform. Grains come from here for as long as you hold the note, so you can freeze on one moment of the sound and sustain it indefinitely.\n\n"
                "Tip: you can create movement with this parameter by setting the LFO's target to Grain Position, or by assigning this knob to a macro."_s,
        };
        lp(GranularDensity) = Args {
            .id = id(region, 60), // never change
            .id_string = LAYER_ID("granular.density"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Percent({.default_percent = 50}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Granular},
            .name = "Density"_s,
            .gui_label = "Density"_s,
            .tooltip =
                "Density sets how many grains overlap at once, relative to their Length. At 0%, each grain starts as the previous one ends, so they follow on one after another. Turning it up starts new grains sooner, stacking more and more of them on top of each other.\n\n"
                "Low values give an open texture where individual grains can be picked out. High values pile up so many grains that they smear into a thick, continuous wash."_s,
        };
        lp(GranularLength) = Args {
            .id = id(region, 57), // never change
            .id_string = LAYER_ID("granular.length"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Ms({.projection = {{5, 1000}, 1.5f}, .default_ms = 200}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Granular},
            .name = "Length"_s,
            .gui_label = "Length"_s,
            .tooltip =
                "Length sets how long each grain lasts, from a few milliseconds up to a second.\n\n"
                "Short grains chop the sound into a fine, buzzy texture that keeps little of the original's shape. Long grains preserve much more of the sample's natural character. Density and Smooth are both measured relative to Length, so changing it here changes how they feel too."_s,
        };
        lp(GranularSpread) = Args {
            .id = id(region, 61), // never change
            .id_string = LAYER_ID("granular.spread"),
            .added_in_generation = 1,
            .value_config = ({
                ParamDescriptor::Range const linear_range {0.005f, 1};
                ParamDescriptor::Projection const projection {linear_range, 2.0f};
                val_config_helpers::ValConfig {
                    .linear_range = linear_range,
                    .projection = projection,
                    .default_linear_value = projection.LineariseValue(linear_range, 0.05f),
                    .display_format = ParamDisplayFormat::Percent,
                };
            }),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Granular},
            .name = "Spread"_s,
            .gui_label = "Spread"_s,
            .tooltip =
                "Spread widens the area of the sample that grains can start from. Each new grain begins somewhere between the playhead and a point up to this far past it, measured as a percentage of the whole sample.\n\n"
                "Small values keep every grain close to the playhead for a focused, precise sound. Large values scatter grains across a wide stretch of the sample."_s,
        };
        lp(GranularSmoothing) = Args {
            .id = id(region, 62), // never change
            .id_string = LAYER_ID("granular.smoothing"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Percent({.default_percent = 50}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Granular},
            .name = "Smooth"_s,
            .gui_label = "Smooth"_s,
            .tooltip =
                "Smooth shapes the envelope of each grain: how gently it fades in and out, relative to its Length.\n\n"
                "At 0% grains start and stop abruptly, giving a hard, percussive edge. At 100% the fade-in and fade-out meet in the middle, so neighbouring grains blend into each other for a seamless texture."_s,
        };
        lp(GranularRandomPan) = Args {
            .id = id(region, 63), // never change
            .id_string = LAYER_ID("granular.random_pan"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Percent({.default_percent = 20}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Granular},
            .name = "Pan"_s,
            .gui_label = "Pan"_s,
            .tooltip =
                "Pan randomises where each grain sits in the stereo field. Every new grain is given its own position, picked at random within the range you set here.\n\n"
                "At 0% every grain plays dead centre. At 100% grains can land anywhere from fully left to fully right, spreading the cloud from one side to the other. A quick way to create an interestingly wide stereo image."_s,
        };
        lp(GranularRandomDetune) = Args {
            .id = id(region, 64), // never change
            .id_string = LAYER_ID("granular.random_detune"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Percent({.default_percent = 0}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Granular},
            .name = "Detune"_s,
            .gui_label = "Detune"_s,
            .tooltip =
                "Detune randomises the pitch of each grain. Every new grain is nudged sharp or flat by a random amount within the range you set here.\n\n"
                "At 0% all grains play in tune. At 100% each grain can be up to a semitone sharp or flat. Small amounts thicken the sound like a chorus; larger amounts get progressively more smeared and out of tune."_s,
        };
        lp(GranularRandomDirection) = Args {
            .id = id(region, 65), // never change
            .id_string = LAYER_ID("granular.random_direction"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Percent({.default_percent = 0}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Granular},
            .name = "Direction"_s,
            .gui_label = "Direction"_s,
            .tooltip =
                "Direction gives each grain a chance of playing the opposite way to the main playhead.\n\n"
                "At 0% every grain follows the playhead's direction. At 100% each grain is equally likely to play forwards or backwards. In between, you can dial in a blend of the two for meandering, less predictable tones."_s,
        };
        lp(GranularHarmony) = Args {
            .id = id(region, 66), // never change
            .id_string = LAYER_ID("granular.harmony"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Percent({.default_percent = 0}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Granular},
            .name = "Harmony"_s,
            .gui_label = "Harmony"_s,
            .tooltip =
                "Harmony gives each grain a chance of playing at a musical interval above or below the note you played, so a single note can bloom into a chord or a shimmering octave.\n\n"
                "At 0% every grain plays at the root. Turning it up shifts more of the grains, until at 100% every grain picks at random from the root and the intervals you've chosen.\n\n"
                "Choose which intervals are allowed with the Intervals menu next to this knob: pick a preset such as Octaves or Major Triad, or toggle individual semitones yourself."_s,
        };
        lp(GranularVariationMode) = Args {
            .id = id(region, 103), // never change
            .id_string = LAYER_ID("granular.seed_mode"),
            .added_in_generation = 8,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::GranularVariationMode,
                .default_val = (u32)param_values::VariationMode::DifferentOnEveryNote,
            }),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Granular},
            .name = "Variation"_s,
            .gui_label = "Variation"_s,
            .tooltip =
                "Variation decides whether each note scatters its grains differently or plays back the exact same grains every time. Different on every note suits most sounds, while the Identical options let you capture a particular pattern of grains and save it with the preset.\n\nOpen the menu and hover over each option for details."_s,
        };
        lp(GranularSeed) = Args {
            .id = id(region, 104), // never change
            .id_string = LAYER_ID("granular.seed"),
            .added_in_generation = 8,
            .value_config = val_config_helpers::Int({.range = {0, 99}, .default_val = 0}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Granular},
            .name = "Seed"_s,
            .gui_label = "Seed"_s,
            .tooltip =
                "Seed picks which pattern of grains repeats. Try a few numbers until you find one you like: it's saved with the preset, so the grains you choose are the grains everyone hears.\n\nSet Variation to one of the Identical options for this to take effect."_s,
        };
        lp(GranularShareGrains) = Args {
            .id = id(region, 107), // never change
            .id_string = LAYER_ID("granular.share_grains"),
            .added_in_generation = 9,
            .value_config = val_config_helpers::Bool({.default_state = true}),
            .modules = {layer_module, ParameterModule::Playback, ParameterModule::Granular},
            .name = "Share Grains"_s,
            .gui_label = "Share Grains"_s,
            .tooltip =
                "Share Grains keeps the number of grains the same whether you play one note or a chord, so the sound keeps the same density however many notes you hold. Each grain plays from one of the held notes, weaving the chord's pitches together.\n\nAt low Density you can hear the grains hop between the notes of the chord."_s,
        };

        // Arpeggiator
        // =================================================================================================
        lp(ArpOn) = Args {
            .id = id(region, 81), // never change
            .id_string = LAYER_ID("arp.on"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Bool({.default_state = false}),
            .modules = {layer_module, ParameterModule::Arp},
            .name = "Arpeggiator"_s,
            .gui_label = "Arpeggiator"_s,
            .tooltip =
                "Switch on the arpeggiator to turn the notes you hold into a rhythmic pattern locked to your host's tempo. Each step retriggers this layer's Instrument exactly as if you'd played the note yourself, so the envelopes, filter, LFOs and effects all respond as normal.\n\n"
                "Every layer has its own arpeggiator, so you can run different patterns side by side."_s,
        };
        lp(ArpMode) = Args {
            .id = id(region, 74), // never change
            .id_string = LAYER_ID("arp.mode"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::ArpMode,
                .default_val = (u32)param_values::ArpMode::Played,
            }),
            .modules = {layer_module, ParameterModule::Arp},
            .name = "Arpeggiator Mode"_s,
            .gui_label = "Mode"_s,
            .tooltip =
                "Choose where the steps get their notes from. Played Notes arpeggiates whatever you're holding, giving each step one of those notes in the order set by Order. Fixed Notes ignores what you play and runs a sequence of notes you've set yourself, either by dragging each step's note or by capturing a performance with the Record button."_s,
        };
        lp(ArpNoteOrder) = Args {
            .id = id(region, 70), // never change
            .id_string = LAYER_ID("arp.note_order"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::ArpNoteOrder,
                .default_val = (u32)param_values::ArpNoteOrder::Up,
            }),
            .modules = {layer_module, ParameterModule::Arp},
            .name = "Note Order"_s,
            .gui_label = "Order"_s,
            .tooltip =
                "Order sets how the notes you're holding are shared out across the steps: climbing, falling, bouncing between the two, picked at random, or one of the less common shapes. Chord is the odd one out — it plays every held note together on each step, which is ideal for rhythmic stabs and percussion.\n\n"
                "Not available in Fixed Notes mode."_s,
        };
        lp(ArpTriggerMode) = Args {
            .id = id(region, 71), // never change
            .id_string = LAYER_ID("arp.trigger_mode"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::ArpTriggerMode,
                .default_val = (u32)param_values::ArpTriggerMode::Free,
            }),
            .modules = {layer_module, ParameterModule::Arp},
            .name = "Trigger"_s,
            .gui_label = "Trigger"_s,
            .tooltip =
                "Trigger decides what a new note does to a pattern that's already running. Free lets it carry on, so you can change chord underneath without breaking the groove. Retrigger restarts it from step 1 every time you press a note, which keeps the pattern locked to your playing."_s,
        };
        lp(LegacyArpRate) = Args {
            .id = id(region, 72), // never change
            .id_string = LAYER_ID("arp.rate"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::LegacyArpSyncedRate,
                .default_val = (u32)param_values::LegacyArpSyncedRate::_1_8,
            }),
            .modules = {layer_module, ParameterModule::Arp},
            .name = "Rate (Legacy)"_s,
            .gui_label = "Rate"_s,
            .tooltip = "Legacy arpeggiator rate. Kept for backwards-compatibility with DAW automation"_s,
            .flags = {.legacy = true},
        };
        lp(ArpRate) = Args {
            .id = id(region, 101), // never change
            .id_string = LAYER_ID("arp.rate_v2"),
            .added_in_generation = 3,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::ArpSyncedRate,
                .default_val = (u32)param_values::ArpSyncedRate::_1_8,
            }),
            .modules = {layer_module, ParameterModule::Arp},
            .name = "Rate"_s,
            .gui_label = "Rate"_s,
            .tooltip =
                "Rate sets how long each step lasts, synced to your host's tempo. Together with Length it decides how long the whole pattern takes to come round — eight steps at 1/8 fills one bar of 4/4.\n\n"
                "The T and D suffixes are triplet and dotted divisions, useful for swung or lopsided patterns."_s,
        };
        lp(ArpAutoRate) = Args {
            .id = id(region, 76), // never change
            .id_string = LAYER_ID("arp.auto_rate"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::ArpAutoRate,
                .default_val = (u32)param_values::ArpAutoRate::_1x,
            }),
            .modules = {layer_module, ParameterModule::Arp},
            .name = "Auto Rate"_s,
            .gui_label = "Auto Rate"_s,
            .tooltip =
                "Auto Rate lets Floe pick the step rate so a sliced Instrument plays close to the speed it was recorded at, rather than leaving silent gaps between slices when your host tempo is a long way from the loop's own. While it's on, the rate Floe has chosen is shown in place of the Rate menu.\n\n"
                "The multiplier shifts that choice: 2x for double speed, 0.5x for half, with Dotted and Triplet variants for a different feel. Because the choice has to land on a tempo-synced division it moves in jumps as the tempo changes, and every layer using Auto Rate jumps at the same points so they stay in the same rhythmic relationship."_s,
        };
        lp(ArpLength) = Args {
            .id = id(region, 73), // never change
            .id_string = LAYER_ID("arp.length"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Int({.range = {1, k_arp_max_steps}, .default_val = 8}),
            .modules = {layer_module, ParameterModule::Arp},
            .name = "Length"_s,
            .gui_label = "Length"_s,
            .tooltip =
                "Length sets how many steps the pattern runs through before it loops back to the start.\n\n"
                "Steps beyond the length are hidden from the sequencer but keep their settings, so you can shorten a pattern and lengthen it again without losing anything."_s,
        };
        lp(ArpHumanise) = Args {
            .id = id(region, 75), // never change
            .id_string = LAYER_ID("arp.humanise"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Percent({.default_percent = 5}),
            .modules = {layer_module, ParameterModule::Arp},
            .name = "Humanise"_s,
            .gui_label = "Humanise"_s,
            .tooltip =
                "Humanise loosens the pattern up by nudging each step's timing and velocity by a random amount. A few percent takes the machine-like edge off; higher settings give a much looser, hand-played feel, which suits percussion especially well.\n\n"
                "Steps are only ever pushed later, never earlier, and never by more than a fifth of a step."_s,
        };
        lp(ArpOctavePolyrate) = Args {
            .id = id(region, 77), // never change
            .id_string = LAYER_ID("arp.octave_polyrate"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::ArpOctavePolyrate,
                .default_val = (u32)param_values::ArpOctavePolyrate::Off,
            }),
            .modules = {layer_module, ParameterModule::Arp},
            .name = "Polyrate"_s,
            .gui_label = "Polyrate"_s,
            .tooltip =
                "Polyrate gives each octave of the notes you're holding its own speed, so a single chord can produce several interleaving rhythms at once. The octave starting at middle C plays at the Rate you've set, and the octaves above and below scale from there by the ratio you choose.\n\n"
                "Tip: hold two notes an octave apart to hear the effect at its clearest."_s,
        };
        lp(ArpOneShot) = Args {
            .id = id(region, 78), // never change
            .id_string = LAYER_ID("arp.one_shot"),
            .added_in_generation = 1,
            .value_config = val_config_helpers::Bool({.default_state = false}),
            .modules = {layer_module, ParameterModule::Arp},
            .name = "One Shot"_s,
            .gui_label = "One Shot"_s,
            .tooltip =
                "With One Shot on, the pattern plays through once and stops rather than looping for as long as you hold the notes. It's handy for fills and one-off flourishes, or for letting a sliced loop play through exactly once.",
        };

        // =================================================================================================
        lp(MpePressDestination) = Args {
            .id = id(region, 96), // never change
            .id_string = LAYER_ID("config.mpe_press_destination"),
            .added_in_generation = 2,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::MpeDestination,
                .default_val = (u32)MpeDestination::Off,
            }),
            .modules = {layer_module, ParameterModule::Config},
            .name = "MPE Press Target"_s,
            .gui_label = "Press"_s,
            .tooltip =
                "Press is the channel pressure, or aftertouch, that an MPE controller sends on each note's own channel. On most keyboards it follows how hard you're pushing into the key once it's sounding. Choose what it controls on this layer here, and how strongly with Amount beside it.\n\n"
                "Press rests at nothing and climbs from there, so it only ever adds to the destination you point it at.\n\n"
                "MPE has to be switched on in the Performance Controls panel before press does anything."_s,
        };
        lp(MpePressAmount) = Args {
            .id = id(region, 97), // never change
            .id_string = LAYER_ID("config.mpe_press_amount"),
            .added_in_generation = 2,
            .value_config = val_config_helpers::BidirectionalPercent({
                .default_percent = 50,
                .display_format = ParamDisplayFormat::Percent,
                .max_percent = 400,
            }),
            .modules = {layer_module, ParameterModule::Config},
            .name = "MPE Press Amount"_s,
            .gui_label = "Amount"_s,
            .tooltip =
                "Amount sets how far press moves its destination, and a negative value flips the direction so the effect runs in reverse.\n\n"
                "Past 100% the destination reaches its limit before press reaches its own, so you get the full effect from a lighter touch."_s,
        };
        lp(MpeSlideDestination) = Args {
            .id = id(region, 98), // never change
            .id_string = LAYER_ID("config.mpe_slide_destination"),
            .added_in_generation = 2,
            .value_config = val_config_helpers::Menu({
                .type = ParamDescriptor::MenuType::MpeDestination,
                .default_val = (u32)MpeDestination::Off,
            }),
            .modules = {layer_module, ParameterModule::Config},
            .name = "MPE Slide Target"_s,
            .gui_label = "Slide"_s,
            .tooltip =
                "Slide is CC74, which an MPE controller sends on each note's own channel. On most keyboards it follows where your finger sits along the front-to-back axis of the key. Choose what it controls on this layer here, and how strongly with Amount beside it.\n\n"
                "Slide rests in the middle, so it pushes the destination either side of where you've set it.\n\n"
                "MPE has to be switched on in the Performance Controls panel before slide does anything."_s,
        };
        lp(MpeSlideAmount) = Args {
            .id = id(region, 99), // never change
            .id_string = LAYER_ID("config.mpe_slide_amount"),
            .added_in_generation = 2,
            .value_config = val_config_helpers::BidirectionalPercent({
                .default_percent = 100,
                .display_format = ParamDisplayFormat::Percent,
                .max_percent = 400,
            }),
            .modules = {layer_module, ParameterModule::Config},
            .name = "MPE Slide Amount"_s,
            .gui_label = "Amount"_s,
            .tooltip =
                "Amount sets how far slide moves its destination, and a negative value flips the direction so the effect runs in reverse.\n\n"
                "Past 100% the destination reaches its limit before slide reaches its own, so you get the full effect from a smaller movement."_s,
        };
    }
#undef LAYER_ID

    // =====================================================================================================
    static_assert(k_num_parameters <= LargestRepresentableValue<IdMapIntType>(),
                  "choose a larger integer for storing the param map");

    Bitset<result.id_map.size> used_ids;
    for (auto const i : Range(k_num_parameters)) {
        auto const param_id = result.params[i].id;
        if (used_ids.Get(param_id))
            throw "duplicate ID"; // if this codepath is reached, there will be a compile-error
        result.id_map[param_id] = (IdMapIntType)i;
        used_ids.Set(param_id);
    }

    for (auto const i : Range(k_num_parameters))
        result.params[i].index = (ParamIndex)i;

    for (auto& p : result.params) {
        if (!p.linear_range.Contains(p.default_linear_value)) throw "";
        if (!p.name.size) throw "";
        if (!p.id_string.size) throw "missing id_string";
        for (auto c : p.id_string) {
            bool const valid = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_';
            if (!valid) throw "id_string must be lowercase reverse-domain style";
        }
    }
    // id_string uniqueness is verified by a runtime test (the consteval O(n^2) string compare across
    // ~380 parameters exceeds the compiler's constant-evaluation step limit).

    return result;
}

static constexpr auto k_create_params_result = CreateParams();

static_assert(
    []() {
        usize n = 0;
        for (auto const& p : k_create_params_result.params)
            if (!p.flags.experimental) ++n;
        return n;
    }() == k_num_non_experimental_parameters,
    "Update k_num_non_experimental_parameters in param_descriptors.hpp. That will trigger another static_assert, "
    "in state_coding.cpp, which explains what else needs doing.");

static_assert(
    []() {
        usize n = 0;
        for (auto const& p : k_create_params_result.params) {
            if (p.module_parts[0] != ParameterModule::Macro) continue;
            if (n == k_macro_params.size || k_macro_params[n] != p.index) return false;
            ++n;
        }
        return n == k_macro_params.size;
    }(),
    "k_macro_params must list every parameter in the Macro module, in order");

constexpr Array<ParamDescriptor, k_num_parameters> k_param_descriptors = k_create_params_result.params;

Optional<ParamIndex> ParamIdToIndex(u32 id) {
    static constexpr auto k_id_map = k_create_params_result.id_map;
    if (id >= k_id_map.size) return {};
    auto const result = k_id_map[id];
    if (result == k_invalid_param_id) return {};
    return (ParamIndex)result;
}

Optional<ParamIndex> ParamIndexFromIdString(String id_string) {
    struct IdStringLookup {
        struct Element {
            String key {};
            ParamIndex value {};
            u64 hash {};
        };

        constexpr IdStringLookup() {
            for (auto const& p : k_param_descriptors)
                Insert(p.id_string, p.index);
        }

        constexpr usize Lookup(String name, u64 hash) const {
            auto const k_mask = elements.size - 1;

            usize index = hash;
            usize step = 1;

            while (true) {
                auto const array_index = index & k_mask;
                auto& element = elements[array_index];
                if (element.hash == 0) return array_index; // empty
                if (element.hash == hash && element.key == name) return array_index; // found

                // quadratic probing
                index += step;
                ++step;
            }
        }

        constexpr void Insert(String name, ParamIndex index) {
            auto const hash = HashFnv1a(name);
            auto& element = elements[Lookup(name, hash)];
            element.key = name;
            element.value = index;
            element.hash = hash;
        }

        constexpr Optional<ParamIndex> Find(String name) const {
            auto& element = elements[Lookup(name, HashFnv1a(name))];
            if (element.hash == 0) return k_nullopt;
            return element.value;
        }

        Array<Element, NextPowerOf2((u32)k_num_parameters) * 2> elements;
    };

    constexpr IdStringLookup k_id_string_lookup;
    return k_id_string_lookup.Find(id_string);
}

Span<String const> ParameterMenuItems(ParamIndex param_index) {
    auto const& param = k_param_descriptors[ToInt(param_index)];
    ASSERT_EQ(param.value_type, ParamValueType::Menu);
    return MenuItems(param.menu_type);
}

Optional<String> ParameterMenuItemDescription(ParamIndex param_index, u32 item_index) {
    auto const& param = k_param_descriptors[ToInt(param_index)];
    ASSERT_EQ(param.value_type, ParamValueType::Menu);
    switch (param.menu_type) {
        case ParamDescriptor::MenuType::LayerFilterType:
            return LayerFilterTypeDescription((param_values::LayerFilterType)item_index);
        case ParamDescriptor::MenuType::LfoShape: {
            auto const description = LfoShapeDescription((param_values::LfoShape)item_index);
            return description.size ? Optional<String> {description} : k_nullopt;
        }
        case ParamDescriptor::MenuType::LfoDestination:
            return LfoDestinationDescription((param_values::LfoDestination)item_index);
        case ParamDescriptor::MenuType::LfoRestartMode:
            return LfoRestartModeDescription((param_values::LfoRestartMode)item_index);
        case ParamDescriptor::MenuType::ArpNoteOrder: {
            auto const description = ArpNoteOrderDescription((param_values::ArpNoteOrder)item_index);
            return description.size ? Optional<String> {description} : k_nullopt;
        }
        case ParamDescriptor::MenuType::MonophonicMode:
            return MonophonicModeDescription((param_values::MonophonicMode)item_index);
        case ParamDescriptor::MenuType::StereoWidenMode:
            return StereoWidenModeDescription((param_values::StereoWidenMode)item_index);
        case ParamDescriptor::MenuType::DelayMode:
            return DelayModeDescription((param_values::DelayMode)item_index);
        case ParamDescriptor::MenuType::MpeDestination: {
            auto const description = MpeDestinationDescription((param_values::MpeDestination)item_index);
            return description.size ? Optional<String> {description} : k_nullopt;
        }
        case ParamDescriptor::MenuType::GranularVariationMode:
            return GranularVariationModeDescription((param_values::VariationMode)item_index);
        case ParamDescriptor::MenuType::LfoVariationMode:
            return LfoVariationModeDescription((param_values::VariationMode)item_index);
        case ParamDescriptor::MenuType::ArpOctavePolyrate: {
            auto const description =
                ArpOctavePolyrateDescription((param_values::ArpOctavePolyrate)item_index);
            return description.size ? Optional<String> {description} : k_nullopt;
        }
        default: return k_nullopt;
    }
}

static f32 HzToSemitones(f32 hz) { return (12.0f * Log2(hz / 440.0f)) + 69.0f; }
static f32 SemitonesToHz(f32 semitones) { return 440.0f * Exp2((semitones - 69.0f) / 12.0f); }

Optional<f32> ParamDescriptor::StringToLinearValue(String str,
                                                   Optional<bool> show_cutoff_in_semitones) const {
    str = WhitespaceStripped(str);

    // flags.cutoff_frequency params can be displayed/parsed as Hz or a note name independently of their
    // native storage format, driven by the "show filter/EQ cutoff in semitones" preference.
    if (flags.cutoff_frequency && show_cutoff_in_semitones) {
        f32 hz;
        if (*show_cutoff_in_semitones) {
            f32 note_number;
            if (auto const midi_note = MidiNoteFromName(str)) {
                note_number = (f32)*midi_note;
            } else {
                auto const opt_value = ParseFloat(str);
                if (!opt_value) return k_nullopt;
                note_number = (f32)*opt_value;
            }
            hz = SemitonesToHz(note_number);
        } else {
            usize num_chars_read = 0;
            auto const opt_value = ParseFloat(str, &num_chars_read);
            if (!opt_value) return k_nullopt;
            auto const suffix = WhitespaceStripped(str.SubSpan(num_chars_read));
            hz = (f32)*opt_value;
            if (StartsWithCaseInsensitiveAscii(suffix, "k"_s)) hz *= 1000.0f;
        }

        auto const native_value = display_format == ParamDisplayFormat::Semitones ? HzToSemitones(hz) : hz;
        return LineariseValue(native_value, true);
    }

    switch (display_format) {
        case ParamDisplayFormat::Float2dp: break;
        case ParamDisplayFormat::None: {
            switch (value_type) {
                case ParamValueType::Float: {
                    break;
                }
                case ParamValueType::Menu: {
                    auto const items = ParameterMenuItems(ParamIdToIndex(id).Value());
                    for (auto [menu_index, menu_item] : Enumerate(items))
                        if (IsEqualToCaseInsensitiveAscii(str, menu_item)) return (f32)menu_index;
                    break;
                }
                case ParamValueType::Bool: {
                    if (IsEqualToCaseInsensitiveAscii(str, "on"_s) || str == "1"_s) return 1.0f;
                    if (IsEqualToCaseInsensitiveAscii(str, "off"_s) || str == "0"_s) return 0.0f;
                    break;
                }
                case ParamValueType::Int: {
                    break;
                }
            }
            break;
        }
        case ParamDisplayFormat::Percent:
        case ParamDisplayFormat::Percent2dp: {
            if (auto const opt_value = ParseFloat(str)) return LineariseValue((f32)*opt_value / 100.0f, true);
            break;
        }
        case ParamDisplayFormat::Pan: {
            usize num_chars_read = 0;
            if (auto const opt_value = ParseFloat(str, &num_chars_read)) {
                auto const val = opt_value.Value();
                auto const suffix = WhitespaceStripped(str.SubSpan(num_chars_read));
                bool right = true;
                if (StartsWithCaseInsensitiveAscii(suffix, "L"_s)) right = false;

                if (right)
                    return LineariseValue((f32)val / 100.0f, true);
                else
                    return LineariseValue(-(f32)val / 100.0f, true);
            }
            break;
        }
        case ParamDisplayFormat::SinevibesFilter: {
            if (IsEqualToCaseInsensitiveAscii(str, "off"_s)) return 0.0f;

            auto const lo_prefix = "lo-cut"_s;
            auto const hi_prefix = "hi-cut"_s;
            if (StartsWithCaseInsensitiveAscii(str, lo_prefix)) {
                str.RemovePrefix(lo_prefix.size);
                if (auto const opt_value = ParseFloat(str))
                    return LineariseValue(-(f32)*opt_value / 100.0f, true);
            } else if (StartsWithCaseInsensitiveAscii(str, hi_prefix)) {
                str.RemovePrefix(hi_prefix.size);
                if (auto const opt_value = ParseFloat(str))
                    return LineariseValue((f32)*opt_value / 100.0f, true);
            }
            break;
        }
        case ParamDisplayFormat::Ms: {
            usize num_chars_read = 0;
            if (auto const opt_value = ParseFloat(str, &num_chars_read)) {
                auto suffix = WhitespaceStripped(str.SubSpan(num_chars_read));

                auto value = (f32)*opt_value;
                if (StartsWithCaseInsensitiveAscii(suffix, "s"_s)) value *= 1000.0f;

                return LineariseValue(value, true);
            }
            break;
        }
        case ParamDisplayFormat::VolumeAmp: {
            if (str == "-\u221E"_s) return 0.0f;
            if (auto const opt_value = ParseFloat(str)) {
                auto const amp = DbToAmp((f32)*opt_value);
                return LineariseValue(amp, true);
            }
            break;
        }
        case ParamDisplayFormat::Hz: {
            usize num_chars_read = 0;
            if (auto const opt_value = ParseFloat(str, &num_chars_read)) {
                auto suffix = WhitespaceStripped(str.SubSpan(num_chars_read));

                auto value = (f32)*opt_value;
                if (StartsWithCaseInsensitiveAscii(suffix, "k"_s)) value *= 1000.0f;

                return LineariseValue(value, true);
            }
            break;
        }
        case ParamDisplayFormat::VolumeDbRange: {
            if (auto const opt_value = ParseFloat(str)) {
                auto const val = opt_value.Value();
                return LineariseValue((f32)val, true);
            }
            break;
        }
        case ParamDisplayFormat::Cents: {
            break;
        }
        case ParamDisplayFormat::Semitones: {
            break;
        }
        case ParamDisplayFormat::Ratio: {
            break;
        }
        case ParamDisplayFormat::CompressorAttackMs:
        case ParamDisplayFormat::CompressorReleaseMs: {
            usize num_chars_read = 0;
            if (auto const opt_value = ParseFloat(str, &num_chars_read)) {
                auto suffix = WhitespaceStripped(str.SubSpan(num_chars_read));
                auto ms = (f32)*opt_value;
                if (StartsWithCaseInsensitiveAscii(suffix, "s"_s)) ms *= 1000.0f;
                auto const p = (display_format == ParamDisplayFormat::CompressorAttackMs)
                                   ? vitfx::compressor::AttackMsToParam(ms)
                                   : vitfx::compressor::ReleaseMsToParam(ms);
                return LineariseValue(p, true);
            }
            break;
        }
    }

    if (auto const opt_value = ParseFloat(str)) return LineariseValue((f32)*opt_value, true);
    return {};
}

static bool NumberStartsWithNegativeZero(String str) {
    if (str[0] == '-') {
        usize zero_end_index = 1;
        for (auto const i : ::Range(1uz, str.size))
            if (str[i] == '0' || str[i] == '.')
                zero_end_index++;
            else
                break;
        if (zero_end_index == str.size || str[zero_end_index] == ' ') return true;
    }
    return false;
}

TEST_CASE(TestNumberStartsWithNegativeZero) {
    CHECK(NumberStartsWithNegativeZero("-0"_s));
    CHECK(NumberStartsWithNegativeZero("-0.0"_s));
    CHECK(NumberStartsWithNegativeZero("-0.000"_s));
    CHECK(NumberStartsWithNegativeZero("-0.000 "_s));
    CHECK(NumberStartsWithNegativeZero("-0.000  "_s));
    CHECK(NumberStartsWithNegativeZero("-0.000 1"_s));
    CHECK(!NumberStartsWithNegativeZero("-0.0001"_s));
    CHECK(!NumberStartsWithNegativeZero("-0.0001 "_s));
    CHECK(!NumberStartsWithNegativeZero("-0.0001  "_s));
    return k_success;
}

String ParamDescriptor::LinearValueToString(Span<char> buffer,
                                            f32 linear_value,
                                            ParamValueToStringOptions options) const {
    String result;
    auto const value = ProjectValue(linear_value);

    // In full-precision mode, "{.N}" becomes enough decimal places for about 7 significant figures - the
    // precision of an f32.
    auto const format_to_buffer = [&](String format_string, auto const&... args) -> String {
        usize size = 0;
        FormatAdvanceTruncating(size, buffer, format_string, args...);
        return {buffer.data, size};
    };
    auto const format = [&](String format_string, f32 number) -> String {
        if (!options.full_precision) return format_to_buffer(format_string, number);
        auto const decimal_places = number == 0 ? 6 : Clamp(6 - (int)Floor(Log10(Abs(number))), 0, 9);
        Array<char, 32> full_precision_format_storage;
        FixedWriter full_precision_format {full_precision_format_storage};
        for (usize index = 0; index < format_string.size; ++index) {
            full_precision_format.AppendChar(format_string[index]);
            if (index >= 1 && format_string[index - 1] == '{' && format_string[index] == '.' &&
                index + 1 < format_string.size && IsDigit(format_string[index + 1])) {
                full_precision_format.AppendChar((char)('0' + decimal_places));
                ++index;
            }
        }
        return format_to_buffer(full_precision_format.WrittenString(), number);
    };

    // Values this close to zero display as "0", "Off", etc.
    auto const in_zero_snap_zone = [&](f32 scaled_value) {
        if (options.full_precision) return scaled_value == 0;
        return scaled_value > -0.5f && scaled_value < 0.5f;
    };

    if (flags.cutoff_frequency && options.show_cutoff_in_semitones) {
        auto const hz = display_format == ParamDisplayFormat::Semitones ? SemitonesToHz(value) : value;
        if (*options.show_cutoff_in_semitones) {
            auto const note_number = RoundPositiveFloat(HzToSemitones(hz));
            result = format_to_buffer("{} (note {})", NoteName(note_number), note_number);
        } else if (RoundPositiveFloat(hz) >= 1000)
            result = format("{.1} kHz", hz / 1000);
        else
            result = format("{.0} Hz", hz);

        if (NumberStartsWithNegativeZero(result)) result.RemovePrefix(1);
        return result;
    }

    switch (display_format) {
        case ParamDisplayFormat::Float2dp: {
            result = format("{.2}", value);
            break;
        }
        case ParamDisplayFormat::None: {
            switch (value_type) {
                case ParamValueType::Float: {
                    result = format("{.1}", value);
                    break;
                }
                case ParamValueType::Menu: {
                    result = ParameterMenuItems(
                        ParamIdToIndex(id).Value())[CheckedCast<u32>(ParamToInt<u32>(linear_value))];
                    break;
                }
                case ParamValueType::Bool: {
                    result = (value >= 0.5f) ? "On"_s : "Off"_s;
                    break;
                }
                case ParamValueType::Int: {
                    result = format_to_buffer("{}", ParamToInt<int>(linear_value));
                    break;
                }
            }
            break;
        }
        case ParamDisplayFormat::Percent: {
            result = format("{.1}%", value * 100.0f);
            break;
        }
        case ParamDisplayFormat::Percent2dp: {
            result = format("{.2}%", value * 100.0f);
            break;
        }
        case ParamDisplayFormat::Pan: {
            auto const scaled_value = value * 100.0f;
            if (in_zero_snap_zone(scaled_value))
                result = "0"_s;
            else if (scaled_value < 0)
                result = format("{.0} L", -scaled_value);
            else
                result = format("{.0} R", scaled_value);
            break;
        }
        case ParamDisplayFormat::SinevibesFilter: {
            auto const scaled_value = value * 100.0f;
            if (in_zero_snap_zone(scaled_value))
                result = "Off"_s;
            else if (scaled_value < 0)
                result = format("Lo-cut {.0}%", -scaled_value);
            else
                result = format("Hi-cut {.0}%", scaled_value);
            break;
        }
        case ParamDisplayFormat::Ms: {
            if (RoundPositiveFloat(value) >= 1000)
                result = format("{.1} s", value / 1000);
            else if (value < 20)
                result = format("{.2} ms", value);
            else
                result = format("{.0} ms", value);
            break;
        }
        case ParamDisplayFormat::VolumeAmp: {
            if (value > k_silence_amp_80) {
                result = format("{.1} dB", AmpToDb(value));
                break;
            } else
                result = "-\u221E"_s;
            break;
        }
        case ParamDisplayFormat::Hz: {
            if (RoundPositiveFloat(value) >= 1000)
                result = format("{.1} kHz", value / 1000);
            else if (projection->range.min < 0.01f && value < 0.01f)
                result = format("{.6} Hz", value);
            else if (projection->range.min < 0.01f && value < 0.5f)
                result = format("{.3} Hz", value);
            else if (value < 0.5f)
                result = format("{.2} Hz", value);
            else if (projection->range.Delta() > 100)
                result = format("{.0} Hz", value);
            else
                result = format("{.1} Hz", value);
            break;
        }
        case ParamDisplayFormat::VolumeDbRange: {
            result = format("{.1} dB", value);
            break;
        }
        case ParamDisplayFormat::Cents: {
            result = format("{.0} cents", value);
            break;
        }
        case ParamDisplayFormat::Semitones: {
            result = format("{.0} semitones", value);
            break;
        }
        case ParamDisplayFormat::Ratio: {
            result = format("{.2} : 1", value);
            break;
        }
        case ParamDisplayFormat::CompressorAttackMs:
        case ParamDisplayFormat::CompressorReleaseMs: {
            auto const ms = (display_format == ParamDisplayFormat::CompressorAttackMs)
                                ? vitfx::compressor::AttackParamToMs(value)
                                : vitfx::compressor::ReleaseParamToMs(value);
            if (RoundPositiveFloat(ms) >= 1000)
                result = format("{.1} s", ms / 1000);
            else if (ms < 10)
                result = format("{.2} ms", ms);
            else
                result = format("{.0} ms", ms);
            break;
        }
    }

    if (!result.size) result = format("{.1}", value);

    if (NumberStartsWithNegativeZero(result)) result.RemovePrefix(1);

    return result;
}

bool IsParamCurrentlyRelevant(ParamIndex index, StaticSpan<f32 const, k_num_parameters> linear_param_values) {
    auto const linear = [&](ParamIndex i) { return linear_param_values[ToInt(i)]; };
    auto const layer_linear = [&](u32 layer, LayerParamIndex p) {
        return linear_param_values[ToInt(ParamIndexFromLayerParamIndex(layer, p))];
    };
    auto const is_on = [&](ParamIndex i) { return ParamToBool(linear(i)); };
    auto const layer_is_on = [&](u32 layer, LayerParamIndex p) {
        return ParamToBool(layer_linear(layer, p));
    };

    if (k_param_descriptors[ToInt(index)].flags.legacy) return false;

    if (auto const layer_info = LayerParamIndexAndLayerFor(index)) {
        auto const lp = layer_info->param;
        auto const ln = layer_info->layer_num;

        auto const play_mode =
            ParamToInt<param_values::PlayMode>(layer_linear(ln, LayerParamIndex::PlayMode));
        auto const is_granular = play_mode == param_values::PlayMode::GranularPlayback ||
                                 play_mode == param_values::PlayMode::GranularFixed;
        auto const lfo_is_random_shape = [&](u32 layer) {
            return layer_is_on(layer, LayerParamIndex::LfoOn) &&
                   param_values::LfoShapeIsRandom(
                       ParamToInt<param_values::LfoShape>(layer_linear(layer, LayerParamIndex::LfoShape)));
        };

        switch (lp) {
            case LayerParamIndex::Volume:
            case LayerParamIndex::Mute:
            case LayerParamIndex::Solo:
            case LayerParamIndex::Pan:
            case LayerParamIndex::StereoWidth:
            case LayerParamIndex::TuneCents:
            case LayerParamIndex::TuneSemitone:
            case LayerParamIndex::Reverse:
            case LayerParamIndex::VolEnvOn:
            case LayerParamIndex::FilterOn:
            case LayerParamIndex::LfoOn:
            case LayerParamIndex::EqOn:
            case LayerParamIndex::Keytrack:
            case LayerParamIndex::MonophonicMode:
            case LayerParamIndex::MidiTranspose:
            case LayerParamIndex::PitchBendRange:
            case LayerParamIndex::KeyRangeLow:
            case LayerParamIndex::KeyRangeHigh:
            case LayerParamIndex::KeyRangeLowFade:
            case LayerParamIndex::KeyRangeHighFade:
            case LayerParamIndex::ResonatorOn:
            case LayerParamIndex::PlayMode:
            case LayerParamIndex::ArpOn: return true;

            case LayerParamIndex::LoopMode:
            case LayerParamIndex::SampleOffset: return play_mode != param_values::PlayMode::GranularFixed;

            case LayerParamIndex::LoopStart:
            case LayerParamIndex::LoopEnd:
            case LayerParamIndex::LoopCrossfade: {
                if (play_mode == param_values::PlayMode::GranularFixed) return false;
                auto const loop_mode =
                    ParamToInt<param_values::LoopMode>(layer_linear(ln, LayerParamIndex::LoopMode));
                return loop_mode != param_values::LoopMode::None;
            }

            case LayerParamIndex::VolumeAttack:
            case LayerParamIndex::VolumeDecay:
            case LayerParamIndex::VolumeSustain:
            case LayerParamIndex::VolumeRelease: return layer_is_on(ln, LayerParamIndex::VolEnvOn);

            case LayerParamIndex::FilterCutoff:
            case LayerParamIndex::FilterResonance:
            case LayerParamIndex::FilterType:
            case LayerParamIndex::FilterEnvAmount: return layer_is_on(ln, LayerParamIndex::FilterOn);

            case LayerParamIndex::FilterAttack:
            case LayerParamIndex::FilterDecay:
            case LayerParamIndex::FilterSustain:
            case LayerParamIndex::FilterRelease:
                return layer_is_on(ln, LayerParamIndex::FilterOn) &&
                       layer_linear(ln, LayerParamIndex::FilterEnvAmount) != 0;

            case LayerParamIndex::LfoRestart:
            case LayerParamIndex::LfoAmount:
            case LayerParamIndex::LfoSyncSwitch:
            case LayerParamIndex::LfoShape:
            case LayerParamIndex::LfoDestination: return layer_is_on(ln, LayerParamIndex::LfoOn);

            case LayerParamIndex::LfoVariationMode: return lfo_is_random_shape(ln);
            case LayerParamIndex::LfoSeed:
                return lfo_is_random_shape(ln) && ParamToInt<param_values::VariationMode>(
                                                      layer_linear(ln, LayerParamIndex::LfoVariationMode)) !=
                                                      param_values::VariationMode::DifferentOnEveryNote;

            case LayerParamIndex::LfoRateTempoSynced:
                return layer_is_on(ln, LayerParamIndex::LfoOn) &&
                       layer_is_on(ln, LayerParamIndex::LfoSyncSwitch);
            case LayerParamIndex::LfoRateHz:
                return layer_is_on(ln, LayerParamIndex::LfoOn) &&
                       !layer_is_on(ln, LayerParamIndex::LfoSyncSwitch);

            case LayerParamIndex::EqFreq1:
            case LayerParamIndex::EqResonance1:
            case LayerParamIndex::EqType1:
            case LayerParamIndex::EqFreq2:
            case LayerParamIndex::EqResonance2:
            case LayerParamIndex::EqType2:
            case LayerParamIndex::EqFreq3:
            case LayerParamIndex::EqResonance3:
            case LayerParamIndex::EqType3: return layer_is_on(ln, LayerParamIndex::EqOn);

            case LayerParamIndex::EqGain1:
                return layer_is_on(ln, LayerParamIndex::EqOn) &&
                       param_values::EqTypeUsesGain(
                           ParamToInt<param_values::EqType>(layer_linear(ln, LayerParamIndex::EqType1)));
            case LayerParamIndex::EqGain2:
                return layer_is_on(ln, LayerParamIndex::EqOn) &&
                       param_values::EqTypeUsesGain(
                           ParamToInt<param_values::EqType>(layer_linear(ln, LayerParamIndex::EqType2)));
            case LayerParamIndex::EqGain3:
                return layer_is_on(ln, LayerParamIndex::EqOn) &&
                       param_values::EqTypeUsesGain(
                           ParamToInt<param_values::EqType>(layer_linear(ln, LayerParamIndex::EqType3)));

            case LayerParamIndex::GranularSpeed: return play_mode == param_values::PlayMode::GranularPlayback;
            case LayerParamIndex::GranularPosition: return play_mode == param_values::PlayMode::GranularFixed;
            case LayerParamIndex::GranularDensity:
            case LayerParamIndex::GranularLength:
            case LayerParamIndex::GranularSpread:
            case LayerParamIndex::GranularSmoothing:
            case LayerParamIndex::GranularRandomPan:
            case LayerParamIndex::GranularRandomDetune:
            case LayerParamIndex::GranularRandomDirection:
            case LayerParamIndex::GranularHarmony:
            case LayerParamIndex::GranularVariationMode:
            case LayerParamIndex::GranularShareGrains: return is_granular;
            case LayerParamIndex::GranularSeed:
                return is_granular && ParamToInt<param_values::VariationMode>(
                                          layer_linear(ln, LayerParamIndex::GranularVariationMode)) !=
                                          param_values::VariationMode::DifferentOnEveryNote;

            case LayerParamIndex::ArpMode:
            case LayerParamIndex::ArpNoteOrder:
            case LayerParamIndex::ArpTriggerMode:
            case LayerParamIndex::ArpRate:
            case LayerParamIndex::ArpAutoRate:
            case LayerParamIndex::ArpLength:
            case LayerParamIndex::ArpHumanise:
            case LayerParamIndex::ArpOctavePolyrate:
            case LayerParamIndex::ArpOneShot: return layer_is_on(ln, LayerParamIndex::ArpOn);

            case LayerParamIndex::ResonatorMix:
            case LayerParamIndex::ResonatorFocus:
            case LayerParamIndex::ResonatorHarmonics:
            case LayerParamIndex::ResonatorDetune:
            case LayerParamIndex::ResonatorInterval: return layer_is_on(ln, LayerParamIndex::ResonatorOn);

            case LayerParamIndex::LegatoTime:
                return ParamToInt<param_values::MonophonicMode>(
                           layer_linear(ln, LayerParamIndex::MonophonicMode)) ==
                       param_values::MonophonicMode::Legato;

            case LayerParamIndex::MpePressDestination:
            case LayerParamIndex::MpeSlideDestination: return true;
            case LayerParamIndex::MpePressAmount:
                return ParamToInt<param_values::MpeDestination>(
                           layer_linear(ln, LayerParamIndex::MpePressDestination)) !=
                       param_values::MpeDestination::Off;
            case LayerParamIndex::MpeSlideAmount:
                return ParamToInt<param_values::MpeDestination>(
                           layer_linear(ln, LayerParamIndex::MpeSlideDestination)) !=
                       param_values::MpeDestination::Off;

            case LayerParamIndex::LegacyTuneSemitone:
            case LayerParamIndex::LegacyFilterCutoff:
            case LayerParamIndex::LegacyFilterResonance:
            case LayerParamIndex::LegacyFilterType:
            case LayerParamIndex::LegacyLfoShape:
            case LayerParamIndex::LegacyLfoDestination:
            case LayerParamIndex::LegacyLfoShapeV2:
            case LayerParamIndex::LegacyEqFreq1:
            case LayerParamIndex::LegacyEqResonance1:
            case LayerParamIndex::LegacyEqType1:
            case LayerParamIndex::LegacyEqFreq2:
            case LayerParamIndex::LegacyEqResonance2:
            case LayerParamIndex::LegacyEqType2:
            case LayerParamIndex::LegacyEqFreq3:
            case LayerParamIndex::LegacyVelocityMapping:
            case LayerParamIndex::LegacyLfoRateTempoSynced:
            case LayerParamIndex::LegacyArpRate:
            case LayerParamIndex::LegacyMonophonicBool:
            case LayerParamIndex::LegacyMonophonicMode: return false;

            case LayerParamIndex::Count: PanicIfReached();
        }
        PanicIfReached();
    }

    switch (index) {
        case ParamIndex::MasterVolume:
        case ParamIndex::MasterTimbre:
        case ParamIndex::MasterTimbre2:
        case ParamIndex::Macro1:
        case ParamIndex::Macro2:
        case ParamIndex::Macro3:
        case ParamIndex::Macro4:
        case ParamIndex::Macro5:
        case ParamIndex::Macro6:
        case ParamIndex::Macro7:
        case ParamIndex::Macro8:
        case ParamIndex::Macro9:
        case ParamIndex::Macro10:
        case ParamIndex::Macro11:
        case ParamIndex::Macro12:
        case ParamIndex::Macro13:
        case ParamIndex::Macro14:
        case ParamIndex::Macro15:
        case ParamIndex::Macro16:
        case ParamIndex::DistortionOn:
        case ParamIndex::BitCrushOn:
        case ParamIndex::CompressorOn:
        case ParamIndex::FilterOn:
        case ParamIndex::StereoWidenOn:
        case ParamIndex::ChorusOn:
        case ParamIndex::DelayOn:
        case ParamIndex::PhaserOn:
        case ParamIndex::EqOn:
        case ParamIndex::ConvolutionReverbOn:
        case ParamIndex::ReverbOn:
        case ParamIndex::LimiterOn: return true;

        case ParamIndex::DistortionType:
        case ParamIndex::DistortionDrive:
        case ParamIndex::DistortionPunish:
        case ParamIndex::DistortionTilt:
        case ParamIndex::DistortionGain:
        case ParamIndex::DistortionAutoGain:
        case ParamIndex::DistortionMix: return is_on(ParamIndex::DistortionOn);

        case ParamIndex::BitCrushBits:
        case ParamIndex::BitCrushBitRate:
        case ParamIndex::BitCrushMix:
        case ParamIndex::BitCrushOutput: return is_on(ParamIndex::BitCrushOn);

        case ParamIndex::CompressorThreshold:
        case ParamIndex::CompressorRatio:
        case ParamIndex::CompressorGain:
        case ParamIndex::CompressorType:
        case ParamIndex::CompressorMix: return is_on(ParamIndex::CompressorOn);

        case ParamIndex::CompressorAttack:
        case ParamIndex::CompressorRelease:
            return is_on(ParamIndex::CompressorOn) &&
                   ParamToInt<param_values::CompressorType>(linear(ParamIndex::CompressorType)) ==
                       param_values::CompressorType::Modern;
        case ParamIndex::CompressorAutoGain:
            return is_on(ParamIndex::CompressorOn) &&
                   ParamToInt<param_values::CompressorType>(linear(ParamIndex::CompressorType)) ==
                       param_values::CompressorType::Vintage;

        case ParamIndex::FilterCutoff:
        case ParamIndex::FilterResonance:
        case ParamIndex::FilterType:
        case ParamIndex::FilterMix: return is_on(ParamIndex::FilterOn);

        case ParamIndex::FilterGain:
            return is_on(ParamIndex::FilterOn) &&
                   param_values::EffectFilterTypeUsesGain(
                       ParamToInt<param_values::EffectFilterType>(linear(ParamIndex::FilterType)));

        case ParamIndex::StereoWidenWidth:
        case ParamIndex::StereoWidenMode:
        case ParamIndex::StereoWidenMix: return is_on(ParamIndex::StereoWidenOn);
        case ParamIndex::StereoWidenBassMono:
            return is_on(ParamIndex::StereoWidenOn) &&
                   ParamToInt<param_values::StereoWidenMode>(linear(ParamIndex::StereoWidenMode)) ==
                       param_values::StereoWidenMode::BassMono;

        case ParamIndex::ChorusRate:
        case ParamIndex::ChorusHighpass:
        case ParamIndex::ChorusDepth:
        case ParamIndex::ChorusMix:
        case ParamIndex::ChorusOutput: return is_on(ParamIndex::ChorusOn);

        case ParamIndex::DelayMode:
        case ParamIndex::DelayFilterCutoffSemitones:
        case ParamIndex::DelayFilterSpread:
        case ParamIndex::DelayMix:
        case ParamIndex::DelayFeedback:
        case ParamIndex::DelayTimeSyncSwitch: return is_on(ParamIndex::DelayOn);
        case ParamIndex::DelayTimeLMs:
        case ParamIndex::DelayTimeRMs:
            return is_on(ParamIndex::DelayOn) && !is_on(ParamIndex::DelayTimeSyncSwitch);
        case ParamIndex::DelayTimeSyncedL:
        case ParamIndex::DelayTimeSyncedR:
            return is_on(ParamIndex::DelayOn) && is_on(ParamIndex::DelayTimeSyncSwitch);

        case ParamIndex::PhaserCenterSemitones:
        case ParamIndex::PhaserModFreqHz:
        case ParamIndex::PhaserModDepth:
        case ParamIndex::PhaserFeedback:
        case ParamIndex::PhaserShape:
        case ParamIndex::PhaserStereoAmount:
        case ParamIndex::PhaserMix: return is_on(ParamIndex::PhaserOn);

        case ParamIndex::EqMix:
        case ParamIndex::EqType1:
        case ParamIndex::EqFreq1:
        case ParamIndex::EqResonance1:
        case ParamIndex::EqType2:
        case ParamIndex::EqFreq2:
        case ParamIndex::EqResonance2:
        case ParamIndex::EqType3:
        case ParamIndex::EqFreq3:
        case ParamIndex::EqResonance3: return is_on(ParamIndex::EqOn);

        case ParamIndex::EqGain1:
            return is_on(ParamIndex::EqOn) && param_values::EqTypeUsesGain(ParamToInt<param_values::EqType>(
                                                  linear(ParamIndex::EqType1)));
        case ParamIndex::EqGain2:
            return is_on(ParamIndex::EqOn) && param_values::EqTypeUsesGain(ParamToInt<param_values::EqType>(
                                                  linear(ParamIndex::EqType2)));
        case ParamIndex::EqGain3:
            return is_on(ParamIndex::EqOn) && param_values::EqTypeUsesGain(ParamToInt<param_values::EqType>(
                                                  linear(ParamIndex::EqType3)));

        case ParamIndex::ConvolutionReverbHighpass:
        case ParamIndex::ConvolutionReverbMix:
        case ParamIndex::ConvolutionReverbOutput: return is_on(ParamIndex::ConvolutionReverbOn);

        case ParamIndex::ReverbDecayTimeMs:
        case ParamIndex::ReverbSize:
        case ParamIndex::ReverbDelay:
        case ParamIndex::ReverbMix:
        case ParamIndex::ReverbPreLowPassCutoff:
        case ParamIndex::ReverbPreHighPassCutoff:
        case ParamIndex::ReverbLowShelfCutoff:
        case ParamIndex::ReverbLowShelfGain:
        case ParamIndex::ReverbHighShelfCutoff:
        case ParamIndex::ReverbHighShelfGain:
        case ParamIndex::ReverbChorusFrequency:
        case ParamIndex::ReverbChorusAmount: return is_on(ParamIndex::ReverbOn);

        case ParamIndex::LimiterMix:
        case ParamIndex::LimiterGain:
        case ParamIndex::LimiterCeiling: return is_on(ParamIndex::LimiterOn);

        case ParamIndex::LegacyMasterVelocity:
        case ParamIndex::LegacyBitCrushBits:
        case ParamIndex::LegacyBitCrushBitRate:
        case ParamIndex::LegacyBitCrushWet:
        case ParamIndex::LegacyBitCrushDry:
        case ParamIndex::LegacyCompressorThreshold:
        case ParamIndex::LegacyCompressorRatio:
        case ParamIndex::LegacyFilterCutoff:
        case ParamIndex::LegacyFilterResonance:
        case ParamIndex::LegacyFilterGain:
        case ParamIndex::LegacyFilterType:
        case ParamIndex::LegacyDistortionType:
        case ParamIndex::LegacyChorusHighpass:
        case ParamIndex::LegacyChorusWet:
        case ParamIndex::LegacyChorusDry:
        case ParamIndex::LegacyConvolutionReverbHighpass:
        case ParamIndex::LegacyConvolutionReverbWet:
        case ParamIndex::LegacyConvolutionReverbDry:
        case ParamIndex::LegacyDelayTimeSyncedL:
        case ParamIndex::LegacyDelayTimeSyncedR: return false;

        case ParamIndex::CountHelper:
        case ParamIndex::NonLayerParamsCount: PanicIfReached();
    }
    PanicIfReached();
    return true;
}

String ParamMenuText(ParamIndex index, f32 value) {
    auto const menu_items = ParameterMenuItems(index);
    ASSERT(menu_items.size);
    auto text_index = ParamToInt<int>(value);
    ASSERT(text_index >= 0 && text_index < (int)menu_items.size);
    return menu_items[(usize)text_index];
}

namespace legacy_params {

namespace still_exists {

struct LayerParamId {
    String id_suffix;
    LayerParamIndex index;
};

// The legacy layer parameter were prefixed with L0, L1, L2, etc., where the number is the layer index. In
// this array we just store the suffixes. The prefix is programmatically handled when needed.
constexpr auto k_layer_params = ArrayT<LayerParamId>({
    {"Vol", LayerParamIndex::Volume},
    {"Mute", LayerParamIndex::Mute},
    {"Solo", LayerParamIndex::Solo},
    {"Pan", LayerParamIndex::Pan},
    {"Detune", LayerParamIndex::TuneCents},
    {"Pitch", LayerParamIndex::LegacyTuneSemitone},
    {"LpStrt", LayerParamIndex::LoopStart},
    {"LpEnd", LayerParamIndex::LoopEnd},
    {"LpXf", LayerParamIndex::LoopCrossfade},
    {"Offs", LayerParamIndex::SampleOffset},
    {"Rev", LayerParamIndex::Reverse},
    {"VlEnOn", LayerParamIndex::VolEnvOn},
    {"Att", LayerParamIndex::VolumeAttack},
    {"Dec", LayerParamIndex::VolumeDecay},
    {"Sus", LayerParamIndex::VolumeSustain},
    {"Rel", LayerParamIndex::VolumeRelease},
    {"FlOn", LayerParamIndex::FilterOn},
    {"FlCut", LayerParamIndex::LegacyFilterCutoff},
    {"FfRes", LayerParamIndex::LegacyFilterResonance},
    {"FlTy", LayerParamIndex::LegacyFilterType},
    {"FlAm", LayerParamIndex::FilterEnvAmount},
    {"FlAtt", LayerParamIndex::FilterAttack},
    {"FLDec", LayerParamIndex::FilterDecay},
    {"FlSus", LayerParamIndex::FilterSustain},
    {"FlRel", LayerParamIndex::FilterRelease},
    {"LfoOn", LayerParamIndex::LfoOn},
    {"LfoSh", LayerParamIndex::LegacyLfoShape},
    {"LfoMd", LayerParamIndex::LfoRestart},
    {"LfoAm", LayerParamIndex::LfoAmount},
    {"LfoTg", LayerParamIndex::LegacyLfoDestination},
    {"LfoSyt", LayerParamIndex::LfoRateTempoSynced},
    {"LfoHZ", LayerParamIndex::LfoRateHz},
    {"LfoSyO", LayerParamIndex::LfoSyncSwitch},
    {"EqOn", LayerParamIndex::EqOn},
    {"EqFr0", LayerParamIndex::LegacyEqFreq1},
    {"EqRs0", LayerParamIndex::LegacyEqResonance1},
    {"EqGn0", LayerParamIndex::EqGain1},
    {"EqTy0", LayerParamIndex::LegacyEqType1},
    {"EqFr1", LayerParamIndex::LegacyEqFreq2},
    {"EqRs1", LayerParamIndex::LegacyEqResonance2},
    {"EqGn1", LayerParamIndex::EqGain2},
    {"EqTy1", LayerParamIndex::LegacyEqType2},
    {"Vel", LayerParamIndex::LegacyVelocityMapping},
    {"KTr", LayerParamIndex::Keytrack},
    {"Mono", LayerParamIndex::LegacyMonophonicBool},
    {"Trn", LayerParamIndex::MidiTranspose},
});

struct NonLayerParamId {
    String id;
    ParamIndex index;
};

constexpr auto k_non_layer_params = ArrayT<NonLayerParamId>({
    {"MastVol", ParamIndex::MasterVolume},
    {"MastVel", ParamIndex::LegacyMasterVelocity},
    {"MastDyn", ParamIndex::MasterTimbre},
    {"DistType", ParamIndex::LegacyDistortionType},
    {"DistDrive", ParamIndex::DistortionDrive},
    {"DistOn", ParamIndex::DistortionOn},
    {"BitcBits", ParamIndex::LegacyBitCrushBits},
    {"BitcRate", ParamIndex::LegacyBitCrushBitRate},
    {"BitcWet", ParamIndex::LegacyBitCrushWet},
    {"BitcDry", ParamIndex::LegacyBitCrushDry},
    {"BitcOn", ParamIndex::BitCrushOn},
    {"CompThr", ParamIndex::LegacyCompressorThreshold},
    {"CompRt", ParamIndex::LegacyCompressorRatio},
    {"CompGain", ParamIndex::CompressorGain},
    {"CompAuto", ParamIndex::CompressorAutoGain},
    {"CompOn", ParamIndex::CompressorOn},
    {"FlOn", ParamIndex::FilterOn},
    {"FlCut", ParamIndex::LegacyFilterCutoff},
    {"FlRes", ParamIndex::LegacyFilterResonance},
    {"FlGain", ParamIndex::LegacyFilterGain},
    {"FlType", ParamIndex::LegacyFilterType},
    {"SterWd", ParamIndex::StereoWidenWidth},
    {"SterOn", ParamIndex::StereoWidenOn},
    {"ChorRate", ParamIndex::ChorusRate},
    {"ChorHP", ParamIndex::LegacyChorusHighpass},
    {"ChorDpth", ParamIndex::ChorusDepth},
    {"ChorWet", ParamIndex::LegacyChorusWet},
    {"ChorDry", ParamIndex::LegacyChorusDry},
    {"ChorOn", ParamIndex::ChorusOn},
    {"ConvHP", ParamIndex::LegacyConvolutionReverbHighpass},
    {"ConvWet", ParamIndex::LegacyConvolutionReverbWet},
    {"ConvDry", ParamIndex::LegacyConvolutionReverbDry},
    {"ConvOn", ParamIndex::ConvolutionReverbOn},
});

} // namespace still_exists

namespace no_longer_exists {

struct NoLongerExistsParam {
    String id;
    NoLongerExistingParam index;
};

constexpr auto k_params = ArrayT<NoLongerExistsParam>({
    {"L0LpOn", NoLongerExistingParam::Layer1LoopOnSwitch},
    {"L0LpPP", NoLongerExistingParam::Layer1LoopPingPongOnSwitch},
    {"L1LpOn", NoLongerExistingParam::Layer2LoopOnSwitch},
    {"L1LpPP", NoLongerExistingParam::Layer2LoopPingPongOnSwitch},
    {"L2LpOn", NoLongerExistingParam::Layer3LoopOnSwitch},
    {"L2LpPP", NoLongerExistingParam::Layer3LoopPingPongOnSwitch},
    {"ConvIR", NoLongerExistingParam::ConvolutionLegacyMirageIrName},
    {"RvDamp", NoLongerExistingParam::ReverbFreeverbDampingPercent},
    {"RvWidth", NoLongerExistingParam::ReverbFreeverbWidthPercent},
    {"RvWet", NoLongerExistingParam::ReverbFreeverbWetPercent},
    {"RvDry", NoLongerExistingParam::ReverbDryDb},
    {"RvSize", NoLongerExistingParam::ReverbSizePercent},
    {"RvOn", NoLongerExistingParam::ReverbOnSwitch},
    {"RvLeg", NoLongerExistingParam::ReverbUseFreeverbSwitch},
    {"SvRvPre", NoLongerExistingParam::ReverbSvPreDelayMs},
    {"SvRvMs", NoLongerExistingParam::ReverbSvModFreqHz},
    {"SvRvMd", NoLongerExistingParam::ReverbSvModDepthPercent},
    {"SvRvDm", NoLongerExistingParam::ReverbSvFilterBidirectionalPercent},
    {"SvRvWet", NoLongerExistingParam::ReverbSvWetDb},
    {"SvPhFr", NoLongerExistingParam::SvPhaserFreqHz},
    {"SvPhMf", NoLongerExistingParam::SvPhaserModFreqHz},
    {"SvPhMd", NoLongerExistingParam::SvPhaserModDepth},
    {"SvPhFd", NoLongerExistingParam::SvPhaserFeedback},
    {"SvPhSg", NoLongerExistingParam::SvPhaserNumStages},
    {"SvPhSt", NoLongerExistingParam::SvPhaserModStereo},
    {"SvPhWet", NoLongerExistingParam::SvPhaserWet},
    {"SvPhDry", NoLongerExistingParam::SvPhaserDry},
    {"SvPhOn", NoLongerExistingParam::SvPhaserOn},
    {"DlMsL", NoLongerExistingParam::DelayOldDelayTimeLMs},
    {"DlMsR", NoLongerExistingParam::DelayOldDelayTimeRMs},
    {"DlDamp", NoLongerExistingParam::DelayOldDamping},
    {"DlSyncL", NoLongerExistingParam::DelayTimeSyncedL},
    {"DlSyncR", NoLongerExistingParam::DelayTimeSyncedR},
    {"DlFeed", NoLongerExistingParam::DelayFeedback},
    {"DlSyncOn", NoLongerExistingParam::DelayTimeSyncSwitch},
    {"DlWet", NoLongerExistingParam::DelayWet},
    {"DlOn", NoLongerExistingParam::DelayOn},
    {"DlLeg", NoLongerExistingParam::DelayLegacyAlgorithm},
    {"SvDlMode", NoLongerExistingParam::DelaySinevibesMode},
    {"SvDlMsL", NoLongerExistingParam::DelaySinevibesDelayTimeLMs},
    {"SvDlMsR", NoLongerExistingParam::DelaySinevibesDelayTimeRMs},
    {"SvDlFl", NoLongerExistingParam::DelaySinevibesFilter},
});

} // namespace no_longer_exists

} // namespace legacy_params

Optional<String> ParamToLegacyId(Span<char> buffer, LegacyParam index) {
    switch (index.tag) {
        case ParamExistance::StillExists: {
            auto const i = index.Get<ParamIndex>();
            if (auto const layer_param_desc = LayerParamIndexAndLayerFor(i)) {
                for (auto const& legacy : legacy_params::still_exists::k_layer_params) {
                    if (layer_param_desc->param == legacy.index) {
                        usize size = 0;
                        WriteAdvance(size, buffer, 'L');
                        WriteAdvance(size, buffer, (char)('0' + layer_param_desc->layer_num));
                        WriteAdvance(size, buffer, legacy.id_suffix);
                        return String {buffer.data, size};
                    }
                }
            } else {
                for (auto const& legacy : legacy_params::still_exists::k_non_layer_params)
                    if (index == legacy.index) return legacy.id;
            }
            break;
        }
        case ParamExistance::NoLongerExists: {
            for (auto const& legacy : legacy_params::no_longer_exists::k_params)
                if (index == legacy.index) return legacy.id;
            break;
        }
    }

    return k_nullopt;
}

Optional<LegacyParam> ParamFromLegacyId(String id) {
    for (auto const i : Range(3u)) {
        if (StartsWithSpan(id, Array {'L', (char)('0' + i)})) {
            String const str = id.SubSpan(2);
            for (auto const& p : legacy_params::still_exists::k_layer_params)
                if (p.id_suffix == str) return ParamIndexFromLayerParamIndex(i, p.index);
        }
    }

    for (auto const& p : legacy_params::still_exists::k_non_layer_params)
        if (p.id == id) return p.index;

    for (auto const& p : legacy_params::no_longer_exists::k_params)
        if (p.id == id) return p.index;

    return k_nullopt;
}

TEST_CASE(TestParamStringConversion) {
    {
        auto const& attack_param =
            k_param_descriptors[ToInt(ParamIndexFromLayerParamIndex(0, LayerParamIndex::VolumeAttack))];
        tester.log.Debug("Attack param id: {}", attack_param.id);
        Array<char, k_max_param_value_string_size> buffer;
        Array<char, k_max_param_value_string_size> buffer2;
        auto const str = attack_param.LinearValueToString(buffer, 0.4708353049341293f);
        auto const val = attack_param.StringToLinearValue(str);
        REQUIRE(val);
        auto const str2 = attack_param.LinearValueToString(buffer2, *val);
        tester.log.Debug("Attack param str: {}, value: {}, str2: {}", str, *val, str2);
    }
    {
        auto const& detune_param =
            k_param_descriptors[ToInt(ParamIndexFromLayerParamIndex(0, LayerParamIndex::TuneCents))];
        tester.log.Debug("Detune param id: {}", detune_param.id);
        Array<char, k_max_param_value_string_size> buffer;
        Array<char, k_max_param_value_string_size> buffer2;
        auto const str = detune_param.LinearValueToString(buffer, -0.010595884688319623f);
        auto const val = detune_param.StringToLinearValue(str);
        REQUIRE(val);
        auto const str2 = detune_param.LinearValueToString(buffer2, *val);
        tester.log.Debug("Detune param str: {}, value: {}, str2: {}", str, *val, str2);
    }
    return k_success;
}

TEST_CASE(TestFullPrecisionStringRoundTrip) {
    for (auto const& descriptor : k_param_descriptors) {
        auto const& range = descriptor.linear_range;
        for (auto const position_01 : Array {0.0f, 0.001f, 0.1234f, 0.5f, 0.777f, 0.999f, 1.0f}) {
            auto const linear_value = ({
                auto v = range.min + (position_01 * range.Delta());
                switch (descriptor.value_type) {
                    case ParamValueType::Float: break;
                    case ParamValueType::Menu:
                    case ParamValueType::Bool:
                    case ParamValueType::Int: v = Round(v); break;
                }
                v;
            });
            Array<char, k_max_param_value_string_size> buffer;
            auto const str = descriptor.LinearValueToString(buffer, linear_value, {.full_precision = true});
            auto const parsed = descriptor.StringToLinearValue(str);
            if (!parsed) {
                tester.log.Error("{}: failed to parse '{}'", descriptor.id_string, str);
                REQUIRE(false);
            }
            // Compare projected values: some projections are flat near their ends, so different linear values
            // can share one projected value.
            auto const projected = descriptor.ProjectValue(linear_value);
            auto const parsed_projected = descriptor.ProjectValue(*parsed);
            auto const projected_range_delta =
                descriptor.projection ? descriptor.projection->range.Delta() : range.Delta();
            auto const tolerance = projected_range_delta * 0.00001f;
            if (Abs(parsed_projected - projected) > tolerance)
                tester.log.Error("{}: {} -> '{}' -> {}",
                                 descriptor.id_string,
                                 projected,
                                 str,
                                 parsed_projected);
            CHECK_APPROX_EQ(parsed_projected, projected, tolerance);
        }
    }
    return k_success;
}

TEST_CASE(TestCutoffSemitonesNoteNameDisplay) {
    auto const& cutoff_param = k_param_descriptors[ToInt(ParamIndex::FilterCutoff)];
    REQUIRE(cutoff_param.flags.cutoff_frequency);

    // 440 Hz is MIDI note 69, which is A3 in Floe's naming (middle C is C3).
    auto const linear_value = cutoff_param.LineariseValue(440.0f, true);
    REQUIRE(linear_value);

    Array<char, k_max_param_value_string_size> buffer;
    auto const str =
        cutoff_param.LinearValueToString(buffer, *linear_value, {.show_cutoff_in_semitones = true});
    tester.log.Debug("Cutoff note-name display: {}", str);
    CHECK_EQ(str, "A3 (note 69)"_s);

    // Parsing the displayed note name should round-trip back to the same linear value.
    auto const val_from_note_name = cutoff_param.StringToLinearValue(str, true);
    REQUIRE(val_from_note_name);
    CHECK_APPROX_EQ(*val_from_note_name, *linear_value, 0.001f);

    // Parsing a bare note name (as if the user typed it) should also work.
    auto const val_from_bare_name = cutoff_param.StringToLinearValue("A3"_s, true);
    REQUIRE(val_from_bare_name);
    CHECK_APPROX_EQ(*val_from_bare_name, *linear_value, 0.001f);

    // Parsing a plain number should still be treated as a note number, as before.
    auto const val_from_number = cutoff_param.StringToLinearValue("69"_s, true);
    REQUIRE(val_from_number);
    CHECK_APPROX_EQ(*val_from_number, *linear_value, 0.001f);

    return k_success;
}

TEST_CASE(TestLegacyConversion) {
    auto const i = ParamFromLegacyId("L0Vol");
    REQUIRE(i.HasValue());
    REQUIRE(i.Value().tag == ParamExistance::StillExists);
    auto const p = i.Value().Get<ParamIndex>();
    CHECK(p == ParamIndexFromLayerParamIndex(0, LayerParamIndex::Volume));
    Array<char, k_max_legacy_param_id_size> buffer;
    auto const b = ParamToLegacyId(buffer, p);
    REQUIRE(b);
    CHECK(*b == "L0Vol"_s);
    return k_success;
}

TEST_CASE(TestParamIdStringsUnique) {
    for (auto const i : Range(k_num_parameters)) {
        auto const& a = k_param_descriptors[i];
        CHECK(a.id_string.size != 0);
        for (auto const j : Range(i + 1, k_num_parameters)) {
            auto const& b = k_param_descriptors[j];
            CHECK_OP(a.id_string, !=, b.id_string);
        }
    }
    return k_success;
}

TEST_CASE(TestParamGenerationsMatchSnapshot) {
    // The AUv2 parameter order is derived from added_in_generation, so a released generation's ids must never
    // change. New params go in the latest generation if it's unreleased, otherwise append a new one. Ids are
    // relative to their region; layer ids apply to every layer.
    struct GenerationIds {
        Span<u8 const> master;
        Span<u8 const> layer;
    };

    static constexpr u8 k_gen0_master[] = {
        0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 18,  19,  20,  21,  22,
        23, 24, 25, 26, 27, 28, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77,  78,  79,  80,  81,
        82, 83, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94, 95, 96, 97, 98, 99, 100, 101, 102, 103, 104,
    };
    static constexpr u8 k_gen0_layer[] = {
        0,  1,  2,  3,  4,  5,  7,  8,  9,  11, 12, 13, 14, 15, 16, 17, 18, 19,
        20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37,
        38, 39, 40, 41, 42, 43, 44, 45, 46, 48, 49, 50, 51, 52, 53, 54, 55,
    };
    static constexpr u8 k_gen1_master[] = {
        29,  30,  31,  32,  33,  34,  35,  36,  105, 106, 107, 108, 109, 110, 111, 112, 113, 114, 115,
        116, 117, 118, 119, 120, 121, 122, 123, 124, 125, 126, 127, 128, 129, 130, 131, 132, 133,
    };
    static constexpr u8 k_gen1_layer[] = {
        56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75,
        76, 77, 78, 79, 80, 81, 82, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94, 95,
    };
    static constexpr u8 k_gen2_layer[] = {96, 97, 98, 99};
    static constexpr u8 k_gen3_layer[] = {100, 101};
    static constexpr u8 k_gen5_master[] = {146, 147};
    static constexpr u8 k_gen6_master[] = {140, 141, 142, 143, 148, 149, 150, 151, 152};
    static constexpr u8 k_gen6_layer[] = {102};
    static constexpr u8 k_gen7_master[] = {153, 154};
    static constexpr u8 k_gen8_layer[] = {103, 104, 105, 106};
    static constexpr u8 k_gen9_layer[] = {107};
    static constexpr u8 k_gen10_master[] = {155, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51};
    static constexpr u8 k_gen10_layer[] = {108, 109, 110, 111, 112, 113, 114, 115};

    static constexpr GenerationIds k_generations[] = {
        {.master = k_gen0_master, .layer = k_gen0_layer},
        {.master = k_gen1_master, .layer = k_gen1_layer},
        {.layer = k_gen2_layer},
        {.layer = k_gen3_layer},
        {},
        {.master = k_gen5_master},
        {.master = k_gen6_master, .layer = k_gen6_layer},
        {.master = k_gen7_master},
        {.layer = k_gen8_layer},
        {.layer = k_gen9_layer},
        {.master = k_gen10_master, .layer = k_gen10_layer},
    };

    usize num_snapshot_params = 0;
    for (auto const& generation : k_generations)
        num_snapshot_params += generation.master.size + (generation.layer.size * k_num_layers);
    CHECK_EQ(num_snapshot_params, (usize)k_num_parameters);

    for (auto const& desc : k_param_descriptors) {
        CAPTURE(desc.id_string);
        auto const id_in_region = (u8)(desc.id % k_param_ids_per_region);
        u32 num_matches = 0;
        for (auto const [generation_index, generation] : Enumerate<u8>(k_generations)) {
            if (!Contains(desc.IsLayerParam() ? generation.layer : generation.master, id_in_region)) continue;
            ++num_matches;
            CHECK_EQ(desc.added_in_generation, generation_index);
        }
        CHECK_EQ(num_matches, 1u);
    }

    return k_success;
}

TEST_CASE(TestDistortionTypeCategoriesComplete) {
    using namespace param_values;

    Array<u8, ToInt(DistortionType::Count)> num_appearances {};

    for (auto const& category : k_distortion_type_categories)
        for (auto const type : category.members)
            ++num_appearances[ToInt(type)];

    for (auto const i : Range(ToInt(DistortionType::Count)))
        CHECK_EQ(num_appearances[i], 1u);

    return k_success;
}

TEST_REGISTRATION(RegisterParamDescriptorTests) {
    REGISTER_TEST(TestNumberStartsWithNegativeZero);
    REGISTER_TEST(TestLegacyConversion);
    REGISTER_TEST(TestParamStringConversion);
    REGISTER_TEST(TestFullPrecisionStringRoundTrip);
    REGISTER_TEST(TestParamIdStringsUnique);
    REGISTER_TEST(TestParamGenerationsMatchSnapshot);
    REGISTER_TEST(TestDistortionTypeCategoriesComplete);
    REGISTER_TEST(TestCutoffSemitonesNoteNameDisplay);
}
