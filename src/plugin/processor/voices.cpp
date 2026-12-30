// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "voices.hpp"

#include <clap/ext/thread-pool.h>

#include "base/diagnostics/tracy_wrapped.hpp"
#include "base/foundation/foundation.hpp"
#include "base/testing/test_framework.hpp"

#include "shared/app/final_binary_type.hpp"
#include "shared/descriptors/constants.hpp"
#include "shared/descriptors/param_descriptors.hpp"

#include "dsp/audio_processing_context.hpp"
#include "layer_processor.hpp"
#include "processor/effect_stereo_widen.hpp"

static void FadeOutVoicesToEnsureMaxActive(VoicePool& pool, AudioProcessingContext const& context) {
    if (pool.num_active_voices.Load(LoadMemoryOrder::Relaxed) <= k_max_num_active_voices) return;

    auto time_started = LargestRepresentableValue<u64>();
    Voice* oldest_active_voice = nullptr;
    for (auto& v : pool.EnumerateActiveVoices()) {
        if (v.time_started < time_started && !v.volume_fade.IsFadingOut()) {
            time_started = v.time_started;
            oldest_active_voice = &v;
        }
    }

    // It's possible that all the voices are fading out already.
    if (!oldest_active_voice) return;

    // Fade out this voice.
    oldest_active_voice->volume_fade.SetAsFadeOut(context.sample_rate);
}

static Voice& FindVoice(VoicePool& pool, AudioProcessingContext const& context) {
    FadeOutVoicesToEnsureMaxActive(pool, context);

    // Easy case: find an inactive voice.
    for (auto& v : pool.voices)
        if (!v.is_active) return v;

    // All the voices are active, so we do a simple algorithm to find an appropriate voice to steal: quiet and
    // old.

    // Generate an array of the voice indexes, sorted by age. Where the first index in the array is an index
    // to the oldest voice.
    Array<u16, k_num_voices> old_index_to_index;
    for (auto [i, index] : Enumerate<u16>(old_index_to_index))
        index = i;
    Sort(old_index_to_index,
         [&voices = pool.voices](u16 a, u16 b) { return voices[a].time_started < voices[b].time_started; });

    ASSERT(pool.voices[old_index_to_index[0]].time_started <=
           pool.voices[old_index_to_index[1]].time_started);

    // We loop through the oldest 1/4 of the voices and find the quietest one to steal - this will hopefully
    // have the least obvious audible effect.
    auto quietest_gain = pool.voices[old_index_to_index[0]].current_gain;
    u16 quietest_voice_index = 0;
    for (auto const old_index : Range(1uz, old_index_to_index.size / 4)) {
        auto const voice_index = old_index_to_index[old_index];
        auto& v = pool.voices[voice_index];
        if (v.current_gain < quietest_gain) {
            quietest_gain = v.current_gain;
            quietest_voice_index = voice_index;
        }
    }

    auto& result = pool.voices[quietest_voice_index];
    ASSERT(result.is_active);

    EndVoiceInstantly(result);
    return result;
}

void UpdateLFOWaveform(Voice& v) {
    LFO::Waveform waveform {};
    switch (v.controller->lfo.shape) {
        case param_values::LfoShape::Sine: waveform = LFO::Waveform::Sine; break;
        case param_values::LfoShape::Triangle: waveform = LFO::Waveform::Triangle; break;
        case param_values::LfoShape::Sawtooth: waveform = LFO::Waveform::Sawtooth; break;
        case param_values::LfoShape::Square: waveform = LFO::Waveform::Square; break;
        case param_values::LfoShape::RandomSteps: waveform = LFO::Waveform::RandomSteps; break;
        case param_values::LfoShape::RandomGlide: waveform = LFO::Waveform::RandomGlide; break;
        case param_values::LfoShape::Pluck: waveform = LFO::Waveform::Pluck; break;
        case param_values::LfoShape::PluckSharp: waveform = LFO::Waveform::PluckSharp; break;
        case param_values::LfoShape::PulseNarrow: waveform = LFO::Waveform::PulseNarrow; break;
        case param_values::LfoShape::PulseWide: waveform = LFO::Waveform::PulseWide; break;
        case param_values::LfoShape::Trapezoid: waveform = LFO::Waveform::Trapezoid; break;
        case param_values::LfoShape::Count: PanicIfReached(); break;
    }
    if (waveform != v.lfo.waveform) v.lfo.SetWaveform(waveform);
}

void UpdateLFOTime(Voice& v, f32 sample_rate) { v.lfo.SetRate(sample_rate, v.controller->lfo.time_hz); }

static f64 MidiNoteToFrequency(f64 note) { return 440.0 * Exp2((note - 69.0) / 12.0); }

struct BandlimitedWaveform {
    bandlimited_osc::Shape shape;
    f32 scale;
};

// The scales are arbitrary, as the sine's is, chosen so that each shape is about as loud as the sine. They
// must stay the same for backwards compatibility.
static Optional<BandlimitedWaveform> BandlimitedWaveformFor(WaveformType type) {
    switch (type) {
        case WaveformType::Triangle: return BandlimitedWaveform {bandlimited_osc::Shape::Triangle, 0.24f};
        case WaveformType::Saw: return BandlimitedWaveform {bandlimited_osc::Shape::Saw, 0.17f};
        case WaveformType::Square: return BandlimitedWaveform {bandlimited_osc::Shape::Square, 0.1f};
        case WaveformType::Sine:
        case WaveformType::WhiteNoiseMono:
        case WaveformType::WhiteNoiseStereo:
        case WaveformType::Count: break;
    }
    return k_nullopt;
}

inline f64 CalculatePitchRatio(int note, VoiceSoundSource const& s, f32 pitch_semitones, f32 sample_rate) {
    switch (s.source_data.tag) {
        case InstrumentType::None: {
            PanicIfReached();
            break;
        }
        case InstrumentType::Sampler: {
            auto const& sampler = s.source_data.Get<VoiceSoundSource::SampleSource>();
            auto const source_root_note = sampler.region->root_key;
            auto const source_sample_rate = (f64)sampler.data->sample_rate;
            auto const pitch_delta =
                (((f64)note + (f64)pitch_semitones + ((f64)sampler.region->audio_props.tune_cents / 100.0)) -
                 source_root_note) /
                12.0;
            auto const exp = Exp2(pitch_delta);
            auto const result = exp * source_sample_rate / (f64)sample_rate;
            return result;
        }
        case InstrumentType::WaveformSynth: {
            auto const freq = MidiNoteToFrequency((f64)note + (f64)pitch_semitones);
            auto const result = freq / (f64)sample_rate;
            return result;
        }
    }

    return 1;
}

static int RootKey(Voice const& v, VoiceSoundSource const& s) {
    int k = v.note_num;
    if (s.source_data.tag == InstrumentType::Sampler) {
        auto const& sampler = s.source_data.Get<VoiceSoundSource::SampleSource>();
        switch (sampler.region->playback.keytrack_requirement) {
            case sample_lib::KeytrackRequirement::Default:
                if (v.controller->no_key_tracking) k = sampler.region->root_key;
                break;
            case sample_lib::KeytrackRequirement::Always: break;
            case sample_lib::KeytrackRequirement::Never: k = sampler.region->root_key; break;
            case sample_lib::KeytrackRequirement::Count: PanicIfReached(); break;
        }
    }
    return k;
}

void SetVoicePitch(Voice& v, f32 pitch_semitones, f32 sample_rate) {
    v.pitch_semitones_from_note = pitch_semitones;
    for (auto& s : v.sound_sources) {
        if (!s.is_active) continue;

        s.pitch_ratio = CalculatePitchRatio(RootKey(v, s), s, pitch_semitones, sample_rate);
    }
}

// Wheel bend, per-note MPE bend and CLAP tuning expression: everything except the layer tune. Only voices
// that started as MPE notes get the per-note interpretation; enabling MPE mid-note must not reinterpret an
// existing voice's channel wheel as per-note bend.
static f32 TotalBendSemitones(Voice const& v, AudioProcessingContext const& context) {
    auto const channel = v.midi_key_trigger.channel;
    auto wheel_channel = channel;
    if (v.per_note_expression_active)
        if (auto const master = context.mpe.MasterChannelForMember(channel)) wheel_channel = *master;
    return (context.pitchwheel_position[wheel_channel] * v.controller->pitch_bend_range_semitones) +
           v.mpe_bend_semitones + v.expression_pitch_semitones;
}

void UpdateVoicePitch(Voice& v, AudioProcessingContext const& context) {
    auto const channel = v.midi_key_trigger.channel;
    if (v.per_note_expression_active && v.track_expression && context.mpe.IsMemberChannel(channel))
        v.mpe_bend_semitones =
            context.pitchwheel_position[channel] * context.mpe.PerNoteBendRangeSemitones(channel);
    SetVoicePitch(v, v.controller->tune_semitones + TotalBendSemitones(v, context), context.sample_rate);
}

static f32 SlideBipolar(Voice const& v) { return (v.slide_pos_01 * 2) - 1; }

// Combined press/slide contribution for an additively-applied destination.
static f32 ExpressionOffset(Voice const& v, param_values::MpeDestination destination) {
    if (!v.per_note_expression_active) return 0;
    auto const& mpe = v.controller->mpe;
    f32 offset = 0;
    if (mpe.press_dest == destination) offset += mpe.press_amount * v.pressure_01;
    if (mpe.slide_dest == destination) offset += mpe.slide_amount * SlideBipolar(v);
    return offset;
}

f32 ExpressionAdjustedTimbre01(f32 timbre_01, Voice const& v) {
    return Clamp01(timbre_01 + ExpressionOffset(v, param_values::MpeDestination::Timbre));
}

static f32 ExpressionAdjustedLfoAmount(Voice const& v) {
    return Clamp(v.controller->lfo.amount + ExpressionOffset(v, param_values::MpeDestination::LfoAmount),
                 -1.0f,
                 1.0f);
}

static f32 ExpressionVolumeGain(Voice const& v) {
    if (!v.per_note_expression_active) return 1;
    auto const& mpe = v.controller->mpe;
    f32 gain = 1;
    if (mpe.press_dest == param_values::MpeDestination::Volume)
        gain *= Clamp01(mpe.press_amount >= 0 ? 1 - (mpe.press_amount * (1 - v.pressure_01))
                                              : 1 + (mpe.press_amount * v.pressure_01));
    if (mpe.slide_dest == param_values::MpeDestination::Volume)
        gain *= Clamp01(mpe.slide_amount >= 0 ? 1 - (mpe.slide_amount * (1 - v.slide_pos_01))
                                              : 1 + (mpe.slide_amount * v.slide_pos_01));
    // Cubed to match the volume slider's cube-law projection: expression then scales the effective
    // slider position linearly, inheriting its perceptual curve.
    return gain * gain * gain;
}

static f32 EffectiveMpeDestinationValueForGui(Voice const& v, param_values::MpeDestination dest) {
    switch (dest) {
        case param_values::MpeDestination::Off: break;
        case param_values::MpeDestination::Volume: return Clamp01(ExpressionVolumeGain(v));
        case param_values::MpeDestination::Filter:
            return Clamp01(v.controller->sv_filter_cutoff_linear +
                           ExpressionOffset(v, param_values::MpeDestination::Filter));
        case param_values::MpeDestination::Timbre:
            return ExpressionAdjustedTimbre01(*v.pool.master_timbre_01, v);
        case param_values::MpeDestination::LfoAmount: return (ExpressionAdjustedLfoAmount(v) + 1) / 2;
        case param_values::MpeDestination::Count: break;
    }
    return 0;
}

// A layer is silent outside its range on the axis. Inside, it fades in across its overlap with a layer that
// starts below it, or out across its overlap with one that starts above it. Library loading checks that the
// layers sounding with it only give it one such range to fade against.
static f32
TimbreAxisGain(Voice const& v, sample_lib::Region const& region, sample_lib::TimbreAxis axis, f32 knob_pos) {
    auto const range = TRY_OPT_OR(sample_lib::TimbreRange(region, axis), return 1.0f);
    if (knob_pos < range.start || knob_pos >= range.end) return 0;

    for (auto const& s : v.sound_sources) {
        if (!s.is_active) continue;
        auto const other = s.source_data.TryGet<VoiceSoundSource::SampleSource>();
        if (!other) continue;
        auto const other_range = TRY_OPT_OR(sample_lib::TimbreRange(*other->region, axis), continue);
        if (other_range == range) continue;
        if (knob_pos < other_range.start || knob_pos >= other_range.end) continue;

        ASSERT_HOT(other_range.start != range.start);
        auto const overlap_low = Max(range.start, other_range.start);
        auto const overlap_high = Min(range.end, other_range.end);
        ASSERT_HOT(overlap_high > overlap_low);
        auto const pos = (knob_pos - overlap_low) / (f32)(overlap_high - overlap_low);
        ASSERT_HOT(pos >= 0 && pos <= 1);
        return QuarterSineFade(other_range.start < range.start ? pos : 1 - pos);
    }
    return 1;
}

void UpdateXfade(Voice& v, TimbrePositions positions, bool hard_set) {
    auto set_xfade_smoother = [&](VoiceSoundSource::SampleSource& s, f32 val) {
        // QuarterSineFade's polynomial approximation can overshoot [0, 1] by ~2.5e-5.
        ASSERT(val >= -0.001f && val <= 1.001f);
        s.xfade_vol = Clamp01(val);
        if (hard_set) s.xfade_vol_smoother.Reset();
    };

    auto const knob_pos = positions.timbre_01 * 99;

    // The calculation below for one dimension is fixed for backwards compatibility, so layers of a second
    // dimension get their own.
    auto const has_second_dimension = ({
        bool result = false;
        for (auto const& s : v.sound_sources) {
            if (!s.is_active) continue;
            auto const sampler = s.source_data.TryGet<VoiceSoundSource::SampleSource>();
            if (sampler && sampler->region->timbre_layering.layer_range_2) result = true;
        }
        result;
    });
    if (has_second_dimension) {
        auto const knob_2_pos = positions.timbre_2_01 * 99;
        for (auto& s : v.sound_sources) {
            if (!s.is_active) continue;
            auto const sampler = s.source_data.TryGet<VoiceSoundSource::SampleSource>();
            if (!sampler) continue;
            set_xfade_smoother(
                *sampler,
                TimbreAxisGain(v, *sampler->region, sample_lib::TimbreAxis::First, knob_pos) *
                    TimbreAxisGain(v, *sampler->region, sample_lib::TimbreAxis::Second, knob_2_pos));
        }
        return;
    }

    VoiceSoundSource::SampleSource* voice_sample_1 = nullptr;
    VoiceSoundSource::SampleSource* voice_sample_2 = nullptr;

    for (auto& s : v.sound_sources) {
        if (!s.is_active) continue;
        if (s.source_data.tag != InstrumentType::Sampler) continue;
        auto& sampler = s.source_data.Get<VoiceSoundSource::SampleSource>();

        if (auto const r = sampler.region->timbre_layering.layer_range) {
            if (knob_pos >= r->start && knob_pos < r->end) {
                // NOTE: we don't handle the case if there is more than 2 overlapping regions. We should
                // ensure we can't get this point of the code with that being the case.
                if (!voice_sample_1)
                    voice_sample_1 = &sampler;
                else
                    voice_sample_2 = &sampler;
            } else {
                set_xfade_smoother(sampler, 0);
            }
        } else {
            set_xfade_smoother(sampler, 1);
        }
    }

    if (voice_sample_1 && !voice_sample_2)
        set_xfade_smoother(*voice_sample_1, 1);
    else if (voice_sample_1 && voice_sample_2) {
        if (voice_sample_2->region->timbre_layering.layer_range->start <
            voice_sample_1->region->timbre_layering.layer_range->start)
            Swap(voice_sample_1, voice_sample_2);
        auto const& r1 = *voice_sample_1->region->timbre_layering.layer_range;
        auto const& r2 = *voice_sample_2->region->timbre_layering.layer_range;
        auto const overlap_low = r2.start;
        auto const overlap_high = r1.end;
        ASSERT(overlap_high > overlap_low);
        auto const overlap_size = overlap_high - overlap_low;
        auto const pos = (knob_pos - overlap_low) / (f32)overlap_size;
        ASSERT(pos >= 0 && pos <= 1);
        set_xfade_smoother(*voice_sample_1, QuarterSineFade(1 - pos));
        set_xfade_smoother(*voice_sample_2, QuarterSineFade(pos));
    }
}

static Optional<BoundsCheckedLoop> ConfigureLoop(param_values::LoopMode desired_mode,
                                                 sample_lib::Region::Loop const& region_loop,
                                                 u32 num_frames,
                                                 VoiceProcessingController::Loop const& custom_loop) {
    if (region_loop.builtin_loop) {
        auto result = CreateBoundsCheckedLoop(*region_loop.builtin_loop, num_frames);

        switch (desired_mode) {
            case param_values::LoopMode::InstrumentDefault: return result;
            case param_values::LoopMode::BuiltInLoopStandard:
                if (!region_loop.builtin_loop->lock_mode) result.mode = sample_lib::LoopMode::Standard;
                return result;
            case param_values::LoopMode::BuiltInLoopPingPong:
                if (!region_loop.builtin_loop->lock_mode) result.mode = sample_lib::LoopMode::PingPong;
                return result;
            case param_values::LoopMode::None:
                if (region_loop.loop_requirement == sample_lib::LoopRequirement::AlwaysLoop) return result;
                return k_nullopt;
            case param_values::LoopMode::Standard:
            case param_values::LoopMode::PingPong: {
                if (region_loop.builtin_loop->lock_loop_points) return result;
                break;
            }
            case param_values::LoopMode::Count: PanicIfReached(); break;
        }
    }

    switch (desired_mode) {
        case param_values::LoopMode::InstrumentDefault:
        case param_values::LoopMode::BuiltInLoopStandard:
        case param_values::LoopMode::BuiltInLoopPingPong:
        case param_values::LoopMode::None: {
            if (region_loop.loop_requirement == sample_lib::LoopRequirement::AlwaysLoop) {
                // This is a legacy option: we have to enforce some kind of looping behaviour.
                auto const n = (f32)num_frames;
                return CreateBoundsCheckedLoop(
                    {
                        .start_frame = 0,
                        .end_frame = (s64)(0.9f * n),
                        .crossfade_frames = (u32)(0.1f * n),
                        .mode = sample_lib::LoopMode::Standard,
                    },
                    num_frames);
            }
            return k_nullopt;
        }
        case param_values::LoopMode::Standard:
        case param_values::LoopMode::PingPong: {
            auto const n = (f32)num_frames;

            return CreateBoundsCheckedLoop(
                {
                    .start_frame = (s64)(custom_loop.start * n),
                    .end_frame = (s64)(custom_loop.end * n),
                    .crossfade_frames = (u32)(custom_loop.crossfade_size * n),
                    .mode = (desired_mode == param_values::LoopMode::PingPong)
                                ? sample_lib::LoopMode::PingPong
                                : sample_lib::LoopMode::Standard,
                },
                num_frames);

            break;
        }
        case param_values::LoopMode::Count: break;
    }

    return k_nullopt;
}

static f64 EffectiveStartOffset(f32 sample_offset_01, u32 start_offset_frames, u32 num_frames) {
    return Max<f64>((f64)sample_offset_01 * (f64)(num_frames - 1),
                    Min<f64>((f64)(num_frames - 1), (f64)start_offset_frames));
}

static Optional<BoundsCheckedLoop> LoopForSource(VoiceProcessingController const& controller,
                                                 VoiceSoundSource::SampleSource const& sampler) {
    return controller.vol_env_on ? ConfigureLoop(controller.loop_mode,
                                                 sampler.region->loop,
                                                 sampler.data->num_frames,
                                                 controller.loop)
                                 : k_nullopt;
}

void UpdateLoopInfo(Voice& v) {
    for (auto& s : v.sound_sources) {
        if (!s.is_active) continue;
        if (s.source_data.tag != InstrumentType::Sampler) continue;

        auto& sampler = s.source_data.Get<VoiceSoundSource::SampleSource>();
        if (sample_lib::IsOneShotTriggerEvent(sampler.region->trigger.trigger_event)) continue;

        UpdatePlayhead(sampler.playhead,
                       LoopForSource(*v.controller, sampler),
                       v.controller->reverse,
                       sampler.data->num_frames);
    }
}

// Degree-3 approximation of f(x) = sin(x * pi/2)^2 (half-Hann rise) on [0, 1].
// Generated by lolremez:
//   lolremez --float -d 3 -r "0:1" "sin(x*pi/2)^2"
//   p(x) = ((-2.2102317*x + 3.3153475)*x - 1.0960758e-1)*x + 2.2458674e-3
// Estimated max error: 2.2458674e-3.
// Used for grain envelopes: has zero first derivative at both endpoints, giving
// Hann-window-like spectral properties (-18 dB/oct sidelobe rolloff) and reducing
// clicks on short grains compared to the simpler QuarterSineFade.
ALWAYS_INLINE auto HannRise(ScalarOrVectorFloat auto x) {
    using T = UnderlyingTypeOfVecOrScalar<decltype(x)>;
    auto u = x * T(-2.2102318f);
    u = (u + T(3.3153474f)) * x;
    u = (u + T(-0.10960758f)) * x;
    return u + T(0.0022458674f);
}

// Grain envelope value: Hann-shaped rise/fall combined with any steal fade-out, at a given phase.
ALWAYS_INLINE auto GrainEnvelope(ScalarOrVectorFloat auto phase,
                                 ScalarOrVectorFloat auto inv_fade,
                                 ScalarOrVectorFloat auto steal_fade) {
    auto const rise = Clamp01(phase * inv_fade);
    auto const fall = Clamp01((decltype(phase)(1) - phase) * inv_fade);
    return HannRise(rise) * HannRise(fall) * Max(steal_fade, decltype(steal_fade)(0));
}

// SIMD version where 2 pan positions are processed at once.
// The result is a vector of 4 floats: {left 1, right 1, left 2, right 2}.
// Constant power pan law (AKA -3dB centre).
// pan_pos is in [-1, 1] where -1 is hard left and 1 is hard right.
inline f32x4 EqualPanGains2(f32x2 pan_pos) {
    auto const half_pos = pan_pos * 0.5f;
    auto const right = QuarterSineFade(half_pos + 0.5f);
    auto const left = QuarterSineFade(0.5f - half_pos);
    ASSERT_HOT(All(left >= -0.00001f) && All(right >= -0.00001f));

    return __builtin_shufflevector(left, right, 0, 2, 1, 3);
}

// Unity at centre so that unpanned regions are unchanged.
static f32x2 RegionBalanceGains(f32 pan) {
    ASSERT(pan >= -1 && pan <= 1);
    return {Min(1.0f, 1.0f - pan), Min(1.0f, 1.0f + pan)};
}

enum class FixedSeedDomain : u8 { Granular, Lfo };

struct FixedSeedArgs {
    param_values::VariationMode mode;
    u8 seed;
    u7 note;
    FixedSeedDomain domain;
};

// Local state only: drawing from the master seed for a fixed seed would shift every later draw.
static u64 FixedSeedRandomState(FixedSeedArgs const& args) {
    ASSERT(args.mode != param_values::VariationMode::DifferentOnEveryNote);
    u64 state = ((u64)args.domain << 16) | ((u64)args.seed << 8);
    if (args.mode == param_values::VariationMode::IdenticalOnEachKey) state |= (u64)args.note + 1;
    return state;
}

void StartVoice(VoicePool& pool,
                VoiceProcessingController& voice_controller,
                VoiceStartParams const& params,
                AudioProcessingContext const& audio_processing_context) {
    auto& voice = FindVoice(pool, audio_processing_context);

    auto const sample_rate = audio_processing_context.sample_rate;
    ASSERT(sample_rate != 0);

    // Derive this voice's random seed from the master seed for reproducible randomness.
    //
    // Backwards compatibility: DAW projects rely on a seed reproducing the same performance across Floe
    // versions, so the number and order of draws from the master seed and the voice's seed must never
    // change. A new feature that needs randomness should derive its own seed by hashing a value that's
    // already drawn, not by drawing again. A feature that overrides randomness (such as a fixed seed) must
    // still make the usual draws and replace the results, otherwise every later draw shifts.
    ASSERT(pool.master_random_seed);
    {
        auto const s1 = RandomU64(*pool.master_random_seed);
        auto const s2 = RandomU64(*pool.master_random_seed);
        // `| 1u` to ensure non-zero.
        voice.random_seed = {
            (u32)s1 | 1u,
            (u32)(s1 >> 32) | 1u,
            (u32)s2 | 1u,
            (u32)(s2 >> 32) | 1u,
        };
    }

    voice.granular_random_seed = ({
        u32x4 seed;
        switch (voice_controller.granular.variation_mode) {
            case param_values::VariationMode::DifferentOnEveryNote: seed = voice.random_seed; break;
            case param_values::VariationMode::IdenticalOnAllNotes:
            case param_values::VariationMode::IdenticalOnEachKey: {
                auto state = FixedSeedRandomState({
                    .mode = voice_controller.granular.variation_mode,
                    .seed = voice_controller.granular.seed,
                    .note = params.midi_key_trigger.note,
                    .domain = FixedSeedDomain::Granular,
                });
                auto const s1 = RandomU64(state);
                auto const s2 = RandomU64(state);
                seed = {
                    (u32)s1 | 1u,
                    (u32)(s1 >> 32) | 1u,
                    (u32)s2 | 1u,
                    (u32)(s2 >> 32) | 1u,
                };
                break;
            }
            case param_values::VariationMode::Count: PanicIfReached();
        }
        seed;
    });

    voice.controller = &voice_controller;
    voice.lfo.phase = params.lfo_start_state.phase;

    // Drawn even when inheriting: whether a previous voice is still sounding can differ between block sizes
    // (voices end at the end of a block), so it mustn't change the number of draws.
    auto const fresh_lfo_random_state = (u32)RandomU64(*pool.master_random_seed) | 1u;

    if (params.lfo_start_state.random_state != 0) {
        // Free-mode: inherit random state from a previously active voice in this layer
        // so the random sequence feels continuous across overlapping notes.
        voice.lfo.random_state = params.lfo_start_state.random_state;
        voice.lfo.prev_random = params.lfo_start_state.prev_random;
        voice.lfo.next_random = params.lfo_start_state.next_random;
    } else {
        // Retrigger or first voice: derive a fresh seed deterministically from the master
        // seed so reproducibility (Reset on Transport / Reset Keyswitch / Seed) extends to
        // random LFO waveforms. Bootstrap next_random so the very first cycle has a target.
        voice.lfo.random_state = fresh_lfo_random_state;
        switch (voice_controller.lfo.variation_mode) {
            case param_values::VariationMode::DifferentOnEveryNote: break;
            case param_values::VariationMode::IdenticalOnAllNotes:
            case param_values::VariationMode::IdenticalOnEachKey: {
                auto state = FixedSeedRandomState({
                    .mode = voice_controller.lfo.variation_mode,
                    .seed = voice_controller.lfo.seed,
                    .note = params.midi_key_trigger.note,
                    .domain = FixedSeedDomain::Lfo,
                });
                voice.lfo.random_state = (u32)RandomU64(state) | 1u;
                break;
            }
            case param_values::VariationMode::Count: PanicIfReached();
        }
        voice.lfo.prev_random = 0;
        voice.lfo.next_random = voice.lfo.NextRandomBipolar();
    }

    UpdateLFOWaveform(voice);
    UpdateLFOTime(voice, audio_processing_context.sample_rate);

    voice.volume_fade.ForceSetFullVolume();
    voice.vol_env.Reset();
    voice.vol_env.Gate(true);
    voice.disable_vol_env = params.disable_vol_env;
    voice.note_volume_amp = params.note_volume_amp;
    voice.fil_env.Reset();
    voice.fil_env.Gate(true);
    voice.time_started = voice.pool.voice_start_counter++;
    voice.id = voice.pool.voice_id_counter++;
    voice.midi_key_trigger = params.midi_key_trigger;
    voice.note_num = params.note_num;
    voice.frames_before_starting = params.num_frames_before_starting;
    voice.awaiting_first_shared_clock_tick = true;
    voice.filters = {};
    voice.filter_coeffs_cutoff_linear = -1;
    voice.filter_coeffs_resonance = -1;
    voice.gain_smoother.prev_output = 0.0f;
    voice.filter_linear_cutoff_smoother.Reset();
    voice.filter_mix_smoother.Reset();
    voice.filter_resonance_smoother.Reset();
    voice.stereo_width_smoother.Reset();
    voice.lfo_amount_smoother.Reset();

    voice.track_expression = params.track_expression;
    voice.per_note_expression_active =
        audio_processing_context.mpe.IsMemberChannel(params.midi_key_trigger.channel);
    if (voice.per_note_expression_active) {
        // The MPE spec requires controllers to send a note's initial press/slide/bend before the note-on.
        auto const channel = params.midi_key_trigger.channel;
        voice.pressure_01 = audio_processing_context.mpe.pressure_01[channel];
        voice.slide_pos_01 = audio_processing_context.mpe.slide_01[channel];
        voice.mpe_bend_semitones = audio_processing_context.pitchwheel_position[channel] *
                                   audio_processing_context.mpe.PerNoteBendRangeSemitones(channel);
    } else {
        voice.pressure_01 = 0;
        voice.slide_pos_01 = 0.5f;
        voice.mpe_bend_semitones = 0;
    }
    voice.pressure_target_01 = voice.pressure_01;
    voice.slide_pos_target_01 = voice.slide_pos_01;
    voice.expression_pitch_semitones = 0;
    voice.expression_gain_smoother.Reset();

    // params.initial_pitch is the layer tune; add the current pitch bend so notes start in tune with a
    // wheel that's already displaced.
    auto const initial_pitch = params.initial_pitch + TotalBendSemitones(voice, audio_processing_context);
    voice.pitch_semitones_from_note = initial_pitch;

    // Seeded by the note alone, so a note sounds the same every time it's played.
    resonator::Start(voice.resonator,
                     voice_controller.resonator,
                     Hash(Array {(u8)voice.note_num, voice_controller.layer_index}.Items()));

    switch (params.params.tag) {
        case InstrumentType::None: {
            PanicIfReached();
            break;
        }
        case InstrumentType::Sampler: {
            auto const& sampler = params.params.Get<VoiceStartParams::SamplerParams>();
            voice.num_active_voice_samples = (u8)sampler.voice_sample_params.size;
            for (auto const i : Range(sampler.voice_sample_params.size)) {
                auto& s = voice.sound_sources[i];
                auto const& s_params = sampler.voice_sample_params[i];

                s.is_active = true;
                s.amp = s_params.amp * (f32)DbToAmpApprox((f64)s_params.region->audio_props.gain_db) *
                        RegionBalanceGains(s_params.region->audio_props.pan);

                s.source_data = VoiceSoundSource::SampleSource {};
                auto& s_sampler = s.source_data.Get<VoiceSoundSource::SampleSource>();

                s_sampler.region = s_params.region;
                s_sampler.data = s_params.audio_data;
                ASSERT(s_sampler.data != nullptr);

                s.pitch_ratio = CalculatePitchRatio(RootKey(voice, s), s, initial_pitch, sample_rate);
                s.pitch_ratio_smoother.Reset();

                if (sampler.slice_start_frame) {
                    auto const num_frames = s_sampler.data->num_frames;
                    auto slice_start = Min(*sampler.slice_start_frame, num_frames - 1);
                    auto slice_end = Min(sampler.slice_end_frame.ValueOr(num_frames), num_frames);

                    if (voice_controller.reverse) {
                        auto const inv_start = num_frames - slice_end;
                        auto const inv_end = num_frames - slice_start;
                        slice_start = inv_start;
                        slice_end = inv_end;
                    }

                    s_sampler.slice = VoiceSoundSource::SliceFrames {.start = slice_start, .end = slice_end};
                    ResetPlayhead(s_sampler.playhead,
                                  (f64)slice_start,
                                  k_nullopt,
                                  voice_controller.reverse,
                                  num_frames);
                } else if (voice_controller.play_mode == param_values::PlayMode::GranularFixed &&
                           !sample_lib::IsOneShotTriggerEvent(s_params.region->trigger.trigger_event)) {
                    // GranularFixed ignores loops and sample offset; position is user-controlled.
                    // One-shot (release) samples use the standard playback path instead.
                    ResetPlayhead(s_sampler.playhead,
                                  0,
                                  k_nullopt,
                                  voice_controller.reverse,
                                  s_sampler.data->num_frames);
                } else {
                    auto const num_frames = s_sampler.data->num_frames;
                    auto const is_one_shot =
                        sample_lib::IsOneShotTriggerEvent(s_params.region->trigger.trigger_event);

                    // One-shot samples never loop: with no envelope to end them, a loop would sustain
                    // them forever.
                    auto const loop = ({
                        Optional<BoundsCheckedLoop> l {};
                        if (!is_one_shot) l = LoopForSource(voice_controller, s_sampler);
                        l;
                    });

                    auto const offs = ({
                        auto o = EffectiveStartOffset(voice_controller.sample_offset_01,
                                                      s_params.region->audio_props.start_offset_frames,
                                                      num_frames);
                        auto const end_frame =
                            Min(s_params.region->audio_props.end_frame.ValueOr(num_frames), num_frames);
                        if (end_frame != num_frames &&
                            (!IsGranular(voice_controller.play_mode) || is_one_shot)) {
                            if (!voice_controller.reverse) {
                                if (o < (f64)end_frame) s_sampler.end_point = end_frame;
                            } else if (!loop) {
                                o = Max(o, (f64)(num_frames - end_frame));
                            }
                        }
                        o;
                    });

                    ResetPlayhead(s_sampler.playhead,
                                  offs,
                                  loop,
                                  voice_controller.reverse,
                                  s_sampler.data->num_frames);
                }
            }
            for (u32 i = voice.num_active_voice_samples; i < k_max_num_voice_sound_sources; ++i)
                voice.sound_sources[i].is_active = false;

            UpdateXfade(
                voice,
                {
                    .timbre_01 = ExpressionAdjustedTimbre01(sampler.initial_timbre_param_value_01, voice),
                    .timbre_2_01 = sampler.initial_timbre_2_param_value_01,
                },
                true);

            if (IsGranular(voice_controller.play_mode)) voice.grain_pool.Reset(sample_rate);

            if (sampler.voice_sample_params.size) {
                if (sampler.voice_sample_params[0].region->trigger.trigger_event ==
                    sample_lib::TriggerEvent::NoteOn)
                    pool.last_activated_audio_data_hash[voice_controller.layer_index].Store(
                        sampler.voice_sample_params[0].audio_data->hash,
                        StoreMemoryOrder::Relaxed);
            }

            if (g_final_binary_type == FinalBinaryType::Standalone) {
                BoundedArray<SampleLogItem, k_max_num_voice_sound_sources> sample_log_items;
                for (auto const& s : voice.sound_sources) {
                    if (!s.is_active) continue;
                    Append(sample_log_items,
                           SampleLogItem {
                               .region = s.source_data.Get<VoiceSoundSource::SampleSource>().region,
                           });
                }
                pool.sample_log_queue.Push(sample_log_items);
                audio_processing_context.host.request_callback(&audio_processing_context.host);
            }

            break;
        }
        case InstrumentType::WaveformSynth: {
            auto const& waveform = params.params.Get<VoiceStartParams::WaveformParams>();
            voice.num_active_voice_samples = 1;
            for (u32 i = voice.num_active_voice_samples; i < k_max_num_voice_sound_sources; ++i)
                voice.sound_sources[i].is_active = false;

            auto& s = voice.sound_sources[0];
            s.is_active = true;
            s.amp = waveform.amp;
            s.source_data = VoiceSoundSource::WaveformSource {
                .type = waveform.type,
                .pos = 0,
                .bandlimited_osc_state = ({
                    bandlimited_osc::State state {};
                    if (auto const bandlimited = BandlimitedWaveformFor(waveform.type))
                        state = bandlimited_osc::InitialState(bandlimited->shape);
                    state;
                }),
            };
            s.pitch_ratio = CalculatePitchRatio(voice.note_num, s, initial_pitch, sample_rate);
            s.pitch_ratio_smoother.Reset();

            break;
        }
    }

    voice.is_active = true;
    voice.pool.num_active_voices.FetchAdd(1, RmwMemoryOrder::Relaxed);
    voice.pool.voices_per_midi_note_for_gui[voice.midi_key_trigger.note].FetchAdd(1, RmwMemoryOrder::Relaxed);
    voice.pool.active_voices_per_layer_for_gui[voice.controller->layer_index].FetchAdd(
        1,
        RmwMemoryOrder::Relaxed);
    voice.pool.last_velocity[voice.controller->layer_index].Store(params.note_vel, StoreMemoryOrder::Relaxed);
}

void OnMainThread(VoicePool& pool) {
    if (g_final_binary_type == FinalBinaryType::Standalone) {
        auto const items = pool.sample_log_queue.PopAll();
        if (items.size) {
            auto const time = TimePoint::Now();
            for (auto const& item : items) {
                StdPrintF(StdStream::Err,
                          "Region triggered. Root {} ({}), {}, {}, time {}\n",
                          item.region->root_key,
                          NoteName(CheckedCast<u7>(item.region->root_key)),
                          item.region->path,
                          item.region->trigger.trigger_event,
                          time.Raw());
            }
        }
    }
}

void EndVoiceInstantly(Voice& voice) {
    ASSERT(voice.is_active);
    voice.pool.num_active_voices.FetchSub(1, RmwMemoryOrder::Relaxed);
    voice.pool.voices_per_midi_note_for_gui[voice.midi_key_trigger.note].FetchSub(1, RmwMemoryOrder::Relaxed);
    voice.pool.active_voices_per_layer_for_gui[voice.controller->layer_index].FetchSub(
        1,
        RmwMemoryOrder::Relaxed);
    voice.is_active = false;

    voice.grain_pool.DeactivateAllGrains();
}

void EndVoice(Voice& voice) {
    ASSERT(voice.is_active);
    voice.vol_env.Gate(false);
    voice.fil_env.Gate(false);
}

void VoicePool::EndAllVoicesInstantly() {
    for (auto& v : EnumerateActiveVoices())
        EndVoiceInstantly(v);
}

void VoicePool::PrepareToPlay() {
    bandlimited_osc::EnsureTablesBuilt();
    decltype(Voice::index) index = 0;
    for (auto& v : voices)
        v.index = index++;
}

void NoteOff(VoicePool& pool, VoiceProcessingController& controller, MidiChannelNote note) {
    for (auto& v : pool.voices)
        if (v.is_active && v.midi_key_trigger == note && &controller == v.controller) {
            v.track_expression = false;
            EndVoice(v);
        }
}

static bool IsChokedBy(Voice const& voice,
                       Span<VoiceStartParams::SamplerParams::Region const> starting_regions) {
    for (auto const& s : voice.sound_sources) {
        if (!s.is_active) continue;
        auto const sampler = s.source_data.TryGet<VoiceSoundSource::SampleSource>();
        if (!sampler) continue;
        auto const choked_by_group = sampler->region->trigger.choked_by_group;
        if (!choked_by_group) continue;
        for (auto const& starting : starting_regions)
            if (starting.region->trigger.choke_group == choked_by_group) return true;
    }
    return false;
}

void ChokeVoices(VoicePool& pool,
                 VoiceProcessingController& controller,
                 Span<VoiceStartParams::SamplerParams::Region const> starting_regions,
                 f32 sample_rate) {
    for (auto& v : pool.EnumerateActiveLayerVoices(controller)) {
        if (!IsChokedBy(v, starting_regions)) continue;
        v.volume_fade.SetAsFadeOutIfNotAlready(sample_rate, 5);
    }
}

void CrossfadeOutVoicesForLegato(VoicePool& pool,
                                 VoiceProcessingController& controller,
                                 f32 sample_rate,
                                 f32 crossfade_ms) {
    ASSERT(crossfade_ms > 0);
    for (auto& v : pool.EnumerateActiveLayerVoices(controller)) {
        if (v.disable_vol_env) continue;
        v.volume_fade.SetAsFadeOutIfNotAlready(sample_rate, crossfade_ms);
    }
}

static u32 GrainLengthSamples(VoiceProcessingController const& ctrl, f32 sample_rate) {
    return Max(1u, (u32)(ctrl.granular.length_ms * 0.001f * sample_rate));
}

// Spawn interval is relative to grain length: density 0 = end-to-end, density 1 = lots of overlap.
static f32 GrainSpawnIntervalRatio(f32 density) {
    constexpr f32 k_max_density_ratio = 1.0f;
    constexpr f32 k_min_density_ratio = 0.02f;
    constexpr f32 k_density_curve_exponent = 0.15f;
    auto const t = Pow(density, k_density_curve_exponent);
    return k_max_density_ratio + (t * (k_min_density_ratio - k_max_density_ratio));
}

static bool IsGranularSampleSource(VoiceSoundSource const& s) {
    return s.is_active && s.source_data.tag == InstrumentType::Sampler &&
           !sample_lib::IsOneShotTriggerEvent(
               s.source_data.Get<VoiceSoundSource::SampleSource>().region->trigger.trigger_event);
}

struct VoiceProcessor {
    enum class VoiceBlockResult : u8 {
        Continue,
        End,
    };

    static void Process(Voice& voice,
                        AudioProcessingContext const& audio_context,
                        u32 num_frames,
                        bool publish_gui_markers) {
        ZoneNamedN(process, "Voice Process", true);
        ZoneTextVF(process, "Voice %u", voice.index);
        ASSERT_HOT(voice.is_active);
        ASSERT_HOT(!voice.processed_this_block);

        voice.processed_this_block = true;

        if (voice.per_note_expression_active && voice.track_expression) {
            auto const cutoff = voice.pool.press_slide_slew_cutoff;
            voice.pressure_01 += cutoff * (voice.pressure_target_01 - voice.pressure_01);
            voice.slide_pos_01 += cutoff * (voice.slide_pos_target_01 - voice.slide_pos_01);

            auto const& mpe = voice.controller->mpe;
            if (mpe.press_dest == param_values::MpeDestination::Timbre ||
                mpe.slide_dest == param_values::MpeDestination::Timbre) {
                UpdateXfade(voice,
                            {
                                .timbre_01 = ExpressionAdjustedTimbre01(*voice.pool.master_timbre_01, voice),
                                .timbre_2_01 = *voice.pool.master_timbre_2_01,
                            },
                            false);
            }
        }

        auto output = Span<f32x2> {voice.buffer.data, num_frames};
        Fill(output, 0.0f);

        if (voice.frames_before_starting != 0) {
            auto const silent_frames = Min(num_frames, voice.frames_before_starting);
            voice.frames_before_starting -= silent_frames;
            output.RemovePrefix(silent_frames);
        }

        Array<f32, k_block_size_max> lfo_amounts_buffer;
        auto lfo_amounts = Span<f32> {lfo_amounts_buffer}.SubSpan(0, num_frames);
        FillLfoBuffer(voice, lfo_amounts, audio_context);

        FillBufferWithSampleData(voice, output, lfo_amounts, audio_context);

        ApplyResonator(voice, output, lfo_amounts, audio_context);

        auto const block_result = ApplyGain(voice, output, lfo_amounts, audio_context);
        ApplyFilter(voice, output, lfo_amounts, audio_context);

        if (publish_gui_markers) {
            // Sampler voices report their playhead; a waveform voice has none, so it reports its pitch
            // across the MIDI note range instead.
            f64 position_for_gui = {};
            for (auto const& s : voice.sound_sources) {
                if (!s.is_active) continue;
                switch (s.source_data.tag) {
                    case InstrumentType::None: break;
                    case InstrumentType::Sampler: {
                        auto const& sampler = s.source_data.Get<VoiceSoundSource::SampleSource>();
                        if (sample_lib::IsOneShotTriggerEvent(sampler.region->trigger.trigger_event))
                            continue;
                        position_for_gui = sampler.playhead.RealFramePos(sampler.data->num_frames)
                                               .ValueOr(sampler.data->num_frames) /
                                           (f64)sampler.data->num_frames;
                        break;
                    }
                    case InstrumentType::WaveformSynth: {
                        auto const frequency = (f32)(s.pitch_ratio * (f64)audio_context.sample_rate);
                        position_for_gui = (f64)FrequencyToMidiNote(frequency) / 127.0;
                        break;
                    }
                }
            }

            constexpr f32 k_max_u16 = LargestRepresentableValue<u16>();

            voice.pool.voice_waveform_markers_for_gui.Write()[voice.index] = {
                .position = (u16)(Clamp01(position_for_gui) * (f64)k_max_u16),
                .intensity = (u16)(Clamp01(voice.current_gain) * k_max_u16),
                .layer_index = voice.controller->layer_index,
            };
            voice.pool.voice_vol_env_markers_for_gui.Write()[voice.index] = {
                .on = voice.controller->vol_env_on && !voice.disable_vol_env && !voice.vol_env.IsIdle(),
                .layer_index = voice.controller->layer_index,
                .state = voice.vol_env.state,
                .pos = (u16)(Clamp01(voice.vol_env.output) * k_max_u16),
                .sustain_level = (u16)(Clamp01(voice.controller->vol_env.sustain_amount) * k_max_u16),
                .id = voice.id,
            };
            voice.pool.voice_fil_env_markers_for_gui.Write()[voice.index] = {
                .on = voice.controller->fil_env_amount != 0 && !voice.fil_env.IsIdle(),
                .layer_index = voice.controller->layer_index,
                .state = voice.fil_env.state,
                .pos = (u16)(Clamp01(voice.fil_env.output) * k_max_u16),
                .sustain_level = (u16)(Clamp01(voice.controller->fil_env.sustain_amount) * k_max_u16),
                .id = voice.id,
            };

            auto const& mpe = voice.controller->mpe;
            voice.pool.voice_blip_markers_for_gui.Write()[voice.index] = {
                .on = true,
                .expression_active = voice.per_note_expression_active,
                .layer_index = voice.controller->layer_index,
                .press_dest_value =
                    (u8)(EffectiveMpeDestinationValueForGui(voice, mpe.press_dest) * 255.0f + 0.5f),
                .slide_dest_value =
                    (u8)(EffectiveMpeDestinationValueForGui(voice, mpe.slide_dest) * 255.0f + 0.5f),
                .volume_gain =
                    (u8)(Clamp01(voice.note_volume_amp * ExpressionVolumeGain(voice)) * 255.0f + 0.5f),
            };

            // Publish grain markers for GUI.
            auto& grain_markers = voice.pool.grain_markers_for_gui.Write()[voice.index];
            grain_markers.num_active = 0;
            if (IsGranular(voice.controller->play_mode)) {
                grain_markers.layer_index = voice.controller->layer_index;
                grain_markers.intensity = (u16)(Clamp01(voice.current_gain) * k_max_u16);

                // Find first active sampler source for position normalization.
                u32 ref_num_frames = 0;
                for (auto const& s : voice.sound_sources) {
                    if (!s.is_active || s.source_data.tag != InstrumentType::Sampler) continue;
                    ref_num_frames = s.source_data.Get<VoiceSoundSource::SampleSource>().data->num_frames;
                    break;
                }

                if (ref_num_frames) {
                    // Reuses the smoothed value this block's granular processing already computed, so
                    // the envelope matches what was just rendered.
                    auto const inv_fade = 1.0f / (voice.grain_pool.smoothing_smoother.prev_output * 0.5f);

                    voice.grain_pool.active_grains.ForEachSetBit([&](usize grain_index) {
                        auto const& grain = voice.grain_pool.grains[grain_index];
                        auto const pos = grain.playhead.RealFramePos(ref_num_frames);
                        if (pos) {
                            auto const env =
                                Clamp01(GrainEnvelope(grain.env_phase, inv_fade, grain.steal_fade));

                            grain_markers.grains[grain_markers.num_active++] = {
                                .position = (u16)((*pos / (f64)ref_num_frames) *
                                                  (f64)LargestRepresentableValue<u16>()),
                                .envelope = (u8)(env * 255.0f + 0.5f),
                            };
                        }
                    });
                }
            }
        }

        if (block_result == VoiceBlockResult::End ||
            (!voice.num_active_voice_samples && FilterIsSilent(voice) &&
             resonator::IsSilent(voice.resonator)))
            EndVoiceInstantly(voice);

        voice.produced_audio_this_block = true;
    }

    // Once the sample data has finished, the voice stays alive feeding the filter silence until its
    // resonant ring-out has decayed, rather than truncating it into a pop.
    static bool FilterIsSilent(Voice const& voice) {
        return !voice.controller->filter_on || sv_filter::IsSilent(voice.filters);
    }

    static bool HasPitchLfo(Voice const& v) {
        return v.controller->lfo.on && v.controller->lfo.dest == param_values::LfoDestination::Pitch;
    }

    static bool HasPanLfo(Voice const& v) {
        return v.controller->lfo.on && v.controller->lfo.dest == param_values::LfoDestination::Pan;
    }

    static bool HasFilterLfo(Voice const& v) {
        return v.controller->lfo.on && v.controller->lfo.dest == param_values::LfoDestination::Filter;
    }

    static bool HasVolumeLfo(Voice const& v) {
        return v.controller->lfo.on && v.controller->lfo.dest == param_values::LfoDestination::Volume;
    }

    static bool HasGranularPositionLfo(Voice const& v) {
        return v.controller->lfo.on &&
               v.controller->lfo.dest == param_values::LfoDestination::GranularPosition;
    }

    static f64 PitchRatio(Voice const& voice,
                          VoiceSoundSource& s,
                          f32 current_lfo_value,
                          AudioProcessingContext const& context) {
        static constexpr f64 k_lfo_range_semitones = 1;

        auto pitch_ratio = s.pitch_ratio;
        if (HasPitchLfo(voice)) {
            auto const pitch_addition_in_semitones = (f64)current_lfo_value * k_lfo_range_semitones;
            pitch_ratio *= Exp2Fast(pitch_addition_in_semitones / 12.0);
        }
        return s.pitch_ratio_smoother.LowPass(pitch_ratio, (f64)context.one_pole_smoothing_cutoff_0_2ms);
    }

    static u32 EffectiveEndFrame(VoiceSoundSource::SampleSource const& sampler) {
        if (sampler.slice) return sampler.slice->end;
        if (sampler.end_point && !sampler.playhead.loop) return *sampler.end_point;
        return sampler.data->num_frames;
    }

    // The end point only applies to forwards playback that reaches it without a loop. Once a loop has
    // carried the playhead past it, or playback has been reversed, the sample plays out fully.
    static void DropEndPointIfNoLongerApplicable(VoiceSoundSource::SampleSource& sampler) {
        if (!sampler.end_point) return;
        auto const& playhead = sampler.playhead;
        if (playhead.inverse_data_lookup || (playhead.loop && playhead.frame_pos >= *sampler.end_point))
            sampler.end_point = k_nullopt;
    }

    struct FadeRegions {
        u32 fade_in_start, fade_in_end, fade_out_start, fade_out_end; // Real frame positions.
    };

    static FadeRegions RegionFadeRegions(VoiceSoundSource::SampleSource const& sampler) {
        auto const& props = sampler.region->audio_props;
        auto const fade_in_start = sampler.slice ? sampler.slice->start : props.start_offset_frames;
        auto const fade_out_end = EffectiveEndFrame(sampler);
        return {
            .fade_in_start = fade_in_start,
            .fade_in_end = fade_in_start + props.fade_in_frames,
            .fade_out_start = fade_out_end - Min(fade_out_end, props.fade_out_frames),
            .fade_out_end = fade_out_end,
        };
    }

    // The sample fade-in/out for the first time the sample is played.
    static void
    ApplyRegionFades(f32x2& frame, VoiceSoundSource::SampleSource const& sampler, PlayHead const& playhead) {
        if (playhead.loop && playhead.loop->only_use_frames_within_loop) return;
        auto const real_pos = playhead.RealFramePos(sampler.data->num_frames);
        if (!real_pos) return;

        auto const regions = RegionFadeRegions(sampler);
        if (auto const pos = *real_pos - regions.fade_in_start;
            pos >= 0 && pos < regions.fade_in_end - regions.fade_in_start) {
            auto const percent = pos / (f64)(regions.fade_in_end - regions.fade_in_start);
            frame *= QuarterSineFade((f32)percent);
        }
        if (auto const dist_to_end = (s64)regions.fade_out_end - (s64)*real_pos;
            dist_to_end > 0 && dist_to_end <= (s64)(regions.fade_out_end - regions.fade_out_start)) {
            auto const percent = (f64)dist_to_end / (f64)(regions.fade_out_end - regions.fade_out_start);
            frame *= QuarterSineFade((f32)percent);
        }
    }

    // Frames within the fade regions need per-frame handling; this returns the bounds of the fade-free
    // stretch that the playhead is currently in.
    static ContiguousFrameBounds FadeFreeBounds(VoiceSoundSource::SampleSource const& sampler) {
        auto const& props = sampler.region->audio_props;
        if (!props.fade_in_frames && !props.fade_out_frames) return {};

        auto const regions = RegionFadeRegions(sampler);
        auto const num_frames = sampler.data->num_frames;

        // In playhead coordinates, ordered by position.
        struct Region {
            u32 start, end;
        };
        struct OrderedRegions {
            Region low, high;
        };
        auto const [low, high] = ({
            OrderedRegions r;
            if (!sampler.playhead.inverse_data_lookup)
                r = {{regions.fade_in_start, regions.fade_in_end},
                     {regions.fade_out_start, regions.fade_out_end}};
            else
                r = {{num_frames - regions.fade_out_end, num_frames - regions.fade_out_start},
                     {num_frames - regions.fade_in_end, num_frames - regions.fade_in_start}};
            r;
        });

        auto const pos = sampler.playhead.frame_pos;
        if (pos < low.start) return {.lower = 0, .upper = low.start};
        if (pos < high.start) return {.lower = low.end, .upper = high.start};
        return {.lower = high.end};
    }

    static bool AddSampleDataOntoBuffer(Voice const& voice,
                                        VoiceSoundSource& s,
                                        Span<f32x2> buffer,
                                        Span<f32 const> lfo_amounts,
                                        AudioProcessingContext const& context) {
        auto& sampler = s.source_data.Get<VoiceSoundSource::SampleSource>();
        DropEndPointIfNoLongerApplicable(sampler);

        f64 increments[k_block_size_max];
        f64 max_increment = 0;
        for (auto const frame_index : Range(buffer.size)) {
            increments[frame_index] = PitchRatio(voice, s, lfo_amounts[frame_index], context);
            max_increment = Max(max_increment, increments[frame_index]);
        }

        alignas(alignof(f32x4)) f32x2 frames[k_block_size_max];
        auto const num_fetched =
            FetchSampleFrames(*sampler.data,
                              sampler.playhead,
                              Span<f32x2> {frames, buffer.size},
                              {
                                  .increments = {increments, buffer.size},
                                  .max_increment = max_increment,
                                  .end_frame = EffectiveEndFrame(sampler),
                                  .contiguous_bounds = FadeFreeBounds(sampler),
                              },
                              [&](u32 frame_index, PlayHead const& playhead) {
                                  ApplyRegionFades(frames[frame_index], sampler, playhead);
                              });
        DropEndPointIfNoLongerApplicable(sampler);

        if (sample_lib::HasTimbreRange(*sampler.region)) {
            for (auto const frame_index : Range(num_fetched)) {
                auto const xfade_vol =
                    sampler.xfade_vol_smoother.LowPass(sampler.xfade_vol,
                                                       context.one_pole_smoothing_cutoff_10ms);
                if (xfade_vol > 0.0001f) buffer[frame_index] += frames[frame_index] * xfade_vol * s.amp;
            }
        } else {
            for (auto const frame_index : Range(num_fetched))
                buffer[frame_index] += frames[frame_index] * s.amp;
        }

        return num_fetched == buffer.size;
    }

    // Returns false if playback has ended.
    NO_UBSAN static bool AddGranularSampleDataOntoBuffer(Voice& voice,
                                                         VoiceSoundSource& s,
                                                         u8 source_index,
                                                         Span<f32x2> buffer,
                                                         Span<f32 const> lfo_amounts,
                                                         AudioProcessingContext const& context) {
        ASSERT_HOT(buffer.size <= k_block_size_max);
        if (buffer.size == 0) return true;
        ZoneNamedN(granular_zone, "Granular Synthesis", true);
        auto const& ctrl = *voice.controller;
        auto const is_fixed = ctrl.play_mode == param_values::PlayMode::GranularFixed;
        auto& pool = voice.grain_pool;
        auto& sampler = s.source_data.Get<VoiceSoundSource::SampleSource>();
        auto const num_frames = sampler.data->num_frames;
        ASSERT_HOT(ctrl.granular.length_ms > 0);

        auto const grain_length_samples = GrainLengthSamples(ctrl, context.sample_rate);

#ifdef TRACY_ENABLE
        {
            auto const num_active = (u32)pool.active_grains.NumSet();
            ZoneTextVF(granular_zone,
                       "%u active grains, %u frames, %u ch",
                       num_active,
                       num_frames,
                       sampler.data->channels);
            TracyPlot("Active Grains", (s64)num_active);
        }
#endif

        // Running grains start at frame 0, but for newly spawned grains there might be an offset.
        u8 grain_start_frame[k_max_grains_per_voice] {};
        static_assert(LargestRepresentableValue<RemoveReference<decltype(grain_start_frame[0])>>() >=
                      k_block_size_max);

        // Pre-compute source-wide values - all grains will refer to these.
        f64 pitch_ratios[k_block_size_max];
        f64 max_pitch_ratio = 0;
        alignas(alignof(f32x4)) f32x2 xfade_vols[k_block_size_max];
        alignas(alignof(f32x4)) f32 env_inv_fades[k_block_size_max];
        f32 smoothing[k_block_size_max];
        {
            ZoneNamedN(precompute, "Granular: Precompute", true);

            for (auto const frame_index : Range(buffer.size)) {
                pitch_ratios[frame_index] = PitchRatio(voice, s, lfo_amounts.data[frame_index], context);
                max_pitch_ratio = Max(max_pitch_ratio, pitch_ratios[frame_index]);
            }

            for (auto const frame_index : Range(buffer.size)) {
                xfade_vols[frame_index] =
                    sampler.xfade_vol_smoother.LowPass(sampler.xfade_vol,
                                                       context.one_pole_smoothing_cutoff_10ms);
            }
            for (auto const frame_index : Range<usize>(buffer.size, k_block_size_max))
                xfade_vols[frame_index] = 0;

            {
                constexpr f32 k_min_smooth_ms = 1.0f;
                auto const min_percent = Min(1.0f, (k_min_smooth_ms / ctrl.granular.length_ms) * 2.0f);
                auto const target = Max(ctrl.granular.smoothing, min_percent);
                for (auto const frame_index : Range(buffer.size)) {
                    smoothing[frame_index] =
                        pool.smoothing_smoother.LowPass(target, context.one_pole_smoothing_cutoff_10ms);
                    env_inv_fades[frame_index] = 1.0f / (smoothing[frame_index] * 0.5f);
                }
            }
            for (auto const frame_index : Range<usize>(buffer.size, k_block_size_max)) {
                smoothing[frame_index] = smoothing[buffer.size - 1];
                env_inv_fades[frame_index] = env_inv_fades[buffer.size - 1];
            }
        }

        // The frame at which the source becomes dead (past-end without a loop). If the source
        // stays alive for the entire block this remains == buffer.size.
        auto source_dead_frame = buffer.size;

        // --- Pass 1: advance main playhead and spawn grains. ---
        {
            ZoneNamedN(granular_pass1, "Granular: Spawn Grains", true);

            auto const has_grain_pos_lfo = HasGranularPositionLfo(voice);
            auto const share_grains = ctrl.granular.share_grains;

            if (is_fixed) {
                auto position = (f64)ctrl.granular.position;
                if (has_grain_pos_lfo) position = Clamp(position + ((f64)lfo_amounts[0] * 0.5), 0.0, 1.0);
                sampler.playhead.frame_pos = position * (f64)(num_frames - 1);
            }

            auto const increment =
                (f64)ctrl.granular.speed * ((f64)sampler.data->sample_rate / (f64)context.sample_rate);

            for (auto const frame_index : Range(buffer.size)) {
                if (is_fixed && has_grain_pos_lfo) {
                    auto position =
                        Clamp((f64)ctrl.granular.position + ((f64)lfo_amounts[frame_index] * 0.5), 0.0, 1.0);
                    sampler.playhead.frame_pos = position * (f64)(num_frames - 1);
                }
                if (!is_fixed && PlaybackEnded(sampler.playhead, num_frames)) {
                    source_dead_frame = frame_index;
                    break;
                }

                auto const should_spawn = share_grains ? voice.shared_clock_spawn_frames.Get(frame_index)
                                                       : pool.spawn_counters[source_index] == 0;
                if (should_spawn) {
                    auto const new_grain_index = pool.active_grains.FirstUnsetBit();

                    // It's unlikely we couldn't find an inactive grain since we have a stealing process that
                    // should have already run. However, if it got to this state then we just don't spawn and
                    // try again next block.
                    if (new_grain_index == k_max_grains_per_voice) {
                        // Push the spawn counter to the next block since it's wasteful to keep checking for
                        // inactive grains every frame - activeness only changes at the end of this block.
                        if (!share_grains)
                            pool.spawn_counters[source_index] = (u32)(buffer.size - frame_index);
                        continue;
                    }

                    // We need some random floats in a few places, we already have SIMD support for
                    // generating 4 randoms at once, so we can save a few instructions.
                    auto const r1 = Rand01(voice.granular_random_seed);
                    auto const r2 = Rand01(voice.granular_random_seed);
                    auto const spread_rand = r1[0];
                    auto const length_jitter_rand = r1[1];
                    auto const pan_rand = r1[2];
                    auto const detune_rand = r1[3];
                    auto const density_jitter_rand = r2[0];
                    auto const direction_rand = r2[1];
                    auto const amp_jitter_rand = r2[3];

                    auto const spread_offset = (f64)(spread_rand * ctrl.granular.spread) * (f64)num_frames;
                    auto const new_grain = &pool.grains[new_grain_index];

                    if (auto const grain_playhead = [&]() -> Optional<PlayHead> {
                            auto p = sampler.playhead;

                            if (is_fixed) p.loop = {};

                            IncrementPlaybackPos(p, spread_offset, num_frames);

                            if (PlaybackEnded(p, num_frames)) return k_nullopt;

                            if (ctrl.granular.random_direction > 0.0001f &&
                                direction_rand < ctrl.granular.random_direction * 0.5f) {
                                p.Invert(num_frames);
                                p.InvertLoop(num_frames);
                            }

                            return p;
                        }()) {
                        // Init new grain.
                        {
                            new_grain->playhead = *grain_playhead;
                            new_grain->source_index = source_index;
                            new_grain->env_phase_inc = ({
                                // Extend grain so fade-out aligns with the next grain's spawn point.
                                auto const fade_divisor = Max(0.05f, 1.0f - (smoothing[frame_index] * 0.5f));
                                constexpr f32 k_length_jitter_amount = 0.0f;
                                auto const jitter_scale =
                                    1.0f + (((length_jitter_rand * 2.0f) - 1.0f) * k_length_jitter_amount);
                                auto const effective_length =
                                    Max(1u, (u32)(jitter_scale * (f32)grain_length_samples / fade_divisor));

                                1.0f / (f32)effective_length;
                            });
                            new_grain->env_phase = 0;
                            pool.active_grains.Set(new_grain_index);
                            new_grain->steal_fade = 1.0f;
                            new_grain->steal_fade_dec = 0;

                            new_grain->pan_pos = ((pan_rand * 2.0f) - 1.0f) * ctrl.granular.random_pan;
                            new_grain->amp = 1.0f - (amp_jitter_rand * 0.45f);

                            new_grain->detune_ratio = ({
                                f64 r;
                                if (ctrl.granular.random_detune > 0.0001f) {
                                    auto const detune_semitones =
                                        (f64)((detune_rand * 2.0f) - 1.0f) * (f64)ctrl.granular.random_detune;
                                    r = Exp2(detune_semitones / 12.0);
                                } else {
                                    r = 1.0;
                                }

                                // Harmony: optionally shift grain pitch to one of the selected
                                // intervals.
                                if (ctrl.granular.harmony > 0.0001f) {
                                    auto const harmony_rand = r2[2];
                                    if (harmony_rand < ctrl.granular.harmony) {
                                        auto const& intervals = ctrl.granular.harmony_intervals;
                                        auto const num_set = intervals.NumSet();
                                        if (num_set > 0) {
                                            auto const pick_rand = r2[3];
                                            auto chosen = Min((usize)(pick_rand * (f32)num_set), num_set - 1);

                                            // Walk to the chosen set bit.
                                            usize count = 0;
                                            for (usize bit = 0; bit < k_num_harmony_interval_bits; ++bit) {
                                                if (intervals.Get(bit)) {
                                                    if (count == chosen) {
                                                        auto const semitones = HarmonyIntervalSemitones(bit);
                                                        if (semitones != 0) r *= Exp2((f64)semitones / 12.0);
                                                        break;
                                                    }
                                                    ++count;
                                                }
                                            }
                                        }
                                    }
                                }

                                r;
                            });
                        }

                        pool.num_active_non_stealing++;
                        grain_start_frame[new_grain_index] = (u8)frame_index;

                        // Initiate grain steal fading-out if nearing full.
                        if (pool.num_active_non_stealing > k_grain_steal_threshold) {
                            // If the grain pool is nearing full, we initiate quick fade-outs for grains to
                            // that hopefully by the time we next want to spawn a grain, we have inactive ones
                            // to pick from. We pick one randomly to avoid any unpleasant-sounding regularity.
                            // The pick reuses a value already drawn for this grain: the active count depends
                            // on block boundaries (grains are freed at the end of a block), so a separate
                            // draw here would change every later random choice depending on the block size.
                            auto const pick =
                                Min((u32)(density_jitter_rand * (f32)pool.num_active_non_stealing),
                                    pool.num_active_non_stealing - 1);
                            u32 index = 0;
                            for (auto [gi, g] : Enumerate(pool.grains)) {
                                if (!pool.active_grains.Get(gi) || g.IsStealing() || &g == new_grain)
                                    continue;
                                if (index == pick) {
                                    g.steal_fade_dec = pool.steal_fade_dec_value;
                                    pool.num_active_non_stealing--;
                                    break;
                                }
                                index++;
                            }
                        }
                    }

                    if (!share_grains) {
                        pool.spawn_counters[source_index] = ({
                            auto const ratio = GrainSpawnIntervalRatio(ctrl.granular.density);
                            constexpr f32 k_density_jitter_amount = 0.0f;
                            auto const jitter_scale =
                                1.0f + (((density_jitter_rand * 2.0f) - 1.0f) * k_density_jitter_amount);

                            Max(1u, (u32)(jitter_scale * (f32)grain_length_samples * ratio));
                        });
                    }
                } else if (!share_grains) {
                    pool.spawn_counters[source_index]--;
                }

                if (!is_fixed) IncrementPlaybackPos(sampler.playhead, increment, num_frames);
            }
        }

        // --- Pass 2: process each grain across its full range of the buffer. ---
        {
            ZoneNamedN(granular_pass2, "Granular: Process Grains", true);

            pool.active_grains.ForEachSetBit([&](usize grain_index) ALWAYS_INLINE NO_UBSAN {
                auto& grain = pool.grains[grain_index];
                if (grain.source_index != source_index) return;

                // IMPORTANT: this is a very hot code path:
                // num-active-voices * num-active-grains * num-frames.

                auto const start = grain_start_frame[grain_index];
                auto end = buffer.size;
                ASSERT_HOT(start < end);

                // --- Fetch samples and advance playhead ---
                alignas(alignof(f32x4)) f32x2 grain_samples[k_block_size_max];
                {
                    ZoneNamedN(fetch_zone, "Grain: GetSampleFrame", true);

                    auto const num_fetched =
                        FetchSampleFrames(*sampler.data,
                                          grain.playhead,
                                          Span<f32x2> {grain_samples + start, buffer.size - start},
                                          {
                                              .increments = {pitch_ratios + start, buffer.size - start},
                                              .max_increment = max_pitch_ratio,
                                              .increment_scale = grain.detune_ratio,
                                              .end_frame = num_frames,
                                          },
                                          [](u32, PlayHead const&) {});
                    end = start + num_fetched;
                }

                // Frames outside [start, end) contribute nothing. The loop below works in groups of 4 frames,
                // so zero the unfetched frames within the groups it touches.
                for (auto i = start & ~3u; i < start; ++i)
                    grain_samples[i] = 0;
                for (auto i = end; i < buffer.size; ++i)
                    grain_samples[i] = 0;

                // --- Envelope, gain and mix in one pass ---
                {
                    ZoneNamedN(mix_zone, "Grain: Mix", true);

                    auto const grain_gains = EqualPanGains2(f32x2(grain.pan_pos)).xy * (s.amp * grain.amp);
                    auto const amp4 = __builtin_shufflevector(grain_gains, grain_gains, 0, 1, 0, 1);

                    auto const phase_inc = grain.env_phase_inc;
                    auto const steal_dec = grain.steal_fade_dec;
                    f32x4 phases = grain.env_phase + (phase_inc * f32x4 {0, 1, 2, 3});
                    f32x4 steals = grain.steal_fade - (steal_dec * f32x4 {0, 1, 2, 3});
                    auto const phase_inc4 = phase_inc * 4;
                    auto const steal_dec4 = steal_dec * 4;

                    // Mixes the frame pair (frame, frame + 1); env_pair is {env0, env0, env1, env1}.
                    auto const mix_pair = [&](u32 frame, f32x4 env_pair) ALWAYS_INLINE NO_UBSAN {
                        auto const gains =
                            (amp4 * *(f32x4 const*)(void const*)(&xfade_vols[frame])) * env_pair;
                        if (frame + 1 < buffer.size) {
                            auto const samples = *(f32x4 const*)(void const*)(&grain_samples[frame]);
                            // The buffer might not be aligned, so we need memcpy.
                            f32x4 buf;
                            __builtin_memcpy_inline(&buf, &buffer.data[frame], sizeof(f32x4));
                            buf += samples * gains;
                            __builtin_memcpy_inline(&buffer.data[frame], &buf, sizeof(f32x4));
                        } else {
                            buffer.data[frame] += grain_samples[frame] * gains.xy;
                        }
                    };

                    static_assert(k_block_size_max % 4 == 0);
                    for (u32 i = 0; i < buffer.size; i += 4) {
                        auto const inv_fade = *(f32x4 const*)(void const*)(&env_inv_fades[i]);
                        auto const env_scalars = GrainEnvelope(phases, inv_fade, steals);
                        phases += phase_inc4;
                        steals -= steal_dec4;

                        if (i + 4 <= start || i >= end) continue;

                        mix_pair(i, __builtin_shufflevector(env_scalars, env_scalars, 0, 0, 1, 1));
                        if (i + 2 < buffer.size)
                            mix_pair(i + 2, __builtin_shufflevector(env_scalars, env_scalars, 2, 2, 3, 3));
                    }

                    // Advance phases.
                    {
                        auto const frames_processed = (f32)(end - start);
                        grain.env_phase += grain.env_phase_inc * frames_processed;
                        grain.steal_fade -= grain.steal_fade_dec * frames_processed;

                        // A short fetch means the grain's playhead ran past the end of the sample. It has
                        // no data left, so it must end here regardless of its envelope - otherwise it would
                        // fetch zero frames forever, never advancing its phase, and keep the voice alive.
                        auto const out_of_data = end < buffer.size;

                        if (grain.env_phase >= 1.0f || grain.steal_fade <= 0.0f || out_of_data) {
                            pool.active_grains.Clear(grain_index);
                            if (!grain.IsStealing()) pool.num_active_non_stealing--;
                        }
                    }
                }
            });
        }

        // --- Pass 3: check if the source should end. ---
        if (source_dead_frame < buffer.size) {
            bool any_grain_active = false;
            pool.active_grains.ForEachSetBit([&](usize grain_index) {
                if (pool.grains[grain_index].source_index == source_index) any_grain_active = true;
            });
            if (!any_grain_active) return false;
        }

        return true;
    }

    // Xorshift32 PRNG (Marsaglia 2003), vectorised across 4 independent lanes. Each lane must be seeded with
    // a different non-zero value.
    static u32x4 Rand(u32x4& seed) {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return seed;
    }

    // Returns 4 floats in [0, 1).
    // Float trick: set the exponent bits to 127, fill the mantissa with the upper 23 bits of the random
    // value, then subtract 1.0. This gives [1.0, 2.0) - 1.0 = [0.0, 1.0) with no division.
    static f32x4 Rand01(u32x4& seed) {
        auto r = Rand(seed);
        // (f32x4) on a same-sized vector is a bitcast (reinterpret), not a numeric convert.
        return (f32x4)((r >> 9) | __builtin_bit_cast(u32, 1.0f)) - 1.0f;
    }

    static f32x4 RandomWhiteNoiseSample(u32x4& seed) {
        auto constexpr k_scale = 0.1f;
        return ((Rand01(seed) * 2.0f) - 1.0f) * k_scale;
    }

    static void FillBufferWithSampleData(Voice& voice,
                                         Span<f32x2> buffer,
                                         Span<f32 const> lfo_amounts,
                                         AudioProcessingContext const& context) {
        ZoneScoped;

        auto const is_granular = IsGranular(voice.controller->play_mode);
        u8 source_index = 0;
        for (auto& s : voice.sound_sources) {
            if (!s.is_active) continue;
            switch (s.source_data.tag) {
                case InstrumentType::Sampler: {
                    bool ok;
                    auto const is_one_shot_trigger = sample_lib::IsOneShotTriggerEvent(
                        s.source_data.Get<VoiceSoundSource::SampleSource>().region->trigger.trigger_event);
                    if (is_granular && !is_one_shot_trigger)
                        ok = AddGranularSampleDataOntoBuffer(voice,
                                                             s,
                                                             source_index,
                                                             buffer,
                                                             lfo_amounts,
                                                             context);
                    else
                        ok = AddSampleDataOntoBuffer(voice, s, buffer, lfo_amounts, context);
                    if (!ok) {
                        s.is_active = false;
                        voice.num_active_voice_samples--;
                    }
                    source_index++;
                    break;
                }
                case InstrumentType::WaveformSynth: {
                    ASSERT_HOT(voice.num_active_voice_samples == 1);
                    auto& waveform_source = s.source_data.Get<VoiceSoundSource::WaveformSource>();
                    switch (waveform_source.type) {
                        case WaveformType::Sine: {
                            for (auto [frame_index, val] : Enumerate(buffer)) {
                                // This is an arbitrary scale factor to make the sine more in-line with other
                                // waveform levels. It's important to keep this the same for backwards
                                // compatibility.
                                constexpr f32x2 k_sine_scale = 0.2f;

                                ASSERT_HOT(waveform_source.pos >= 0 && waveform_source.pos < 1);
                                val = SinFast(f32x2((f32)waveform_source.pos * k_two_pi<>)) * k_sine_scale *
                                      s.amp;

                                // Keeping the phase within a single turn means its precision doesn't decay
                                // over a long note.
                                waveform_source.pos +=
                                    PitchRatio(voice, s, lfo_amounts[frame_index], context);
                                waveform_source.pos -= (f64)(s64)waveform_source.pos;
                            }

                            break;
                        }
                        case WaveformType::WhiteNoiseMono: {
                            for (auto& val : buffer)
                                val = RandomWhiteNoiseSample(voice.random_seed).x * s.amp;
                            break;
                        }
                        case WaveformType::WhiteNoiseStereo: {
                            for (auto& val : buffer)
                                val = RandomWhiteNoiseSample(voice.random_seed).xy * s.amp;

                            for (auto& val : buffer) {
                                alignas(16) f32 samples[2];
                                StoreToAligned(samples, val);
                                DoStereoWiden(0.7f, samples[0], samples[1], samples[0], samples[1]);
                                val = LoadAlignedToType<f32x2>(samples);
                            }
                            break;
                        }
                        case WaveformType::Triangle:
                        case WaveformType::Saw:
                        case WaveformType::Square: {
                            auto const bandlimited = *BandlimitedWaveformFor(waveform_source.type);

                            f64 turns_per_frame[k_block_size_max];
                            for (auto const frame_index : Range(buffer.size))
                                turns_per_frame[frame_index] =
                                    PitchRatio(voice, s, lfo_amounts[frame_index], context);

                            f32 rendered[k_block_size_max];
                            bandlimited_osc::Render(waveform_source.bandlimited_osc_state,
                                                    bandlimited.shape,
                                                    {turns_per_frame, buffer.size},
                                                    {rendered, buffer.size});

                            for (auto [frame_index, val] : Enumerate(buffer))
                                val = f32x2(rendered[frame_index]) * (bandlimited.scale * s.amp);
                            break;
                        }
                        case WaveformType::Count: PanicIfReached(); break;
                    }
                    break;
                }
                case InstrumentType::None: PanicIfReached(); break;
            }
        }
    }

    [[nodiscard]] static VoiceBlockResult ApplyGain(Voice& voice,
                                                    Span<f32x2>& buffer,
                                                    Span<f32 const> lfo_amounts,
                                                    AudioProcessingContext const& context) {
        ZoneScoped;

        auto const env_on = voice.controller->vol_env_on && !voice.disable_vol_env;

        // LFO parameters
        auto const has_volume_lfo = HasVolumeLfo(voice);
        auto const has_pan_lfo = HasPanLfo(voice);

        // Per-note expression gain (press/slide routed to Volume); block-constant, smoothed per frame-pair.
        auto const expression_gain_target = ExpressionVolumeGain(voice);

        f32 final_gain1 = 1.0f;

        for (u32 frame = 0; frame < buffer.size; frame += 2) {
            // Calculate envelope gain
            f32 env1 = env_on ? voice.vol_env.Process(voice.controller->vol_env) : 1.0f;
            f32 env2 = 1.0f;
            auto const frame_p1 = frame + 1;
            auto const frame_p1_is_valid = frame_p1 != buffer.size;
            if (frame_p1_is_valid) env2 = env_on ? voice.vol_env.Process(voice.controller->vol_env) : 1.0f;

            // Calculate volume LFO gain
            f32 vol_lfo1 = 1.0f;
            f32 vol_lfo2 = 1.0f;
            if (has_volume_lfo) {
                vol_lfo1 = 1.0f + lfo_amounts[frame];
                vol_lfo2 = frame_p1_is_valid ? 1.0f + lfo_amounts[frame_p1] : vol_lfo1;
            }

            auto const expression_gain =
                voice.expression_gain_smoother.LowPass(expression_gain_target,
                                                       context.one_pole_smoothing_cutoff_10ms);

            // Calculate fade gain
            f32 fade1 = voice.volume_fade.GetFade() * expression_gain;
            f32 fade2 = 1.0f;
            if (frame_p1_is_valid) fade2 = voice.volume_fade.GetFade() * expression_gain;

            // Calculate pan positions
            auto pan_pos1 = voice.controller->pan_pos;
            auto pan_pos2 = pan_pos1;
            if (has_pan_lfo) {
                pan_pos1 += lfo_amounts[frame];
                pan_pos1 = Clamp(pan_pos1, -1.0f, 1.0f);
                if (frame_p1_is_valid) {
                    pan_pos2 += lfo_amounts[frame_p1];
                    pan_pos2 = Clamp(pan_pos2, -1.0f, 1.0f);
                }
            }

            // Get pan gains
            auto const pan_gains = EqualPanGains2(f32x2 {pan_pos1, pan_pos2});

            // Combine all gains
            final_gain1 = env1 * vol_lfo1 * fade1;
            f32 final_gain2 = env2 * vol_lfo2 * fade2;

            // Clamp volume LFO contribution
            if (has_volume_lfo) {
                final_gain1 = Clamp(final_gain1, 0.0f, 1.0f);
                final_gain2 = Clamp(final_gain2, 0.0f, 1.0f);
            }

            // Calculate final L/R gains
            auto const gain_1 = final_gain1 * pan_gains.xy;
            auto const gain_2 = final_gain2 * pan_gains.zw;

            // Stereo width (applied before pan so e.g. width=0 mono-collapse can still be panned).
            auto const smoothed_width =
                voice.stereo_width_smoother.LowPass(voice.controller->stereo_width,
                                                    context.one_pole_smoothing_cutoff_10ms);
            if (frame_p1_is_valid) {
                f32x4 const pair = {buffer[frame + 0].x,
                                    buffer[frame + 0].y,
                                    buffer[frame + 1].x,
                                    buffer[frame + 1].y};
                auto const widened = DoStereoWidenConstantPower2(smoothed_width, pair);
                buffer[frame + 0] = f32x2 {widened.x, widened.y};
                buffer[frame + 1] = f32x2 {widened.z, widened.w};
            } else {
                buffer[frame + 0] = DoStereoWidenConstantPower(smoothed_width, buffer[frame + 0]);
            }

            // Apply gains to the buffer
            buffer[frame + 0] *= voice.gain_smoother.LowPass(gain_1, context.one_pole_smoothing_cutoff_0_2ms);
            if (frame_p1_is_valid)
                buffer[frame + 1] *=
                    voice.gain_smoother.LowPass(gain_2, context.one_pole_smoothing_cutoff_0_2ms);

            // Check for early termination conditions
            if ((env_on && voice.vol_env.IsIdle()) || voice.volume_fade.IsSilent()) {
                for (auto const i : Range<usize>(frame + 2, buffer.size))
                    buffer[i] = 0.0f;
                voice.current_gain = final_gain2;
                buffer = buffer.SubSpan(0, frame_p1);
                return VoiceBlockResult::End;
            }
        }

        voice.current_gain = final_gain1;
        return VoiceBlockResult::Continue;
    }

    static void ApplyResonator(Voice& voice,
                               Span<f32x2> buffer,
                               Span<f32 const> lfo_amounts,
                               AudioProcessingContext const& context) {
        if (!buffer.size) return;
        ZoneScoped;

        auto const& controller = *voice.controller;
        auto const lfo_semitones = HasPitchLfo(voice) ? lfo_amounts[0] : 0.0f;
        resonator::Process(voice.resonator,
                           {
                               .frames = buffer,
                               .params = controller.resonator,
                               .sample_rate = context.sample_rate,
                               .midi_note = (f32)voice.note_num + voice.pitch_semitones_from_note +
                                            controller.resonator_interval_semitones + lfo_semitones,
                           });
    }

    static void ApplyFilter(Voice& voice,
                            Span<f32x2>& buffer,
                            Span<f32 const> lfo_amounts,
                            AudioProcessingContext const& context) {
        ZoneScoped;
        auto const filter_type = voice.controller->filter_type;
        auto const has_filter_lfo = HasFilterLfo(voice);
        auto const expression_cutoff_offset = ExpressionOffset(voice, param_values::MpeDestination::Filter);

        for (auto const [frame_index, val] : Enumerate(buffer)) {
            auto env = voice.fil_env.Process(voice.controller->fil_env);
            if (auto const filter_mix =
                    voice.filter_mix_smoother.LowPass((f32)voice.controller->filter_on,
                                                      context.one_pole_smoothing_cutoff_10ms);
                filter_mix > 0.00001f) {

                auto cut = voice.controller->sv_filter_cutoff_linear +
                           ((env - 0.5f) * voice.controller->fil_env_amount);
                auto res = voice.controller->sv_filter_resonance;

                if (has_filter_lfo) cut += lfo_amounts[frame_index] / 2;

                cut += expression_cutoff_offset;

                res = voice.filter_resonance_smoother.LowPass(res, context.one_pole_smoothing_cutoff_1ms);
                cut = Clamp(
                    voice.filter_linear_cutoff_smoother.LowPass(cut, context.one_pole_smoothing_cutoff_1ms),
                    0.0f,
                    1.0f);

                // Compare against the values the coefficients were last computed from rather than the
                // per-sample delta: a slow envelope moves the cutoff by less than any per-sample threshold
                // and would otherwise never be applied.
                if (Abs(cut - voice.filter_coeffs_cutoff_linear) > 0.0005f ||
                    Abs(res - voice.filter_coeffs_resonance) > 0.0005f) {
                    voice.filter_coeffs_cutoff_linear = cut;
                    voice.filter_coeffs_resonance = res;
                    voice.filter_coeffs.Update(context.sample_rate, sv_filter::LinearToHz(cut), res);
                }

                f32x2 wet_buf;
                sv_filter::Process(val, wet_buf, voice.filters, filter_type, voice.filter_coeffs);

                if (filter_mix < 0.999f)
                    val = val + (filter_mix * (wet_buf - val));
                else
                    val = wet_buf;
            } else {
                voice.filters = {};
                voice.filter_resonance_smoother.Reset();
                voice.filter_linear_cutoff_smoother.Reset();
                voice.filter_coeffs_cutoff_linear = -1;
                voice.filter_coeffs_resonance = -1;
            }
        }
    }

    // Scaled by the smoothed LFO Amount (including any MPE expression) so destinations can apply values
    // directly. For the Volume destination the value is the gain offset from full level, since the volume
    // LFO dips by the amount's magnitude and so needs the per-frame smoothed amount too.
    static void FillLfoBuffer(Voice& voice, Span<f32> lfo_amounts, AudioProcessingContext const& context) {
        ZoneScoped;
        auto const target_amount = ExpressionAdjustedLfoAmount(voice);
        if (HasVolumeLfo(voice)) {
            for (auto& value : lfo_amounts) {
                auto const amount =
                    voice.lfo_amount_smoother.LowPass(target_amount, context.one_pole_smoothing_cutoff_10ms);
                value = ((-voice.lfo.Tick() * amount) - Fabs(amount)) / 2.0f;
            }
        } else {
            for (auto& value : lfo_amounts) {
                auto const amount =
                    voice.lfo_amount_smoother.LowPass(target_amount, context.one_pole_smoothing_cutoff_10ms);
                value = -voice.lfo.Tick() * amount;
            }
        }
    }
};

void OnThreadPoolExec(VoicePool& pool, u32 task_index) {
    pool.multithread_processing.fence.Load(LoadMemoryOrder::Acquire);

    if (task_index >= pool.multithread_processing.num_tasks)
        // If this happens the host is seriously misbehaving and there will be incorrect audio, but at least
        // we won't crash.
        return;

    auto& voice = pool.voices[pool.multithread_processing.task_index_to_voice_index[task_index]];
    VoiceProcessor::Process(voice,
                            *pool.multithread_processing.audio_processing_context,
                            pool.multithread_processing.num_frames,
                            pool.multithread_processing.publish_gui_markers);
}

void Reset(VoicePool& pool) {
    auto& waveform_markers = pool.voice_waveform_markers_for_gui.Write();
    auto& vol_env_markers = pool.voice_vol_env_markers_for_gui.Write();
    auto& fil_env_markers = pool.voice_fil_env_markers_for_gui.Write();
    auto& grain_markers = pool.grain_markers_for_gui.Write();
    auto& blip_markers = pool.voice_blip_markers_for_gui.Write();
    for (auto const i : Range(k_num_voices)) {
        waveform_markers[i] = {};
        vol_env_markers[i] = {};
        fil_env_markers[i] = {};
        grain_markers[i] = {};
        blip_markers[i] = {};
    }
    pool.voice_waveform_markers_for_gui.Publish();
    pool.voice_vol_env_markers_for_gui.Publish();
    pool.voice_fil_env_markers_for_gui.Publish();
    pool.grain_markers_for_gui.Publish();
    pool.voice_blip_markers_for_gui.Publish();
}

// Runs single-threaded before voices are processed (possibly in parallel), so the voices only ever read
// their assigned spawn frames.
static void ScheduleSharedGrainClockSpawns(VoicePool& pool, u32 num_frames, f32 sample_rate) {
    for (auto& v : pool.voices)
        v.shared_clock_spawn_frames.ClearAll();

    for (auto const layer_index : Range(k_num_layers)) {
        struct Candidate {
            Voice* voice;
            u32 start_frame;
            f32 weight;
        };
        BoundedArray<Candidate, k_num_voices> candidates;
        for (auto& v : pool.voices) {
            if (!v.is_active || v.controller->layer_index != layer_index) continue;
            if (!IsGranular(v.controller->play_mode) || !v.controller->granular.share_grains) continue;
            if (v.frames_before_starting >= num_frames) continue;
            if (!({
                    bool any = false;
                    for (auto const& s : v.sound_sources)
                        if (IsGranularSampleSource(s)) any = true;
                    any;
                }))
                continue;

            // Released voices get a share that fades with their envelope so that held notes take over.
            auto const weight = ({
                f32 w = 1;
                if (!v.disable_vol_env) {
                    switch (v.vol_env.state) {
                        case adsr::State::Idle: w = 0; break;
                        case adsr::State::Attack:
                        case adsr::State::Decay:
                        case adsr::State::Sustain: w = 1; break;
                        case adsr::State::Release: w = v.vol_env.output; break;
                    }
                }
                w;
            });

            Append(candidates,
                   Candidate {
                       .voice = &v,
                       .start_frame = v.frames_before_starting,
                       .weight = weight,
                   });
        }

        // Voice slot order depends on what else is sounding and the order of a chord's note-ons, so order by
        // note instead. Otherwise the Identical variation modes wouldn't distribute grains identically.
        Sort(candidates, [](Candidate const& a, Candidate const& b) {
            if (a.voice->note_num != b.voice->note_num) return a.voice->note_num < b.voice->note_num;
            return a.voice->time_started < b.voice->time_started;
        });

        auto& clock = pool.shared_grain_clocks[layer_index];
        if (!candidates.size) {
            clock.phase_01 = 0;
            continue;
        }

        auto const& ctrl = *candidates[0].voice->controller;
        auto const phase_inc = 1.0f / Max(1.0f,
                                          (f32)GrainLengthSamples(ctrl, sample_rate) *
                                              GrainSpawnIntervalRatio(ctrl.granular.density));

        auto const next_note_start_frame = [&]() {
            auto result = num_frames;
            for (auto const& c : candidates)
                if (c.voice->awaiting_first_shared_clock_tick) result = Min(result, c.start_frame);
            return result;
        };

        auto note_start_frame = next_note_start_frame();
        for (auto const frame : Range(num_frames)) {
            if (frame == note_start_frame) {
                // Like a lone note, a new note spawns a grain immediately and the clock restarts from it. If
                // several notes start together (a chord), only one of them gets this first grain.
                u32 num_starting = 0;
                Voice* first_starting = nullptr;
                for (auto const& c : candidates) {
                    if (!c.voice->awaiting_first_shared_clock_tick || c.start_frame != frame) continue;
                    if (!first_starting) first_starting = c.voice;
                    ++num_starting;
                }
                ASSERT_HOT(first_starting);

                clock.random_seed = (first_starting->granular_random_seed * 0x9E3779B1u) | 1u;
                clock.phase_01 = 0;

                auto const pick = Min((u32)(VoiceProcessor::Rand01(clock.random_seed)[0] * (f32)num_starting),
                                      num_starting - 1);
                u32 index = 0;
                for (auto const& c : candidates) {
                    if (!c.voice->awaiting_first_shared_clock_tick || c.start_frame != frame) continue;
                    if (index++ == pick) c.voice->shared_clock_spawn_frames.Set(frame - c.start_frame);
                    c.voice->awaiting_first_shared_clock_tick = false;
                }

                note_start_frame = next_note_start_frame();
                continue;
            }

            clock.phase_01 += phase_inc;
            if (clock.phase_01 < 1) continue;
            clock.phase_01 -= 1;

            f32 total_weight = 0;
            for (auto const& c : candidates)
                if (c.start_frame <= frame) total_weight += c.weight;
            if (total_weight <= 0) continue;

            auto target = VoiceProcessor::Rand01(clock.random_seed)[0] * total_weight;
            Candidate const* chosen = nullptr;
            for (auto const& c : candidates) {
                if (c.start_frame > frame || c.weight <= 0) continue;
                chosen = &c;
                target -= c.weight;
                if (target < 0) break;
            }
            ASSERT_HOT(chosen);
            chosen->voice->shared_clock_spawn_frames.Set(frame - chosen->start_frame);
        }
    }
}

void ProcessVoices(VoicePool& pool,
                   u32 num_frames,
                   AudioProcessingContext const& context,
                   bool publish_gui_markers) {
    ZoneScoped;
    for (auto& v : pool.voices) {
        v.processed_this_block = false;
        v.produced_audio_this_block = false;
    }

    if (pool.num_active_voices.Load(LoadMemoryOrder::Relaxed) == 0) return;

    {
        // Chase press/slide targets with a one-pole slew ticked once per voice-block; dividing the time
        // constant by the block length makes the result block-size independent.
        auto const smoothing_ms = context.mpe.press_slide_smoothing_ms;
        pool.press_slide_slew_cutoff =
            smoothing_ms == 0
                ? 1.0f
                : OnePoleLowPassFilter<f32>::MsToCutoff(smoothing_ms / (f32)num_frames, context.sample_rate);
    }

    ScheduleSharedGrainClockSpawns(pool, num_frames, context.sample_rate);

    if (auto const thread_pool =
            (clap_host_thread_pool const*)context.host.get_extension(&context.host, CLAP_EXT_THREAD_POOL);
        thread_pool && thread_pool->request_exec) {
        pool.multithread_processing.num_frames = num_frames;
        pool.multithread_processing.publish_gui_markers = publish_gui_markers;
        pool.multithread_processing.audio_processing_context = &context;
        pool.multithread_processing.num_tasks = 0;
        for (auto const& v : pool.voices)
            if (v.is_active)
                pool.multithread_processing
                    .task_index_to_voice_index[pool.multithread_processing.num_tasks++] = v.index;
        pool.multithread_processing.fence.Store(0, StoreMemoryOrder::Release);

        // NOTE: Bitwig 5.2 misbehaves with this: it doesn't call the on_thread_exec function for as many
        // tasks as we requested. It's fine though because we handle this by checking processed_this_block.
        thread_pool->request_exec(&context.host, pool.multithread_processing.num_tasks);
    }

    // Process all voices that haven't already been processed (possibly by the thread pool).
    for (auto& v : pool.voices)
        if (v.is_active && !v.processed_this_block)
            VoiceProcessor::Process(v, context, num_frames, publish_gui_markers);

    if constexpr (RUNTIME_SAFETY_CHECKS_ON && PRODUCTION_BUILD) {
        for (auto& v : pool.voices) {
            if (!v.produced_audio_this_block) continue;
            for (auto const frame : Range(num_frames)) {
                auto const& val = v.buffer[frame];
                ASSERT(All(val >= -k_erroneous_sample_value && val <= k_erroneous_sample_value));
            }
        }
    }

    if (publish_gui_markers) {
        for (auto& v : pool.voices) {
            if (v.produced_audio_this_block) continue;
            pool.voice_waveform_markers_for_gui.Write()[v.index] = {};
            pool.voice_vol_env_markers_for_gui.Write()[v.index] = {};
            pool.voice_fil_env_markers_for_gui.Write()[v.index] = {};
            pool.grain_markers_for_gui.Write()[v.index] = {};
            pool.voice_blip_markers_for_gui.Write()[v.index] = {};
        }

        pool.voice_waveform_markers_for_gui.Publish();
        pool.voice_vol_env_markers_for_gui.Publish();
        pool.voice_fil_env_markers_for_gui.Publish();
        pool.grain_markers_for_gui.Publish();
        pool.voice_blip_markers_for_gui.Publish();
    }
}

TEST_CASE(TestEqualPanGains) {
    constexpr f32 k_epsilon = 1e-3f;
    constexpr auto k_root_2_over_2 = k_sqrt_two<> / 2;

    SUBCASE("centre") {
        auto const gains = EqualPanGains2(f32x2 {0, 0});
        // {left1, right1, left2, right2}
        REQUIRE(ApproxEqual(gains[0], k_root_2_over_2, k_epsilon));
        REQUIRE(ApproxEqual(gains[1], k_root_2_over_2, k_epsilon));
        REQUIRE(ApproxEqual(gains[2], k_root_2_over_2, k_epsilon));
        REQUIRE(ApproxEqual(gains[3], k_root_2_over_2, k_epsilon));
    }

    SUBCASE("hard left") {
        auto const gains = EqualPanGains2(f32x2 {-1, -1});
        REQUIRE(ApproxEqual(gains[0], 1.0f, k_epsilon));
        REQUIRE(ApproxEqual(gains[1], 0.0f, k_epsilon));
    }

    SUBCASE("hard right") {
        auto const gains = EqualPanGains2(f32x2 {1, 1});
        REQUIRE(ApproxEqual(gains[0], 0.0f, k_epsilon));
        REQUIRE(ApproxEqual(gains[1], 1.0f, k_epsilon));
    }

    SUBCASE("constant power: left^2 + right^2 == 1") {
        for (int i = -10; i <= 10; i++) {
            auto const pan = (f32)i / 10.0f;
            auto const gains = EqualPanGains2(f32x2 {pan, pan});
            auto const left = gains[0];
            auto const right = gains[1];
            auto const power = (left * left) + (right * right);
            REQUIRE(ApproxEqual(power, 1.0f, k_epsilon));
        }
    }

    SUBCASE("symmetry: pan left == mirror of pan right") {
        for (int i = 0; i <= 10; i++) {
            auto const pan = (f32)i / 10.0f;
            auto const gains = EqualPanGains2(f32x2 {pan, -pan});
            // left of +pan should equal right of -pan
            REQUIRE(ApproxEqual(gains[0], gains[3], k_epsilon));
            REQUIRE(ApproxEqual(gains[1], gains[2], k_epsilon));
        }
    }

    return k_success;
}

// ======================================================================================
// Voice processing tests

static clap_host_t const k_stub_host {
    .clap_version = CLAP_VERSION,
    .host_data = nullptr,
    .name = "Test",
    .vendor = "Test",
    .url = "",
    .version = "1",
    .get_extension = [](clap_host_t const*, char const*) -> void const* { return nullptr; },
    .request_restart = [](clap_host_t const*) {},
    .request_process = [](clap_host_t const*) {},
    .request_callback = [](clap_host_t const*) {},
};

struct VoiceTestFixture {
    VoiceTestFixture(tests::Tester&) {
        // VoicePool requires 64-byte alignment (due to AtomicSwapBuffer with cacheline avoidance).
        // The test fixture arena only guarantees 16-byte alignment, so we allocate the pool
        // using the page allocator which provides page-aligned memory.
        pool = PageAllocator::Instance().New<VoicePool>();
        pool->master_random_seed = &master_random_seed;
        pool->PrepareToPlay();
    }
    ~VoiceTestFixture() { PageAllocator::Instance().Delete(pool); }

    u64 master_random_seed = 1;
    VoicePool* pool {};
    AudioProcessingContext context {
        .sample_rate = 44100,
        .process_block_size_max = k_block_size_max,
        .host = k_stub_host,
    };
    VoiceProcessingController controller {.layer_index = 0};
};

static AudioData CreateTestAudioData(Span<f32> buffer, u32 num_frames, u8 channels = 1) {
    for (u32 i = 0; i < num_frames * channels; ++i) {
        auto const frame_index = i / (u32)channels; // Intentional integer division.
        buffer[i] = Sin(k_two_pi<f32> * (f32)frame_index / (f32)num_frames);
    }
    return {
        .hash = 12345,
        .channels = channels,
        .sample_rate = 44100,
        .num_frames = num_frames,
        .format = AudioSampleFormat::Float32,
        .interleaved_samples = Span<f32 const> {buffer.data, num_frames * channels}.ToConstByteSpan(),
    };
}

static void StartTestSamplerVoice(VoiceTestFixture& fix,
                                  sample_lib::Region const& region,
                                  AudioData const& audio_data,
                                  u7 note = 60,
                                  f32 velocity = 0.8f,
                                  bool disable_vol_env = true) {
    VoiceStartParams::SamplerParams sampler_params {};
    Append(sampler_params.voice_sample_params,
           VoiceStartParams::SamplerParams::Region {
               .region = &region,
               .audio_data = &audio_data,
               .amp = 1.0f,
           });

    VoiceStartParams start_params {
        .initial_pitch = 0,
        .midi_key_trigger = {.note = note, .channel = 0},
        .note_num = note,
        .note_vel = velocity,
        .lfo_start_state = {},
        .num_frames_before_starting = 0,
        .params = Move(sampler_params),
        .disable_vol_env = disable_vol_env,
    };

    StartVoice(*fix.pool, fix.controller, start_params, fix.context);
}

static bool VoiceBufferHasNonZero(VoicePool& pool, u32 num_frames) {
    for (auto& v : pool.EnumerateActiveVoices())
        for (auto const i : Range(num_frames))
            if (v.buffer[i][0] != 0.0f || v.buffer[i][1] != 0.0f) return true;
    return false;
}

static bool AllVoiceBuffersWithinBounds(VoicePool& pool, u32 num_frames) {
    for (auto& v : pool.EnumerateActiveVoices())
        for (auto const i : Range(num_frames))
            if (!All(v.buffer[i] >= -k_erroneous_sample_value && v.buffer[i] <= k_erroneous_sample_value))
                return false;
    return true;
}

TEST_CASE(TestVoiceProcessingSampler) {
    auto& fix = tests::CreateOrFetchFixtureObject<VoiceTestFixture>(tester);

    Array<f32, 1024> sample_buf {};
    sample_lib::Region const region {
        .root_key = 60,
    };
    auto audio_data = CreateTestAudioData(sample_buf, 1024);

    SUBCASE("basic sampler voice produces non-zero output") {
        fix.controller.play_mode = param_values::PlayMode::Standard;
        fix.controller.vol_env_on = false;
        StartTestSamplerVoice(fix, region, audio_data);

        REQUIRE_EQ(fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed), 1u);

        ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);

        REQUIRE(VoiceBufferHasNonZero(*fix.pool, k_block_size_max));

        fix.pool->EndAllVoicesInstantly();
    }

    SUBCASE("sampler voice ends after sample exhausted") {
        Array<f32, 64> short_buf {};
        auto short_data = CreateTestAudioData(short_buf, 64);

        fix.controller.play_mode = param_values::PlayMode::Standard;
        fix.controller.vol_env_on = false;
        StartTestSamplerVoice(fix, region, short_data);

        for (int i = 0; i < 10; ++i)
            ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);

        REQUIRE_EQ(fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed), 0u);
    }

    SUBCASE("note-off sample ignores loop mode and ends") {
        Array<f32, 64> short_buf {};
        auto short_data = CreateTestAudioData(short_buf, 64);

        sample_lib::Region const note_off_region {
            .root_key = 60,
            .trigger = {.trigger_event = sample_lib::TriggerEvent::NoteOff},
        };

        fix.controller.play_mode = param_values::PlayMode::Standard;
        fix.controller.vol_env_on = false;
        fix.controller.loop_mode = param_values::LoopMode::Standard;
        fix.controller.loop = {.start = 0.0f, .end = 1.0f, .crossfade_size = 0.0f};
        DEFER {
            fix.controller.loop_mode = {};
            fix.controller.loop = {};
        };

        StartTestSamplerVoice(fix, note_off_region, short_data);

        for (int i = 0; i < 10; ++i)
            ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);

        REQUIRE_EQ(fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed), 0u);
    }

    SUBCASE("loop mode is ignored when volume envelope is off") {
        Array<f32, 64> short_buf {};
        auto short_data = CreateTestAudioData(short_buf, 64);

        fix.controller.play_mode = param_values::PlayMode::Standard;
        fix.controller.vol_env_on = false;
        fix.controller.loop_mode = param_values::LoopMode::Standard;
        fix.controller.loop = {.start = 0.0f, .end = 1.0f, .crossfade_size = 0.0f};
        DEFER {
            fix.controller.loop_mode = {};
            fix.controller.loop = {};
        };

        StartTestSamplerVoice(fix, region, short_data);

        for (int i = 0; i < 10; ++i)
            ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);

        REQUIRE_EQ(fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed), 0u);
    }

    SUBCASE("output stays within bounds") {
        fix.controller.play_mode = param_values::PlayMode::Standard;
        fix.controller.vol_env_on = false;
        StartTestSamplerVoice(fix, region, audio_data);

        ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);

        REQUIRE(AllVoiceBuffersWithinBounds(*fix.pool, k_block_size_max));

        fix.pool->EndAllVoicesInstantly();
    }

    SUBCASE("stereo sample produces output") {
        Array<f32, 2048> stereo_buf {};
        auto stereo_data = CreateTestAudioData(stereo_buf, 1024, 2);

        fix.controller.play_mode = param_values::PlayMode::Standard;
        fix.controller.vol_env_on = false;
        StartTestSamplerVoice(fix, region, stereo_data);

        ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);

        REQUIRE(VoiceBufferHasNonZero(*fix.pool, k_block_size_max));

        fix.pool->EndAllVoicesInstantly();
    }

    SUBCASE("reverse playback produces output within bounds") {
        fix.controller.play_mode = param_values::PlayMode::Standard;
        fix.controller.vol_env_on = false;
        fix.controller.reverse = true;
        StartTestSamplerVoice(fix, region, audio_data);

        ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);

        REQUIRE(VoiceBufferHasNonZero(*fix.pool, k_block_size_max));
        REQUIRE(AllVoiceBuffersWithinBounds(*fix.pool, k_block_size_max));

        fix.controller.reverse = false;
        fix.pool->EndAllVoicesInstantly();
    }

    SUBCASE("multiple voices can be active simultaneously") {
        fix.controller.play_mode = param_values::PlayMode::Standard;
        fix.controller.vol_env_on = false;

        StartTestSamplerVoice(fix, region, audio_data, 60);
        StartTestSamplerVoice(fix, region, audio_data, 64);
        StartTestSamplerVoice(fix, region, audio_data, 67);

        REQUIRE_EQ(fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed), 3u);

        ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);

        REQUIRE(AllVoiceBuffersWithinBounds(*fix.pool, k_block_size_max));

        fix.pool->EndAllVoicesInstantly();
    }

    SUBCASE("note off triggers voice ending") {
        fix.controller.play_mode = param_values::PlayMode::Standard;
        fix.controller.vol_env_on = true;
        StartTestSamplerVoice(fix, region, audio_data, 60, 0.8f, false);

        REQUIRE_EQ(fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed), 1u);

        NoteOff(*fix.pool, fix.controller, {.note = 60, .channel = 0});

        // Process enough blocks for the envelope release to complete.
        for (int i = 0; i < 500; ++i)
            ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);

        REQUIRE_EQ(fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed), 0u);
    }

    return k_success;
}

TEST_CASE(TestChokeVoices) {
    auto& fix = tests::CreateOrFetchFixtureObject<VoiceTestFixture>(tester);

    constexpr u32 k_num_frames = 8192;
    Array<f32, k_num_frames> buffer {};
    auto const audio_data = CreateTestAudioData(buffer, k_num_frames);

    constexpr u8 k_closed_group = 1;
    constexpr u8 k_cymbal_group = 2;
    sample_lib::Region const closed_hat {.root_key = 42, .trigger = {.choke_group = k_closed_group}};
    sample_lib::Region const open_hat {.root_key = 46, .trigger = {.choked_by_group = k_closed_group}};
    sample_lib::Region const cymbal {
        .root_key = 49,
        .trigger = {.choke_group = k_cymbal_group, .choked_by_group = k_cymbal_group},
    };
    sample_lib::Region const kick {.root_key = 36};

    fix.controller.play_mode = param_values::PlayMode::Standard;
    fix.controller.vol_env_on = true;
    DEFER { fix.pool->EndAllVoicesInstantly(); };

    auto const start = [&](sample_lib::Region const& region, bool disable_vol_env = false) {
        VoiceStartParams::SamplerParams::Region const starting {.region = &region, .audio_data = &audio_data};
        ChokeVoices(*fix.pool, fix.controller, {&starting, 1}, fix.context.sample_rate);
        StartTestSamplerVoice(fix, region, audio_data, (u7)region.root_key, 0.8f, disable_vol_env);
    };
    auto const voice_of = [&](sample_lib::Region const& region, usize nth = 0) -> Voice& {
        for (auto& v : fix.pool->EnumerateActiveVoices()) {
            if (v.sound_sources[0].source_data.Get<VoiceSoundSource::SampleSource>().region != &region)
                continue;
            if (nth-- == 0) return v;
        }
        PanicIfReached();
    };
    auto const is_ending = [](Voice const& v) {
        return v.vol_env.state == adsr::State::Release || v.volume_fade.IsFadingOut();
    };
    auto const is_choked = [](Voice const& v) {
        return v.volume_fade.IsFadingOut() && v.vol_env.state != adsr::State::Release;
    };

    SUBCASE("one-way") {
        start(open_hat);
        start(kick);
        start(closed_hat);
        CHECK(is_choked(voice_of(open_hat)));
        CHECK(!is_ending(voice_of(kick)));
        CHECK(!is_ending(voice_of(closed_hat)));

        // The open hat doesn't choke the closed hat, and neither chokes a repeat of itself.
        start(open_hat);
        start(closed_hat);
        CHECK(!is_ending(voice_of(closed_hat, 0)));
        CHECK(!is_ending(voice_of(closed_hat, 1)));
    }

    SUBCASE("a group that chokes itself ends the earlier voice of the same note, never the new one") {
        start(cymbal);
        start(cymbal);
        REQUIRE_EQ(fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed), 2u);
        auto const first_is_older = voice_of(cymbal, 0).time_started < voice_of(cymbal, 1).time_started;
        auto& older = voice_of(cymbal, first_is_older ? 0 : 1);
        auto& newer = voice_of(cymbal, first_is_older ? 1 : 0);
        CHECK(is_choked(older));
        CHECK(!is_ending(newer));
    }

    SUBCASE("regions without choke fields leave voices alone") {
        start(open_hat);
        start(cymbal);
        start(kick);
        start(kick);
        for (auto& v : fix.pool->EnumerateActiveVoices())
            CHECK(!is_ending(v));
    }

    SUBCASE("a choked voice is faded out quickly, whatever its volume envelope") {
        SUBCASE("layer envelope on") { start(open_hat); }
        SUBCASE("layer envelope off") {
            fix.controller.vol_env_on = false;
            start(open_hat);
        }
        SUBCASE("voice started without an envelope") { start(open_hat, true); }

        start(closed_hat);
        CHECK(is_choked(voice_of(open_hat)));

        // Long enough for the fade, far too short for the sample to reach its end.
        for (auto _ : Range(1024 / k_block_size_max))
            ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);
        for (auto& v : fix.pool->EnumerateActiveVoices())
            CHECK(v.sound_sources[0].source_data.Get<VoiceSoundSource::SampleSource>().region != &open_hat);
        CHECK_EQ(fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed), 1u);
        fix.controller.vol_env_on = true;
    }

    return k_success;
}

TEST_CASE(TestCrossfadeOutVoicesForLegato) {
    auto& fix = tests::CreateOrFetchFixtureObject<VoiceTestFixture>(tester);

    constexpr u32 k_num_frames = 8192;
    Array<f32, k_num_frames> buffer {};
    auto const audio_data = CreateTestAudioData(buffer, k_num_frames);

    sample_lib::Region const region {.root_key = 60};

    fix.controller.play_mode = param_values::PlayMode::Standard;
    fix.controller.vol_env_on = true;
    DEFER { fix.pool->EndAllVoicesInstantly(); };

    SUBCASE("a sounding note is faded out, with its envelope left alone") {
        StartTestSamplerVoice(fix, region, audio_data, 60, 0.8f, false);
        CrossfadeOutVoicesForLegato(*fix.pool, fix.controller, fix.context.sample_rate, 50);
        for (auto& v : fix.pool->EnumerateActiveVoices()) {
            CHECK(v.volume_fade.IsFadingOut());
            CHECK(v.vol_env.state != adsr::State::Release);
        }

        // Shorter than the fade.
        for (auto _ : Range(1024 / k_block_size_max))
            ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);
        CHECK_EQ(fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed), 1u);

        // Longer than the fade, far too short for the sample to reach its end.
        for (auto _ : Range(2048 / k_block_size_max))
            ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);
        CHECK_EQ(fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed), 0u);
    }

    SUBCASE("the fade lasts for the time given") {
        StartTestSamplerVoice(fix, region, audio_data, 60, 0.8f, false);
        CrossfadeOutVoicesForLegato(*fix.pool, fix.controller, fix.context.sample_rate, 5);

        // Longer than 5 ms, shorter than the 50 ms of the case above.
        for (auto _ : Range(1024 / k_block_size_max))
            ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);
        CHECK_EQ(fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed), 0u);
    }

    SUBCASE("a release sample is left to play out") {
        StartTestSamplerVoice(fix, region, audio_data, 60, 0.8f, true);
        CrossfadeOutVoicesForLegato(*fix.pool, fix.controller, fix.context.sample_rate, 50);
        for (auto& v : fix.pool->EnumerateActiveVoices())
            CHECK(!v.volume_fade.IsFadingOut());
    }

    return k_success;
}

TEST_CASE(TestRegionEndFrame) {
    auto& fix = tests::CreateOrFetchFixtureObject<VoiceTestFixture>(tester);

    constexpr u32 k_num_frames = 8192;
    constexpr u32 k_num_blocks = 4;
    static_assert(k_num_blocks * k_block_size_max < k_num_frames / 4);

    auto sample_buf = tester.scratch_arena.Alloc<f32>(k_num_frames);
    auto const audio_data = CreateTestAudioData(sample_buf, k_num_frames);

    sample_lib::Region const region_with_end {
        .root_key = 60,
        .audio_props = {.end_frame = 16u},
    };
    sample_lib::Region const region_without_end {
        .root_key = 60,
    };

    fix.controller.play_mode = param_values::PlayMode::Standard;
    fix.controller.vol_env_on = false;
    DEFER {
        fix.pool->EndAllVoicesInstantly();
        fix.controller.vol_env_on = false;
        fix.controller.reverse = false;
        fix.controller.sample_offset_01 = 0;
        fix.controller.loop_mode = {};
        fix.controller.loop = {};
    };

    auto const voice_is_active_after_processing = [&](sample_lib::Region const& region) {
        StartTestSamplerVoice(fix, region, audio_data, 60, 0.8f, !fix.controller.vol_env_on);
        for (auto _ : Range(k_num_blocks))
            ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);
        return fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed) != 0;
    };

    SUBCASE("playback stops at the end frame") { CHECK(!voice_is_active_after_processing(region_with_end)); }

    SUBCASE("without an end frame the whole sample plays") {
        CHECK(voice_is_active_after_processing(region_without_end));
    }

    SUBCASE("a loop overrides the end frame") {
        fix.controller.vol_env_on = true;
        fix.controller.loop_mode = param_values::LoopMode::Standard;
        fix.controller.loop = {.start = 0.0f, .end = 1.0f, .crossfade_size = 0.0f};
        CHECK(voice_is_active_after_processing(region_with_end));
    }

    SUBCASE("starting past the end frame plays to the end of the sample") {
        fix.controller.sample_offset_01 = 0.5f;
        CHECK(voice_is_active_after_processing(region_with_end));
    }

    SUBCASE("reverse playback starts at the end frame") {
        fix.controller.reverse = true;
        CHECK(!voice_is_active_after_processing(region_with_end));
    }

    SUBCASE("reverse playback without an end frame plays the whole sample") {
        fix.controller.reverse = true;
        CHECK(voice_is_active_after_processing(region_without_end));
    }

    return k_success;
}

TEST_CASE(TestGranularShareGrains) {
    auto& fix = tests::CreateOrFetchFixtureObject<VoiceTestFixture>(tester);

    Array<f32, 4096> sample_buf {};
    sample_lib::Region const region {.root_key = 60};
    auto const audio_data = CreateTestAudioData(sample_buf, 4096);

    fix.controller.play_mode = param_values::PlayMode::GranularFixed;
    fix.controller.vol_env_on = false;
    fix.controller.granular = {
        .position = 0.5f,
        .density = 0.5f,
        .length_ms = 50.0f,
        .smoothing = 0.5f,
        .share_grains = true,
    };
    DEFER {
        fix.pool->EndAllVoicesInstantly();
        fix.controller.granular = {};
    };

    constexpr u32 k_num_blocks = 1000;
    constexpr u32 k_chord_size = 4;

    auto const count_spawns = [&](u32 num_notes, Array<u32, k_chord_size>& spawns_per_voice) {
        fix.pool->EndAllVoicesInstantly();
        for (auto const note_index : Range(num_notes))
            StartTestSamplerVoice(fix, region, audio_data, (u7)(60 + (note_index * 4)));

        u32 total = 0;
        for (auto const _ : Range(k_num_blocks)) {
            ProcessVoices(*fix.pool, k_block_size_max, fix.context, false);
            Bitset<k_block_size_max> frames_seen {};
            u32 voice_index = 0;
            for (auto& v : fix.pool->EnumerateActiveVoices()) {
                // Each tick goes to exactly one voice.
                CHECK((frames_seen & v.shared_clock_spawn_frames).NumSet() == 0);
                frames_seen |= v.shared_clock_spawn_frames;
                spawns_per_voice[voice_index++] += (u32)v.shared_clock_spawn_frames.NumSet();
            }
            total += (u32)frames_seen.NumSet();
        }
        return total;
    };

    Array<u32, k_chord_size> single_spawns {};
    Array<u32, k_chord_size> chord_spawns {};
    auto const single_total = count_spawns(1, single_spawns);
    auto const chord_total = count_spawns(k_chord_size, chord_spawns);

    CHECK_GT(single_total, 0u);
    CHECK_EQ(chord_total, single_total);
    for (auto const spawns : chord_spawns)
        CHECK_GT(spawns, 0u);

    SUBCASE("identical variation distributes grains the same regardless of voice slot order") {
        fix.controller.granular.variation_mode = param_values::VariationMode::IdenticalOnEachKey;
        constexpr Array<u7, 3> k_chord = {60, 64, 67};

        auto const spawn_pattern_per_note = [&](bool reverse_note_on_order) {
            fix.pool->EndAllVoicesInstantly();
            for (auto const note_index : Range(k_chord.size))
                StartTestSamplerVoice(
                    fix,
                    region,
                    audio_data,
                    k_chord[reverse_note_on_order ? k_chord.size - 1 - note_index : note_index]);

            Array<u64, k_chord.size> hashes {};
            for (auto const block_index : Range(200u)) {
                ProcessVoices(*fix.pool, k_block_size_max, fix.context, false);
                for (auto& v : fix.pool->EnumerateActiveVoices()) {
                    auto const note_index = (usize)(Find(k_chord, v.note_num).Value());
                    for (auto const frame : Range(k_block_size_max))
                        if (v.shared_clock_spawn_frames.Get(frame))
                            hashes[note_index] =
                                (hashes[note_index] * 31) + (block_index * k_block_size_max) + frame + 1;
                }
            }
            return hashes;
        };

        auto const forward = spawn_pattern_per_note(false);
        auto const reversed = spawn_pattern_per_note(true);
        for (auto const note_index : Range(k_chord.size))
            CHECK_EQ(forward[note_index], reversed[note_index]);
    }

    return k_success;
}

TEST_CASE(TestVoiceProcessingGranular) {
    auto& fix = tests::CreateOrFetchFixtureObject<VoiceTestFixture>(tester);

    Array<f32, 4096> sample_buf {};
    sample_lib::Region const region {
        .root_key = 60,
    };
    auto audio_data = CreateTestAudioData(sample_buf, 4096);

    SUBCASE("granular with zero-length buffer from frames_before_starting does not crash") {
        fix.controller.play_mode = param_values::PlayMode::GranularPlayback;
        fix.controller.vol_env_on = false;
        fix.controller.granular = {
            .speed = 1.0f,
            .density = 0.5f,
            .length_ms = 50.0f,
            .spread = 0.1f,
            .smoothing = 0.5f,
        };

        // Start the voice with num_frames_before_starting == k_block_size_max so the first
        // processing block produces a zero-length output buffer for the granular code path.
        VoiceStartParams::SamplerParams sampler_params {};
        Append(sampler_params.voice_sample_params,
               VoiceStartParams::SamplerParams::Region {
                   .region = &region,
                   .audio_data = &audio_data,
                   .amp = 1.0f,
               });
        VoiceStartParams start_params {
            .initial_pitch = 0,
            .midi_key_trigger = {.note = 60, .channel = 0},
            .note_num = 60,
            .note_vel = 0.8f,
            .lfo_start_state = {},
            .num_frames_before_starting = k_block_size_max,
            .params = Move(sampler_params),
            .disable_vol_env = true,
        };
        StartVoice(*fix.pool, fix.controller, start_params, fix.context);

        // First block: buffer is entirely consumed by frames_before_starting, giving size 0.
        ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);

        // Voice should still be active (it hasn't started producing audio yet).
        REQUIRE_EQ(fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed), 1u);

        // Subsequent blocks should produce audio normally.
        bool found_nonzero = false;
        for (int block = 0; block < 100 && !found_nonzero; ++block) {
            ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);
            found_nonzero = VoiceBufferHasNonZero(*fix.pool, k_block_size_max);
        }
        REQUIRE(found_nonzero);

        fix.pool->EndAllVoicesInstantly();
    }

    SUBCASE("granular voice ends after sample exhausted") {
        Array<f32, 512> short_buf {};
        auto short_data = CreateTestAudioData(short_buf, 512);

        fix.controller.play_mode = param_values::PlayMode::GranularPlayback;
        fix.controller.vol_env_on = false;
        fix.controller.granular = {
            .speed = 1.0f,
            .density = 0.5f,
            .length_ms = 20.0f,
            .spread = 0.1f,
            .smoothing = 0.5f,
        };

        StartTestSamplerVoice(fix, region, short_data);

        for (int i = 0; i < 200; ++i)
            ProcessVoices(*fix.pool, k_block_size_max, fix.context, false);

        REQUIRE_EQ(fix.pool->num_active_voices.Load(LoadMemoryOrder::Relaxed), 0u);
    }

    return k_success;
}

TEST_CASE(TestVoiceProcessingNonTypicalBufferSizes) {
    auto& fix = tests::CreateOrFetchFixtureObject<VoiceTestFixture>(tester);

    Array<f32, 4096> sample_buf {};
    sample_lib::Region const region {
        .root_key = 60,
    };
    auto audio_data = CreateTestAudioData(sample_buf, 4096);

    constexpr u32 k_block_sizes[] = {1, 2, 3, 7, 13, 15, 16, 17, 31, k_block_size_max};
    constexpr param_values::PlayMode k_modes[] = {
        param_values::PlayMode::Standard,
        param_values::PlayMode::GranularPlayback,
        param_values::PlayMode::GranularFixed,
    };

    for (auto const mode : k_modes) {
        for (auto const block_size : k_block_sizes) {
            // Test note-start offsets from 0 up to block_size - 1.
            for (u32 offset = 0; offset < block_size; ++offset) {
                fix.controller.play_mode = mode;
                fix.controller.vol_env_on = false;
                fix.controller.granular = {
                    .speed = 1.0f,
                    .position = 0.5f,
                    .density = 0.8f,
                    .length_ms = 20.0f,
                    .spread = 0.2f,
                    .smoothing = 0.5f,
                };

                VoiceStartParams::SamplerParams sampler_params {};
                Append(sampler_params.voice_sample_params,
                       VoiceStartParams::SamplerParams::Region {
                           .region = &region,
                           .audio_data = &audio_data,
                           .amp = 1.0f,
                       });
                VoiceStartParams start_params {
                    .initial_pitch = 0,
                    .midi_key_trigger = {.note = 60, .channel = 0},
                    .note_num = 60,
                    .note_vel = 0.8f,
                    .lfo_start_state = {},
                    .num_frames_before_starting = offset,
                    .params = Move(sampler_params),
                    .disable_vol_env = true,
                };
                StartVoice(*fix.pool, fix.controller, start_params, fix.context);

                // Process several blocks to exercise grain spawning and mixing.
                for (int block = 0; block < 20; ++block)
                    ProcessVoices(*fix.pool, block_size, fix.context, true);

                REQUIRE(AllVoiceBuffersWithinBounds(*fix.pool, block_size));

                fix.pool->EndAllVoicesInstantly();
            }
        }
    }

    return k_success;
}

// Pins the exact random draws so a refactor can't silently change them. If this fails, the change breaks
// backwards compatibility for existing DAW projects; see the note where voices start.
TEST_CASE(TestVoiceRandomDrawsAreStable) {
    auto& fix = tests::CreateOrFetchFixtureObject<VoiceTestFixture>(tester);
    fix.controller.play_mode = param_values::PlayMode::Standard;
    fix.controller.vol_env_on = false;
    fix.controller.granular.variation_mode = param_values::VariationMode::DifferentOnEveryNote;
    fix.controller.lfo.variation_mode = param_values::VariationMode::DifferentOnEveryNote;

    auto const active_voice = [&]() -> Voice& {
        for (auto& v : fix.pool->EnumerateActiveVoices())
            return v;
        PanicIfReached();
    };

    Array<f32, 4096> sample_buf {};
    sample_lib::Region const region {.root_key = 60};
    auto audio_data = CreateTestAudioData(sample_buf, 4096);

    SUBCASE("voice start") {
        fix.master_random_seed = 1234;
        StartTestSamplerVoice(fix, region, audio_data);
        auto const& voice = active_voice();
        CHECK_EQ(voice.random_seed[0], 790109403u);
        CHECK_EQ(voice.random_seed[1], 3138188827u);
        CHECK_EQ(voice.random_seed[2], 1307600165u);
        CHECK_EQ(voice.random_seed[3], 2546442551u);
        CHECK_EQ(voice.lfo.random_state, 1880770214u);
        CHECK_EQ(fix.master_random_seed, 15755400384260045073ull);
        fix.pool->EndAllVoicesInstantly();
    }

    SUBCASE("voice start inheriting free-running LFO state") {
        fix.master_random_seed = 1234;
        VoiceStartParams::SamplerParams sampler_params {};
        Append(sampler_params.voice_sample_params,
               VoiceStartParams::SamplerParams::Region {
                   .region = &region,
                   .audio_data = &audio_data,
                   .amp = 1.0f,
               });
        StartVoice(*fix.pool,
                   fix.controller,
                   {
                       .initial_pitch = 0,
                       .midi_key_trigger = {.note = 60, .channel = 0},
                       .note_num = 60,
                       .note_vel = 0.8f,
                       .lfo_start_state = {.random_state = 99},
                       .num_frames_before_starting = 0,
                       .params = Move(sampler_params),
                       .disable_vol_env = true,
                   },
                   fix.context);
        CHECK_EQ(active_voice().lfo.random_state, 99u);
        // Same draws as a voice that doesn't inherit.
        CHECK_EQ(fix.master_random_seed, 15755400384260045073ull);
        fix.pool->EndAllVoicesInstantly();
    }

    SUBCASE("granular grain draws") {
        fix.master_random_seed = 1234;
        fix.controller.play_mode = param_values::PlayMode::GranularPlayback;
        fix.controller.granular = {
            .speed = 1.0f,
            .density = 0.7f,
            .length_ms = 30.0f,
            .spread = 0.3f,
            .smoothing = 0.5f,
            .random_pan = 0.5f,
            .random_detune = 0.5f,
            .random_direction = 0.5f,
        };
        StartTestSamplerVoice(fix, region, audio_data);
        for (auto _ : Range(4))
            ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);
        auto const& voice = active_voice();
        CHECK_EQ(voice.granular_random_seed[0], 1914549177u);
        CHECK_EQ(voice.granular_random_seed[1], 1999904904u);
        CHECK_EQ(voice.granular_random_seed[2], 2969056295u);
        CHECK_EQ(voice.granular_random_seed[3], 1358338367u);
        fix.pool->EndAllVoicesInstantly();
    }

    SUBCASE("white noise draws") {
        fix.master_random_seed = 1234;
        StartVoice(*fix.pool,
                   fix.controller,
                   {
                       .initial_pitch = 0,
                       .midi_key_trigger = {.note = 60, .channel = 0},
                       .note_num = 60,
                       .note_vel = 0.8f,
                       .lfo_start_state = {},
                       .num_frames_before_starting = 0,
                       .params = VoiceStartParams::WaveformParams {.type = WaveformType::WhiteNoiseStereo,
                                                                   .amp = 1.0f},
                       .disable_vol_env = true,
                   },
                   fix.context);
        ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);
        auto const& voice = active_voice();
        CHECK_EQ(voice.random_seed[0], 2708405840u);
        CHECK_EQ(voice.random_seed[1], 4237695296u);
        CHECK_EQ(voice.random_seed[2], 1282332051u);
        CHECK_EQ(voice.random_seed[3], 3663055939u);
        fix.pool->EndAllVoicesInstantly();
    }

    return k_success;
}

TEST_CASE(TestWaveformVoiceIsScaledByNoteAmp) {
    auto& fix = tests::CreateOrFetchFixtureObject<VoiceTestFixture>(tester);
    fix.controller.play_mode = param_values::PlayMode::Standard;
    fix.controller.vol_env_on = false;

    using RenderedFrames = Array<f32x2, k_block_size_max>;

    auto const render = [&](WaveformType type, f32 amp) {
        fix.master_random_seed = 1234;
        StartVoice(*fix.pool,
                   fix.controller,
                   {
                       .initial_pitch = 0,
                       .midi_key_trigger = {.note = 60, .channel = 0},
                       .note_num = 60,
                       .note_vel = 0.8f,
                       .lfo_start_state = {},
                       .num_frames_before_starting = 0,
                       .params = VoiceStartParams::WaveformParams {.type = type, .amp = amp},
                       .disable_vol_env = true,
                   },
                   fix.context);
        ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);
        RenderedFrames frames {};
        for (auto& v : fix.pool->EnumerateActiveVoices())
            for (auto const frame_index : Range(k_block_size_max))
                frames[frame_index] = v.buffer[frame_index];
        fix.pool->EndAllVoicesInstantly();
        return frames;
    };

    for (auto const type : Array {WaveformType::Sine,
                                  WaveformType::WhiteNoiseMono,
                                  WaveformType::WhiteNoiseStereo,
                                  WaveformType::Triangle,
                                  WaveformType::Saw,
                                  WaveformType::Square}) {
        auto const full = render(type, 1.0f);
        auto const quarter = render(type, 0.25f);

        f32 full_peak = 0;
        for (auto const frame_index : Range(k_block_size_max)) {
            full_peak = Max(full_peak, Abs(full[frame_index][0]), Abs(full[frame_index][1]));
            for (auto const channel : Range(2))
                CHECK_APPROX_EQ(quarter[frame_index][channel], full[frame_index][channel] * 0.25f, 1e-6f);
        }
        CHECK(full_peak > 0.01f);
    }

    return k_success;
}

TEST_CASE(TestSineVoiceStaysCleanOverLongNote) {
    auto& fix = tests::CreateOrFetchFixtureObject<VoiceTestFixture>(tester);
    fix.controller.play_mode = param_values::PlayMode::Standard;
    fix.controller.vol_env_on = false;

    StartVoice(*fix.pool,
               fix.controller,
               {
                   .initial_pitch = 0,
                   .midi_key_trigger = {.note = 96, .channel = 0},
                   .note_num = 96,
                   .note_vel = 0.8f,
                   .lfo_start_state = {},
                   .num_frames_before_starting = 0,
                   .params = VoiceStartParams::WaveformParams {.type = WaveformType::Sine, .amp = 1.0f},
                   .disable_vol_env = true,
               },
               fix.context);

    f64 turns_per_frame = 0;
    for (auto& v : fix.pool->EnumerateActiveVoices())
        turns_per_frame = v.sound_sources[0].pitch_ratio;
    REQUIRE(turns_per_frame > 0);

    // Lost phase precision doubles its noise each time the note's length doubles. The threshold below is far
    // enough under the audible range to catch that after a couple of seconds.
    for (auto _ : Range((u32)(fix.context.sample_rate * 2) / k_block_size_max))
        ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);

    // Least-squares fit of an ideal sine of the known frequency to the next stretch of output; whatever is
    // left over is distortion and noise.
    Array<f64, k_block_size_max * 128> rendered;
    for (auto const block_index : Range(rendered.size / k_block_size_max)) {
        ProcessVoices(*fix.pool, k_block_size_max, fix.context, true);
        for (auto& v : fix.pool->EnumerateActiveVoices())
            for (auto const frame_index : Range(k_block_size_max))
                rendered[(block_index * k_block_size_max) + frame_index] = (f64)v.buffer[frame_index][0];
    }
    fix.pool->EndAllVoicesInstantly();

    f64 sin_sin = 0;
    f64 sin_cos = 0;
    f64 cos_cos = 0;
    f64 sin_rendered = 0;
    f64 cos_rendered = 0;
    for (auto const frame_index : Range(rendered.size)) {
        auto const phase = k_two_pi<f64> * turns_per_frame * (f64)frame_index;
        auto const sin = __builtin_sin(phase);
        auto const cos = __builtin_cos(phase);
        sin_sin += sin * sin;
        sin_cos += sin * cos;
        cos_cos += cos * cos;
        sin_rendered += sin * rendered[frame_index];
        cos_rendered += cos * rendered[frame_index];
    }
    auto const determinant = (sin_sin * cos_cos) - (sin_cos * sin_cos);
    auto const sin_gain = ((sin_rendered * cos_cos) - (cos_rendered * sin_cos)) / determinant;
    auto const cos_gain = ((cos_rendered * sin_sin) - (sin_rendered * sin_cos)) / determinant;

    f64 signal_power = 0;
    f64 residual_power = 0;
    for (auto const frame_index : Range(rendered.size)) {
        auto const phase = k_two_pi<f64> * turns_per_frame * (f64)frame_index;
        auto const ideal = (sin_gain * __builtin_sin(phase)) + (cos_gain * __builtin_cos(phase));
        signal_power += ideal * ideal;
        auto const residual = rendered[frame_index] - ideal;
        residual_power += residual * residual;
    }
    REQUIRE(signal_power > 0);
    auto const residual_db = 10 * __builtin_log10(residual_power / signal_power);
    tester.log.Debug("Sine residual: {} dB", residual_db);
    CHECK(residual_db < -120);

    return k_success;
}

// Presets bake in a granular seed, so the stream it produces is pinned like the master-seed draws above.
TEST_CASE(TestGranularVariationModes) {
    auto& fix = tests::CreateOrFetchFixtureObject<VoiceTestFixture>(tester);
    fix.controller.play_mode = param_values::PlayMode::GranularPlayback;
    fix.controller.vol_env_on = false;
    fix.controller.granular.seed = 7;

    Array<f32, 4096> sample_buf {};
    sample_lib::Region const region {.root_key = 60};
    auto audio_data = CreateTestAudioData(sample_buf, 4096);

    struct Result {
        u32x4 granular_random_seed;
        u64 master_random_seed_after;
    };
    auto const start = [&](u64 master_random_seed, u7 note) -> Result {
        fix.master_random_seed = master_random_seed;
        StartTestSamplerVoice(fix, region, audio_data, note);
        Result result {};
        for (auto& v : fix.pool->EnumerateActiveVoices())
            result.granular_random_seed = v.granular_random_seed;
        result.master_random_seed_after = fix.master_random_seed;
        fix.pool->EndAllVoicesInstantly();
        return result;
    };
    auto const same = [](u32x4 a, u32x4 b) { return All(a == b); };

    SUBCASE("identical on all notes") {
        fix.controller.granular.variation_mode = param_values::VariationMode::IdenticalOnAllNotes;
        auto const a = start(1234, 60);
        CHECK(same(a.granular_random_seed, start(999, 60).granular_random_seed));
        CHECK(same(a.granular_random_seed, start(1234, 64).granular_random_seed));

        // The master seed advances exactly as it does in Performance mode.
        CHECK_EQ(a.master_random_seed_after, 15755400384260045073ull);

        CHECK_EQ(a.granular_random_seed[0], 1348644999u);
        CHECK_EQ(a.granular_random_seed[1], 2001189359u);
        CHECK_EQ(a.granular_random_seed[2], 1210227535u);
        CHECK_EQ(a.granular_random_seed[3], 1380255225u);

        fix.controller.granular.seed = 8;
        CHECK(!same(a.granular_random_seed, start(1234, 60).granular_random_seed));
    }

    SUBCASE("identical on each key") {
        fix.controller.granular.variation_mode = param_values::VariationMode::IdenticalOnEachKey;
        auto const a = start(1234, 60);
        CHECK(same(a.granular_random_seed, start(999, 60).granular_random_seed));
        CHECK(!same(a.granular_random_seed, start(1234, 64).granular_random_seed));
        CHECK_EQ(a.master_random_seed_after, 15755400384260045073ull);

        CHECK_EQ(a.granular_random_seed[0], 1782879839u);
        CHECK_EQ(a.granular_random_seed[1], 44886013u);
        CHECK_EQ(a.granular_random_seed[2], 381245659u);
        CHECK_EQ(a.granular_random_seed[3], 2816732097u);
    }

    fix.controller.granular.variation_mode = param_values::VariationMode::DifferentOnEveryNote;
    return k_success;
}

// Presets bake in an LFO seed, so the random LFO state it produces is pinned too.
TEST_CASE(TestLfoVariationModes) {
    auto& fix = tests::CreateOrFetchFixtureObject<VoiceTestFixture>(tester);
    fix.controller.play_mode = param_values::PlayMode::Standard;
    fix.controller.vol_env_on = false;
    fix.controller.lfo.seed = 7;

    Array<f32, 4096> sample_buf {};
    sample_lib::Region const region {.root_key = 60};
    auto audio_data = CreateTestAudioData(sample_buf, 4096);

    struct Result {
        u32 lfo_random_state;
        u64 master_random_seed_after;
    };
    auto const start = [&](u64 master_random_seed, u7 note) -> Result {
        fix.master_random_seed = master_random_seed;
        StartTestSamplerVoice(fix, region, audio_data, note);
        Result result {};
        for (auto& v : fix.pool->EnumerateActiveVoices())
            result.lfo_random_state = v.lfo.random_state;
        result.master_random_seed_after = fix.master_random_seed;
        fix.pool->EndAllVoicesInstantly();
        return result;
    };

    SUBCASE("identical on all notes") {
        fix.controller.lfo.variation_mode = param_values::VariationMode::IdenticalOnAllNotes;
        auto const a = start(1234, 60);
        CHECK_EQ(a.lfo_random_state, start(999, 60).lfo_random_state);
        CHECK_EQ(a.lfo_random_state, start(1234, 64).lfo_random_state);

        // The master seed advances exactly as it does in Performance mode.
        CHECK_EQ(a.master_random_seed_after, 15755400384260045073ull);

        CHECK_EQ(a.lfo_random_state, 2391429707u);

        fix.controller.lfo.seed = 8;
        CHECK_NEQ(a.lfo_random_state, start(1234, 60).lfo_random_state);
    }

    SUBCASE("identical on each key") {
        fix.controller.lfo.variation_mode = param_values::VariationMode::IdenticalOnEachKey;
        auto const a = start(1234, 60);
        CHECK_EQ(a.lfo_random_state, start(999, 60).lfo_random_state);
        CHECK_NEQ(a.lfo_random_state, start(1234, 64).lfo_random_state);
        CHECK_EQ(a.master_random_seed_after, 15755400384260045073ull);

        CHECK_EQ(a.lfo_random_state, 3984787369u);
    }

    fix.controller.lfo.variation_mode = param_values::VariationMode::DifferentOnEveryNote;
    return k_success;
}

TEST_CASE(TestTimbreXfadeIndependentOfRegionOrder) {
    auto& fix = tests::CreateOrFetchFixtureObject<VoiceTestFixture>(tester);
    auto& voice = fix.pool->voices[0];

    sample_lib::Region const soft {.timbre_layering = {.layer_range = sample_lib::Range<u8> {0, 90}}};
    sample_lib::Region const loud {.timbre_layering = {.layer_range = sample_lib::Range<u8> {10, 100}}};

    struct Gains {
        f32 soft;
        f32 loud;
    };

    auto const xfade_gains = [&](bool loud_declared_first, f32 knob_pos_01) {
        for (auto const index : Range(2u)) {
            auto& s = voice.sound_sources[index];
            s.is_active = true;
            s.source_data = VoiceSoundSource::SampleSource {};
            s.source_data.Get<VoiceSoundSource::SampleSource>().region =
                ((index == 0) == loud_declared_first) ? &loud : &soft;
        }
        UpdateXfade(voice, {.timbre_01 = knob_pos_01}, true);
        auto const& first = voice.sound_sources[0].source_data.Get<VoiceSoundSource::SampleSource>();
        auto const& second = voice.sound_sources[1].source_data.Get<VoiceSoundSource::SampleSource>();
        for (auto& s : voice.sound_sources)
            s.is_active = false;
        return loud_declared_first ? Gains {.soft = second.xfade_vol, .loud = first.xfade_vol}
                                   : Gains {.soft = first.xfade_vol, .loud = second.xfade_vol};
    };

    for (auto const loud_declared_first : Array {false, true}) {
        CAPTURE(loud_declared_first);

        auto const at_overlap_start = xfade_gains(loud_declared_first, 10.0f / 99);
        CHECK_APPROX_EQ(at_overlap_start.soft, 1.0f, 0.001f);
        CHECK_APPROX_EQ(at_overlap_start.loud, 0.0f, 0.001f);

        auto const at_overlap_middle = xfade_gains(loud_declared_first, 50.0f / 99);
        CHECK_APPROX_EQ(at_overlap_middle.soft, at_overlap_middle.loud, 0.001f);

        auto const near_overlap_end = xfade_gains(loud_declared_first, 89.99f / 99);
        CHECK_APPROX_EQ(near_overlap_end.soft, 0.0f, 0.001f);
        CHECK_APPROX_EQ(near_overlap_end.loud, 1.0f, 0.001f);
    }

    return k_success;
}

TEST_CASE(TestTimbreXfadeTwoDimensions) {
    auto& fix = tests::CreateOrFetchFixtureObject<VoiceTestFixture>(tester);
    auto& voice = fix.pool->voices[0];
    DEFER {
        for (auto& s : voice.sound_sources)
            s.is_active = false;
    };

    auto const set_regions = [&](Span<sample_lib::Region const> regions) {
        ASSERT(regions.size <= voice.sound_sources.size);
        for (auto const [index, s] : Enumerate(voice.sound_sources)) {
            s.is_active = index < regions.size;
            if (!s.is_active) continue;
            s.source_data = VoiceSoundSource::SampleSource {};
            s.source_data.Get<VoiceSoundSource::SampleSource>().region = &regions[index];
        }
    };
    auto const gain = [&](usize index) {
        return voice.sound_sources[index].source_data.Get<VoiceSoundSource::SampleSource>().xfade_vol;
    };

    constexpr sample_lib::Range<u8> k_low {0, 60};
    constexpr sample_lib::Range<u8> k_high {40, 100};

    SUBCASE("a pair on one dimension gets identical gains from both calculations") {
        auto const regions = Array {
            sample_lib::Region {.timbre_layering = {.layer_range = k_low}},
            sample_lib::Region {.timbre_layering = {.layer_range = k_high}},
        };
        set_regions(regions);
        for (auto const step : Range(1000)) {
            auto const knob_pos_01 = (f32)step / 999;
            UpdateXfade(voice, {.timbre_01 = knob_pos_01}, true);
            for (auto const index : Range(regions.size))
                CHECK_EQ(gain(index),
                         Clamp01(TimbreAxisGain(voice,
                                                regions[index],
                                                sample_lib::TimbreAxis::First,
                                                knob_pos_01 * 99)));
        }
    }

    SUBCASE("2 by 2 grid") {
        auto const regions = Array {
            sample_lib::Region {.timbre_layering = {.layer_range = k_low, .layer_range_2 = k_low}},
            sample_lib::Region {.timbre_layering = {.layer_range = k_high, .layer_range_2 = k_low}},
            sample_lib::Region {.timbre_layering = {.layer_range = k_low, .layer_range_2 = k_high}},
            sample_lib::Region {.timbre_layering = {.layer_range = k_high, .layer_range_2 = k_high}},
        };
        set_regions(regions);
        auto const check_gains = [&](TimbrePositions positions, Array<f32, 4> expected) {
            CAPTURE(positions.timbre_01);
            CAPTURE(positions.timbre_2_01);
            UpdateXfade(voice, positions, true);
            for (auto const index : Range(regions.size))
                CHECK_APPROX_EQ(gain(index), expected[index], 0.001f);
        };
        constexpr f32 k_middle = 50.0f / 99;

        // corners
        check_gains({0, 0}, {1, 0, 0, 0});
        check_gains({1, 0}, {0, 1, 0, 0});
        check_gains({0, 1}, {0, 0, 1, 0});
        check_gains({1, 1}, {0, 0, 0, 1});

        // edges
        check_gains({k_middle, 0}, {0.7071f, 0.7071f, 0, 0});
        check_gains({k_middle, 1}, {0, 0, 0.7071f, 0.7071f});
        check_gains({0, k_middle}, {0.7071f, 0, 0.7071f, 0});
        check_gains({1, k_middle}, {0, 0.7071f, 0, 0.7071f});

        // centre
        check_gains({k_middle, k_middle}, {0.5f, 0.5f, 0.5f, 0.5f});

        // The power is constant wherever the knobs are.
        for (auto const step : Range(100)) {
            for (auto const step_2 : Range(100)) {
                UpdateXfade(voice, {(f32)step / 99, (f32)step_2 / 99}, true);
                f32 power = 0;
                for (auto const index : Range(regions.size))
                    power += gain(index) * gain(index);
                CHECK_APPROX_EQ(power, 1.0f, 0.01f);
            }
        }
    }

    SUBCASE("layers with only the second dimension follow only the second knob") {
        auto const regions = Array {
            sample_lib::Region {.timbre_layering = {.layer_range_2 = k_low}},
            sample_lib::Region {.timbre_layering = {.layer_range_2 = k_high}},
            sample_lib::Region {},
        };
        set_regions(regions);
        for (auto const timbre_01 : Array {0.0f, 0.5f, 1.0f}) {
            CAPTURE(timbre_01);

            UpdateXfade(voice, {timbre_01, 0}, true);
            CHECK_EQ(gain(0), 1.0f);
            CHECK_EQ(gain(1), 0.0f);
            CHECK_EQ(gain(2), 1.0f);

            UpdateXfade(voice, {timbre_01, 50.0f / 99}, true);
            CHECK_APPROX_EQ(gain(0), 0.7071f, 0.001f);
            CHECK_APPROX_EQ(gain(1), 0.7071f, 0.001f);
            CHECK_EQ(gain(2), 1.0f);

            UpdateXfade(voice, {timbre_01, 1}, true);
            CHECK_EQ(gain(0), 0.0f);
            CHECK_EQ(gain(1), 1.0f);
            CHECK_EQ(gain(2), 1.0f);
        }
    }

    SUBCASE("a chain of layers only crossfades neighbours") {
        auto const regions = Array {
            sample_lib::Region {.timbre_layering = {.layer_range = sample_lib::Range<u8> {0, 40},
                                                    .layer_range_2 = sample_lib::Range<u8> {0, 100}}},
            sample_lib::Region {.timbre_layering = {.layer_range = sample_lib::Range<u8> {30, 70},
                                                    .layer_range_2 = sample_lib::Range<u8> {0, 100}}},
            sample_lib::Region {.timbre_layering = {.layer_range = sample_lib::Range<u8> {60, 100},
                                                    .layer_range_2 = sample_lib::Range<u8> {0, 100}}},
        };
        set_regions(regions);

        UpdateXfade(voice, {35.0f / 99, 0.5f}, true);
        CHECK_APPROX_EQ(gain(0), 0.7071f, 0.001f);
        CHECK_APPROX_EQ(gain(1), 0.7071f, 0.001f);
        CHECK_EQ(gain(2), 0.0f);

        UpdateXfade(voice, {50.0f / 99, 0.5f}, true);
        CHECK_EQ(gain(0), 0.0f);
        CHECK_EQ(gain(1), 1.0f);
        CHECK_EQ(gain(2), 0.0f);

        UpdateXfade(voice, {65.0f / 99, 0.5f}, true);
        CHECK_EQ(gain(0), 0.0f);
        CHECK_APPROX_EQ(gain(1), 0.7071f, 0.001f);
        CHECK_APPROX_EQ(gain(2), 0.7071f, 0.001f);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterVoiceTests) {
    REGISTER_TEST(TestEqualPanGains);
    REGISTER_TEST(TestTimbreXfadeIndependentOfRegionOrder);
    REGISTER_TEST(TestTimbreXfadeTwoDimensions);
    REGISTER_TEST(TestVoiceProcessingSampler);
    REGISTER_TEST(TestRegionEndFrame);
    REGISTER_TEST(TestChokeVoices);
    REGISTER_TEST(TestCrossfadeOutVoicesForLegato);
    REGISTER_TEST(TestVoiceProcessingGranular);
    REGISTER_TEST(TestGranularShareGrains);
    REGISTER_TEST(TestVoiceProcessingNonTypicalBufferSizes);
    REGISTER_TEST(TestVoiceRandomDrawsAreStable);
    REGISTER_TEST(TestWaveformVoiceIsScaledByNoteAmp);
    REGISTER_TEST(TestSineVoiceStaysCleanOverLongNote);
    REGISTER_TEST(TestGranularVariationModes);
    REGISTER_TEST(TestLfoVariationModes);
}
