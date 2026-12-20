// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <clap/events.h>
#include <miniaudio.h>
#include <portmidi.h>

#include "foundation/foundation.hpp"
#include "foundation/memory/allocators.hpp"
#include "utils/error_notifications.hpp"
#include "utils/thread_extra/atomic_queue.hpp"

#include "common_infrastructure/persistent_store.hpp"

#include "plugin/plugin/plugin.hpp"

// JACK can change buffer size at runtime and deliver sizes larger than what was reported at init,
// despite miniaudio's noFixedSizedCallback=false. The bound is generous to cover that.
constexpr usize k_max_audio_buffer_frames = 8192;

struct DeviceManagerHostCallbacks {
    void* ctx {};

    // Audio thread.
    bool (*render)(void* ctx,
                   f32* output_interleaved,
                   u32 num_frames,
                   clap_event_midi const* midi_events,
                   u32 num_midi_events) {};

    // Main thread.
    void (*deactivate_for_device_swap)(void* ctx) {};
    void (*activate_after_device_swap)(void* ctx,
                                       f64 sample_rate,
                                       u32 period_frames,
                                       u32 max_block_frames) {};
};

struct DeviceManager {
    struct Audio {
        bool context_initialised = false;
        ma_context context {};

        Span<HostDeviceInfo> devices {};
        Span<ma_device_id> device_ids {};

        Span<HostDeviceInfo> backends {};
        Span<ma_backend> backend_ids {};

        DynamicArray<char> selected_name {Malloc::Instance()};
        DynamicArray<char> selected_backend_name {Malloc::Instance()};

        bool failed = false;

        // Runs the audio thread as normal but sends the output nowhere. Ignores saved selections.
        bool use_null_backend = false;

        // Cross-thread data.
        struct Stream {
            Optional<ma_device> device {};

            Atomic<bool> thread_setup_done {false};
            Atomic<u64> thread_id {};

            Atomic<bool> lost {false};
            Atomic<bool> suppress_stop_notification {false};
        } stream;
    } audio;

    struct Midi {
        struct RawMessage {
            u8 status, data1, data2;
        };

        struct Input {
            PmDeviceID id;
            String name;
            bool is_system_default;
            bool open_failed;
        };

        bool portmidi_initialised = false;

        ArenaAllocator enum_arena {PageAllocator::Instance()};
        Span<Input> inputs {};

        // The names of the inputs that should be open. Until the user changes it, it's whichever input is
        // the system default.
        ArenaAllocator enabled_names_arena {Malloc::Instance()};
        DynamicArray<String> enabled_names {Malloc::Instance()};
        bool enabled_names_chosen_by_user = false;

        // One per unique name: the connected inputs followed by enabled ones that aren't connected.
        DynamicArrayBounded<HostDeviceInfo, 64> devices {};

        bool failed = false;

        // Read by the audio thread; only written before the audio device starts.
        bool force_channel_zero = false;

        bool skip_device_input = false;

        AtomicQueue<RawMessage, 1024> injected {};

        struct Stream {
            // `handle` is mutated on the main thread but read on the audio thread, protected by `state`.
            PortMidiStream* handle {};
            enum class State : u8 { Closed, Open, Reading };
            Atomic<State> state {State::Closed};
            PmDeviceID device_id {}; // Main thread.
        };
        Array<Stream, 16> streams {};
    } midi;

    Atomic<f64> tempo {120.0};

    DeviceManagerHostCallbacks host_callbacks {};

    ArenaAllocator enum_arena {PageAllocator::Instance()};

    enum class PendingCommand : u8 { None, SelectAudio, SetMidiEnabled, SelectBackend, Refresh };
    PendingCommand pending_command = PendingCommand::None;
    u64 pending_id {0}; // 0 = default; resolved against the enumerated lists in PollDeviceChanges.
    bool pending_enabled {};

    ThreadsafeErrorNotifications error_notifications {};

    Optional<persistent_store::Store> store;
};

void InitDevices(DeviceManager& dm, ArenaAllocator& arena);
void DeinitDevices(DeviceManager& dm);

void PollDeviceChanges(DeviceManager& dm);
void SetupHostDeviceCallbacks(FloeClapExtensionHost& ext, DeviceManager& dm);
