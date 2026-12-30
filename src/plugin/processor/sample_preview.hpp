// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/threading.hpp"

// Plays one piece of audio straight to the output, so that a sound can be heard from a browser without
// loading it. Nothing shapes it: no layers, effects or master volume.
//
// The main thread hands over whole buffers and keeps owning them. A buffer is freed only once the audio
// thread has acknowledged a later request, which it does when it has let go of every earlier buffer.
struct SamplePreview {
    static constexpr u8 k_num_slots = 4;
    static constexpr u8 k_no_slot = 0xff;

    struct Slot {
        Span<f32x2> frames {}; // From the PageAllocator.
        f32 sample_rate {};
        u32 retired_at_sequence {}; // Main-thread. Zero while it's the one requested, or empty.
    };

    struct AudioThreadState {
        u32 sequence {};
        u8 slot {k_no_slot};
        u8 next_slot {k_no_slot};
        bool switching {};
        f64 position {};
        f32 gain {};
    };

    ~SamplePreview();

    // Written by the main thread while the audio thread can't be using them.
    Array<Slot, k_num_slots> slots {};

    // Main-thread.
    u32 sequence {};
    u8 requested_slot {k_no_slot};

    Atomic<u64> request {k_no_slot}; // Sequence in the upper bits, slot in the lowest byte.
    Atomic<u32> acknowledged_sequence {};
    Atomic<u64> playback {}; // Sequence in the upper half, then a playing bit and 16 bits of progress.

    AudioThreadState audio {};
};

enum class SamplePreviewPlaybackState : u8 { Pending, Playing, Finished };

struct SamplePreviewPlayback {
    SamplePreviewPlaybackState state {};
    f32 progress_01 {};
};

// Takes ownership of frames, which must be from the PageAllocator. Gives the sequence to ask about playback
// with, or nothing if too many earlier buffers are still waiting to be let go of by the audio thread.
// [main-thread]
Optional<u32> StartSamplePreview(SamplePreview& preview, Span<f32x2> frames, f32 sample_rate);

// [main-thread]
void StopSamplePreview(SamplePreview& preview);

// [main-thread]
SamplePreviewPlayback GetSamplePreviewPlayback(SamplePreview const& preview, u32 sequence);

// Frees everything.
// [main-thread, while the audio thread isn't processing]
void ResetSamplePreview(SamplePreview& preview);

// Adds to output. False when there's nothing playing.
// [audio-thread]
bool RenderSamplePreview(SamplePreview& preview, Span<f32x2> output, f32 output_sample_rate);
