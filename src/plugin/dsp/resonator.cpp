// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "resonator.hpp"

#include "base/testing/benchmark_framework.hpp"
#include "base/testing/test_framework.hpp"

namespace resonator {

constexpr f32 k_widest_bandwidth_cents = 200;
constexpr f32 k_narrowest_bandwidth_cents = 4;

// A narrow filter on a low note takes a long time to respond, so low notes are given wider filters than
// asked for when that's needed to keep them playable.
constexpr f32 k_longest_ring_seconds = 0.25f;

constexpr f32 k_max_stereo_detune_cents = 40;
constexpr f32 k_max_drift_cents = 6;
constexpr f32 k_slowest_drift_hz = 0.07f;
constexpr f32 k_fastest_drift_hz = 0.45f;

// Harmonics quieter than this aren't worth the CPU.
constexpr f32 k_inaudible_harmonic_gain = 0.01f;

// Filters fade out as they approach the Nyquist frequency rather than piling up below it.
constexpr f32 k_highest_filter_hz_as_fraction_of_sample_rate = 0.45f;
constexpr f32 k_filter_fade_out_start_as_fraction_of_sample_rate = 0.36f;

constexpr f32 k_energy_memory_seconds = 1.5f;
constexpr f32 k_max_makeup_gain = 63.0f; // +36 dB
constexpr f32 k_min_makeup_gain = 0.25f; // -12 dB
constexpr f32 k_makeup_gain_smoothing_ms = 20;
constexpr f32 k_dry_wet_smoothing_ms = 10;

constexpr f32 k_silent_amp = 0.0001f; // -80 dB

f32 HarmonicGain(f32 harmonics_01, u32 harmonic_number) {
    ASSERT_HOT(harmonic_number >= 1);
    if (harmonic_number == 1) return 1;
    if (harmonics_01 <= 0) return 0;
    // The same drop for every octave: none at 100%, 6 dB at 50%.
    return Pow(harmonics_01, Log2((f32)harmonic_number));
}

f32 BandwidthCents(f32 focus_01) {
    return k_widest_bandwidth_cents * Pow(k_narrowest_bandwidth_cents / k_widest_bandwidth_cents, focus_01);
}

f32 StereoDetuneCents(f32 detune_01) { return k_max_stereo_detune_cents * detune_01 * detune_01; }

static f32 QForBandwidthCents(f32 cents) {
    auto const half_width_ratio = Exp2(cents / 2400.0f);
    return 1.0f / (half_width_ratio - (1.0f / half_width_ratio));
}

static f32x2 TargetDryWetGains(Params const& params) {
    if (!params.on) return {1, 0};
    auto const quarter_turn = params.mix_01 * k_half_pi<f32>;
    return {Cos(quarter_turn), Sin(quarter_turn)};
}

f32 ResponseDb(ResponseArgs const& args, f32 hz) {
    ASSERT(hz > 0);
    auto const& params = args.params;
    auto const sample_rate = args.sample_rate;
    auto const gains = TargetDryWetGains(params);
    auto const fundamental_hz = 440.0f * Exp2((args.midi_note - 69.0f) / 12.0f);
    auto const makeup_power = Pow(10.0f, args.makeup_gain_db / 10.0f);
    auto const requested_q = QForBandwidthCents(BandwidthCents(params.focus_01));

    f32 wet_power = 0;
    for (auto const harmonic_number : Range(1u, k_num_harmonics + 1)) {
        auto const filter_hz = fundamental_hz * (f32)harmonic_number;
        if (filter_hz >= sample_rate * k_highest_filter_hz_as_fraction_of_sample_rate) break;
        auto const q = Max(Min(requested_q, k_pi<f32> * filter_hz * k_longest_ring_seconds), 0.5f);
        auto const gain = HarmonicGain(params.harmonics_01, harmonic_number);
        auto const detuning = q * ((hz / filter_hz) - (filter_hz / hz));
        wet_power += (gain * gain) / (1.0f + (detuning * detuning));
    }

    auto const power = (gains[0] * gains[0]) + (gains[1] * gains[1] * wet_power * makeup_power);
    return 10.0f * Log10(Max(power, 1e-12f));
}

static f32 OnePoleCoeff(f32 seconds, f32 steps_per_second) {
    return 1.0f - Exp(-1.0f / (seconds * steps_per_second));
}

void Start(State& state, Params const& params, u64 seed) {
    state = {};
    state.dry_wet_gains = TargetDryWetGains(params);
    state.coefficient_inputs.midi_note = -1000;
    for (auto const group_index : Range(k_num_filter_groups)) {
        for (auto const lane_index : Range(4)) {
            state.drift_phase[group_index][lane_index] = RandomFloat01<f32>(seed);
            state.drift_hz[group_index][lane_index] =
                RandomFloatInRange<f32>(seed, k_slowest_drift_hz, k_fastest_drift_hz);
        }
    }
}

static void UpdateCoefficients(State& state, CoefficientInputs const& inputs) {
    state.coefficient_inputs = inputs;

    auto const fundamental_hz = 440.0f * Exp2((inputs.midi_note - 69.0f) / 12.0f);
    auto const requested_q = QForBandwidthCents(BandwidthCents(inputs.focus_01));
    auto const highest_hz = inputs.sample_rate * k_highest_filter_hz_as_fraction_of_sample_rate;
    auto const fade_out_start_hz = inputs.sample_rate * k_filter_fade_out_start_as_fraction_of_sample_rate;
    auto const half_stereo_detune_cents = StereoDetuneCents(inputs.detune_01) / 2;
    auto const drift_cents = k_max_drift_cents * inputs.detune_01 * inputs.detune_01;
    constexpr f32 k_ratio_per_cent = 0.000577622650f; // ln(2) / 1200

    state.num_active_groups = 1;
    for (auto const group_index : Range(k_num_filter_groups)) {
        auto const harmonic_a = (group_index * 2) + 1;
        auto const harmonic_b = harmonic_a + 1;
        auto const gain_a = HarmonicGain(inputs.harmonics_01, harmonic_a);
        auto const gain_b = HarmonicGain(inputs.harmonics_01, harmonic_b);

        auto const drift_triangle = (4.0f * Abs(state.drift_phase[group_index] - 0.5f)) - 1.0f;
        auto const cents = (f32x4 {-1, 1, -1, 1} * half_stereo_detune_cents) + (drift_triangle * drift_cents);
        auto const unclamped_hz = fundamental_hz *
                                  f32x4 {(f32)harmonic_a, (f32)harmonic_a, (f32)harmonic_b, (f32)harmonic_b} *
                                  (1.0f + (cents * k_ratio_per_cent));
        auto const hz = Min(unclamped_hz, f32x4(highest_hz));
        auto const nyquist_fade =
            Clamp((highest_hz - unclamped_hz) / (highest_hz - fade_out_start_hz), f32x4(0), f32x4(1));
        auto const gain = f32x4 {gain_a, gain_a, gain_b, gain_b} * nyquist_fade;

        auto const q = Max(Min(f32x4(requested_q), k_pi<f32> * hz * k_longest_ring_seconds), f32x4(0.5f));
        auto const g = Tan(k_pi<f32> * hz / inputs.sample_rate);
        auto const k = 1.0f / q;

        state.a1[group_index] = 1.0f / (1.0f + (g * (g + k)));
        state.a2[group_index] = g * state.a1[group_index];
        state.a3[group_index] = g * state.a2[group_index];
        state.output_gain[group_index] = k * gain;

        if (Any(gain > k_inaudible_harmonic_gain)) state.num_active_groups = (u8)(group_index + 1);

        if (group_index == 0) {
            // The energy passed by a filter rises towards its steady level at this rate when a sound starts.
            auto const energy_rise_seconds = q[0] / (k_tau<f32> * hz[0]);
            state.dry_energy_slowing_coeff =
                OnePoleCoeff(energy_rise_seconds, inputs.sample_rate / k_control_interval_frames);
        }
    }

    for (auto const group_index : Range((u32)state.num_active_groups, k_num_filter_groups)) {
        state.integrator_1[group_index] = 0;
        state.integrator_2[group_index] = 0;
    }
}

static void UpdateMakeupGain(State& state, f32 sample_rate) {
    auto const memory = 1.0f - OnePoleCoeff(k_energy_memory_seconds, sample_rate / k_control_interval_frames);

    // The filters respond to a change in the dry signal gradually. Comparing against a dry level that
    // moves at the same rate keeps the gain steady through attacks, rather than surging to make up for
    // filters that haven't had time to respond.
    state.dry_energy_slowed_to_filter_rise +=
        state.dry_energy_slowing_coeff * (state.interval_dry_energy - state.dry_energy_slowed_to_filter_rise);
    state.dry_energy = (state.dry_energy * memory) + state.dry_energy_slowed_to_filter_rise;
    state.wet_energy = (state.wet_energy * memory) + state.interval_wet_energy;
    state.interval_dry_energy = 0;
    state.interval_wet_energy = 0;

    constexpr f32 k_too_little_energy_to_measure = 1e-16f;
    if (state.wet_energy <= k_too_little_energy_to_measure) return;

    state.makeup_gain_target =
        Clamp(Sqrt(state.dry_energy / state.wet_energy), k_min_makeup_gain, k_max_makeup_gain);
    if (!state.makeup_gain_is_set) {
        state.makeup_gain = state.makeup_gain_target;
        state.makeup_gain_is_set = true;
    }
}

void Process(State& state, ProcessArgs const& args) {
    ASSERT_HOT(args.sample_rate > 0);
    ASSERT_HOT(args.params.mix_01 >= 0 && args.params.mix_01 <= 1);

    auto const target_dry_wet_gains = TargetDryWetGains(args.params);

    if (!args.params.on && state.dry_wet_gains[1] < k_silent_amp) {
        if (state.is_running) {
            auto const drift_phase = state.drift_phase;
            auto const drift_hz = state.drift_hz;
            state = {};
            state.drift_phase = drift_phase;
            state.drift_hz = drift_hz;
            state.coefficient_inputs.midi_note = -1000;
        }
        state.dry_wet_gains = target_dry_wet_gains;
        return;
    }
    state.is_running = true;

    auto const makeup_gain_smoothing = OnePoleCoeff(k_makeup_gain_smoothing_ms / 1000.0f, args.sample_rate);
    auto const dry_wet_smoothing = OnePoleCoeff(k_dry_wet_smoothing_ms / 1000.0f, args.sample_rate);

    for (auto& frame : args.frames) {
        if (state.frames_until_control_update == 0) {
            state.frames_until_control_update = k_control_interval_frames;

            UpdateMakeupGain(state, args.sample_rate);
            state.wet_peak = state.interval_wet_peak;
            state.interval_wet_peak = 0;

            CoefficientInputs const inputs {
                .midi_note = args.midi_note,
                .sample_rate = args.sample_rate,
                .focus_01 = args.params.focus_01,
                .harmonics_01 = args.params.harmonics_01,
                .detune_01 = args.params.detune_01,
            };
            // Drifting filters need retuning all the time.
            if (inputs != state.coefficient_inputs || inputs.detune_01 > 0) UpdateCoefficients(state, inputs);

            auto const control_seconds = (f32)k_control_interval_frames / args.sample_rate;
            for (auto const group_index : Range(k_num_filter_groups)) {
                auto& phase = state.drift_phase[group_index];
                phase += state.drift_hz[group_index] * control_seconds;
                phase -= Floor(phase);
            }
        }
        --state.frames_until_control_update;

        auto const dry = frame;
        auto const filter_input = __builtin_shufflevector(dry, dry, 0, 1, 0, 1);
        f32x4 filter_outputs = 0;
        for (auto const group_index : Range((u32)state.num_active_groups)) {
            auto& integrator_1 = state.integrator_1[group_index];
            auto& integrator_2 = state.integrator_2[group_index];
            auto const v3 = filter_input - integrator_2;
            auto const v1 = (state.a1[group_index] * integrator_1) + (state.a2[group_index] * v3);
            auto const v2 =
                integrator_2 + (state.a2[group_index] * integrator_1) + (state.a3[group_index] * v3);
            integrator_1 = (2.0f * v1) - integrator_1;
            integrator_2 = (2.0f * v2) - integrator_2;
            filter_outputs += state.output_gain[group_index] * v1;
        }
        f32x2 const unscaled_wet = {filter_outputs[0] + filter_outputs[2],
                                    filter_outputs[1] + filter_outputs[3]};

        state.interval_dry_energy += (dry[0] * dry[0]) + (dry[1] * dry[1]);
        state.interval_wet_energy +=
            (unscaled_wet[0] * unscaled_wet[0]) + (unscaled_wet[1] * unscaled_wet[1]);

        state.makeup_gain += makeup_gain_smoothing * (state.makeup_gain_target - state.makeup_gain);
        auto const wet = unscaled_wet * state.makeup_gain;
        state.interval_wet_peak = Max(state.interval_wet_peak, Abs(wet[0]), Abs(wet[1]));

        state.dry_wet_gains += dry_wet_smoothing * (target_dry_wet_gains - state.dry_wet_gains);
        frame = (dry * state.dry_wet_gains[0]) + (wet * state.dry_wet_gains[1]);
    }
}

bool IsSilent(State const& state) {
    if (!state.is_running) return true;
    return state.wet_peak < k_silent_amp && state.interval_wet_peak < k_silent_amp;
}

} // namespace resonator

// Tests
// =========================================================================================================

constexpr f32 k_test_sample_rate = 44100;

static f32 MidiNoteHz(f32 midi_note) { return 440.0f * Exp2((midi_note - 69.0f) / 12.0f); }

static void FillWithNoise(Span<f32x2> frames, f32 amp, u64 seed) {
    for (auto& frame : frames)
        frame = {RandomFloatInRange<f32>(seed, -amp, amp), RandomFloatInRange<f32>(seed, -amp, amp)};
}

static f64 EnergyAtHz(Span<f32x2 const> frames, f32 hz) {
    f64 real = 0;
    f64 imaginary = 0;
    for (auto const [frame_index, frame] : Enumerate(frames)) {
        auto const angle = (f64)k_tau<f32> * (f64)hz * (f64)frame_index / (f64)k_test_sample_rate;
        auto const mono = (f64)frame[0] + (f64)frame[1];
        real += mono * Cos(angle);
        imaginary += mono * Sin(angle);
    }
    return (real * real) + (imaginary * imaginary);
}

// Summed over neighbouring 1 Hz bins, because a single bin of filtered noise varies enormously by chance.
static f64 EnergyAroundHz(Span<f32x2 const> one_second_of_frames, f32 hz) {
    f64 sum = 0;
    for (auto const bin_offset : Array {-2.0f, -1.0f, 0.0f, 1.0f, 2.0f})
        sum += EnergyAtHz(one_second_of_frames, hz + bin_offset);
    return sum;
}

static f64 MeanSquare(Span<f32x2 const> frames) {
    f64 sum = 0;
    for (auto const frame : frames)
        sum += (f64)((frame[0] * frame[0]) + (frame[1] * frame[1]));
    return sum / (f64)frames.size;
}

static void ProcessInBlocks(resonator::State& state,
                            Span<f32x2> frames,
                            resonator::Params const& params,
                            f32 midi_note,
                            usize block_frames) {
    for (usize block_start = 0; block_start < frames.size; block_start += block_frames) {
        resonator::Process(state,
                           {
                               .frames = frames.SubSpan(block_start, block_frames),
                               .params = params,
                               .sample_rate = k_test_sample_rate,
                               .midi_note = midi_note,
                           });
    }
}

TEST_CASE(TestResonatorBringsOutTheNote) {
    auto const frames = tester.scratch_arena.NewMultiple<f32x2>((usize)k_test_sample_rate * 2);
    resonator::Params const params {.on = true, .mix_01 = 1, .focus_01 = 0.6f};

    for (auto const midi_note : Array {21.0f, 33.0f, 57.0f, 69.5f, 93.0f, 108.0f}) {
        CAPTURE(midi_note);
        FillWithNoise(frames, 0.25f, 1);
        resonator::State state;
        resonator::Start(state, params, 1);
        ProcessInBlocks(state, frames, params, midi_note, 32);

        Span<f32x2 const> const settled = frames.SubSpan(frames.size / 2);
        auto const energy_at_note = EnergyAroundHz(settled, MidiNoteHz(midi_note));
        // The filters on the lowest notes are wider, so look further away from them.
        auto const semitones_away = midi_note < 40 ? 7.0f : 2.0f;
        CHECK_GT(energy_at_note, EnergyAroundHz(settled, MidiNoteHz(midi_note - semitones_away)) * 20);
        CHECK_GT(energy_at_note, EnergyAroundHz(settled, MidiNoteHz(midi_note + semitones_away)) * 20);
    }

    return k_success;
}

TEST_CASE(TestResonatorHarmonics) {
    auto const frames = tester.scratch_arena.NewMultiple<f32x2>((usize)k_test_sample_rate * 2);
    constexpr f32 k_midi_note = 45;
    auto const second_harmonic_share_of_first = [&](f32 harmonics_01) {
        resonator::Params const params {.on = true,
                                        .mix_01 = 1,
                                        .focus_01 = 0.6f,
                                        .harmonics_01 = harmonics_01};
        FillWithNoise(frames, 0.25f, 2);
        resonator::State state;
        resonator::Start(state, params, 1);
        ProcessInBlocks(state, frames, params, k_midi_note, 32);
        Span<f32x2 const> const settled = frames.SubSpan(frames.size / 2);
        return EnergyAroundHz(settled, MidiNoteHz(k_midi_note) * 2) /
               EnergyAroundHz(settled, MidiNoteHz(k_midi_note));
    };

    CHECK_LT(second_harmonic_share_of_first(0), 0.01);
    CHECK_GT(second_harmonic_share_of_first(1), 0.05);
    CHECK_GT(second_harmonic_share_of_first(1), second_harmonic_share_of_first(0.4f));

    CHECK_EQ(resonator::HarmonicGain(0, 1), 1.0f);
    CHECK_EQ(resonator::HarmonicGain(0, 2), 0.0f);
    CHECK_APPROX_EQ(resonator::HarmonicGain(0.5f, 4), 0.25f, 1e-5f);
    CHECK_EQ(resonator::HarmonicGain(1, 8), 1.0f);

    resonator::Params const params {.on = true, .mix_01 = 1, .focus_01 = 0.5f, .harmonics_01 = 0.5f};
    resonator::ResponseArgs const args {.params = params, .midi_note = 69, .sample_rate = 48000};
    CHECK_APPROX_EQ(resonator::ResponseDb(args, 440), 0.0f, 0.1f);
    CHECK_APPROX_EQ(resonator::ResponseDb(args, 880), -6.0f, 0.1f);
    CHECK_LT(resonator::ResponseDb(args, 622), -20.0f);

    CHECK_APPROX_EQ(
        resonator::ResponseDb({.params = params, .midi_note = 69, .sample_rate = 48000, .makeup_gain_db = 12},
                              440),
        12.0f,
        0.1f);

    resonator::Params const off_params {.on = false, .mix_01 = 1};
    CHECK_APPROX_EQ(resonator::ResponseDb({.params = off_params, .midi_note = 69, .sample_rate = 48000}, 622),
                    0.0f,
                    0.01f);

    return k_success;
}

TEST_CASE(TestResonatorKeepsLoudness) {
    auto const frames = tester.scratch_arena.NewMultiple<f32x2>((usize)k_test_sample_rate * 3);

    SUBCASE("noise") {
        // A narrow band of noise swells and fades slowly by chance; the higher the note, the more of that
        // fits into the measurement.
        constexpr f32 k_high_note_with_wide_enough_filters_to_average = 96;
        for (auto const focus_01 : Array {0.0f, 0.5f, 0.8f}) {
            for (auto const harmonics_01 : Array {0.0f, 0.5f}) {
                CAPTURE(focus_01);
                CAPTURE(harmonics_01);
                resonator::Params const params {
                    .on = true,
                    .mix_01 = 1,
                    .focus_01 = focus_01,
                    .harmonics_01 = harmonics_01,
                };
                FillWithNoise(frames, 0.25f, 3);
                auto const dry_level = MeanSquare(frames);
                resonator::State state;
                resonator::Start(state, params, 1);
                ProcessInBlocks(state, frames, params, k_high_note_with_wide_enough_filters_to_average, 32);
                auto const level_ratio = MeanSquare(frames.SubSpan(frames.size / 3)) / dry_level;
                CHECK_GT(level_ratio, 0.5);
                CHECK_LT(level_ratio, 2.0);
            }
        }
    }

    SUBCASE("a tone that's already at the note") {
        resonator::Params const params {.on = true, .mix_01 = 1, .focus_01 = 0.8f};
        for (auto const [frame_index, frame] : Enumerate(frames))
            frame =
                0.25f * Sin(k_tau<f32> *
                            (f32)Fmod((f64)MidiNoteHz(60) * (f64)frame_index / (f64)k_test_sample_rate, 1.0));
        auto const dry_level = MeanSquare(frames);
        resonator::State state;
        resonator::Start(state, params, 1);
        ProcessInBlocks(state, frames, params, 60, 32);
        auto const level_ratio = MeanSquare(frames.SubSpan(frames.size / 3)) / dry_level;
        CHECK_GT(level_ratio, 0.5);
        CHECK_LT(level_ratio, 2.0);
        for (auto const frame : frames)
            REQUIRE(Abs(frame[0]) < 1.0f);
    }

    return k_success;
}

TEST_CASE(TestResonatorOffLeavesAudioUntouched) {
    Array<f32x2, 1000> frames;
    Array<f32x2, 1000> original;
    FillWithNoise(frames, 0.5f, 4);
    original = frames;

    resonator::Params const params {.on = false, .mix_01 = 1, .focus_01 = 0.5f};
    resonator::State state;
    resonator::Start(state, params, 1);
    ProcessInBlocks(state, frames, params, 60, 32);

    for (auto const frame_index : Range(frames.size))
        REQUIRE(All(frames[frame_index] == original[frame_index]));
    CHECK(resonator::IsSilent(state));

    SUBCASE("mix at 0%") {
        resonator::Params const on_but_dry {.on = true, .mix_01 = 0, .focus_01 = 0.5f};
        resonator::Start(state, on_but_dry, 1);
        ProcessInBlocks(state, frames, on_but_dry, 60, 32);
        for (auto const frame_index : Range(frames.size))
            REQUIRE(All(Abs(frames[frame_index] - original[frame_index]) < 1e-6f));
    }

    return k_success;
}

TEST_CASE(TestResonatorSwitchesOnAndOffWithoutJumps) {
    Array<f32x2, 8000> frames;
    for (auto& frame : frames)
        frame = 0.5f;

    resonator::Params params {.on = false, .mix_01 = 1, .focus_01 = 0.5f};
    resonator::State state;
    resonator::Start(state, params, 1);

    f32 previous = 0.5f;
    f32 largest_step = 0;
    for (usize block_start = 0; block_start < frames.size; block_start += 32) {
        params.on = (block_start / 2000) % 2 == 1;
        ProcessInBlocks(state, frames.Items().SubSpan(block_start, 32), params, 60, 32);
        for (auto const frame : frames.Items().SubSpan(block_start, 32)) {
            largest_step = Max(largest_step, Abs(frame[0] - previous));
            previous = frame[0];
        }
    }
    CHECK_LT(largest_step, 0.02f);

    return k_success;
}

TEST_CASE(TestResonatorIsIndependentOfBlockSize) {
    resonator::Params const params {
        .on = true,
        .mix_01 = 0.7f,
        .focus_01 = 0.5f,
        .harmonics_01 = 0.5f,
        .detune_01 = 0.5f,
    };

    Array<f32x2, 3000> in_one_go;
    FillWithNoise(in_one_go, 0.5f, 5);
    resonator::State state;
    resonator::Start(state, params, 7);
    ProcessInBlocks(state, in_one_go, params, 60, in_one_go.size);

    for (auto const block_frames : Array {1uz, 7uz, 32uz, 100uz}) {
        CAPTURE(block_frames);
        Array<f32x2, in_one_go.size> in_blocks;
        FillWithNoise(in_blocks, 0.5f, 5);
        resonator::State block_state;
        resonator::Start(block_state, params, 7);
        ProcessInBlocks(block_state, in_blocks, params, 60, block_frames);
        for (auto const frame_index : Range(in_one_go.size))
            REQUIRE(All(in_blocks[frame_index] == in_one_go[frame_index]));
    }

    return k_success;
}

TEST_CASE(TestResonatorStaysBoundedAtExtremes) {
    auto const frames = tester.scratch_arena.NewMultiple<f32x2>((usize)k_test_sample_rate / 2);

    for (auto const midi_note : Array {-24.0f, 0.0f, 64.0f, 127.0f, 151.0f}) {
        for (auto const focus_01 : Array {0.0f, 1.0f}) {
            CAPTURE(midi_note);
            CAPTURE(focus_01);
            resonator::Params params {
                .on = true,
                .mix_01 = 1,
                .focus_01 = focus_01,
                .harmonics_01 = 1,
                .detune_01 = 1,
            };
            FillWithNoise(frames, 1.0f, 6);
            resonator::State state;
            resonator::Start(state, params, 1);
            for (usize block_start = 0; block_start < frames.size; block_start += 32) {
                // Every control is thrown between its extremes while the pitch swings an octave.
                auto const flip = (block_start / 32) % 2 == 0;
                params.focus_01 = flip ? focus_01 : 1 - focus_01;
                params.harmonics_01 = flip ? 1.0f : 0.0f;
                params.mix_01 = flip ? 1.0f : 0.5f;
                ProcessInBlocks(state,
                                frames.SubSpan(block_start, 32),
                                params,
                                midi_note + (flip ? 12.0f : 0.0f),
                                32);
            }
            for (auto const frame : frames) {
                REQUIRE(frame[0] == frame[0] && frame[1] == frame[1]);
                REQUIRE(All(Abs(frame) < 16.0f));
            }
        }
    }

    return k_success;
}

TEST_CASE(TestResonatorRingsOutThenGoesSilent) {
    auto const frames = tester.scratch_arena.NewMultiple<f32x2>((usize)k_test_sample_rate * 8);
    resonator::Params const params {.on = true, .mix_01 = 1, .focus_01 = 1};

    FillWithNoise(frames, 0.5f, 8);
    auto const sound_frames = (usize)k_test_sample_rate / 2;
    for (auto& frame : frames.SubSpan(sound_frames))
        frame = 0;

    resonator::State state;
    resonator::Start(state, params, 1);
    ProcessInBlocks(state, frames.SubSpan(0, sound_frames), params, 69, 32);
    CHECK(!resonator::IsSilent(state));

    // Still ringing audibly just after the sound stops.
    ProcessInBlocks(state, frames.SubSpan(sound_frames, 3200), params, 69, 32);
    CHECK(!resonator::IsSilent(state));

    ProcessInBlocks(state, frames.SubSpan(sound_frames + 3200), params, 69, 32);
    CHECK(resonator::IsSilent(state));

    return k_success;
}

TEST_REGISTRATION(RegisterResonatorTests) {
    REGISTER_TEST(TestResonatorBringsOutTheNote);
    REGISTER_TEST(TestResonatorHarmonics);
    REGISTER_TEST(TestResonatorKeepsLoudness);
    REGISTER_TEST(TestResonatorOffLeavesAudioUntouched);
    REGISTER_TEST(TestResonatorSwitchesOnAndOffWithoutJumps);
    REGISTER_TEST(TestResonatorIsIndependentOfBlockSize);
    REGISTER_TEST(TestResonatorStaysBoundedAtExtremes);
    REGISTER_TEST(TestResonatorRingsOutThenGoesSilent);
}

// Benchmarks
// =========================================================================================================

// Ten minutes of one voice at 44.1 kHz, in voice-sized blocks.
BENCHMARK_FN void BenchmarkResonator(f32 harmonics_01, f32 detune_01) {
    constexpr u32 k_block_frames = 32;
    Array<f32x2, k_block_frames> noise;
    FillWithNoise(noise, 0.25f, 1);

    resonator::Params const params {
        .on = true,
        .mix_01 = 0.7f,
        .focus_01 = 0.5f,
        .harmonics_01 = harmonics_01,
        .detune_01 = detune_01,
    };
    resonator::State state;
    resonator::Start(state, params, 1);
    for (auto _ : Range((44100 * 600) / k_block_frames)) {
        auto frames = noise;
        resonator::Process(state,
                           {
                               .frames = frames,
                               .params = params,
                               .sample_rate = k_test_sample_rate,
                               .midi_note = 60,
                           });
        benchmarks::DoNotOptimise(frames);
    }
}

BENCHMARK_REGISTRATION(RegisterResonatorBenchmarks) {
    REGISTER_BENCHMARK_NAMED([]() { BenchmarkResonator(0, 0); }, "BenchmarkResonatorOneHarmonic");
    REGISTER_BENCHMARK_NAMED([]() { BenchmarkResonator(0.5f, 0); }, "BenchmarkResonatorAllHarmonics");
    REGISTER_BENCHMARK_NAMED([]() { BenchmarkResonator(0.5f, 0.5f); },
                             "BenchmarkResonatorAllHarmonicsDrifting");
}
