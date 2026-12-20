// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "standalone_device_manager.hpp"

#include "foundation/memory/allocators.hpp"
#include "utils/logger/logger.hpp"

#include "common_infrastructure/error_reporting.hpp"

constexpr persistent_store::Id k_audio_device_store_key = HashFnv1a("standalone-audio-output-device");
// A single value: the enabled names separated by newlines. Only exists once the user has chosen.
constexpr persistent_store::Id k_midi_inputs_store_key = HashFnv1a("standalone-midi-enabled-inputs");
constexpr persistent_store::Id k_audio_backend_store_key = HashFnv1a("standalone-audio-backend");

constexpr u64 k_audio_error_id = HashFnv1a("standalone-audio-error");
constexpr u64 k_midi_error_id = HashFnv1a("standalone-midi-error");

static void ReportAudioError(DeviceManager& dm, String selected_name, String cause) {
    ASSERT(g_is_logical_main_thread);
    dm.audio.failed = true;
    if (auto* item = dm.error_notifications.BeginWriteError(k_audio_error_id)) {
        WriteAdvanceTruncating(item->title, "Audio device unavailable"_s);
        if (selected_name.size)
            fmt::FormatAdvanceTruncating(item->message,
                                         "Could not open audio device \"{}\". {}",
                                         selected_name,
                                         cause);
        else
            fmt::FormatAdvanceTruncating(item->message, "Could not open the default audio device. {}", cause);
        ThreadsafeErrorNotifications::EndWriteError(*item);
    }
}

static void ClearAudioError(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    dm.audio.failed = false;
    dm.error_notifications.RemoveError(k_audio_error_id);
}

static void ReportMidiError(DeviceManager& dm, String input_name, String cause) {
    ASSERT(g_is_logical_main_thread);
    if (auto* item = dm.error_notifications.BeginWriteError(k_midi_error_id)) {
        WriteAdvanceTruncating(item->title, "MIDI input unavailable"_s);
        if (input_name.size)
            fmt::FormatAdvanceTruncating(item->message,
                                         "Could not open MIDI input \"{}\". {}",
                                         input_name,
                                         cause);
        else
            fmt::FormatAdvanceTruncating(item->message, "MIDI inputs can't be used. {}", cause);
        ThreadsafeErrorNotifications::EndWriteError(*item);
    }
}

static void ClearMidiError(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    dm.error_notifications.RemoveError(k_midi_error_id);
}

static void
AudioCallback(ma_device* device, void* output_buffer, void const* input, ma_uint32 num_buffer_frames) {
    (void)input;
    auto* dm = (DeviceManager*)device->pUserData;
    if (!dm) return;

    using MidiState = DeviceManager::Midi::Stream::State;

    if (!dm->audio.stream.thread_setup_done.Load(LoadMemoryOrder::Relaxed)) {
        dm->audio.stream.thread_id.Store(CurrentThreadId(), StoreMemoryOrder::Relaxed);
        SetThreadName("audio", false);
        dm->audio.stream.thread_setup_done.Store(true, StoreMemoryOrder::Relaxed);
    }
    ASSERT_HOT(CurrentThreadId() == dm->audio.stream.thread_id.Load(LoadMemoryOrder::Relaxed));

    constexpr usize k_max_events = 128;
    PmEvent pm_events[k_max_events];
    clap_event_midi clap_events[k_max_events];
    int num_events = 0;

    auto const push_clap_event = [&](u8 status, u8 d1, u8 d2) {
        if (num_events >= (int)k_max_events) return;
        // We don't support SysEx; drop its non-status data bytes rather than decode them as messages.
        if (status < 0x80) return;
        auto const force_zero = dm->midi.force_channel_zero && status < 0xf0;
        clap_events[num_events] = {
            .header =
                {
                    .size = sizeof(clap_event_midi),
                    .time = 0,
                    .type = CLAP_EVENT_MIDI,
                    .flags = CLAP_EVENT_IS_LIVE,
                },
            .port_index = 0,
            .data = {force_zero ? (u8)(status & 0b11110000) : status, d1, d2},
        };
        ++num_events;
    };

    for (auto& stream : dm->midi.streams) {
        if (num_events >= (int)k_max_events) break;
        // Claim the stream for the duration of the read; CloseMidiStream waits for the claim to clear
        // before Pm_Close. CAS failure means the stream is closed (or being closed) — skip.
        auto midi_state = MidiState::Open;
        if (!stream.state.CompareExchangeStrong(midi_state,
                                                MidiState::Reading,
                                                RmwMemoryOrder::AcquireRelease,
                                                LoadMemoryOrder::Relaxed))
            continue;
        ASSERT_HOT(stream.handle);
        auto const n = Pm_Read(stream.handle, pm_events, (int)k_max_events - num_events);
        stream.state.Store(MidiState::Open, StoreMemoryOrder::Release);
        // Errors are recoverable: pmBufferOverflow is expected when nothing drained the stream for
        // a while (e.g. MIDI played during an audio device swap). Drop the data and carry on.
        for (auto const i : Range(n < 0 ? 0 : n))
            push_clap_event((u8)Pm_MessageStatus(pm_events[i].message),
                            (u8)Pm_MessageData1(pm_events[i].message),
                            (u8)Pm_MessageData2(pm_events[i].message));
    }

    DeviceManager::Midi::RawMessage injected;
    while (num_events < (int)k_max_events && dm->midi.injected.Pop(injected))
        push_clap_event(injected.status, injected.data1, injected.data2);

    if (!dm->host_callbacks.render) return;

    // JACK can deliver more frames than it reported at init (see k_max_audio_buffer_frames), so
    // render in bounded chunks rather than overrun buffers sized for the reported maximum.
    auto* output = (f32*)output_buffer;
    u32 frames_done = 0;
    while (frames_done < num_buffer_frames) {
        auto const chunk_frames = Min(num_buffer_frames - frames_done, (u32)k_max_audio_buffer_frames);
        dm->host_callbacks.render(dm->host_callbacks.ctx,
                                  output + (frames_done * 2),
                                  chunk_frames,
                                  frames_done == 0 ? clap_events : nullptr,
                                  frames_done == 0 ? (u32)num_events : 0);
        frames_done += chunk_frames;
    }
}

static Optional<ma_backend> FindAudioBackend(String name) {
    ASSERT(g_is_logical_main_thread);
    if (name.size == 0) return k_nullopt;
    ma_backend enabled[MA_BACKEND_COUNT];
    size_t count = 0;
    if (ma_get_enabled_backends(enabled, MA_BACKEND_COUNT, &count) != MA_SUCCESS) return k_nullopt;
    for (auto const i : Range(count))
        if (FromNullTerminated(ma_get_backend_name(enabled[i])) == name) return enabled[i];
    return k_nullopt;
}

static void EnumerateAudioBackends(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    ma_backend enabled[MA_BACKEND_COUNT];
    size_t count = 0;
    if (ma_get_enabled_backends(enabled, MA_BACKEND_COUNT, &count) != MA_SUCCESS) {
        dm.audio.backends = {};
        dm.audio.backend_ids = {};
        return;
    }

    // Exclude ma_backend_null (test-only) and ma_backend_custom (no callbacks supplied).
    u32 num_visible = 0;
    for (auto const i : Range(count))
        if (enabled[i] != ma_backend_null && enabled[i] != ma_backend_custom) ++num_visible;

    auto infos = dm.enum_arena.AllocateExactSizeUninitialised<HostDeviceInfo>(num_visible);
    auto ids = dm.enum_arena.AllocateExactSizeUninitialised<ma_backend>(num_visible);
    u32 n = 0;
    for (auto const i : Range(count)) {
        if (enabled[i] == ma_backend_null || enabled[i] == ma_backend_custom) continue;
        auto const name = dm.enum_arena.Clone(FromNullTerminated(ma_get_backend_name(enabled[i])));
        infos[n] = {.id = Hash(enabled[i]), .name = name, .is_default = false};
        ids[n] = enabled[i];
        ++n;
    }
    dm.audio.backends = infos;
    dm.audio.backend_ids = ids;
}

static Optional<ma_device_id> FindAudioDeviceId(DeviceManager& dm, String name) {
    ASSERT(g_is_logical_main_thread);
    if (name.size == 0) return k_nullopt;
    for (auto const i : Range(dm.audio.devices.size))
        if (dm.audio.devices[i].name == name) return dm.audio.device_ids[i];
    return k_nullopt;
}

static bool MidiInputIsEnabled(DeviceManager const& dm, String name) {
    for (auto const enabled_name : dm.midi.enabled_names)
        if (enabled_name == name) return true;
    return false;
}

static void RebuildMidiDeviceList(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    Clear(dm.midi.devices);
    auto const find_listed = [&dm](String name) -> HostDeviceInfo* {
        for (auto& device : dm.midi.devices)
            if (device.name == name) return &device;
        return nullptr;
    };
    for (auto const& input : dm.midi.inputs) {
        if (auto* listed = find_listed(input.name)) {
            listed->is_default |= input.is_system_default;
            if (input.open_failed) listed->status = HostDeviceStatus::Unavailable;
            continue;
        }
        if (!TryAppend(dm.midi.devices,
                       HostDeviceInfo {
                           .id = Hash(input.name),
                           .name = input.name,
                           .is_default = input.is_system_default,
                           .is_enabled = MidiInputIsEnabled(dm, input.name),
                           .status = input.open_failed ? HostDeviceStatus::Unavailable : HostDeviceStatus::Ok,
                       }))
            return;
    }
    for (auto const name : dm.midi.enabled_names) {
        if (find_listed(name)) continue;
        if (!TryAppend(dm.midi.devices,
                       HostDeviceInfo {
                           .id = Hash(name),
                           .name = name,
                           .is_enabled = true,
                           .status = HostDeviceStatus::NotConnected,
                       }))
            return;
    }
}

static void EnumerateAudioDevices(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    if (!dm.audio.context_initialised) {
        bool ok = false;
        Optional<ma_backend> chosen_backend {};
        chosen_backend =
            dm.audio.use_null_backend ? ma_backend_null : FindAudioBackend(dm.audio.selected_backend_name);
        if (chosen_backend) {
            ma_backend backends[1] = {*chosen_backend};
            ok = ma_context_init(backends, 1, nullptr, &dm.audio.context) == MA_SUCCESS;
        }
        if (!ok) ok = ma_context_init(nullptr, 0, nullptr, &dm.audio.context) == MA_SUCCESS;
        if (!ok) {
            if (chosen_backend)
                ReportAudioError(
                    dm,
                    {},
                    "Failed to initialise the selected audio backend; falling back failed too."_s);
            else
                ReportAudioError(dm, {}, "Failed to initialise the audio backend."_s);
            dm.audio.devices = {};
            dm.audio.device_ids = {};
            return;
        }
        dm.audio.context_initialised = true;
    }

    ma_device_info* playback_infos = nullptr;
    ma_uint32 playback_count = 0;
    if (ma_context_get_devices(&dm.audio.context, &playback_infos, &playback_count, nullptr, nullptr) !=
        MA_SUCCESS) {
        ReportAudioError(dm, {}, "Failed to enumerate audio devices."_s);
        dm.audio.devices = {};
        dm.audio.device_ids = {};
        return;
    }

    auto infos = dm.enum_arena.AllocateExactSizeUninitialised<HostDeviceInfo>(playback_count);
    auto ids = dm.enum_arena.AllocateExactSizeUninitialised<ma_device_id>(playback_count);
    for (auto const i : Range(playback_count)) {
        auto const name = dm.enum_arena.Clone(FromNullTerminated(playback_infos[i].name));
        // miniaudio zero-inits ma_device_info when enumerating, so the id union's unused bytes hash
        // deterministically.
        infos[i] = {.id = Hash(String {(char const*)&playback_infos[i].id, sizeof(playback_infos[i].id)}),
                    .name = name,
                    .is_default = (bool)playback_infos[i].isDefault};
        ids[i] = playback_infos[i].id;
    }
    dm.audio.devices = infos;
    dm.audio.device_ids = ids;
}

// PortMidi's device list is fixed between Pm_Initialize and Pm_Terminate, so this only needs calling after
// Pm_Initialize.
static void EnumerateMidiInputs(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    for (auto const& stream : dm.midi.streams)
        ASSERT(stream.handle == nullptr);

    dm.midi.enum_arena.ResetCursorAndConsolidateRegions();
    dm.midi.inputs = {};

    if (dm.midi.portmidi_initialised) {
        auto const count = Pm_CountDevices();
        auto const default_id = Pm_GetDefaultInputDeviceID();

        u32 num_inputs = 0;
        for (auto const i : Range(count))
            if (auto const info = Pm_GetDeviceInfo(i); info && info->input) ++num_inputs;

        auto inputs =
            dm.midi.enum_arena.AllocateExactSizeUninitialised<DeviceManager::Midi::Input>(num_inputs);
        u32 n = 0;
        for (auto const i : Range(count)) {
            auto const info = Pm_GetDeviceInfo(i);
            if (!info || !info->input) continue;
            inputs[n++] = {
                .id = i,
                .name = dm.midi.enum_arena.Clone(FromNullTerminated(info->name)),
                .is_system_default = i == default_id,
                .open_failed = false,
            };
        }
        dm.midi.inputs = inputs;
    }

    if (!dm.midi.enabled_names_chosen_by_user) {
        Clear(dm.midi.enabled_names);
        dm.midi.enabled_names_arena.ResetCursorAndConsolidateRegions();
        if (dm.midi.inputs.size) {
            auto fallback_name = dm.midi.inputs[0].name;
            for (auto const& input : dm.midi.inputs)
                if (input.is_system_default) {
                    fallback_name = input.name;
                    break;
                }
            Append(dm.midi.enabled_names, dm.midi.enabled_names_arena.Clone(fallback_name));
        }
    }

    RebuildMidiDeviceList(dm);
}

static void EnumerateAudioBackendsAndDevices(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    dm.enum_arena.ResetCursorAndConsolidateRegions();
    EnumerateAudioBackends(dm);
    EnumerateAudioDevices(dm);
}

static void AudioNotificationCallback(ma_device_notification const* notification) {
    if (!notification || !notification->pDevice) return;
    if (notification->type != ma_device_notification_type_stopped) return;
    auto* dm = (DeviceManager*)notification->pDevice->pUserData;
    if (!dm) return;
    if (dm->audio.stream.suppress_stop_notification.Load(LoadMemoryOrder::Acquire)) return;
    dm->audio.stream.lost.Store(true, StoreMemoryOrder::Release);
}

static void CloseAudio(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    if (!dm.audio.stream.device) return;

    dm.audio.stream.suppress_stop_notification.Store(true, StoreMemoryOrder::Release);
    DEFER { dm.audio.stream.suppress_stop_notification.Store(false, StoreMemoryOrder::Release); };
    ma_device_uninit(&*dm.audio.stream.device);
    dm.audio.stream.device = k_nullopt;

    dm.audio.stream.thread_setup_done.Store(false, StoreMemoryOrder::Relaxed);
    dm.audio.stream.lost.Store(false, StoreMemoryOrder::Release);
}

static bool InitAudioDevice(DeviceManager& dm, String name) {
    ASSERT(g_is_logical_main_thread);
    ASSERT(!dm.audio.stream.device);
    if (!dm.audio.context_initialised) return false;

    auto const chosen_id = FindAudioDeviceId(dm, name);

    dm.audio.stream.device.Emplace();

    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 2;
    config.playback.pDeviceID = chosen_id ? &*chosen_id : nullptr;
    config.sampleRate = 0; // use device default
    config.dataCallback = AudioCallback;
    config.notificationCallback = AudioNotificationCallback;
    config.pUserData = &dm;
    config.periodSizeInFrames = 1024; // only a hint
    config.performanceProfile = ma_performance_profile_low_latency;
    config.noFixedSizedCallback = false;
    config.noClip = true;
    config.noPreSilencedOutputBuffer = false;

    ASSERT(!dm.audio.stream.thread_setup_done.Load(LoadMemoryOrder::Relaxed));
    ASSERT(!dm.audio.stream.lost.Load(LoadMemoryOrder::Relaxed));
    ASSERT(!dm.audio.stream.suppress_stop_notification.Load(LoadMemoryOrder::Relaxed));

    if (ma_device_init(&dm.audio.context, &config, &*dm.audio.stream.device) != MA_SUCCESS) {
        dm.audio.stream.device = k_nullopt;
        return false;
    }
    if (dm.audio.stream.device->playback.internalPeriodSizeInFrames > k_max_audio_buffer_frames) {
        LogError(ModuleName::Standalone,
                 "audio device period size {} exceeds maximum {}",
                 dm.audio.stream.device->playback.internalPeriodSizeInFrames,
                 k_max_audio_buffer_frames);
        CloseAudio(dm);
        return false;
    }

    return true;
}

static bool OpenAudioDeviceWithFallback(DeviceManager& dm, String name) {
    ASSERT(g_is_logical_main_thread);
    bool const preferred_missing = name.size && !FindAudioDeviceId(dm, name);
    auto const first_try = preferred_missing ? String {} : name;
    bool ok = InitAudioDevice(dm, first_try);
    bool open_failed_fallback = false;
    if (!ok && first_try.size) {
        ok = InitAudioDevice(dm, {});
        open_failed_fallback = ok;
    }

    if (!ok)
        ReportAudioError(dm, name, "Could not open the audio device."_s);
    else if (preferred_missing)
        ReportAudioError(dm, name, "Selected audio device is not connected; using system default."_s);
    else if (open_failed_fallback)
        ReportAudioError(dm, name, "Could not open the selected audio device; using system default."_s);
    else
        ClearAudioError(dm);
    return ok;
}

static void ActivatePluginAndStartAudio(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    ASSERT(dm.audio.stream.device);
    if (dm.host_callbacks.activate_after_device_swap)
        dm.host_callbacks.activate_after_device_swap(
            dm.host_callbacks.ctx,
            dm.audio.stream.device->sampleRate,
            dm.audio.stream.device->playback.internalPeriodSizeInFrames,
            (u32)k_max_audio_buffer_frames);
    if (ma_device_start(&*dm.audio.stream.device) != MA_SUCCESS) {
        CloseAudio(dm);
        ReportAudioError(dm, dm.audio.selected_name, "Could not start the audio device."_s);
    }
}

static void CloseMidiStream(DeviceManager::Midi::Stream& stream) {
    ASSERT(g_is_logical_main_thread);
    if (!stream.handle) return;
    using MidiState = DeviceManager::Midi::Stream::State;
    while (true) {
        auto expected = MidiState::Open;
        if (stream.state.CompareExchangeStrong(expected,
                                               MidiState::Closed,
                                               RmwMemoryOrder::AcquireRelease,
                                               LoadMemoryOrder::Relaxed))
            break;
        ASSERT(expected == MidiState::Reading);
        SleepThisThread(1u);
    }
    Pm_Close(stream.handle);
    stream.handle = nullptr;
}

static void CloseAllMidiStreams(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    for (auto& stream : dm.midi.streams)
        CloseMidiStream(stream);
}

// Opens and closes streams so that the open ones match the enabled inputs. Streams that are already
// open for an enabled input are left alone so that their notes carry on uninterrupted.
static void SyncMidiStreamsWithEnabledInputs(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    if (!dm.midi.portmidi_initialised) return;
    using Midi = DeviceManager::Midi;

    auto closed_a_stream = false;
    for (auto& stream : dm.midi.streams) {
        if (!stream.handle) continue;
        auto const input_is_enabled = ({
            auto enabled = false;
            for (auto const& input : dm.midi.inputs)
                if (input.id == stream.device_id) {
                    enabled = MidiInputIsEnabled(dm, input.name);
                    break;
                }
            enabled;
        });
        if (input_is_enabled) continue;
        CloseMidiStream(stream);
        closed_a_stream = true;
    }

    if (closed_a_stream) {
        // The closed input can no longer send the note-offs or pedal-up for whatever it was holding. The
        // stdin reader is the queue's only other producer and it never runs alongside device input.
        ASSERT(!dm.midi.skip_device_input);
        for (auto const channel : Range<u8>(16)) {
            dm.midi.injected.Push(Midi::RawMessage {.status = (u8)(0xB0 | channel), .data1 = 64, .data2 = 0});
            dm.midi.injected.Push(
                Midi::RawMessage {.status = (u8)(0xB0 | channel), .data1 = 123, .data2 = 0});
        }
    }

    String failed_input_name {};
    String failure_cause {};
    for (auto& input : dm.midi.inputs) {
        input.open_failed = false;
        if (!MidiInputIsEnabled(dm, input.name)) continue;

        Midi::Stream* free_stream = nullptr;
        auto already_open = false;
        for (auto& stream : dm.midi.streams) {
            if (!stream.handle) {
                if (!free_stream) free_stream = &stream;
            } else if (stream.device_id == input.id) {
                already_open = true;
                break;
            }
        }
        if (already_open) continue;

        if (!free_stream) {
            input.open_failed = true;
            failed_input_name = input.name;
            failure_cause = "Too many MIDI inputs are enabled."_s;
            continue;
        }

        ASSERT(free_stream->state.Load(LoadMemoryOrder::Relaxed) == Midi::Stream::State::Closed);
        if (auto const result = Pm_OpenInput(&free_stream->handle, input.id, nullptr, 200, nullptr, nullptr);
            result != pmNoError) {
            free_stream->handle = nullptr;
            input.open_failed = true;
            failed_input_name = input.name;
            failure_cause = FromNullTerminated(Pm_GetErrorText(result));
            continue;
        }
        free_stream->device_id = input.id;
        free_stream->state.Store(Midi::Stream::State::Open, StoreMemoryOrder::Release);
    }

    if (failed_input_name.size)
        ReportMidiError(dm, failed_input_name, failure_cause);
    else
        ClearMidiError(dm);

    RebuildMidiDeviceList(dm);
}

static void SaveEnabledMidiInputs(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    if (!dm.store) return;
    MallocArrayList<char> joined_names {};
    for (auto const name : dm.midi.enabled_names) {
        if (joined_names.size) Append(joined_names, '\n');
        AppendSpan(joined_names, name);
    }
    persistent_store::SetValue(*dm.store, k_midi_inputs_store_key, joined_names.Items().ToConstByteSpan());
    persistent_store::WriteIfNeeded(*dm.store);
}

static void SaveDeviceSelection(DeviceManager& dm, persistent_store::Id key, String name) {
    ASSERT(g_is_logical_main_thread);
    if (!dm.store) return;
    persistent_store::RemoveValue(*dm.store, key, k_nullopt);
    if (name.size) persistent_store::AddValue(*dm.store, key, name.ToConstByteSpan());
    persistent_store::WriteIfNeeded(*dm.store);
}

static Optional<String> StorePath(ArenaAllocator& arena) {
    Array<char, Kb(1)> error_log_storage;
    FixedWriter error_log {error_log_storage};

    auto const result = FloeKnownDirectory(arena,
                                           FloeKnownDirectoryType::State,
                                           "standalone_persistent_store"_s,
                                           {.create = true, .error_log = &error_log.writer});
    if (error_log.WrittenString().size) {
        ReportError(ErrorLevel::Warning,
                    HashFnv1a("persistent store path"),
                    "Failed to get standalone persistent store\n{}",
                    error_log.WrittenString());
        return k_nullopt;
    }

    return result;
}

static void SetupDeviceStore(DeviceManager& dm, ArenaAllocator& arena) {
    ASSERT(g_is_logical_main_thread);

    auto const path = StorePath(arena);
    if (!path) return;

    PLACEMENT_NEW(&dm.store.storage) persistent_store::Store {.filepath = *path};
    dm.store.has_value = true;

    if (auto const r = persistent_store::Get(*dm.store, k_midi_inputs_store_key);
        !dm.midi.skip_device_input && r.tag == persistent_store::GetResult::Found) {
        auto const data = r.Get<persistent_store::Value const*>()->data;
        for (auto const name : SplitIterator {.whole = String {(char const*)data.data, data.size},
                                              .token = '\n',
                                              .skip_consecutive = true})
            Append(dm.midi.enabled_names, dm.midi.enabled_names_arena.Clone(name));
        dm.midi.enabled_names_chosen_by_user = true;
    }
    if (dm.audio.use_null_backend) return;
    if (auto const r = persistent_store::Get(*dm.store, k_audio_device_store_key);
        r.tag == persistent_store::GetResult::Found) {
        auto const data = r.Get<persistent_store::Value const*>()->data;
        Assign(dm.audio.selected_name, String {(char const*)data.data, data.size});
    }
    if (auto const r = persistent_store::Get(*dm.store, k_audio_backend_store_key);
        r.tag == persistent_store::GetResult::Found) {
        auto const data = r.Get<persistent_store::Value const*>()->data;
        Assign(dm.audio.selected_backend_name, String {(char const*)data.data, data.size});
    }
}

static void InitPortMidi(DeviceManager& dm) {
    if (dm.midi.skip_device_input) return;
    if (auto result = Pm_Initialize(); result != pmNoError)
        ReportMidiError(dm, {}, FromNullTerminated(Pm_GetErrorText(result)));
    else
        dm.midi.portmidi_initialised = true;
}

void InitDevices(DeviceManager& dm, ArenaAllocator& arena) {
    ASSERT(g_is_logical_main_thread);

    SetupDeviceStore(dm, arena);
    InitPortMidi(dm);
    EnumerateAudioBackendsAndDevices(dm);
    EnumerateMidiInputs(dm);

    if (OpenAudioDeviceWithFallback(dm, dm.audio.selected_name)) ActivatePluginAndStartAudio(dm);

    SyncMidiStreamsWithEnabledInputs(dm);
}

void DeinitDevices(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    CloseAudio(dm);
    if (dm.audio.context_initialised) ma_context_uninit(&dm.audio.context);
    CloseAllMidiStreams(dm);
    if (dm.midi.portmidi_initialised) Pm_Terminate();
}

static void ApplyAudioSelection(DeviceManager& dm, String name) {
    ASSERT(g_is_logical_main_thread);
    Assign(dm.audio.selected_name, name);
    SaveDeviceSelection(dm, k_audio_device_store_key, name);

    CloseAudio(dm);
    if (dm.host_callbacks.deactivate_for_device_swap)
        dm.host_callbacks.deactivate_for_device_swap(dm.host_callbacks.ctx);

    if (OpenAudioDeviceWithFallback(dm, name)) ActivatePluginAndStartAudio(dm);
}

static void ApplyMidiInputEnabled(DeviceManager& dm, String name, bool enabled) {
    ASSERT(g_is_logical_main_thread);
    if (dm.midi.skip_device_input) return;
    // `name` might point at the entry being removed, but the arena keeps the characters alive.
    RemoveValueIf(dm.midi.enabled_names, [name](String enabled_name) { return enabled_name == name; });
    if (enabled) Append(dm.midi.enabled_names, dm.midi.enabled_names_arena.Clone(name));
    dm.midi.enabled_names_chosen_by_user = true;
    SaveEnabledMidiInputs(dm);
    SyncMidiStreamsWithEnabledInputs(dm);
    RebuildMidiDeviceList(dm);
}

static void ApplyBackendSelection(DeviceManager& dm, String name) {
    ASSERT(g_is_logical_main_thread);
    Assign(dm.audio.selected_backend_name, name);
    SaveDeviceSelection(dm, k_audio_backend_store_key, name);

    CloseAudio(dm);
    if (dm.host_callbacks.deactivate_for_device_swap)
        dm.host_callbacks.deactivate_for_device_swap(dm.host_callbacks.ctx);

    if (dm.audio.context_initialised) {
        ma_context_uninit(&dm.audio.context);
        dm.audio.context_initialised = false;
    }

    EnumerateAudioBackendsAndDevices(dm);

    if (dm.audio.context_initialised && OpenAudioDeviceWithFallback(dm, dm.audio.selected_name))
        ActivatePluginAndStartAudio(dm);
}

static void ApplyRefresh(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    CloseAudio(dm);
    if (dm.host_callbacks.deactivate_for_device_swap)
        dm.host_callbacks.deactivate_for_device_swap(dm.host_callbacks.ctx);

    if (dm.audio.context_initialised) {
        ma_context_uninit(&dm.audio.context);
        dm.audio.context_initialised = false;
    }

    if (!dm.midi.skip_device_input) {
        CloseAllMidiStreams(dm);
        ClearMidiError(dm);
        if (dm.midi.portmidi_initialised) {
            Pm_Terminate();
            dm.midi.portmidi_initialised = false;
        }
        InitPortMidi(dm);
        EnumerateMidiInputs(dm);
    }

    EnumerateAudioBackendsAndDevices(dm);

    if (dm.audio.context_initialised && OpenAudioDeviceWithFallback(dm, dm.audio.selected_name))
        ActivatePluginAndStartAudio(dm);

    SyncMidiStreamsWithEnabledInputs(dm);
}

static void HandleAudioDeviceLost(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    auto const selected =
        dm.audio.selected_name.size ? (String)dm.audio.selected_name : "the default audio device"_s;

    CloseAudio(dm);
    if (dm.host_callbacks.deactivate_for_device_swap)
        dm.host_callbacks.deactivate_for_device_swap(dm.host_callbacks.ctx);

    EnumerateAudioBackendsAndDevices(dm);

    ReportAudioError(dm, selected, "Audio device disconnected."_s);
}

// "" for id 0 (default); nullopt if the id no longer matches any enumerated device — in that case the
// selection is dropped rather than falling back to default, which would overwrite the saved selection.
static Optional<String> DeviceNameForId(Span<HostDeviceInfo const> devices, u64 id) {
    if (id == 0) return String {};
    for (auto const& device : devices)
        if (device.id == id) return device.name;
    return k_nullopt;
}

void PollDeviceChanges(DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    if (dm.audio.stream.lost.Load(LoadMemoryOrder::Acquire)) HandleAudioDeviceLost(dm);
    auto const command = dm.pending_command;
    dm.pending_command = DeviceManager::PendingCommand::None;
    // Resolve pending_id here rather than in set_device: HandleAudioDeviceLost may have just
    // re-enumerated, resetting enum_arena; ids are content-derived so they remain valid, names don't.
    switch (command) {
        case DeviceManager::PendingCommand::None: break;
        case DeviceManager::PendingCommand::Refresh: ApplyRefresh(dm); break;
        case DeviceManager::PendingCommand::SelectAudio:
            if (auto const name = DeviceNameForId(dm.audio.devices, dm.pending_id))
                ApplyAudioSelection(dm, *name);
            dm.pending_id = 0;
            break;
        case DeviceManager::PendingCommand::SetMidiEnabled:
            for (auto const& device : dm.midi.devices)
                if (device.id == dm.pending_id) {
                    ApplyMidiInputEnabled(dm, device.name, dm.pending_enabled);
                    break;
                }
            dm.pending_id = 0;
            break;
        case DeviceManager::PendingCommand::SelectBackend:
            if (auto const name = DeviceNameForId(dm.audio.backends, dm.pending_id))
                ApplyBackendSelection(dm, *name);
            dm.pending_id = 0;
            break;
    }
}

void SetupHostDeviceCallbacks(FloeClapExtensionHost& ext, DeviceManager& dm) {
    ASSERT(g_is_logical_main_thread);
    ext.context = &dm;
    ext.num_devices = [](FloeClapExtensionHost const* host, HostDeviceType type) -> u32 {
        ASSERT(g_is_logical_main_thread);
        ASSERT(host->context);
        auto& dm = *(DeviceManager*)host->context;
        switch (type) {
            case HostDeviceType::AudioOutput: return (u32)dm.audio.devices.size;
            case HostDeviceType::MidiInput: return (u32)dm.midi.devices.size;
            case HostDeviceType::AudioBackend: return (u32)dm.audio.backends.size;
        }
        return 0;
    };
    ext.device_info =
        [](FloeClapExtensionHost const* host, HostDeviceType type, u32 index, HostDeviceInfo* out) -> bool {
        ASSERT(g_is_logical_main_thread);
        ASSERT(host->context);
        auto& dm = *(DeviceManager*)host->context;
        Span<HostDeviceInfo> list {};
        switch (type) {
            case HostDeviceType::AudioOutput: list = dm.audio.devices; break;
            case HostDeviceType::MidiInput: list = dm.midi.devices; break;
            case HostDeviceType::AudioBackend: list = dm.audio.backends; break;
        }
        if (index >= list.size) return false;
        *out = list[index];
        return true;
    };
    ext.current_device = [](FloeClapExtensionHost const* host, HostDeviceType type, HostDeviceInfo* out) {
        ASSERT(g_is_logical_main_thread);
        ASSERT(host->context);
        auto& dm = *(DeviceManager*)host->context;
        MallocArrayList<char> const* name = nullptr;
        Span<HostDeviceInfo const> list {};
        switch (type) {
            case HostDeviceType::AudioOutput:
                name = &dm.audio.selected_name;
                list = dm.audio.devices;
                break;
            case HostDeviceType::MidiInput: PanicIfReached();
            case HostDeviceType::AudioBackend:
                name = &dm.audio.selected_backend_name;
                list = dm.audio.backends;
                break;
        }
        u64 id = 0; // 0: default selected, or selected device not currently connected.
        if (name->size)
            for (auto const& device : list)
                if (device.name == *name) {
                    id = device.id;
                    break;
                }
        *out = {.id = id, .name = *name, .is_default = name->size == 0};
    };
    ext.device_has_error = [](FloeClapExtensionHost const* host, HostDeviceType type) -> bool {
        ASSERT(g_is_logical_main_thread);
        ASSERT(host->context);
        auto& dm = *(DeviceManager*)host->context;
        switch (type) {
            case HostDeviceType::AudioOutput: return dm.audio.failed;
            case HostDeviceType::MidiInput:
                return !dm.midi.skip_device_input && !dm.midi.portmidi_initialised;
            case HostDeviceType::AudioBackend: return false;
        }
        return false;
    };
    ext.set_device = [](FloeClapExtensionHost const* host, HostDeviceType type, u64 id) {
        ASSERT(g_is_logical_main_thread);
        ASSERT(host->context);
        auto& dm = *(DeviceManager*)host->context;
        dm.pending_id = id;
        switch (type) {
            case HostDeviceType::AudioOutput:
                dm.pending_command = DeviceManager::PendingCommand::SelectAudio;
                break;
            case HostDeviceType::MidiInput: PanicIfReached();
            case HostDeviceType::AudioBackend:
                dm.pending_command = DeviceManager::PendingCommand::SelectBackend;
                break;
        }
    };
    ext.set_midi_input_enabled = [](FloeClapExtensionHost const* host, u64 id, bool enabled) {
        ASSERT(g_is_logical_main_thread);
        ASSERT(host->context);
        auto& dm = *(DeviceManager*)host->context;
        dm.pending_command = DeviceManager::PendingCommand::SetMidiEnabled;
        dm.pending_id = id;
        dm.pending_enabled = enabled;
    };
    ext.refresh_devices = [](FloeClapExtensionHost const* host) {
        ASSERT(g_is_logical_main_thread);
        ASSERT(host->context);
        ((DeviceManager*)host->context)->pending_command = DeviceManager::PendingCommand::Refresh;
    };
    ext.get_tempo = [](FloeClapExtensionHost const* host) -> f64 {
        ASSERT(g_is_logical_main_thread);
        ASSERT(host->context);
        return ((DeviceManager*)host->context)->tempo.Load(LoadMemoryOrder::Relaxed);
    };
    ext.set_tempo = [](FloeClapExtensionHost const* host, f64 tempo_bpm) {
        ASSERT(g_is_logical_main_thread);
        ASSERT(host->context);
        ((DeviceManager*)host->context)->tempo.Store(tempo_bpm, StoreMemoryOrder::Relaxed);
    };
}
