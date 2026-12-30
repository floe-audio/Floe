// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "param_activity.hpp"

#include "base/testing/test_framework.hpp"

#include "shared/descriptors/effect_descriptors.hpp"

#include "granular.hpp"
#include "layer_processor.hpp"
#include "processor.hpp"

ParamActivityContext CreateParamActivityContext(AudioProcessor const& processor) {
    ASSERT(g_is_logical_main_thread);
    ParamActivityContext context {
        .params = processor.main_params,
        .mpe_enabled = processor.performance_settings.Load(LoadMemoryOrder::Relaxed).mpe_enabled,
    };
    for (auto const layer_index : Range<u8>(k_num_layers)) {
        auto const& instrument = processor.layer_processors[layer_index].instrument;
        context.instrument_types[layer_index] = instrument.tag;
        context.arp_forced_on[layer_index] = ({
            bool is_sliced = false;
            if (auto const sampler = instrument.TryGetFromTag<InstrumentType::Sampler>(); sampler && *sampler)
                is_sliced = (*sampler)->instrument.category == sample_lib::SamplerCategory::Sliced;
            is_sliced;
        });
    }
    return context;
}

static String LayerParamInactiveReason(ParamActivityContext const& context,
                                       u8 layer_index,
                                       LayerParamIndex param,
                                       ParamModules const& modules) {
    auto const& params = context.params;
    auto const instrument_type = context.instrument_types[layer_index];

    switch (instrument_type) {
        case InstrumentType::None: return "its layer has no Instrument"_s;
        case InstrumentType::WaveformSynth:
        case InstrumentType::Sampler: break;
    }

    switch (param) {
        case LayerParamIndex::FilterOn:
        case LayerParamIndex::EqOn:
        case LayerParamIndex::LfoOn:
        case LayerParamIndex::ResonatorOn:
        case LayerParamIndex::ArpOn: return {};

        case LayerParamIndex::VolEnvOn:
            switch (instrument_type) {
                case InstrumentType::WaveformSynth: return "waveform Instruments always use the envelope"_s;
                case InstrumentType::Sampler:
                case InstrumentType::None: return {};
            }
            break;

        case LayerParamIndex::LegatoTime:
            if (params.IntValue<param_values::MonophonicMode>(layer_index, LayerParamIndex::MonophonicMode) !=
                param_values::MonophonicMode::Legato)
                return "monophonic mode isn't Legato"_s;
            return {};

        case LayerParamIndex::MpePressDestination:
        case LayerParamIndex::MpePressAmount:
        case LayerParamIndex::MpeSlideDestination:
        case LayerParamIndex::MpeSlideAmount:
            if (!context.mpe_enabled) return "MPE is off"_s;
            return {};

        default: break;
    }

    switch (modules[1]) {
        case ParameterModule::Main:
            switch (modules[2]) {
                case ParameterModule::Filter:
                    if (!params.BoolValue(layer_index, LayerParamIndex::FilterOn)) return "filter is off"_s;
                    break;
                case ParameterModule::VolEnv:
                    if (!EffectiveVolumeEnvelopeOn(params.BoolValue(layer_index, LayerParamIndex::VolEnvOn),
                                                   instrument_type))
                        return "volume envelope is off"_s;
                    break;
                default: break;
            }
            break;

        case ParameterModule::Eq:
            if (!params.BoolValue(layer_index, LayerParamIndex::EqOn)) return "EQ is off"_s;
            break;

        case ParameterModule::Lfo:
            if (!params.BoolValue(layer_index, LayerParamIndex::LfoOn)) return "LFO is off"_s;
            break;

        case ParameterModule::Resonator:
            if (!params.BoolValue(layer_index, LayerParamIndex::ResonatorOn)) return "Resonator is off"_s;
            break;

        case ParameterModule::Arp:
            if (!context.arp_forced_on[layer_index] && !params.BoolValue(layer_index, LayerParamIndex::ArpOn))
                return "arpeggiator is off"_s;
            break;

        case ParameterModule::Playback: {
            switch (instrument_type) {
                case InstrumentType::WaveformSynth: return "waveform Instruments have no playback options"_s;
                case InstrumentType::Sampler:
                case InstrumentType::None: break;
            }
            if (modules[2] != ParameterModule::Granular) break;

            auto const play_mode =
                params.IntValue<param_values::PlayMode>(layer_index, LayerParamIndex::PlayMode);
            if (!IsGranular(play_mode)) return "play mode isn't granular"_s;
            if (param == LayerParamIndex::GranularSpeed &&
                play_mode != param_values::PlayMode::GranularPlayback)
                return "play mode isn't Granular Playback"_s;
            if (param == LayerParamIndex::GranularPosition &&
                play_mode != param_values::PlayMode::GranularFixed)
                return "play mode isn't Granular Fixed"_s;
            break;
        }

        default: break;
    }

    return {};
}

String ParamInactiveReason(ParamActivityContext const& context, ParamIndex param_index) {
    auto const& descriptor = ParamDescriptorAt(param_index);

    if (auto const layer_param = LayerParamIndexAndLayerFor(param_index))
        return LayerParamInactiveReason(context,
                                        (u8)layer_param->layer_num,
                                        layer_param->param,
                                        descriptor.module_parts);

    if (descriptor.IsEffectParam()) {
        for (auto const [effect_type_index, info] : Enumerate(k_effect_info)) {
            if (EffectTypeToParameterModule((EffectType)effect_type_index) != descriptor.module_parts[1])
                continue;
            if (info.on_param_index == param_index) return {};
            if (!context.params.BoolValue(info.on_param_index)) return "effect is off"_s;
            return {};
        }
    }

    return {};
}

String MacroInactiveReason(ParamActivityContext const& context,
                           MacroDestinations const& destinations,
                           u8 macro_index) {
    auto const& list = destinations[macro_index];
    auto const num_destinations = list.Size();
    if (num_destinations == 0) return "nothing assigned"_s;

    for (auto const destination_index : Range(num_destinations)) {
        auto const& destination = list.items[destination_index];
        if (destination.value == 0) continue;
        if (!ParamInactiveReason(context, *destination.param_index).size) return {};
    }
    return "nothing it controls is active"_s;
}

TEST_CASE(TestParamInactiveReason) {
    Parameters params {};
    for (auto const param_index : Range(k_num_parameters))
        params.values[param_index] = k_param_descriptors[param_index].default_linear_value;

    ParamActivityContext context {
        .params = params,
        .instrument_types = {InstrumentType::Sampler, InstrumentType::WaveformSynth, InstrumentType::None},
    };

    auto const reason = [&](u8 layer_index, LayerParamIndex param) {
        return ParamInactiveReason(context, ParamIndexFromLayerParamIndex(layer_index, param));
    };
    auto const set = [&](u8 layer_index, LayerParamIndex param, f32 value) {
        params.values[ToInt(ParamIndexFromLayerParamIndex(layer_index, param))] = value;
    };

    SUBCASE("a layer with no instrument silences every one of its parameters") {
        for (auto const param_index : Range(k_num_layer_parameters))
            CHECK(reason(2, (LayerParamIndex)param_index).size != 0);
    }

    SUBCASE("section parameters follow their switch, which is itself always active") {
        struct Section {
            LayerParamIndex on;
            LayerParamIndex member;
        };
        for (auto const section : ArrayT<Section>({
                 {LayerParamIndex::FilterOn, LayerParamIndex::FilterCutoff},
                 {LayerParamIndex::EqOn, LayerParamIndex::EqGain2},
                 {LayerParamIndex::LfoOn, LayerParamIndex::LfoAmount},
                 {LayerParamIndex::ArpOn, LayerParamIndex::ArpRate},
                 {LayerParamIndex::VolEnvOn, LayerParamIndex::VolumeAttack},
             })) {
            set(0, section.on, 0);
            CHECK(reason(0, section.on).size == 0);
            CHECK(reason(0, section.member).size != 0);
            set(0, section.on, 1);
            CHECK(reason(0, section.member).size == 0);
        }
        CHECK(reason(0, LayerParamIndex::Volume).size == 0);
    }

    SUBCASE("sliced instruments run the arpeggiator regardless of its switch") {
        set(0, LayerParamIndex::ArpOn, 0);
        context.arp_forced_on[0] = true;
        CHECK(reason(0, LayerParamIndex::ArpRate).size == 0);
    }

    SUBCASE("waveform instruments") {
        set(1, LayerParamIndex::VolEnvOn, 0);
        CHECK(reason(1, LayerParamIndex::VolumeAttack).size == 0);
        CHECK(reason(1, LayerParamIndex::VolEnvOn).size != 0);
        CHECK(reason(1, LayerParamIndex::Reverse).size != 0);
        CHECK(reason(1, LayerParamIndex::GranularDensity).size != 0);
    }

    SUBCASE("granular parameters follow the play mode") {
        set(0, LayerParamIndex::PlayMode, (f32)param_values::PlayMode::Standard);
        CHECK(reason(0, LayerParamIndex::GranularDensity).size != 0);
        CHECK(reason(0, LayerParamIndex::Reverse).size == 0);
        set(0, LayerParamIndex::PlayMode, (f32)param_values::PlayMode::GranularFixed);
        CHECK(reason(0, LayerParamIndex::GranularDensity).size == 0);
        CHECK(reason(0, LayerParamIndex::GranularPosition).size == 0);
        CHECK(reason(0, LayerParamIndex::GranularSpeed).size != 0);
    }

    SUBCASE("effect parameters follow the effect's switch") {
        auto const& reverb = k_effect_info[ToInt(EffectType::Reverb)];
        params.values[ToInt(reverb.on_param_index)] = 0;
        CHECK(ParamInactiveReason(context, reverb.on_param_index).size == 0);
        CHECK(ParamInactiveReason(context, reverb.mix_param_index).size != 0);
        params.values[ToInt(reverb.on_param_index)] = 1;
        CHECK(ParamInactiveReason(context, reverb.mix_param_index).size == 0);
        CHECK(ParamInactiveReason(context, ParamIndex::MasterVolume).size == 0);
    }

    SUBCASE("a macro is inactive until something it controls can be heard") {
        MacroDestinations destinations {};
        CHECK(MacroInactiveReason(context, destinations, 0).size != 0);

        REQUIRE(destinations[0]
                    .Append({
                        .param_index = ParamIndexFromLayerParamIndex(2, LayerParamIndex::Volume),
                        .value = 0.5f,
                    })
                    .HasValue());
        CHECK(MacroInactiveReason(context, destinations, 0).size != 0);

        REQUIRE(destinations[0]
                    .Append({
                        .param_index = ParamIndexFromLayerParamIndex(0, LayerParamIndex::Volume),
                        .value = 0,
                    })
                    .HasValue());
        CHECK(MacroInactiveReason(context, destinations, 0).size != 0);

        destinations[0].items[1].value = -0.5f;
        CHECK(MacroInactiveReason(context, destinations, 0).size == 0);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterParamActivityTests) { REGISTER_TEST(TestParamInactiveReason); }
