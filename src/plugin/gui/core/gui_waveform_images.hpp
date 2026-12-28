// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "base/os/misc.hpp"
#include "base/threading/async_operation.hpp"

#include "gui/framework/image.hpp"
#include "gui/framework/renderer.hpp"
#include "processor/sample_processing.hpp"
#include "servers/sample_library_server.hpp"

struct WaveformImageRender {
    u64 table_key {};
    u32 generation {};
    WaveformAudioSource source {WaveformAudioSourceType::Sine};
    UiSize size {};

    // Whichever of these owns the audio data, if any. Retained for as long as the request exists.
    sample_lib_server::ResourcePointer<sample_lib::LoadedInstrument> instrument {};
    sample_lib_server::ResourcePointer<sample_lib::LoadedIr> ir {};
};

OwnedImageBytes RenderWaveformImage(WaveformImageRender const& request);
void ReleaseWaveformImageRender(WaveformImageRender const& request);

struct WaveformImage {
    Optional<ImageID> image_id {};
    bool is_rendering {};
    u64 source_hash {};
    TimePoint last_requested {};
};

struct WaveformImagesTable {
    ThreadPool& thread_pool;
    AsyncOperation<WaveformImageRender, OwnedImageBytes> renders;
    Arena arena {PageAllocator::Instance()};
    HashTable<u64, WaveformImage> table {};

    // Incremented on invalidation. Renders that were requested before it are discarded.
    u32 generation {};
};

// When audio_data_hash_override is non-zero and the instrument is a sampler, the waveform image is
// generated from the AudioData matching this hash (looked up from the instrument's audio_datas)
// instead of the instrument's statically-chosen file_for_gui_waveform. This is used to display the
// waveform of the last-played sample.
Optional<ImageID> GetWaveformImage(WaveformImagesTable& table,
                                   Instrument const& inst,
                                   Renderer& renderer,
                                   f32x2 size,
                                   u64 audio_data_hash_override = 0);

Optional<ImageID> GetWaveformImage(WaveformImagesTable& table,
                                   sample_lib_server::ResourcePointer<sample_lib::LoadedIr> const& ir,
                                   Renderer& renderer,
                                   f32x2 size);

void StartFrame(WaveformImagesTable& table, Renderer& renderer);
void EndFrame(WaveformImagesTable& table, Renderer& renderer, Span<Instrument const*> possible_instruments);
void InvalidateAllWaveformImages(WaveformImagesTable& table, Renderer& renderer);
void Shutdown(WaveformImagesTable& table);
