// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/descriptors/constants.hpp"

enum class LayerParamIndex : u8 {
    Volume,
    Mute,
    Solo,
    Pan,
    StereoWidth,
    TuneCents,
    LegacyTuneSemitone,
    LoopMode,
    LoopStart,
    LoopEnd,
    LoopCrossfade,
    SampleOffset,
    Reverse,
    VolEnvOn,
    VolumeAttack,
    VolumeDecay,
    VolumeSustain,
    VolumeRelease,
    FilterOn,
    LegacyFilterCutoff,
    FilterCutoff,
    LegacyFilterResonance,
    FilterResonance,
    LegacyFilterType,
    FilterType,
    FilterEnvAmount,
    FilterAttack,
    FilterDecay,
    FilterSustain,
    FilterRelease,
    LfoOn,
    LegacyLfoShape,
    LfoRestart,
    LfoAmount,
    LegacyLfoDestination,
    LegacyLfoRateTempoSynced,
    LfoRateHz,
    LfoSyncSwitch,
    LegacyLfoShapeV2,
    LfoShape,
    LfoDestination,
    LfoVariationMode,
    LfoSeed,
    EqOn,
    LegacyEqFreq1,
    EqFreq1,
    LegacyEqResonance1,
    EqResonance1,
    EqGain1,
    LegacyEqType1,
    EqType1,
    LegacyEqFreq2,
    EqFreq2,
    LegacyEqResonance2,
    EqResonance2,
    EqGain2,
    LegacyEqType2,
    EqType2,
    LegacyEqFreq3,
    EqFreq3,
    EqResonance3,
    EqGain3,
    EqType3,
    LegacyVelocityMapping,
    Keytrack,
    LegacyMonophonicBool,
    LegacyMonophonicMode,
    MidiTranspose,
    PitchBendRange,
    KeyRangeLow,
    KeyRangeHigh,
    KeyRangeLowFade,
    KeyRangeHighFade,

    PlayMode,
    GranularSpeed,
    GranularPosition,
    GranularDensity,
    GranularLength,
    GranularSpread,
    GranularSmoothing,
    GranularRandomPan,
    GranularRandomDetune,
    GranularRandomDirection,
    GranularHarmony,
    GranularVariationMode,
    GranularSeed,
    GranularShareGrains,

    ArpOn,
    ArpMode,
    ArpNoteOrder,
    ArpTriggerMode,
    LegacyArpRate,
    ArpAutoRate,
    ArpLength,
    ArpHumanise,
    ArpOctavePolyrate,
    ArpOneShot,

    MpePressDestination,
    MpePressAmount,
    MpeSlideDestination,
    MpeSlideAmount,

    // Reverse-ordered successors of the tempo-synced rate params (higher value = faster). The legacy
    // originals are kept for DAW automation backwards compatibility.
    LfoRateTempoSynced,
    ArpRate,

    // Wider-range successor of the layer semitone pitch param.
    TuneSemitone,

    // Successor of the monophonic mode param, with the legato mode.
    MonophonicMode,
    LegatoTime,

    ResonatorOn,
    ResonatorMix,
    ResonatorFocus,
    ResonatorHarmonics,
    ResonatorDetune,
    ResonatorInterval,

    Count,
};

constexpr auto k_num_layer_parameters = ToInt(LayerParamIndex::Count);

enum class ParamIndex : u16 {
    FirstNonLayerParam = ToInt(LayerParamIndex::Count) * k_num_layers,

    MasterVolume = FirstNonLayerParam,
    LegacyMasterVelocity, // Legacy
    MasterTimbre,
    MasterTimbre2,

    Macro1,
    Macro2,
    Macro3,
    Macro4,
    Macro5,
    Macro6,
    Macro7,
    Macro8,
    Macro9,
    Macro10,
    Macro11,
    Macro12,
    Macro13,
    Macro14,
    Macro15,
    Macro16,

    LegacyDistortionType,
    DistortionType,
    DistortionDrive,
    DistortionMix,
    DistortionOn,
    DistortionPunish,
    DistortionTilt,
    DistortionGain,
    DistortionAutoGain,

    LegacyBitCrushBits,
    BitCrushBits,
    LegacyBitCrushBitRate,
    BitCrushBitRate,
    LegacyBitCrushWet,
    LegacyBitCrushDry,
    BitCrushMix,
    BitCrushOutput,
    BitCrushOn,

    LegacyCompressorThreshold,
    CompressorThreshold,
    LegacyCompressorRatio,
    CompressorRatio,
    CompressorGain,
    CompressorAutoGain,
    CompressorOn,
    CompressorType,
    CompressorAttack,
    CompressorRelease,
    CompressorMix,

    FilterOn,
    LegacyFilterCutoff,
    FilterCutoff,
    LegacyFilterResonance,
    FilterResonance,
    LegacyFilterGain,
    FilterGain,
    LegacyFilterType,
    FilterType,
    FilterMix,

    StereoWidenWidth,
    StereoWidenOn,
    StereoWidenMode,
    StereoWidenBassMono,
    StereoWidenMix,

    ChorusRate,
    LegacyChorusHighpass,
    ChorusHighpass,
    ChorusDepth,
    LegacyChorusWet,
    LegacyChorusDry,
    ChorusMix,
    ChorusOutput,
    ChorusOn,

    DelayMode,
    DelayFilterCutoffSemitones,
    DelayFilterSpread,
    DelayMix,
    DelayFeedback,
    DelayTimeLMs,
    DelayTimeRMs,
    DelayTimeSyncSwitch,
    LegacyDelayTimeSyncedL,
    LegacyDelayTimeSyncedR,
    DelayOn,

    PhaserCenterSemitones,
    PhaserModFreqHz,
    PhaserModDepth,
    PhaserFeedback,
    PhaserShape,
    PhaserStereoAmount,
    PhaserMix,
    PhaserOn,

    EqOn,
    EqMix,
    EqType1,
    EqFreq1,
    EqResonance1,
    EqGain1,
    EqType2,
    EqFreq2,
    EqResonance2,
    EqGain2,
    EqType3,
    EqFreq3,
    EqResonance3,
    EqGain3,

    LegacyConvolutionReverbHighpass,
    ConvolutionReverbHighpass,
    LegacyConvolutionReverbWet,
    LegacyConvolutionReverbDry,
    ConvolutionReverbMix,
    ConvolutionReverbOutput,
    ConvolutionReverbOn,

    ReverbDecayTimeMs,
    ReverbSize,
    ReverbDelay,
    ReverbMix,
    ReverbPreLowPassCutoff,
    ReverbPreHighPassCutoff,
    ReverbLowShelfCutoff,
    ReverbLowShelfGain,
    ReverbHighShelfCutoff,
    ReverbHighShelfGain,
    ReverbChorusFrequency,
    ReverbChorusAmount,
    ReverbOn,

    LimiterOn,
    LimiterMix,
    LimiterGain,
    LimiterCeiling,

    // Reverse-ordered successors of the tempo-synced delay time params (higher value = faster). The legacy
    // originals are kept for DAW automation backwards compatibility.
    DelayTimeSyncedL,
    DelayTimeSyncedR,

    CountHelper,
    NonLayerParamsCount = CountHelper - FirstNonLayerParam,
};

constexpr auto k_num_parameters =
    (ToInt(LayerParamIndex::Count) * k_num_layers) + ToInt(ParamIndex::NonLayerParamsCount);

enum class ParamDisplayFormat : u8 {
    None,
    Float2dp,
    Percent,
    Percent2dp,
    Pan,
    SinevibesFilter,
    Ms,
    VolumeAmp,
    Hz,
    VolumeDbRange,
    Cents,
    Semitones,
    Ratio,
    CompressorAttackMs,
    CompressorReleaseMs,
};

enum class ParamValueType : u8 {
    Float,
    Menu,
    Bool,
    Int,
};

struct ParamFlags {
    u8 not_automatable : 1;
    u8 legacy : 1;
    // Experimental params may be removed or changed in future versions without breaking compatibility, they
    // don't require a StateVersion bump, and are defaulted on load if not present in the file. We store
    // params as {id, value} pairs - unknown IDs are skipped on load, so removed experimental params are
    // harmlessly ignored.
    u8 experimental : 1;
    u8 cutoff_frequency : 1; // Will be displayed either semitones or hz - user's preference.
};

enum class ParameterModule : u8 {
    None = 0,

    Layer1,
    Layer2,
    Layer3,

    Effect,
    Master,
    Macro,

    Main,
    Playback,
    Lfo,
    Eq,
    Config,
    Arp,
    Resonator,

    VolEnv,
    Filter,
    Loop,
    Granular,

    Distortion,
    Reverb,
    Delay,
    StereoWiden,
    Chorus,
    Phaser,
    ConvolutionReverb,
    Bitcrush,
    Compressor,
    Limiter,

    Band1,
    Band2,
    Band3,

    Count
};

struct ModuleNames {
    String name;
    String abbr;
};

constexpr ModuleNames k_parameter_module_strings[] = {
    {"", ""},

    {"Layer 1", "L1"},
    {"Layer 2", "L2"},
    {"Layer 3", "L3"},

    {"Effect", ""},
    {"Master", "Mst"},
    {"Macro", ""},

    {"Main", ""},
    {"Playback", ""},
    {"LFO", "Lfo"},
    {"EQ", "Eq"},
    {"Config", ""},
    {"Arp", "Arp"},
    {"Resonator", "Res"},

    {"Volume Envelope", "Vol"},
    {"Filter", "Filt"},
    {"Loop", "Lp"},
    {"Granular", "Grn"},

    {"Distortion", "Dist"},
    {"Reverb", "Rvrb"},
    {"Delay", "Dly"},
    {"StereoWiden", "Ster"},
    {"Chorus", "Chr"},
    {"Phaser", "Phs"},
    {"Convolution Reverb", "Conv"},
    {"Bitcrush", "Bitc"},
    {"Compressor", "Comp"},
    {"Limiter", "Lmtr"},

    {"Band 1", "B1"},
    {"Band 2", "B2"},
    {"Band 3", "B3"},
};

static_assert(ArraySize(k_parameter_module_strings) == ToInt(ParameterModule::Count));

using ParamModules = Array<ParameterModule, 4>;

constexpr Optional<u8> LayerIndexFromModule(ParameterModule m) {
    switch (m) {
        case ParameterModule::Layer1: return (u8)0;
        case ParameterModule::Layer2: return (u8)1;
        case ParameterModule::Layer3: return (u8)2;
        default: return k_nullopt;
    }
}

constexpr ParameterModule LayerModuleFromIndex(u8 layer_index) {
    switch (layer_index) {
        case 0: return ParameterModule::Layer1;
        case 1: return ParameterModule::Layer2;
        case 2: return ParameterModule::Layer3;
    }
    PanicIfReached();
    return ParameterModule::None;
}

namespace param_values {

enum class LegacyEqType : u8 { // never reorder
    Peak,
    LowShelf,
    HighShelf,
    Count,
};
constexpr auto k_legacy_eq_type_strings = ArrayT<String>({
    "Peak",
    "Low-shelf",
    "High-shelf",
});
static_assert(k_legacy_eq_type_strings.size == ToInt(LegacyEqType::Count));

enum class EqType : u8 { // never reorder
    Peak,
    LowShelf,
    HighShelf,
    Notch,
    LowPass12,
    LowPass24,
    HighPass12,
    HighPass24,
    Count,
};
constexpr auto k_eq_type_strings = ArrayT<String>({
    "Peak",
    "Low-shelf",
    "High-shelf",
    "Notch",
    "Low-pass 12dB",
    "Low-pass 24dB",
    "High-pass 12dB",
    "High-pass 24dB",
});
static_assert(k_eq_type_strings.size == ToInt(EqType::Count));

constexpr bool EqTypeUsesGain(EqType t) {
    return t == EqType::Peak || t == EqType::LowShelf || t == EqType::HighShelf;
}

enum class LoopMode : u8 { // never reorder
    InstrumentDefault,
    BuiltInLoopStandard,
    BuiltInLoopPingPong,
    None,
    Standard,
    PingPong,
    Count,
};
constexpr auto k_loop_mode_strings = ArrayT<String>({
    "Default",
    "Built-in Loop - Standard",
    "Built-in Loop - Ping-pong",
    "No Loop",
    "Custom Loop - Standard",
    "Custom Loop - Ping-pong",
});
static_assert(k_loop_mode_strings.size == ToInt(LoopMode::Count));

enum class LegacyLfoSyncedRate : u8 { // never reorder
    // NOLINTBEGIN(readability-identifier-naming)
    _1_64T,
    _1_64,
    _1_64D,
    _1_32T,
    _1_32,
    _1_32D,
    _1_16T,
    _1_16,
    _1_16D,
    _1_8T,
    _1_8,
    _1_8D,
    _1_4T,
    _1_4,
    _1_4D,
    _1_2T,
    _1_2,
    _1_2D,
    _1_1T,
    _1_1,
    _1_1D,
    _2_1T,
    _2_1,
    _2_1D,
    _4_1T,
    _4_1,
    _4_1D,
    Count,
    // NOLINTEND(readability-identifier-naming)
};
constexpr auto k_legacy_lfo_synced_rate_strings = ArrayT<String>({
    "1/64T", "1/64", "1/64D", "1/32T", "1/32", "1/32D", "1/16T", "1/16", "1/16D",
    "1/8T",  "1/8",  "1/8D",  "1/4T",  "1/4",  "1/4D",  "1/2T",  "1/2",  "1/2D",
    "1/1T",  "1/1",  "1/1D",  "2/1T",  "2/1",  "2/1D",  "4/1T",  "4/1",  "4/1D",
});
static_assert(k_legacy_lfo_synced_rate_strings.size == ToInt(LegacyLfoSyncedRate::Count));

// Reverse-ordered so that a higher parameter value is a faster rate: dragging the control up/right speeds
// the LFO up, matching expectation. Same set of divisions as the legacy enum; only the numeric ordering
// differs. DSP maps by member name (SyncedTimesFromParam), so the reversal is transparent to it.
enum class LfoSyncedRate : u8 { // never reorder
    // NOLINTBEGIN(readability-identifier-naming)
    _4_1D,
    _4_1,
    _4_1T,
    _2_1D,
    _2_1,
    _2_1T,
    _1_1D,
    _1_1,
    _1_1T,
    _1_2D,
    _1_2,
    _1_2T,
    _1_4D,
    _1_4,
    _1_4T,
    _1_8D,
    _1_8,
    _1_8T,
    _1_16D,
    _1_16,
    _1_16T,
    _1_32D,
    _1_32,
    _1_32T,
    _1_64D,
    _1_64,
    _1_64T,
    Count,
    // NOLINTEND(readability-identifier-naming)
};
constexpr auto k_lfo_synced_rate_strings = []() {
    auto strings = k_legacy_lfo_synced_rate_strings;
    Reverse(strings);
    return strings;
}();
static_assert(k_lfo_synced_rate_strings.size == ToInt(LfoSyncedRate::Count));

enum class LfoRestartMode : u8 { // never reorder
    Retrigger,
    Free,
    Count,
};
constexpr auto k_lfo_restart_mode_strings = ArrayT<String>({
    "Retrigger",
    "Free",
});
static_assert(k_lfo_restart_mode_strings.size == ToInt(LfoRestartMode::Count));
constexpr String LfoRestartModeDescription(LfoRestartMode mode) {
    switch (mode) {
        case LfoRestartMode::Retrigger:
            return "Every note starts the LFO from the beginning of its cycle, so each note gets the same movement from the moment you play it."_s;
        case LfoRestartMode::Free:
            return "A new note joins in wherever this layer's sounding notes have reached in the cycle, so everything moves together. If nothing is sounding, the cycle starts fresh."_s;
        case LfoRestartMode::Count: break;
    }
    return {};
}

enum class LegacyLfoDestination : u8 { // never reorder
    Volume,
    Filter,
    Pan,
    Pitch,
    Count,
};
constexpr auto k_legacy_lfo_destination_strings = ArrayT<String>({
    "Volume",
    "Filter",
    "Pan",
    "Pitch",
});
static_assert(k_legacy_lfo_destination_strings.size == ToInt(LegacyLfoDestination::Count));

enum class LfoDestination : u8 { // never reorder
    Volume,
    Filter,
    Pan,
    Pitch,
    GranularPosition,
    Count,
};
constexpr auto k_lfo_destination_strings = ArrayT<String>({
    "Volume",
    "Filter",
    "Pan",
    "Pitch",
    "Grain Position",
});
static_assert(k_lfo_destination_strings.size == ToInt(LfoDestination::Count));
constexpr String LfoDestinationDescription(LfoDestination dest) {
    switch (dest) {
        case LfoDestination::Volume:
            return "Dips the layer's level down from the volume slider's setting. The top of the dip always stays at the slider's level; Amount controls how far down towards silence the bottom reaches, hitting silence at full Amount."_s;
        case LfoDestination::Filter:
            return "Sweeps the cutoff of the filter on the MAIN tab. At full Amount it moves the cutoff by up to half the knob's travel either way. The filter needs to be switched on to hear it."_s;
        case LfoDestination::Pan:
            return "Sweeps the layer from side to side around its Pan setting. At full Amount it reaches fully left and fully right."_s;
        case LfoDestination::Pitch:
            return "Bends the pitch up and down for vibrato. At full Amount it moves up to a semitone either way."_s;
        case LfoDestination::GranularPosition:
            return "Moves the point in the sample that grains are taken from, scanning up to half the sample either side of the Position setting. Only has an effect in Granular Fixed play mode, chosen on the PLAYBACK tab."_s;
        case LfoDestination::Count: break;
    }
    return {};
}

enum class MpeDestination : u8 { // never reorder
    Off,
    Volume,
    Filter,
    Timbre,
    LfoAmount,
    Count,
};
constexpr auto k_mpe_destination_strings = ArrayT<String>({
    "Off",
    "Volume",
    "Filter",
    "Timbre",
    "LFO Amount",
});
static_assert(k_mpe_destination_strings.size == ToInt(MpeDestination::Count));
constexpr String MpeDestinationDescription(MpeDestination destination) {
    switch (destination) {
        case MpeDestination::Off: return {};
        case MpeDestination::Volume:
            return "Fade each note in and out as the gesture moves, up to the layer's Volume setting. Good for swells and for playing one note of a chord louder than the rest."_s;
        case MpeDestination::Filter:
            return "Move the layer's filter cutoff per note, so you can open one note up while the others stay dark. The layer's filter needs to be switched on for this to be heard."_s;
        case MpeDestination::Timbre:
            return "Sweep each note through the Instrument's crossfade layers, the same thing the master Timbre knob does but note by note. Only Instruments built with crossfade layers respond."_s;
        case MpeDestination::LfoAmount:
            return "Change how strongly the layer's LFO moves each note, so you can dig into a key to bring in vibrato or tremolo on just that note. The layer's LFO needs to be switched on for this to be heard."_s;
        case MpeDestination::Count: break;
    }
    return {};
}

enum class LegacyLfoShapeV1 : u8 { // oldest. never reorder
    Sine,
    Triangle,
    Sawtooth,
    Square,
    Count,
};
constexpr auto k_legacy_lfo_shape_strings = ArrayT<String>({
    "Sine",
    "Triangle",
    "Sawtooth",
    "Square",
});
static_assert(k_legacy_lfo_shape_strings.size == ToInt(LegacyLfoShapeV1::Count));

enum class LegacyLfoShapeV2 : u8 { // never reorder
    Sine,
    Triangle,
    Sawtooth,
    Square,
    RandomSteps,
    RandomGlide,
    Count,
};
constexpr auto k_legacy_lfo_shape_v2_strings = ArrayT<String>({
    "Sine",
    "Triangle",
    "Sawtooth",
    "Square",
    "Random Steps",
    "Random Glide",
});
static_assert(k_legacy_lfo_shape_v2_strings.size == ToInt(LegacyLfoShapeV2::Count));

enum class LfoShape : u8 { // never reorder
    Sine,
    Triangle,
    Sawtooth,
    Square,
    RandomSteps,
    RandomGlide,
    Pluck,
    PluckSharp,
    PulseNarrow,
    PulseWide,
    Trapezoid,
    Count,
};
constexpr auto k_lfo_shape_strings = ArrayT<String>({
    "Sine",
    "Triangle",
    "Sawtooth",
    "Square",
    "Random Steps",
    "Random Glide",
    "Pluck",
    "Pluck Sharp",
    "Pulse Narrow",
    "Pulse Wide",
    "Trapezoid",
});
static_assert(k_lfo_shape_strings.size == ToInt(LfoShape::Count));
constexpr bool LfoShapeIsRandom(LfoShape shape) {
    switch (shape) {
        case LfoShape::RandomSteps:
        case LfoShape::RandomGlide: return true;
        case LfoShape::Sine:
        case LfoShape::Triangle:
        case LfoShape::Sawtooth:
        case LfoShape::Square:
        case LfoShape::Pluck:
        case LfoShape::PluckSharp:
        case LfoShape::PulseNarrow:
        case LfoShape::PulseWide:
        case LfoShape::Trapezoid:
        case LfoShape::Count: break;
    }
    return false;
}
constexpr String LfoShapeDescription(LfoShape shape) {
    switch (shape) {
        case LfoShape::Sine:
        case LfoShape::Triangle:
        case LfoShape::Sawtooth:
        case LfoShape::Square:
        case LfoShape::Pluck:
        case LfoShape::PluckSharp:
        case LfoShape::PulseNarrow:
        case LfoShape::PulseWide:
        case LfoShape::Trapezoid: return {};
        case LfoShape::RandomSteps:
            return "Unlike the other shapes, this runs freely rather than following a fixed pattern: it jumps to a new random value at the start of every cycle and holds it there, like a classic sample-and-hold."_s;
        case LfoShape::RandomGlide:
            return "Unlike the other shapes, this runs freely rather than following a fixed pattern: it picks a new random value every cycle and slides smoothly from the previous one to it."_s;
        case LfoShape::Count: break;
    }
    return {};
}

enum class LegacyLayerFilterType : u8 { // never reorder
    Lowpass,
    Bandpass,
    Highpass,
    UnitGainBandpass,
    BandShelving,
    Notch,
    Allpass,
    Peak,
    Count,
};
constexpr auto k_legacy_layer_filter_type_strings = ArrayT<String>({
    "Low-pass",
    "Band-pass A",
    "High-pass",
    "Band-pass B",
    "Band-shelving",
    "Notch",
    "All-pass",
    "Peak",
});
static_assert(k_legacy_layer_filter_type_strings.size == ToInt(LegacyLayerFilterType::Count));

enum class LayerFilterType : u8 { // never reorder
    Lowpass,
    Highpass,
    Bandpass,
    BandpassResonant,
    BandShelving,
    Notch,
    Peak,
    Count,
};
constexpr auto k_layer_filter_type_strings = ArrayT<String>({
    "Low-pass",
    "High-pass",
    "Band-pass",
    "Band-pass (resonant)",
    "Band-shelving",
    "Notch",
    "Peak",
});
static_assert(k_layer_filter_type_strings.size == ToInt(LayerFilterType::Count));
constexpr String LayerFilterTypeDescription(LayerFilterType type) {
    switch (type) {
        case LayerFilterType::Lowpass:
            return "Cuts the frequencies above the cutoff, rolling off at 12 dB per octave. Resonance adds a peak at the cutoff."_s;
        case LayerFilterType::Highpass:
            return "Cuts the frequencies below the cutoff, rolling off at 12 dB per octave. Resonance adds a peak at the cutoff."_s;
        case LayerFilterType::Bandpass:
            return "Keeps only a band around the cutoff, rolling off at 6 dB per octave on each side. The band's level stays fixed; Resonance sets its width, with higher settings giving a narrower band."_s;
        case LayerFilterType::BandpassResonant:
            return "Like Band-pass, but the band's level rises with Resonance, reaching around 20 dB at maximum for a loud, whistling peak."_s;
        case LayerFilterType::BandShelving:
            return "Boosts a band around the cutoff by a fixed 9.5 dB, leaving everything else untouched. Resonance sets its width, with higher settings giving a narrower band."_s;
        case LayerFilterType::Notch:
            return "Cuts a band around the cutoff, leaving everything else untouched. Resonance sets its width, with higher settings giving a narrower notch."_s;
        case LayerFilterType::Peak:
            return "Boosts a band around the cutoff. Resonance sets the size of the boost, from nothing at 0% up to around 26 dB at maximum."_s;
        case LayerFilterType::Count: break;
    }
    return {};
}

enum class LegacyEffectFilterType : u8 { // never reorder
    LowPass,
    HighPass,
    BandPass,
    Notch,
    Peak,
    LowShelf,
    HighShelf,
    Count,
};
constexpr auto k_legacy_effect_filter_type_strings = ArrayT<String>({
    "Low-pass",
    "High-pass",
    "Band-pass",
    "Notch",
    "Peak",
    "Low-shelf",
    "High-shelf",
});
static_assert(k_legacy_effect_filter_type_strings.size == ToInt(LegacyEffectFilterType::Count));

enum class EffectFilterType : u8 { // never reorder
    LowPass12,
    LowPass24,
    HighPass12,
    HighPass24,
    BandPass,
    Notch,
    Peak,
    LowShelf,
    HighShelf,
    Count,
};
constexpr auto k_effect_filter_type_strings = ArrayT<String>({
    "Low-pass 12dB",
    "Low-pass 24dB",
    "High-pass 12dB",
    "High-pass 24dB",
    "Band-pass",
    "Notch",
    "Peak",
    "Low-shelf",
    "High-shelf",
});
static_assert(k_effect_filter_type_strings.size == ToInt(EffectFilterType::Count));

constexpr bool EffectFilterTypeUsesGain(EffectFilterType t) {
    return t == EffectFilterType::Peak || t == EffectFilterType::LowShelf || t == EffectFilterType::HighShelf;
}

enum class LegacyDistortionType : u8 { // never reorder
    TubeLog,
    TubeAsym3,
    Sine,
    Raph1,
    Decimate,
    Atan,
    Clip,
    Foldback,
    Rectifier,
    RingMod,
    Count,
};
constexpr auto k_legacy_distortion_type_strings = ArrayT<String>({
    "Tube Log (Legacy)",
    "Tube Asym3 (Legacy)",
    "Sine (Legacy)",
    "Raph1 (Legacy)",
    "Decimate (Legacy)",
    "Atan (Legacy)",
    "Clip (Legacy)",
    "Foldback (Legacy)",
    "Rectifier (Legacy)",
    "Ring Mod (Legacy)",
});
static_assert(k_legacy_distortion_type_strings.size == ToInt(LegacyDistortionType::Count));

enum class DistortionType : u8 { // never reorder
    Tape,
    Valve,

    Overdrive,
    HardClip,
    Octave,

    Bitcrush,
    RingMod,
    SineFold,
    Warp,
    Wavefolder,

    LegacyTubeLog,
    LegacyTubeAsym3,
    LegacySine,
    LegacyRaph1,
    LegacyDecimate,
    LegacyAtan,
    LegacyClip,
    LegacyFoldback,
    LegacyRectifier,
    LegacyRingMod,

    Count,
};
// clang-format off
constexpr auto k_distortion_type_strings = ArrayT<String>({
    "Tape",
    "Valve",

    "Overdrive",
    "Hard Clip",
    "Octave",

    "Bitcrush",
    "Ring Mod",
    "Sine Fold",
    "Warp",
    "Wavefolder",

    "Tube Log",
    "Tube Asym3",
    "Sine",
    "Raph1",
    "Tanh (Decimate)",
    "Atan",
    "Clip",
    "Foldback",
    "Rectifier",
    "Ring Mod (44.1k)",
});
// clang-format on
static_assert(k_distortion_type_strings.size == ToInt(DistortionType::Count));

struct DistortionTypeCategory {
    String name;
    Span<DistortionType const> members;
    bool is_legacy;
};
constexpr DistortionType k_bite_distortion_types[] = {
    DistortionType::Tape,
    DistortionType::Valve,
    DistortionType::Overdrive,
    DistortionType::HardClip,
    DistortionType::Octave,
};
constexpr DistortionType k_mangle_distortion_types[] = {
    DistortionType::Bitcrush,
    DistortionType::RingMod,
    DistortionType::SineFold,
    DistortionType::Warp,
    DistortionType::Wavefolder,
};
constexpr DistortionType k_legacy_distortion_types[] = {
    DistortionType::LegacyTubeLog,
    DistortionType::LegacyTubeAsym3,
    DistortionType::LegacySine,
    DistortionType::LegacyRaph1,
    DistortionType::LegacyDecimate,
    DistortionType::LegacyAtan,
    DistortionType::LegacyClip,
    DistortionType::LegacyFoldback,
    DistortionType::LegacyRectifier,
    DistortionType::LegacyRingMod,
};
constexpr DistortionTypeCategory k_distortion_type_categories[] = {
    {"Bite"_s, k_bite_distortion_types, false},
    {"Mangle"_s, k_mangle_distortion_types, false},
    {"Legacy"_s, k_legacy_distortion_types, true},
};

// Legacy types are the original algorithms, kept so older presets sound the same. They have no level
// compensation, so their loudness rises with the drive; the modern types are held steady.
constexpr bool IsLegacyDistortionType(DistortionType type) {
    for (auto const& category : k_distortion_type_categories)
        for (auto const member : category.members)
            if (member == type) return category.is_legacy;
    return false;
}

enum class CompressorType : u8 { // never reorder
    Vintage,
    Modern,
    Count,
};
constexpr auto k_compressor_type_strings = ArrayT<String>({
    "Vintage",
    "Modern",
});
static_assert(k_compressor_type_strings.size == ToInt(CompressorType::Count));

enum class LegacyDelaySyncedTime : u8 { // never reorder
    // NOLINTBEGIN(readability-identifier-naming)
    _1_64T,
    _1_64,
    _1_64D,
    _1_32T,
    _1_32,
    _1_32D,
    _1_16T,
    _1_16,
    _1_16D,
    _1_8T,
    _1_8,
    _1_8D,
    _1_4T,
    _1_4,
    _1_4D,
    _1_2T,
    _1_2,
    _1_2D,
    _1_1T,
    _1_1,
    _1_1D,
    Count,
    // NOLINTEND(readability-identifier-naming)
};
constexpr auto k_legacy_delay_synced_time_strings = ArrayT<String>({
    "1/64T", "1/64", "1/64D", "1/32T", "1/32", "1/32D", "1/16T", "1/16", "1/16D", "1/8T", "1/8",
    "1/8D",  "1/4T", "1/4",   "1/4D",  "1/2T", "1/2",   "1/2D",  "1/1T", "1/1",   "1/1D",
});
static_assert(k_legacy_delay_synced_time_strings.size == ToInt(LegacyDelaySyncedTime::Count));

// Reverse-ordered so a higher parameter value is a shorter (faster) delay time; see LfoSyncedRate.
enum class DelaySyncedTime : u8 { // never reorder
    // NOLINTBEGIN(readability-identifier-naming)
    _1_1D,
    _1_1,
    _1_1T,
    _1_2D,
    _1_2,
    _1_2T,
    _1_4D,
    _1_4,
    _1_4T,
    _1_8D,
    _1_8,
    _1_8T,
    _1_16D,
    _1_16,
    _1_16T,
    _1_32D,
    _1_32,
    _1_32T,
    _1_64D,
    _1_64,
    _1_64T,
    Count,
    // NOLINTEND(readability-identifier-naming)
};
constexpr auto k_delay_synced_time_strings = []() {
    auto strings = k_legacy_delay_synced_time_strings;
    Reverse(strings);
    return strings;
}();
static_assert(k_delay_synced_time_strings.size == ToInt(DelaySyncedTime::Count));

enum class DelayMode : u8 { // never reorder
    Mono,
    Stereo,
    PingPong,
    MidPingPong,
    Count,
};
constexpr auto k_delay_mode_strings = ArrayT<String>({
    "Mono",
    "Stereo",
    "Ping-pong",
    "Mid ping-pong",
});
static_assert(k_delay_mode_strings.size == ToInt(DelayMode::Count));
constexpr String DelayModeDescription(DelayMode mode) {
    switch (mode) {
        case DelayMode::Mono:
            return "Both channels repeat at the Time L setting, so the echoes sit where the original sound sits in the stereo image. Time R is unused here."_s;
        case DelayMode::Stereo:
            return "The left and right channels each get their own delay line, so setting Time L and Time R apart from each other spreads the repeats across the stereo image."_s;
        case DelayMode::PingPong:
            return "The sound is summed to the centre and the repeats then bounce from one side to the other, with Time L and Time R setting how long each half of the bounce lasts."_s;
        case DelayMode::MidPingPong:
            return "The repeats bounce from side to side as they do in Ping-pong, but the sound keeps its stereo image on the way in."_s;
        case DelayMode::Count: break;
    }
    return {};
}

enum class VelocityMappingMode : u8 { // never reorder
    None,
    TopToBottom,
    BottomToTop,
    TopToMiddle,
    MiddleOutwards,
    MiddleToBottom,
    Count,
};
constexpr auto k_velocity_mapping_mode_strings = ArrayT<String>({
    "None",
    "Top To Bottom",
    "Bottom To Top",
    "Top To Middle",
    "Middle Outwards",
    "Middle To Bottom",
});
static_assert(k_velocity_mapping_mode_strings.size == ToInt(VelocityMappingMode::Count));

enum class LegacyMonophonicMode : u8 { // never reorder
    Off,
    Retrigger,
    Latch,
    Count,
};
constexpr auto k_legacy_monophonic_mode_strings = ArrayT<String>({
    "Off",
    "Retrigger",
    "Latch",
});
static_assert(k_legacy_monophonic_mode_strings.size == ToInt(LegacyMonophonicMode::Count));

enum class MonophonicMode : u8 { // never reorder
    Off,
    Retrigger,
    Latch,
    Legato,
    Count,
};
constexpr auto k_monophonic_mode_strings = ArrayT<String>({
    "Off",
    "Retrigger",
    "Latch",
    "Legato",
});
static_assert(k_monophonic_mode_strings.size == ToInt(MonophonicMode::Count));
constexpr String MonophonicModeDescription(MonophonicMode mode) {
    switch (mode) {
        case MonophonicMode::Off:
            return "The layer is polyphonic: hold down a chord and every note sounds."_s;
        case MonophonicMode::Retrigger:
            return "Each new note cuts off whatever was sounding and starts again, so you only ever hear the most recent note. The classic monophonic lead behaviour, and also a way to stop a long sample piling up on itself."_s;
        case MonophonicMode::Latch:
            return "The first note you play keeps sounding and later notes are ignored, until you lift every key. Handy for holding a drone or a long pad from a single key press."_s;
        case MonophonicMode::Legato:
            return "Play a note while still holding the last one and the old note quickly crossfades into the new one, for smoothly joined lines. Lift the key before the next note and it rings out with its normal release. Instruments that include samples recorded for the joins between notes play them in this mode."_s;
        case MonophonicMode::Count: break;
    }
    return {};
}

enum class StereoWidenMode : u8 { // never reorder
    Balanced,
    BassMono,
    Legacy,
    Count,
};
constexpr auto k_stereo_widen_mode_strings = ArrayT<String>({
    "Balanced",
    "Bass Mono",
    "Legacy",
});
static_assert(k_stereo_widen_mode_strings.size == ToInt(StereoWidenMode::Count));
constexpr String StereoWidenModeDescription(StereoWidenMode mode) {
    switch (mode) {
        case StereoWidenMode::Balanced:
            return "Rebalances the mid and side signals against each other, keeping the perceived loudness the same wherever Width is set. The one to reach for by default."_s;
        case StereoWidenMode::BassMono:
            return "Widens as Balanced does, but sums everything below the Bass Mono frequency to the centre, keeping the low end solid and mono-compatible."_s;
        case StereoWidenMode::Legacy:
            return "The widening used by older versions of Floe, kept so that existing presets sound as they always did. It boosts the side signal as Width goes up, so the level rises with it."_s;
        case StereoWidenMode::Count: break;
    }
    return {};
}

enum class PlayMode : u8 {
    Standard,
    GranularPlayback,
    GranularFixed,
    Count,
};
constexpr auto k_play_mode_strings = ArrayT<String>({
    "Standard Playback",
    "Granular Playback",
    "Granular Fixed",
});
static_assert(k_play_mode_strings.size == ToInt(PlayMode::Count));

enum class VariationMode : u8 { // never reorder
    DifferentOnEveryNote,
    IdenticalOnAllNotes,
    IdenticalOnEachKey,
    Count,
};
constexpr auto k_variation_mode_strings = ArrayT<String>({
    "Different on every note",
    "Identical on all notes",
    "Identical on each key",
});
static_assert(k_variation_mode_strings.size == ToInt(VariationMode::Count));
constexpr String GranularVariationModeDescription(VariationMode mode) {
    switch (mode) {
        case VariationMode::DifferentOnEveryNote:
            return "Every note scatters its grains in a fresh way, keeping the sound random and alive. The best choice for most sounds, especially dense, textural ones.\n\nTo make a whole performance repeat exactly in your DAW, use the Reproducibility settings in Performance Controls."_s;
        case VariationMode::IdenticalOnAllNotes:
            return "Every note plays exactly the same grains, down to each one's random pan, detune and direction. Useful when Density is low and you can hear the individual grains, so every note you press sounds the same.\n\nHold a chord and all the notes follow the same movement, each at its own pitch."_s;
        case VariationMode::IdenticalOnEachKey:
            return "Like Identical on all notes, but each key gets its own pattern of grains. C3 always sounds the same, and D3 has a different pattern that also repeats every time you play it."_s;
        case VariationMode::Count: break;
    }
    return {};
}
constexpr String LfoVariationModeDescription(VariationMode mode) {
    switch (mode) {
        case VariationMode::DifferentOnEveryNote:
            return "Every note gets a fresh random pattern, so the movement never repeats.\n\nTo make a whole performance repeat exactly in your DAW, use the Reproducibility settings in Performance Controls."_s;
        case VariationMode::IdenticalOnAllNotes:
            return "Every note moves through exactly the same random pattern, so the movement you hear while designing a sound is the movement saved with the preset."_s;
        case VariationMode::IdenticalOnEachKey:
            return "Like Identical on all notes, but each key gets its own pattern. C3 always moves the same way, and D3 has a different pattern that also repeats every time you play it."_s;
        case VariationMode::Count: break;
    }
    return {};
}

enum class ArpMode : u8 { // never reorder
    Played,
    Fixed,
    Count,
};
constexpr auto k_arp_type_strings = ArrayT<String>({
    "Played Notes",
    "Fixed Notes",
});
static_assert(k_arp_type_strings.size == ToInt(ArpMode::Count));

enum class ArpNoteOrder : u8 { // never reorder
    Chord,
    Up,
    Down,
    UpDown,
    DownUp,
    Random,
    RandomNoRepeat,
    UpX2,
    DownX2,
    UpDownX2,
    Converge,
    Diverge,
    Thumb,
    UpPlus,
    Count,
};
constexpr auto k_arp_note_order_strings = ArrayT<String>({
    "Chord",
    "Up",
    "Down",
    "Up/Down",
    "Down/Up",
    "Random",
    "Random No Repeat",
    "Up x2",
    "Down x2",
    "Up/Down x2",
    "Converge",
    "Diverge",
    "Thumb",
    "Up+",
});
static_assert(k_arp_note_order_strings.size == ToInt(ArpNoteOrder::Count));
constexpr String ArpNoteOrderDescription(ArpNoteOrder order) {
    switch (order) {
        case ArpNoteOrder::Chord:
            return "Every held note sounds together on each step, so the pattern becomes rhythmic chord stabs rather than an arpeggio. Ideal for percussion and for chopping a chord into a rhythm."_s;
        case ArpNoteOrder::Up:
        case ArpNoteOrder::Down:
        case ArpNoteOrder::Random: return {};
        case ArpNoteOrder::UpDown:
            return "Climbs to the top note then comes back down. The top and bottom notes aren't repeated at the turnarounds."_s;
        case ArpNoteOrder::DownUp:
            return "Falls to the bottom note then climbs back up. The top and bottom notes aren't repeated at the turnarounds."_s;
        case ArpNoteOrder::RandomNoRepeat:
            return "Picks at random, but avoids landing on the same note twice in a row so the pattern always keeps moving."_s;
        case ArpNoteOrder::UpX2: return "Climbs upwards, playing each note twice before moving on."_s;
        case ArpNoteOrder::DownX2: return "Falls downwards, playing each note twice before moving on."_s;
        case ArpNoteOrder::UpDownX2:
            return "Climbs to the top and back down, playing each note twice before moving on."_s;
        case ArpNoteOrder::Converge:
            return "Works inwards from the outside of the chord: lowest, highest, second lowest, second highest, and so on until it meets in the middle."_s;
        case ArpNoteOrder::Diverge:
            return "Starts in the middle of the chord and works outwards, alternating above and below."_s;
        case ArpNoteOrder::Thumb:
            return "Returns to the lowest note between every other note, like a thumb holding down a bass note while the fingers pick out the rest."_s;
        case ArpNoteOrder::UpPlus:
            return "Climbs upwards, then adds one extra step: the top note an octave higher."_s;
        case ArpNoteOrder::Count: break;
    }
    return {};
}

enum class ArpOctavePolyrate : u8 { // never reorder
    Off,
    Double,
    ThreeToTwo,
    FourToThree,
    Count,
};
constexpr auto k_arp_octave_polyrate_strings = ArrayT<String>({
    "Off",
    "Double at octaves",
    "3:2 at octaves",
    "4:3 at octaves",
});
static_assert(k_arp_octave_polyrate_strings.size == ToInt(ArpOctavePolyrate::Count));
constexpr String ArpOctavePolyrateDescription(ArpOctavePolyrate mode) {
    switch (mode) {
        case ArpOctavePolyrate::Off: return {};
        case ArpOctavePolyrate::Double:
            return "Each octave up runs at twice the speed of the one below. The strongest of the three ratios, and the easiest to hear."_s;
        case ArpOctavePolyrate::ThreeToTwo:
            return "Each octave up fits three notes into the time the octave below takes for two, so the two lines pull apart and meet again."_s;
        case ArpOctavePolyrate::FourToThree:
            return "Each octave up fits four notes into the time the octave below takes for three. The subtlest of the three ratios, and the slowest to come back into line."_s;
        case ArpOctavePolyrate::Count: break;
    }
    return {};
}

enum class ArpTriggerMode : u8 { // never reorder
    Free,
    Retrigger,
    Count,
};
constexpr auto k_arp_trigger_mode_strings = ArrayT<String>({
    "Free",
    "Retrigger",
});
static_assert(k_arp_trigger_mode_strings.size == ToInt(ArpTriggerMode::Count));

enum class ArpAutoRate : u8 { // never reorder
    // NOLINTBEGIN(readability-identifier-naming)
    Off,
    _1x,
    _2x,
    _0_5x,
    _4x,
    _0_25x,
    _1xD,
    _2xD,
    _0_5xD,
    _4xD,
    _0_25xD,
    _1xT,
    _2xT,
    _0_5xT,
    _4xT,
    _0_25xT,
    Count,
    // NOLINTEND(readability-identifier-naming)
};
constexpr auto k_arp_auto_rate_strings = ArrayT<String>({
    "Off",
    "1x",
    "2x",
    "0.5x",
    "4x",
    "0.25x",
    "1x Dotted",
    "2x Dotted",
    "0.5x Dotted",
    "4x Dotted",
    "0.25x Dotted",
    "1x Triplet",
    "2x Triplet",
    "0.5x Triplet",
    "4x Triplet",
    "0.25x Triplet",
});
static_assert(k_arp_auto_rate_strings.size == ToInt(ArpAutoRate::Count));

enum class LegacyArpSyncedRate : u8 { // never reorder
    // NOLINTBEGIN(readability-identifier-naming)
    _1_64T,
    _1_64,
    _1_64D,
    _1_32T,
    _1_32,
    _1_32D,
    _1_16T,
    _1_16,
    _1_16D,
    _1_8T,
    _1_8,
    _1_8D,
    _1_4T,
    _1_4,
    _1_4D,
    _1_2T,
    _1_2,
    _1_2D,
    _1_1T,
    _1_1,
    _1_1D,
    _2_1T,
    _2_1,
    _2_1D,
    _4_1T,
    _4_1,
    _4_1D,
    Count,
    // NOLINTEND(readability-identifier-naming)
};
constexpr auto k_legacy_arp_synced_rate_strings = ArrayT<String>({
    "1/64T", "1/64", "1/64D", "1/32T", "1/32", "1/32D", "1/16T", "1/16", "1/16D",
    "1/8T",  "1/8",  "1/8D",  "1/4T",  "1/4",  "1/4D",  "1/2T",  "1/2",  "1/2D",
    "1/1T",  "1/1",  "1/1D",  "2/1T",  "2/1",  "2/1D",  "4/1T",  "4/1",  "4/1D",
});
static_assert(k_legacy_arp_synced_rate_strings.size == ToInt(LegacyArpSyncedRate::Count));

// Reverse-ordered so a higher parameter value is a faster arpeggiator rate; see LfoSyncedRate.
enum class ArpSyncedRate : u8 { // never reorder
    // NOLINTBEGIN(readability-identifier-naming)
    _4_1D,
    _4_1,
    _4_1T,
    _2_1D,
    _2_1,
    _2_1T,
    _1_1D,
    _1_1,
    _1_1T,
    _1_2D,
    _1_2,
    _1_2T,
    _1_4D,
    _1_4,
    _1_4T,
    _1_8D,
    _1_8,
    _1_8T,
    _1_16D,
    _1_16,
    _1_16T,
    _1_32D,
    _1_32,
    _1_32T,
    _1_64D,
    _1_64,
    _1_64T,
    Count,
    // NOLINTEND(readability-identifier-naming)
};
constexpr auto k_arp_synced_rate_strings = []() {
    auto strings = k_legacy_arp_synced_rate_strings;
    Reverse(strings);
    return strings;
}();
static_assert(k_arp_synced_rate_strings.size == ToInt(ArpSyncedRate::Count));

} // namespace param_values

constexpr usize k_max_param_value_string_size = 128;

struct ParamValueToStringOptions {
    // Only has any effect on params with flags.cutoff_frequency set: nullopt keeps the param's native
    // display_format, otherwise it overrides the unit to Hz (false) or semitones (true).
    Optional<bool> show_cutoff_in_semitones {};
    // About 7 significant figures in fixed notation instead of the display precision, and no snapping near
    // zero to "0" or "Off", so the string parses back to (nearly) the same value.
    bool full_precision {};
};

struct ParamDescriptor {
    enum class MenuType : u8 {
        None,
        LoopMode,
        LegacyEqType,
        EqType,
        LegacyLfoSyncedRate,
        LfoSyncedRate,
        LfoRestartMode,
        LegacyLfoDestination,
        LfoDestination,
        LegacyLfoShape,
        LegacyLfoShapeV2,
        LfoShape,
        LegacyLayerFilterType,
        LayerFilterType,
        LegacyEffectFilterType,
        EffectFilterType,
        LegacyDistortionType,
        DistortionType,
        CompressorType,
        LegacyDelaySyncedTime,
        DelaySyncedTime,
        DelayMode,
        VelocityMappingMode,
        LegacyMonophonicMode,
        MonophonicMode,
        StereoWidenMode,
        PlayMode,
        ArpMode,
        ArpNoteOrder,
        ArpTriggerMode,
        LegacyArpSyncedRate,
        ArpSyncedRate,
        ArpOctavePolyrate,
        ArpAutoRate,
        MpeDestination,
        GranularVariationMode,
        LfoVariationMode,
        Count,
    };

    struct Range {
        constexpr f32 Remap(f32 in, Range out_range) const {
            auto const delta = Delta();
            if (delta == 0) return 0;
            return out_range.min + (((in - min) / delta) * out_range.Delta());
        }
        constexpr f32 RamapTo01(f32 in) const { return (in - min) * (1 / Delta()); }
        constexpr f32 Delta() const { return max - min; }
        constexpr bool Contains(f32 v) const { return v >= min && v <= max; }
        f32 min, max;
    };

    struct Projection {
        // NOTE: we could offer other projections other than just exponential. For examples, a sigmoid
        // function (an s curve).
        //
        // https://www.desmos.com/calculator/uribj4sbw4
        //
        // This function would satisfy the criteria for having a mapping from 0 to 1:
        // f(x) = 1 - (1 / (1 + pow((1 / x) - 1, -k))) where k is a constant that determines the steepness of
        // the curve. Values from 0 to 1 display properties like the tan functions, while values from 1 above
        // display a typical S shape.
        //
        // Additionally, an extra parameter can be added to skew the curve: to change the point at which f(x)
        // = 0.5: g(x) = pow(x, -log(2) / log(t)) where t is the skew factor from 0 to 1.
        //
        // Credits:
        // https://math.stackexchange.com/questions/1832177/sigmoid-function-with-fixed-bounds-and-variable-steepness-partially-solved
        // https://colab.research.google.com/drive/1uaMKr-1dAX231Z7Bdew4MKj-c4vDD604?usp=sharing

        enum class Type : u8 {
            Exponential,
            LinearThenExponential,
            // Log: equal pixels per octave. linear ∈ [0,1] maps to projected ∈ [range.min, range.max]
            // via exp2(lerp(log2(min), log2(max), t)). `exponent` is unused. range.min must be > 0.
            Log,
        };

        constexpr f32 ProjectValue(f32 linear_value, Range linear_range_) const {
            switch (type) {
                case Type::Log: {
                    auto const log2 = [](f32 x) {
                        if consteval {
                            return constexpr_math::Log2f(x);
                        }
                        return Log2(x);
                    };
                    auto const exp2 = [](f32 x) {
                        if consteval {
                            return constexpr_math::Exp2f(x);
                        }
                        return Exp2(x);
                    };
                    auto const value_01 = linear_range_.RamapTo01(linear_value);
                    auto const lo = log2(range.min);
                    auto const hi = log2(range.max);
                    return exp2(lo + (value_01 * (hi - lo)));
                }
                case Type::LinearThenExponential: {
                    auto const value_01 = linear_range_.RamapTo01(linear_value);
                    if (value_01 <= split_01) {
                        auto const t = value_01 / split_01;
                        return range.min + (t * (split_value - range.min));
                    } else {
                        auto const t = (value_01 - split_01) / (1.0f - split_01);
                        return split_value + (Pow(t, exponent) * (range.max - split_value));
                    }
                }
                case Type::Exponential: {
                    if (exponent == 1) return linear_range_.Remap(linear_value, range);

                    if (linear_range_.min == -1 && linear_range_.max == 1) {
                        if (linear_value >= 0)
                            return Abs(range.max) * Pow(linear_value, exponent);
                        else
                            return -Abs(range.min) * Pow(-linear_value, exponent);
                    }

                    auto const value_01 = linear_range_.RamapTo01(linear_value);
                    return range.min + (Pow(value_01, exponent) * range.Delta());
                }
            }
            throw "";
        }

        constexpr f32 LineariseValue(Range linear_range_, f32 projected_value) const {
            auto const pow_fn = [](f32 base, f32 exp) {
                if consteval {
                    return constexpr_math::Powf(base, exp);
                }
                return Pow(base, exp);
            };
            switch (type) {
                case Type::Log: {
                    auto const log2 = [](f32 x) {
                        if consteval {
                            return constexpr_math::Log2f(x);
                        }
                        return Log2(x);
                    };
                    auto const lo = log2(range.min);
                    auto const hi = log2(range.max);
                    auto const value_01 = (log2(projected_value) - lo) / (hi - lo);
                    return linear_range_.min + (value_01 * linear_range_.Delta());
                }
                case Type::LinearThenExponential: {
                    if (projected_value <= split_value) {
                        auto const t = (split_value == range.min)
                                           ? 0.0f
                                           : (projected_value - range.min) / (split_value - range.min);
                        auto const value_01 = t * split_01;
                        return linear_range_.min + (value_01 * linear_range_.Delta());
                    } else {
                        auto const t = (projected_value - split_value) / (range.max - split_value);
                        auto const value_01 = split_01 + (pow_fn(t, 1.0f / exponent) * (1.0f - split_01));
                        return linear_range_.min + (value_01 * linear_range_.Delta());
                    }
                }
                case Type::Exponential: {
                    if (exponent == 1) return range.Remap(projected_value, linear_range_);

                    if (linear_range_.min == -1 && linear_range_.max == 1) {
                        if (projected_value >= 0)
                            return pow_fn(projected_value / range.max, 1 / exponent);
                        else
                            return -pow_fn((-projected_value) / (-range.min), 1 / exponent);
                    }
                    auto const value_01 = range.RamapTo01(projected_value);
                    return linear_range_.min + (pow_fn(value_01, 1 / exponent) * linear_range_.Delta());
                }
            }
            throw "";
        }

        Range range;
        f32 exponent;
        Type type = Type::Exponential;
        f32 split_01 = 0; // For LinearThenExponential: normalized split position in [0, 1]
        f32 split_value = 0; // For LinearThenExponential: projected value at the split point
    };

    constexpr ParamDescriptor() = default;

    struct ConstructorArgs {
        struct ValueConfig {
            Range linear_range;
            Optional<Projection> projection;
            f32 default_linear_value;
            ParamDisplayFormat display_format;
            ParamValueType value_type;
            MenuType menu_type;
        };

        u32 id;
        // A persistent, human-readable identifier in lowercase reverse-domain style (e.g.
        // "fx.compressor.ratio", "layer1.filter.cutoff"). Must be set alongside `id` and must never change
        // once added. The numeric `id` is the primary key used in serialised state and DAW automation; this
        // string is a more easily identifiable alternative for use in logs, scripts, and tooling.
        String id_string;
        // Release generation in which this parameter was first introduced. Generation 0 is the v1.1.2
        // baseline; bump by one for every release that adds new parameters. Used to compute the AUv2
        // parameter ordering so existing automation lanes in Logic/GarageBand stay stable when new
        // parameters are added in later versions.
        u8 added_in_generation;
        ValueConfig value_config;
        ParamModules modules;
        String name;
        String gui_label;
        String tooltip;
        u8 related_params_group;
        ParamFlags flags;
    };

    constexpr ParamDescriptor(ConstructorArgs args)
        : index((ParamIndex)-1)
        , id(args.id)
        , id_string(args.id_string)
        , flags(args.flags)
        , display_format(args.value_config.display_format)
        , value_type(args.value_config.value_type)
        , linear_range(args.value_config.linear_range)
        , default_linear_value(args.value_config.default_linear_value)
        , projection(args.value_config.projection)
        , module_parts(args.modules)
        , name(args.name)
        , gui_label(args.gui_label)
        , tooltip(args.tooltip)
        , menu_type(args.value_config.menu_type)
        , grouping_within_module(args.related_params_group)
        , added_in_generation(args.added_in_generation) {}

    constexpr f32 ProjectValue(f32 linear_value) const {
        ASSERT(linear_range.Contains(linear_value));

        if (projection) return projection->ProjectValue(linear_value, linear_range);

        return linear_value;
    }

    constexpr Range ProjectionRange() const {
        if (projection) return projection->range;
        return linear_range;
    }

    constexpr f32 DefaultProjectedValue() const { return ProjectValue(default_linear_value); }

    // NaN-proof: Clamp passes NaN through, so handle it explicitly.
    constexpr f32 SanitiseLinearValue(f32 linear_value) const {
        if (__builtin_isnan(linear_value)) return default_linear_value;
        return Clamp(linear_value, linear_range.min, linear_range.max);
    }

    constexpr Optional<f32> LineariseValue(f32 projected_value, bool clamp_if_out_of_range) const {
        if (__builtin_isnan(projected_value)) {
            if (clamp_if_out_of_range) return default_linear_value;
            return k_nullopt;
        }
        auto const projection_range = ProjectionRange();
        if (clamp_if_out_of_range)
            projected_value = Clamp(projected_value, projection_range.min, projection_range.max);
        else if (projected_value < projection_range.min || projected_value > projection_range.max)
            return k_nullopt;

        if (projection) return projection->LineariseValue(linear_range, projected_value);

        return projected_value;
    }

    // show_cutoff_in_semitones only has any effect on params with flags.cutoff_frequency set: nullopt keeps
    // the param's native display_format, otherwise it overrides the unit to Hz (false) or semitones (true).
    Optional<f32> StringToLinearValue(String str, Optional<bool> show_cutoff_in_semitones = k_nullopt) const;
    // The result is a view of either the buffer or static storage. A buffer of k_max_param_value_string_size
    // is always big enough; whatever doesn't fit in a smaller one is dropped.
    String
    LinearValueToString(Span<char> buffer, f32 linear_value, ParamValueToStringOptions options = {}) const;

    constexpr bool IsEffectParam() const { return module_parts[0] == ParameterModule::Effect; }
    constexpr bool IsLayerParam() const { return LayerIndexFromModule(module_parts[0]).HasValue(); }

    // The result is a view of the buffer. It must fit.
    String ModuleString(Span<char> buffer, String separator = "/", bool abbreviated = false) const {
        usize pos = 0;
        for (auto m : module_parts) {
            if (m == ParameterModule::None) break;
            if (pos != 0) WriteAdvance(pos, buffer, separator);
            WriteAdvance(pos,
                         buffer,
                         !abbreviated ? k_parameter_module_strings[int(m)].name
                                      : k_parameter_module_strings[int(m)].abbr);
        }
        return {buffer.data, pos};
    }

    BoundedString<128> ModuleString(String separator = "/", bool abbreviated = false) const {
        BoundedString<128> result;
        result.size = ModuleString(Span<char> {result.data}, separator, abbreviated).size;
        return result;
    }

    ParamIndex index;
    u32 id; // never change
    // The numeric `id` above is the primary identifier (used in serialised state and DAW automation).
    // `id_string` is a more easily identifiable alternative for some cases (logs, scripts, tooling). Both
    // are unique and stable - once added, neither can change.
    String id_string;
    ParamFlags flags;
    ParamDisplayFormat display_format;
    ParamValueType value_type;
    Range linear_range;
    f32 default_linear_value;
    Optional<Projection> projection;
    ParamModules module_parts;
    String name;
    String gui_label;
    String tooltip;
    MenuType menu_type;
    // If non-zero, signifies that it might be shown grouped with others with the same module_parts in
    // ascending order.
    u8 grouping_within_module;
    u8 added_in_generation;
};

constexpr ParamIndex ParamIndexFromLayerParamIndex(u32 layer_index, LayerParamIndex layer_param_index) {
    return ParamIndex((layer_index * (u32)LayerParamIndex::Count) + (u32)layer_param_index);
}

constexpr Optional<u8> MacroIndexFromParamIndex(ParamIndex p) {
    if (p < ParamIndex::Macro1 || p > ParamIndex::Macro16) return k_nullopt;
    return (u8)(ToInt(p) - ToInt(ParamIndex::Macro1));
}

constexpr ParamIndex ParamIndexFromMacroIndex(u8 macro_index) {
    ASSERT(macro_index <= ToInt(ParamIndex::Macro16) - ToInt(ParamIndex::Macro1));
    return ParamIndex(ToInt(ParamIndex::Macro1) + macro_index);
}

constexpr bool IsLayerParamOfSpecificType(ParamIndex global_index, LayerParamIndex layer_index) {
    for (auto const i : Range(k_num_layers))
        if (global_index == ParamIndexFromLayerParamIndex(i, layer_index)) return true;
    return false;
}

struct LayerParamIndexAndLayer {
    LayerParamIndex param;
    u32 layer_num;
};

constexpr Optional<LayerParamIndexAndLayer> LayerParamIndexAndLayerFor(ParamIndex global_index) {
    if (global_index >= ParamIndex::FirstNonLayerParam) return k_nullopt;

    return LayerParamIndexAndLayer {
        .param = (LayerParamIndex)(ToInt(global_index) % k_num_layer_parameters),
        .layer_num = ToInt(global_index) / (u32)k_num_layer_parameters,
    };
}

constexpr Span<String const> MenuItems(ParamDescriptor::MenuType type) {
    using namespace param_values;
    switch (type) {
        case ParamDescriptor::MenuType::LegacyEqType: return k_legacy_eq_type_strings;
        case ParamDescriptor::MenuType::EqType: return k_eq_type_strings;
        case ParamDescriptor::MenuType::LoopMode: return k_loop_mode_strings;
        case ParamDescriptor::MenuType::LegacyLfoSyncedRate: return k_legacy_lfo_synced_rate_strings;
        case ParamDescriptor::MenuType::LfoSyncedRate: return k_lfo_synced_rate_strings;
        case ParamDescriptor::MenuType::LfoRestartMode: return k_lfo_restart_mode_strings;
        case ParamDescriptor::MenuType::LegacyLfoDestination: return k_legacy_lfo_destination_strings;
        case ParamDescriptor::MenuType::LfoDestination: return k_lfo_destination_strings;
        case ParamDescriptor::MenuType::LegacyLfoShape: return k_legacy_lfo_shape_strings;
        case ParamDescriptor::MenuType::LegacyLfoShapeV2: return k_legacy_lfo_shape_v2_strings;
        case ParamDescriptor::MenuType::LfoShape: return k_lfo_shape_strings;
        case ParamDescriptor::MenuType::LegacyLayerFilterType: return k_legacy_layer_filter_type_strings;
        case ParamDescriptor::MenuType::LayerFilterType: return k_layer_filter_type_strings;
        case ParamDescriptor::MenuType::LegacyEffectFilterType: return k_legacy_effect_filter_type_strings;
        case ParamDescriptor::MenuType::EffectFilterType: return k_effect_filter_type_strings;
        case ParamDescriptor::MenuType::LegacyDistortionType: return k_legacy_distortion_type_strings;
        case ParamDescriptor::MenuType::DistortionType: return k_distortion_type_strings;
        case ParamDescriptor::MenuType::CompressorType: return k_compressor_type_strings;
        case ParamDescriptor::MenuType::LegacyDelaySyncedTime: return k_legacy_delay_synced_time_strings;
        case ParamDescriptor::MenuType::DelaySyncedTime: return k_delay_synced_time_strings;
        case ParamDescriptor::MenuType::DelayMode: return k_delay_mode_strings;
        case ParamDescriptor::MenuType::VelocityMappingMode: return k_velocity_mapping_mode_strings;
        case ParamDescriptor::MenuType::LegacyMonophonicMode: return k_legacy_monophonic_mode_strings;
        case ParamDescriptor::MenuType::MonophonicMode: return k_monophonic_mode_strings;
        case ParamDescriptor::MenuType::StereoWidenMode: return k_stereo_widen_mode_strings;
        case ParamDescriptor::MenuType::PlayMode: return k_play_mode_strings;
        case ParamDescriptor::MenuType::ArpMode: return k_arp_type_strings;
        case ParamDescriptor::MenuType::ArpNoteOrder: return k_arp_note_order_strings;
        case ParamDescriptor::MenuType::ArpTriggerMode: return k_arp_trigger_mode_strings;
        case ParamDescriptor::MenuType::LegacyArpSyncedRate: return k_legacy_arp_synced_rate_strings;
        case ParamDescriptor::MenuType::ArpSyncedRate: return k_arp_synced_rate_strings;
        case ParamDescriptor::MenuType::ArpOctavePolyrate: return k_arp_octave_polyrate_strings;
        case ParamDescriptor::MenuType::ArpAutoRate: return k_arp_auto_rate_strings;
        case ParamDescriptor::MenuType::MpeDestination: return k_mpe_destination_strings;
        case ParamDescriptor::MenuType::GranularVariationMode:
        case ParamDescriptor::MenuType::LfoVariationMode: return k_variation_mode_strings;
        case ParamDescriptor::MenuType::None:
        case ParamDescriptor::MenuType::Count: break;
    }
    throw "";
    return {};
}

// Whether the menu's options form a monotonic scale (note divisions, for example) rather than a set of
// unrelated modes. Only these are worth offering a drag-to-change affordance on.
constexpr bool MenuIsOrderedScale(ParamDescriptor::MenuType type) {
    switch (type) {
        case ParamDescriptor::MenuType::LegacyLfoSyncedRate:
        case ParamDescriptor::MenuType::LfoSyncedRate:
        case ParamDescriptor::MenuType::LegacyDelaySyncedTime:
        case ParamDescriptor::MenuType::DelaySyncedTime:
        case ParamDescriptor::MenuType::LegacyArpSyncedRate:
        case ParamDescriptor::MenuType::ArpSyncedRate: return true;

        case ParamDescriptor::MenuType::None:
        case ParamDescriptor::MenuType::LoopMode:
        case ParamDescriptor::MenuType::LegacyEqType:
        case ParamDescriptor::MenuType::EqType:
        case ParamDescriptor::MenuType::LfoRestartMode:
        case ParamDescriptor::MenuType::LegacyLfoDestination:
        case ParamDescriptor::MenuType::LfoDestination:
        case ParamDescriptor::MenuType::LegacyLfoShape:
        case ParamDescriptor::MenuType::LegacyLfoShapeV2:
        case ParamDescriptor::MenuType::LfoShape:
        case ParamDescriptor::MenuType::LegacyLayerFilterType:
        case ParamDescriptor::MenuType::LayerFilterType:
        case ParamDescriptor::MenuType::LegacyEffectFilterType:
        case ParamDescriptor::MenuType::EffectFilterType:
        case ParamDescriptor::MenuType::LegacyDistortionType:
        case ParamDescriptor::MenuType::DistortionType:
        case ParamDescriptor::MenuType::CompressorType:
        case ParamDescriptor::MenuType::DelayMode:
        case ParamDescriptor::MenuType::VelocityMappingMode:
        case ParamDescriptor::MenuType::LegacyMonophonicMode:
        case ParamDescriptor::MenuType::MonophonicMode:
        case ParamDescriptor::MenuType::StereoWidenMode:
        case ParamDescriptor::MenuType::PlayMode:
        case ParamDescriptor::MenuType::ArpMode:
        case ParamDescriptor::MenuType::ArpNoteOrder:
        case ParamDescriptor::MenuType::ArpTriggerMode:
        case ParamDescriptor::MenuType::ArpOctavePolyrate:
        case ParamDescriptor::MenuType::ArpAutoRate:
        case ParamDescriptor::MenuType::MpeDestination:
        case ParamDescriptor::MenuType::GranularVariationMode:
        case ParamDescriptor::MenuType::LfoVariationMode:
        case ParamDescriptor::MenuType::Count: break;
    }
    return false;
}

// Defined in the cpp file so that the large compile-time table is only evaluated once.
extern Array<ParamDescriptor, k_num_parameters> const k_param_descriptors;

inline ParamDescriptor const& ParamDescriptorAt(ParamIndex index) {
    return k_param_descriptors[ToInt(index)];
}

Optional<ParamIndex> ParamIdToIndex(u32 id);
inline u32 ParamIndexToId(ParamIndex index) { return ParamDescriptorAt(index).id; }

Optional<ParamIndex> ParamIndexFromIdString(String id_string);

// Written by hand because the table is private to the cpp file, which checks this with a static_assert.
constexpr usize k_num_non_experimental_parameters = 450;
constexpr usize k_num_experimental_parameters = k_num_parameters - k_num_non_experimental_parameters;

Span<String const> ParameterMenuItems(ParamIndex param_index);
Optional<String> ParameterMenuItemDescription(ParamIndex param_index, u32 item_index);

String ParamMenuText(ParamIndex index, f32 value);
inline bool ParamToBool(f32 value) { return value != 0; }

template <typename Type>
Type ParamToInt(f32 value) {
    auto const i = (s64)Trunc(value);
    if constexpr (Enum<Type>) {
        ASSERT(i >= 0);
        ASSERT(i < (s64)Type::Count);
    }
    return (Type)i;
}

enum class NoLongerExistingParam : u8 {
    ConvolutionLegacyMirageIrName,

    Layer1LoopOnSwitch,
    Layer1LoopPingPongOnSwitch,
    Layer2LoopOnSwitch,
    Layer2LoopPingPongOnSwitch,
    Layer3LoopOnSwitch,
    Layer3LoopPingPongOnSwitch,

    // Reverb had 2 modes: freeverb or sv
    // Params affecting both modes:
    ReverbOnSwitch,
    ReverbDryDb,
    ReverbSizePercent,
    ReverbUseFreeverbSwitch,
    // Freeverb mode:
    ReverbFreeverbDampingPercent,
    ReverbFreeverbWidthPercent,
    ReverbFreeverbWetPercent,
    // Sv mode:
    ReverbSvPreDelayMs,
    ReverbSvModFreqHz,
    ReverbSvModDepthPercent,
    ReverbSvFilterBidirectionalPercent, // 0 is no filter, larger positives cause strong lowpass, larger
                                        // negatives cause strong highpass
    ReverbSvWetDb,

    SvPhaserFreqHz,
    SvPhaserModFreqHz,
    SvPhaserModDepth,
    SvPhaserFeedback,
    SvPhaserNumStages,
    SvPhaserModStereo,
    SvPhaserWet,
    SvPhaserDry,
    SvPhaserOn,

    DelayOldDelayTimeLMs,
    DelayOldDelayTimeRMs,
    DelayOldDamping,
    DelayTimeSyncedL,
    DelayTimeSyncedR,
    DelayFeedback,
    DelayTimeSyncSwitch,
    DelayWet,
    DelayOn,
    DelayLegacyAlgorithm,
    DelaySinevibesMode,
    DelaySinevibesDelayTimeLMs,
    DelaySinevibesDelayTimeRMs,
    DelaySinevibesFilter,

    Count,
};

enum class ParamExistance : u8 {
    StillExists,
    NoLongerExists,
};

using LegacyParam = TaggedUnion<ParamExistance,
                                TypeAndTag<ParamIndex, ParamExistance::StillExists>,
                                TypeAndTag<NoLongerExistingParam, ParamExistance::NoLongerExists>>;

Optional<LegacyParam> ParamFromLegacyId(String id);
constexpr usize k_max_legacy_param_id_size = 64;
// The result is a view of either the buffer or static storage.
Optional<String> ParamToLegacyId(Span<char> buffer, LegacyParam index);

bool IsParamCurrentlyRelevant(ParamIndex index, StaticSpan<f32 const, k_num_parameters> linear_param_values);
