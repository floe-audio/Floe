// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "base/foundation/foundation.hpp"
#include "base/threading/async_operation.hpp"
#include "base/threading/thread_pool.hpp"

#include "shared/sample_library/sample_library.hpp"
#include "shared/state/instrument.hpp"

#include "servers/sample_library_server.hpp"

struct AudioProcessor;

// Pictures of what a browser item sounds like, made without loading the item: one audio file is decoded, or
// an instrument or preset is rendered playing a note, on a worker thread and reduced to a few kilobytes
// describing its shape. The audio itself isn't kept.

enum class ItemPreviewSourceType : u8 { None, LibraryFile, Waveform, Instrument, Preset };

struct ItemPreviewSource {
    ItemPreviewSourceType type {};
    sample_lib::LibraryId library {}; // LibraryFile, Instrument.
    // LibraryFile, Preset. For Instrument it's the instrument's ID. Only needs to last for the call it's
    // passed to.
    String path {};
    WaveformType waveform {}; // Waveform.
    u64 content_hash {}; // Preset. Presets get saved over, which makes them a different sound.
};

struct ItemPreviewShape {
    static constexpr usize k_num_row_peaks = 32;
    static constexpr usize k_num_columns = 96;
    static constexpr usize k_num_bands = 32;

    // Loudest level in each slice of time, as a fraction of the file's own peak so that quiet files still
    // show their shape.
    Array<u8, k_num_row_peaks> row_peaks {};
    Array<u8, k_num_columns> peaks {};

    // A spectrogram: for each slice of time, the level in each frequency band, low to high.
    Array<Array<u8, k_num_bands>, k_num_columns> bands {};

    f32 seconds {};
};

ItemPreviewShape AnalyseAudioForPreview(Span<f32 const> mono_samples, f32 sample_rate);

// Work belongs to a generation, and is cancelled by moving on to the next one.
struct ItemPreviewCancellation {
    bool IsCancelled() const {
        return current_generation && current_generation->Load(LoadMemoryOrder::Relaxed) != generation;
    }
    Atomic<u32> const* current_generation {}; // Null if it can't be cancelled.
    u32 generation {};
};

struct ItemPreviewAnalysis {
    u64 key {};
    ItemPreviewSource source {};
    sample_lib_server::Server* server {};
    ItemPreviewCancellation cancellation {};
};

Optional<ItemPreviewShape> RunItemPreviewAnalysis(ItemPreviewAnalysis const& request);

struct ItemPreview {
    enum class Status : u8 { Waiting, Analysing, Ready, Failed };
    Status status {};
    ItemPreviewShape shape {};
};

// Auditioning: hearing an item without loading it. The file is decoded, or the item rendered, on a worker
// thread and handed to the processor's SamplePreview, which plays it as it is.

struct ItemAuditionAudio {
    Span<f32x2> frames {}; // From the PageAllocator.
    f32 sample_rate {};
};

struct ItemAuditionDecode {
    u64 key {};
    ItemPreviewSource source {};
    sample_lib_server::Server* server {};
    f32 render_sample_rate {};
    ItemPreviewCancellation cancellation {};
    ItemAuditionAudio* audio {}; // Filled in by the worker.
};

bool DecodeItemForAudition(ItemAuditionDecode const& request);
void ReleaseItemAuditionDecode(ItemAuditionDecode const& request);

enum class ItemAuditionState : u8 { Idle, Loading, Playing };

struct ItemAudition {
    ItemAuditionState state {};
    f32 progress_01 {};
};

struct ItemPreviewsTable {
    ThreadPool& thread_pool;
    sample_lib_server::Server& server;
    AsyncOperation<ItemPreviewAnalysis, Optional<ItemPreviewShape>> analyses;
    Arena arena {PageAllocator::Instance()};
    HashTable<u64, ItemPreview*> table {};
    u32 num_analysing {}; // Not including renders.
    u32 num_analysing_renders {};
    Atomic<u32> analyses_generation {};
    Atomic<u32> auditions_generation {};

    // A render waits for its samples to load on thread_pool, so it can't run there itself. Every
    // audition runs here too, with a thread to spare so that it doesn't wait for the analysis of a render.
    // The threads are started when they're first needed.
    ThreadPool render_thread_pool {};
    bool render_threads_started {};

    AudioProcessor* processor {}; // Null if there's nothing to audition through.
    AsyncOperation<ItemAuditionDecode, bool> decodes;
    ItemAuditionState audition_state {};
    u64 audition_key {};
    u32 audition_sequence {};
    bool audition_kept_alive {};
};

// Null until the shape is ready, or if it never will be. Asking is what starts the analysis, so only ask for
// items that are on screen.
ItemPreviewShape const* GetItemPreviewShape(ItemPreviewsTable& table, ItemPreviewSource const& source);

void StartFrame(ItemPreviewsTable& table);
void Shutdown(ItemPreviewsTable& table);

ItemAudition GetItemAudition(ItemPreviewsTable const& table, ItemPreviewSource const& source);
bool IsAuditioning(ItemPreviewsTable const& table);
void StartItemAudition(ItemPreviewsTable& table, ItemPreviewSource const& source);
void StopItemAudition(ItemPreviewsTable& table);
void ToggleItemAudition(ItemPreviewsTable& table, ItemPreviewSource const& source);

// An audition stops by itself on the first frame that nothing calls this: whatever offers auditioning calls
// it for as long as it's showing.
void KeepItemAuditionAlive(ItemPreviewsTable& table);
