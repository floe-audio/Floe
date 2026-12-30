// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/threading.hpp"
#include "base/threading/atomic_queue.hpp"
#include "base/threading/atomic_swap_buffer.hpp"

#include "shared/descriptors/constants.hpp"
#include "shared/state/instrument.hpp"

#include "dsp/adsr.hpp"
#include "dsp/audio_processing_context.hpp"
#include "dsp/bandlimited_oscillator.hpp"
#include "dsp/filters.hpp"
#include "dsp/lfo.hpp"
#include "dsp/midi.hpp"
#include "dsp/resonator.hpp"
#include "dsp/volume_fade.hpp"
#include "granular.hpp"
#include "sample_processing.hpp"

constexpr u32 k_max_num_active_voices = 256;
constexpr u32 k_num_voices = 280;
constexpr f32 k_erroneous_sample_value = 1000.0f;

struct VoiceProcessingController;

struct VoiceSoundSource {
    NON_COPYABLE(VoiceSoundSource);
    VoiceSoundSource() = default;

    bool is_active {false};

    f64 pitch_ratio = 1;
    OnePoleLowPassFilter<f64> pitch_ratio_smoother = {};
    f64 pitch_ratio_mod = 0;
    f32x2 amp = 1; // left/right

    struct SliceFrames {
        u32 start;
        u32 end;
    };

    struct SampleSource {
        sample_lib::Region const* region = nullptr;
        AudioData const* data = nullptr;
        f32 xfade_vol = 1;
        OnePoleLowPassFilter<f32> xfade_vol_smoother = {};
        PlayHead playhead {};
        Optional<SliceFrames> slice {};
        // Where non-looping forwards playback stops, if that's before the end of the sample.
        Optional<u32> end_point {};
    };

    struct WaveformSource {
        WaveformType type;
        f64 pos;
        bandlimited_osc::State bandlimited_osc_state;
    };

    using SourceData = TaggedUnion<InstrumentType,
                                   TypeAndTag<SampleSource, InstrumentType::Sampler>,
                                   TypeAndTag<WaveformSource, InstrumentType::WaveformSynth>>;

    SourceData source_data = InstrumentType::None;
};

struct VoicePool;

struct Voice {
    NON_COPYABLE_AND_MOVEABLE(Voice);

    Voice(VoicePool& p) : pool(p) {}

    VoiceProcessingController* controller = {};
    u64 time_started = 0;
    u16 id {};
    u32 frames_before_starting {};
    f32 current_gain {};

    bool is_active {false};
    bool produced_audio_this_block = false;
    bool processed_this_block = false;

    u8 num_active_voice_samples = 0;
    Array<VoiceSoundSource, k_max_num_voice_sound_sources> sound_sources {};

    VoicePool& pool;

    u16 index = 0;

    // Never change the number or order of draws from this; see the backwards-compatibility note where
    // voices start.
    u32x4 random_seed = {};
    u32x4 granular_random_seed = {};

    sv_filter::CachedHelpers filter_coeffs = {};
    // The values filter_coeffs were last computed from; negative when they've not been computed yet.
    f32 filter_coeffs_cutoff_linear = -1;
    f32 filter_coeffs_resonance = -1;
    sv_filter::Data<f32x2> filters = {};
    OnePoleLowPassFilter<f32> filter_mix_smoother = {};
    OnePoleLowPassFilter<f32> filter_linear_cutoff_smoother = {};
    OnePoleLowPassFilter<f32> filter_resonance_smoother = {};

    resonator::State resonator = {};

    //
    u7 note_num = 0;
    // Layer tune and every kind of pitch bend: how far the voice is from note_num.
    f32 pitch_semitones_from_note = 0;
    MidiChannelNote midi_key_trigger = {};

    LFO lfo = {};
    OnePoleLowPassFilter<f32> lfo_amount_smoother = {};

    OnePoleLowPassFilter<f32x2> gain_smoother;
    OnePoleLowPassFilter<f32> stereo_width_smoother = {};

    VolumeFade volume_fade;
    adsr::Processor vol_env = {};
    adsr::Processor fil_env = {};
    bool disable_vol_env = false;
    f32 note_volume_amp = 1; // Velocity-curve gain combined with any key-range fade.

    // Per-note expression from MPE member-channel messages or CLAP note expressions. The applied values
    // chase the targets with a per-block slew. track_expression is cleared at key lift so release tails
    // keep their values rather than following trailing messages on a reused MPE channel.
    bool per_note_expression_active = false;
    bool track_expression = false;
    f32 pressure_target_01 = 0;
    f32 slide_pos_target_01 = 0.5f;
    f32 pressure_01 = 0;
    f32 slide_pos_01 = 0.5f;
    f32 mpe_bend_semitones = 0; // Per-note bend from the voice's member channel, frozen at key lift.
    f32 expression_pitch_semitones = 0; // CLAP tuning expression.
    OnePoleLowPassFilter<f32> expression_gain_smoother = {};

    GrainPool grain_pool {};
    // Frames (relative to the voice's start within the block) at which the layer's shared grain clock
    // assigned this voice a grain.
    Bitset<k_block_size_max> shared_clock_spawn_frames {};
    bool awaiting_first_shared_clock_tick = false;

    // Each voice has it's own buffer, allowing us to process voices in parallel.
    Array<f32x2, k_block_size_max> buffer {};
};

struct VoiceEnvelopeMarkerForGui {
    u8 on : 1 {};
    u8 layer_index : 7 {};
    adsr::State state {};
    u16 pos {};
    u16 sustain_level {};
    u16 id {};
};

struct VoiceWaveformMarkerForGui {
    u16 position {};
    u16 intensity {};
    u8 layer_index {};
};

struct GrainMarkerForGui {
    u16 position {};
    u8 envelope {}; // Grain's current Hann envelope value (0-255), for GUI opacity.
};

// Per-voice values shown as blips on parameter controls. press/slide are the effective MPE destination
// values (0-255 mapping to the destination's 0-1 knob space), only meaningful when expression_active;
// volume_gain is the voice's note gain (velocity curve and key-range fade) combined with any MPE volume
// expression.
struct VoiceBlipMarkerForGui {
    u8 on : 1 {};
    u8 expression_active : 1 {};
    u8 layer_index : 6 {};
    u8 press_dest_value {};
    u8 slide_dest_value {};
    u8 volume_gain {};
};

struct VoiceGrainMarkersForGui {
    Array<GrainMarkerForGui, k_max_grains_per_voice> grains {};
    u16 intensity {}; // Voice gain packed into u16, same as VoiceWaveformMarkerForGui::intensity.
    u8 num_active {};
    u8 layer_index {};
};

template <typename Type>
concept ShouldSkipVoiceFunction = requires(Type function, Voice const& v) {
    { function(v) } -> Same<bool>;
};

struct SampleLogItem {
    sample_lib::Region const* region;
};

struct VoicePool {
    template <bool k_early_out_if_none_active, ShouldSkipVoiceFunction Function>
    auto EnumerateVoices(Function&& should_skip_voice) {
        struct IterableWrapper {
            struct Iterator {
                constexpr bool operator!=(Iterator const& other) const { return index != other.index; }
                constexpr void operator++() {
                    ++index;
                    while (index < k_num_voices && wrapper.should_skip_voice(wrapper.pool.voices[index]))
                        ++index;
                }
                constexpr Voice& operator*() const { return wrapper.pool.voices[index]; }

                IterableWrapper const& wrapper;
                usize index;
            };

            constexpr Iterator begin() {
                if (k_early_out_if_none_active && pool.num_active_voices.Load(LoadMemoryOrder::Relaxed) == 0)
                    return end();

                usize i = 0;
                for (; i < k_num_voices; ++i)
                    if (!should_skip_voice(pool.voices[i])) break;
                return {*this, i};
            }

            constexpr Iterator end() { return {*this, k_num_voices}; }

            VoicePool& pool;
            Function should_skip_voice;
        };

        return IterableWrapper {*this, Forward<Function>(should_skip_voice)};
    }

    auto EnumerateActiveVoices() {
        return EnumerateVoices<true>([](Voice const& v) { return !v.is_active; });
    }

    auto EnumerateActiveLayerVoices(VoiceProcessingController const& controller) {
        return EnumerateVoices<true>(
            [&controller](Voice const& v) { return !v.is_active || v.controller != &controller; });
    }

    void ForActiveSamplesInActiveVoices(auto&& f) {
        for (auto& v : voices) {
            if (v.is_active) {
                for (auto& s : v.sound_sources)
                    if (s.is_active) f(v, s);
            }
        }
    }

    void PrepareToPlay();
    void EndAllVoicesInstantly();

    u64* master_random_seed {}; // Points to AudioProcessor::master_random_seed. Audio thread only.
    f32 const* master_timbre_01 {}; // Points to SharedLayerParams::timbre_value_01. Audio thread only.
    f32 const* master_timbre_2_01 {}; // Points to SharedLayerParams::timbre_2_value_01. Audio thread only.
    f32 press_slide_slew_cutoff = 1; // Computed once per voice-block. Audio thread only.

    u64 voice_start_counter = 0;
    u16 voice_id_counter = 0;
    Atomic<u32> num_active_voices = 0;
    Array<Voice, k_num_voices> voices {MakeInitialisedArray<Voice, k_num_voices>(*this)};

    AtomicSwapBuffer<Array<VoiceWaveformMarkerForGui, k_num_voices>, true> voice_waveform_markers_for_gui {};
    AtomicSwapBuffer<Array<VoiceEnvelopeMarkerForGui, k_num_voices>, true> voice_vol_env_markers_for_gui {};
    AtomicSwapBuffer<Array<VoiceEnvelopeMarkerForGui, k_num_voices>, true> voice_fil_env_markers_for_gui {};
    AtomicSwapBuffer<Array<VoiceGrainMarkersForGui, k_num_voices>, true> grain_markers_for_gui {};
    AtomicSwapBuffer<Array<VoiceBlipMarkerForGui, k_num_voices>, true> voice_blip_markers_for_gui {};
    Array<Atomic<s16>, 128> voices_per_midi_note_for_gui {};
    Array<Atomic<s16>, k_num_layers> active_voices_per_layer_for_gui {};
    Array<Atomic<f32>, k_num_layers> last_velocity = {};

    Array<Atomic<u64>, k_num_layers> last_activated_audio_data_hash {};

    Array<SharedGrainClock, k_num_layers> shared_grain_clocks {}; // Audio thread only.

    AtomicQueue<SampleLogItem, 32> sample_log_queue {};

    struct {
        AudioProcessingContext const* audio_processing_context = nullptr;
        u32 num_frames = 0;
        bool publish_gui_markers = false;
        Array<u16, k_num_voices> task_index_to_voice_index;
        u16 num_tasks {};
        Atomic<u8> fence;
    } multithread_processing;
};

void EndVoiceInstantly(Voice& voice);
void EndVoice(Voice& voice);

void UpdateLFOWaveform(Voice& v);
void SetVoicePitch(Voice& v, f32 pitch, f32 sample_rate);
void UpdateLFOTime(Voice& v, f32 sample_rate);
void SetPan(Voice& v, f32 pan_pos);
void UpdateLoopInfo(Voice& v);

struct TimbrePositions {
    f32 timbre_01;
    f32 timbre_2_01;
};
void UpdateXfade(Voice& v, TimbrePositions positions, bool hard_set);

// Recomputes a voice's pitch from its layer's tune, pitch bend (per-note aware in MPE mode) and any
// CLAP tuning expression.
void UpdateVoicePitch(Voice& v, AudioProcessingContext const& context);

// The timbre crossfade position for a voice: the master timbre value offset by any press/slide routed
// to the Timbre destination.
f32 ExpressionAdjustedTimbre01(f32 timbre_01, Voice const& v);

struct VoiceStartParams {
    struct SamplerParams {
        struct Region {
            sample_lib::Region const* region {};
            AudioData const* audio_data {};
            f32 amp {};
        };

        f32 initial_timbre_param_value_01 {};
        f32 initial_timbre_2_param_value_01 {};
        BoundedArray<Region, k_max_num_voice_sound_sources> voice_sample_params {};
        Optional<u32> slice_start_frame {};
        Optional<u32> slice_end_frame {};
    };

    struct WaveformParams {
        WaveformType type;
        f32 amp;
    };

    using Params = TaggedUnion<InstrumentType,
                               TypeAndTag<SamplerParams, InstrumentType::Sampler>,
                               TypeAndTag<WaveformParams, InstrumentType::WaveformSynth>>;

    struct LfoStartState {
        u32 phase = 0;
        u32 random_state = 0; // 0 sentinel = "uninitialised, derive fresh from master seed"
        f32 prev_random = 0;
        f32 next_random = 0;
    };

    f32 initial_pitch;
    MidiChannelNote midi_key_trigger;
    u7 note_num;
    f32 note_vel;
    f32 note_volume_amp = 1;
    LfoStartState lfo_start_state;
    u32 num_frames_before_starting;
    Params params;
    bool disable_vol_env;
    bool track_expression;
};

void StartVoice(VoicePool& pool,
                VoiceProcessingController& voice_controller,
                VoiceStartParams const& params,
                AudioProcessingContext const& audio_processing_context);

void NoteOff(VoicePool& pool, VoiceProcessingController& controller, MidiChannelNote note);

// Ends the layer's voices that are choked by the choke groups of the regions about to start. Call it before
// starting their voice, so that voice is never choked by itself.
void ChokeVoices(VoicePool& pool,
                 VoiceProcessingController& controller,
                 Span<VoiceStartParams::SamplerParams::Region const> starting_regions,
                 f32 sample_rate);

// Fades out the layer's sounding notes for a legato note that's about to start. The volume envelope's
// release isn't used because it also shapes the last note of a phrase, where a long tail is wanted. Release
// samples are left to play out.
void CrossfadeOutVoicesForLegato(VoicePool& pool,
                                 VoiceProcessingController& controller,
                                 f32 sample_rate,
                                 f32 crossfade_ms);

// The GUI only ever sees the most recent publish, so publish_gui_markers need only be set for the last
// sub-block of a host block.
void ProcessVoices(VoicePool& pool,
                   u32 num_frames,
                   AudioProcessingContext const& context,
                   bool publish_gui_markers);

void OnThreadPoolExec(VoicePool& pool, u32 task_index);

void OnMainThread(VoicePool& pool);

void Reset(VoicePool& pool);
