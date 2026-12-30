// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "preset_render.hpp"

#include <clap/events.h>
#include <clap/process.h>

#include "base/os/filesystem.hpp"
#include "base/testing/test_framework.hpp"

#include "shared/state/state_coding.hpp"
#include "shared/state/state_snapshot.hpp"

#include "dsp/scoped_fp_environment.hpp"
#include "processor/processor.hpp"

constexpr f32 k_note_seconds = 3;
constexpr f32 k_max_seconds = 6;
constexpr f32 k_end_fade_seconds = 0.5f;
constexpr f32 k_silence_amp = 0.001f;
constexpr f32 k_note_velocity = 0.8f;
constexpr u7 k_preferred_note = 60;
constexpr u32 k_render_block_size = 512;

struct PresetResources {
    ~PresetResources() {
        for (auto& r : results)
            r.Release();
    }

    BoundedArray<sample_lib_server::LoadResult, k_num_layers + 1> results {};
    Array<Instrument, k_num_layers> instruments {InstrumentType::None,
                                                 InstrumentType::None,
                                                 InstrumentType::None}; // Not retained.
    sample_lib_server::ResourcePointer<sample_lib::LoadedIr> ir {}; // Not retained.
};

// False if cancelled, or if anything couldn't be loaded.
static bool
LoadResources(PresetRenderOptions const& options, StateSnapshot const& state, PresetResources& out) {
    using namespace sample_lib_server;

    // A preview that can't be made isn't worth telling the user about.
    ThreadsafeErrorNotifications unreported_errors {};
    Semaphore result_added {};
    auto& server = options.sample_library_server;
    auto& channel = OpenAsyncCommsChannel(server,
                                          {
                                              .error_notifications = unreported_errors,
                                              .result_added_callback = [&]() { result_added.Signal(); },
                                              .library_changed_callback = [](sample_lib::LibraryId) {},
                                          });
    DEFER { CloseAsyncCommsChannel(server, channel); };

    Array<Optional<RequestId>, k_num_layers> layer_requests {};
    usize num_requests = 0;
    for (auto const [layer_index, id] : Enumerate<u32>(state.inst_ids)) {
        switch (id.tag) {
            case InstrumentType::None: break;
            case InstrumentType::WaveformSynth: out.instruments[layer_index] = id.Get<WaveformType>(); break;
            case InstrumentType::Sampler:
                layer_requests[layer_index] =
                    SendAsyncLoadRequest(server,
                                         channel,
                                         LoadRequestInstrumentIdWithLayer {
                                             .id = id.Get<sample_lib::InstrumentId>(),
                                             .layer_index = layer_index,
                                         });
                ++num_requests;
                break;
        }
    }
    if (state.ir_id) {
        SendAsyncLoadRequest(server, channel, *state.ir_id);
        ++num_requests;
    }

    while (out.results.size != num_requests) {
        if (options.is_cancelled()) return false;
        constexpr u64 k_cancellation_poll_microseconds = 10 * 1000;
        result_added.TimedWait(k_cancellation_poll_microseconds);

        while (auto const result = channel.results.TryPop()) {
            Append(out.results, *result);
            if (auto const ir = result->TryExtract<ResourcePointer<sample_lib::LoadedIr>>()) {
                out.ir = *ir;
            } else if (auto const inst =
                           result->TryExtract<ResourcePointer<sample_lib::LoadedInstrument>>()) {
                for (auto const layer_index : Range(k_num_layers))
                    if (layer_requests[layer_index] == result->id) out.instruments[layer_index] = *inst;
            } else {
                return false;
            }
        }
    }

    return true;
}

static bool
LayerPlaysNote(StateSnapshot const& state, Instrument const& instrument, u8 layer_index, u7 note) {
    auto const param = [&](LayerParamIndex index) {
        return (int)Round(state.LinearParam(ParamIndexFromLayerParamIndex(layer_index, index)));
    };
    if (note < param(LayerParamIndex::KeyRangeLow) || note > param(LayerParamIndex::KeyRangeHigh))
        return false;

    switch (instrument.tag) {
        case InstrumentType::None: return false;
        case InstrumentType::WaveformSynth: return true;
        case InstrumentType::Sampler: {
            auto const transposed_note = (int)note + param(LayerParamIndex::MidiTranspose);
            if (transposed_note < 0 || transposed_note > 127) return false;
            auto const& loaded =
                *instrument.Get<sample_lib_server::ResourcePointer<sample_lib::LoadedInstrument>>();
            for (auto const& region : loaded.instrument.regions)
                if (region.trigger.trigger_event == sample_lib::TriggerEvent::NoteOn &&
                    region.trigger.key_range.Contains((u8)transposed_note) &&
                    region.trigger.velocity_range.Contains((u16)(k_note_velocity * 999)))
                    return true;
            return false;
        }
    }
    return false;
}

// The note that the most layers respond to, as close as possible to the middle of the keyboard: presets can
// be split across the keyboard, or not cover all of it.
static u7 NoteToPlay(StateSnapshot const& state, Span<Instrument const> instruments) {
    u7 best_note = k_preferred_note;
    u32 most_layers = 0;
    int closest_distance = 0;
    for (auto const note : Range<u8>(128)) {
        u32 num_layers = 0;
        for (auto const [layer_index, instrument] : Enumerate<u8>(instruments))
            if (LayerPlaysNote(state, instrument, layer_index, (u7)note)) ++num_layers;
        auto const distance = Abs((int)note - (int)k_preferred_note);
        if (num_layers > most_layers || (num_layers == most_layers && distance < closest_distance)) {
            best_note = (u7)note;
            most_layers = num_layers;
            closest_distance = distance;
        }
    }
    return most_layers ? best_note : k_preferred_note;
}

struct IgnoringListener final : ProcessorListener {
    void OnProcessorChange(ChangeFlags) override {}
    void OnParamChange(ParamChange, ParamIndex) override {}
};

static clap_host const k_offline_host {
    .clap_version = CLAP_VERSION,
    .host_data = nullptr,
    .name = "Floe offline render",
    .vendor = FLOE_VENDOR,
    .url = "",
    .version = "1",
    .get_extension = [](clap_host const*, char const*) -> void const* { return nullptr; },
    .request_restart = [](clap_host const*) {},
    .request_process = [](clap_host const*) {},
    .request_callback = [](clap_host const*) {},
};

static clap_event_note NoteEventAt(u32 block_frame, u16 type, u7 note) {
    return {
        .header =
            {
                .size = sizeof(clap_event_note),
                .time = block_frame,
                .space_id = CLAP_CORE_EVENT_SPACE_ID,
                .type = type,
                .flags = 0,
            },
        .note_id = -1,
        .port_index = 0,
        .channel = 0,
        .key = note,
        .velocity = (f64)k_note_velocity,
    };
}

// Gives the number of frames that were rendered, or nullopt if cancelled.
static Optional<usize>
RenderNote(AudioProcessor& processor, u7 note, Span<f32x2> frames, FunctionRef<bool()> is_cancelled) {
    auto const note_off_frame = (usize)(k_note_seconds * processor.audio_processing_context.sample_rate);
    ASSERT(note_off_frame < frames.size);

    clap_output_events const out_events {
        .ctx = nullptr,
        .try_push = [](clap_output_events const*, clap_event_header const*) { return true; },
    };

    using Events = BoundedArray<clap_event_note, 2>;
    alignas(16) Array<f32, k_render_block_size> left;
    alignas(16) Array<f32, k_render_block_size> right;

    for (usize pos = 0; pos < frames.size;) {
        if (is_cancelled()) return k_nullopt;

        auto const block_size = (u32)Min<usize>(k_render_block_size, frames.size - pos);

        Events events {};
        if (pos == 0) Append(events, NoteEventAt(0, CLAP_EVENT_NOTE_ON, note));
        if (note_off_frame >= pos && note_off_frame < pos + block_size)
            Append(events, NoteEventAt((u32)(note_off_frame - pos), CLAP_EVENT_NOTE_OFF, note));
        clap_input_events const in_events {
            .ctx = &events,
            .size = [](clap_input_events const* e) { return (u32)((Events const*)e->ctx)->size; },
            .get = [](clap_input_events const* e, u32 index) -> clap_event_header const* {
                return &(*(Events const*)e->ctx)[index].header;
            },
        };

        Array<f32*, 2> channels {left.data, right.data};
        clap_audio_buffer output {.data32 = channels.data, .channel_count = 2};
        auto const status = Process(processor,
                                    clap_process {
                                        .steady_time = (s64)pos,
                                        .frames_count = block_size,
                                        .transport = nullptr,
                                        .audio_inputs = nullptr,
                                        .audio_outputs = &output,
                                        .audio_inputs_count = 0,
                                        .audio_outputs_count = 1,
                                        .in_events = &in_events,
                                        .out_events = &out_events,
                                    });
        if (status == CLAP_PROCESS_ERROR) return k_nullopt;

        for (auto const frame : Range(block_size))
            frames[pos + frame] = {left[frame], right[frame]};
        pos += block_size;

        auto const finished = status == CLAP_PROCESS_SLEEP && pos > note_off_frame;
        if (finished) return pos;
    }
    return frames.size;
}

static usize SizeWithoutTrailingSilence(Span<f32x2 const> frames) {
    auto size = frames.size;
    while (size && All(Abs(frames[size - 1]) < k_silence_amp))
        --size;
    return size;
}

Optional<PresetRender> RenderPreset(String preset_path, PresetRenderOptions const& options) {
    ZoneScoped;
    Arena scratch_arena {PageAllocator::Instance(), Kb(16)};
    auto const outcome = LoadPresetFile(preset_path, scratch_arena);
    if (outcome.HasError()) return k_nullopt;
    return RenderState(outcome.Value(), options);
}

StateSnapshot StateForInstrument(sample_lib::InstrumentId const& id) {
    auto state = DefaultStateSnapshot();
    state.inst_ids[0] = id;
    return state;
}

Optional<PresetRender> RenderState(StateSnapshot const& state, PresetRenderOptions const& options) {
    ZoneScoped;
    ASSERT(options.sample_rate > 0);

    // Declared before the processor because the processor uses them until it's destroyed.
    PresetResources resources {};
    if (!LoadResources(options, state, resources)) return k_nullopt;

    IgnoringListener listener {};
    // Default settings rather than the user's: a reset keyswitch, for example, could swallow our note.
    auto& processor =
        *PageAllocator::Instance().New<AudioProcessor>(k_offline_host, listener, AudioProcessorOptions {});
    DEFER { PageAllocator::Instance().Delete(&processor); };

    ScopedFloatingPointEnvironment const fp_environment {{.mask_exceptions = true}};

    {
        ScopedPrivateMainThread const private_main_thread {};
        for (auto const [layer_index, instrument] : Enumerate<u32>(resources.instruments))
            SetInstrument(processor, layer_index, instrument, {});
        if (resources.ir)
            SetConvolutionIrAudioData(processor, resources.ir->audio_data, resources.ir->ir.audio_props);
        ApplyState(processor, state, StateSource::PresetFile);
        // Activating applies everything above at once, so there's no fade between states to wait for.
        Activate(processor,
                 {
                     .sample_rate = (f64)options.sample_rate,
                     .min_block_size = 1,
                     .max_block_size = k_render_block_size,
                 });
    }

    auto const max_frames = (usize)(k_max_seconds * options.sample_rate);
    auto const buffer = PageAllocator::Instance().Alloc<f32x2>(max_frames);
    DEFER { PageAllocator::Instance().Free(buffer.ToByteSpan()); };

    auto const num_rendered =
        RenderNote(processor, NoteToPlay(state, resources.instruments), buffer, options.is_cancelled);
    if (!num_rendered) return k_nullopt;

    // Long tails are cut short.
    if (*num_rendered == max_frames) {
        auto const num_fade_frames = (usize)(k_end_fade_seconds * options.sample_rate);
        for (auto const frame : Range(num_fade_frames))
            buffer[max_frames - 1 - frame] *= (f32)frame / (f32)num_fade_frames;
    }

    auto const audible = buffer.SubSpan(0, SizeWithoutTrailingSilence(buffer.SubSpan(0, *num_rendered)));
    if (!audible.size) return k_nullopt;
    return PresetRender {
        .frames = PageAllocator::Instance().Clone(audible),
        .sample_rate = options.sample_rate,
    };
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

TEST_CASE(TestRenderPreset) {
    ThreadPool thread_pool;
    thread_pool.Init("render-test", 2u);
    ThreadsafeErrorNotifications error_notifications {};
    sample_lib_server::Server server {thread_pool, k_nullopt, error_notifications};
    sample_lib_server::SetExtraScanFolders(
        server,
        Array {(String)path::Join(tester.scratch_arena,
                                  Array {TestFilesFolder(tester), tests::k_libraries_test_files_subdir})});

    auto const save_preset = [&](StateSnapshot const& state) {
        auto const path = (String)
            Format(tester.scratch_arena, "{}{}", tests::TempFilename(tester), FLOE_PRESET_FILE_EXTENSION);
        REQUIRE(SavePresetFile(path, state, false).Succeeded());
        return path;
    };

    // On another thread because this one is the main thread.
    auto const render = [&](String path, FunctionRef<bool()> is_cancelled) {
        Optional<PresetRender> result {};
        Thread thread;
        thread.Start(
            [&]() {
                result = RenderPreset(path,
                                      {
                                          .sample_library_server = server,
                                          .sample_rate = 44100,
                                          .is_cancelled = is_cancelled,
                                      });
            },
            "render");
        thread.Join();
        return result;
    };
    auto const never_cancelled = []() { return false; };

    auto const free_render = [](Optional<PresetRender> const& r) {
        if (r) PageAllocator::Instance().Free(r->frames.ToByteSpan());
    };

    auto const single_sample = sample_lib::InstrumentId {
        .library = sample_lib::IdFromAuthorAndName("Tester", "Test Lua"),
        .inst_id = "Single Sample",
    };

    SUBCASE("a waveform preset sounds, and sounds the same every time") {
        auto state = DefaultStateSnapshot();
        state.inst_ids[0] = WaveformType::Sine;
        auto const path = save_preset(state);

        auto const first = render(path, never_cancelled);
        DEFER { free_render(first); };
        REQUIRE(first);
        CHECK(first->frames.size > (usize)(2.9f * 44100));
        CHECK(first->frames.size <= (usize)(k_max_seconds * 44100));

        auto const second = render(path, never_cancelled);
        DEFER { free_render(second); };
        REQUIRE(second);
        REQUIRE_EQ(first->frames.size, second->frames.size);
        CHECK(first->frames.ToByteSpan() == second->frames.ToByteSpan());
    }

    SUBCASE("samples are loaded from their library") {
        auto state = DefaultStateSnapshot();
        state.inst_ids[1] = single_sample;
        auto const result = render(save_preset(state), never_cancelled);
        DEFER { free_render(result); };
        REQUIRE(result);
        CHECK(result->frames.size);
    }

    SUBCASE("a layer that doesn't cover the middle of the keyboard is still heard") {
        auto state = DefaultStateSnapshot();
        state.inst_ids[0] = WaveformType::Sine;
        state.LinearParam(ParamIndexFromLayerParamIndex(0, LayerParamIndex::KeyRangeHigh)) = 40;
        CHECK_EQ(NoteToPlay(state, Array<Instrument, 1> {WaveformType::Sine}), 40);
        auto const result = render(save_preset(state), never_cancelled);
        DEFER { free_render(result); };
        CHECK(result);
    }

    SUBCASE("an instrument on its own") {
        auto const path = save_preset(StateForInstrument(single_sample));
        auto const result = render(path, never_cancelled);
        DEFER { free_render(result); };
        CHECK(result);
    }

    SUBCASE("nothing to hear gives nothing") {
        CHECK(!render(save_preset(DefaultStateSnapshot()), never_cancelled));
    }

    SUBCASE("a missing library gives nothing") {
        auto state = DefaultStateSnapshot();
        state.inst_ids[0] = WaveformType::Sine;
        state.inst_ids[1] = sample_lib::InstrumentId {
            .library = sample_lib::IdFromAuthorAndName("Nobody", "Not Installed"),
            .inst_id = "Missing",
        };
        CHECK(!render(save_preset(state), never_cancelled));
    }

    SUBCASE("a missing file gives nothing") { CHECK(!render(tests::TempFilename(tester), never_cancelled)); }

    SUBCASE("cancelling stops it") {
        auto state = DefaultStateSnapshot();
        state.inst_ids[0] = single_sample;
        CHECK(!render(save_preset(state), []() { return true; }));

        state.inst_ids[0] = WaveformType::Sine;
        u32 num_polls = 0;
        CHECK(!render(save_preset(state), [&]() { return ++num_polls == 10; }));
        CHECK_EQ(num_polls, 10u);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterPresetRenderTests) { REGISTER_TEST(TestRenderPreset); }
