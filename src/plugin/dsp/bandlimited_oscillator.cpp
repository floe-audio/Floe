// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "bandlimited_oscillator.hpp"

#include "base/os/threading.hpp"
#include "base/testing/benchmark_framework.hpp"
#include "base/testing/test_framework.hpp"

namespace bandlimited_osc {

// Sub-sample positions of a corner that the tables hold; positions between them are linearly interpolated.
constexpr u32 k_num_table_phases = 128;

// Row p holds the correction for a corner that happened p / k_num_table_phases of a frame before the
// frame that tap k_latency_frames lands on. The extra last row is the limit of that as p approaches
// k_num_table_phases, so interpolation never straddles the jump in the step correction.
using CorrectionTable = Array<Array<f32, k_num_taps>, k_num_table_phases + 1>;

alignas(16) static CorrectionTable g_step_corrections;
alignas(16) static CorrectionTable g_ramp_corrections;
static CallOnceFlag g_tables_built {};

static f64 BesselI0(f64 x) {
    f64 sum = 1;
    f64 term = 1;
    for (auto const term_index : Range(1, 64)) {
        auto const half_x_over_index = x / (2 * (f64)term_index);
        term *= half_x_over_index * half_x_over_index;
        sum += term;
        if (term < sum * 1e-17) break;
    }
    return sum;
}

// The lowpass that every corner is filtered with: a Kaiser-windowed sinc spanning k_latency_frames either
// side. The cutoff sits a little below Nyquist so the stopband is reached soon enough above it that
// whatever folds back to below 18 kHz at 44.1 kHz is more than 100 dB down, while 16 kHz stays within
// 0.01 dB.
static f64 CornerLowpassKernel(f64 frames_from_corner) {
    constexpr f64 k_cutoff = 0.47;
    constexpr f64 k_kaiser_beta = 13;

    auto const window_pos = frames_from_corner / (f64)k_latency_frames;
    if (window_pos <= -1 || window_pos >= 1) return 0;
    auto const window = BesselI0(k_kaiser_beta * __builtin_sqrt(1 - (window_pos * window_pos)));
    auto const sinc_arg = k_two_pi<f64> * k_cutoff * frames_from_corner;
    auto const sinc = sinc_arg == 0 ? 1.0 : __builtin_sin(sinc_arg) / sinc_arg;
    return window * sinc;
}

static void BuildTables() {
    constexpr u32 k_num_intervals = k_num_taps * k_num_table_phases;
    constexpr f64 k_interval = 1.0 / (f64)k_num_table_phases;

    // Running integrals of kernel(t) and of t * kernel(t), from the start of the kernel to each table
    // point, using 2-point Gauss-Legendre quadrature per interval.
    auto const integrate_to = [](u32 interval_end_index, f64& kernel_integral, f64& moment_integral) {
        constexpr f64 k_gauss_offset = 0.28867513459481288; // 1 / (2 * sqrt(3))
        auto const interval_centre = (((f64)interval_end_index - 0.5) * k_interval) - (f64)k_latency_frames;
        for (auto const offset : Array {-k_gauss_offset, k_gauss_offset}) {
            auto const t = interval_centre + (offset * k_interval);
            auto const kernel = CornerLowpassKernel(t);
            kernel_integral += kernel * 0.5 * k_interval;
            moment_integral += t * kernel * 0.5 * k_interval;
        }
    };

    f64 kernel_total = 0;
    {
        f64 moment_total = 0;
        for (auto const interval_end_index : Range(1u, k_num_intervals + 1))
            integrate_to(interval_end_index, kernel_total, moment_total);
    }

    f64 kernel_integral = 0;
    f64 moment_integral = 0;
    for (auto const point_index : Range(k_num_intervals + 1)) {
        if (point_index != 0) integrate_to(point_index, kernel_integral, moment_integral);

        auto const t = ((f64)point_index * k_interval) - (f64)k_latency_frames;
        auto const bandlimited_step = kernel_integral / kernel_total;
        // The integral of the band-limited step, by parts.
        auto const bandlimited_ramp = (t * bandlimited_step) - (moment_integral / kernel_total);

        // A table point is shared by the last row of one tap and the first row of the next.
        auto const write = [&](u32 tap_index, u32 phase_index) {
            auto const is_after_corner = tap_index >= k_latency_frames;
            g_step_corrections[phase_index][tap_index] = (f32)(bandlimited_step - (is_after_corner ? 1 : 0));
            g_ramp_corrections[phase_index][tap_index] = (f32)(bandlimited_ramp - (is_after_corner ? t : 0));
        };
        auto const tap_index = point_index / k_num_table_phases;
        auto const phase_index = point_index % k_num_table_phases;
        if (tap_index < k_num_taps) write(tap_index, phase_index);
        if (phase_index == 0 && tap_index != 0) write(tap_index - 1, k_num_table_phases);
    }
}

void EnsureTablesBuilt() { CallOnce(g_tables_built, BuildTables); }

// frames_since_corner is how long before the frame at dest[k_latency_frames] the corner happened, in
// [0, 1].
ALWAYS_INLINE static void
AddCorrection(CorrectionTable const& table, f32* dest, f64 frames_since_corner, f32 scale) {
    ASSERT_HOT(frames_since_corner >= 0 && frames_since_corner <= 1);
    auto const table_pos = (f32)frames_since_corner * (f32)k_num_table_phases;
    auto const phase_index = Min((u32)table_pos, k_num_table_phases - 1);
    auto const mix_01 = table_pos - (f32)phase_index;

    auto const* row = table[phase_index].data;
    auto const* next_row = table[phase_index + 1].data;
    for (u32 tap_index = 0; tap_index < k_num_taps; tap_index += 4) {
        auto const a = LoadAlignedToType<f32x4>(row + tap_index);
        auto const b = LoadAlignedToType<f32x4>(next_row + tap_index);
        auto const existing = LoadUnalignedToType<f32x4>(dest + tap_index);
        StoreToUnaligned(dest + tap_index, existing + ((a + ((b - a) * mix_01)) * scale));
    }
}

void Render(State& state, Shape shape, Span<f64 const> turns_per_frame, Span<f32> out) {
    ASSERT_HOT(turns_per_frame.size == out.size);
    ASSERT_HOT(g_tables_built.Called());

    constexpr usize k_chunk_frames = 64;
    constexpr f64 k_max_turns_per_frame = 0.5;

    for (usize chunk_start = 0; chunk_start < out.size; chunk_start += k_chunk_frames) {
        auto const num_frames = Min(k_chunk_frames, out.size - chunk_start);
        auto const* increments = turns_per_frame.data + chunk_start;

        // Frame f of this chunk is work[f]. Its naive value was written k_latency_frames ago, so that
        // corners found since then could still correct it.
        f32 work[k_chunk_frames + k_num_taps];
        __builtin_memcpy(work, state.pending.data, sizeof(f32) * k_num_taps);
        __builtin_memset(work + k_num_taps, 0, sizeof(f32) * num_frames);

        auto phase = state.phase;
        auto polarity = state.polarity;
        ASSERT_HOT(phase >= 0 && phase < 1);

        switch (shape) {
            case Shape::Saw: {
                for (auto const frame_index : Range(num_frames)) {
                    work[frame_index + k_latency_frames] += (f32)((2 * phase) - 1);

                    auto const increment = Min(increments[frame_index], k_max_turns_per_frame);
                    ASSERT_HOT(increment >= 0);
                    phase += increment;
                    if (phase >= 1) {
                        phase -= 1;
                        AddCorrection(g_step_corrections, work + frame_index + 1, phase / increment, -2);
                    }
                }
                break;
            }
            case Shape::Square: {
                for (auto const frame_index : Range(num_frames)) {
                    work[frame_index + k_latency_frames] += polarity;

                    auto const increment = Min(increments[frame_index], k_max_turns_per_frame) * 2;
                    ASSERT_HOT(increment >= 0);
                    phase += increment;
                    if (phase >= 1) {
                        phase -= 1;
                        polarity = -polarity;
                        AddCorrection(g_step_corrections,
                                      work + frame_index + 1,
                                      phase / increment,
                                      2 * polarity);
                    }
                }
                break;
            }
            case Shape::Triangle: {
                for (auto const frame_index : Range(num_frames)) {
                    work[frame_index + k_latency_frames] += polarity * (f32)((2 * phase) - 1);

                    auto const increment = Min(increments[frame_index], k_max_turns_per_frame) * 2;
                    ASSERT_HOT(increment >= 0);
                    phase += increment;
                    if (phase >= 1) {
                        phase -= 1;
                        polarity = -polarity;
                        // The slope, in amplitude per frame, flips sign.
                        AddCorrection(g_ramp_corrections,
                                      work + frame_index + 1,
                                      phase / increment,
                                      polarity * 4 * (f32)increment);
                    }
                }
                break;
            }
        }

        state.phase = phase;
        state.polarity = polarity;
        __builtin_memcpy(out.data + chunk_start, work, sizeof(f32) * num_frames);
        __builtin_memcpy(state.pending.data, work + num_frames, sizeof(f32) * k_num_taps);
    }
}

// ======================================================================================
// Tests

// Magnitude of one DFT bin, scaled so a sine of amplitude 1 on that bin gives 1.
static f64 BinAmplitude(Span<f32 const> signal, u32 bin_index) {
    auto const coefficient = 2 * __builtin_cos(k_two_pi<f64> * (f64)bin_index / (f64)signal.size);
    f64 previous = 0;
    f64 previous2 = 0;
    for (auto const sample : signal) {
        auto const current = (f64)sample + (coefficient * previous) - previous2;
        previous2 = previous;
        previous = current;
    }
    auto const power = (previous * previous) + (previous2 * previous2) - (coefficient * previous * previous2);
    return __builtin_sqrt(Max(power, 0.0)) * 2 / (f64)signal.size;
}

static f64 IdealHarmonicAmplitude(Shape shape, u32 harmonic) {
    auto const pi_harmonic = k_pi<f64> * (f64)harmonic;
    switch (shape) {
        case Shape::Saw: return 2 / pi_harmonic;
        case Shape::Square: return (harmonic % 2) ? 4 / pi_harmonic : 0;
        case Shape::Triangle: return (harmonic % 2) ? 8 / (pi_harmonic * pi_harmonic) : 0;
    }
    return 0;
}

TEST_CASE(TestBandlimitedOscillatorSpectrum) {
    EnsureTablesBuilt();

    // With a frequency of an odd number of cycles per power-of-2 window, the output is exactly periodic
    // in the window, each harmonic below Nyquist sits alone on its own bin, and everything on any other
    // bin is aliasing.
    constexpr u32 k_window_frames = 2048;
    constexpr f64 k_sample_rate = 44100;
    constexpr f64 k_bin_hz = k_sample_rate / k_window_frames;
    constexpr u32 k_num_bins = k_window_frames / 2;

    auto const turns_per_frame = tester.scratch_arena.NewMultiple<f64>(k_window_frames + k_num_taps);
    auto const rendered = tester.scratch_arena.NewMultiple<f32>(turns_per_frame.size);
    auto const is_harmonic_bin = tester.scratch_arena.NewMultiple<bool>(k_num_bins);

    for (auto const shape : Array {Shape::Saw, Shape::Square, Shape::Triangle}) {
        for (auto const cycles_per_window : Array {3u, 11u, 41u, 161u, 375u, 611u}) {
            for (auto& increment : turns_per_frame)
                increment = (f64)cycles_per_window / k_window_frames;

            auto state = InitialState(shape);
            Render(state, shape, turns_per_frame, rendered);
            Span<f32 const> const window = rendered.SubSpan(k_num_taps);

            auto const fundamental = BinAmplitude(window, cycles_per_window);
            CHECK_APPROX_EQ(fundamental, IdealHarmonicAmplitude(shape, 1), 1e-4);

            for (auto& is_harmonic : is_harmonic_bin)
                is_harmonic = false;
            f64 worst_harmonic_error_db = 0;
            for (u32 harmonic = 1; harmonic * cycles_per_window < k_num_bins; ++harmonic) {
                auto const bin_index = harmonic * cycles_per_window;
                is_harmonic_bin[bin_index] = true;
                auto const ideal = IdealHarmonicAmplitude(shape, harmonic);
                if (ideal == 0 || bin_index * k_bin_hz > 16000) continue;
                auto const error_db = 20 * __builtin_log10(BinAmplitude(window, bin_index) / ideal);
                worst_harmonic_error_db = Max(worst_harmonic_error_db, Abs(error_db));
            }
            CHECK_OP(worst_harmonic_error_db, <, 0.01);

            f64 worst_alias = 0;
            for (u32 bin_index = 1; bin_index * k_bin_hz < 18000; ++bin_index)
                if (!is_harmonic_bin[bin_index])
                    worst_alias = Max(worst_alias, BinAmplitude(window, bin_index));
            auto const worst_alias_db = 20 * __builtin_log10(Max(worst_alias, 1e-12) / fundamental);
            tester.log.Debug("shape {}, {.0} Hz: worst alias {.1} dB, worst harmonic error {.4} dB",
                             ToInt(shape),
                             cycles_per_window * k_bin_hz,
                             worst_alias_db,
                             worst_harmonic_error_db);
            CHECK_OP(worst_alias_db, <, -100.0);
        }
    }

    return k_success;
}

TEST_CASE(TestBandlimitedOscillatorIsIndependentOfBlockSize) {
    EnsureTablesBuilt();

    // A rising pitch that reaches the half-a-turn limit, so that every increment size is covered.
    Array<f64, 3000> turns_per_frame;
    for (auto const frame_index : Range(turns_per_frame.size))
        turns_per_frame[frame_index] = 0.001 + (0.6 * (f64)frame_index / (f64)turns_per_frame.size);

    for (auto const shape : Array {Shape::Saw, Shape::Square, Shape::Triangle}) {
        Array<f32, turns_per_frame.size> in_one_go;
        auto state = InitialState(shape);
        Render(state, shape, turns_per_frame, in_one_go);

        for (auto const sample : in_one_go) {
            REQUIRE(sample == sample);
            REQUIRE(Abs(sample) < 1.5f);
        }

        for (auto const block_frames : Array {1uz, 7uz, 32uz, 100uz}) {
            Array<f32, turns_per_frame.size> in_blocks;
            auto block_state = InitialState(shape);
            for (usize block_start = 0; block_start < turns_per_frame.size; block_start += block_frames) {
                auto const num_frames = Min(block_frames, turns_per_frame.size - block_start);
                Render(block_state,
                       shape,
                       turns_per_frame.Items().SubSpan(block_start, num_frames),
                       in_blocks.Items().SubSpan(block_start, num_frames));
            }
            for (auto const frame_index : Range(turns_per_frame.size))
                REQUIRE(in_blocks[frame_index] == in_one_go[frame_index]);
        }
    }

    return k_success;
}

} // namespace bandlimited_osc

TEST_REGISTRATION(RegisterBandlimitedOscillatorTests) {
    REGISTER_TEST(bandlimited_osc::TestBandlimitedOscillatorSpectrum);
    REGISTER_TEST(bandlimited_osc::TestBandlimitedOscillatorIsIndependentOfBlockSize);
}

// ======================================================================================
// Benchmarks

// An hour of a slightly vibrato'd A4 at 44.1 kHz, in voice-sized blocks.
BENCHMARK_FN void BenchmarkBandlimitedOscillator(bandlimited_osc::Shape shape) {
    bandlimited_osc::EnsureTablesBuilt();

    constexpr u32 k_block_frames = 32;
    Array<f64, k_block_frames> turns_per_frame;
    for (auto const frame_index : Range(k_block_frames))
        turns_per_frame[frame_index] = (440.0 / 44100.0) * (1 + (0.0001 * (f64)frame_index));

    auto state = bandlimited_osc::InitialState(shape);
    Array<f32, k_block_frames> out;
    for (auto _ : Range((44100 * 3600) / k_block_frames)) {
        bandlimited_osc::Render(state, shape, turns_per_frame, out);
        benchmarks::DoNotOptimise(out);
    }
}

BENCHMARK_REGISTRATION(RegisterBandlimitedOscillatorBenchmarks) {
    REGISTER_BENCHMARK_NAMED([]() { BenchmarkBandlimitedOscillator(bandlimited_osc::Shape::Saw); },
                             "BenchmarkBandlimitedOscillatorSaw");
    REGISTER_BENCHMARK_NAMED([]() { BenchmarkBandlimitedOscillator(bandlimited_osc::Shape::Square); },
                             "BenchmarkBandlimitedOscillatorSquare");
    REGISTER_BENCHMARK_NAMED([]() { BenchmarkBandlimitedOscillator(bandlimited_osc::Shape::Triangle); },
                             "BenchmarkBandlimitedOscillatorTriangle");
}
