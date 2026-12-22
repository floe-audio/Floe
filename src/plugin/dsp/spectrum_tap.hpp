// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/threading.hpp"

// Gives the GUI the most recent audio at some point in the signal chain, mixed to mono. The reader can catch
// a sample being overwritten, which is harmless for a visualisation.
struct SpectrumTap {
    static constexpr u32 k_capacity = 16384;
    static_assert(IsPowerOfTwo(k_capacity));

    // audio thread. For writing a block frame-by-frame as it's processed.
    struct BlockWriter {
        ALWAYS_INLINE void Add(f32x2 frame) {
            if (!tap) return;
            tap->samples[index++ % k_capacity].Store((frame.x + frame.y) * 0.5f, StoreMemoryOrder::Relaxed);
        }
        void Finish() {
            if (tap) tap->write_index.Store(index, StoreMemoryOrder::Release);
        }

        SpectrumTap* tap; // null if inactive
        u32 index;
    };

    // audio thread
    BlockWriter BeginBlock(usize num_frames, f32 sample_rate_hz) {
        auto const remaining = frames_until_inactive.Load(LoadMemoryOrder::Relaxed);
        if (remaining <= 0) return {};
        frames_until_inactive.Store(remaining - (s32)num_frames, StoreMemoryOrder::Relaxed);
        sample_rate.Store(sample_rate_hz, StoreMemoryOrder::Relaxed);
        return {.tap = this, .index = write_index.Load(LoadMemoryOrder::Relaxed)};
    }

    // audio thread
    void Write(Span<f32x2 const> frames, f32 sample_rate_hz) {
        auto writer = BeginBlock(frames.size, sample_rate_hz);
        if (!writer.tap) return;
        for (auto const& frame : frames)
            writer.Add(frame);
        writer.Finish();
    }

    // GUI thread. Writing is skipped unless this keeps being called, so an unseen graph costs nothing.
    void KeepActive() { frames_until_inactive.Store(48000, StoreMemoryOrder::Relaxed); }

    // GUI thread
    void ReadLatest(Span<f32> out) const {
        ASSERT(out.size <= k_capacity);
        auto const start = write_index.Load(LoadMemoryOrder::Acquire) - (u32)out.size;
        for (auto const offset : Range((u32)out.size))
            out[offset] = samples[(start + offset) % k_capacity].Load(LoadMemoryOrder::Relaxed);
    }

    Array<Atomic<f32>, k_capacity> samples {};
    Atomic<u32> write_index {0};
    Atomic<s32> frames_until_inactive {0};
    Atomic<f32> sample_rate {48000.0f};
};

struct EqSpectrumTaps {
    SpectrumTap pre {};
    SpectrumTap post {};
};
