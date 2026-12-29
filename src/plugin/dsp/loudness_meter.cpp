// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "loudness_meter.hpp"

// BS.1770 only gives the K-weighting filters as coefficients for 48 kHz. This derivation for any sample rate
// is based on libebur128's ebur128_init_filter
// https://github.com/jiixyj/libebur128
// Copyright (c) 2011 Jan Kokemüller
// SPDX-License-Identifier: MIT
Array<LufsMeter::BiquadCoefficients, LufsMeter::k_num_weighting_stages>
LufsMeter::KWeightingCoefficients(f64 sample_rate) {
    auto const high_shelf = ({
        constexpr f64 k_centre_hz = 1681.974450955533;
        constexpr f64 k_gain_db = 3.999843853973347;
        constexpr f64 k_q = 0.7071752369554196;
        auto const k = Tan(k_pi<f64> * k_centre_hz / sample_rate);
        auto const vh = Pow(10.0, k_gain_db / 20.0);
        auto const vb = Pow(vh, 0.4996667741545416);
        auto const a0 = 1.0 + (k / k_q) + (k * k);
        BiquadCoefficients {
            .b0 = (vh + (vb * k / k_q) + (k * k)) / a0,
            .b1 = 2.0 * ((k * k) - vh) / a0,
            .b2 = (vh - (vb * k / k_q) + (k * k)) / a0,
            .a1 = 2.0 * ((k * k) - 1.0) / a0,
            .a2 = (1.0 - (k / k_q) + (k * k)) / a0,
        };
    });

    auto const high_pass = ({
        constexpr f64 k_cutoff_hz = 38.13547087602444;
        constexpr f64 k_q = 0.5003270373238773;
        auto const k = Tan(k_pi<f64> * k_cutoff_hz / sample_rate);
        auto const a0 = 1.0 + (k / k_q) + (k * k);
        BiquadCoefficients {
            .b0 = 1.0,
            .b1 = -2.0,
            .b2 = 1.0,
            .a1 = 2.0 * ((k * k) - 1.0) / a0,
            .a2 = (1.0 - (k / k_q) + (k * k)) / a0,
        };
    });

    return {high_shelf, high_pass};
}

static f32 LoudnessLufs(f64 mean_square) {
    if (mean_square <= 0) return LufsMeter::k_silence_floor_lufs;
    return Max((f32)(-0.691 + (10.0 * Log10(mean_square))), LufsMeter::k_silence_floor_lufs);
}

void LufsMeter::PrepareToPlay(f32 sample_rate) {
    ASSERT(sample_rate > 0);
    if (sample_rate == m_sample_rate) return;
    m_sample_rate = sample_rate;
    m_frames_per_block = Max((u32)Round(sample_rate * ((f32)k_block_ms / 1000.0f)), 1u);
    m_weighting_coefficients = KWeightingCoefficients((f64)sample_rate);
    Reset();
}

void LufsMeter::Reset() {
    m_weighting_states = {};
    m_block_energy = 0;
    m_frames_in_block = 0;
    m_block_energies = {};
    m_next_block_index = 0;
    Zero();
}

void LufsMeter::CompleteBlock() {
    // A NaN or infinity from upstream would otherwise circulate in the filters forever.
    if (!__builtin_isfinite(m_block_energy)) {
        m_block_energy = 0;
        m_weighting_states = {};
    }

    m_block_energies[m_next_block_index] = m_block_energy;
    m_next_block_index = (m_next_block_index + 1) % k_short_term_window_blocks;
    m_block_energy = 0;
    m_frames_in_block = 0;

    // Blocks that haven't been filled since the last reset are zero, so a partly filled window reads as if
    // it were preceded by silence.
    auto const loudness_of_newest_blocks = [&](u32 num_blocks) {
        f64 energy = 0;
        for (auto const age : Range(num_blocks))
            energy += m_block_energies[(m_next_block_index + k_short_term_window_blocks - 1 - age) %
                                       k_short_term_window_blocks];
        return LoudnessLufs(energy / ((f64)num_blocks * (f64)m_frames_per_block));
    };

    m_snapshot.Store(
        {
            .momentary_lufs = loudness_of_newest_blocks(k_momentary_window_blocks),
            .short_term_lufs = loudness_of_newest_blocks(k_short_term_window_blocks),
        },
        StoreMemoryOrder::Relaxed);
}

void LufsMeter::AddBuffer(Span<f32x2> frames) {
    ASSERT_HOT(m_frames_per_block != 0);

    for (auto const& frame : frames) {
        for (auto const channel : Range(k_num_channels)) {
            auto sample = (f64)frame[channel];
            for (auto const stage : Range(k_num_weighting_stages)) {
                auto const& coefficients = m_weighting_coefficients[stage];
                auto& state = m_weighting_states[channel][stage];
                auto const filtered = (coefficients.b0 * sample) + state.z1;
                state.z1 = (coefficients.b1 * sample) - (coefficients.a1 * filtered) + state.z2;
                state.z2 = (coefficients.b2 * sample) - (coefficients.a2 * filtered);
                sample = filtered;
            }
            m_block_energy += sample * sample;
        }

        if (++m_frames_in_block == m_frames_per_block) CompleteBlock();
    }
}

#include "base/testing/test_framework.hpp"

// CHECK_APPROX_EQ scales its tolerance by the size of the values, which is far too loose for decibels.
#define CHECK_LUFS(measured, expected, tolerance) CHECK_LT(Abs((measured) - (expected)), tolerance)

constexpr f32 k_test_sample_rates[] = {22050, 44100, 48000, 88200, 96000, 192000, 384000};

// The short-term window plus time for the filters to settle.
constexpr f32 k_fill_short_term_window_seconds = 3.2f;

struct TestSineOptions {
    f32 sample_rate;
    f64 frequency_hz;
    f64 left_peak_db;
    f64 right_peak_db;
    f32 seconds;
};

static Span<f32x2> MakeTestSine(Arena& arena, TestSineOptions const& options) {
    auto const frames = arena.Alloc<f32x2>((u32)Round(options.sample_rate * options.seconds));
    auto const left_peak = Pow(10.0, options.left_peak_db / 20.0);
    auto const right_peak = Pow(10.0, options.right_peak_db / 20.0);
    for (auto const frame_index : Range(frames.size)) {
        auto const sine =
            Sin(k_tau<f64> * options.frequency_hz * (f64)frame_index / (f64)options.sample_rate);
        frames[frame_index] = {(f32)(left_peak * sine), (f32)(right_peak * sine)};
    }
    return frames;
}

static Span<f32x2> MakeTestSilence(Arena& arena, f32 sample_rate, f32 seconds) {
    auto const frames = arena.Alloc<f32x2>((u32)Round(sample_rate * seconds));
    for (auto& frame : frames)
        frame = {};
    return frames;
}

static void AddBufferInChunks(LufsMeter& meter, Span<f32x2> frames, usize chunk_frames) {
    for (usize pos = 0; pos < frames.size; pos += chunk_frames)
        meter.AddBuffer(frames.SubSpan(pos, chunk_frames));
}

TEST_CASE(TestLufsMeterStartsAtSilenceFloor) {
    LufsMeter meter;
    meter.PrepareToPlay(44100.0f);
    auto const snapshot = meter.GetSnapshot();
    REQUIRE_APPROX_EQ(snapshot.momentary_lufs, LufsMeter::k_silence_floor_lufs, 0.001f);
    REQUIRE_APPROX_EQ(snapshot.short_term_lufs, LufsMeter::k_silence_floor_lufs, 0.001f);
    return k_success;
}

// BS.1770: a 0 dBFS 997 Hz sine in one channel reads -3.01 LKFS, so in both of 2 channels it reads 0.0, and
// the EBU R128 reference of -23 dBFS in both channels reads -23.0 LUFS.
TEST_CASE(TestLufsMeterReadsStandardReferenceLevels) {
    struct ReferencePoint {
        f64 left_peak_db;
        f64 right_peak_db;
        f32 expected_lufs;
    };
    auto const check_point = [&](f32 sample_rate, ReferencePoint const& point) {
        CAPTURE(sample_rate);
        CAPTURE(point.left_peak_db);
        CAPTURE(point.right_peak_db);
        LufsMeter meter;
        meter.PrepareToPlay(sample_rate);
        meter.AddBuffer(MakeTestSine(tester.scratch_arena,
                                     {
                                         .sample_rate = sample_rate,
                                         .frequency_hz = 997,
                                         .left_peak_db = point.left_peak_db,
                                         .right_peak_db = point.right_peak_db,
                                         .seconds = k_fill_short_term_window_seconds,
                                     }));
        CHECK_LUFS(meter.GetSnapshot().momentary_lufs, point.expected_lufs, 0.05f);
        CHECK_LUFS(meter.GetSnapshot().short_term_lufs, point.expected_lufs, 0.05f);
    };

    // The filters and block length depend on the sample rate.
    for (auto const sample_rate : k_test_sample_rates)
        check_point(sample_rate, {-23, -23, -23.0f});

    // How level and channels combine doesn't.
    constexpr f64 k_silent_db = -400;
    for (auto const& point : Array {
             ReferencePoint {0, 0, 0.0f},
             ReferencePoint {0, k_silent_db, -3.01f},
             ReferencePoint {k_silent_db, 0, -3.01f},
         })
        check_point(48000, point);

    return k_success;
}

TEST_CASE(TestLufsMeterAppliesKWeighting) {
    struct WeightingPoint {
        f64 frequency_hz;
        f32 expected_lufs;
    };
    // -23 dBFS sines in both channels. Expected values were measured from libebur128.
    constexpr WeightingPoint k_points[] = {
        {50, -27.63f},
        {100, -24.83f},
        {1000, -23.0f},
        {4000, -19.73f},
        {10000, -19.66f},
    };

    for (auto const sample_rate : Array {44100.0f, 48000.0f, 96000.0f}) {
        for (auto const& point : k_points) {
            CAPTURE(sample_rate);
            CAPTURE(point.frequency_hz);
            LufsMeter meter;
            meter.PrepareToPlay(sample_rate);
            meter.AddBuffer(MakeTestSine(tester.scratch_arena,
                                         {
                                             .sample_rate = sample_rate,
                                             .frequency_hz = point.frequency_hz,
                                             .left_peak_db = -23,
                                             .right_peak_db = -23,
                                             .seconds = 0.6f,
                                         }));
            // Both windows sum the same filtered blocks, so the shorter one is enough to measure the filters.
            CHECK_LUFS(meter.GetSnapshot().momentary_lufs, point.expected_lufs, 0.05f);
        }
    }
    return k_success;
}

TEST_CASE(TestLufsMeterWindowLengths) {
    constexpr f32 k_sample_rate = 48000.0f;
    constexpr f32 k_halved_energy_lu = -3.0103f;
    auto const sine = [&](f32 seconds) {
        return MakeTestSine(tester.scratch_arena,
                            {
                                .sample_rate = k_sample_rate,
                                .frequency_hz = 1000,
                                .left_peak_db = -23,
                                .right_peak_db = -23,
                                .seconds = seconds,
                            });
    };

    LufsMeter meter;
    meter.PrepareToPlay(k_sample_rate);

    SUBCASE("a window that isn't full yet reads as if preceded by silence") {
        meter.AddBuffer(sine(0.2f));
        CHECK_LUFS(meter.GetSnapshot().momentary_lufs, -23.0f + k_halved_energy_lu, 0.1f);
        CHECK_LUFS(meter.GetSnapshot().short_term_lufs, -23.0f - 11.76f, 0.1f);

        meter.AddBuffer(sine(1.3f));
        CHECK_LUFS(meter.GetSnapshot().momentary_lufs, -23.0f, 0.05f);
        CHECK_LUFS(meter.GetSnapshot().short_term_lufs, -23.0f + k_halved_energy_lu, 0.05f);
    }

    SUBCASE("momentary falls faster than short-term") {
        meter.AddBuffer(sine(4));

        meter.AddBuffer(MakeTestSilence(tester.scratch_arena, k_sample_rate, 0.2f));
        CHECK_LUFS(meter.GetSnapshot().momentary_lufs, -23.0f + k_halved_energy_lu, 0.05f);
        CHECK_LUFS(meter.GetSnapshot().short_term_lufs, -23.0f - 0.2996f, 0.05f);

        meter.AddBuffer(MakeTestSilence(tester.scratch_arena, k_sample_rate, 0.8f));
        CHECK_LUFS(meter.GetSnapshot().momentary_lufs, LufsMeter::k_silence_floor_lufs, 0.001f);
        CHECK_LUFS(meter.GetSnapshot().short_term_lufs, -23.0f - 1.7609f, 0.05f);

        meter.AddBuffer(MakeTestSilence(tester.scratch_arena, k_sample_rate, 2.5f));
        CHECK_LUFS(meter.GetSnapshot().short_term_lufs, LufsMeter::k_silence_floor_lufs, 0.001f);
    }
    return k_success;
}

TEST_CASE(TestLufsMeterResetDiscardsHistory) {
    constexpr f32 k_sample_rate = 44100.0f;
    auto const loud = MakeTestSine(tester.scratch_arena,
                                   {
                                       .sample_rate = k_sample_rate,
                                       .frequency_hz = 1000,
                                       .left_peak_db = 0,
                                       .right_peak_db = 0,
                                       .seconds = 4,
                                   });
    auto const quiet = MakeTestSine(tester.scratch_arena,
                                    {
                                        .sample_rate = k_sample_rate,
                                        .frequency_hz = 1000,
                                        .left_peak_db = -40,
                                        .right_peak_db = -40,
                                        .seconds = 4,
                                    });

    LufsMeter meter;
    meter.PrepareToPlay(k_sample_rate);
    meter.AddBuffer(loud);
    meter.Reset();
    CHECK_LUFS(meter.GetSnapshot().momentary_lufs, LufsMeter::k_silence_floor_lufs, 0.001f);
    CHECK_LUFS(meter.GetSnapshot().short_term_lufs, LufsMeter::k_silence_floor_lufs, 0.001f);

    // Had any of the loud audio survived, 1s later it would still dominate the short-term window.
    meter.AddBuffer(quiet.SubSpan(0, (usize)k_sample_rate));
    auto const after_reset = meter.GetSnapshot();

    LufsMeter fresh_meter;
    fresh_meter.PrepareToPlay(k_sample_rate);
    fresh_meter.AddBuffer(quiet.SubSpan(0, (usize)k_sample_rate));
    CHECK_EQ(after_reset.momentary_lufs, fresh_meter.GetSnapshot().momentary_lufs);
    CHECK_EQ(after_reset.short_term_lufs, fresh_meter.GetSnapshot().short_term_lufs);

    SUBCASE("PrepareToPlay with a new sample rate also discards it") {
        meter.AddBuffer(loud);
        meter.PrepareToPlay(48000.0f);
        CHECK_LUFS(meter.GetSnapshot().short_term_lufs, LufsMeter::k_silence_floor_lufs, 0.001f);
        meter.AddBuffer(MakeTestSilence(tester.scratch_arena, 48000.0f, 0.5f));
        CHECK_LUFS(meter.GetSnapshot().short_term_lufs, LufsMeter::k_silence_floor_lufs, 0.001f);
    }
    return k_success;
}

TEST_CASE(TestLufsMeterSilenceFloor) {
    constexpr f32 k_sample_rate = 48000.0f;
    LufsMeter meter;
    meter.PrepareToPlay(k_sample_rate);

    SUBCASE("digital silence") { meter.AddBuffer(MakeTestSilence(tester.scratch_arena, k_sample_rate, 4)); }
    SUBCASE("quieter than the floor") {
        meter.AddBuffer(MakeTestSine(tester.scratch_arena,
                                     {
                                         .sample_rate = k_sample_rate,
                                         .frequency_hz = 1000,
                                         .left_peak_db = -90,
                                         .right_peak_db = -90,
                                         .seconds = 4,
                                     }));
    }

    CHECK_EQ(meter.GetSnapshot().momentary_lufs, LufsMeter::k_silence_floor_lufs);
    CHECK_EQ(meter.GetSnapshot().short_term_lufs, LufsMeter::k_silence_floor_lufs);
    return k_success;
}

TEST_CASE(TestLufsMeterIsIndependentOfBufferSizes) {
    constexpr f32 k_sample_rate = 44100.0f;
    // Not a whole number of blocks, so there's a partial block pending at the end.
    auto const frames = tester.scratch_arena.Alloc<f32x2>((u32)(k_sample_rate * 3.33f));
    u64 seed = 0x5eed;
    for (auto& frame : frames)
        frame = {RandomFloatInRange<f32>(seed, -0.5f, 0.5f), RandomFloatInRange<f32>(seed, -0.1f, 0.1f)};

    LufsMeter whole_buffer_meter;
    whole_buffer_meter.PrepareToPlay(k_sample_rate);
    whole_buffer_meter.AddBuffer(frames);
    auto const expected = whole_buffer_meter.GetSnapshot();
    REQUIRE(expected.momentary_lufs > -30.0f);
    REQUIRE(expected.momentary_lufs < 0.0f);

    for (auto const chunk_frames : Array {1uz, 7uz, 64uz, 512uz, 4096uz}) {
        CAPTURE(chunk_frames);
        LufsMeter meter;
        meter.PrepareToPlay(k_sample_rate);
        AddBufferInChunks(meter, frames, chunk_frames);
        CHECK_EQ(meter.GetSnapshot().momentary_lufs, expected.momentary_lufs);
        CHECK_EQ(meter.GetSnapshot().short_term_lufs, expected.short_term_lufs);
    }
    return k_success;
}

TEST_CASE(TestLufsMeterRecoversFromNonFiniteInput) {
    constexpr f32 k_sample_rate = 48000.0f;
    LufsMeter meter;
    meter.PrepareToPlay(k_sample_rate);

    f32x2 bad_frames[] = {{__builtin_nanf(""), __builtin_inff()}};
    meter.AddBuffer(bad_frames);

    meter.AddBuffer(MakeTestSine(tester.scratch_arena,
                                 {
                                     .sample_rate = k_sample_rate,
                                     .frequency_hz = 997,
                                     .left_peak_db = -23,
                                     .right_peak_db = -23,
                                     .seconds = 4,
                                 }));
    CHECK_LUFS(meter.GetSnapshot().momentary_lufs, -23.0f, 0.05f);
    CHECK_LUFS(meter.GetSnapshot().short_term_lufs, -23.0f, 0.05f);
    return k_success;
}

TEST_REGISTRATION(RegisterLoudnessMeterTests) {
    REGISTER_TEST(TestLufsMeterStartsAtSilenceFloor);
    REGISTER_TEST(TestLufsMeterReadsStandardReferenceLevels);
    REGISTER_TEST(TestLufsMeterAppliesKWeighting);
    REGISTER_TEST(TestLufsMeterWindowLengths);
    REGISTER_TEST(TestLufsMeterResetDiscardsHistory);
    REGISTER_TEST(TestLufsMeterSilenceFloor);
    REGISTER_TEST(TestLufsMeterIsIndependentOfBufferSizes);
    REGISTER_TEST(TestLufsMeterRecoversFromNonFiniteInput);
}
