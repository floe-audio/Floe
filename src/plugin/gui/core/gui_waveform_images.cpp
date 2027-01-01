// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/core/gui_waveform_images.hpp"

#include "base/testing/test_framework.hpp"

#include "shared/state/instrument.hpp"

#include "gui/framework/gui_frame.hpp"
#include "gui/framework/image.hpp"
#include "servers/sample_library_server.hpp"

OwnedImageBytes RenderWaveformImage(WaveformImageRender const& request) {
    Arena scratch_arena {PageAllocator::Instance()};
    auto const bytes =
        CreateWaveformImage(request.source, request.size, ImagePixelsAllocator::Instance(), scratch_arena);
    return ImageBytes {.rgba = bytes.data, .size = request.size};
}

void ReleaseWaveformImageRender(WaveformImageRender const& request) {
    if (auto instrument = request.instrument) instrument.Release();
    if (auto ir = request.ir) ir.Release();
}

static u64 TableKey(u64 source_hash, UiSize size) {
    auto hash = HashInit();
    HashUpdate(hash, source_hash);
    HashUpdate(hash, size.width);
    HashUpdate(hash, size.height);
    return hash;
}

static Optional<u64> SourceHashForInstrument(Instrument const& inst, u64 audio_data_hash_override = 0) {
    switch (inst.tag) {
        case InstrumentType::None: return k_nullopt;

        case InstrumentType::WaveformSynth: {
            WaveformAudioSource source {WaveformAudioSourceType::Sine};
            switch (inst.Get<WaveformType>()) {
                case WaveformType::Sine: source = WaveformAudioSourceType::Sine; break;
                case WaveformType::WhiteNoiseMono:
                case WaveformType::WhiteNoiseStereo: source = WaveformAudioSourceType::WhiteNoise; break;
                case WaveformType::Triangle: source = WaveformAudioSourceType::Triangle; break;
                case WaveformType::Saw: source = WaveformAudioSourceType::Saw; break;
                case WaveformType::Square: source = WaveformAudioSourceType::Square; break;
                case WaveformType::Count: PanicIfReached();
            }
            return (u64)source.tag + 1;
        }

        case InstrumentType::Sampler: {
            if (audio_data_hash_override) return audio_data_hash_override;
            auto sampled_inst = inst.GetFromTag<InstrumentType::Sampler>();
            auto audio_data = sampled_inst->file_for_gui_waveform;
            if (!audio_data) return k_nullopt;
            return audio_data->hash;
        }
    }
    PanicIfReached();
    return k_nullopt;
}

// Look up an AudioData by hash from the instrument's loaded audio_datas.
// Returns nullptr if not found.
static AudioData const* FindAudioDataByHash(Instrument const& inst, u64 hash) {
    if (inst.tag != InstrumentType::Sampler) return nullptr;
    auto sampled_inst = inst.GetFromTag<InstrumentType::Sampler>();
    for (auto const audio_data : sampled_inst->audio_datas)
        if (audio_data && audio_data->hash == hash) return audio_data;
    return nullptr;
}

// The request's table_key and generation are filled in here.
static Optional<ImageID> RequestWaveformImage(WaveformImagesTable& table,
                                              Renderer& renderer,
                                              u64 source_hash,
                                              WaveformImageRender request) {
    request.table_key = TableKey(source_hash, request.size);
    request.generation = table.generation;

    auto& waveform = table.table.FindOrInsertGrowIfNeeded(table.arena, request.table_key, {}).element.data;
    waveform.source_hash = source_hash;
    waveform.last_requested = TimePoint::Now();

    if (!renderer.ImageIdIsValid(waveform.image_id) && !waveform.is_rendering) {
        waveform.is_rendering = true;
        request.instrument.Retain();
        request.ir.Retain();
        auto& pending = NewRequest(table.renders);
        pending.request = request;
        Submit(table.renders, table.thread_pool, pending);
    }

    return waveform.image_id;
}

Optional<ImageID> GetWaveformImage(WaveformImagesTable& table,
                                   Instrument const& inst,
                                   Renderer& renderer,
                                   f32x2 size,
                                   u64 audio_data_hash_override) {
    auto const opt_source_hash = SourceHashForInstrument(inst, audio_data_hash_override);
    if (!opt_source_hash) return k_nullopt;
    auto const source_hash = *opt_source_hash;

    WaveformAudioSource source {WaveformAudioSourceType::Sine};
    switch (inst.tag) {
        case InstrumentType::None: PanicIfReached(); break;

        case InstrumentType::WaveformSynth: {
            switch (inst.Get<WaveformType>()) {
                case WaveformType::Sine: source = WaveformAudioSourceType::Sine; break;
                case WaveformType::WhiteNoiseMono:
                case WaveformType::WhiteNoiseStereo: source = WaveformAudioSourceType::WhiteNoise; break;
                case WaveformType::Triangle: source = WaveformAudioSourceType::Triangle; break;
                case WaveformType::Saw: source = WaveformAudioSourceType::Saw; break;
                case WaveformType::Square: source = WaveformAudioSourceType::Square; break;
                case WaveformType::Count: PanicIfReached();
            }
            break;
        }

        case InstrumentType::Sampler: {
            AudioData const* audio_data = nullptr;
            if (audio_data_hash_override) audio_data = FindAudioDataByHash(inst, audio_data_hash_override);
            if (!audio_data) {
                auto sampled_inst = inst.GetFromTag<InstrumentType::Sampler>();
                audio_data = sampled_inst->file_for_gui_waveform;
            }
            source = audio_data;
            break;
        }
    }

    return RequestWaveformImage(
        table,
        renderer,
        source_hash,
        {
            .source = source,
            .size = UiSize::FromFloat2(size),
            .instrument =
                inst.TryGetOpt<sample_lib_server::ResourcePointer<sample_lib::LoadedInstrument>>().ValueOr(
                    {}),
        });
}

Optional<ImageID> GetWaveformImage(WaveformImagesTable& table,
                                   sample_lib_server::ResourcePointer<sample_lib::LoadedIr> const& ir,
                                   Renderer& renderer,
                                   f32x2 size) {
    return RequestWaveformImage(table,
                                renderer,
                                ir->audio_data->hash,
                                {
                                    .source = ir->audio_data,
                                    .size = UiSize::FromFloat2(size),
                                    .ir = ir,
                                });
}

void StartFrame(WaveformImagesTable& table, Renderer& renderer) {
    while (auto rendered = TryCollect(table.renders, table.thread_pool)) {
        auto const& request = rendered->request;
        if (request.generation != table.generation) continue;
        auto const waveform = table.table.Find(request.table_key);
        if (!waveform || !waveform->is_rendering) continue;
        waveform->is_rendering = false;
        waveform->image_id = CreateImageIdChecked(renderer, rendered->result.Take());
    }
}

// Any render that's still in progress carries on; its result is discarded when it's collected.
static void ReleaseWaveformResources(Renderer& renderer, WaveformImage& waveform) {
    if (waveform.image_id) {
        renderer.DestroyImageID(*waveform.image_id);
        waveform.image_id = k_nullopt;
    }
    waveform.is_rendering = false;
}

void EndFrame(WaveformImagesTable& table, Renderer& renderer, Span<Instrument const*> possible_instruments) {
    // Remove entries that are no longer needed. An entry is kept if it matches a currently loaded
    // instrument's static waveform, OR if it was recently requested (which covers dynamically-selected
    // samples via audio_data_hash_override - these won't match any instrument's static waveform but
    // remain alive while actively displayed). The timeout ensures that waveform images for samples
    // that are no longer being played get cleaned up, bounding memory usage even after large
    // polyphonic passages.
    constexpr f64 k_unrequested_timeout_secs = 15.0;
    table.table.RemoveIf([&](u64 const&, WaveformImage& waveform) {
        bool still_needed = false;
        for (auto const inst : possible_instruments) {
            if (auto const h = SourceHashForInstrument(*inst); h && *h == waveform.source_hash) {
                still_needed = true;
                break;
            }
        }

        bool const timed_out =
            waveform.last_requested && waveform.last_requested.SecondsFromNow() > k_unrequested_timeout_secs;

        if (!still_needed && timed_out) {
            ReleaseWaveformResources(renderer, waveform);
            return true;
        }
        return false;
    });
}

void InvalidateAllWaveformImages(WaveformImagesTable& table, Renderer& renderer) {
    ++table.generation;
    for (auto [_, waveform, _] : table.table)
        ReleaseWaveformResources(renderer, waveform);
}

void Shutdown(WaveformImagesTable& table) {
    Shutdown(table.renders, table.thread_pool);
    table.table.DeleteAll();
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

struct WaveformTestRenderer : Renderer {
    WaveformTestRenderer() : Renderer((TextureHandle)0) {}
    ErrorCodeOr<void> Init(UiSize, void*, void*) override { return k_success; }
    void Deinit() override {}
    void OnResize(UiSize, void*) override {}
    ErrorCodeOr<void> CreateFontTexture(FontAtlas&) override { return k_success; }
    void DestroyFontTexture() override {}
    ErrorCodeOr<TextureHandle> CreateTexture(TexturePixels pixels) override {
        pixels.release(pixels.data, nullptr);
        return (TextureHandle)1;
    }
    void DestroyTexture(TextureHandle&) override {}
    ErrorCodeOr<void> Render(Span<DrawList*>, UiSize, void*, bool) override { return k_success; }
};

TEST_CASE(TestWaveformImages) {
    ThreadPool thread_pool;
    thread_pool.Init("waveforms", 1u);

    WaveformTestRenderer renderer;
    WaveformImagesTable table {
        .thread_pool = thread_pool,
        .renders {
            .policy = AsyncOperationPolicy::Concurrent,
            .work = RenderWaveformImage,
            .wake = []() {},
            .release = ReleaseWaveformImageRender,
        },
    };
    DEFER { Shutdown(table); };

    Array<f32, 256> samples;
    for (auto const [frame_index, sample] : Enumerate(samples))
        sample = 1.0f - ((f32)frame_index / (f32)samples.size);
    AudioData const audio_data {
        .hash = 123,
        .channels = 1,
        .sample_rate = 44100,
        .num_frames = (u32)samples.size,
        .format = AudioSampleFormat::Float32,
        .interleaved_samples = samples.Items().ToByteSpan(),
    };
    sample_lib::Library const library {.file_format_specifics = sample_lib::LuaSpecifics {}};
    sample_lib::ImpulseResponse const ir {.library = library};
    sample_lib::LoadedIr loaded_ir {.ir = ir, .audio_data = &audio_data};
    Atomic<u32> ref_count {1u};
    sample_lib_server::ResourcePointer<sample_lib::LoadedIr> const resource {loaded_ir, ref_count};

    auto const get_image = [&]() { return GetWaveformImage(table, resource, renderer, f32x2 {32, 16}); };
    auto const wait_for_renders = [&]() {
        for (auto node = table.renders.in_flight; node; node = node->next)
            CHECK(node->future.WaitUntilProducerDone(10000u));
    };

    SUBCASE("the IR is kept alive only while its image is being rendered") {
        CHECK(!get_image());
        CHECK(!get_image()); // Doesn't start a second render.
        CHECK_EQ(ref_count.Load(LoadMemoryOrder::Relaxed), 2u);
        wait_for_renders();

        StartFrame(table, renderer);
        CHECK_EQ(ref_count.Load(LoadMemoryOrder::Relaxed), 1u);
        CHECK(renderer.ImageIdIsValid(get_image()));
        CHECK_EQ(table.table.size, 1u);
        CHECK_EQ(ref_count.Load(LoadMemoryOrder::Relaxed), 1u);

        InvalidateAllWaveformImages(table, renderer);
    }

    SUBCASE("a render from before an invalidation is discarded") {
        CHECK(!get_image());
        InvalidateAllWaveformImages(table, renderer);
        wait_for_renders();

        StartFrame(table, renderer);
        CHECK_EQ(ref_count.Load(LoadMemoryOrder::Relaxed), 1u);
        REQUIRE_EQ(table.table.size, 1u);
        for (auto [_, waveform, _] : table.table) {
            CHECK(!waveform.image_id);
            CHECK(!waveform.is_rendering);
        }
    }

    SUBCASE("an entry can expire while its image is being rendered") {
        CHECK(!get_image());
        for (auto [_, waveform, _] : table.table)
            waveform.last_requested = TimePoint::Now() + -60.0;

        EndFrame(table, renderer, {});
        CHECK_EQ(table.table.size, 0u);
        wait_for_renders();

        StartFrame(table, renderer);
        CHECK_EQ(table.table.size, 0u);
        CHECK_EQ(ref_count.Load(LoadMemoryOrder::Relaxed), 1u);
    }

    SUBCASE("shutting down mid-render releases the IR") {
        CHECK(!get_image());
        Shutdown(table);
        CHECK_EQ(ref_count.Load(LoadMemoryOrder::Relaxed), 1u);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterWaveformImagesTests) { REGISTER_TEST(TestWaveformImages); }
