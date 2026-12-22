// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "layer_processor.hpp"

#include "foundation/foundation.hpp"
#include "tests/framework.hpp"

#include "common_infrastructure/descriptors/param_descriptors.hpp"
#include "common_infrastructure/sample_library/sample_library.hpp"

#include "param.hpp"
#include "processing_utils/audio_processing_context.hpp"
#include "processing_utils/filters.hpp"
#include "processing_utils/key_range.hpp"
#include "processing_utils/midi.hpp"
#include "processing_utils/peak_meter.hpp"
#include "processing_utils/synced_timings.hpp"
#include "processing_utils/volume_fade.hpp"
#include "voices.hpp"

static void UpdateLoopPointsForVoices(LayerProcessor& layer, VoicePool& voice_pool) {
    for (auto& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller))
        UpdateLoopInfo(v);
}

static void UpdateVolumeEnvelopeOn(LayerProcessor& layer, VoicePool& voice_pool) {
    layer.voice_controller.vol_env_on =
        layer.vol_env_on_param || layer.audio_thread_inst.tag == InstrumentType::WaveformSynth;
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

void SetSilent(LayerProcessor& layer, bool state) { layer.mute_solo_gain = state ? 0.0f : 1.0f; }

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

    ArpApplyState(layer.arp_state, state, layer.index);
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

static void TriggerVoicesIfNeeded(LayerProcessor& layer,
                                  AudioProcessingContext const& context,
                                  VoicePool& voice_pool,
                                  TriggerVoiceArgs args) {
    ZoneScoped;
    if (layer.audio_thread_inst.tag == InstrumentType::None) return;

    auto const key_range_low = layer.voice_controller.key_range_low;
    auto const key_range_high = Max(layer.voice_controller.key_range_high, key_range_low);

    if (args.note.note < key_range_low || args.note.note > key_range_high) return;

    ASSERT_HOT(args.velocity >= 0 && args.velocity <= 1);
    auto const note_vel = (u16)RoundPositiveFloat(args.velocity * 999);

    auto const note_for_samples = ({
        auto const n = args.note.note + layer.midi_transpose;
        if (n < 0 || n > 127) return;
        (u7) n;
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

    VoiceStartParams p {.params = VoiceStartParams::SamplerParams {}};
    if (auto i_ptr = layer.audio_thread_inst.TryGet<sample_lib::LoadedInstrument const*>()) {
        auto const& inst = **i_ptr;
        p.params = VoiceStartParams::SamplerParams {
            .initial_timbre_param_value_01 = layer.shared_params.timbre_value_01,
            .voice_sample_params = {},
        };
        auto& sampler_params = p.params.Get<VoiceStartParams::SamplerParams>();

        auto& rr_pos = layer.rr_pos[ToInt(args.trigger_event)];

        for (auto [group_index, group] :
             Enumerate(inst.instrument.round_robin_sequence_groups[ToInt(args.trigger_event)])) {
            if (rr_pos[group_index] > group.max_rr_pos) rr_pos[group_index] = 0;
        }

        DEFER {
            for (auto const group_index :
                 Range(inst.instrument.round_robin_sequence_groups[ToInt(args.trigger_event)].size))
                ++rr_pos[group_index];
        };

        for (auto i : Range(inst.instrument.regions.size)) {
            auto const& region = inst.instrument.regions[i];
            auto const& audio_data = inst.audio_datas[i];
            if (region.trigger.key_range.Contains(note_for_samples) &&
                region.trigger.velocity_range.Contains(note_vel) &&
                (!region.trigger.round_robin_index ||
                 *region.trigger.round_robin_index == rr_pos[region.trigger.round_robin_sequencing_group]) &&
                region.trigger.trigger_event == args.trigger_event) {
                AppendOrDrop(sampler_params.voice_sample_params,
                             VoiceStartParams::SamplerParams::Region {
                                 .region = &region,
                                 .audio_data = audio_data,
                                 .amp = amp,
                             });
            }
        }

        if (!sampler_params.voice_sample_params.size) return;

        // Do velocity feathering if needed.
        {
            VoiceStartParams::SamplerParams::Region* feather_region_1 = nullptr;
            VoiceStartParams::SamplerParams::Region* feather_region_2 = nullptr;
            for (auto& r : sampler_params.voice_sample_params) {
                if (r.region->trigger.feather_overlapping_velocity_layers) {
                    // NOTE, if there are more than 2 feather regions, then we only cross-fade 2 of them.
                    // Any others will play at normal volume.
                    if (!feather_region_1)
                        feather_region_1 = &r;
                    else
                        feather_region_2 = &r;
                }
            }
            if (feather_region_1 && feather_region_2) {
                if (feather_region_2->region->trigger.velocity_range.start <
                    feather_region_1->region->trigger.velocity_range.start)
                    Swap(feather_region_1, feather_region_2);
                auto const overlap_low = feather_region_2->region->trigger.velocity_range.start;
                auto const overlap_high = feather_region_1->region->trigger.velocity_range.end;
                ASSERT(overlap_high > overlap_low);
                auto const overlap_size = overlap_high - overlap_low;
                auto const pos = (note_vel - overlap_low) / (f32)overlap_size;
                ASSERT(pos >= 0 && pos <= 1);
                auto const amp1 = QuarterSineFade(1 - pos);
                auto const amp2 = QuarterSineFade(pos);
                feather_region_1->amp *= amp1;
                feather_region_2->amp *= amp2;
            }
        }

    } else if (auto w = layer.audio_thread_inst.TryGet<WaveformType>()) {
        if (args.trigger_event != sample_lib::TriggerEvent::NoteOn) {
            // Backwards compatibility only, this has no other purpose: waveforms have no release sounds, but
            // older versions still started a silent voice here, which drew 3 times from the master seed.
            // Removing these draws would shift every later random value.
            for (auto _ : Range(3))
                RandomU64(*voice_pool.master_random_seed);
            return;
        }
        p.params = VoiceStartParams::WaveformParams {};
        auto& waveform = p.params.Get<VoiceStartParams::WaveformParams>();
        waveform.amp = amp;
        waveform.type = *w;
    }

    p.disable_vol_env = sample_lib::IsOneShotTriggerEvent(args.trigger_event);
    p.track_expression = !sample_lib::IsOneShotTriggerEvent(args.trigger_event);
    p.initial_pitch = layer.voice_controller.tune_semitones;
    p.midi_key_trigger = args.note;
    p.note_num = note_for_samples;
    p.note_vel = args.velocity;
    p.note_volume_amp = amp;
    p.lfo_start_state = {};
    p.num_frames_before_starting = args.offset;
    if (layer.lfo_restart_mode == param_values::LfoRestartMode::Free) {
        for (auto& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller)) {
            p.lfo_start_state.phase = v.lfo.phase;
            p.lfo_start_state.random_state = v.lfo.random_state; // already non-zero
            p.lfo_start_state.prev_random = v.lfo.prev_random;
            p.lfo_start_state.next_random = v.lfo.next_random;
            break;
        }
    }

    bool start_voice = true;

    if (args.trigger_event == sample_lib::TriggerEvent::NoteOn) {
        switch (EffectiveMonophonicMode(layer)) {
            case param_values::MonophonicMode::Off: break;

            case param_values::MonophonicMode::Retrigger:
                for (auto& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller))
                    if (!layer.voice_controller.vol_env_on)
                        v.volume_fade.SetAsFadeOutIfNotAlready(context.sample_rate, 5);
                    else
                        EndVoice(v);
                break;

            case param_values::MonophonicMode::Latch:
                if (!layer.monophonic_latch)
                    layer.monophonic_latch = true;
                else
                    start_voice = false;
                break;

            case param_values::MonophonicMode::Count: break;
        }
    }

    if (start_voice) {
        if (args.slice) {
            if (auto sp = p.params.TryGet<VoiceStartParams::SamplerParams>()) {
                sp->slice_start_frame = args.slice->start_frame;
                sp->slice_end_frame = args.slice->end_frame;
            }
        }
        StartVoice(voice_pool, layer.voice_controller, p, context);
    }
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
    if (release_triggers.note_end_regions)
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

static void LayerHandleNoteOn(LayerProcessor& layer,
                              AudioProcessingContext const& context,
                              VoicePool& voice_pool,
                              TriggerVoiceArgs args) {
    TriggerVoicesIfNeeded(layer, context, voice_pool, args);
}

static void HandleArpCommands(LayerProcessor& layer,
                              AudioProcessingContext const& context,
                              VoicePool& voice_pool,
                              ArpNoteCommands const& commands,
                              bool trigger_release_samples) {
    for (auto const& cmd : commands) {
        switch (cmd.type) {
            case NoteEvent::Type::On: {
                LayerHandleNoteOn(layer,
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

bool ChangeInstrumentIfNeededAndReset(LayerProcessor& layer,
                                      VoicePool& voice_pool,
                                      AudioProcessingContext const& context) {
    ZoneScoped;
    auto const desired_inst_value = layer.desired_inst.Peek();
    auto const desired_inst = LayerProcessor::DesiredInst::Decode(desired_inst_value);

    DEFER {
        if (desired_inst) layer.desired_inst.MarkConsumed(desired_inst_value);
    };
    DEFER { ResetLayerAudioProcessing(layer); };

    if (!desired_inst) return false;
    if (*desired_inst == layer.audio_thread_inst) return false;

    auto const old_inst = layer.audio_thread_inst;

    // End all layer voices
    for (auto& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller))
        EndVoiceInstantly(v);

    layer.peak_meter.Zero();
    voice_pool.last_activated_audio_data_hash[layer.index].Store(0, StoreMemoryOrder::Relaxed);

    // Swap instrument
    layer.audio_thread_inst = *desired_inst;
    UpdateLoopPointsForVoices(layer, voice_pool);
    UpdateVolumeEnvelopeOn(layer, voice_pool);

    // Update arp state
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

void ProcessLayerChanges(LayerProcessor& layer,
                         AudioProcessingContext const& context,
                         ProcessBlockChanges changes,
                         VoicePool& voice_pool) {
    f32 const sample_rate = context.sample_rate;
    auto& vmst = layer.voice_controller;

    // Main controls
    // =======================================================================================================
    if (auto p = changes.changed_params.IntValue<param_values::VelocityMappingMode>(
            layer.index,
            LayerParamIndex::LegacyVelocityMapping))
        SetVelocityMapping(layer, *p);

    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::Volume)) layer.gain = *p;

    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::Pan)) vmst.pan_pos = *p;

    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::StereoWidth)) {
        // Map bidirectional [-1, +1] to width [0, 2] for the widen algorithm.
        vmst.stereo_width = *p + 1.0f;
    }

    {
        bool set_tune = false;
        if (auto p =
                changes.changed_params.IntValueLegacyAware<int>(layer.index, LayerParamIndex::TuneSemitone)) {
            layer.tune_semitone = (f32)*p;
            set_tune = true;
        }
        if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::TuneCents)) {
            layer.tune_cents = *p;
            set_tune = true;
        }
        if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::PitchBendRange)) {
            vmst.pitch_bend_range_semitones = *p;
            set_tune = true;
        }

        if (changes.pitchwheel_changed.AnyValuesSet()) {
            for (auto& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller)) {
                auto const channel = v.midi_key_trigger.channel;
                auto relevant = changes.pitchwheel_changed.Get(channel);
                if (!relevant)
                    if (auto const master = context.mpe.MasterChannelForMember(channel))
                        relevant = changes.pitchwheel_changed.Get(*master);
                if (relevant) {
                    set_tune = true;
                    break;
                }
            }
        }

        if (set_tune) {
            auto const tune = layer.tune_semitone + (layer.tune_cents / 100.0f);
            layer.voice_controller.tune_semitones = tune;
            for (auto& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller))
                UpdateVoicePitch(v, context);
        }
    }

    constexpr f32 k_min_envelope_ms = 0.2f;
    // Volume envelope
    // =======================================================================================================
    if (auto p = changes.changed_params.BoolValue(layer.index, LayerParamIndex::VolEnvOn)) {
        layer.vol_env_on_param = *p;
        UpdateVolumeEnvelopeOn(layer, voice_pool);
    }

    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::VolumeAttack))
        layer.voice_controller.vol_env.SetAttackSamples(Max(k_min_envelope_ms, *p) / 1000.0f * sample_rate,
                                                        2.0f);
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::VolumeDecay))
        layer.voice_controller.vol_env.SetDecaySamples(Max(k_min_envelope_ms, *p) / 1000.0f * sample_rate,
                                                       0.1f);
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::VolumeSustain))
        layer.voice_controller.vol_env.SetSustainAmp(*p);

    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::VolumeRelease))
        layer.voice_controller.vol_env.SetReleaseSamples(Max(k_min_envelope_ms, *p) / 1000.0f * sample_rate,
                                                         0.1f);

    // Filter
    // =======================================================================================================
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::FilterEnvAmount))
        vmst.fil_env_amount = *p;
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::FilterAttack))
        layer.voice_controller.fil_env.SetAttackSamples(Max(k_min_envelope_ms, *p) / 1000.0f * sample_rate,
                                                        2.0f);
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::FilterDecay))
        layer.voice_controller.fil_env.SetDecaySamples(Max(k_min_envelope_ms, *p) / 1000.0f * sample_rate,
                                                       0.1f);
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::FilterSustain))
        layer.voice_controller.fil_env.SetSustainAmp(*p);
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::FilterRelease))
        layer.voice_controller.fil_env.SetReleaseSamples(Max(k_min_envelope_ms, *p) / 1000.0f * sample_rate,
                                                         0.1f);
    if (auto p = changes.changed_params.ProjectedValueLegacyAware(layer.index, LayerParamIndex::FilterCutoff))
        vmst.sv_filter_cutoff_linear = sv_filter::HzToLinear(*p);
    if (auto p = changes.changed_params.LinearValueLegacyAware(layer.index, LayerParamIndex::FilterResonance))
        vmst.sv_filter_resonance = sv_filter::SkewResonance(*p);
    if (auto p = changes.changed_params.BoolValue(layer.index, LayerParamIndex::FilterOn))
        vmst.filter_on = *p;
    if (auto p = changes.changed_params.IntValueLegacyAware<param_values::LayerFilterType>(
            layer.index,
            LayerParamIndex::FilterType)) {
        sv_filter::Type sv_type {};
        switch (*p) {
            case param_values::LayerFilterType::Lowpass: sv_type = sv_filter::Type::Lowpass; break;
            case param_values::LayerFilterType::Highpass: sv_type = sv_filter::Type::Highpass; break;
            case param_values::LayerFilterType::Bandpass: sv_type = sv_filter::Type::UnitGainBandpass; break;
            case param_values::LayerFilterType::BandpassResonant: sv_type = sv_filter::Type::Bandpass; break;
            case param_values::LayerFilterType::BandShelving: sv_type = sv_filter::Type::BandShelving; break;
            case param_values::LayerFilterType::Notch: sv_type = sv_filter::Type::Notch; break;
            case param_values::LayerFilterType::Peak: sv_type = sv_filter::Type::Peak; break;
            case param_values::LayerFilterType::Count: PanicIfReached(); break;
        }
        vmst.filter_type = sv_type;
    }

    // Midi
    // =======================================================================================================
    if (auto p = changes.changed_params.IntValue<int>(layer.index, LayerParamIndex::MidiTranspose))
        layer.midi_transpose = *p;
    if (auto p = changes.changed_params.BoolValue(layer.index, LayerParamIndex::Keytrack))
        vmst.no_key_tracking = !*p;

    {
        bool mpe_routing_changed = false;
        if (auto p = changes.changed_params.IntValue<param_values::MpeDestination>(
                layer.index,
                LayerParamIndex::MpePressDestination)) {
            vmst.mpe.press_dest = *p;
            mpe_routing_changed = true;
        }
        if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::MpePressAmount)) {
            vmst.mpe.press_amount = *p;
            mpe_routing_changed = true;
        }
        if (auto p = changes.changed_params.IntValue<param_values::MpeDestination>(
                layer.index,
                LayerParamIndex::MpeSlideDestination)) {
            vmst.mpe.slide_dest = *p;
            mpe_routing_changed = true;
        }
        if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::MpeSlideAmount)) {
            vmst.mpe.slide_amount = *p;
            mpe_routing_changed = true;
        }

        // The Timbre destination is applied via each voice's crossfade rather than in the render loop, so
        // refresh it when the routing changes.
        if (mpe_routing_changed)
            for (auto& v : voice_pool.EnumerateActiveLayerVoices(vmst))
                UpdateXfade(v, ExpressionAdjustedTimbre01(layer.shared_params.timbre_value_01, v), false);
    }

    // LFO
    // =======================================================================================================
    if (auto shape =
            changes.changed_params.IntValueLegacyAware<param_values::LfoShape>(layer.index,
                                                                               LayerParamIndex::LfoShape)) {
        vmst.lfo.shape = *shape;
        for (auto& v : voice_pool.EnumerateActiveLayerVoices(layer.voice_controller))
            UpdateLFOWaveform(v);
    }
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::LfoAmount))
        vmst.lfo.amount = *p;
    if (auto dest = changes.changed_params.IntValueLegacyAware<param_values::LfoDestination>(
            layer.index,
            LayerParamIndex::LfoDestination))
        vmst.lfo.dest = *dest;
    if (auto p = changes.changed_params.BoolValue(layer.index, LayerParamIndex::LfoOn))
        layer.voice_controller.lfo.on = *p;
    if (auto p =
            changes.changed_params.IntValue<param_values::VariationMode>(layer.index,
                                                                         LayerParamIndex::LfoVariationMode))
        vmst.lfo.variation_mode = *p;
    if (auto p = changes.changed_params.IntValue<int>(layer.index, LayerParamIndex::LfoSeed))
        vmst.lfo.seed = (u8)*p;

    {
        bool update_voice_controller_times = false;
        if (changes.tempo_changed) update_voice_controller_times = true;

        if (auto p = changes.changed_params.IntValueLegacyAware<param_values::LfoSyncedRate>(
                layer.index,
                LayerParamIndex::LfoRateTempoSynced)) {
            layer.lfo_synced_time = *p;
            update_voice_controller_times = true;
        }
        if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::LfoRateHz)) {
            layer.lfo_unsynced_hz = *p;
            update_voice_controller_times = true;
        }
        if (auto p = changes.changed_params.BoolValue(layer.index, LayerParamIndex::LfoSyncSwitch)) {
            layer.lfo_is_synced = *p;
            update_voice_controller_times = true;
        }
        if (update_voice_controller_times) {
            if (layer.lfo_is_synced) {
                auto const synced_time = SyncedTimesFromParam(layer.lfo_synced_time);
                vmst.lfo.time_hz = (f32)(1.0 / (SyncedTimeToMs(context.tempo, synced_time) / 1000.0));
            } else {
                vmst.lfo.time_hz = layer.lfo_unsynced_hz;
            }
            UpdateVoiceLfoTimes(layer, voice_pool, context);
        }
    }

    if (auto p = changes.changed_params.IntValue<param_values::LfoRestartMode>(layer.index,
                                                                               LayerParamIndex::LfoRestart))
        layer.lfo_restart_mode = *p;

    if (auto p = changes.changed_params.IntValueLegacyAware<param_values::MonophonicMode>(
            layer.index,
            LayerParamIndex::MonophonicMode)) {
        layer.monophonic_mode = *p;

        if (*p != param_values::MonophonicMode::Latch) layer.monophonic_latch = false;
    }

    if (auto p = changes.changed_params.IntValue<u7>(layer.index, LayerParamIndex::KeyRangeLow))
        vmst.key_range_low = *p;
    if (auto p = changes.changed_params.IntValue<u7>(layer.index, LayerParamIndex::KeyRangeHigh))
        vmst.key_range_high = *p;
    if (auto p = changes.changed_params.IntValue<u7>(layer.index, LayerParamIndex::KeyRangeLowFade))
        vmst.key_range_low_fade = *p;
    if (auto p = changes.changed_params.IntValue<u7>(layer.index, LayerParamIndex::KeyRangeHighFade))
        vmst.key_range_high_fade = *p;

    // Loop
    // =======================================================================================================
    {
        bool update_loop_info = false;
        if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::LoopStart)) {
            vmst.loop.start = *p;
            update_loop_info = true;
        }
        if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::LoopEnd)) {
            vmst.loop.end = *p;
            update_loop_info = true;
        }
        if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::LoopCrossfade)) {
            vmst.loop.crossfade_size = *p;
            update_loop_info = true;
        }
        if (auto p = changes.changed_params.BoolValue(layer.index, LayerParamIndex::Reverse)) {
            update_loop_info = true;
            vmst.reverse = *p;
        }
        if (auto p = changes.changed_params.IntValue<param_values::LoopMode>(layer.index,
                                                                             LayerParamIndex::LoopMode)) {
            update_loop_info = true;
            vmst.loop_mode = *p;
        }
        if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::SampleOffset))
            vmst.sample_offset_01 = *p;

        if (update_loop_info) UpdateLoopPointsForVoices(layer, voice_pool);
    }

    // Playback / Granular
    // =======================================================================================================
    if (auto p =
            changes.changed_params.IntValue<param_values::PlayMode>(layer.index, LayerParamIndex::PlayMode))
        vmst.play_mode = *p;
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::GranularSpeed))
        vmst.granular.speed = *p;
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::GranularPosition))
        vmst.granular.position = *p;
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::GranularDensity))
        vmst.granular.density = *p;
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::GranularLength))
        vmst.granular.length_ms = *p;
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::GranularSpread))
        vmst.granular.spread = *p;
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::GranularSmoothing))
        vmst.granular.smoothing = *p;
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::GranularRandomPan))
        vmst.granular.random_pan = *p;
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::GranularRandomDetune))
        vmst.granular.random_detune = *p;
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::GranularRandomDirection))
        vmst.granular.random_direction = *p;
    if (auto p = changes.changed_params.ProjectedValue(layer.index, LayerParamIndex::GranularHarmony))
        vmst.granular.harmony = *p;
    if (auto p = changes.changed_params.IntValue<param_values::VariationMode>(
            layer.index,
            LayerParamIndex::GranularVariationMode))
        vmst.granular.variation_mode = *p;
    if (auto p = changes.changed_params.IntValue<int>(layer.index, LayerParamIndex::GranularSeed))
        vmst.granular.seed = (u8)*p;
    if (auto p = changes.changed_params.BoolValue(layer.index, LayerParamIndex::GranularShareGrains))
        vmst.granular.share_grains = *p;

    // EQ
    // =======================================================================================================
    if (auto p = changes.changed_params.BoolValue(layer.index, LayerParamIndex::EqOn))
        layer.eq_bands.SetOn(*p);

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
                .freq_hz = changes.changed_params.ProjectedValueLegacyAware(layer.index, params.freq),
                .resonance_linear = changes.changed_params.LinearValueLegacyAware(layer.index, params.reso),
                .gain_db = changes.changed_params.ProjectedValue(layer.index, params.gain),
                .new_type = changes.changed_params.IntValueLegacyAware<param_values::EqType>(layer.index,
                                                                                             params.type),
            },
            sample_rate);
    }

    // Arpeggiator
    // =======================================================================================================
    ArpNoteCommands arp_commands;
    auto const arp_note_handling =
        ArpOnBlockChanges(layer.arp_state,
                          {
                              .changed_params = changes.changed_params,
                              .layer_index = layer.index,
                              .sliced_region = SlicesForInstrument(layer.audio_thread_inst),
                              .context = context,
                              .tempo_changed = changes.tempo_changed,
                              .note_events = changes.note_events,
                          },
                          arp_commands);
    HandleArpCommands(layer, context, voice_pool, arp_commands, true);

    // Start/end notes.
    // =======================================================================================================
    switch (arp_note_handling) {
        case ArpNoteHandling::LayerHandlesNotes: {
            for (auto const& note : changes.note_events) {
                if (note.exclusively_for_layer != -1 && note.exclusively_for_layer != layer.index) continue;
                switch (note.type) {
                    case NoteEvent::Type::On: {
                        LayerHandleNoteOn(layer,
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
            break;
        }
        case ArpNoteHandling::ArpHandlesNotes: break;
    }
}

LayerProcessResult ProcessLayer(LayerProcessor& layer,
                                AudioProcessingContext const& context,
                                VoicePool& voice_pool,
                                u32 num_frames,
                                bool start_fade_out,
                                Span<f32x2> scratch_buffer) {
    ZoneScoped;
    ZoneValue(layer.index);

    constexpr f32 k_inst_change_fade_ms = 100;

    LayerProcessResult result {};

    for (auto& voice : voice_pool.voices) {
        if (voice.produced_audio_this_block && voice.controller == &layer.voice_controller) {
            if (!result.output) {
                // We can use the first voice's buffer as the output buffer.
                result.output = Span<f32x2>(voice.buffer.data, num_frames);
            } else {
                // Otherwise we combine the voice buffers.
                auto& out = *result.output;
                for (auto const i : Range(num_frames))
                    out[i] += voice.buffer[i];
            }
        }
    }

    // NOTE: we want to trigger a fade out regardless of whether or not this layer is actually processing
    // audio at the moment because we want the swapping of instruments to be in sync with any other layers
    if (start_fade_out)
        layer.inst_change_fade.SetAsFadeOutIfNotAlready(context.sample_rate, k_inst_change_fade_ms);

    // With no voices sounding, feed the EQ silence until its resonant ring-out has decayed, rather than
    // truncating it into a pop.
    if (!result.output && layer.audio_thread_inst.tag != InstrumentType::None && !layer.eq_bands.IsSilent()) {
        auto const silence = scratch_buffer.SubSpan(0, num_frames);
        Fill(silence, 0.0f);
        result.output = silence;
    }

    if (!result.output || layer.audio_thread_inst.tag == InstrumentType::None) {
        if (layer.inst_change_fade.JumpMultipleSteps(num_frames) == VolumeFade::State::Silent)
            result.instrument_swapped = ChangeInstrumentIfNeededAndReset(layer, voice_pool, context);

        layer.peak_meter.Zero();
        return result;
    }

    if (result.output) {
        for (auto& frame : *result.output) {
            frame = layer.eq_bands.Process(context, frame);

            frame *= layer.gain_smoother.LowPass(layer.gain * layer.mute_solo_gain,
                                                 context.one_pole_smoothing_cutoff_10ms);

            if (!result.instrument_swapped) {
                auto const fade = layer.inst_change_fade.GetFadeAndStateChange();
                frame *= fade.value;
                if (fade.state_changed == VolumeFade::State::Silent)
                    result.instrument_swapped = ChangeInstrumentIfNeededAndReset(layer, voice_pool, context);
            } else {
                // If we have swapped we want to be silent for the remainder of this block - we will use the
                // new instrument next block
                frame = {};
            }
        }

        ASSERT_HOT(!layer.inst_change_fade.IsSilent());

        layer.peak_meter.AddBuffer(*result.output);
    }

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

TEST_REGISTRATION(RegisterLayerProcessorTests) { REGISTER_TEST(TestKeyRangeFade); }
