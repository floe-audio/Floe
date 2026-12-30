// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sample_preview.hpp"

#include "base/testing/test_framework.hpp"

// Samples are often normalised, and a preview shouldn't startle.
constexpr f32 k_preview_gain = 0.5f;
constexpr f32 k_fade_out_seconds = 0.004f;
constexpr u64 k_playing_bit = 1 << 16;

static void FreeSlot(SamplePreview::Slot& slot) {
    if (slot.frames.size) PageAllocator::Instance().Free(slot.frames.ToByteSpan());
    slot = {};
}

static void FreeSlotsTheAudioThreadHasLetGoOf(SamplePreview& preview) {
    auto const acknowledged = preview.acknowledged_sequence.Load(LoadMemoryOrder::Acquire);
    for (auto& slot : preview.slots)
        if (slot.retired_at_sequence && slot.retired_at_sequence <= acknowledged) FreeSlot(slot);
}

static void SendRequest(SamplePreview& preview, u8 slot_index) {
    ++preview.sequence;
    if (preview.requested_slot != SamplePreview::k_no_slot)
        preview.slots[preview.requested_slot].retired_at_sequence = preview.sequence;
    preview.requested_slot = slot_index;
    preview.request.Store(((u64)preview.sequence << 8) | slot_index, StoreMemoryOrder::Release);
}

Optional<u32> StartSamplePreview(SamplePreview& preview, Span<f32x2> frames, f32 sample_rate) {
    ASSERT(frames.size);
    ASSERT(sample_rate > 0);
    FreeSlotsTheAudioThreadHasLetGoOf(preview);

    for (auto const [slot_index, slot] : Enumerate<u8>(preview.slots)) {
        if (slot.frames.size) continue;
        slot = {.frames = frames, .sample_rate = sample_rate};
        SendRequest(preview, slot_index);
        return preview.sequence;
    }

    PageAllocator::Instance().Free(frames.ToByteSpan());
    return k_nullopt;
}

void StopSamplePreview(SamplePreview& preview) {
    FreeSlotsTheAudioThreadHasLetGoOf(preview);
    if (preview.requested_slot == SamplePreview::k_no_slot) return;
    SendRequest(preview, SamplePreview::k_no_slot);
}

SamplePreviewPlayback GetSamplePreviewPlayback(SamplePreview const& preview, u32 sequence) {
    auto const playback = preview.playback.Load(LoadMemoryOrder::Relaxed);
    auto const playback_sequence = (u32)(playback >> 32);
    if (playback_sequence < sequence) return {.state = SamplePreviewPlaybackState::Pending};
    if (playback_sequence > sequence || !(playback & k_playing_bit))
        return {.state = SamplePreviewPlaybackState::Finished, .progress_01 = 1};
    return {
        .state = SamplePreviewPlaybackState::Playing,
        .progress_01 = (f32)(playback & 0xffff) / 65535.0f,
    };
}

void ResetSamplePreview(SamplePreview& preview) {
    for (auto& slot : preview.slots)
        FreeSlot(slot);
    ++preview.sequence;
    preview.requested_slot = SamplePreview::k_no_slot;
    preview.request.Store(((u64)preview.sequence << 8) | SamplePreview::k_no_slot, StoreMemoryOrder::Release);
    preview.acknowledged_sequence.Store(preview.sequence, StoreMemoryOrder::Release);
    preview.playback.Store((u64)preview.sequence << 32, StoreMemoryOrder::Release);
    preview.audio = {.sequence = preview.sequence};
}

SamplePreview::~SamplePreview() {
    for (auto& slot : slots)
        FreeSlot(slot);
}

bool RenderSamplePreview(SamplePreview& preview, Span<f32x2> output, f32 output_sample_rate) {
    auto& audio = preview.audio;

    {
        auto const request = preview.request.Load(LoadMemoryOrder::Acquire);
        auto const request_sequence = (u32)(request >> 8);
        if (request_sequence != audio.sequence) {
            audio.sequence = request_sequence;
            audio.next_slot = (u8)(request & 0xff);
            audio.switching = true;
        }
    }

    if (audio.slot == SamplePreview::k_no_slot && !audio.switching) return false;

    auto const fade_step = 1.0f / (k_fade_out_seconds * output_sample_rate);

    for (auto& out : output) {
        if (audio.switching) {
            audio.gain -= fade_step;
            if (audio.gain <= 0 || audio.slot == SamplePreview::k_no_slot) {
                audio.slot = audio.next_slot;
                audio.position = 0;
                audio.gain = 1;
                audio.switching = false;
                // Only now is every earlier buffer out of use.
                preview.acknowledged_sequence.Store(audio.sequence, StoreMemoryOrder::Release);
            }
        }
        if (audio.slot == SamplePreview::k_no_slot) break;

        auto const& slot = preview.slots[audio.slot];
        auto const frame_index = (usize)audio.position;
        if (frame_index + 1 >= slot.frames.size) {
            audio.slot = SamplePreview::k_no_slot;
            if (!audio.switching) break;
            continue;
        }
        auto const mix_01 = (f32)(audio.position - (f64)frame_index);
        auto const frame =
            slot.frames[frame_index] + ((slot.frames[frame_index + 1] - slot.frames[frame_index]) * mix_01);
        out += frame * (audio.gain * k_preview_gain);
        audio.position += (f64)slot.sample_rate / (f64)output_sample_rate;
    }

    // A buffer that's only being faded out belongs to an earlier request, which reads as finished.
    auto const playing = audio.slot != SamplePreview::k_no_slot && !audio.switching;
    u64 playback = (u64)audio.sequence << 32;
    if (playing) {
        auto const progress_01 = Clamp01((f32)(audio.position / (f64)preview.slots[audio.slot].frames.size));
        playback |= k_playing_bit | (u64)(progress_01 * 65535.0f);
    }
    preview.playback.Store(playback, StoreMemoryOrder::Relaxed);

    return audio.slot != SamplePreview::k_no_slot || audio.switching;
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

static Span<f32x2> TestFrames(usize num_frames, f32 value) {
    auto const frames = PageAllocator::Instance().Alloc<f32x2>(num_frames);
    Fill(frames, f32x2 {value, value});
    return frames;
}

TEST_CASE(TestSamplePreview) {
    constexpr f32 k_sample_rate = 48000;
    SamplePreview preview {};
    Array<f32x2, 256> block;
    auto const render = [&]() {
        Fill(block, f32x2 {});
        return RenderSamplePreview(preview, block, k_sample_rate);
    };

    SUBCASE("nothing requested renders nothing") {
        CHECK(!render());
        CHECK(All(block[0] == 0));
    }

    SUBCASE("plays to the end, then reports finished") {
        auto const sequence = StartSamplePreview(preview, TestFrames(300, 1.0f), k_sample_rate);
        REQUIRE(sequence);
        CHECK(GetSamplePreviewPlayback(preview, *sequence).state == SamplePreviewPlaybackState::Pending);

        CHECK(render());
        CHECK_APPROX_EQ(block[10][0], 0.5f, 0.0001f);
        auto const playback = GetSamplePreviewPlayback(preview, *sequence);
        CHECK(playback.state == SamplePreviewPlaybackState::Playing);
        CHECK_APPROX_EQ(playback.progress_01, 256.0f / 300.0f, 0.01f);

        CHECK(!render());
        CHECK_APPROX_EQ(block[10][0], 0.5f, 0.0001f);
        CHECK(All(block[100] == 0));
        CHECK(GetSamplePreviewPlayback(preview, *sequence).state == SamplePreviewPlaybackState::Finished);
    }

    SUBCASE("a file at half the output rate takes twice as long") {
        auto const sequence = StartSamplePreview(preview, TestFrames(256, 1.0f), k_sample_rate / 2);
        REQUIRE(sequence);
        CHECK(render());
        CHECK_APPROX_EQ(GetSamplePreviewPlayback(preview, *sequence).progress_01, 0.5f, 0.01f);
    }

    SUBCASE("stopping fades out rather than cutting") {
        auto const sequence = StartSamplePreview(preview, TestFrames(4096, 1.0f), k_sample_rate);
        REQUIRE(sequence);
        CHECK(render());
        StopSamplePreview(preview);
        CHECK(!render());
        CHECK(block[0][0] < 0.5f);
        CHECK(block[0][0] > 0.4f);
        CHECK(block[100][0] < block[50][0]);
        CHECK(All(block[255] == 0));
        CHECK(GetSamplePreviewPlayback(preview, *sequence).state == SamplePreviewPlaybackState::Finished);
    }

    SUBCASE("a buffer is kept until the audio thread has moved on from it") {
        auto const first = StartSamplePreview(preview, TestFrames(4096, 1.0f), k_sample_rate);
        REQUIRE(first);
        CHECK(render());

        auto const second = StartSamplePreview(preview, TestFrames(4096, -1.0f), k_sample_rate);
        REQUIRE(second);
        CHECK(preview.slots[0].frames.size != 0);
        CHECK(preview.slots[1].frames.size != 0);

        CHECK(render());
        CHECK(block[0][0] > 0);
        CHECK(block[255][0] < 0);
        CHECK(GetSamplePreviewPlayback(preview, *first).state == SamplePreviewPlaybackState::Finished);
        CHECK(GetSamplePreviewPlayback(preview, *second).state == SamplePreviewPlaybackState::Playing);

        StopSamplePreview(preview);
        CHECK_EQ(preview.slots[0].frames.size, 0uz);
        CHECK(preview.slots[1].frames.size != 0);
    }

    SUBCASE("with no audio thread running, starting stops being possible rather than piling up") {
        for (auto const _ : Range(SamplePreview::k_num_slots))
            CHECK(StartSamplePreview(preview, TestFrames(64, 1.0f), k_sample_rate));
        CHECK(!StartSamplePreview(preview, TestFrames(64, 1.0f), k_sample_rate));

        ResetSamplePreview(preview);
        CHECK(!render());
        CHECK(StartSamplePreview(preview, TestFrames(64, 1.0f), k_sample_rate));
    }

    return k_success;
}

TEST_REGISTRATION(RegisterSamplePreviewTests) { REGISTER_TEST(TestSamplePreview); }
