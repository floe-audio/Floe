// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "layer_processor.hpp"

#include "base/foundation/foundation.hpp"
#include "base/testing/test_framework.hpp"

#include "shared/descriptors/param_descriptors.hpp"
#include "shared/sample_library/sample_library.hpp"

#include "dsp/audio_processing_context.hpp"
#include "dsp/filters.hpp"
#include "dsp/key_range.hpp"
#include "dsp/midi.hpp"
#include "dsp/peak_meter.hpp"
#include "dsp/synced_timings.hpp"
#include "dsp/volume_fade.hpp"
#include "param.hpp"
#include "voices.hpp"

static void UpdateLoopPointsForVoices(LayerProcessor& layer, VoicePool& voice_pool) {
    for (auto& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller))
        UpdateLoopInfo(v);
}

static void UpdateVolumeEnvelopeOn(LayerProcessor& layer, VoicePool& voice_pool) {
    layer.voice_controller.vol_env_on =
        EffectiveVolumeEnvelopeOn(layer.vol_env_on_param, layer.audio_thread_inst.tag);
    if (layer.voice_controller.vol_env_on)
        for (auto& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller))
            v.vol_env.Gate(false);
    else
        UpdateLoopPointsForVoices(layer, voice_pool);
}

static sample_lib::Region const* SlicesForInstrument(InstrumentUnwrapped const& inst) {
    if (auto p = inst.TryGet<sample_lib::LoadedInstrument const*>()) {
        auto const& i = **p;
        if (i.instrument.category == sample_lib::SamplerCategory::Sliced) return &i.instrument.regions[0];
    }
    return nullptr;
}

static bool ArpIsOnForLayer(LayerProcessor const& layer) {
    return ArpIsOn(layer.arp_state.audio.on, SlicesForInstrument(layer.audio_thread_inst));
}

void RecomputeSharedArpAutoRateShift(Span<LayerProcessor> layers,
                                     ChangedParams const* changed_params,
                                     AudioProcessingContext& context) {
    BoundedArray<Optional<SyncedTimes>, k_num_layers> anchors;
    ASSERT(layers.size <= k_num_layers);
    for (auto const& layer : layers) {
        auto auto_rate_mode = layer.arp_state.audio.auto_rate;
        if (changed_params) {
            if (auto const p =
                    changed_params->IntValue<param_values::ArpAutoRate>(layer.index,
                                                                        LayerParamIndex::ArpAutoRate))
                auto_rate_mode = *p;
        }
        Append(anchors, ArpAutoRateAnchor(SlicesForInstrument(layer.audio_thread_inst), auto_rate_mode));
    }
    context.shared_arp_auto_rate_shift = ComputeSharedArpAutoRateShift(anchors, context.tempo);
}

void RefreshArpAutoRateAfterInstrumentSwap(Span<LayerProcessor> layers, AudioProcessingContext& context) {
    RecomputeSharedArpAutoRateShift(layers, nullptr, context);
    for (auto& layer : layers)
        ArpRefreshAutoRate(layer.arp_state, SlicesForInstrument(layer.audio_thread_inst), context);
}

bool LayerHasAudioActivity(LayerProcessor const& layer) {
    return !layer.peak_meter.Silent() || (ArpIsOnForLayer(layer) && layer.arp_state.audio.any_notes_held);
}

struct VelocityRegion {
    u7 const point_most_intense;
    u7 const point_least_intense;
    int const no_fade_size; // Always fades down from the bottom.
};

constexpr Array<VelocityRegion, 2> k_velo_regions_half {{{127, 20, 20}, {0, 107, 20}}};
constexpr Array<VelocityRegion, 4> k_velo_regions_third {
    {{127, 64, 20}, {64, 127, 0}, {64, 20, 0}, {0, 64, 20}}};

static f32 ProcessVeloRegion(VelocityRegion const& r, u7 velo) {
    auto min = Min(r.point_least_intense, r.point_most_intense);
    auto max = Max(r.point_least_intense, r.point_most_intense);
    if (velo < min || velo > max) return 0;

    if (r.point_most_intense > r.point_least_intense) {
        auto point_fad_end = r.point_most_intense - r.no_fade_size;
        if (velo > point_fad_end) return 1;
        auto new_top = point_fad_end;
        auto new_bot = r.point_least_intense;
        auto map = (f32)(velo - new_bot) / f32(new_top - new_bot);
        return map;
    } else if (r.point_least_intense > r.point_most_intense) {
        auto point_fad_end = r.point_most_intense + r.no_fade_size;
        if (velo < point_fad_end) return 1;
        auto point_at_greatest_intensity = point_fad_end;
        auto point_at_least_intensity = r.point_least_intense;
        auto d = point_at_least_intensity - point_at_greatest_intensity;
        auto inv = (f32)(velo - point_at_greatest_intensity) / (f32)d;
        auto map = 1 - inv;
        return map;
    }

    return 0;
}

static f32 ProcessVeloRegions(Span<VelocityRegion const> regions, Bitset<4> active_regions, u7 velo) {
    f32 sum = 0;
    for (auto [i, r] : Enumerate(regions))
        if (active_regions.Get(i)) sum += ProcessVeloRegion(r, velo);
    return sum;
}

static void SetVelocityMapping(LayerProcessor& layer, param_values::VelocityMappingMode mode) {
    layer.active_velocity_regions.ClearAll();
    switch (mode) {
        case param_values::VelocityMappingMode::None: {
            layer.num_velocity_regions = 1;
            break;
        }
        case param_values::VelocityMappingMode::TopToBottom: {
            layer.num_velocity_regions = 2;
            layer.active_velocity_regions.Set(0);
            break;
        }
        case param_values::VelocityMappingMode::BottomToTop: {
            layer.num_velocity_regions = 2;
            layer.active_velocity_regions.Set(1);
            break;
        }
        case param_values::VelocityMappingMode::TopToMiddle: {
            layer.num_velocity_regions = 3;
            layer.active_velocity_regions.Set(0);
            break;
        }
        case param_values::VelocityMappingMode::MiddleOutwards: {
            layer.num_velocity_regions = 3;
            layer.active_velocity_regions.Set(1);
            layer.active_velocity_regions.Set(2);
            break;
        }
        case param_values::VelocityMappingMode::MiddleToBottom: {
            layer.num_velocity_regions = 3;
            layer.active_velocity_regions.Set(3);
            break;
        }
        case param_values::VelocityMappingMode::Count: PanicIfReached(); break;
    }
}

static f32 VelocityCurveAmp(LayerProcessor& layer, f32 velocity) {
    ASSERT_HOT(velocity >= 0);

    auto const& curve = layer.velocity_curve_map.lookup_table.Consume().data;
    auto const value = curve[(usize)Round(velocity * (curve.size - 1))];

    // Since we're using this as an amplitude, we want to scale by a more pleasing value.
    return value * value;
}

// The legacy master velocity-to-volume and velocity-mapping params are only non-neutral when running DAW
// state from an older version.
static f32 LegacyVelocityParamsAmp(LayerProcessor const& layer, f32 velocity, f32 velocity_to_volume) {
    auto amp = MapFrom01(velocity, 1 - velocity_to_volume, 1);

    if (layer.num_velocity_regions == 2) {
        amp *= ProcessVeloRegions(k_velo_regions_half.Items(), layer.active_velocity_regions, velocity * 127);
    } else if (layer.num_velocity_regions == 3) {
        amp *=
            ProcessVeloRegions(k_velo_regions_third.Items(), layer.active_velocity_regions, velocity * 127);
    }
    return amp;
}

void SetSilent(LayerProcessor& layer, bool silent) { layer.mute_solo_gain = silent ? 0.0f : 1.0f; }

static void
UpdateVoiceLfoTimes(LayerProcessor& layer, VoicePool& voice_pool, AudioProcessingContext const& context) {
    for (auto& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller))
        UpdateLFOTime(v, context.sample_rate);
}

void PrepareToPlay(LayerProcessor& layer, AudioProcessingContext const& context) {
    ResetLayerAudioProcessing(layer);
    layer.peak_meter.PrepareToPlay(context.sample_rate);
}

void LayerApplyState(LayerProcessor& layer, StateSnapshot const& state, StateSource) {
    ASSERT(g_is_logical_main_thread);

    layer.velocity_curve_map.SetNewPoints(state.velocity_curve_points[layer.index]);

    layer.harmony_intervals.AssignBlockwise(state.harmony_intervals[layer.index]);

    ArpApplyState(layer.arp_state, state.arp_steps[layer.index], state.slice_arp_configs[layer.index]);
}

//
// ==========================================================================================================

//
//
//

static param_values::MonophonicMode EffectiveMonophonicMode(LayerProcessor const& layer) {
    // The arp manages its own voice lifecycle, so monophonic modes don't apply.
    if (ArpIsOnForLayer(layer)) return param_values::MonophonicMode::Off;
    return layer.monophonic_mode;
}

struct TriggerVoiceArgs {
    sample_lib::TriggerEvent trigger_event;
    MidiChannelNote note;
    f32 velocity;
    u32 offset;
    Optional<SliceRange> slice {};
};

using SamplerRegion = VoiceStartParams::SamplerParams::Region;
using SamplerRegions = decltype(VoiceStartParams::SamplerParams::voice_sample_params);

struct RegionTrigger {
    sample_lib::TriggerEvent event;
    u7 note;
    u16 velocity_999;
    f32 amp;
    f32 random_01; // Less than 1.
    Optional<s16> legato_interval {}; // Set for a legato note: semitones from the previous note to it.
};

static bool LegatoTriggerMatches(sample_lib::Region::TriggerCriteria const& criteria,
                                 Optional<s16> legato_interval) {
    switch (criteria.legato_trigger) {
        case sample_lib::LegatoTrigger::Always: return true;
        case sample_lib::LegatoTrigger::FirstNote: return !legato_interval;
        case sample_lib::LegatoTrigger::LegatoNote:
            if (!legato_interval) return false;
            return !criteria.legato_interval_range ||
                   criteria.legato_interval_range->Contains(*legato_interval);
        case sample_lib::LegatoTrigger::Count: break;
    }
    PanicIfReached();
}

// In [0, 1): 24 bits is all that an f32 can hold without rounding up to 1.
static f32 NextRandomRegionChoice(u64& seed) { return (f32)(RandomU64(seed) >> 40) * 0x1p-24f; }

static SamplerRegions TriggeredRegions(sample_lib::LoadedInstrument const& inst,
                                       Span<u8 const> round_robin_positions,
                                       RegionTrigger const& trigger) {
    SamplerRegions result {};
    for (auto const region_index : Range(inst.instrument.regions.size)) {
        auto const& region = inst.instrument.regions[region_index];
        auto const& region_trigger = region.trigger;
        if (region_trigger.key_range.Contains(trigger.note) &&
            region_trigger.velocity_range.Contains(trigger.velocity_999) &&
            (!region_trigger.round_robin_index ||
             *region_trigger.round_robin_index ==
                 round_robin_positions[region_trigger.round_robin_sequencing_group]) &&
            region_trigger.random_range.Contains(trigger.random_01) &&
            region_trigger.trigger_event == trigger.event &&
            LegatoTriggerMatches(region_trigger, trigger.legato_interval)) {
            AppendOrDrop(result,
                         SamplerRegion {
                             .region = &region,
                             .audio_data = inst.audio_datas[region_index],
                             .amp = trigger.amp,
                         });
        }
    }
    return result;
}

// If more than 2 regions feather, only 2 of them are cross-faded; any others play at normal volume.
static void ApplyVelocityFeathering(Span<SamplerRegion> regions, u16 velocity_999) {
    SamplerRegion* feather_region_1 = nullptr;
    SamplerRegion* feather_region_2 = nullptr;
    for (auto& r : regions) {
        if (!r.region->trigger.feather_overlapping_velocity_layers) continue;
        if (!feather_region_1)
            feather_region_1 = &r;
        else
            feather_region_2 = &r;
    }
    if (!feather_region_1 || !feather_region_2) return;

    if (feather_region_2->region->trigger.velocity_range.start <
        feather_region_1->region->trigger.velocity_range.start)
        Swap(feather_region_1, feather_region_2);
    auto const overlap_low = feather_region_2->region->trigger.velocity_range.start;
    auto const overlap_high = feather_region_1->region->trigger.velocity_range.end;
    ASSERT(overlap_high > overlap_low);
    auto const overlap_size = overlap_high - overlap_low;
    auto const pos = (velocity_999 - overlap_low) / (f32)overlap_size;
    ASSERT(pos >= 0 && pos <= 1);
    feather_region_1->amp *= QuarterSineFade(1 - pos);
    feather_region_2->amp *= QuarterSineFade(pos);
}

// A region fades in across its overlap with a region that starts below it on the axis, or out across its
// overlap with one that starts above it. Library loading checks that the regions sounding with it only give
// it one such range to fade against.
static f32 FeatherFade(Span<SamplerRegion const> triggered_regions,
                       sample_lib::Region const& region,
                       sample_lib::FeatherAxis axis,
                       u16 value) {
    auto const range = TRY_OPT_OR(sample_lib::FeatherRange(region, axis), return 1.0f);
    ASSERT(range.Contains(value));

    // An overlap of keys is small, so no key in it is given to one region alone.
    auto const pos_in_overlap = [axis, value](int overlap_low, int overlap_high) {
        ASSERT(overlap_high > overlap_low);
        f32 pos = 0;
        switch (axis) {
            case sample_lib::FeatherAxis::Velocity:
                pos = (f32)(value - overlap_low) / (f32)(overlap_high - overlap_low);
                break;
            case sample_lib::FeatherAxis::Key:
                pos = (f32)(value - overlap_low + 1) / (f32)(overlap_high - overlap_low + 1);
                break;
            case sample_lib::FeatherAxis::Count: PanicIfReached();
        }
        ASSERT(pos >= 0 && pos <= 1);
        return pos;
    };

    for (auto const& other : triggered_regions) {
        if (other.region == &region) continue;
        if (other.region->trigger.feather_group != region.trigger.feather_group) continue;
        auto const other_range = TRY_OPT_OR(sample_lib::FeatherRange(*other.region, axis), continue);
        if (other_range.start < range.start)
            return QuarterSineFade(pos_in_overlap(range.start, other_range.end));
        if (other_range.start > range.start)
            return QuarterSineFade(1 - pos_in_overlap(other_range.start, range.end));
    }
    return 1;
}

static void ApplyPerAxisFeathering(Span<SamplerRegion> regions, u7 note, u16 velocity_999) {
    for (auto& r : regions)
        r.amp *= FeatherFade(regions, *r.region, sample_lib::FeatherAxis::Velocity, velocity_999) *
                 FeatherFade(regions, *r.region, sample_lib::FeatherAxis::Key, note);
}

static VoiceStartParams::LfoStartState InitialLfoState(LayerProcessor& layer, VoicePool& voice_pool) {
    switch (layer.lfo_restart_mode) {
        case param_values::LfoRestartMode::Retrigger: break;
        case param_values::LfoRestartMode::Free: {
            for (auto const& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller)) {
                return {
                    .phase = v.lfo.phase,
                    .random_state = v.lfo.random_state, // already non-zero
                    .prev_random = v.lfo.prev_random,
                    .next_random = v.lfo.next_random,
                };
            }
            break;
        }
        case param_values::LfoRestartMode::Count: PanicIfReached(); break;
    }
    return {};
}

// A legato note is one played while another of the layer's keys is still down. Keys that are only sounding
// because of the sustain pedal don't count.
static bool
OtherLayerKeyIsHeld(MidiNoteState const& note_state, u7 key, u7 key_range_low, u7 key_range_high) {
    Bitset<128> held {};
    for (auto const& channel_keys : note_state.keys_held)
        held |= channel_keys;
    held.Clear(key);
    for (auto const other_key : Range<usize>(key_range_low, (usize)key_range_high + 1))
        if (held.Get(other_key)) return true;
    return false;
}

// Only the legato monophonic mode tells legato notes from first notes.
static Optional<s16>
LegatoInterval(param_values::MonophonicMode mode, bool other_layer_key_is_held, u7 key, u7 previous_key) {
    switch (mode) {
        case param_values::MonophonicMode::Off:
        case param_values::MonophonicMode::Retrigger:
        case param_values::MonophonicMode::Latch: return k_nullopt;
        case param_values::MonophonicMode::Legato:
            if (!other_layer_key_is_held) return k_nullopt;
            return (s16)((s16)key - (s16)previous_key);
        case param_values::MonophonicMode::Count: break;
    }
    PanicIfReached();
}

// A recorded transition knows how long its crossfade should be; the layer's time covers everything else. The
// shortest stated time is used because fading for longer than a transition was made for would smear it.
static f32 LegatoCrossfadeMs(f32 layer_time_ms, Span<SamplerRegion const> starting_regions) {
    Optional<u16> shortest_region_ms {};
    for (auto const& r : starting_regions)
        if (auto const ms = r.region->trigger.legato_crossfade_ms)
            if (!shortest_region_ms || *ms < *shortest_region_ms) shortest_region_ms = ms;
    return shortest_region_ms ? (f32)*shortest_region_ms : layer_time_ms;
}

static void EndVoicesForRetrigger(LayerProcessor& layer, VoicePool& voice_pool, f32 sample_rate) {
    for (auto& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller))
        if (!layer.voice_controller.vol_env_on)
            v.volume_fade.SetAsFadeOutIfNotAlready(sample_rate, 5);
        else
            EndVoice(v);
}

// Returns whether the note-on should start a voice.
static bool HandleMonophonicNoteOn(LayerProcessor& layer,
                                   VoicePool& voice_pool,
                                   AudioProcessingContext const& context,
                                   Optional<f32> legato_crossfade_ms) {
    switch (EffectiveMonophonicMode(layer)) {
        case param_values::MonophonicMode::Off: return true;

        case param_values::MonophonicMode::Retrigger:
            EndVoicesForRetrigger(layer, voice_pool, context.sample_rate);
            return true;

        case param_values::MonophonicMode::Legato:
            if (legato_crossfade_ms)
                CrossfadeOutVoicesForLegato(voice_pool,
                                            layer.voice_controller,
                                            context.sample_rate,
                                            *legato_crossfade_ms);
            else
                EndVoicesForRetrigger(layer, voice_pool, context.sample_rate);
            return true;

        case param_values::MonophonicMode::Latch:
            if (layer.monophonic_latch) return false;
            layer.monophonic_latch = true;
            return true;

        case param_values::MonophonicMode::Count: break;
    }
    return true;
}

static void TriggerVoicesIfNeeded(LayerProcessor& layer,
                                  AudioProcessingContext const& context,
                                  VoicePool& voice_pool,
                                  TriggerVoiceArgs const& args) {
    ZoneScoped;
    if (layer.audio_thread_inst.tag == InstrumentType::None) return;

    auto const key_range_low = layer.voice_controller.key_range_low;
    auto const key_range_high = Max(layer.voice_controller.key_range_high, key_range_low);

    if (args.note.note < key_range_low || args.note.note > key_range_high) return;

    ASSERT_HOT(args.velocity >= 0 && args.velocity <= 1);
    auto const velocity_999 = (u16)RoundPositiveFloat(args.velocity * 999);

    auto const note_for_samples = ({
        auto const n = args.note.note + layer.midi_transpose;
        if (n < 0 || n > 127) return;
        (u7) n;
    });

    auto const legato_interval = ({
        Optional<s16> interval {};
        if (args.trigger_event == sample_lib::TriggerEvent::NoteOn)
            interval = LegatoInterval(
                EffectiveMonophonicMode(layer),
                OtherLayerKeyIsHeld(context.midi_note_state, args.note.note, key_range_low, key_range_high),
                args.note.note,
                layer.most_recent_note_on_key);
        interval;
    });

    auto const velocity_amp = ({
        auto amp = VelocityCurveAmp(layer, args.velocity);
        switch (layer.audio_thread_inst.tag) {
            case InstrumentType::Sampler:
                amp *=
                    LegacyVelocityParamsAmp(layer, args.velocity, layer.shared_params.velocity_to_volume_01);
                break;
            // The legacy velocity params have never applied to waveforms.
            case InstrumentType::WaveformSynth: break;
            case InstrumentType::None: PanicIfReached(); break;
        }
        amp;
    });

    auto const key_range_fade_amp =
        KeyRangeFadeInAmp(args.note.note, key_range_low, layer.voice_controller.key_range_low_fade) *
        KeyRangeFadeOutAmp(args.note.note, key_range_high, layer.voice_controller.key_range_high_fade);

    auto const amp = velocity_amp * key_range_fade_amp;

    auto const sound_params = ({
        VoiceStartParams::Params params {VoiceStartParams::SamplerParams {}};
        switch (layer.audio_thread_inst.tag) {
            case InstrumentType::Sampler: {
                auto const& inst = *layer.audio_thread_inst.Get<sample_lib::LoadedInstrument const*>();
                auto const& rr_groups =
                    inst.instrument.round_robin_sequence_groups[ToInt(args.trigger_event)];
                auto& rr_pos = layer.rr_pos[ToInt(args.trigger_event)];

                for (auto [group_index, group] : Enumerate(rr_groups))
                    if (rr_pos[group_index] > group.max_rr_pos) rr_pos[group_index] = 0;

                RegionTrigger region_trigger {
                    .event = args.trigger_event,
                    .note = note_for_samples,
                    .velocity_999 = velocity_999,
                    .amp = amp,
                    .random_01 = NextRandomRegionChoice(layer.random_region_seed),
                    .legato_interval = legato_interval,
                };
                auto regions = TriggeredRegions(inst, rr_pos, region_trigger);

                // A legato note that the instrument has no sample for plays as a first note.
                if (!regions.size && legato_interval && inst.instrument.uses_legato_triggers) {
                    region_trigger.legato_interval = k_nullopt;
                    regions = TriggeredRegions(inst, rr_pos, region_trigger);
                }

                for (auto const group_index : Range(rr_groups.size))
                    ++rr_pos[group_index];

                if (!regions.size) return;

                switch (inst.instrument.feather_algorithm) {
                    case sample_lib::FeatherAlgorithm::VelocityPair:
                        ApplyVelocityFeathering(regions, velocity_999);
                        break;
                    case sample_lib::FeatherAlgorithm::PerAxis:
                        ApplyPerAxisFeathering(regions, note_for_samples, velocity_999);
                        break;
                    case sample_lib::FeatherAlgorithm::Count: PanicIfReached(); break;
                }

                VoiceStartParams::SamplerParams sampler {
                    .initial_timbre_param_value_01 = layer.shared_params.timbre_value_01,
                    .initial_timbre_2_param_value_01 = layer.shared_params.timbre_2_value_01,
                    .voice_sample_params = regions,
                };
                if (args.slice) {
                    sampler.slice_start_frame = args.slice->start_frame;
                    sampler.slice_end_frame = args.slice->end_frame;
                }
                params = sampler;
                break;
            }
            case InstrumentType::WaveformSynth: {
                if (args.trigger_event != sample_lib::TriggerEvent::NoteOn) {
                    // Backwards compatibility only, this has no other purpose: waveforms have no release
                    // sounds, but older versions still started a silent voice here, which drew 3 times from
                    // the master seed. Removing these draws would shift every later random value.
                    for (auto _ : Range(3))
                        RandomU64(*voice_pool.master_random_seed);
                    return;
                }
                params = VoiceStartParams::WaveformParams {
                    .type = layer.audio_thread_inst.Get<WaveformType>(),
                    .amp = amp,
                };
                break;
            }
            case InstrumentType::None: PanicIfReached(); break;
        }
        params;
    });

    auto const lfo_start_state = InitialLfoState(layer, voice_pool);

    if (args.trigger_event == sample_lib::TriggerEvent::NoteOn) {
        auto const legato_crossfade_ms = ({
            Optional<f32> ms {};
            if (legato_interval) {
                Span<SamplerRegion const> starting_regions {};
                if (auto const sampler = sound_params.TryGet<VoiceStartParams::SamplerParams>())
                    starting_regions = sampler->voice_sample_params;
                ms = LegatoCrossfadeMs(layer.legato_time_ms, starting_regions);
            }
            ms;
        });
        if (!HandleMonophonicNoteOn(layer, voice_pool, context, legato_crossfade_ms)) return;
        layer.most_recent_note_on_key = args.note.note;
    }

    if (auto const inst = layer.audio_thread_inst.TryGet<sample_lib::LoadedInstrument const*>();
        inst && (*inst)->instrument.uses_choke_groups)
        ChokeVoices(voice_pool,
                    layer.voice_controller,
                    sound_params.Get<VoiceStartParams::SamplerParams>().voice_sample_params,
                    context.sample_rate);

    auto const one_shot = sample_lib::IsOneShotTriggerEvent(args.trigger_event);
    StartVoice(voice_pool,
               layer.voice_controller,
               {
                   .initial_pitch = layer.voice_controller.tune_semitones,
                   .midi_key_trigger = args.note,
                   .note_num = note_for_samples,
                   .note_vel = args.velocity,
                   .note_volume_amp = amp,
                   .lfo_start_state = lfo_start_state,
                   .num_frames_before_starting = args.offset,
                   .params = sound_params,
                   .disable_vol_env = one_shot,
                   .track_expression = !one_shot,
               },
               context);
}

static bool NoNotesHeld(AudioProcessingContext const& context) {
    for (auto const chan : Range<u8>(16)) {
        auto const held_or_sustained = context.midi_note_state.NotesHeldIncludingSustained((u4)chan);
        if (held_or_sustained.AnyValuesSet()) return false;
    }
    return true;
}

static bool
ShouldEndNote(LayerProcessor& layer, AudioProcessingContext const& context, MidiChannelNote note) {
    // Don't end notes when we're in latch mode.
    if (layer.monophonic_latch) return false;

    // When the sustain pedal is held, don't end notes.
    if (context.midi_note_state.sustain_pedal_on.Get(note.channel)) return false;

    // If there's no volume envelope, voices play out fully.
    if (!layer.voice_controller.vol_env_on) return false;

    // Don't end a note that's actually still held down somehow.
    if (context.midi_note_state.keys_held[note.channel].Get(note.note)) return false;

    // End the note.
    return true;
}

static void LayerHandleNoteOff(LayerProcessor& layer,
                               AudioProcessingContext const& context,
                               VoicePool& voice_pool,
                               MidiChannelNote note,
                               f32 velocity,
                               NoteEvent::ReleaseTriggers release_triggers) {
    if (layer.monophonic_latch && NoNotesHeld(context)) {
        for (auto& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller))
            EndVoice(v);
        layer.monophonic_latch = {};
    }

    // Even if the voice keeps sounding (sustain pedal, no volume envelope), key lift ends its per-note
    // expression tracking.
    for (auto& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller))
        if (v.midi_key_trigger == note) v.track_expression = false;

    if (ShouldEndNote(layer, context, note)) NoteOff(voice_pool, layer.voice_controller, note);

    if (release_triggers.note_off_regions)
        TriggerVoicesIfNeeded(layer,
                              context,
                              voice_pool,
                              {
                                  .trigger_event = sample_lib::TriggerEvent::NoteOff,
                                  .note = note,
                                  .velocity = velocity,
                                  .offset = 0,
                              });
    // In legato mode a note that was left for another one has already stopped sounding, so lifting its key
    // isn't the end of a note.
    auto const left_by_legato = EffectiveMonophonicMode(layer) == param_values::MonophonicMode::Legato &&
                                note.note != layer.most_recent_note_on_key;

    if (release_triggers.note_end_regions && !left_by_legato)
        TriggerVoicesIfNeeded(layer,
                              context,
                              voice_pool,
                              {
                                  .trigger_event = sample_lib::TriggerEvent::NoteEnd,
                                  .note = note,
                                  .velocity = release_triggers.note_end_velocity,
                                  .offset = 0,
                              });
}

static void HandleArpCommands(LayerProcessor& layer,
                              AudioProcessingContext const& context,
                              VoicePool& voice_pool,
                              ArpNoteCommands const& commands,
                              bool trigger_release_samples) {
    for (auto const& cmd : commands) {
        switch (cmd.type) {
            case NoteEvent::Type::On: {
                TriggerVoicesIfNeeded(layer,
                                      context,
                                      voice_pool,
                                      {
                                          .trigger_event = sample_lib::TriggerEvent::NoteOn,
                                          .note = cmd.note,
                                          .velocity = cmd.velocity,
                                          .offset = cmd.offset,
                                          .slice = cmd.slice,
                                      });
                break;
            }
            case NoteEvent::Type::Off: {
                NoteOff(voice_pool, layer.voice_controller, cmd.note);

                // Trigger release samples as if the user had released the key; the step's voice ends
                // regardless of the sustain pedal, so note-end fires too. Skipped in sliced mode, where the
                // arp steps through one region's slices rather than playing notes.
                if (trigger_release_samples && !SlicesForInstrument(layer.audio_thread_inst))
                    for (auto const trigger_event : Array<sample_lib::TriggerEvent, 2> {
                             sample_lib::TriggerEvent::NoteOff,
                             sample_lib::TriggerEvent::NoteEnd,
                         })
                        TriggerVoicesIfNeeded(layer,
                                              context,
                                              voice_pool,
                                              {
                                                  .trigger_event = trigger_event,
                                                  .note = cmd.note,
                                                  .velocity = cmd.velocity,
                                                  .offset = cmd.offset,
                                              });
                break;
            }
        }
    }
}

void ProcessLayersPreVoices(Span<LayerProcessor> layers,
                            AudioProcessingContext const& context,
                            VoicePool& voice_pool,
                            u32 num_frames) {
    // Harmony intervals are not a parameter - always sync from the AtomicBitset to the voice controller.
    for (auto& layer : layers)
        layer.voice_controller.granular.harmony_intervals = layer.harmony_intervals.GetBlockwise();

    // Arpeggiators. Every arp step and the voices it starts draw from the master random seed, so all layers
    // advance one frame at a time together: draws then happen in timeline order whatever the block size.
    {
        ASSERT(voice_pool.master_random_seed);
        ASSERT(layers.size <= k_num_layers);

        Array<ArpBlock, k_num_layers> blocks;
        bool any_active = false;
        for (auto [layer_index, layer] : Enumerate(layers)) {
            ArpBeginBlock(layer.arp_state,
                          context,
                          SlicesForInstrument(layer.audio_thread_inst),
                          blocks[layer_index]);
            any_active |= blocks[layer_index].active;
        }
        if (!any_active) return;

        ArpNoteCommands commands;
        for (auto const frame_index : Range(num_frames)) {
            for (auto [layer_index, layer] : Enumerate(layers)) {
                Clear(commands);
                ArpProcessFrame(layer.arp_state,
                                blocks[layer_index],
                                context,
                                *voice_pool.master_random_seed,
                                frame_index,
                                commands);
                HandleArpCommands(layer, context, voice_pool, commands, true);
            }
        }
    }
}

bool SwapToDesiredInstrument(LayerProcessor& layer,
                             VoicePool& voice_pool,
                             AudioProcessingContext const& context) {
    ZoneScoped;
    auto const desired_inst_value = layer.desired_inst.Peek();
    auto const desired_inst = LayerProcessor::DesiredInst::Decode(desired_inst_value);
    if (!desired_inst) return false;

    DEFER { layer.desired_inst.MarkConsumed(desired_inst_value); };

    if (*desired_inst == layer.audio_thread_inst) return false;

    auto const old_inst = layer.audio_thread_inst;

    for (auto& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller))
        EndVoiceInstantly(v);

    layer.peak_meter.Zero();
    voice_pool.last_activated_audio_data_hash[layer.index].Store(0, StoreMemoryOrder::Relaxed);

    layer.audio_thread_inst = *desired_inst;
    layer.voice_controller.vol_env_on =
        EffectiveVolumeEnvelopeOn(layer.vol_env_on_param, layer.audio_thread_inst.tag);

    {
        ArpNoteCommands commands;
        ArpHandleInstrumentChange(layer.arp_state,
                                  {
                                      .old_sliced_region = SlicesForInstrument(old_inst),
                                      .new_sliced_region = SlicesForInstrument(layer.audio_thread_inst),
                                      .context = context,
                                  },
                                  commands);
        // Teardown on an instrument swap: voices were already ended and the instrument replaced, so don't
        // fire release samples (they'd spawn voices on the new instrument for the old one's notes).
        HandleArpCommands(layer, context, voice_pool, commands, false);
    }

    return true;
}

struct EnvelopeChangeArgs {
    ChangedParams const& changed_params;
    u8 layer_index;
    f32 sample_rate;
    LayerParamIndex attack;
    LayerParamIndex decay;
    LayerParamIndex sustain;
    LayerParamIndex release;
};

static void ApplyEnvelopeChanges(adsr::Params& envelope, EnvelopeChangeArgs const& args) {
    auto const ms_to_samples = [&](f32 ms) { return Max(0.2f, ms) / 1000.0f * args.sample_rate; };
    if (auto const p = args.changed_params.ProjectedValue(args.layer_index, args.attack))
        envelope.SetAttackSamples(ms_to_samples(*p), 2.0f);
    if (auto const p = args.changed_params.ProjectedValue(args.layer_index, args.decay))
        envelope.SetDecaySamples(ms_to_samples(*p), 0.1f);
    if (auto const p = args.changed_params.ProjectedValue(args.layer_index, args.sustain))
        envelope.SetSustainAmp(*p);
    if (auto const p = args.changed_params.ProjectedValue(args.layer_index, args.release))
        envelope.SetReleaseSamples(ms_to_samples(*p), 0.1f);
}

static sv_filter::Type SvFilterType(param_values::LayerFilterType type) {
    switch (type) {
        case param_values::LayerFilterType::Lowpass: return sv_filter::Type::Lowpass;
        case param_values::LayerFilterType::Highpass: return sv_filter::Type::Highpass;
        case param_values::LayerFilterType::Bandpass: return sv_filter::Type::UnitGainBandpass;
        case param_values::LayerFilterType::BandpassResonant: return sv_filter::Type::Bandpass;
        case param_values::LayerFilterType::BandShelving: return sv_filter::Type::BandShelving;
        case param_values::LayerFilterType::Notch: return sv_filter::Type::Notch;
        case param_values::LayerFilterType::Peak: return sv_filter::Type::Peak;
        case param_values::LayerFilterType::Count: break;
    }
    PanicIfReached();
    return {};
}

static bool PitchwheelMovedForLayerVoice(LayerProcessor const& layer,
                                         VoicePool& voice_pool,
                                         AudioProcessingContext const& context,
                                         Bitset<16> pitchwheel_changed) {
    if (!pitchwheel_changed.AnyValuesSet()) return false;
    for (auto const& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller)) {
        auto const channel = v.midi_key_trigger.channel;
        if (pitchwheel_changed.Get(channel)) return true;
        if (auto const master = context.mpe.MasterChannelForMember(channel);
            master && pitchwheel_changed.Get(*master))
            return true;
    }
    return false;
}

static f32 LfoRateHz(LayerProcessor const& layer, f64 tempo) {
    if (!layer.lfo_is_synced) return layer.lfo_unsynced_hz;
    auto const synced_time = SyncedTimesFromParam(layer.lfo_synced_time);
    return (f32)(1.0 / (SyncedTimeToMs(tempo, synced_time) / 1000.0));
}

static void HandleNoteEvents(LayerProcessor& layer,
                             AudioProcessingContext const& context,
                             VoicePool& voice_pool,
                             Span<NoteEvent const> note_events) {
    for (auto const& note : note_events) {
        if (note.exclusively_for_layer != -1 && note.exclusively_for_layer != layer.index) continue;
        switch (note.type) {
            case NoteEvent::Type::On: {
                TriggerVoicesIfNeeded(layer,
                                      context,
                                      voice_pool,
                                      {
                                          .trigger_event = sample_lib::TriggerEvent::NoteOn,
                                          .note = note.note,
                                          .velocity = note.velocity,
                                          .offset = note.offset,
                                      });
                break;
            }
            case NoteEvent::Type::Off: {
                LayerHandleNoteOff(layer,
                                   context,
                                   voice_pool,
                                   note.note,
                                   note.velocity,
                                   note.release_triggers);
                break;
            }
        }
    }
}

void ProcessLayerChanges(LayerProcessor& layer,
                         AudioProcessingContext const& context,
                         VoicePool& voice_pool,
                         ProcessBlockChanges const& changes) {
    auto const& changed = changes.changed_params;
    auto const layer_index = layer.index;
    auto& controller = layer.voice_controller;

    // Main controls
    // =======================================================================================================
    if (auto const p =
            changed.IntValue<param_values::VelocityMappingMode>(layer_index,
                                                                LayerParamIndex::LegacyVelocityMapping))
        SetVelocityMapping(layer, *p);

    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::Volume)) layer.gain = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::Pan)) controller.pan_pos = *p;

    // Map bidirectional [-1, +1] to width [0, 2] for the widen algorithm.
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::StereoWidth))
        controller.stereo_width = *p + 1.0f;

    {
        bool pitch_changed = false;
        if (auto const p = changed.IntValueLegacyAware<int>(layer_index, LayerParamIndex::TuneSemitone)) {
            layer.tune_semitone = (f32)*p;
            pitch_changed = true;
        }
        if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::TuneCents)) {
            layer.tune_cents = *p;
            pitch_changed = true;
        }
        if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::PitchBendRange)) {
            controller.pitch_bend_range_semitones = *p;
            pitch_changed = true;
        }

        if (pitch_changed ||
            PitchwheelMovedForLayerVoice(layer, voice_pool, context, changes.pitchwheel_changed)) {
            controller.tune_semitones = layer.tune_semitone + (layer.tune_cents / 100.0f);
            for (auto& v : voice_pool.EnumerateActiveLayerVoices(controller))
                UpdateVoicePitch(v, context);
        }
    }

    // Volume envelope
    // =======================================================================================================
    if (auto const p = changed.BoolValue(layer_index, LayerParamIndex::VolEnvOn)) {
        layer.vol_env_on_param = *p;
        UpdateVolumeEnvelopeOn(layer, voice_pool);
    }
    ApplyEnvelopeChanges(controller.vol_env,
                         {
                             .changed_params = changed,
                             .layer_index = layer_index,
                             .sample_rate = context.sample_rate,
                             .attack = LayerParamIndex::VolumeAttack,
                             .decay = LayerParamIndex::VolumeDecay,
                             .sustain = LayerParamIndex::VolumeSustain,
                             .release = LayerParamIndex::VolumeRelease,
                         });

    // Filter
    // =======================================================================================================
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::FilterEnvAmount))
        controller.fil_env_amount = *p;
    ApplyEnvelopeChanges(controller.fil_env,
                         {
                             .changed_params = changed,
                             .layer_index = layer_index,
                             .sample_rate = context.sample_rate,
                             .attack = LayerParamIndex::FilterAttack,
                             .decay = LayerParamIndex::FilterDecay,
                             .sustain = LayerParamIndex::FilterSustain,
                             .release = LayerParamIndex::FilterRelease,
                         });
    if (auto const p = changed.ProjectedValueLegacyAware(layer_index, LayerParamIndex::FilterCutoff))
        controller.sv_filter_cutoff_linear = sv_filter::HzToLinear(*p);
    if (auto const p = changed.LinearValueLegacyAware(layer_index, LayerParamIndex::FilterResonance))
        controller.sv_filter_resonance = sv_filter::SkewResonance(*p);
    if (auto const p = changed.BoolValue(layer_index, LayerParamIndex::FilterOn)) controller.filter_on = *p;
    if (auto const p =
            changed.IntValueLegacyAware<param_values::LayerFilterType>(layer_index,
                                                                       LayerParamIndex::FilterType))
        controller.filter_type = SvFilterType(*p);

    // Resonator
    // =======================================================================================================
    if (auto const p = changed.BoolValue(layer_index, LayerParamIndex::ResonatorOn))
        controller.resonator.on = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::ResonatorMix))
        controller.resonator.mix_01 = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::ResonatorFocus))
        controller.resonator.focus_01 = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::ResonatorHarmonics))
        controller.resonator.harmonics_01 = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::ResonatorDetune))
        controller.resonator.detune_01 = *p;
    if (auto const p = changed.IntValue<int>(layer_index, LayerParamIndex::ResonatorInterval))
        controller.resonator_interval_semitones = (f32)*p;

    // Midi
    // =======================================================================================================
    if (auto const p = changed.IntValue<int>(layer_index, LayerParamIndex::MidiTranspose))
        layer.midi_transpose = *p;
    if (auto const p = changed.BoolValue(layer_index, LayerParamIndex::Keytrack))
        controller.no_key_tracking = !*p;

    {
        bool mpe_routing_changed = false;
        if (auto const p =
                changed.IntValue<param_values::MpeDestination>(layer_index,
                                                               LayerParamIndex::MpePressDestination)) {
            controller.mpe.press_dest = *p;
            mpe_routing_changed = true;
        }
        if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::MpePressAmount)) {
            controller.mpe.press_amount = *p;
            mpe_routing_changed = true;
        }
        if (auto const p =
                changed.IntValue<param_values::MpeDestination>(layer_index,
                                                               LayerParamIndex::MpeSlideDestination)) {
            controller.mpe.slide_dest = *p;
            mpe_routing_changed = true;
        }
        if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::MpeSlideAmount)) {
            controller.mpe.slide_amount = *p;
            mpe_routing_changed = true;
        }

        // The Timbre destination is applied via each voice's crossfade rather than in the render loop, so
        // refresh it when the routing changes.
        if (mpe_routing_changed)
            for (auto& v : voice_pool.EnumerateActiveLayerVoices(controller))
                UpdateXfade(
                    v,
                    {
                        .timbre_01 = ExpressionAdjustedTimbre01(layer.shared_params.timbre_value_01, v),
                        .timbre_2_01 = layer.shared_params.timbre_2_value_01,
                    },
                    false);
    }

    // LFO
    // =======================================================================================================
    if (auto const p =
            changed.IntValueLegacyAware<param_values::LfoShape>(layer_index, LayerParamIndex::LfoShape)) {
        controller.lfo.shape = *p;
        for (auto& v : voice_pool.EnumerateActiveLayerVoices(controller))
            UpdateLFOWaveform(v);
    }
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::LfoAmount))
        controller.lfo.amount = *p;
    if (auto const p =
            changed.IntValueLegacyAware<param_values::LfoDestination>(layer_index,
                                                                      LayerParamIndex::LfoDestination))
        controller.lfo.dest = *p;
    if (auto const p = changed.BoolValue(layer_index, LayerParamIndex::LfoOn)) controller.lfo.on = *p;
    if (auto const p =
            changed.IntValue<param_values::VariationMode>(layer_index, LayerParamIndex::LfoVariationMode))
        controller.lfo.variation_mode = *p;
    if (auto const p = changed.IntValue<int>(layer_index, LayerParamIndex::LfoSeed))
        controller.lfo.seed = (u8)*p;

    {
        bool lfo_rate_changed = changes.tempo_changed;
        if (auto const p = changed.IntValueLegacyAware<param_values::LfoSyncedRate>(
                layer_index,
                LayerParamIndex::LfoRateTempoSynced)) {
            layer.lfo_synced_time = *p;
            lfo_rate_changed = true;
        }
        if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::LfoRateHz)) {
            layer.lfo_unsynced_hz = *p;
            lfo_rate_changed = true;
        }
        if (auto const p = changed.BoolValue(layer_index, LayerParamIndex::LfoSyncSwitch)) {
            layer.lfo_is_synced = *p;
            lfo_rate_changed = true;
        }
        if (lfo_rate_changed) {
            controller.lfo.time_hz = LfoRateHz(layer, context.tempo);
            UpdateVoiceLfoTimes(layer, voice_pool, context);
        }
    }

    if (auto const p =
            changed.IntValue<param_values::LfoRestartMode>(layer_index, LayerParamIndex::LfoRestart))
        layer.lfo_restart_mode = *p;

    // Voicing
    // =======================================================================================================
    if (auto const p =
            changed.IntValueLegacyAware<param_values::MonophonicMode>(layer_index,
                                                                      LayerParamIndex::MonophonicMode)) {
        layer.monophonic_mode = *p;
        if (*p != param_values::MonophonicMode::Latch) layer.monophonic_latch = false;
    }

    if (auto const p = changed.IntValue<u16>(layer_index, LayerParamIndex::LegatoTime))
        layer.legato_time_ms = (f32)*p;

    if (auto const p = changed.IntValue<u7>(layer_index, LayerParamIndex::KeyRangeLow))
        controller.key_range_low = *p;
    if (auto const p = changed.IntValue<u7>(layer_index, LayerParamIndex::KeyRangeHigh))
        controller.key_range_high = *p;
    if (auto const p = changed.IntValue<u7>(layer_index, LayerParamIndex::KeyRangeLowFade))
        controller.key_range_low_fade = *p;
    if (auto const p = changed.IntValue<u7>(layer_index, LayerParamIndex::KeyRangeHighFade))
        controller.key_range_high_fade = *p;

    // Loop
    // =======================================================================================================
    {
        bool loop_changed = false;
        if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::LoopStart)) {
            controller.loop.start = *p;
            loop_changed = true;
        }
        if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::LoopEnd)) {
            controller.loop.end = *p;
            loop_changed = true;
        }
        if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::LoopCrossfade)) {
            controller.loop.crossfade_size = *p;
            loop_changed = true;
        }
        if (auto const p = changed.BoolValue(layer_index, LayerParamIndex::Reverse)) {
            controller.reverse = *p;
            loop_changed = true;
        }
        if (auto const p = changed.IntValue<param_values::LoopMode>(layer_index, LayerParamIndex::LoopMode)) {
            controller.loop_mode = *p;
            loop_changed = true;
        }
        if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::SampleOffset))
            controller.sample_offset_01 = *p;

        if (loop_changed) UpdateLoopPointsForVoices(layer, voice_pool);
    }

    // Playback / Granular
    // =======================================================================================================
    if (auto const p = changed.IntValue<param_values::PlayMode>(layer_index, LayerParamIndex::PlayMode))
        controller.play_mode = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::GranularSpeed))
        controller.granular.speed = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::GranularPosition))
        controller.granular.position = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::GranularDensity))
        controller.granular.density = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::GranularLength))
        controller.granular.length_ms = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::GranularSpread))
        controller.granular.spread = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::GranularSmoothing))
        controller.granular.smoothing = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::GranularRandomPan))
        controller.granular.random_pan = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::GranularRandomDetune))
        controller.granular.random_detune = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::GranularRandomDirection))
        controller.granular.random_direction = *p;
    if (auto const p = changed.ProjectedValue(layer_index, LayerParamIndex::GranularHarmony))
        controller.granular.harmony = *p;
    if (auto const p = changed.IntValue<param_values::VariationMode>(layer_index,
                                                                     LayerParamIndex::GranularVariationMode))
        controller.granular.variation_mode = *p;
    if (auto const p = changed.IntValue<int>(layer_index, LayerParamIndex::GranularSeed))
        controller.granular.seed = (u8)*p;
    if (auto const p = changed.BoolValue(layer_index, LayerParamIndex::GranularShareGrains))
        controller.granular.share_grains = *p;

    // EQ
    // =======================================================================================================
    if (auto const p = changed.BoolValue(layer_index, LayerParamIndex::EqOn)) layer.eq_bands.SetOn(*p);

    struct EqBandParams {
        LayerParamIndex freq;
        LayerParamIndex reso;
        LayerParamIndex gain;
        LayerParamIndex type;
    };
    constexpr Array<EqBandParams, k_num_eq_bands> k_eq_band_params {{
        {LayerParamIndex::EqFreq1,
         LayerParamIndex::EqResonance1,
         LayerParamIndex::EqGain1,
         LayerParamIndex::EqType1},
        {LayerParamIndex::EqFreq2,
         LayerParamIndex::EqResonance2,
         LayerParamIndex::EqGain2,
         LayerParamIndex::EqType2},
        {LayerParamIndex::EqFreq3,
         LayerParamIndex::EqResonance3,
         LayerParamIndex::EqGain3,
         LayerParamIndex::EqType3},
    }};
    for (auto const eq_band_index : Range(k_num_eq_bands)) {
        auto const& params = k_eq_band_params[eq_band_index];
        layer.eq_bands.OnParamChange(
            eq_band_index,
            {
                .freq_hz = changed.ProjectedValueLegacyAware(layer_index, params.freq),
                .resonance_linear = changed.LinearValueLegacyAware(layer_index, params.reso),
                .gain_db = changed.ProjectedValue(layer_index, params.gain),
                .new_type = changed.IntValueLegacyAware<param_values::EqType>(layer_index, params.type),
            },
            context.sample_rate);
    }

    // Arpeggiator and notes
    // =======================================================================================================
    ArpNoteCommands arp_commands;
    auto const arp_note_handling =
        ArpOnBlockChanges(layer.arp_state,
                          {
                              .changed_params = changed,
                              .layer_index = layer_index,
                              .sliced_region = SlicesForInstrument(layer.audio_thread_inst),
                              .context = context,
                              .tempo_changed = changes.tempo_changed,
                              .note_events = changes.note_events,
                          },
                          arp_commands);
    HandleArpCommands(layer, context, voice_pool, arp_commands, true);

    switch (arp_note_handling) {
        case ArpNoteHandling::LayerHandlesNotes:
            HandleNoteEvents(layer, context, voice_pool, changes.note_events);
            break;
        case ArpNoteHandling::ArpHandlesNotes: break;
    }
}

// Resetting also returns the instrument-change fade to full volume.
static bool
OnInstChangeFadeSilent(LayerProcessor& layer, VoicePool& voice_pool, AudioProcessingContext const& context) {
    auto const swapped = SwapToDesiredInstrument(layer, voice_pool, context);
    ResetLayerAudioProcessing(layer);
    return swapped;
}

LayerProcessResult ProcessLayer(LayerProcessor& layer,
                                AudioProcessingContext const& context,
                                VoicePool& voice_pool,
                                ProcessLayerArgs const& args) {
    ZoneScoped;
    ZoneValue(layer.index);
    ASSERT_HOT(args.scratch_buffer.size >= args.num_frames);

    LayerProcessResult result {};

    for (auto& voice : voice_pool.voices) {
        if (voice.produced_audio_this_block && voice.controller == &layer.voice_controller) {
            if (!result.output) {
                // We can use the first voice's buffer as the output buffer.
                result.output = Span<f32x2>(voice.buffer.data, args.num_frames);
            } else {
                // Otherwise we combine the voice buffers.
                auto& out = *result.output;
                for (auto const frame_index : Range(args.num_frames))
                    out[frame_index] += voice.buffer[frame_index];
            }
        }
    }

    // NOTE: we want to trigger a fade out regardless of whether or not this layer is actually processing
    // audio at the moment because we want the swapping of instruments to be in sync with any other layers
    if (args.instrument_may_have_changed)
        layer.inst_change_fade.SetAsFadeOutIfNotAlready(context.sample_rate, 100);

    // With no voices sounding, feed the EQ silence until its resonant ring-out has decayed, rather than
    // truncating it into a pop.
    if (!result.output && layer.audio_thread_inst.tag != InstrumentType::None && !layer.eq_bands.IsSilent()) {
        auto const silence = args.scratch_buffer.SubSpan(0, args.num_frames);
        Fill(silence, 0.0f);
        result.output = silence;
    }

    if (!result.output || layer.audio_thread_inst.tag == InstrumentType::None) {
        if (layer.inst_change_fade.JumpMultipleSteps(args.num_frames) == VolumeFade::State::Silent)
            result.instrument_swapped = OnInstChangeFadeSilent(layer, voice_pool, context);

        layer.peak_meter.Zero();
        return result;
    }

    layer.eq_spectrum_taps.pre.Write(*result.output, context.sample_rate);
    auto post_eq_writer = layer.eq_spectrum_taps.post.BeginBlock(args.num_frames, context.sample_rate);

    for (auto& frame : *result.output) {
        frame = layer.eq_bands.Process(context, frame);
        post_eq_writer.Add(frame);

        frame *= layer.gain_smoother.LowPass(layer.gain * layer.mute_solo_gain,
                                             context.one_pole_smoothing_cutoff_10ms);

        // The new instrument starts next block, so stay silent for the rest of this one.
        if (result.instrument_swapped) {
            frame = {};
            continue;
        }

        auto const fade = layer.inst_change_fade.GetFadeAndStateChange();
        frame *= fade.value;
        if (fade.state_changed == VolumeFade::State::Silent)
            result.instrument_swapped = OnInstChangeFadeSilent(layer, voice_pool, context);
    }

    post_eq_writer.Finish();

    ASSERT_HOT(!layer.inst_change_fade.IsSilent());

    layer.peak_meter.AddBuffer(*result.output);

    return result;
}

void ResetLayerAudioProcessing(LayerProcessor& layer) {
    for (auto& b : layer.eq_bands.eq_bands)
        b.eq_data = {};
    layer.inst_change_fade.ForceSetFullVolume();
    layer.eq_bands.Reset();
    layer.gain_smoother.Reset();
}

TEST_CASE(TestKeyRangeFade) {
    SUBCASE("fade in") {
        CHECK_EQ(KeyRangeFadeInAmp(0, 0, 0), 1.0f);

        auto const v = KeyRangeFadeInAmp(0, 0, 1);
        CHECK_GT(v, 0.0f);
        CHECK_LT(v, 1.0f);

        CHECK_EQ(KeyRangeFadeInAmp(-1, 0, 1), 0.0f);
        CHECK_EQ(KeyRangeFadeInAmp(1, 0, 1), 1.0f);

        for (auto const note : Range(8, 18))
            tester.log.Debug("[{}] = {}", note, KeyRangeFadeInAmp(note, 10, 5));
    }

    SUBCASE("fade out") {
        CHECK_EQ(KeyRangeFadeOutAmp(0, 0, 0), 1.0f);

        auto const v = KeyRangeFadeOutAmp(0, 0, 1);
        CHECK_GT(v, 0.0f);
        CHECK_LT(v, 1.0f);

        CHECK_EQ(KeyRangeFadeOutAmp(-1, 0, 1), 1.0f);
        CHECK_EQ(KeyRangeFadeOutAmp(1, 0, 1), 0.0f);

        for (auto const note : Range(0, 13))
            tester.log.Debug("[{}] = {}", note, KeyRangeFadeOutAmp(note, 10, 5));
    }
    return k_success;
}

TEST_CASE(TestFeathering) {
    struct Feather {
        bool velocity;
        bool key;
    };
    auto const region =
        [](sample_lib::Range<u8> key_range, sample_lib::Range<u16> velocity_range, Feather feather) {
            return sample_lib::Region {
                .trigger =
                    {
                        .key_range = key_range,
                        .velocity_range = velocity_range,
                        .feather_overlapping_velocity_layers = feather.velocity,
                        .feather_overlapping_key_ranges = feather.key,
                    },
            };
        };
    auto const triggered = [](Span<sample_lib::Region const> all_regions, u7 note, u16 velocity_999) {
        SamplerRegions result {};
        for (auto const& r : all_regions)
            if (r.trigger.key_range.Contains(note) && r.trigger.velocity_range.Contains(velocity_999))
                AppendOrDrop(result, SamplerRegion {.region = &r, .amp = 1});
        return result;
    };
    auto const power = [](SamplerRegions const& regions) {
        f32 result = 0;
        for (auto const& r : regions)
            result += r.amp * r.amp;
        return result;
    };

    constexpr Feather k_velocity {.velocity = true};
    constexpr Feather k_key {.key = true};
    constexpr Feather k_both {.velocity = true, .key = true};

    SUBCASE("velocity pair") {
        auto const regions = Array {
            region({0, 128}, {0, 600}, k_velocity),
            region({0, 128}, {400, 1000}, k_velocity),
        };

        SUBCASE("crossfades across the overlap") {
            auto soft_only = triggered(regions, 60, 399);
            ApplyVelocityFeathering(soft_only, 399);
            REQUIRE_EQ(soft_only.size, 1u);
            CHECK_EQ(soft_only[0].amp, 1.0f);

            auto start_of_overlap = triggered(regions, 60, 400);
            ApplyVelocityFeathering(start_of_overlap, 400);
            REQUIRE_EQ(start_of_overlap.size, 2u);
            CHECK_APPROX_EQ(start_of_overlap[0].amp, 1.0f, 0.001f);
            CHECK_APPROX_EQ(start_of_overlap[1].amp, 0.0f, 0.001f);

            auto middle_of_overlap = triggered(regions, 60, 500);
            ApplyVelocityFeathering(middle_of_overlap, 500);
            CHECK_APPROX_EQ(middle_of_overlap[0].amp, 0.7071f, 0.001f);
            CHECK_APPROX_EQ(middle_of_overlap[1].amp, 0.7071f, 0.001f);
        }

        SUBCASE("per-axis gives identical amps") {
            for (auto const velocity_999 : Range<u16>(1000)) {
                auto pair = triggered(regions, 60, velocity_999);
                auto per_axis = pair;
                ApplyVelocityFeathering(pair, velocity_999);
                ApplyPerAxisFeathering(per_axis, 60, velocity_999);
                for (auto const region_index : Range(pair.size))
                    CHECK_EQ(pair[region_index].amp, per_axis[region_index].amp);
            }
        }
    }

    SUBCASE("velocity pair with 3 regions on one velocity only fades the first and last") {
        auto const regions = Array {
            region({0, 128}, {0, 600}, k_velocity),
            region({0, 128}, {300, 800}, k_velocity),
            region({0, 128}, {400, 1000}, k_velocity),
        };
        auto all = triggered(regions, 60, 500);
        ApplyVelocityFeathering(all, 500);
        REQUIRE_EQ(all.size, 3u);
        CHECK_APPROX_EQ(all[0].amp, 0.7071f, 0.001f);
        CHECK_EQ(all[1].amp, 1.0f);
        CHECK_APPROX_EQ(all[2].amp, 0.7071f, 0.001f);
    }

    SUBCASE("key ranges") {
        auto const regions = Array {
            region({0, 62}, {0, 1000}, k_key),
            region({60, 128}, {0, 1000}, k_key),
        };

        auto below_overlap = triggered(regions, 59, 500);
        ApplyPerAxisFeathering(below_overlap, 59, 500);
        REQUIRE_EQ(below_overlap.size, 1u);
        CHECK_EQ(below_overlap[0].amp, 1.0f);

        // Both regions are audible on every key of the overlap.
        auto first_key = triggered(regions, 60, 500);
        ApplyPerAxisFeathering(first_key, 60, 500);
        REQUIRE_EQ(first_key.size, 2u);
        CHECK_APPROX_EQ(first_key[0].amp, QuarterSineFade(2.0f / 3), 0.001f);
        CHECK_APPROX_EQ(first_key[1].amp, QuarterSineFade(1.0f / 3), 0.001f);
        CHECK_APPROX_EQ(power(first_key), 1.0f, 0.01f);

        auto second_key = triggered(regions, 61, 500);
        ApplyPerAxisFeathering(second_key, 61, 500);
        CHECK_APPROX_EQ(second_key[0].amp, QuarterSineFade(1.0f / 3), 0.001f);
        CHECK_APPROX_EQ(second_key[1].amp, QuarterSineFade(2.0f / 3), 0.001f);

        auto above_overlap = triggered(regions, 62, 500);
        ApplyPerAxisFeathering(above_overlap, 62, 500);
        REQUIRE_EQ(above_overlap.size, 1u);
        CHECK_EQ(above_overlap[0].amp, 1.0f);
    }

    SUBCASE("a chain of key ranges fades each region in and out") {
        auto const regions = Array {
            region({0, 50}, {0, 1000}, k_key),
            region({49, 70}, {0, 1000}, k_key),
            region({69, 128}, {0, 1000}, k_key),
        };
        for (auto const note : Array<u7, 2> {49, 69}) {
            auto pair = triggered(regions, note, 500);
            ApplyPerAxisFeathering(pair, note, 500);
            REQUIRE_EQ(pair.size, 2u);
            CHECK_APPROX_EQ(pair[0].amp, 0.7071f, 0.001f);
            CHECK_APPROX_EQ(pair[1].amp, 0.7071f, 0.001f);
        }
    }

    SUBCASE("grid of key ranges and velocity layers") {
        auto const regions = Array {
            region({0, 63}, {0, 600}, k_both),
            region({0, 63}, {400, 1000}, k_both),
            region({60, 128}, {0, 600}, k_both),
            region({60, 128}, {400, 1000}, k_both),
        };

        auto corner = triggered(regions, 61, 500);
        ApplyPerAxisFeathering(corner, 61, 500);
        REQUIRE_EQ(corner.size, 4u);
        for (auto const& r : corner)
            CHECK_APPROX_EQ(r.amp, 0.5f, 0.001f);

        for (auto const note : Range<u7>(58, 65)) {
            for (auto const velocity_999 : Array<u16, 4> {100, 450, 599, 900}) {
                auto sounding = triggered(regions, note, velocity_999);
                ApplyPerAxisFeathering(sounding, note, velocity_999);
                CHECK_APPROX_EQ(power(sounding), 1.0f, 0.01f);
            }
        }
    }

    SUBCASE("feather groups crossfade separately") {
        auto const in_group = [](sample_lib::Region region, u8 feather_group) {
            region.trigger.feather_group = feather_group;
            return region;
        };
        auto const regions = Array {
            in_group(region({0, 128}, {0, 600}, k_velocity), 1),
            in_group(region({0, 128}, {400, 1000}, k_velocity), 1),
            in_group(region({0, 128}, {0, 500}, k_velocity), 2),
            in_group(region({0, 128}, {300, 1000}, k_velocity), 2),
        };

        auto all = triggered(regions, 60, 450);
        ApplyPerAxisFeathering(all, 60, 450);
        REQUIRE_EQ(all.size, 4u);
        CHECK_APPROX_EQ(all[0].amp, QuarterSineFade(0.75f), 0.001f);
        CHECK_APPROX_EQ(all[1].amp, QuarterSineFade(0.25f), 0.001f);
        CHECK_APPROX_EQ(all[2].amp, QuarterSineFade(0.25f), 0.001f);
        CHECK_APPROX_EQ(all[3].amp, QuarterSineFade(0.75f), 0.001f);

        // Inside the second group's overlap only.
        auto second_group_overlap = triggered(regions, 60, 350);
        ApplyPerAxisFeathering(second_group_overlap, 60, 350);
        REQUIRE_EQ(second_group_overlap.size, 3u);
        CHECK_EQ(second_group_overlap[0].amp, 1.0f);
        CHECK_APPROX_EQ(second_group_overlap[1].amp, QuarterSineFade(0.75f), 0.001f);
        CHECK_APPROX_EQ(second_group_overlap[2].amp, QuarterSineFade(0.25f), 0.001f);
    }

    SUBCASE("regions that don't feather keep their amp") {
        auto const regions = Array {
            region({0, 62}, {0, 1000}, k_key),
            region({60, 128}, {0, 1000}, k_key),
            region({0, 128}, {0, 1000}, {}),
        };
        auto sounding = triggered(regions, 60, 500);
        ApplyPerAxisFeathering(sounding, 60, 500);
        REQUIRE_EQ(sounding.size, 3u);
        CHECK_EQ(sounding[2].amp, 1.0f);
    }

    return k_success;
}

TEST_CASE(TestOtherLayerKeyIsHeld) {
    MidiNoteState note_state {};

    CHECK(!OtherLayerKeyIsHeld(note_state, 60, 0, 127));

    SUBCASE("the note itself doesn't count") {
        note_state.NoteOn({.note = 60, .channel = 0}, 1);
        CHECK(!OtherLayerKeyIsHeld(note_state, 60, 0, 127));
    }

    SUBCASE("another held key counts, on any channel") {
        note_state.NoteOn({.note = 60, .channel = 0}, 1);
        note_state.NoteOn({.note = 64, .channel = 5}, 1);
        CHECK(OtherLayerKeyIsHeld(note_state, 60, 0, 127));
        CHECK(OtherLayerKeyIsHeld(note_state, 64, 0, 127));

        note_state.NoteOff({.note = 64, .channel = 5});
        CHECK(!OtherLayerKeyIsHeld(note_state, 60, 0, 127));
    }

    SUBCASE("keys outside the layer's key range don't count") {
        note_state.NoteOn({.note = 36, .channel = 0}, 1);
        note_state.NoteOn({.note = 60, .channel = 0}, 1);
        CHECK(!OtherLayerKeyIsHeld(note_state, 60, 48, 72));
        CHECK(OtherLayerKeyIsHeld(note_state, 60, 36, 72));
        CHECK(!OtherLayerKeyIsHeld(note_state, 36, 0, 59));
    }

    SUBCASE("a key that's only sustained by the pedal doesn't count") {
        note_state.NoteOn({.note = 64, .channel = 0}, 1);
        note_state.HandleSustainPedalOn(0);
        note_state.NoteOff({.note = 64, .channel = 0});
        note_state.NoteOn({.note = 60, .channel = 0}, 1);
        CHECK(!OtherLayerKeyIsHeld(note_state, 60, 0, 127));
    }

    return k_success;
}

TEST_CASE(TestLegatoRegionSelection) {
    using param_values::MonophonicMode;
    using sample_lib::LegatoTrigger;

    SUBCASE("only the legato mode has legato notes") {
        for (auto const mode : Array {MonophonicMode::Off, MonophonicMode::Retrigger, MonophonicMode::Latch})
            CHECK(!LegatoInterval(mode, true, 64, 60));
        CHECK(!LegatoInterval(MonophonicMode::Legato, false, 64, 60));
        CHECK_EQ(LegatoInterval(MonophonicMode::Legato, true, 64, 60), Optional<s16> {(s16)4});
        CHECK_EQ(LegatoInterval(MonophonicMode::Legato, true, 55, 60), Optional<s16> {(s16)-5});
        CHECK_EQ(LegatoInterval(MonophonicMode::Legato, true, 60, 60), Optional<s16> {(s16)0});
        CHECK_EQ(LegatoInterval(MonophonicMode::Legato, true, 0, 127), Optional<s16> {(s16)-127});
    }

    auto const criteria = [](LegatoTrigger legato_trigger, Optional<sample_lib::Range<s16>> interval_range) {
        return sample_lib::Region::TriggerCriteria {
            .legato_trigger = legato_trigger,
            .legato_interval_range = interval_range,
        };
    };
    Optional<s16> const first_note {};

    SUBCASE("always") {
        auto const always = criteria(LegatoTrigger::Always, k_nullopt);
        CHECK(LegatoTriggerMatches(always, first_note));
        CHECK(LegatoTriggerMatches(always, (s16)3));
    }

    SUBCASE("first-note") {
        auto const first = criteria(LegatoTrigger::FirstNote, k_nullopt);
        CHECK(LegatoTriggerMatches(first, first_note));
        CHECK(!LegatoTriggerMatches(first, (s16)3));
        CHECK(!LegatoTriggerMatches(first, (s16)0));
    }

    SUBCASE("legato-note with any interval") {
        auto const legato = criteria(LegatoTrigger::LegatoNote, k_nullopt);
        CHECK(!LegatoTriggerMatches(legato, first_note));
        CHECK(LegatoTriggerMatches(legato, (s16)3));
        CHECK(LegatoTriggerMatches(legato, (s16)-30));
        CHECK(LegatoTriggerMatches(legato, (s16)0));
    }

    SUBCASE("a region's crossfade time overrides the layer's, the shortest winning") {
        sample_lib::Region const unstated {};
        sample_lib::Region const slow {.trigger = {.legato_crossfade_ms = (u16)120}};
        sample_lib::Region const fast {.trigger = {.legato_crossfade_ms = (u16)30}};
        auto const crossfade_ms = [](Span<sample_lib::Region const* const> regions) {
            SamplerRegions starting {};
            for (auto const r : regions)
                AppendOrDrop(starting, SamplerRegion {.region = r});
            return LegatoCrossfadeMs(50, starting);
        };
        CHECK_EQ(crossfade_ms({}), 50.0f);
        CHECK_EQ(crossfade_ms(Array {&unstated}), 50.0f);
        CHECK_EQ(crossfade_ms(Array {&unstated, &slow}), 120.0f);
        CHECK_EQ(crossfade_ms(Array {&slow, &fast, &unstated}), 30.0f);
    }

    SUBCASE("legato-note with an interval range") {
        auto const up = criteria(LegatoTrigger::LegatoNote, sample_lib::Range<s16> {1, 3});
        CHECK(!LegatoTriggerMatches(up, first_note));
        CHECK(!LegatoTriggerMatches(up, (s16)0));
        CHECK(LegatoTriggerMatches(up, (s16)1));
        CHECK(LegatoTriggerMatches(up, (s16)2));
        CHECK(!LegatoTriggerMatches(up, (s16)3));
        CHECK(!LegatoTriggerMatches(up, (s16)-1));

        auto const down = criteria(LegatoTrigger::LegatoNote, sample_lib::Range<s16> {-12, 0});
        CHECK(LegatoTriggerMatches(down, (s16)-12));
        CHECK(LegatoTriggerMatches(down, (s16)-1));
        CHECK(!LegatoTriggerMatches(down, (s16)0));
        CHECK(!LegatoTriggerMatches(down, (s16)-13));
        CHECK(!LegatoTriggerMatches(down, (s16)5));
    }

    return k_success;
}

TEST_CASE(TestRandomRegionSelection) {
    SUBCASE("numbers are in [0, 1) and evenly spread") {
        constexpr usize k_num_draws = 100000;
        u64 seed = 1234;
        Array<usize, 4> counts {};
        for (auto _ : Range(k_num_draws)) {
            auto const random_01 = NextRandomRegionChoice(seed);
            REQUIRE(random_01 >= 0 && random_01 < 1);
            ++counts[(usize)(random_01 * 4)];
        }
        for (auto const count : counts)
            CHECK_APPROX_EQ((f32)count / k_num_draws, 0.25f, 0.01f);
    }

    auto regions = Array {
        sample_lib::Region {.trigger = {.random_range = {0, 0.25f}}},
        sample_lib::Region {.trigger = {.random_range = {0.25f, 0.75f}}},
        sample_lib::Region {},
    };
    sample_lib::Library const library {
        .create_file_reader = [](sample_lib::Library const&, sample_lib::LibraryPath) -> ErrorCodeOr<Reader> {
            PanicIfReached();
        },
        .file_format_specifics = sample_lib::LuaSpecifics {},
    };
    sample_lib::Instrument const instrument {.library = library, .regions = regions};
    Array<AudioData const*, regions.size> audio_datas {};
    sample_lib::LoadedInstrument const loaded {.instrument = instrument, .audio_datas = audio_datas};
    Array<u8, sample_lib::k_max_round_robin_sequence_groups> rr_pos {};

    auto const plays = [&](f32 random_01, usize region_index) {
        auto const triggered = TriggeredRegions(loaded,
                                                rr_pos,
                                                {
                                                    .event = sample_lib::TriggerEvent::NoteOn,
                                                    .note = 60,
                                                    .velocity_999 = 500,
                                                    .amp = 1,
                                                    .random_01 = random_01,
                                                });
        return FindIf(triggered, [&](SamplerRegion const& r) { return r.region == &regions[region_index]; })
            .HasValue();
    };

    SUBCASE("the start is inclusive and the end exclusive") {
        CHECK(plays(0, 0));
        CHECK(!plays(0, 1));
        CHECK(plays(0.2499f, 0));
        CHECK(!plays(0.25f, 0));
        CHECK(plays(0.25f, 1));
        CHECK(!plays(0.75f, 0));
        CHECK(!plays(0.75f, 1));
    }

    SUBCASE("a region without a range always plays") {
        CHECK(plays(0, 2));
        CHECK(plays(0.9999f, 2));
    }

    SUBCASE("round robin must match too") {
        regions[0].trigger.round_robin_index = (u8)1;
        CHECK(!plays(0, 0));
        rr_pos[0] = 1;
        CHECK(plays(0, 0));
        CHECK(!plays(0.25f, 0));
    }

    return k_success;
}

TEST_REGISTRATION(RegisterLayerProcessorTests) {
    REGISTER_TEST(TestRandomRegionSelection);
    REGISTER_TEST(TestKeyRangeFade);
    REGISTER_TEST(TestFeathering);
    REGISTER_TEST(TestOtherLayerKeyIsHeld);
    REGISTER_TEST(TestLegatoRegionSelection);
}
