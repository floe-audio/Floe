// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sample_processing.hpp"

#include "base/testing/benchmark_framework.hpp"
#include "base/testing/test_framework.hpp"

#include "dsp/filters.hpp"

struct IntRange {
    int lo;
    int hi;
};

inline int Overlap(IntRange a, IntRange b) { return Max(0, Min(a.hi, b.hi) - Max(a.lo, b.lo) + 1); }

ALWAYS_INLINE NO_UBSAN static f32 UnscaledPeak(AudioData const& audio_data, AudioSampleFormat format) {
    auto const bytes_per_sample = BytesPerSample(format);
    auto const num_samples = audio_data.NumSamples();
    auto const samples = audio_data.interleaved_samples.data;

    // Several independent peaks, so that each step doesn't have to wait for the result of the one before.
    constexpr usize k_num_quads = 4;
    constexpr usize k_samples_per_step = k_num_quads * 4;
    f32x4 quad_peaks[k_num_quads] {};

    usize sample_index = 0;
    for (; sample_index + k_samples_per_step <= num_samples; sample_index += k_samples_per_step) {
        for (auto const quad_index : Range(k_num_quads)) {
            auto const quad = samples + ((sample_index + (quad_index * 4)) * bytes_per_sample);
            quad_peaks[quad_index] = Max(quad_peaks[quad_index],
                                         Abs(LoadUnscaledSampleQuad(quad,
                                                                    quad + bytes_per_sample,
                                                                    quad + (2 * bytes_per_sample),
                                                                    quad + (3 * bytes_per_sample),
                                                                    format)));
        }
    }

    auto const quad_peak = Max(quad_peaks[0], quad_peaks[1], quad_peaks[2], quad_peaks[3]);
    auto peak = Max(quad_peak[0], quad_peak[1], quad_peak[2], quad_peak[3]);
    for (; sample_index < num_samples; ++sample_index)
        peak = Max(peak, Abs(LoadUnscaledSample(samples + (sample_index * bytes_per_sample), format)));
    return peak;
}

static f32 PeakAmplitude(AudioData const& audio_data) {
    // The format is passed as a constant so that each case gets its own specialised loop.
    switch (audio_data.format) {
        case AudioSampleFormat::Int16:
            return UnscaledPeak(audio_data, AudioSampleFormat::Int16) * SampleScale(AudioSampleFormat::Int16);
        case AudioSampleFormat::Int24:
            return UnscaledPeak(audio_data, AudioSampleFormat::Int24) * SampleScale(AudioSampleFormat::Int24);
        case AudioSampleFormat::Float32: return UnscaledPeak(audio_data, AudioSampleFormat::Float32);
        case AudioSampleFormat::Count: break;
    }
    PanicIfReached();
}

constexpr s32 k_waveform_supersample_scale = 10;

static u8 WaveformPixelAlpha(Span<IntRange const> supersampled_columns, s32 pixel_x, s32 pixel_y) {
    constexpr auto k_scale = k_waveform_supersample_scale;
    IntRange const rows {pixel_y * k_scale, (pixel_y * k_scale) + k_scale - 1};
    int num_filled = 0;
    for (auto const& column : supersampled_columns.SubSpan((usize)(pixel_x * k_scale), (usize)k_scale))
        num_filled += Overlap(rows, column);
    return (u8)((((f32)num_filled * 255.0f) / (k_scale * k_scale)) + 0.5f);
}

// Each supersampled column has the range of supersampled rows that are filled. The image must be zeroed. Rows
// that are far enough from the waveform are left untouched; the others are white with varying alpha.
NO_UBSAN static void
FillWaveformPixels(Span<IntRange const> supersampled_columns, UiSize size, Span<u8> rgba, Arena& arena) {
    constexpr auto k_scale = k_waveform_supersample_scale;
    ASSERT_EQ(supersampled_columns.size, (usize)size.width * k_scale);
    ASSERT_EQ(rgba.size, (usize)size.width * size.height * 4);

    // Most pixels are either untouched by the waveform or completely covered by it. Only the few that are
    // neither need their coverage calculating.
    auto const first_touched_rows = arena.Alloc<s32>(size.width);
    auto const last_touched_rows = arena.Alloc<s32>(size.width);
    auto const first_covered_rows = arena.Alloc<s32>(size.width);
    auto const last_covered_rows = arena.Alloc<s32>(size.width);
    s32 min_y = size.height - 1;
    s32 max_y = 0;
    for (auto const x : Range<usize>(size.width)) {
        IntRange touched {LargestRepresentableValue<int>(), 0};
        IntRange covered {0, LargestRepresentableValue<int>()};
        for (auto const& column : supersampled_columns.SubSpan(x * k_scale, k_scale)) {
            ASSERT_HOT(column.lo >= 0 && column.lo <= column.hi && column.hi < size.height * k_scale);
            touched = {Min(touched.lo, column.lo), Max(touched.hi, column.hi)};
            covered = {Max(covered.lo, column.lo), Min(covered.hi, column.hi)};
        }
        first_touched_rows[x] = touched.lo / k_scale;
        last_touched_rows[x] = touched.hi / k_scale;
        first_covered_rows[x] = (covered.lo + k_scale - 1) / k_scale;
        last_covered_rows[x] = ((covered.hi + 1) / k_scale) - 1;
        min_y = Min(min_y, first_touched_rows[x]);
        max_y = Max(max_y, last_touched_rows[x]);
    }
    min_y = Max(0, min_y - 1);
    max_y = Min(size.height - 1, max_y + 1);

    for (s32 y = min_y; y <= max_y; ++y) {
        auto const row = rgba.data + ((usize)y * size.width * 4);
        for (auto const x : Range<usize>(size.width)) {
            constexpr u32 k_opaque_white = 0xffffffff;
            constexpr u32 k_transparent_white = 0x00ffffff; // Little-endian, so alpha is the top byte.
            auto const untouched = (s32)(y < first_touched_rows[x]) | (s32)(y > last_touched_rows[x]);
            auto const pixel = untouched ? k_transparent_white : k_opaque_white;
            __builtin_memcpy_inline(row + (x * 4), &pixel, sizeof(pixel));
        }
    }

    for (auto const x : Range<s32>(size.width)) {
        auto const fill_partial_rows = [&](s32 first, s32 last) {
            for (s32 y = first; y <= last; ++y)
                rgba[((((usize)y * size.width) + (usize)x) * 4) + 3] =
                    WaveformPixelAlpha(supersampled_columns, x, y);
        };
        auto const column = (usize)x;
        if (first_covered_rows[column] > last_covered_rows[column]) {
            fill_partial_rows(first_touched_rows[column], last_touched_rows[column]);
        } else {
            fill_partial_rows(first_touched_rows[column], first_covered_rows[column] - 1);
            fill_partial_rows(last_covered_rows[column] + 1, last_touched_rows[column]);
        }
    }
}

// The average level of a few frames spread across each column.
ALWAYS_INLINE NO_UBSAN static void AverageColumnLevels(AudioData const& audio_data,
                                                       Span<f32x2> column_levels,
                                                       u8 channels,
                                                       AudioSampleFormat format) {
    auto const bytes_per_frame = channels * BytesPerSample(format);
    auto const num_frames = audio_data.num_frames;
    auto const frames_per_column = (f32)num_frames / (f32)column_levels.size;
    f32 first_frame_pos = 0;

    for (auto& column_level : column_levels) {
        f32 const end_frame_pos = first_frame_pos + frames_per_column;
        int const first_frame = RoundPositiveFloat(first_frame_pos);
        int const end_frame = Min((int)num_frames - 1, RoundPositiveFloat(end_frame_pos));
        first_frame_pos = end_frame_pos;
        int const window_size = (end_frame + 1) - first_frame;

        constexpr f32 k_max_frames_per_column = 8;
        int const step = Max(1, (int)((f32)window_size / k_max_frames_per_column));

        f32x2 sum {};
        int num_sampled = 0;
        for (int frame = first_frame; frame <= end_frame; frame += step) {
            sum +=
                Abs(LoadUnscaledFrame(audio_data.interleaved_samples.data + ((usize)frame * bytes_per_frame),
                                      channels,
                                      format));
            ++num_sampled;
        }
        column_level = sum * SampleScale(format) / (f32)Max(1, num_sampled);
    }
}

static void AverageColumnLevels(AudioData const& audio_data, Span<f32x2> column_levels) {
    // The format and channels are passed as constants so that each case gets its own specialised loop.
    switch (audio_data.format) {
#define SPECIALISE_FOR_CHANNELS(format)                                                                      \
    case format:                                                                                             \
        if (audio_data.channels == 1)                                                                        \
            AverageColumnLevels(audio_data, column_levels, 1, format);                                       \
        else                                                                                                 \
            AverageColumnLevels(audio_data, column_levels, 2, format);                                       \
        return;
        SPECIALISE_FOR_CHANNELS(AudioSampleFormat::Int16)
        SPECIALISE_FOR_CHANNELS(AudioSampleFormat::Int24)
        SPECIALISE_FOR_CHANNELS(AudioSampleFormat::Float32)
#undef SPECIALISE_FOR_CHANNELS
        case AudioSampleFormat::Count: break;
    }
    PanicIfReached();
}

Span<u8>
CreateWaveformImage(WaveformAudioSource source, UiSize size, Allocator& a, Arena& scratch_allocator) {
    f32x2 normalise_scale = 1.0f;
    if (source.tag == WaveformAudioSourceType::AudioData) {
        auto const& audio_data = *source.Get<AudioData const*>();
        auto const max_amp = PeakAmplitude(audio_data);
        if (max_amp > 0) normalise_scale = 1.0f / max_amp;
    }

    auto const px_size = (s32)(size.width * size.height * 4);
    auto px = a.Alloc<u8>((usize)px_size);
    ZeroMemory(px);

    auto const scaled_width = size.width * k_waveform_supersample_scale;
    auto const scaled_height = size.height * k_waveform_supersample_scale;

    auto const ranges = scratch_allocator.Alloc<IntRange>((usize)scaled_width);

    auto const mid_y = scaled_height / 2;

    {
        // Audio data helpers
        sv_filter::CachedHelpers filter_cache {};
        sv_filter::Data<f32x2> filter_data {};
        filter_cache.Update(44100, 2000, 0.5f);
        Span<f32x2> column_levels {};
        if (source.Is<AudioData const*>()) {
            column_levels = scratch_allocator.Alloc<f32x2>((usize)scaled_width);
            AverageColumnLevels(*source.Get<AudioData const*>(), column_levels);
        }

        // Other helpers
        u64 random_seed = 1124;

        for (auto const x : Range(scaled_width)) {
            f32x2 levels {};
            switch (source.tag) {
                case WaveformAudioSourceType::AudioData: {
                    levels = column_levels[(usize)x] * normalise_scale;

                    if (x == 0) {
                        // Hard-set the history so that the filter doesn't have to ramp up and therefore
                        // zero-out any initial peak in the audio file.
                        filter_data.z1_a = levels;
                        filter_data.z2_a = levels;
                    }
                    sv_filter::Process(levels, levels, filter_data, sv_filter::Type::Lowpass, filter_cache);

                    levels = Clamp01(levels);

                    // An arbitrary skew to make the waveform a bit more prominent.
                    levels = Pow(levels, f32x2(0.6f));

                    ASSERT(levels.x >= 0 && levels.x <= 1);
                    ASSERT(levels.y >= 0 && levels.y <= 1);
                    break;
                }
                case WaveformAudioSourceType::Sine: {
                    levels = trig_table_lookup::SinTurnsPositive((f32)x / (f32)scaled_width) / 2;
                    break;
                }
                case WaveformAudioSourceType::WhiteNoise: {
                    levels = {RandomFloat01<f32>(random_seed), RandomFloat01<f32>(random_seed)};
                    levels = (0.6f + (0.4f * levels)) * 0.8f; // arbitrary scaling to make it look better
                    break;
                }
                // Like the sine, these draw the outline of half a cycle.
                case WaveformAudioSourceType::Triangle: {
                    auto const pos_01 = (f32)x / (f32)scaled_width;
                    levels = (1 - Abs((2 * pos_01) - 1)) / 2;
                    break;
                }
                case WaveformAudioSourceType::Saw: {
                    levels = ((f32)x / (f32)scaled_width) / 2;
                    break;
                }
                case WaveformAudioSourceType::Square: {
                    auto const pos_01 = (f32)x / (f32)scaled_width;
                    levels = (pos_01 >= 0.25f && pos_01 < 0.75f) ? 0.5f : 0.0f;
                    break;
                }
            }

            auto const fval = levels * (f32)scaled_height;
            auto const val = Min(ConvertVector(fval, s32x2), s32x2(scaled_height));

            auto const start = (int)(mid_y - Abs(val.x / 2));
            // +1 because we always want the centre row of pixels to be filled
            auto end = (int)(mid_y + Abs(val.y / 2)) + 1;
            if (end >= scaled_height) end = scaled_height - 1;

            ranges[(usize)x] = IntRange {start, end};
        }
    }

    FillWaveformPixels(ranges, size, px, scratch_allocator);

    return px;
}

TEST_CASE(TestInterpolation) {
    {
        InterpolationPoints<f32x2> const points {
            .xm1 = {0, 0},
            .x0 = {1, 1},
            .x1 = {2, 2},
            .x2 = {3, 3},
        };
        f32 const x = 0;

        auto const result = DoHermiteInterp(points, x);
        CHECK_APPROX_EQ(result[0], 1.0f, 0.0001f);
        CHECK_APPROX_EQ(result[1], 1.0f, 0.0001f);
    }

    return k_success;
}

TEST_CASE(TestSamplePlayhead) {
    Array<f32, 10> data;
    for (auto const i : Range(data.size))
        data[i] = (f32)i;

    AudioData const audio {
        .hash = SourceLocationHash(),
        .channels = 1,
        .sample_rate = 44100,
        .num_frames = data.size,
        .format = AudioSampleFormat::Float32,
        .interleaved_samples = Span<f32 const> {data}.ToConstByteSpan(),
    };

    PlayHead playhead {};
    ResetPlayhead(playhead, 0.0, k_nullopt, false, audio.num_frames);

    SUBCASE("basic") {
        SUBCASE("forwards") { playhead.inverse_data_lookup = false; }
        SUBCASE("reversed") { playhead.inverse_data_lookup = true; }

        auto const expected_value = [&](f32 index) {
            return playhead.inverse_data_lookup ? (f32)(data.size - 1 - index) : index;
        };

        // Whole steps.
        for (auto const i : Range(data.size)) {
            CAPTURE(i);
            CHECK(!PlaybackEnded(playhead, audio.num_frames));

            auto const frame = GetSampleFrame(audio, playhead);
            CHECK_APPROX_EQ(frame.x, expected_value((f32)i), 0.0001f);
            CHECK(frame.y == frame.x);

            IncrementPlaybackPos(playhead, 1.0, audio.num_frames);
        }

        CHECK(PlaybackEnded(playhead, audio.num_frames));

        ResetPlayhead(playhead, 0.0, k_nullopt, false, audio.num_frames);

        // Fractional steps.
        CHECK_APPROX_EQ(GetSampleFrame(audio, playhead).x, expected_value(0.0f), 0.0001f);

        // Since we're at the boundary of the data, the interpolation algorithm doesn't have all the data
        // to do a 4-point interpolation and so we need to be vague with our approximation here.
        IncrementPlaybackPos(playhead, 0.5, audio.num_frames);
        CHECK_APPROX_EQ(GetSampleFrame(audio, playhead).x, expected_value(0.5f), 0.1f);

        IncrementPlaybackPos(playhead, 0.5, audio.num_frames);
        CHECK_APPROX_EQ(GetSampleFrame(audio, playhead).x, expected_value(1), 0.0001f);
    }

    SUBCASE("whole loop") {
        BoundsCheckedLoop loop {
            .start = 0,
            .end = data.size,
            .crossfade = 0,
            .mode = sample_lib::LoopMode::Standard,
        };

        SUBCASE("standard") { loop.mode = sample_lib::LoopMode::Standard; }
        SUBCASE("ping-pong") { loop.mode = sample_lib::LoopMode::PingPong; }

        ResetPlayhead(playhead, 0.0, loop, false, audio.num_frames);

        for (auto const i : Range(data.size)) {
            CAPTURE(i);
            CHECK(!PlaybackEnded(playhead, audio.num_frames));

            auto const frame = GetSampleFrame(audio, playhead);
            CHECK_APPROX_EQ(frame.x, (f32)i, 0.0001f);
            CHECK(frame.y == frame.x);

            IncrementPlaybackPos(playhead, 1.0, audio.num_frames);
        }

        switch (playhead.loop->mode) {
            case sample_lib::LoopMode::Standard: {
                // With a whole standard loop, we're expecting wrap-around interpolation at the edges, so
                // at 9.5 we should be halfway between the last and first samples.
                ResetPlayhead(playhead, 0.0, loop, false, audio.num_frames);
                IncrementPlaybackPos(playhead, 9.5, audio.num_frames);
                CHECK_APPROX_EQ(GetSampleFrame(audio, playhead).x,
                                LinearInterpolate(0.5f, Last(data), data[0]),
                                0.0001f);

                // Same for reversed.
                ResetPlayhead(playhead, 0.0, loop, true, audio.num_frames);
                IncrementPlaybackPos(playhead, 9.5, audio.num_frames);
                CHECK_APPROX_EQ(GetSampleFrame(audio, playhead).x,
                                LinearInterpolate(0.5f, Last(data), data[0]),
                                0.0001f);
                break;
            }
            case sample_lib::LoopMode::PingPong: {
                // Ping-pong loops do not wrap around; values very near the end should not interpolate with
                // the start values. The neighbours are mirrored instead, so this is a cubic through 8, 9,
                // 9, 8.
                ResetPlayhead(playhead, 0.0, loop, false, audio.num_frames);
                IncrementPlaybackPos(playhead, 9.5, audio.num_frames);
                CHECK_APPROX_EQ(GetSampleFrame(audio, playhead).x, 9.125f, 0.0001f);
                break;
            }
            case sample_lib::LoopMode::Count: PanicIfReached();
        }
    }

    SUBCASE("walk through ping-pong loop") {
        BoundsCheckedLoop const loop {
            .start = 0,
            .end = data.size,
            .crossfade = 0,
            .mode = sample_lib::LoopMode::PingPong,
        };
        ResetPlayhead(playhead, 0.0, loop, false, audio.num_frames);

        // Step through most of the loop as normal.
        for (auto const i : Range(data.size - 1)) {
            CAPTURE(i);
            CHECK(!PlaybackEnded(playhead, audio.num_frames));

            auto const frame = GetSampleFrame(audio, playhead);
            CHECK_APPROX_EQ(frame.x, (f32)i, 0.0001f);
            CHECK(frame.y == frame.x);

            IncrementPlaybackPos(playhead, 1.0, audio.num_frames);
        }

        // Check we're on the last sample.
        CHECK(!PlaybackEnded(playhead, audio.num_frames));
        CHECK_APPROX_EQ(playhead.frame_pos, (f64)(data.size - 1), 0.0001);
        CHECK(!playhead.inverse_data_lookup);
        CHECK_APPROX_EQ(GetSampleFrame(audio, playhead).x, data[data.size - 1], 0.0001f);

        // The next increment moves the playhead past the end, causing a bounce.
        IncrementPlaybackPos(playhead, 1.0, audio.num_frames);
        CHECK(!PlaybackEnded(playhead, audio.num_frames));
        CHECK(playhead.inverse_data_lookup);
        CHECK_APPROX_EQ(GetSampleFrame(audio, playhead).x, data[data.size - 1], 0.0001f);

        // Another.
        IncrementPlaybackPos(playhead, 1.0, audio.num_frames);
        CHECK(!PlaybackEnded(playhead, audio.num_frames));
        CHECK(playhead.inverse_data_lookup);
        CHECK_APPROX_EQ(GetSampleFrame(audio, playhead).x, data[data.size - 2], 0.0001f);
    }

    return k_success;
}

struct PlayheadTestOptions {
    String test_name;
    f64 start_pos;
    bool reverse;
    sample_lib::LoopMode loop_mode;

    // Expected values
    f64 expected_frame_pos;
    u32 expected_real_frame_pos;
    bool expected_only_use_frames_within_loop;
    bool expected_inverse_data_lookup;
    bool expected_requested_reverse;
};

static ErrorCodeOr<void> TestPlayheadSetup(tests::Tester& tester,
                                           PlayheadTestOptions options,
                                           BoundsCheckedLoop loop,
                                           u32 num_frames) {
    CAPTURE(options.test_name);

    loop.mode = options.loop_mode;

    PlayHead playhead {};
    ResetPlayhead(playhead, options.start_pos, loop, options.reverse, num_frames);

    CHECK_EQ(playhead.frame_pos, options.expected_frame_pos);
    CHECK_EQ(playhead.RealFramePos(num_frames), options.expected_real_frame_pos);
    REQUIRE(playhead.loop);
    CHECK(playhead.loop->only_use_frames_within_loop == options.expected_only_use_frames_within_loop);
    CHECK(playhead.inverse_data_lookup == options.expected_inverse_data_lookup);
    CHECK_EQ(playhead.requested_reverse, options.expected_requested_reverse);

    return k_success;
}

TEST_CASE(TestStandardLoopSmoothness) {
    constexpr u32 k_num_frames = 32;
    Array<f32, k_num_frames> data;

    // Create one complete period of a sine wave
    for (auto const i : Range(k_num_frames))
        data[i] = Sin(k_two_pi<f32> * (f32)i / (f32)k_num_frames);

    AudioData const audio {
        .hash = SourceLocationHash(),
        .channels = 1,
        .sample_rate = 44100,
        .num_frames = k_num_frames,
        .format = AudioSampleFormat::Float32,
        .interleaved_samples = Span<f32 const> {data}.ToConstByteSpan(),
    };

    BoundsCheckedLoop const loop {
        .start = 0,
        .end = k_num_frames,
        .crossfade = 0,
        .mode = sample_lib::LoopMode::Standard,
    };

    PlayHead playhead {};
    ResetPlayhead(playhead, 0.0, loop, false, audio.num_frames);

    constexpr f64 k_increment = 0.66;
    constexpr int k_num_iterations = 145; // ~3 complete loops

    for (auto const i : Range(k_num_iterations)) {
        CAPTURE(i);
        CAPTURE(playhead.frame_pos);

        // Calculate expected sine value at current fractional position
        // Use modulo to wrap position within [0, k_num_frames)
        auto normalized_pos = (f32)playhead.frame_pos;
        while (normalized_pos >= (f32)k_num_frames)
            normalized_pos -= (f32)k_num_frames;
        f32 const expected = Sin(k_two_pi<f32> * normalized_pos / (f32)k_num_frames);

        auto const frame = GetSampleFrame(audio, playhead);

        CHECK_APPROX_EQ(frame.x, expected, 0.001f);

        IncrementPlaybackPos(playhead, k_increment, audio.num_frames);
    }

    return k_success;
}

TEST_CASE(TestPlayheadSetupCases) {
    constexpr u32 k_num_frames = 10;

    BoundsCheckedLoop const loop {
        .start = 2,
        .end = 8,
        .crossfade = 0,
        .mode = sample_lib::LoopMode::Standard,
    };

    for (auto const mode : Array {sample_lib::LoopMode::Standard, sample_lib::LoopMode::PingPong}) {
        TRY(TestPlayheadSetup(tester,
                              {
                                  .test_name = "Forward, start before loop"_s,
                                  .start_pos = 0.0,
                                  .reverse = false,
                                  .loop_mode = mode,
                                  .expected_frame_pos = 0.0,
                                  .expected_real_frame_pos = 0u,
                                  .expected_only_use_frames_within_loop = false,
                                  .expected_inverse_data_lookup = false,
                                  .expected_requested_reverse = false,
                              },
                              loop,
                              k_num_frames));

        TRY(TestPlayheadSetup(tester,
                              {
                                  .test_name = "Forward, start inside loop"_s,
                                  .start_pos = 3.0,
                                  .reverse = false,
                                  .loop_mode = mode,
                                  .expected_frame_pos = 3.0,
                                  .expected_real_frame_pos = 3u,
                                  .expected_only_use_frames_within_loop = true,
                                  .expected_inverse_data_lookup = false,
                                  .expected_requested_reverse = false,
                              },
                              loop,
                              k_num_frames));

        TRY(TestPlayheadSetup(tester,
                              {
                                  .test_name = "Forward, start after loop"_s,
                                  .start_pos = 9.0,
                                  .reverse = false,
                                  .loop_mode = mode,
                                  .expected_frame_pos = (f64)loop.start,
                                  .expected_real_frame_pos = loop.start,
                                  .expected_only_use_frames_within_loop = true,
                                  .expected_inverse_data_lookup = false,
                                  .expected_requested_reverse = false,
                              },
                              loop,
                              k_num_frames));

        TRY(TestPlayheadSetup(tester,
                              {
                                  .test_name = "Reverse, start before loop"_s,
                                  .start_pos = 0.0,
                                  .reverse = true,
                                  .loop_mode = mode,
                                  .expected_frame_pos = 0.0,
                                  .expected_real_frame_pos = k_num_frames - 1u,
                                  .expected_only_use_frames_within_loop = false,
                                  .expected_inverse_data_lookup = true,
                                  .expected_requested_reverse = true,
                              },
                              loop,
                              k_num_frames));

        TRY(TestPlayheadSetup(tester,
                              {
                                  .test_name = "Reverse, start inside loop"_s,
                                  .start_pos = 3.0,
                                  .reverse = true,
                                  .loop_mode = mode,
                                  .expected_frame_pos = 3.0,
                                  .expected_real_frame_pos = k_num_frames - 1 - 3,
                                  .expected_only_use_frames_within_loop = true,
                                  .expected_inverse_data_lookup = true,
                                  .expected_requested_reverse = true,
                              },
                              loop,
                              k_num_frames));

        TRY(TestPlayheadSetup(tester,
                              {
                                  .test_name = "Reverse, start after loop"_s,
                                  .start_pos = 9.0,
                                  .reverse = true,
                                  .loop_mode = mode,
                                  .expected_frame_pos = (f64)loop.start,
                                  .expected_real_frame_pos = k_num_frames - 1 - loop.start,
                                  .expected_only_use_frames_within_loop = true,
                                  .expected_inverse_data_lookup = true,
                                  .expected_requested_reverse = true,
                              },
                              loop,
                              k_num_frames));
    }

    return k_success;
}

static PlayHead RandomTestPlayhead(u64& seed, u32 num_frames) {
    PlayHead playhead {
        .frame_pos = RandomFloatInRange<f64>(seed, 0, num_frames - 0.001),
        .inverse_data_lookup = RandomIntInRange<u32>(seed, 0, 1) == 1,
    };
    if (RandomIntInRange<u32>(seed, 0, 2) != 0) {
        auto const start = RandomIntInRange<u32>(seed, 0, num_frames - 8);
        auto const end = RandomIntInRange<u32>(seed, start + 4, num_frames);
        auto const mode = RandomIntInRange<u32>(seed, 0, 1) == 0 ? sample_lib::LoopMode::Standard
                                                                 : sample_lib::LoopMode::PingPong;
        playhead.loop = PlayHead::Loop {
            {
                .start = start,
                .end = end,
                .crossfade =
                    ClampCrossfadeSize(RandomIntInRange<u32>(seed, 0, 16), start, end, num_frames, mode),
                .mode = mode,
            },
            RandomIntInRange<u32>(seed, 0, 1) == 1,
        };
        if (playhead.loop->only_use_frames_within_loop)
            playhead.frame_pos = RandomFloatInRange<f64>(seed, start, end - 0.001);
    }
    return playhead;
}

TEST_CASE(TestContiguousFrames) {
    Array<f32, 128> data;
    u64 seed = SourceLocationHash();
    for (auto& v : data)
        v = RandomFloatInRange<f32>(seed, -1, 1);

    AudioData const audio {
        .hash = SourceLocationHash(),
        .channels = 2,
        .sample_rate = 44100,
        .num_frames = data.size / 2,
        .format = AudioSampleFormat::Float32,
        .interleaved_samples = Span<f32 const> {data}.ToConstByteSpan(),
    };

    for (auto const _ : Range(2000)) {
        auto playhead = RandomTestPlayhead(seed, audio.num_frames);
        auto const max_increment = RandomFloatInRange<f64>(seed, 0, 6);
        auto const count =
            ContiguousFramesAvailable(playhead, max_increment, {.upper = audio.num_frames}, 512);

        for (auto const frame : Range(count)) {
            CAPTURE(frame);
            auto const frame_index = (u32)playhead.frame_pos;
            REQUIRE(frame_index >= 1 && frame_index + 2 < audio.num_frames);

            auto const expected = GetSampleFrame(audio, playhead);
            auto const fast =
                InterpolateContiguousFrame(audio, playhead.frame_pos, playhead.inverse_data_lookup);
            CHECK_EQ(fast[0], expected[0]);
            CHECK_EQ(fast[1], expected[1]);

            // Advancing must be equivalent to a plain addition: no wrap and no change to the loop state.
            auto const increment = RandomFloatInRange<f64>(seed, 0, max_increment);
            auto const before = playhead;
            IncrementPlaybackPos(playhead, increment, audio.num_frames);
            REQUIRE(playhead.frame_pos == before.frame_pos + increment);
            REQUIRE(playhead.inverse_data_lookup == before.inverse_data_lookup);
            if (before.loop) {
                REQUIRE(playhead.loop->only_use_frames_within_loop ==
                        before.loop->only_use_frames_within_loop);
                REQUIRE(playhead.loop->start == before.loop->start);
            }
        }
    }

    return k_success;
}

TEST_CASE(TestFetchSampleFrames) {
    Array<f32, 128> data;
    u64 seed = SourceLocationHash();
    for (auto& v : data)
        v = RandomFloatInRange<f32>(seed, -1, 1);

    for (auto const iteration : Range(4000)) {
        u8 const channels = (iteration % 2) ? 2 : 1;
        AudioData const audio {
            .hash = SourceLocationHash(),
            .channels = channels,
            .sample_rate = 44100,
            .num_frames = (u32)data.size / channels,
            .format = AudioSampleFormat::Float32,
            .interleaved_samples = Span<f32 const> {data}.ToConstByteSpan(),
        };
        CAPTURE(channels);

        auto playhead = RandomTestPlayhead(seed, audio.num_frames);
        auto reference_playhead = playhead;

        constexpr u32 k_num_frames = 40;
        f64 increments[k_num_frames];
        f64 max_increment = 0;
        for (auto& inc : increments) {
            inc = RandomFloatInRange<f64>(seed, 0, 4);
            max_increment = Max(max_increment, inc);
        }
        SampleFetchOptions const options {
            .increments = increments,
            .max_increment = max_increment,
            .increment_scale = RandomFloatInRange<f64>(seed, 0.5, 1.5),
            .end_frame = RandomIntInRange<u32>(seed, 1, audio.num_frames),
            .contiguous_bounds =
                {
                    .lower = RandomIntInRange<u32>(seed, 0, 10),
                    .upper = RandomIntInRange<u32>(seed, audio.num_frames - 10, audio.num_frames),
                },
        };

        f32x2 expected[k_num_frames];
        u32 expected_count = 0;
        for (auto const frame_index : Range(k_num_frames)) {
            if (PlaybackEnded(reference_playhead, options.end_frame)) break;
            expected[frame_index] = GetSampleFrame(audio, reference_playhead);
            IncrementPlaybackPos(reference_playhead,
                                 increments[frame_index] * options.increment_scale,
                                 audio.num_frames);
            ++expected_count;
        }

        f32x2 out[k_num_frames];
        u32 general_path_frames = 0;
        auto const count = FetchSampleFrames(audio, playhead, out, options, [&](u32, PlayHead const&) {
            ++general_path_frames;
        });

        REQUIRE_EQ(count, expected_count);
        CHECK(general_path_frames <= count);
        for (auto const frame_index : Range(count)) {
            CAPTURE(frame_index);
            CHECK_EQ(out[frame_index][0], expected[frame_index][0]);
            CHECK_EQ(out[frame_index][1], expected[frame_index][1]);
        }
        REQUIRE_EQ(playhead.frame_pos, reference_playhead.frame_pos);
        REQUIRE_EQ(playhead.inverse_data_lookup, reference_playhead.inverse_data_lookup);
        REQUIRE_EQ(playhead.loop.HasValue(), reference_playhead.loop.HasValue());
        if (playhead.loop) {
            REQUIRE_EQ(playhead.loop->start, reference_playhead.loop->start);
            REQUIRE_EQ(playhead.loop->end, reference_playhead.loop->end);
            REQUIRE_EQ(playhead.loop->only_use_frames_within_loop,
                       reference_playhead.loop->only_use_frames_within_loop);
        }
    }

    return k_success;
}

// Quantises to the format's range. Used to build audio data for tests and benchmarks.
static void WriteSampleInFormat(u8* destination, f32 value, AudioSampleFormat format) {
    switch (format) {
        case AudioSampleFormat::Int16: {
            auto const quantised = (s16)(value * 32767.0f);
            __builtin_memcpy_inline(destination, &quantised, sizeof(quantised));
            break;
        }
        case AudioSampleFormat::Int24: {
            auto const quantised = (s32)(value * 8388607.0f);
            destination[0] = (u8)quantised;
            destination[1] = (u8)(quantised >> 8);
            destination[2] = (u8)(quantised >> 16);
            break;
        }
        case AudioSampleFormat::Float32: __builtin_memcpy_inline(destination, &value, sizeof(value)); break;
        case AudioSampleFormat::Count: PanicIfReached();
    }
}

// Integer formats must give exactly the output that the same values stored as floats give.
TEST_CASE(TestIntegerFormatsMatchFloat) {
    constexpr usize k_num_samples = 128;
    u64 seed = SourceLocationHash();

    for (auto const format : Array {AudioSampleFormat::Int16, AudioSampleFormat::Int24}) {
        CAPTURE((u32)format);

        auto const storage = tester.scratch_arena.Alloc<u8>((k_num_samples * BytesPerSample(format)) +
                                                            k_audio_data_padding_bytes);
        for (auto const sample_index : Range(k_num_samples)) {
            // Includes the extremes of the format's range.
            auto const value = sample_index == 0   ? -1.0f
                               : sample_index == 1 ? 1.0f
                                                   : RandomFloatInRange<f32>(seed, -1, 1);
            WriteSampleInFormat(storage.data + (sample_index * BytesPerSample(format)), value, format);
        }
        // Whatever follows the final sample must not affect it.
        FillMemory(storage.SubSpan(k_num_samples * BytesPerSample(format)), 0xff);

        for (auto const iteration : Range(4000)) {
            u8 const channels = (iteration % 2) ? 2 : 1;
            CAPTURE(channels);

            AudioData const audio {
                .hash = SourceLocationHash(),
                .channels = channels,
                .sample_rate = 44100,
                .num_frames = (u32)k_num_samples / channels,
                .format = format,
                .interleaved_samples = storage,
            };

            Array<f32, k_num_samples> float_data;
            CopySamplesAsFloat(audio, float_data);
            auto float_audio = audio;
            float_audio.format = AudioSampleFormat::Float32;
            float_audio.interleaved_samples = Span<f32 const> {float_data}.ToConstByteSpan();

            auto playhead = RandomTestPlayhead(seed, audio.num_frames);
            auto float_playhead = playhead;

            constexpr u32 k_num_frames = 40;
            f64 increments[k_num_frames];
            f64 max_increment = 0;
            for (auto& inc : increments) {
                inc = RandomFloatInRange<f64>(seed, 0, 4);
                max_increment = Max(max_increment, inc);
            }
            SampleFetchOptions const options {
                .increments = increments,
                .max_increment = max_increment,
                .increment_scale = RandomFloatInRange<f64>(seed, 0.5, 1.5),
                .end_frame = RandomIntInRange<u32>(seed, 1, audio.num_frames),
            };

            f32x2 out[k_num_frames];
            f32x2 float_out[k_num_frames];
            auto const count = FetchSampleFrames(audio, playhead, out, options, [](u32, PlayHead const&) {});
            auto const float_count =
                FetchSampleFrames(float_audio, float_playhead, float_out, options, [](u32, PlayHead const&) {
                });

            REQUIRE_EQ(count, float_count);
            for (auto const frame_index : Range(count)) {
                CAPTURE(frame_index);
                CHECK_EQ(out[frame_index][0], float_out[frame_index][0]);
                CHECK_EQ(out[frame_index][1], float_out[frame_index][1]);
            }
            REQUIRE_EQ(playhead.frame_pos, float_playhead.frame_pos);
        }
    }

    return k_success;
}

TEST_CASE(TestWaveformPixels) {
    u64 seed = SourceLocationHash();
    constexpr auto k_scale = k_waveform_supersample_scale;

    // Only the pixels that are partially covered get calculated individually, so check that every pixel is
    // what it would be if it had been.
    for (auto const _ : Range(300)) {
        UiSize const size {RandomIntInRange<u16>(seed, 1, 40), RandomIntInRange<u16>(seed, 1, 30)};
        CAPTURE(size.width);
        CAPTURE(size.height);
        auto const max_row = (size.height * k_scale) - 1;
        auto const max_jump = RandomIntInRange<s32>(seed, 0, max_row);

        auto const columns = tester.scratch_arena.Alloc<IntRange>((usize)size.width * k_scale);
        IntRange column {max_row / 2, max_row / 2};
        for (auto& c : columns) {
            column.lo = Clamp(column.lo + RandomIntInRange<s32>(seed, -max_jump, max_jump), 0, max_row);
            column.hi =
                Clamp(column.hi + RandomIntInRange<s32>(seed, -max_jump, max_jump), column.lo, max_row);
            c = column;
        }

        auto const rgba = tester.scratch_arena.Alloc<u8>((usize)size.width * size.height * 4);
        ZeroMemory(rgba);
        FillWaveformPixels(columns, size, rgba, tester.scratch_arena);

        for (auto const y : Range<s32>(size.height)) {
            for (auto const x : Range<s32>(size.width)) {
                auto const pixel = rgba.SubSpan((((usize)y * size.width) + (usize)x) * 4, 4);
                REQUIRE_EQ(pixel[3], WaveformPixelAlpha(columns, x, y));
                auto const rgb = pixel[0];
                REQUIRE(rgb == 0xff || (rgb == 0 && pixel[3] == 0));
                REQUIRE(pixel[1] == rgb && pixel[2] == rgb);
            }
        }
    }

    return k_success;
}

TEST_CASE(TestWaveformImageOfAudio) {
    constexpr UiSize k_size {16, 8};
    constexpr usize k_centre_row = k_size.height / 2;
    Array<f32x2, 512> frames {};
    AudioData const audio {
        .hash = SourceLocationHash(),
        .channels = 2,
        .sample_rate = 44100,
        .num_frames = (u32)frames.size,
        .format = AudioSampleFormat::Float32,
        .interleaved_samples = {(u8 const*)frames.data, sizeof(frames)},
    };
    auto const alpha_at = [&](Span<u8 const> rgba, usize x, usize y) {
        return rgba[(((y * k_size.width) + x) * 4) + 3];
    };

    SUBCASE("silence is a thin line across the centre") {
        auto const rgba = CreateWaveformImage(&audio, k_size, tester.scratch_arena, tester.scratch_arena);
        for (auto const y : Range<usize>(k_size.height))
            for (auto const x : Range<usize>(k_size.width))
                CHECK_EQ(alpha_at(rgba, x, y), y == k_centre_row ? 51 : 0); // 2 of 10 supersampled rows.
    }

    SUBCASE("the left channel is above the centre and the right is below") {
        for (auto const [frame_index, frame] : Enumerate(frames))
            frame = {0.0f, (frame_index % 2) ? 0.25f : -0.25f};
        auto const rgba = CreateWaveformImage(&audio, k_size, tester.scratch_arena, tester.scratch_arena);
        for (auto const x : Range<usize>(k_size.width)) {
            for (auto const y : Range(k_centre_row))
                CHECK_EQ(alpha_at(rgba, x, y), 0);
            // Normalised, so it's tall despite being quiet.
            CHECK_EQ(alpha_at(rgba, x, k_centre_row), 255);
            CHECK_EQ(alpha_at(rgba, x, k_centre_row + 1), 255);
        }
    }

    return k_success;
}

TEST_CASE(TestPeakAmplitude) {
    for (auto const format :
         Array {AudioSampleFormat::Int16, AudioSampleFormat::Int24, AudioSampleFormat::Float32}) {
        CAPTURE((u32)format);
        for (auto const num_samples : Range<usize>(0, 50)) {
            CAPTURE(num_samples);
            auto const storage = tester.scratch_arena.Alloc<u8>((num_samples * BytesPerSample(format)) +
                                                                k_audio_data_padding_bytes);
            // Whatever follows the final sample must not affect the peak.
            FillMemory(storage, 0x7f);
            for (auto const sample_index : Range(num_samples))
                WriteSampleInFormat(storage.data + (sample_index * BytesPerSample(format)), 0.1f, format);
            AudioData const audio {
                .hash = SourceLocationHash(),
                .channels = 1,
                .sample_rate = 44100,
                .num_frames = (u32)num_samples,
                .format = format,
                .interleaved_samples = storage,
            };

            if (!num_samples) CHECK_EQ(PeakAmplitude(audio), 0.0f);

            for (auto const peak_index : Range(num_samples)) {
                CAPTURE(peak_index);
                auto const peak_sample = storage.data + (peak_index * BytesPerSample(format));
                WriteSampleInFormat(peak_sample, -0.75f, format);
                CHECK_EQ(PeakAmplitude(audio), -SampleAsFloat(audio, peak_index));
                WriteSampleInFormat(peak_sample, 0.1f, format);
            }
        }
    }

    return k_success;
}

TEST_REGISTRATION(RegisterSamplePlayheadTests) {
    REGISTER_TEST(TestSamplePlayhead);
    REGISTER_TEST(TestContiguousFrames);
    REGISTER_TEST(TestFetchSampleFrames);
    REGISTER_TEST(TestIntegerFormatsMatchFloat);
    REGISTER_TEST(TestInterpolation);
    REGISTER_TEST(TestStandardLoopSmoothness);
    REGISTER_TEST(TestPlayheadSetupCases);
    REGISTER_TEST(TestWaveformPixels);
    REGISTER_TEST(TestWaveformImageOfAudio);
    REGISTER_TEST(TestPeakAmplitude);
}

// ======================================================================================
// Benchmarks

// A sine in the given format. Free interleaved_samples with the PageAllocator.
[[maybe_unused]] static AudioData
AllocateBenchmarkAudio(u32 num_frames, u8 channels, AudioSampleFormat format) {
    auto const num_samples = (usize)num_frames * channels;
    auto const storage = PageAllocator::Instance().Alloc<u8>((num_samples * BytesPerSample(format)) +
                                                             k_audio_data_padding_bytes);
    for (auto const sample_index : Range(num_samples)) {
        auto const frame_index = sample_index / channels;
        WriteSampleInFormat(storage.data + (sample_index * BytesPerSample(format)),
                            Sin(k_two_pi<f32> * (f32)frame_index / 400.0f) * 0.8f,
                            format);
    }
    return {
        .hash = 0,
        .channels = channels,
        .sample_rate = 44100,
        .num_frames = num_frames,
        .format = format,
        .interleaved_samples = storage,
    };
}

struct GetSampleFrameBenchmarkOptions {
    u8 channels;
    AudioSampleFormat format;
    f64 increment = 1.0;
    Optional<BoundsCheckedLoop> loop = k_nullopt;
};

// The general path: one frame at a time, with loop and end-of-data handling.
BENCHMARK_FN void BenchmarkGetSampleFrame(GetSampleFrameBenchmarkOptions options) {
    constexpr u32 k_num_frames = 44100;
    auto const audio = AllocateBenchmarkAudio(k_num_frames, options.channels, options.format);
    DEFER { PageAllocator::Instance().Free(audio.interleaved_samples.ToByteSpan()); };

    for (auto const _ : Range(750)) {
        PlayHead playhead {};
        ResetPlayhead(playhead, 0.0, options.loop, false, audio.num_frames);

        f32x2 sum = 0;
        for (u32 frame_index = 0; frame_index < k_num_frames && !PlaybackEnded(playhead, audio.num_frames);
             ++frame_index) {
            auto frame = GetSampleFrame(audio, playhead);
            benchmarks::DoNotOptimise(frame);
            sum += frame;
            IncrementPlaybackPos(playhead, options.increment, audio.num_frames);
        }
        benchmarks::DoNotOptimise(sum);
    }
}

// The voice fast path, over data too large for the CPU cache so that memory bandwidth is part of the cost.
BENCHMARK_FN void BenchmarkFetchSampleFrames(u8 channels, AudioSampleFormat format) {
    auto const audio = AllocateBenchmarkAudio(44100 * 10, channels, format);
    DEFER { PageAllocator::Instance().Free(audio.interleaved_samples.ToByteSpan()); };

    constexpr u32 k_block_size = 512;
    f64 increments[k_block_size];
    for (auto const frame_index : Range(k_block_size))
        increments[frame_index] = 1.2 + (0.2 * (f64)(frame_index % 7) / 7.0);
    SampleFetchOptions const options {
        .increments = increments,
        .max_increment = 1.4,
        .end_frame = audio.num_frames,
    };

    for (auto const _ : Range(2000)) {
        PlayHead playhead {};
        ResetPlayhead(playhead, 0.0, k_nullopt, false, audio.num_frames);

        f32x2 out[k_block_size];
        while (true) {
            auto const count = FetchSampleFrames(audio, playhead, out, options, [](u32, PlayHead const&) {});
            benchmarks::DoNotOptimise(out);
            if (count != k_block_size) break;
        }
    }
}

struct WaveformImageBenchmarkOptions {
    f32 seconds;
    u8 channels;
    AudioSampleFormat format;
    UiSize size;
    u32 num_renders;
};

// Noise that swells and decays a few times, so that the outline has slopes like those of real samples. Free
// interleaved_samples with the PageAllocator.
[[maybe_unused]] static AudioData
AllocateWaveformBenchmarkAudio(WaveformImageBenchmarkOptions const& options) {
    auto const num_frames = (u32)(options.seconds * 44100);
    auto const num_samples = (usize)num_frames * options.channels;
    auto const bytes_per_sample = BytesPerSample(options.format);
    auto const storage =
        PageAllocator::Instance().Alloc<u8>((num_samples * bytes_per_sample) + k_audio_data_padding_bytes);

    constexpr u32 k_num_swells = 5;
    auto const samples_per_swell = (num_samples / k_num_swells) + 1;
    u64 seed = 1;
    for (auto const sample_index : Range(num_samples)) {
        auto const swell_pos = (f32)(sample_index % samples_per_swell) / (f32)samples_per_swell;
        auto const envelope = (1 - swell_pos) * Min(swell_pos * 20, 1.0f);
        WriteSampleInFormat(storage.data + (sample_index * bytes_per_sample),
                            RandomFloatInRange<f32>(seed, -0.8f, 0.8f) * envelope,
                            options.format);
    }

    return {
        .hash = 0,
        .channels = options.channels,
        .sample_rate = 44100,
        .num_frames = num_frames,
        .format = options.format,
        .interleaved_samples = storage,
    };
}

BENCHMARK_FN void BenchmarkCreateWaveformImage(WaveformImageBenchmarkOptions options) {
    auto const audio = AllocateWaveformBenchmarkAudio(options);
    DEFER { PageAllocator::Instance().Free(audio.interleaved_samples.ToByteSpan()); };

    for (auto const _ : Range(options.num_renders)) {
        Arena scratch_arena {PageAllocator::Instance()};
        auto pixels = CreateWaveformImage(&audio, options.size, Malloc::Instance(), scratch_arena);
        benchmarks::DoNotOptimise(pixels);
        Malloc::Instance().Free(pixels);
    }
}

BENCHMARK_REGISTRATION(RegisterSampleProcessingBenchmarks) {
#define REGISTER_FORMAT_BENCHMARKS(format_name)                                                              \
    REGISTER_BENCHMARK_NAMED([]() { BenchmarkFetchSampleFrames(1, AudioSampleFormat::format_name); },        \
                             "FetchSampleFrames/Mono/" #format_name);                                        \
    REGISTER_BENCHMARK_NAMED([]() { BenchmarkFetchSampleFrames(2, AudioSampleFormat::format_name); },        \
                             "FetchSampleFrames/Stereo/" #format_name);                                      \
    REGISTER_BENCHMARK_NAMED(                                                                                \
        []() { BenchmarkGetSampleFrame({.channels = 1, .format = AudioSampleFormat::format_name}); },        \
        "GetSampleFrame/Mono/" #format_name);                                                                \
    REGISTER_BENCHMARK_NAMED(                                                                                \
        []() { BenchmarkGetSampleFrame({.channels = 2, .format = AudioSampleFormat::format_name}); },        \
        "GetSampleFrame/Stereo/" #format_name);                                                              \
    REGISTER_BENCHMARK_NAMED(                                                                                \
        []() {                                                                                               \
            BenchmarkGetSampleFrame({                                                                        \
                .channels = 1,                                                                               \
                .format = AudioSampleFormat::format_name,                                                    \
                .loop = BoundsCheckedLoop {.start = 1000,                                                    \
                                           .end = 40000,                                                     \
                                           .crossfade = 500,                                                 \
                                           .mode = sample_lib::LoopMode::Standard},                          \
            });                                                                                              \
        },                                                                                                   \
        "GetSampleFrame/MonoLooped/" #format_name);                                                          \
    REGISTER_BENCHMARK_NAMED(                                                                                \
        []() {                                                                                               \
            BenchmarkGetSampleFrame(                                                                         \
                {.channels = 2, .format = AudioSampleFormat::format_name, .increment = 1.5});                \
        },                                                                                                   \
        "GetSampleFrame/StereoFractionalIncrement/" #format_name)

    REGISTER_FORMAT_BENCHMARKS(Int16);
    REGISTER_FORMAT_BENCHMARKS(Int24);
    REGISTER_FORMAT_BENCHMARKS(Float32);

#undef REGISTER_FORMAT_BENCHMARKS

    // The sizes are those of a layer's waveform when the window is 960, 1800 and 3840 pixels wide. Samples
    // are stored as floats unless k_store_samples_at_native_bit_depth is on.
#define REGISTER_WAVEFORM_IMAGE_BENCHMARK(name, ...)                                                         \
    REGISTER_BENCHMARK_NAMED([]() { BenchmarkCreateWaveformImage({__VA_ARGS__}); },                          \
                             "CreateWaveformImage/" name)
#define REGISTER_WAVEFORM_IMAGE_BENCHMARKS(length_name, length_seconds, renders)                             \
    REGISTER_WAVEFORM_IMAGE_BENCHMARK(length_name "/Mono/Float32/281x75",                                    \
                                      .seconds = length_seconds,                                             \
                                      .channels = 1,                                                         \
                                      .format = AudioSampleFormat::Float32,                                  \
                                      .size = {281, 75},                                                     \
                                      .num_renders = renders);                                               \
    REGISTER_WAVEFORM_IMAGE_BENCHMARK(length_name "/Stereo/Float32/281x75",                                  \
                                      .seconds = length_seconds,                                             \
                                      .channels = 2,                                                         \
                                      .format = AudioSampleFormat::Float32,                                  \
                                      .size = {281, 75},                                                     \
                                      .num_renders = renders);                                               \
    REGISTER_WAVEFORM_IMAGE_BENCHMARK(length_name "/Stereo/Int16/281x75",                                    \
                                      .seconds = length_seconds,                                             \
                                      .channels = 2,                                                         \
                                      .format = AudioSampleFormat::Int16,                                    \
                                      .size = {281, 75},                                                     \
                                      .num_renders = renders);                                               \
    REGISTER_WAVEFORM_IMAGE_BENCHMARK(length_name "/Stereo/Int24/281x75",                                    \
                                      .seconds = length_seconds,                                             \
                                      .channels = 2,                                                         \
                                      .format = AudioSampleFormat::Int24,                                    \
                                      .size = {281, 75},                                                     \
                                      .num_renders = renders);                                               \
    REGISTER_WAVEFORM_IMAGE_BENCHMARK(length_name "/Stereo/Float32/526x141",                                 \
                                      .seconds = length_seconds,                                             \
                                      .channels = 2,                                                         \
                                      .format = AudioSampleFormat::Float32,                                  \
                                      .size = {526, 141},                                                    \
                                      .num_renders = renders);                                               \
    REGISTER_WAVEFORM_IMAGE_BENCHMARK(length_name "/Stereo/Float32/1123x299",                                \
                                      .seconds = length_seconds,                                             \
                                      .channels = 2,                                                         \
                                      .format = AudioSampleFormat::Float32,                                  \
                                      .size = {1123, 299},                                                   \
                                      .num_renders = (renders) / 2)

    REGISTER_WAVEFORM_IMAGE_BENCHMARKS("1s", 1, 2500);
    REGISTER_WAVEFORM_IMAGE_BENCHMARKS("4min", 240, 100);

#undef REGISTER_WAVEFORM_IMAGE_BENCHMARKS
#undef REGISTER_WAVEFORM_IMAGE_BENCHMARK
}
