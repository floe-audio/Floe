// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/foundation.hpp"

#include "common_infrastructure/descriptors/param_descriptors.hpp"
#include "common_infrastructure/sample_library/server/sample_library_server.hpp"
#include "common_infrastructure/state/instrument.hpp"
#include "common_infrastructure/state/state_snapshot.hpp"

#include "atomic_bitset.hpp"
#include "clap/host.h"
#include "param.hpp"
#include "processing_utils/adsr.hpp"
#include "processing_utils/arpeggiator.hpp"
#include "processing_utils/audio_processing_context.hpp"
#include "processing_utils/curve_map.hpp"
#include "processing_utils/eq_bands.hpp"
#include "processing_utils/filters.hpp"
#include "processing_utils/midi.hpp"
#include "processing_utils/peak_meter.hpp"
#include "processing_utils/synced_timings.hpp"
#include "processing_utils/volume_fade.hpp"

// These are controlled at the master level, but they are used by the layer processor. We let the master
// processor manage them but each layer gets a reference.
struct SharedLayerParams {
    f32 timbre_value_01 {};
    f32 velocity_to_volume_01 {};
};

// Audio-thread data that voices use to control their sound.
struct VoiceProcessingController {
    f32 velocity_volume_modifier = 0.5f;
    u8 const layer_index;

    struct {
        bool on;
        param_values::LfoShape shape;
        param_values::LfoDestination dest;
        f32 amount;
        f32 time_hz;
        param_values::VariationMode variation_mode;
        u8 seed;
    } lfo {};

    struct Loop {
        f32 start;
        f32 end;
        f32 crossfade_size;
    };
    Loop loop {};

    f32 tune_semitones = 1;
    f32 pitch_bend_range_semitones = 0;
    f32 pan_pos = 0;
    f32 stereo_width = 1; // [0, 2]

    struct {
        param_values::MpeDestination press_dest {};
        f32 press_amount {}; // [-2, 2]
        param_values::MpeDestination slide_dest {};
        f32 slide_amount {}; // [-2, 2]
    } mpe {};

    f32 sv_filter_cutoff_linear = 0;
    f32 sv_filter_resonance = 0;
    sv_filter::Type filter_type = {};
    bool filter_on = false;

    bool vol_env_on = true;
    adsr::Params vol_env = {};

    adsr::Params fil_env = {};
    f32 fil_env_amount = 0;

    u7 key_range_low {};
    u7 key_range_low_fade {};
    u7 key_range_high {}; // Inclusive
    u7 key_range_high_fade {};

    param_values::LoopMode loop_mode {};
    bool reverse {};

    param_values::PlayMode play_mode {};

    struct {
        f32 speed {};
        f32 position {};
        f32 density {};
        f32 length_ms {};
        f32 spread {};
        f32 smoothing {};
        f32 random_pan {};
        f32 random_detune {};
        f32 random_direction {};
        f32 harmony {};
        HarmonyIntervalsBitset harmony_intervals {};
        param_values::VariationMode variation_mode {};
        u8 seed {};
        bool share_grains {};
    } granular {};

    bool no_key_tracking = false;

    f32 sample_offset_01 = 0;
};

struct VoicePool;

struct LayerProcessor {
    LayerProcessor(u8 index, clap_host const& host, SharedLayerParams& shared_params)
        : host(host)
        , shared_params(shared_params)
        , index(index)
        , voice_controller({
              .layer_index = index,
          })
        , eq_bands() {
        velocity_curve_map.SetNewPoints(k_default_velocity_curve_points);
    }

    ~LayerProcessor() {
        if (auto sampled_inst =
                instrument.TryGet<sample_lib_server::ResourcePointer<sample_lib::LoadedInstrument>>())
            sampled_inst->Release();
    }

    String InstName() const {
        ASSERT(g_is_logical_main_thread);
        switch (instrument_id.tag) {
            case InstrumentType::WaveformSynth: {
                return k_waveform_type_names[ToInt(instrument_id.Get<WaveformType>())];
            }
            case InstrumentType::Sampler: {
                auto const& id = instrument_id.GetFromTag<InstrumentType::Sampler>();

                // Try to get the name from the loaded instrument if we can.
                if (auto const& s = instrument.TryGetFromTag<InstrumentType::Sampler>();
                    s && *s && (*s)->instrument.library.id == id.library && (*s)->instrument.id == id.inst_id)
                    return (*s)->instrument.name;

                return id.inst_id;
            }
            case InstrumentType::None: return "None"_s;
        }
        return {};
    }

    String InstTypeName() const {
        ASSERT(g_is_logical_main_thread);
        switch (instrument.tag) {
            case InstrumentType::WaveformSynth: return "Oscillator waveform"_s;
            case InstrumentType::Sampler: {
                auto const& s =
                    instrument.Get<sample_lib_server::ResourcePointer<sample_lib::LoadedInstrument>>()
                        ->instrument;
                switch (s.category) {
                    case sample_lib::SamplerCategory::Empty: return "Empty"_s;
                    case sample_lib::SamplerCategory::Sliced: return "Sliced"_s;
                    case sample_lib::SamplerCategory::SingleSample: return "Single sample"_s;
                    case sample_lib::SamplerCategory::Multisample: return "Multisample"_s;
                }
            }
            case InstrumentType::None: return "None"_s;
        }
    }

    bool IsSliced() const {
        ASSERT(g_is_logical_main_thread);
        if (auto i = instrument.TryGetFromTag<InstrumentType::Sampler>())
            return (*i)->instrument.category == sample_lib::SamplerCategory::Sliced;
        return false;
    }

    bool UsesTimbreLayering() const {
        ASSERT(g_is_logical_main_thread);
        switch (instrument.tag) {
            case InstrumentType::WaveformSynth: return false;
            case InstrumentType::Sampler: {
                auto const& s =
                    instrument.Get<sample_lib_server::ResourcePointer<sample_lib::LoadedInstrument>>()
                        ->instrument;
                return s.uses_timbre_layering;
            }
            case InstrumentType::None: return false;
        }
    }

    bool VolumeEnvelopeIsOn(Parameters const& params) {
        return params.BoolValue(index, LayerParamIndex::VolEnvOn) ||
               instrument.tag == InstrumentType::WaveformSynth;
    }

    Optional<sample_lib::LibraryId> LibId() const {
        ASSERT(g_is_logical_main_thread);
        if (auto sampled_inst = instrument.TryGetFromTag<InstrumentType::Sampler>())
            return (*sampled_inst)->instrument.library.id;
        return k_nullopt;
    }

    param_values::VelocityMappingMode GetVelocityMode(Parameters const& params) const {
        return params.IntValue<param_values::VelocityMappingMode>(index,
                                                                  LayerParamIndex::LegacyVelocityMapping);
    }

    clap_host const& host;
    SharedLayerParams& shared_params;

    u8 const index;
    VoiceProcessingController voice_controller;

    Array<Array<u8, sample_lib::k_max_round_robin_sequence_groups>, ToInt(sample_lib::TriggerEvent::Count)>
        rr_pos = {};

    Instrument instrument {InstrumentType::None};
    InstrumentId instrument_id {InstrumentType::None};

    InstrumentUnwrapped audio_thread_inst = InstrumentType::None;

    // Encodes possible instruments into a single atomic u64. We use the fact that the pointer's value must be
    // aligned to the type they point to, and therefore we can use unaligned numbers to represent other
    // things.
    struct DesiredInst {
        static constexpr u64 k_consumed = 1;
        void Set(WaveformType w) { value.Store(ValForWaveform(w), StoreMemoryOrder::Release); }
        void Set(sample_lib::LoadedInstrument const* i) {
            value.Store((uintptr)i, StoreMemoryOrder::Release);
        }
        void SetNone() { value.Store(0, StoreMemoryOrder::Release); }
        // The main thread releases the old instrument once IsConsumed() is true, so only call MarkConsumed()
        // once the audio thread has completely finished with the old instrument.
        u64 Peek() const { return value.Load(LoadMemoryOrder::Acquire); }
        void MarkConsumed(u64 peeked_value) {
            // If a new value has been set since peeking, it will be consumed next time.
            value.CompareExchangeStrong(peeked_value,
                                        k_consumed,
                                        RmwMemoryOrder::Release,
                                        LoadMemoryOrder::Relaxed);
        }
        static Optional<InstrumentUnwrapped> Decode(u64 v) {
            if (v == k_consumed) return k_nullopt;
            if (v == 0) return InstrumentType::None;
            for (auto const w : Range((u64)WaveformType::Count))
                if (v == ValForWaveform((WaveformType)w)) return (WaveformType)w;
            return (sample_lib::LoadedInstrument const*)v;
        }
        static constexpr u64 ValForWaveform(WaveformType w) {
            auto const v = 1 + (alignof(sample_lib::LoadedInstrument) * ((u64)w + 1));
            ASSERT_HOT(v % alignof(sample_lib::LoadedInstrument) != 0, "needs to be an invalid ptr");
            return v;
        }
        bool IsConsumed() const { return value.Load(LoadMemoryOrder::Acquire) == k_consumed; }

        Atomic<u64> value {0};
    };

    DesiredInst desired_inst {};

    f32 gain = 1;
    f32 mute_solo_gain = 1;
    OnePoleLowPassFilter<f32> gain_smoother = {};

    int midi_transpose = 0;
    f32 tune_semitone = 0;
    f32 tune_cents = 0;
    param_values::MonophonicMode monophonic_mode {};
    bool monophonic_latch {};

    bool vol_env_on_param = true;

    param_values::LfoRestartMode lfo_restart_mode {};
    param_values::LfoSyncedRate lfo_synced_time {};
    f32 lfo_unsynced_hz {};
    bool lfo_is_synced {};
    EqBands eq_bands;

    ArpeggiatorState arp_state {};

    int num_velocity_regions = 1;
    Bitset<4> active_velocity_regions {};
    CurveMap velocity_curve_map = {};
    AtomicBitset<k_num_harmony_interval_bits> harmony_intervals {};

    StereoPeakMeter peak_meter = {};

    VolumeFade inst_change_fade {};
};

void SetSilent(LayerProcessor& layer, bool state);
bool ChangeInstrumentIfNeededAndReset(LayerProcessor& layer,
                                      VoicePool& voice_pool,
                                      AudioProcessingContext const& context);
void PrepareToPlay(LayerProcessor& layer, AudioProcessingContext const& context);

struct LayerProcessResult {
    bool instrument_swapped;
    Optional<Span<f32x2>> output;
};

void ProcessLayerChanges(LayerProcessor& layer,
                         AudioProcessingContext const& context,
                         ProcessBlockChanges changes,
                         VoicePool& voice_pool);

LayerProcessResult ProcessLayer(LayerProcessor& layer,
                                AudioProcessingContext const& context,
                                VoicePool& voice_pool,
                                u32 num_frames,
                                bool start_fade_out,
                                Span<f32x2> scratch_buffer);

void ResetLayerAudioProcessing(LayerProcessor& layer);
bool LayerHasAudioActivity(LayerProcessor const& layer);

void ProcessLayersPreVoices(Span<LayerProcessor> layers,
                            AudioProcessingContext const& context,
                            VoicePool& voice_pool,
                            u32 num_frames);

void LayerApplyState(LayerProcessor& layer, StateSnapshot const& state, StateSource source);

// Walks every layer's current arp auto-rate state and host tempo to refresh
// context.shared_arp_auto_rate_shift. Pass the current block's ChangedParams (or nullptr outside
// block processing, e.g. after a reset) so newly-arrived ArpAutoRate values are picked up before
// per-layer change processing applies them. Must run before any code that resolves auto-rate.
void RecomputeSharedArpAutoRateShift(Span<LayerProcessor> layers,
                                     ChangedParams const* changed_params,
                                     AudioProcessingContext& context);

// Must run after any instrument swap: the swapped layer's anchor changes the shared shift for every layer.
void RefreshArpAutoRateAfterInstrumentSwap(Span<LayerProcessor> layers, AudioProcessingContext& context);
