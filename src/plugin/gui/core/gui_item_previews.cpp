// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_item_previews.hpp"

#include <FFTConvolver/wrapper.hpp>

#include "base/testing/test_framework.hpp"

#include "shared/audio/audio_data.hpp"
#include "shared/sample_library/audio_file.hpp"
#include "shared/state/state_coding.hpp"

#include "engine/preset_render.hpp"
#include "processor/processor.hpp"

constexpr usize k_fft_size = 2048;
constexpr usize k_max_windows_per_column = 4;
constexpr f32 k_lowest_band_hz = 50;
constexpr f32 k_highest_band_hz = 18000;
constexpr f32 k_spectrogram_range_db = 60;

ItemPreviewShape AnalyseAudioForPreview(Span<f32 const> mono_samples, f32 sample_rate) {
    using Shape = ItemPreviewShape;
    Shape shape {};
    if (!mono_samples.size || sample_rate <= 0) return shape;
    shape.seconds = (f32)mono_samples.size / sample_rate;

    auto const fft = CreateRealFft((int)k_fft_size);
    DEFER { DestroyRealFft(fft); };

    alignas(64) Array<f32, k_fft_size> window;
    alignas(64) Array<f32, k_fft_size> windowed;
    alignas(64) Array<f32, (k_fft_size / 2) + 1> re;
    alignas(64) Array<f32, (k_fft_size / 2) + 1> im;
    Array<f32, (k_fft_size / 2) + 1> bin_powers;
    for (auto const sample_index : Range(k_fft_size))
        window[sample_index] = 0.5f - (0.5f * Cos(k_tau<> * (f32)sample_index / (f32)k_fft_size));

    // Bands are spaced evenly in pitch.
    auto const top_hz = Min(k_highest_band_hz, sample_rate * 0.49f);
    auto const band_edge_hz = [&](f32 edge) {
        return k_lowest_band_hz * Pow(top_hz / k_lowest_band_hz, edge / (f32)Shape::k_num_bands);
    };
    auto const hz_to_bin = [&](f32 hz) { return hz * (f32)k_fft_size / sample_rate; };

    struct BandBins {
        f32 centre_bin;
        usize first_whole_bin;
        usize last_whole_bin; // Less than first_whole_bin when the band is narrower than a bin.
        f32 tilt;
    };
    Array<BandBins, Shape::k_num_bands> band_bins;
    for (auto const band : Range(Shape::k_num_bands)) {
        auto const centre_hz = band_edge_hz((f32)band + 0.5f);
        band_bins[band] = {
            .centre_bin = Clamp(hz_to_bin(centre_hz), 1.0f, (f32)(re.size - 2)),
            .first_whole_bin = (usize)Ceil(hz_to_bin(band_edge_hz((f32)band))),
            .last_whole_bin = Min((usize)hz_to_bin(band_edge_hz((f32)band + 1)), re.size - 1),
            // Sounds have less energy the higher you go; tilting by 1.5 dB an octave lets the top bands show.
            .tilt = Sqrt(centre_hz / k_lowest_band_hz),
        };
    }

    Array<f32, Shape::k_num_columns> column_peaks {};
    Array<Array<f32, Shape::k_num_bands>, Shape::k_num_columns> band_powers {};
    f32 loudest_peak = 0;
    f32 loudest_band_power = 0;

    for (auto const column : Range(Shape::k_num_columns)) {
        auto const first_frame = column * mono_samples.size / Shape::k_num_columns;
        auto const end_frame = Max((column + 1) * mono_samples.size / Shape::k_num_columns, first_frame + 1);

        for (auto const frame : Range(first_frame, Min(end_frame, mono_samples.size)))
            column_peaks[column] = Max(column_peaks[column], Abs(mono_samples[frame]));
        loudest_peak = Max(loudest_peak, column_peaks[column]);

        // A long column is covered by several windows so that a short sound inside it isn't skipped.
        auto const num_windows =
            Clamp<usize>((end_frame - first_frame) / k_fft_size, 1, k_max_windows_per_column);
        Fill(bin_powers, 0.0f);
        for (auto const window_index : Range(num_windows)) {
            auto const window_centre =
                first_frame + (((end_frame - first_frame) * ((2 * window_index) + 1)) / (2 * num_windows));
            // Kept inside the file where it can be, so the first and last columns aren't smeared by its
            // edges.
            auto const window_start = Clamp<s64>((s64)window_centre - (s64)(k_fft_size / 2),
                                                 0,
                                                 Max<s64>((s64)mono_samples.size - (s64)k_fft_size, 0));
            for (auto const sample_index : Range(k_fft_size)) {
                auto const frame = window_start + (s64)sample_index;
                auto const sample =
                    frame >= 0 && frame < (s64)mono_samples.size ? mono_samples[(usize)frame] : 0.0f;
                windowed[sample_index] = sample * window[sample_index];
            }
            ForwardRealFft(*fft, windowed.data, re.data, im.data);
            for (auto const bin : Range(bin_powers.size))
                bin_powers[bin] = Max(bin_powers[bin], (re[bin] * re[bin]) + (im[bin] * im[bin]));
        }

        for (auto const [band, bins] : Enumerate(band_bins)) {
            // Low bands are narrower than a bin, so the level at their centre is read between bins.
            auto const lower_bin = (usize)bins.centre_bin;
            auto const between_01 = bins.centre_bin - (f32)lower_bin;
            auto power = LinearInterpolate(between_01, bin_powers[lower_bin], bin_powers[lower_bin + 1]);
            for (auto const bin :
                 Range(bins.first_whole_bin, Max(bins.first_whole_bin, bins.last_whole_bin + 1)))
                power = Max(power, bin_powers[bin]);
            power *= bins.tilt;
            band_powers[column][band] = power;
            loudest_band_power = Max(loudest_band_power, power);
        }
    }

    if (loudest_peak > 0) {
        for (auto const column : Range(Shape::k_num_columns))
            shape.peaks[column] = (u8)(Pow(column_peaks[column] / loudest_peak, 0.75f) * 255.0f);
        constexpr auto k_columns_per_row_peak = Shape::k_num_columns / Shape::k_num_row_peaks;
        static_assert(Shape::k_num_columns % Shape::k_num_row_peaks == 0);
        for (auto const row_peak : Range(Shape::k_num_row_peaks))
            for (auto const offset : Range(k_columns_per_row_peak))
                shape.row_peaks[row_peak] =
                    Max(shape.row_peaks[row_peak], shape.peaks[(row_peak * k_columns_per_row_peak) + offset]);
    }

    if (loudest_band_power > 0) {
        for (auto const column : Range(Shape::k_num_columns)) {
            for (auto const band : Range(Shape::k_num_bands)) {
                auto const power = band_powers[column][band];
                if (power <= 0) continue;
                auto const db_below_loudest = 10.0f * Log10(power / loudest_band_power);
                shape.bands[column][band] =
                    (u8)(Clamp01(1.0f + (db_below_loudest / k_spectrogram_range_db)) * 255.0f);
            }
        }
    }

    return shape;
}

constexpr f32 k_waveform_hz = 220;
constexpr f32 k_waveform_sample_rate = 44100;

static f32x2 WaveformFrame(WaveformType waveform, usize frame, u64& random_seed) {
    auto const cycles = (f32)frame * k_waveform_hz / k_waveform_sample_rate;
    auto const phase = cycles - Floor(cycles);
    switch (waveform) {
        case WaveformType::Sine: return Sin(phase * k_tau<>);
        case WaveformType::WhiteNoiseMono: return RandomFloatInRange<f32>(random_seed, -1, 1);
        case WaveformType::WhiteNoiseStereo: {
            auto const left = RandomFloatInRange<f32>(random_seed, -1, 1);
            return f32x2 {left, RandomFloatInRange<f32>(random_seed, -1, 1)};
        }
        case WaveformType::Triangle: return 1.0f - (4.0f * Abs(phase - 0.5f));
        case WaveformType::Saw: return (2.0f * phase) - 1.0f;
        case WaveformType::Square: return phase < 0.5f ? 1.0f : -1.0f;
        case WaveformType::Count: PanicIfReached();
    }
    return 0;
}

static ItemPreviewShape AnalyseWaveform(WaveformType waveform) {
    using Shape = ItemPreviewShape;
    Array<f32, 16384> samples;
    u64 seed = 0x5eed;
    for (auto const [frame, sample] : Enumerate(samples))
        sample = WaveformFrame(waveform, frame, seed)[0];
    auto shape = AnalyseAudioForPreview(samples, k_waveform_sample_rate);

    // A steady tone's peaks are a featureless block, so two cycles of the wave are drawn in their place.
    switch (waveform) {
        case WaveformType::WhiteNoiseMono:
        case WaveformType::WhiteNoiseStereo: break;
        case WaveformType::Sine:
        case WaveformType::Triangle:
        case WaveformType::Saw:
        case WaveformType::Square: {
            constexpr f32 k_cycles_shown = 2;
            auto const level_at = [&](usize index, usize count) {
                auto const cycles = ((f32)index + 0.5f) * k_cycles_shown / (f32)count;
                u64 unused_seed = 0;
                auto const frame = (usize)(cycles * k_waveform_sample_rate / k_waveform_hz);
                return (u8)(Abs(WaveformFrame(waveform, frame, unused_seed)[0]) * 255.0f);
            };
            for (auto const column : Range(Shape::k_num_columns))
                shape.peaks[column] = level_at(column, Shape::k_num_columns);
            for (auto const row_peak : Range(Shape::k_num_row_peaks))
                shape.row_peaks[row_peak] = level_at(row_peak, Shape::k_num_row_peaks);
            break;
        }
        case WaveformType::Count: PanicIfReached();
    }
    return shape;
}

static ErrorCodeOr<ItemPreviewShape> AnalyseLibraryFile(ItemPreviewAnalysis const& request) {
    auto library = sample_lib_server::FindLibraryRetained(*request.server, request.source.library);
    if (!library) return ErrorCode {FilesystemError::PathDoesNotExist};
    DEFER { library.Release(); };

    Arena arena {PageAllocator::Instance()};
    auto reader = TRY(library->create_file_reader(*library, {request.source.path}));
    auto const audio = TRY(DecodeAudioFile(reader, request.source.path, arena));
    if (!audio.num_frames || !audio.channels) return ItemPreviewShape {};

    auto const mono = arena.NewMultiple<f32>(audio.num_frames);
    auto const scale = 1.0f / (f32)audio.channels;
    for (auto const frame : Range((usize)audio.num_frames)) {
        f32 sum = 0;
        for (auto const channel : Range((usize)audio.channels))
            sum += SampleAsFloat(audio, (frame * audio.channels) + channel);
        mono[frame] = sum * scale;
    }

    return AnalyseAudioForPreview(mono, audio.sample_rate);
}

constexpr f32 k_render_analysis_sample_rate = 44100;

// Needs an AudioProcessor to know what it sounds like, rather than only its own data.
static bool IsRendered(ItemPreviewSourceType type) {
    switch (type) {
        case ItemPreviewSourceType::None:
        case ItemPreviewSourceType::LibraryFile:
        case ItemPreviewSourceType::Waveform: return false;
        case ItemPreviewSourceType::Instrument:
        case ItemPreviewSourceType::Preset: return true;
    }
    return false;
}

static Optional<PresetRender> RenderForPreview(ItemPreviewSource const& source,
                                               sample_lib_server::Server& server,
                                               f32 sample_rate,
                                               ItemPreviewCancellation const& cancellation) {
    auto const is_cancelled = [&cancellation]() { return cancellation.IsCancelled(); };
    PresetRenderOptions const options {
        .sample_library_server = server,
        .sample_rate = sample_rate,
        .is_cancelled = is_cancelled,
    };
    switch (source.type) {
        case ItemPreviewSourceType::Preset: return RenderPreset(source.path, options);
        case ItemPreviewSourceType::Instrument:
            return RenderState(StateForInstrument({.library = source.library, .inst_id {source.path}}),
                               options);
        case ItemPreviewSourceType::None:
        case ItemPreviewSourceType::LibraryFile:
        case ItemPreviewSourceType::Waveform: break;
    }
    PanicIfReached();
    return k_nullopt;
}

static Optional<ItemPreviewShape> AnalyseRender(ItemPreviewAnalysis const& request) {
    auto const render = RenderForPreview(request.source,
                                         *request.server,
                                         k_render_analysis_sample_rate,
                                         request.cancellation);
    if (!render) return k_nullopt;
    DEFER { PageAllocator::Instance().Free(render->frames.ToByteSpan()); };

    auto const mono = PageAllocator::Instance().Alloc<f32>(render->frames.size);
    DEFER { PageAllocator::Instance().Free(mono.ToByteSpan()); };
    for (auto const [frame_index, frame] : Enumerate(render->frames))
        mono[frame_index] = (frame[0] + frame[1]) * 0.5f;
    return AnalyseAudioForPreview(mono, render->sample_rate);
}

Optional<ItemPreviewShape> RunItemPreviewAnalysis(ItemPreviewAnalysis const& request) {
    try {
        switch (request.source.type) {
            case ItemPreviewSourceType::None: return k_nullopt;
            case ItemPreviewSourceType::Waveform: return AnalyseWaveform(request.source.waveform);
            case ItemPreviewSourceType::LibraryFile: {
                auto const outcome = AnalyseLibraryFile(request);
                if (outcome.HasError()) return k_nullopt;
                return outcome.Value();
            }
            case ItemPreviewSourceType::Instrument:
            case ItemPreviewSourceType::Preset: return AnalyseRender(request);
        }
    } catch (PanicException) {
    }
    return k_nullopt;
}

static u64 SourceKey(ItemPreviewSource const& source) {
    auto hash = HashInit();
    HashUpdate(hash, ToInt(source.type));
    switch (source.type) {
        case ItemPreviewSourceType::None: break;
        case ItemPreviewSourceType::LibraryFile:
        case ItemPreviewSourceType::Instrument:
            HashUpdate(hash, source.library);
            HashUpdate(hash, source.path);
            break;
        case ItemPreviewSourceType::Waveform: {
            // The two noises look the same.
            auto const waveform = source.waveform == WaveformType::WhiteNoiseStereo
                                      ? WaveformType::WhiteNoiseMono
                                      : source.waveform;
            HashUpdate(hash, ToInt(waveform));
            break;
        }
        case ItemPreviewSourceType::Preset:
            HashUpdate(hash, source.path);
            HashUpdate(hash, source.content_hash);
            break;
    }
    return hash;
}

// Enough to fill a screen of rows quickly without a fast scroll leaving a long queue of files to decode for
// rows that are no longer on screen: a row that's still visible just asks again next frame.
constexpr u32 k_max_concurrent_analyses = 6;

// Each loads every sample of up to 3 instruments, so more at once would be a lot of memory.
constexpr u32 k_max_concurrent_render_analyses = 1;

static ThreadPool& StartedRenderThreadPool(ItemPreviewsTable& table) {
    if (!Exchange(table.render_threads_started, true))
        table.render_thread_pool.Init("previews", k_max_concurrent_render_analyses + 1);
    return table.render_thread_pool;
}

ItemPreviewShape const* GetItemPreviewShape(ItemPreviewsTable& table, ItemPreviewSource const& source) {
    if (source.type == ItemPreviewSourceType::None) return nullptr;

    auto const key = SourceKey(source);
    auto& slot = table.table.FindOrInsertGrowIfNeeded(table.arena, key, nullptr).element.data;
    if (!slot) slot = table.arena.New<ItemPreview>();
    auto& preview = *slot;

    switch (preview.status) {
        case ItemPreview::Status::Ready: return &preview.shape;
        case ItemPreview::Status::Analysing:
        case ItemPreview::Status::Failed: return nullptr;
        case ItemPreview::Status::Waiting: break;
    }

    auto const is_render = IsRendered(source.type);
    if (is_render) {
        if (table.num_analysing_renders >= k_max_concurrent_render_analyses) return nullptr;
        // Something the user is waiting to hear comes first.
        if (table.audition_state == ItemAuditionState::Loading) return nullptr;
        ++table.num_analysing_renders;
    } else {
        if (table.num_analysing >= k_max_concurrent_analyses) return nullptr;
        ++table.num_analysing;
    }

    preview.status = ItemPreview::Status::Analysing;
    auto& pending = NewRequest(table.analyses);
    pending.request = {
        .key = key,
        .source = source,
        .server = &table.server,
        .cancellation =
            {
                .current_generation = &table.analyses_generation,
                .generation = table.analyses_generation.Load(LoadMemoryOrder::Relaxed),
            },
    };
    pending.request.source.path = pending.arena.Clone(source.path);
    // The Concurrent policy starts it straight away, so each request can choose its pool.
    ASSERT(table.analyses.policy == AsyncOperationPolicy::Concurrent);
    Submit(table.analyses, is_render ? StartedRenderThreadPool(table) : table.thread_pool, pending);
    return nullptr;
}

// Auditioning
// ======================================================================================================

constexpr f32 k_max_audition_seconds = 60;
constexpr f32 k_waveform_audition_seconds = 1.5f;

static ErrorCodeOr<ItemAuditionAudio> DecodeLibraryFileForAudition(ItemAuditionDecode const& request) {
    auto library = sample_lib_server::FindLibraryRetained(*request.server, request.source.library);
    if (!library) return ErrorCode {FilesystemError::PathDoesNotExist};
    DEFER { library.Release(); };

    Arena arena {PageAllocator::Instance()};
    auto reader = TRY(library->create_file_reader(*library, {request.source.path}));
    auto const audio = TRY(DecodeAudioFile(reader, request.source.path, arena));
    if (!audio.num_frames || !audio.channels || audio.sample_rate <= 0) return ItemAuditionAudio {};

    auto const num_frames = Min((usize)audio.num_frames, (usize)(k_max_audition_seconds * audio.sample_rate));
    auto const frames = PageAllocator::Instance().Alloc<f32x2>(num_frames);
    auto const right_channel = audio.channels > 1 ? 1uz : 0uz;
    for (auto const frame : Range(num_frames)) {
        auto const first_sample = frame * audio.channels;
        frames[frame] = {SampleAsFloat(audio, first_sample),
                         SampleAsFloat(audio, first_sample + right_channel)};
    }
    return ItemAuditionAudio {.frames = frames, .sample_rate = audio.sample_rate};
}

static ItemAuditionAudio RenderWaveformForAudition(WaveformType waveform) {
    auto const num_frames = (usize)(k_waveform_audition_seconds * k_waveform_sample_rate);
    auto const num_fade_frames = (usize)(0.01f * k_waveform_sample_rate);
    auto const frames = PageAllocator::Instance().Alloc<f32x2>(num_frames);
    u64 seed = 0x5eed;
    for (auto const frame : Range(num_frames)) {
        auto const frames_from_edge = Min(frame, num_frames - 1 - frame);
        auto const fade = Min(1.0f, (f32)frames_from_edge / (f32)num_fade_frames);
        frames[frame] = WaveformFrame(waveform, frame, seed) * (fade * 0.5f);
    }
    return {.frames = frames, .sample_rate = k_waveform_sample_rate};
}

bool DecodeItemForAudition(ItemAuditionDecode const& request) {
    try {
        switch (request.source.type) {
            case ItemPreviewSourceType::None: return false;
            case ItemPreviewSourceType::Waveform:
                *request.audio = RenderWaveformForAudition(request.source.waveform);
                return true;
            case ItemPreviewSourceType::LibraryFile: {
                auto const outcome = DecodeLibraryFileForAudition(request);
                if (outcome.HasError()) return false;
                *request.audio = outcome.Value();
                return request.audio->frames.size != 0;
            }
            case ItemPreviewSourceType::Instrument:
            case ItemPreviewSourceType::Preset: {
                auto const render = RenderForPreview(request.source,
                                                     *request.server,
                                                     request.render_sample_rate,
                                                     request.cancellation);
                if (!render) return false;
                *request.audio = {.frames = render->frames, .sample_rate = render->sample_rate};
                return true;
            }
        }
    } catch (PanicException) {
    }
    return false;
}

void ReleaseItemAuditionDecode(ItemAuditionDecode const& request) {
    if (request.audio->frames.size) PageAllocator::Instance().Free(request.audio->frames);
    request.audio->frames = {};
}

ItemAudition GetItemAudition(ItemPreviewsTable const& table, ItemPreviewSource const& source) {
    if (table.audition_state == ItemAuditionState::Idle) return {};
    if (source.type == ItemPreviewSourceType::None || SourceKey(source) != table.audition_key) return {};
    switch (table.audition_state) {
        case ItemAuditionState::Idle:
        case ItemAuditionState::Loading: break;
        case ItemAuditionState::Playing:
            return {
                .state = ItemAuditionState::Playing,
                .progress_01 =
                    GetSamplePreviewPlayback(table.processor->sample_preview, table.audition_sequence)
                        .progress_01,
            };
    }
    return {.state = table.audition_state};
}

bool IsAuditioning(ItemPreviewsTable const& table) { return table.audition_state != ItemAuditionState::Idle; }

void StopItemAudition(ItemPreviewsTable& table) {
    table.auditions_generation.FetchAdd(1, RmwMemoryOrder::Relaxed);
    switch (table.audition_state) {
        case ItemAuditionState::Idle: return;
        case ItemAuditionState::Loading: break;
        case ItemAuditionState::Playing: StopSamplePreview(table.processor->sample_preview); break;
    }
    table.audition_state = ItemAuditionState::Idle;
    table.audition_key = 0;
}

void StartItemAudition(ItemPreviewsTable& table, ItemPreviewSource const& source) {
    StopItemAudition(table);
    if (source.type == ItemPreviewSourceType::None) return;
    // Nothing would play it.
    if (!table.processor || !table.processor->activated) return;

    table.audition_state = ItemAuditionState::Loading;
    table.audition_key = SourceKey(source);
    table.audition_kept_alive = true;

    auto& pending = NewRequest(table.decodes);
    pending.request = {
        .key = table.audition_key,
        .source = source,
        .server = &table.server,
        .render_sample_rate = table.processor->audio_processing_context.sample_rate,
        .cancellation =
            {
                .current_generation = &table.auditions_generation,
                .generation = table.auditions_generation.Load(LoadMemoryOrder::Relaxed),
            },
        .audio = pending.arena.New<ItemAuditionAudio>(),
    };
    pending.request.source.path = pending.arena.Clone(source.path);
    Submit(table.decodes, StartedRenderThreadPool(table), pending);
}

void ToggleItemAudition(ItemPreviewsTable& table, ItemPreviewSource const& source) {
    if (GetItemAudition(table, source).state != ItemAuditionState::Idle)
        StopItemAudition(table);
    else
        StartItemAudition(table, source);
}

void KeepItemAuditionAlive(ItemPreviewsTable& table) { table.audition_kept_alive = true; }

static void UpdateAudition(ItemPreviewsTable& table) {
    while (auto decoded = TryCollect(table.decodes, table.render_thread_pool)) {
        if (table.audition_state != ItemAuditionState::Loading) continue;
        if (decoded->request.key != table.audition_key) continue;
        table.audition_state = ItemAuditionState::Idle;
        if (!decoded->result || !table.processor->activated) continue;

        // The player owns the frames from here.
        auto const audio = Exchange(*decoded->request.audio, {});
        if (auto const sequence =
                StartSamplePreview(table.processor->sample_preview, audio.frames, audio.sample_rate)) {
            table.audition_state = ItemAuditionState::Playing;
            table.audition_sequence = *sequence;
            table.processor->host.request_process(&table.processor->host);
        }
    }

    switch (table.audition_state) {
        case ItemAuditionState::Idle:
        case ItemAuditionState::Loading: break;
        case ItemAuditionState::Playing: {
            auto const playback =
                GetSamplePreviewPlayback(table.processor->sample_preview, table.audition_sequence);
            if (playback.state == SamplePreviewPlaybackState::Finished) {
                table.audition_state = ItemAuditionState::Idle;
                table.audition_key = 0;
            }
            break;
        }
    }

    if (!Exchange(table.audition_kept_alive, false)) StopItemAudition(table);
}

void StartFrame(ItemPreviewsTable& table) {
    UpdateAudition(table);

    while (auto analysed = TryCollect(table.analyses, table.thread_pool)) {
        auto& num_analysing =
            IsRendered(analysed->request.source.type) ? table.num_analysing_renders : table.num_analysing;
        ASSERT(num_analysing);
        --num_analysing;
        auto const slot = table.table.Find(analysed->request.key);
        if (!slot) continue;
        auto& preview = **slot;
        if (analysed->result) {
            preview.shape = *analysed->result;
            preview.status = ItemPreview::Status::Ready;
        } else {
            preview.status = ItemPreview::Status::Failed;
        }
    }
}

void Shutdown(ItemPreviewsTable& table) {
    StopItemAudition(table);
    table.analyses_generation.FetchAdd(1, RmwMemoryOrder::Relaxed);
    Shutdown(table.decodes, table.render_thread_pool);
    Shutdown(table.analyses, table.thread_pool);
    table.render_thread_pool.StopAllThreads();
    table.render_threads_started = false;
    table.table.DeleteAll();
    table.num_analysing = 0;
    table.num_analysing_renders = 0;
}

//=================================================
//  _______        _
// |__   __|      | |
//    | | ___  ___| |_ ___
//    | |/ _ \/ __| __/ __|
//    | |  __/\__ \ |_\__ \
//    |_|\___||___/\__|___/
//
//=================================================

TEST_CASE(TestItemPreviewAnalysis) {
    using Shape = ItemPreviewShape;
    constexpr f32 k_sample_rate = 44100;

    SUBCASE("no audio gives an empty shape") {
        auto const shape = AnalyseAudioForPreview({}, k_sample_rate);
        CHECK_EQ(shape.seconds, 0.0f);
        for (auto const peak : shape.peaks)
            CHECK_EQ(peak, 0);
    }

    SUBCASE("a decaying sound has falling peaks, scaled to its own loudest point") {
        Array<f32, 44100> samples;
        for (auto const [frame, sample] : Enumerate(samples))
            sample = 0.1f * Exp(-6.0f * (f32)frame / (f32)samples.size) *
                     Sin(k_tau<> * 440.0f * (f32)frame / k_sample_rate);
        auto const shape = AnalyseAudioForPreview(samples, k_sample_rate);

        CHECK_APPROX_EQ(shape.seconds, 1.0f, 0.001f);
        CHECK_EQ(shape.peaks[0], 255);
        CHECK(shape.peaks[Shape::k_num_columns / 2] < shape.peaks[0]);
        CHECK(shape.peaks[Shape::k_num_columns - 1] < shape.peaks[Shape::k_num_columns / 2]);
        CHECK_EQ(shape.row_peaks[0], 255);
        CHECK(shape.row_peaks[Shape::k_num_row_peaks - 1] < 64);
    }

    SUBCASE("a low tone and a high tone light different bands") {
        auto const loudest_band = [&](f32 hz) {
            Array<f32, 22050> samples;
            for (auto const [frame, sample] : Enumerate(samples))
                sample = Sin(k_tau<> * hz * (f32)frame / k_sample_rate);
            auto const shape = AnalyseAudioForPreview(samples, k_sample_rate);
            auto const& bands = shape.bands[Shape::k_num_columns / 2];
            usize loudest = 0;
            for (auto const band : Range(Shape::k_num_bands))
                if (bands[band] > bands[loudest]) loudest = band;
            return loudest;
        };
        auto const low = loudest_band(110);
        auto const high = loudest_band(8000);
        CHECK(low < Shape::k_num_bands * 3 / 10);
        CHECK(high > Shape::k_num_bands * 7 / 10);
    }

    SUBCASE("a file shorter than the number of columns is still analysed") {
        Array<f32, 10> samples;
        Fill(samples, 0.5f);
        auto const shape = AnalyseAudioForPreview(samples, k_sample_rate);
        CHECK_EQ(shape.peaks[0], 255);
    }

    return k_success;
}

TEST_CASE(TestItemPreviewsTable) {
    ThreadPool thread_pool;
    thread_pool.Init("previews", 1u);
    ThreadsafeErrorNotifications error_notifications {};
    sample_lib_server::Server server {thread_pool, k_nullopt, error_notifications};

    ItemPreviewsTable table {
        .thread_pool = thread_pool,
        .server = server,
        .analyses {
            .policy = AsyncOperationPolicy::Concurrent,
            .work = RunItemPreviewAnalysis,
            .wake = []() {},
        },
        .decodes {
            .policy = AsyncOperationPolicy::NewestWins,
            .work = DecodeItemForAudition,
            .wake = []() {},
            .release = ReleaseItemAuditionDecode,
        },
    };
    DEFER { Shutdown(table); };

    // Only reached if something hangs. Rendering a preset takes over 10 seconds under Valgrind on CI.
    constexpr u32 k_hang_timeout_seconds = 120;

    auto const wait_for_analyses = [&]() {
        for (auto node = table.analyses.in_flight; node; node = node->next)
            CHECK(node->future.WaitUntilProducerDone(k_hang_timeout_seconds * 1000));
        StartFrame(table);
    };

    SUBCASE("a built-in waveform becomes ready after its analysis") {
        ItemPreviewSource const source {.type = ItemPreviewSourceType::Waveform,
                                        .waveform = WaveformType::Saw};
        CHECK(!GetItemPreviewShape(table, source));
        CHECK(!GetItemPreviewShape(table, source)); // Doesn't start a second analysis.
        CHECK_EQ(table.num_analysing, 1u);
        wait_for_analyses();
        auto const shape = GetItemPreviewShape(table, source);
        REQUIRE(shape);
        CHECK(shape->peaks[ItemPreviewShape::k_num_columns / 2] > 200);
        CHECK_EQ(table.num_analysing, 0u);
    }

    SUBCASE("a file in a library that isn't installed fails without retrying") {
        ItemPreviewSource const source {
            .type = ItemPreviewSourceType::LibraryFile,
            .library = 12345,
            .path = "missing.flac"_s,
        };
        CHECK(!GetItemPreviewShape(table, source));
        wait_for_analyses();
        CHECK(!GetItemPreviewShape(table, source));
        CHECK_EQ(table.num_analysing, 0u);
    }

    SUBCASE("presets") {
        auto state = DefaultStateSnapshot();
        state.inst_ids[0] = WaveformType::Saw;
        auto const path = (String)
            Format(tester.scratch_arena, "{}{}", tests::TempFilename(tester), FLOE_PRESET_FILE_EXTENSION);
        REQUIRE(SavePresetFile(path, state, false).Succeeded());
        ItemPreviewSource const source {
            .type = ItemPreviewSourceType::Preset,
            .path = path,
            .content_hash = 1,
        };
        auto other_content = source;
        other_content.content_hash = 2;

        SUBCASE("analysed one at a time, and again when the content changes") {
            CHECK(!GetItemPreviewShape(table, source));
            CHECK(!GetItemPreviewShape(table, other_content));
            CHECK_EQ(table.num_analysing_renders, 1u);
            CHECK_EQ(table.num_analysing, 0u);
            wait_for_analyses();
            CHECK_EQ(table.num_analysing_renders, 0u);

            auto const shape = GetItemPreviewShape(table, source);
            REQUIRE(shape);
            CHECK(shape->seconds > 1);
            CHECK(!GetItemPreviewShape(table, other_content));
            CHECK_EQ(table.num_analysing_renders, 1u);
        }

        SUBCASE("decoded for auditioning") {
            ItemAuditionAudio audio {};
            ItemAuditionDecode const request {
                .source = source,
                .server = &server,
                .render_sample_rate = 48000,
                .audio = &audio,
            };
            Thread thread;
            bool decoded = false;
            thread.Start([&]() { decoded = DecodeItemForAudition(request); }, "decode");
            thread.Join();
            CHECK(decoded);
            CHECK(audio.frames.size > 48000);
            CHECK_EQ(audio.sample_rate, 48000.0f);
            ReleaseItemAuditionDecode(request);
        }

        SUBCASE("auditioned through a processor") {
            clap_host const host {
                .clap_version = CLAP_VERSION,
                .get_extension = [](clap_host const*, char const*) -> void const* { return nullptr; },
                .request_restart = [](clap_host const*) {},
                .request_process = [](clap_host const*) {},
                .request_callback = [](clap_host const*) {},
            };
            struct Listener final : ProcessorListener {
                void OnProcessorChange(ChangeFlags) override {}
                void OnParamChange(ParamChange, ParamIndex) override {}
            } listener;
            auto& processor =
                *PageAllocator::Instance().New<AudioProcessor>(host, listener, AudioProcessorOptions {});
            DEFER { PageAllocator::Instance().Delete(&processor); };
            Activate(processor, {.sample_rate = 48000, .min_block_size = 1, .max_block_size = 512});
            table.processor = &processor;
            DEFER {
                StopItemAudition(table);
                table.processor = nullptr;
                Deactivate(processor);
            };

            auto const do_frame = [&]() {
                KeepItemAuditionAlive(table);
                StartFrame(table);
            };

            // Replacing an audition while it's loading cancels it.
            StartItemAudition(table, other_content);
            StartItemAudition(table, source);
            CHECK(GetItemAudition(table, other_content).state == ItemAuditionState::Idle);
            CHECK(GetItemAudition(table, source).state == ItemAuditionState::Loading);

            // An analysis waits for the audition.
            CHECK(!GetItemPreviewShape(table, source));
            CHECK_EQ(table.num_analysing_renders, 0u);

            auto const start_time = TimePoint::Now();
            while (GetItemAudition(table, source).state == ItemAuditionState::Loading &&
                   (TimePoint::Now() - start_time) < (f64)k_hang_timeout_seconds) {
                SleepThisThread(1);
                do_frame();
            }
            REQUIRE(GetItemAudition(table, source).state == ItemAuditionState::Playing);

            Array<f32x2, 512> output {};
            CHECK(RenderSamplePreview(processor.sample_preview, output, 48000));
            f32 peak = 0;
            for (auto const frame : output)
                peak = Max(peak, Abs(frame[0]));
            CHECK(peak > 0.001f);

            // Nothing keeps it alive.
            StartFrame(table);
            StartFrame(table);
            CHECK(!IsAuditioning(table));
        }

        SUBCASE("shutting down cancels an analysis") { CHECK(!GetItemPreviewShape(table, source)); }
    }

    SUBCASE("an instrument is previewed as it plays, not as its audio file") {
        sample_lib_server::SetExtraScanFolders(
            server,
            Array {
                (String)path::Join(tester.scratch_arena,
                                   Array {TestFilesFolder(tester), tests::k_libraries_test_files_subdir})});
        ItemPreviewSource const source {
            .type = ItemPreviewSourceType::Instrument,
            .library = sample_lib::IdFromAuthorAndName("Tester", "Test Lua"),
            .path = "Single Sample"_s,
        };
        CHECK(!GetItemPreviewShape(table, source));
        CHECK_EQ(table.num_analysing_renders, 1u);
        wait_for_analyses();
        auto const shape = GetItemPreviewShape(table, source);
        REQUIRE(shape);
        CHECK(shape->seconds > 0);
    }

    SUBCASE("no source has no shape") { CHECK(!GetItemPreviewShape(table, {})); }

    return k_success;
}

TEST_REGISTRATION(RegisterItemPreviewsTests) {
    REGISTER_TEST(TestItemPreviewAnalysis);
    REGISTER_TEST(TestItemPreviewsTable);
}
