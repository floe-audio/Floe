// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include <clap/audio-buffer.h>
#include <clap/entry.h>
#include <clap/events.h>
#include <clap/ext/gui.h>
#include <clap/ext/params.h>
#include <clap/ext/posix-fd-support.h>
#include <clap/ext/state.h>
#include <clap/ext/thread-check.h>
#include <clap/ext/timer-support.h>
#include <clap/factory/plugin-factory.h>
#include <clap/host.h>
#include <clap/plugin.h>
#include <clap/process.h>
#include <miniaudio.h>
#include <portmidi.h>

#include "base/cli/cli_arg_parse.hpp"
#include "base/diagnostics/logger.hpp"
#include "base/diagnostics/tracy_wrapped.hpp"
#include "base/os/filesystem.hpp"
#include "base/os/misc.hpp"
#include "base/os/reader.hpp"
#include "base/os/threading.hpp"

#include "shared/app/common_errors.hpp"
#include "shared/app/global.hpp"
#include "shared/audio/audio_utils.hpp"

#include "plugin/clap_interface/offline_render.hpp"
#include "plugin/clap_interface/plugin.hpp"
#include "plugin/gui/framework/app_window_sizes.hpp"
#include "plugin/gui/windowing/windowing.hpp"
#include "standalone_device_manager.hpp"

#if IS_LINUX
#include <poll.h>

#define KeyCode XKeyCode
#define Font    XFont
#include <X11/Xlib.h>

#include "plugin/gui/windowing/undef_x11_macros.h"
#undef KeyCode
#undef Font
#endif

// A very simple 'standalone' host for development purposes.
// The wrapper (window, event loop, audio/MIDI devices) persists while the plugin (DSO, CLAP entry,
// plugin instance, GUI) can be loaded and unloaded multiple times to support hot-reloading.

constexpr UiSize32 k_invalid_ui_size = {0, 0};

struct ClapEntrySource {
    clap_plugin_entry const* entry; // always valid after construction
    Optional<LibraryHandle> library_handle; // set only when loaded from DSO
};

struct Standalone;

struct PluginInstance {
    PluginInstance(Standalone& s, bool is_external) : standalone(s), is_external_plugin(is_external) {
        host.host_data = this;
    }

    Standalone& standalone;

    clap_host_params const host_params {
        .rescan =
            [](clap_host_t const* h, clap_param_rescan_flags) {
                auto& inst = *(PluginInstance*)h->host_data;
                ASSERT(inst.plugin_created);
            },
        .clear =
            [](clap_host_t const* h, clap_id, clap_param_clear_flags) {
                auto& inst = *(PluginInstance*)h->host_data;
                ASSERT(inst.plugin_created);
            },
        .request_flush =
            [](clap_host_t const* h) {
                auto& inst = *(PluginInstance*)h->host_data;
                ASSERT(inst.plugin_created);
            },
    };

    clap_host_gui const host_gui {
        .resize_hints_changed =
            [](clap_host_t const* h) {
                auto& inst = *(PluginInstance*)h->host_data;
                ASSERT(inst.plugin_created);
                inst.resize_hints_changed.Store(true, StoreMemoryOrder::Relaxed);
            },
        .request_resize =
            [](clap_host_t const* h, uint32_t width, uint32_t height) {
                auto& inst = *(PluginInstance*)h->host_data;
                ASSERT(inst.plugin_created);
                inst.requested_resize.Exchange({width, height}, RmwMemoryOrder::AcquireRelease);
                return true;
            },

        .request_show = [](clap_host_t const*) { return false; },
        .request_hide = [](clap_host_t const*) { return false; },
        .closed = [](clap_host_t const*, bool) { Panic("floating windows are not supported"); },
    };

    clap_host_thread_check host_thread_check {};

    struct HostTimer {
        clap_id id;
        f64 period_seconds;
        TimePoint next_fire;
    };
    BoundedArray<HostTimer, 4> timers {};
    clap_id next_timer_id {};

    clap_host_timer_support const host_timer_support {
        .register_timer =
            [](clap_host_t const* h, uint32_t period_ms, clap_id* timer_id) {
                auto& inst = *(PluginInstance*)h->host_data;
                ASSERT(inst.plugin_created);
                ASSERT(timer_id);
                auto const period_seconds = (f64)period_ms / 1000.0;
                if (!TryAppend(inst.timers,
                               {
                                   .id = inst.next_timer_id,
                                   .period_seconds = period_seconds,
                                   .next_fire = TimePoint::Now() + period_seconds,
                               }))
                    return false;
                *timer_id = inst.next_timer_id++;
                return true;
            },
        .unregister_timer =
            [](clap_host_t const* h, clap_id timer_id) {
                auto& inst = *(PluginInstance*)h->host_data;
                ASSERT(inst.plugin_created);
                return RemoveValueIf(inst.timers, [&](HostTimer const& t) { return t.id == timer_id; }) != 0;
            },
    };

    BoundedArray<int, 4> posix_fds {};

    clap_host_posix_fd_support const host_posix_fd_support {
        .register_fd =
            [](clap_host_t const* h, int fd, clap_posix_fd_flags_t flags) {
                auto& inst = *(PluginInstance*)h->host_data;
                ASSERT(inst.plugin_created);
                ASSERT_EQ(flags, (clap_posix_fd_flags_t)CLAP_POSIX_FD_READ);
                return TryAppend(inst.posix_fds, fd);
            },
        .modify_fd = [](clap_host_t const*, int, clap_posix_fd_flags_t) { return false; },
        .unregister_fd =
            [](clap_host_t const* h, int fd) {
                auto& inst = *(PluginInstance*)h->host_data;
                ASSERT(inst.plugin_created);
                return RemoveValueIf(inst.posix_fds, [&](int other) { return other == fd; }) != 0;
            },
    };

    clap_host_t host {
        .clap_version = CLAP_VERSION,
        .host_data = this,
        .name = k_floe_standalone_host_name,
        .vendor = FLOE_VENDOR,
        .url = FLOE_HOMEPAGE_URL,
        .version = "1",

        .get_extension = [](clap_host_t const* ch, char const* extension_id) -> void const* {
            auto& inst = *(PluginInstance*)ch->host_data;
            ASSERT(inst.plugin_created);

            if (NullTermStringsEqual(extension_id, CLAP_EXT_PARAMS))
                return &inst.host_params;
            else if (NullTermStringsEqual(extension_id, CLAP_EXT_GUI))
                return &inst.host_gui;
            else if (NullTermStringsEqual(extension_id, CLAP_EXT_THREAD_CHECK))
                return &inst.host_thread_check;
            else if (NullTermStringsEqual(extension_id, CLAP_EXT_TIMER_SUPPORT))
                return &inst.host_timer_support;
            else if (IS_LINUX && NullTermStringsEqual(extension_id, CLAP_EXT_POSIX_FD_SUPPORT))
                return &inst.host_posix_fd_support;
            else if (NullTermStringsEqual(extension_id, k_floe_clap_extension_id))
                return &inst.floe_host_ext;

            return nullptr;
        },
        .request_restart = [](clap_host_t const*) { PanicIfReached(); },
        .request_process =
            [](clap_host_t const* h) {
                auto& inst = *(PluginInstance*)h->host_data;
                ASSERT(inst.plugin_created);
                // Don't think we need to do anything here because we always call process() regardless
            },
        .request_callback =
            [](clap_host_t const* h) {
                auto& inst = *(PluginInstance*)h->host_data;
                ASSERT(inst.plugin_created);
                inst.callback_requested.Store(true, StoreMemoryOrder::Relaxed);
            },
    };

    bool is_external_plugin;
    Atomic<bool> callback_requested {false};
    FloeClapExtensionHost floe_host_ext {};

    Atomic<UiSize32> requested_resize {k_invalid_ui_size};
    Atomic<bool> resize_hints_changed {false};

    bool plugin_created = false; // plugins are forbidden to call host APIs while creating
    clap_plugin const* plugin {};
    clap_plugin_gui const* gui {};
    bool offscreen_gui = false;

    ClapEntrySource entry_source; // owns the library handle for this load cycle
};

// Controls audio thread access to the plugin instance. The main thread transitions through these
// states to safely hand off and reclaim the plugin instance without races.
enum class PluginInstanceState : u8 {
    // No plugin loaded. Audio thread outputs silence.
    Inactive,
    // Plugin is loaded and active. Audio thread calls process().
    Active,
    // Main thread has requested the audio thread to stop using the plugin.
    // Audio thread sees this, transitions to DeactivateAcknowledged.
    DeactivateRequest,
    // Audio thread has acknowledged it is no longer using the plugin.
    // Main thread sees this and proceeds with teardown.
    DeactivateAcknowledged,
};

// Persistent wrapper state that survives plugin reloads.
struct Standalone {
    u64 main_thread_id {CurrentThreadId()};

    DeviceManager devices {};

    // Scratch L/R channel buffers used to de-interleave miniaudio's output for clap_process() and
    // then re-interleave the result. Allocated once at startup.
    Array<Span<f32>, 2> render_scratch {};

    // Created on first need: the offscreen GUI doesn't use it.
    windowing::View* gui_view {};
    bool view_realized {};
    String app_id {};

    Optional<UiSize> fixed_window_size {};
    bool warned_fixed_window_size_mismatch {};
    Optional<String> ui_dump_path {};
    Optional<f64> offline_sample_rate {};
    bool headless = false;
    // Attempt to render the GUI without a window; cleared if the plugin doesn't support it.
    bool offscreen_gui = false;
    bool quit = false;

    // Handshake with the stdin MIDI reader thread. Reader sets `eof` on stdin close; main sets
    // `stop` to ask the reader to exit so it can be joined before teardown.
    struct {
        Atomic<bool> stop {false};
        Atomic<bool> eof {false};
    } stdin_midi;

    // Audio thread writes, main thread reads.
    struct {
        f32 threshold_amp {}; // 0 when not tracking
        Atomic<u64> frames_rendered {};
        Atomic<u64> audible_end_frame {};
    } output_level;

    // Plugin instance access is controlled by plugin_instance_state. The pointer is only valid
    // to read when the state protocol allows it (Active for audio thread, Active for main thread
    // since main thread controls transitions).
    Atomic<PluginInstanceState> plugin_instance_state {PluginInstanceState::Inactive};
    PluginInstance* plugin_instance {};
};

// Audio thread. Called from the device manager's audio callback with pre-decoded MIDI events.
// Returns false (silence) when the plugin is not active or is being deactivated.
static bool RenderAudio(void* ctx,
                        f32* output_interleaved,
                        u32 num_frames,
                        clap_event_midi const* midi_events,
                        u32 num_midi_events) {
    auto& standalone = *(Standalone*)ctx;

    auto const plugin_state = standalone.plugin_instance_state.Load(LoadMemoryOrder::Acquire);
    if (plugin_state == PluginInstanceState::DeactivateRequest) {
        standalone.plugin_instance_state.Store(PluginInstanceState::DeactivateAcknowledged,
                                               StoreMemoryOrder::Release);
        return false;
    }
    if (plugin_state != PluginInstanceState::Active) return false;

    auto* inst = standalone.plugin_instance;

    f32* channels[2] = {standalone.render_scratch[0].data, standalone.render_scratch[1].data};

    // Fill memory with garbage.
    for (auto& chan : channels)
        for (auto const i : Range(num_frames))
            chan[i] = -1000.0f;

    clap_event_transport transport {};
    transport.header = {
        .size = sizeof(transport),
        .time = 0,
        .space_id = CLAP_CORE_EVENT_SPACE_ID,
        .type = CLAP_EVENT_TRANSPORT,
        .flags = 0,
    };
    transport.flags = CLAP_TRANSPORT_HAS_TEMPO;
    transport.tempo = standalone.devices.tempo.Load(LoadMemoryOrder::Relaxed);

    clap_process_t process {};
    process.frames_count = num_frames;
    process.steady_time = -1;
    process.transport = &transport;

    clap_audio_buffer_t buffer {};
    buffer.channel_count = 2;
    buffer.data32 = channels;

    process.audio_outputs = &buffer;
    process.audio_outputs_count = 1;

    struct EventCtx {
        clap_event_midi const* events;
        u32 count;
    };
    EventCtx const event_ctx {.events = midi_events, .count = num_midi_events};

    clap_input_events const in_events {
        .ctx = (void*)&event_ctx,
        .size = [](const struct clap_input_events* list) -> u32 {
            return ((EventCtx const*)list->ctx)->count;
        },
        .get = [](const struct clap_input_events* list, uint32_t index) -> clap_event_header_t const* {
            return &((EventCtx const*)list->ctx)->events[index].header;
        },
    };

    clap_output_events const out_events {
        .ctx = nullptr,
        .try_push = [](clap_output_events const*, clap_event_header const*) -> bool { return false; },
    };

    process.in_events = &in_events;
    process.out_events = &out_events;

    inst->plugin->process(inst->plugin, &process);

    for (auto const chan : Range(2))
        for (auto const i : Range(num_frames)) {
            constexpr f32 k_hard_limit = 3.0f;
            if (channels[chan][i] > k_hard_limit)
                channels[chan][i] = k_hard_limit;
            else if (channels[chan][i] < -k_hard_limit)
                channels[chan][i] = -k_hard_limit;
        }

    if (auto const threshold = standalone.output_level.threshold_amp; threshold > 0) {
        auto const frames_rendered = standalone.output_level.frames_rendered.Load(LoadMemoryOrder::Relaxed);
        for (auto frame_index = num_frames; frame_index-- > 0;) {
            if (Abs(channels[0][frame_index]) > threshold || Abs(channels[1][frame_index]) > threshold) {
                standalone.output_level.audible_end_frame.Store(frames_rendered + frame_index + 1,
                                                                StoreMemoryOrder::Relaxed);
                break;
            }
        }
        standalone.output_level.frames_rendered.Store(frames_rendered + num_frames,
                                                      StoreMemoryOrder::Relaxed);
    }

    CopySeparateChannelsToInterleaved(output_interleaved, channels[0], channels[1], num_frames);
    return true;
}

// Main thread. Tear the plugin down around an audio-device swap. No-op when nothing is active.
static void DeactivateForDeviceSwap(void* ctx) {
    auto& standalone = *(Standalone*)ctx;
    if (standalone.plugin_instance_state.Load(LoadMemoryOrder::Acquire) != PluginInstanceState::Active)
        return;
    standalone.plugin_instance_state.Store(PluginInstanceState::Inactive, StoreMemoryOrder::Release);
    if (auto* inst = standalone.plugin_instance) {
        inst->plugin->stop_processing(inst->plugin);
        inst->plugin->deactivate(inst->plugin);
    }
}

// Main thread. Bring the plugin back up against the freshly-opened audio device.
static void ActivateAfterDeviceSwap(void* ctx, f64 sample_rate, u32 period_frames, u32 max_block_frames) {
    auto& standalone = *(Standalone*)ctx;
    auto* inst = standalone.plugin_instance;
    if (!inst) return;
    inst->plugin->activate(inst->plugin, sample_rate, period_frames, max_block_frames);
    inst->plugin->start_processing(inst->plugin);
    standalone.plugin_instance_state.Store(PluginInstanceState::Active, StoreMemoryOrder::Release);
}

static WindowScale ScaleOfView(windowing::View const& view) {
    auto const scale_factor = windowing::GetScaleFactor(view);
    return {.scale_factor = IsUsableScaleFactor(scale_factor) ? scale_factor : 1.0};
}

static windowing::Status OnEvent(windowing::View& view, windowing::Event const& event) {
    ZoneScoped;
    ZoneNameF("Standalone: %s", windowing::EventTypeName(event.type));

    auto& standalone = *(Standalone*)windowing::GetHandle(view);
    if (PanicOccurred()) return windowing::Status::UnknownError;

    switch (event.type) {
        case windowing::EventType::Close: {
            standalone.quit = true;
            break;
        }
        case windowing::EventType::Configure: {
            if (standalone.plugin_instance_state.Load(LoadMemoryOrder::Acquire) !=
                PluginInstanceState::Active)
                break;
            auto* inst = standalone.plugin_instance;

            LogDebug(ModuleName::Standalone,
                     "Parent configure: {}x{}, {}x{}, mapped: {}, resizing: {}",
                     event.configure.x,
                     event.configure.y,
                     event.configure.width,
                     event.configure.height,
                     event.configure.style & windowing::k_view_style_mapped,
                     event.configure.style & windowing::k_view_style_resizing);
            if (event.configure.style & windowing::k_view_style_mapped) {
                ASSERT(inst->gui);
                if (standalone.fixed_window_size) {
                    // Commit the size as-is: adjust_size would shrink it to fit the screen.
                    auto const fixed = *standalone.fixed_window_size;
                    inst->gui->set_size(inst->plugin, fixed.width, fixed.height);

                    auto const expected = PhysicalSizeFromClapSize(fixed, ScaleOfView(view));
                    if ((event.configure.width != expected.width ||
                         event.configure.height != expected.height) &&
                        !Exchange(standalone.warned_fixed_window_size_mismatch, true)) {
                        StdPrintF(StdStream::Err,
                                  "Warning: --fixed-window-size requested {}x{} but the window is {}x{}; the "
                                  "window manager may have limited it to the screen\n",
                                  expected.width,
                                  expected.height,
                                  event.configure.width,
                                  event.configure.height);
                    }
                } else if (inst->gui->can_resize(inst->plugin)) {
                    auto const clap_size =
                        ClapSizeFromPhysicalSize({event.configure.width, event.configure.height},
                                                 ScaleOfView(view));
                    u32 width = clap_size.width;
                    u32 height = clap_size.height;
                    if (inst->gui->adjust_size(inst->plugin, &width, &height))
                        inst->gui->set_size(inst->plugin, width, height);
                }
            }
            break;
        }
        case windowing::EventType::FocusIn:
        case windowing::EventType::FocusOut: {
            // TODO: on macOS, we are not getting focus events in the child
            break;
        }
        case windowing::EventType::Nothing:
        case windowing::EventType::Realize:
        case windowing::EventType::Unrealize:
        case windowing::EventType::Update:
        case windowing::EventType::Expose:
        case windowing::EventType::KeyPress:
        case windowing::EventType::KeyRelease:
        case windowing::EventType::Text:
        case windowing::EventType::PointerIn:
        case windowing::EventType::PointerOut:
        case windowing::EventType::ButtonPress:
        case windowing::EventType::ButtonRelease:
        case windowing::EventType::Motion:
        case windowing::EventType::Scroll:
        case windowing::EventType::Client:
        case windowing::EventType::Timer:
        case windowing::EventType::LoopEnter:
        case windowing::EventType::LoopLeave:
        case windowing::EventType::DataOffer:
        case windowing::EventType::Data: break;
    }
    return windowing::Status::Success;
}

ErrorCodeCategory const windowing_error_category {
    .category_id = "WNDW",
    .message = [](Writer& writer, ErrorCode code) -> ErrorCodeOr<void> {
        String str {};
        switch ((windowing::Status)code.code) {
            case windowing::Status::Success: str = "success"; break;
            case windowing::Status::Failure: str = "failure"; break;
            case windowing::Status::UnknownError: str = "unknown error"; break;
            case windowing::Status::BadBackend: str = "bad backend"; break;
            case windowing::Status::BadConfiguration: str = "bad configuration"; break;
            case windowing::Status::BadParameter: str = "bad parameter"; break;
            case windowing::Status::BackendFailed: str = "backend failed"; break;
            case windowing::Status::RegistrationFailed: str = "registration failed"; break;
            case windowing::Status::RealizeFailed: str = "realize failed"; break;
            case windowing::Status::SetFormatFailed: str = "set format failed"; break;
            case windowing::Status::CreateContextFailed: str = "create context failed"; break;
            case windowing::Status::Unsupported: str = "unsupported"; break;
        }
        return writer.WriteChars(str);
    },
};
namespace windowing {
inline ErrorCodeCategory const& ErrorCategoryForEnum(Status) { return windowing_error_category; }
} // namespace windowing

constexpr u16 k_screenshot_default_width = 1800;

enum class StandaloneError : u8 {
    DeviceError,
    PluginInterfaceError,
    WindowError,
    RenderFileError,
    ScreenshotTimeout,
    ScreenshotFailed,
};
ErrorCodeCategory const standalone_error_category {
    .category_id = "STND",
    .message = [](Writer& writer, ErrorCode code) -> ErrorCodeOr<void> {
        String str {};
        switch ((StandaloneError)code.code) {
            case StandaloneError::DeviceError: str = "device error"; break;
            case StandaloneError::PluginInterfaceError: str = "plugin interface error"; break;
            case StandaloneError::WindowError: str = "window error"; break;
            case StandaloneError::RenderFileError: str = "failed to write render file"; break;
            case StandaloneError::ScreenshotTimeout: str = "screenshot timed out"; break;
            case StandaloneError::ScreenshotFailed: str = "screenshot failed"; break;
        }
        return writer.WriteChars(str);
    },
};
inline ErrorCodeCategory const& ErrorCategoryForEnum(StandaloneError) { return standalone_error_category; }

#define TRY_WINDOWING(expression)                                                                            \
    ({                                                                                                       \
        const windowing::Status&& CONCAT(st, __LINE__) = (expression);                                       \
        if (CONCAT(st, __LINE__) != windowing::Status::Success) return ErrorCode {CONCAT(st, __LINE__)};     \
    })

#define TRY_CLAP(expression)                                                                                 \
    ({                                                                                                       \
        const auto CONCAT(st, __LINE__) = (expression);                                                      \
        if (!CONCAT(st, __LINE__)) return ErrorCode {StandaloneError::PluginInterfaceError};                 \
    })

extern clap_plugin_entry const clap_entry;

static ErrorCodeOr<ClapEntrySource> LoadClapEntry(Optional<String> dso_path, Arena& arena) {
    if (!dso_path) {
        return ClapEntrySource {
            .entry = &clap_entry,
            .library_handle = k_nullopt,
        };
    }

    auto const handle = TRY(LoadLibrary(({
        auto p = TRY(AbsolutePath(arena, *dso_path));
        if constexpr (IS_MACOS)
            p = path::JoinAppendResizeAllocation(arena, p, Array {"Contents/MacOS/Floe"_s});
        p;
    })));

    auto const entry = (clap_plugin_entry const*)TRY(SymbolFromLibrary(handle, "clap_entry"));
    ASSERT(entry);

    return ClapEntrySource {
        .entry = entry,
        .library_handle = handle,
    };
}

static ErrorCodeOr<void> CreateGuiView(Standalone& standalone) {
    if (standalone.gui_view) return k_success;

    windowing::InitApplication();

    standalone.gui_view = windowing::NewView();
    if (!standalone.gui_view) {
        LogError(ModuleName::Standalone, "Could not setup window state");
        return ErrorCode {StandaloneError::WindowError};
    }
    TRY_WINDOWING(
        windowing::SetViewString(*standalone.gui_view, windowing::StringHint::ClassName, standalone.app_id));
    TRY_WINDOWING(windowing::SetViewHint(*standalone.gui_view,
                                         windowing::ViewHint::ContextDebug,
                                         RUNTIME_SAFETY_CHECKS_ON));
    windowing::SetBackend(*standalone.gui_view, windowing::StubBackend());
    windowing::SetHandle(*standalone.gui_view, &standalone);
    windowing::SetEventFunc(*standalone.gui_view, OnEvent);
    TRY_WINDOWING(
        windowing::SetViewString(*standalone.gui_view, windowing::StringHint::WindowTitle, "Floe"_s));
    return k_success;
}

static ErrorCodeOr<void> LoadPluginInstance(Standalone& standalone, Optional<String> dso_path, Arena& arena) {
    ASSERT(standalone.plugin_instance_state.Load(LoadMemoryOrder::Relaxed) == PluginInstanceState::Inactive);

    bool success = false;

    auto entry_source = TRY(LoadClapEntry(dso_path, arena));
    DEFER {
        if (!success && entry_source.library_handle) UnloadLibrary(*entry_source.library_handle);
    };

    TRY_CLAP(entry_source.entry->init(nullptr));
    DEFER {
        if (!success) entry_source.entry->deinit();
    };

    auto const factory = (clap_plugin_factory const*)entry_source.entry->get_factory(CLAP_PLUGIN_FACTORY_ID);
    if (!factory) return ErrorCode {StandaloneError::PluginInterfaceError};

    bool const is_external = entry_source.library_handle.HasValue();

    // Allocate and construct PluginInstance first so we can pass its host to create_plugin.
    // The plugin is set to null initially and assigned after create_plugin succeeds.
    auto inst = arena.New<PluginInstance>(standalone, is_external);
    inst->entry_source = entry_source;

    // Set up thread check callbacks that reference the standalone
    inst->host_thread_check = {
        .is_main_thread =
            [](clap_host_t const* h) {
                auto& pi = *(PluginInstance*)h->host_data;
                ASSERT(pi.plugin_created);
                return CurrentThreadId() == pi.standalone.main_thread_id;
            },
        .is_audio_thread =
            [](clap_host_t const* h) {
                auto& pi = *(PluginInstance*)h->host_data;
                ASSERT(pi.plugin_created);
                return CurrentThreadId() ==
                       pi.standalone.devices.audio.stream.thread_id.Load(LoadMemoryOrder::Relaxed);
            },
    };

    inst->floe_host_ext.error_notifications = &standalone.devices.error_notifications;
    SetupHostDeviceCallbacks(inst->floe_host_ext, standalone.devices);

    inst->plugin = factory->create_plugin(factory, &inst->host, g_plugin_info.id);
    if (!inst->plugin) return ErrorCode {StandaloneError::PluginInterfaceError};
    inst->plugin_created = true;
    DEFER {
        if (!success) inst->plugin->destroy(inst->plugin);
    };

    TRY_CLAP(inst->plugin->init(inst->plugin));

    // If the audio device failed to open we still activate the plugin with conservative defaults so
    // the GUI (and its errors panel) come up; the audio thread is silent until a device is selected.
    auto const& device = standalone.devices.audio.stream.device;
    auto const sample_rate = standalone.offline_sample_rate ? *standalone.offline_sample_rate
                             : device                       ? device->sampleRate
                                                            : 48000.0;
    auto const min_block_size = standalone.offline_sample_rate ? 1u
                                : device                       ? device->playback.internalPeriodSizeInFrames
                                                               : 1024u;
    // InitAudioDevice rejects devices whose period exceeds k_max_audio_buffer_frames, so this is
    // always the max block size.
    TRY_CLAP(
        inst->plugin->activate(inst->plugin, sample_rate, min_block_size, (u32)k_max_audio_buffer_frames));
    DEFER {
        if (!success) inst->plugin->deactivate(inst->plugin);
    };

    TRY_CLAP(inst->plugin->start_processing(inst->plugin));
    DEFER {
        if (!success) inst->plugin->stop_processing(inst->plugin);
    };

    if (standalone.headless) {
        // Make visible to audio thread last. The Release ensures the plugin_instance pointer write
        // is visible before the state becomes Active.
        standalone.plugin_instance = inst;
        standalone.plugin_instance_state.Store(PluginInstanceState::Active, StoreMemoryOrder::Release);
        success = true;
        return k_success;
    }

    // Set up GUI
    inst->gui = (clap_plugin_gui const*)inst->plugin->get_extension(inst->plugin, CLAP_EXT_GUI);
    TRY_CLAP(inst->gui);

    if (standalone.offscreen_gui &&
        inst->gui->is_api_supported(inst->plugin, k_floe_offscreen_gui_api, false)) {
        inst->offscreen_gui = true;
        TRY_CLAP(inst->gui->create(inst->plugin, k_floe_offscreen_gui_api, false));
        DEFER {
            if (!success) inst->gui->destroy(inst->plugin);
        };
        if (standalone.fixed_window_size)
            TRY_CLAP(inst->gui->set_size(inst->plugin,
                                         standalone.fixed_window_size->width,
                                         standalone.fixed_window_size->height));
        TRY_CLAP(inst->gui->show(inst->plugin));

        standalone.plugin_instance = inst;
        standalone.plugin_instance_state.Store(PluginInstanceState::Active, StoreMemoryOrder::Release);
        success = true;
        return k_success;
    }
    if (standalone.offscreen_gui) {
        LogInfo(ModuleName::Standalone, "Offscreen GUI not supported, using a window");
        standalone.offscreen_gui = false;
    }

    TRY(CreateGuiView(standalone));
    inst->floe_host_ext.fixed_window_size = standalone.fixed_window_size.HasValue();

    TRY_CLAP(inst->gui->create(inst->plugin, k_supported_gui_api, false));
    DEFER {
        if (!success) inst->gui->destroy(inst->plugin);
    };

    u32 clap_width;
    u32 clap_height;
    TRY_CLAP(inst->gui->get_size(inst->plugin, &clap_width, &clap_height));

    if (standalone.fixed_window_size) {
        // Override the plugin's preferred size with our fixed value. The Configure event will commit
        // it         // via set_size once the parent view is mapped at the matching physical size below.
        clap_width = standalone.fixed_window_size->width;
        clap_height = standalone.fixed_window_size->height;
    } else {
        auto const original_width = clap_width;
        auto const original_height = clap_height;
        TRY_CLAP(inst->gui->adjust_size(inst->plugin, &clap_width, &clap_height));

        // We should have created a view that conforms to our own requirements.
        ASSERT_EQ(original_width, clap_width);
        ASSERT_EQ(original_height, clap_height);
    }

    if (!standalone.view_realized) {
        auto const size =
            PhysicalSizeFromClapSize({CheckedCast<u16>(clap_width), CheckedCast<u16>(clap_height)},
                                     ScaleOfView(*standalone.gui_view));
        TRY_WINDOWING(windowing::SetSizeHint(*standalone.gui_view,
                                             windowing::SizeHint::Default,
                                             (u16)size.width,
                                             (u16)size.height));
        windowing::SetSizeHint(*standalone.gui_view,
                               windowing::SizeHint::Current,
                               (u16)size.width,
                               (u16)size.height);

        if (standalone.fixed_window_size) {
            TRY_WINDOWING(
                windowing::SetViewHint(*standalone.gui_view, windowing::ViewHint::Resizable, false));
            TRY_WINDOWING(windowing::SetSizeHint(*standalone.gui_view,
                                                 windowing::SizeHint::Min,
                                                 (u16)size.width,
                                                 (u16)size.height));
            TRY_WINDOWING(windowing::SetSizeHint(*standalone.gui_view,
                                                 windowing::SizeHint::Max,
                                                 (u16)size.width,
                                                 (u16)size.height));
        } else {
            clap_gui_resize_hints resize_hints;
            TRY_CLAP(inst->gui->get_resize_hints(inst->plugin, &resize_hints));
            if (resize_hints.can_resize_vertically && resize_hints.can_resize_horizontally) {
                TRY_WINDOWING(windowing::SetViewHint(*standalone.gui_view,
                                                     windowing::ViewHint::Resizable,
                                                     inst->gui->can_resize(inst->plugin)));
                if (resize_hints.preserve_aspect_ratio)
                    TRY_WINDOWING(windowing::SetSizeHint(*standalone.gui_view,
                                                         windowing::SizeHint::FixedAspect,
                                                         (u16)resize_hints.aspect_ratio_width,
                                                         (u16)resize_hints.aspect_ratio_height));
            }
        }

        TRY_WINDOWING(windowing::Realize(*standalone.gui_view));
        standalone.view_realized = true;
    }

    clap_window const clap_window = {
        .api = k_supported_gui_api,
        .ptr = (void*)windowing::GetNativeView(*standalone.gui_view),
    };
    TRY_CLAP(inst->gui->set_parent(inst->plugin, &clap_window));

    TRY_WINDOWING(windowing::Show(*standalone.gui_view, windowing::ShowCommand::Raise));
    TRY_CLAP(inst->gui->show(inst->plugin));

    if (standalone.ui_dump_path) {
        auto const floe_ext =
            (FloeClapExtension const*)inst->plugin->get_extension(inst->plugin, k_floe_clap_extension_id);
        if (!floe_ext || !floe_ext->set_ui_dump_path ||
            !floe_ext->set_ui_dump_path(inst->plugin, *standalone.ui_dump_path))
            LogWarning(ModuleName::Standalone, "Failed to set UI dump path");
    }

    // Make visible to audio thread last. The Release ensures the plugin_instance pointer write
    // is visible before the state becomes Active.
    standalone.plugin_instance = inst;
    standalone.plugin_instance_state.Store(PluginInstanceState::Active, StoreMemoryOrder::Release);

    success = true;
    return k_success;
}

static void UnloadPluginInstance(Standalone& standalone) {
    if (standalone.plugin_instance_state.Load(LoadMemoryOrder::Acquire) != PluginInstanceState::Active)
        return;

    auto& audio_stream = standalone.devices.audio.stream;
    auto const audio_running =
        audio_stream.device.HasValue() && !audio_stream.lost.Load(LoadMemoryOrder::Acquire);

    if (audio_running) {
        standalone.plugin_instance_state.Store(PluginInstanceState::DeactivateRequest,
                                               StoreMemoryOrder::Release);
        while (standalone.plugin_instance_state.Load(LoadMemoryOrder::Acquire) !=
               PluginInstanceState::DeactivateAcknowledged) {
            if (audio_stream.lost.Load(LoadMemoryOrder::Acquire)) break;
            SleepThisThread(1);
        }
    }

    // Now safe: audio thread has committed to not using the instance
    standalone.plugin_instance_state.Store(PluginInstanceState::Inactive, StoreMemoryOrder::Release);

    auto* inst = standalone.plugin_instance;
    standalone.plugin_instance = nullptr;

    inst->plugin->stop_processing(inst->plugin);

    if (inst->gui) inst->gui->destroy(inst->plugin);

    inst->plugin->deactivate(inst->plugin);
    inst->plugin->destroy(inst->plugin);

    inst->entry_source.entry->deinit();
    if (inst->entry_source.library_handle) UnloadLibrary(*inst->entry_source.library_handle);
}

// Waits a short time for events, then handles them.
static windowing::Status UpdateGui(Standalone& standalone) {
    constexpr f64 k_max_wait_seconds = 1.0 / 60.0;
#if IS_LINUX
    // On X11, Update only draws once its whole timeout has passed, which would delay the response to
    // every input. It also doesn't know about the plugin's own connection. So we do the waiting ourselves.
    auto* const inst = standalone.plugin_instance;
    auto const display = (Display*)windowing::GetNativeDisplay(*standalone.gui_view);

    BoundedArray<pollfd, 5> poll_fds {};
    Append(poll_fds, {.fd = ConnectionNumber(display), .events = POLLIN, .revents = 0});
    if (inst)
        for (auto const fd : inst->posix_fds)
            Append(poll_fds, {.fd = fd, .events = POLLIN, .revents = 0});

    // Xlib may have already read events from the socket.
    auto const timeout_ms = XPending(display) ? 0 : (int)(k_max_wait_seconds * 1000);
    if (poll(poll_fds.data, poll_fds.size, timeout_ms) > 0 && inst) {
        auto const fd_ext =
            (clap_plugin_posix_fd_support const*)inst->plugin->get_extension(inst->plugin,
                                                                             CLAP_EXT_POSIX_FD_SUPPORT);
        for (auto const& poll_fd : poll_fds.Items().SubSpan(1)) {
            // The plugin may unregister its descriptors from inside on_fd.
            if (poll_fd.revents && Contains(inst->posix_fds, poll_fd.fd) && fd_ext && fd_ext->on_fd)
                fd_ext->on_fd(inst->plugin, poll_fd.fd, CLAP_POSIX_FD_READ);
        }
    }
    return windowing::Update(*standalone.gui_view, 0);
#else
    return windowing::Update(*standalone.gui_view, k_max_wait_seconds);
#endif
}

static void HotReloadPlugin(Standalone& standalone, Optional<String> dso_path, Arena& arena) {
    ASSERT(standalone.plugin_instance_state.Load(LoadMemoryOrder::Relaxed) == PluginInstanceState::Active);
    auto* inst = standalone.plugin_instance;

    // Save the plugin state before unloading.
    AllocatingWriter saved_state {PageAllocator::Instance()};
    bool state_saved = false;
    {
        auto const state_ext =
            (clap_plugin_state const*)inst->plugin->get_extension(inst->plugin, CLAP_EXT_STATE);
        if (state_ext) {
            clap_ostream const stream {
                .ctx = (void*)&saved_state,
                .write = [](clap_ostream const* stream, void const* buffer, uint64_t size) -> s64 {
                    auto& saved = *(AllocatingWriter*)stream->ctx;
                    saved.AppendBytes({(u8 const*)buffer, (usize)size});
                    return (s64)size;
                },
            };
            state_saved = state_ext->save(inst->plugin, &stream);
            if (state_saved)
                LogInfo(ModuleName::Standalone,
                        "Hot-reload: saved plugin state ({} bytes)",
                        saved_state.Written().size);
            else
                LogWarning(ModuleName::Standalone, "Hot-reload: failed to save plugin state");
        }
    }

    AllocatingWriter saved_gui_state {PageAllocator::Instance()};
    {
        auto const floe_ext =
            (FloeClapExtension const*)inst->plugin->get_extension(inst->plugin, k_floe_clap_extension_id);
        if (floe_ext && floe_ext->save_gui_state) {
            if (floe_ext->save_gui_state(inst->plugin, saved_gui_state.writer))
                LogInfo(ModuleName::Standalone,
                        "Hot-reload: saved gui state ({} bytes)",
                        saved_gui_state.Written().size);
            else
                LogWarning(ModuleName::Standalone, "Hot-reload: failed to save gui state");
        }
    }

    UnloadPluginInstance(standalone);

    auto const reload_outcome = LoadPluginInstance(standalone, dso_path, arena);
    if (reload_outcome.HasError()) {
        LogError(ModuleName::Standalone, "Hot-reload: failed to reload plugin: {}", reload_outcome.Error());
        return;
    }

    // Restore the saved state into the new plugin instance.
    if (state_saved) {
        auto* new_inst = standalone.plugin_instance;
        auto const state_ext =
            (clap_plugin_state const*)new_inst->plugin->get_extension(new_inst->plugin, CLAP_EXT_STATE);
        if (state_ext) {
            auto reader = Reader::FromMemory(saved_state.Written());
            clap_istream const stream {
                .ctx = (void*)&reader,
                .read = [](clap_istream const* stream, void* buffer, uint64_t size) -> s64 {
                    auto& r = *(Reader*)stream->ctx;
                    auto const read = r.Read(Span<u8>((u8*)buffer, size));
                    if (read.HasError()) return -1;
                    return CheckedCast<s64>(read.Value());
                },
            };
            if (state_ext->load(new_inst->plugin, &stream))
                LogInfo(ModuleName::Standalone, "Hot-reload: restored plugin state");
            else
                LogWarning(ModuleName::Standalone, "Hot-reload: failed to restore plugin state");
        }
    }

    if (saved_gui_state.Written().size) {
        auto* new_inst = standalone.plugin_instance;
        auto const floe_ext =
            (FloeClapExtension const*)new_inst->plugin->get_extension(new_inst->plugin,
                                                                      k_floe_clap_extension_id);
        if (floe_ext && floe_ext->load_gui_state) {
            if (floe_ext->load_gui_state(new_inst->plugin, saved_gui_state.WrittenString()))
                LogInfo(ModuleName::Standalone, "Hot-reload: restored gui state");
            else
                LogWarning(ModuleName::Standalone, "Hot-reload: failed to restore gui state");
        }
    }

    LogInfo(ModuleName::Standalone, "Hot-reload: plugin reloaded successfully");
}

struct OfflineRenderOptions {
    String out_flac_path;
    String events_path;
    f64 sample_rate;
    f32 gain_db;
};

struct RunOptions {
    Optional<OfflineRenderOptions> offline_render;
    RenderTail tail {0.25};
    Optional<String> dso_path;
    bool force_midi_channel_zero;
    Optional<String> screenshot_region;
    Optional<String> screenshot_out_path;
    Optional<String> preset_path;
    Optional<UiSize> fixed_window_size;
    Optional<String> app_id;
    Optional<String> ui_dump_path;
    f64 tempo_bpm {120};
    bool headless;
    bool midi_stdin;
};

static void StdinMidiReaderLoop(Standalone& standalone) {
    using RawMessage = DeviceManager::Midi::RawMessage;
    auto const read_byte = [&standalone](u8& out) -> bool {
        while (!standalone.stdin_midi.stop.Load(LoadMemoryOrder::Acquire)) {
            switch (ReadStdinByte(out, 100)) {
                case StdinReadResult::GotByte: return true;
                case StdinReadResult::Timeout: continue;
                case StdinReadResult::Eof: return false;
                case StdinReadResult::Error: return false;
            }
        }
        return false;
    };

    u8 running_status = 0;
    while (true) {
        u8 byte;
        if (!read_byte(byte)) break;

        u8 status;
        u8 data1;
        if (byte & 0x80) {
            // Real-time messages (0xF8-0xFF) don't reset running status and have no data.
            if (byte >= 0xF8) {
                standalone.devices.midi.injected.Push(RawMessage {.status = byte});
                continue;
            }
            // System common messages reset running status; we don't decode them — skip and resync.
            if (byte >= 0xF0) {
                running_status = 0;
                continue;
            }
            status = byte;
            running_status = status;
            if (!read_byte(data1)) break;
        } else {
            // No status byte — must use running status. Drop the byte if there isn't one.
            if (!running_status) continue;
            status = running_status;
            data1 = byte;
        }

        auto const type = status & 0xF0;
        u8 data2 = 0;
        if (type != 0xC0 && type != 0xD0)
            if (!read_byte(data2)) break;
        standalone.devices.midi.injected.Push(RawMessage {.status = status, .data1 = data1, .data2 = data2});
    }

    standalone.stdin_midi.eof.Store(true, StoreMemoryOrder::Release);
}

static FloeClapExtension const* FloeExtension(PluginInstance const& inst) {
    return (FloeClapExtension const*)inst.plugin->get_extension(inst.plugin, k_floe_clap_extension_id);
}

static bool LoadPresetFile(PluginInstance const& inst, String preset_path) {
    auto const floe_ext = FloeExtension(inst);
    if (!floe_ext || !floe_ext->load_preset_file) return false;
    return floe_ext->load_preset_file(inst.plugin, preset_path);
}

static bool UntilSilentTailFinished(Standalone const& standalone,
                                    u64 tail_start_frame,
                                    u64 current_frame,
                                    f64 sample_rate) {
    switch (CheckUntilSilent(tail_start_frame,
                             standalone.output_level.audible_end_frame.Load(LoadMemoryOrder::Relaxed),
                             current_frame,
                             sample_rate)) {
        case UntilSilentStatus::Continue: return false;
        case UntilSilentStatus::WentSilent: return true;
        case UntilSilentStatus::TimedOut:
            LogWarning(ModuleName::Standalone,
                       "Output didn't go silent within {} seconds, stopping",
                       k_until_silent_timeout_seconds);
            return true;
    }
    PanicIfReached();
    return true;
}

// Audio thread. Appends interleaved stereo.
static void RenderOfflineAudio(Standalone& standalone,
                               Span<OfflineRenderEvent const> events,
                               OfflineRenderOptions const& options,
                               RenderTail tail,
                               PageArrayList<f32>& output) {
    constexpr u32 k_block_frames = 512;

    auto const last_event_frame = events.size ? events[events.size - 1].frame : 0;
    auto const fixed_end_frame = ({
        Optional<u64> f {};
        switch (tail.tag) {
            case RenderTailType::Seconds:
                f = last_event_frame + (u64)Round(tail.Get<f64>() * options.sample_rate);
                break;
            case RenderTailType::UntilSilent: break;
        }
        f;
    });
    auto& output_level = standalone.output_level;

    PageArrayList<clap_event_midi> block_events {};
    alignas(16) f32 block_output[k_block_frames * 2];

    u64 frame_pos = 0;
    usize event_index = 0;
    while (true) {
        if (fixed_end_frame) {
            if (frame_pos >= *fixed_end_frame) break;
        } else if (UntilSilentTailFinished(standalone, last_event_frame, frame_pos, options.sample_rate)) {
            break;
        }

        auto const block_frames =
            fixed_end_frame ? (u32)Min<u64>(k_block_frames, *fixed_end_frame - frame_pos) : k_block_frames;
        auto const block_end_frame = frame_pos + block_frames;

        Clear(block_events);
        for (; event_index < events.size && events[event_index].frame < block_end_frame; ++event_index) {
            auto const& event = events[event_index];
            Append(block_events,
                   {
                       .header =
                           {
                               .size = sizeof(clap_event_midi),
                               .time = (u32)(event.frame - frame_pos),
                               .space_id = CLAP_CORE_EVENT_SPACE_ID,
                               .type = CLAP_EVENT_MIDI,
                               .flags = CLAP_EVENT_IS_LIVE,
                           },
                       .port_index = 0,
                       .data = {event.midi[0], event.midi[1], event.midi[2]},
                   });
        }

        auto const rendered =
            RenderAudio(&standalone, block_output, block_frames, block_events.data, (u32)block_events.size);
        ASSERT(rendered);

        AppendSpan(output, Span<f32 const> {block_output, block_frames * 2});
        frame_pos = block_end_frame;
    }

    if (!fixed_end_frame) {
        auto const audible_end_frame = output_level.audible_end_frame.Load(LoadMemoryOrder::Relaxed);
        Resize(output, Min(output.size, (usize)(Max(audible_end_frame, last_event_frame) * 2)));
    }
}

struct StdinTailStart {
    TimePoint time;
    u64 frame;
};

// Main thread.
static bool StdinTailFinished(Standalone const& standalone, RenderTail tail, StdinTailStart start) {
    switch (tail.tag) {
        case RenderTailType::Seconds: return (TimePoint::Now() - start.time) >= tail.Get<f64>();
        case RenderTailType::UntilSilent: {
            auto const& device = standalone.devices.audio.stream.device;
            if (!device) return true;
            return UntilSilentTailFinished(
                standalone,
                start.frame,
                standalone.output_level.frames_rendered.Load(LoadMemoryOrder::Relaxed),
                device->sampleRate);
        }
    }
    PanicIfReached();
    return true;
}

// Renders as fast as possible rather than realtime, so event times are sample-accurate and independent of
// how long loading takes. Time 0 is the first sample after the preset and its libraries have loaded.
static ErrorCodeOr<void>
RunOfflineRender(Standalone& standalone, RunOptions const& run_options, Arena& arena) {
    auto const& options = *run_options.offline_render;

    auto const events = ({
        auto const text = TRY(ReadEntireFile(options.events_path, arena));
        auto const outcome = ParseOfflineRenderEvents(text, options.sample_rate, arena);
        if (outcome.HasError()) {
            StdPrintF(StdStream::Err,
                      "Error: events file, line {}: {}\n",
                      outcome.Error().line_number,
                      outcome.Error().message);
            return ErrorCode {CommonError::InvalidFileFormat};
        }
        outcome.ReleaseValue();
    });

    TRY(LoadPluginInstance(standalone, run_options.dso_path, arena));
    DEFER { UnloadPluginInstance(standalone); };
    auto& inst = *standalone.plugin_instance;

    auto const service_main_thread_callbacks = [&inst] {
        if (inst.callback_requested.Exchange(false, RmwMemoryOrder::Relaxed))
            inst.plugin->on_main_thread(inst.plugin);
    };

    if (run_options.preset_path && !LoadPresetFile(inst, *run_options.preset_path)) {
        StdPrintF(StdStream::Err, "Error: failed to load preset\n");
        return ErrorCode {StandaloneError::PluginInterfaceError};
    }

    {
        auto const floe_ext = FloeExtension(inst);
        if (!floe_ext || !floe_ext->state_change_is_pending)
            return ErrorCode {StandaloneError::PluginInterfaceError};
        constexpr f64 k_timeout_seconds = 120;
        auto const start = TimePoint::Now();
        while (true) {
            service_main_thread_callbacks();
            if (!floe_ext->state_change_is_pending(inst.plugin)) break;
            if ((TimePoint::Now() - start) > k_timeout_seconds) {
                StdPrintF(StdStream::Err, "Error: timed out waiting for the preset's libraries to load\n");
                return ErrorCode {StandaloneError::PluginInterfaceError};
            }
            SleepThisThread(5);
        }
    }

    auto const render_start = TimePoint::Now();
    PageArrayList<f32> output {};
    Atomic<bool> render_done {false};
    Thread render_thread {};
    render_thread.Start(
        [&] {
            // The plugin checks that it's processed on the host's declared audio thread.
            standalone.devices.audio.stream.thread_id.Store(CurrentThreadId(), StoreMemoryOrder::Relaxed);
            RenderOfflineAudio(standalone, events, options, run_options.tail, output);
            render_done.Store(true, StoreMemoryOrder::Release);
        },
        "render"_s);
    while (!render_done.Load(LoadMemoryOrder::Acquire)) {
        service_main_thread_callbacks();
        SleepThisThread(1);
    }
    render_thread.Join();

    auto const stats = WriteFlacFile(options.out_flac_path,
                                     {
                                         .sample_rate = options.sample_rate,
                                         .num_channels = 2,
                                         .interleaved_samples = output.Items(),
                                         .gain = Pow(10.0f, options.gain_db / 20.0f),
                                     },
                                     arena);
    if (!stats) return ErrorCode {StandaloneError::RenderFileError};

    LogInfo(ModuleName::Standalone,
            "Rendered {.2} seconds of audio in {.2} seconds, peak {.2} dBFS",
            (f64)output.size / 2 / options.sample_rate,
            TimePoint::Now() - render_start,
            AmpToDb(stats->peak));

    if (stats->num_clipped_samples)
        StdPrintF(StdStream::Err,
                  "Warning: {} samples clipped, peak {.2} dBFS; lower --gain by at least {.2} dB\n",
                  stats->num_clipped_samples,
                  AmpToDb(stats->peak),
                  AmpToDb(stats->peak));

    return k_success;
}

static ErrorCodeOr<void> Run(RunOptions options, Arena& arena) {
    auto const start_time = TimePoint::Now();
    auto const& dso_path = options.dso_path;
    Standalone standalone {};
    standalone.headless = options.headless || options.offline_render;
    standalone.devices.midi.force_channel_zero = options.force_midi_channel_zero;
    standalone.devices.tempo.Store(options.tempo_bpm, StoreMemoryOrder::Relaxed);
    // Screenshots skip it too, so a MIDI device missing from the preferences can't put an error over them.
    standalone.devices.midi.skip_device_input = options.midi_stdin || options.screenshot_region.HasValue();
    standalone.devices.audio.use_null_backend = options.screenshot_region.HasValue();
    standalone.devices.host_callbacks = {
        .ctx = &standalone,
        .render = RenderAudio,
        .deactivate_for_device_swap = DeactivateForDeviceSwap,
        .activate_after_device_swap = ActivateAfterDeviceSwap,
    };
    {
        auto alloc = PageAllocator::Instance().Alloc<f32>(k_max_audio_buffer_frames * 2);
        standalone.render_scratch[0] = alloc.SubSpan(0, k_max_audio_buffer_frames);
        standalone.render_scratch[1] = alloc.SubSpan(k_max_audio_buffer_frames, k_max_audio_buffer_frames);
    }
    standalone.fixed_window_size = options.fixed_window_size;
    standalone.offscreen_gui = options.screenshot_region.HasValue();
    standalone.ui_dump_path = options.ui_dump_path;

    switch (options.tail.tag) {
        case RenderTailType::Seconds: break;
        case RenderTailType::UntilSilent:
            // Not DbToAmp: it treats -80 dB and below as silence.
            standalone.output_level.threshold_amp =
                Pow(10.0f, options.tail.Get<RenderTailUntilSilent>().threshold_db / 20.0f);
            break;
    }

    if (options.offline_render) {
        standalone.offline_sample_rate = options.offline_render->sample_rate;
        return RunOfflineRender(standalone, options, arena);
    }

    // Modify detection if given a plugin path.
    bool const is_external_plugin = dso_path.HasValue();
    Optional<DirectoryWatcher> dir_watcher {};
    DirectoryToWatch dso_dir_to_watch {};
    if (is_external_plugin && !options.headless) {
        auto outcome = CreateDirectoryWatcher(PageAllocator::Instance());
        if (outcome.HasError()) {
            LogWarning(ModuleName::Standalone,
                       "Failed to create directory watcher for hot-reload: {}",
                       outcome.Error());
        } else {
            dir_watcher.Emplace(outcome.ReleaseValue());
        }

        auto const dso_path_str = ({
            auto p = AbsolutePath(arena, *dso_path);
            p.HasValue() ? String(p.Value()) : *dso_path;
        });
        if constexpr (IS_MACOS) {
            // The plugin_path points to the .clap bundle. Watch it recursively.
            dso_dir_to_watch = {.path = dso_path_str, .recursive = true, .user_data = nullptr};
        } else {
            // Watch the directory containing the DSO file.
            auto const dir = path::Directory(dso_path_str);
            ASSERT(dir.HasValue()); // plugin_path should be an absolute path
            dso_dir_to_watch = {.path = *dir, .recursive = false, .user_data = nullptr};
        }
    }
    DEFER {
        if (dir_watcher) DestoryDirectoryWatcher(*dir_watcher);
    };

    InitDevices(standalone.devices, arena);
    DEFER { DeinitDevices(standalone.devices); };

    standalone.app_id = options.app_id.ValueOr(FromNullTerminated(k_floe_standalone_default_app_id));
    DEFER {
        if (standalone.gui_view && standalone.view_realized) windowing::Unrealize(*standalone.gui_view);
        if (standalone.gui_view) windowing::FreeView(*standalone.gui_view);
    };

    // Load plugin (first time)
    TRY(LoadPluginInstance(standalone, dso_path, arena));
    DEFER { UnloadPluginInstance(standalone); };

    Thread stdin_midi_thread {};
    if (options.midi_stdin) {
        LogInfo(ModuleName::Standalone, "Reading raw MIDI bytes from stdin (EOF to exit)");
        stdin_midi_thread.Start([&standalone] { StdinMidiReaderLoop(standalone); }, "stdin-midi"_s);
    }
    DEFER {
        if (stdin_midi_thread.Joinable()) {
            standalone.stdin_midi.stop.Store(true, StoreMemoryOrder::Release);
            stdin_midi_thread.Join();
        }
    };

    if (options.preset_path) {
        if (LoadPresetFile(*standalone.plugin_instance, *options.preset_path))
            LogInfo(ModuleName::Standalone, "Loaded preset");
        else
            LogWarning(ModuleName::Standalone, "Failed to load preset");
    }

    if (options.screenshot_region) {
        auto* inst = standalone.plugin_instance;
        auto const floe_ext =
            (FloeClapExtension const*)inst->plugin->get_extension(inst->plugin, k_floe_clap_extension_id);
        if (floe_ext && floe_ext->request_screenshot) {
            if (floe_ext->request_screenshot(inst->plugin,
                                             *options.screenshot_region,
                                             *options.screenshot_out_path))
                LogInfo(ModuleName::Standalone,
                        "Requested screenshot of region '{}'",
                        *options.screenshot_region);
            else {
                LogError(ModuleName::Standalone,
                         "Failed to request screenshot of region '{}'",
                         *options.screenshot_region);
                return ErrorCode {StandaloneError::ScreenshotFailed};
            }
        }
    }

    Arena scratch_arena {PageAllocator::Instance()};

    bool screenshot_request_was_pending = false;
    Optional<StdinTailStart> stdin_tail_start {};

    while (!standalone.quit) {
        auto const has_active_plugin =
            standalone.plugin_instance_state.Load(LoadMemoryOrder::Acquire) == PluginInstanceState::Active;
        if (has_active_plugin) {
            auto* inst = standalone.plugin_instance;
            if (inst->callback_requested.Exchange(false, RmwMemoryOrder::Relaxed))
                inst->plugin->on_main_thread(inst->plugin);

            if (options.screenshot_region) {
                // Every screenshot should be ready within a few seconds; one that isn't is likely waiting on
                // a condition that will never be met.
                if ((TimePoint::Now() - start_time) > 10.0) {
                    LogError(ModuleName::Standalone,
                             "Screenshot of region '{}' wasn't captured within 10 seconds",
                             *options.screenshot_region);
                    return ErrorCode {StandaloneError::ScreenshotTimeout};
                }

                auto const floe_ext =
                    (FloeClapExtension const*)inst->plugin->get_extension(inst->plugin,
                                                                          k_floe_clap_extension_id);
                if (floe_ext && floe_ext->screenshot_request_pending) {
                    bool const pending = floe_ext->screenshot_request_pending(inst->plugin);
                    if (screenshot_request_was_pending && !pending) {
                        if (floe_ext->screenshot_request_failed &&
                            floe_ext->screenshot_request_failed(inst->plugin))
                            return ErrorCode {StandaloneError::ScreenshotFailed};
                        LogInfo(ModuleName::Standalone, "Screenshot captured, exiting");
                        standalone.quit = true;
                    }
                    screenshot_request_was_pending = pending;
                }
            }

            if (inst->timers.size) {
                auto const timer_ext =
                    (clap_plugin_timer_support const*)inst->plugin->get_extension(inst->plugin,
                                                                                  CLAP_EXT_TIMER_SUPPORT);
                auto const now = TimePoint::Now();
                // Copy: the plugin may unregister timers from inside on_timer.
                auto const timers = inst->timers;
                for (auto const& timer : timers) {
                    if (now < timer.next_fire) continue;
                    for (auto& t : inst->timers)
                        if (t.id == timer.id) t.next_fire = now + timer.period_seconds;
                    if (timer_ext && timer_ext->on_timer) timer_ext->on_timer(inst->plugin, timer.id);
                }
            }

            if (inst->resize_hints_changed.Exchange(false, RmwMemoryOrder::Relaxed) && standalone.gui_view &&
                !standalone.fixed_window_size) {
                clap_gui_resize_hints resize_hints;
                if (inst->gui->get_resize_hints(inst->plugin, &resize_hints)) {
                    if (resize_hints.can_resize_vertically && resize_hints.can_resize_horizontally) {
                        if (windowing::SetViewHint(*standalone.gui_view,
                                                   windowing::ViewHint::Resizable,
                                                   inst->gui->can_resize(inst->plugin)) !=
                            windowing::Status::Success) {
                            PanicIfReached();
                        };
                        if (resize_hints.preserve_aspect_ratio)
                            if (windowing::SetSizeHint(*standalone.gui_view,
                                                       windowing::SizeHint::FixedAspect,
                                                       (u16)resize_hints.aspect_ratio_width,
                                                       (u16)resize_hints.aspect_ratio_height) !=
                                windowing::Status::Success) {
                                PanicIfReached();
                            };
                    }
                }
            }

            if (auto const requested_clap_size =
                    inst->requested_resize.Exchange(k_invalid_ui_size, RmwMemoryOrder::AcquireRelease);
                requested_clap_size != k_invalid_ui_size && standalone.gui_view &&
                !standalone.fixed_window_size) {
                auto const physical_pixels =
                    PhysicalSizeFromClapSize({CheckedCast<u16>(requested_clap_size.width),
                                              CheckedCast<u16>(requested_clap_size.height)},
                                             ScaleOfView(*standalone.gui_view));
                LogDebug(ModuleName::Standalone,
                         "Handling resize request, setting parent window to: {} x {}",
                         physical_pixels.width,
                         physical_pixels.height);
                windowing::SetSizeHint(*standalone.gui_view,
                                       windowing::SizeHint::Current,
                                       physical_pixels.width,
                                       physical_pixels.height);
            }
        }

        if (dir_watcher) {
            auto const dirs_to_watch = Array {dso_dir_to_watch};
            auto const outcome = PollDirectoryChanges(*dir_watcher,
                                                      {
                                                          .dirs_to_watch = dirs_to_watch,
                                                          .result_arena = scratch_arena,
                                                          .scratch_arena = scratch_arena,
                                                      });
            if (outcome.HasError()) {
                LogWarning(ModuleName::Standalone, "Failed to poll directory changes: {}", outcome.Error());
            } else {
                for (auto const& dir_changes : outcome.Value()) {
                    if (dir_changes.error) {
                        LogWarning(ModuleName::Standalone, "Directory watcher error: {}", *dir_changes.error);
                        continue;
                    }
                    if (dir_changes.subpath_changesets.size) {
                        for (auto const& changeset : dir_changes.subpath_changesets) {
                            LogInfo(ModuleName::Standalone,
                                    "DSO file change detected: subpath='{}', changes={}",
                                    changeset.subpath,
                                    DirectoryWatcher::ChangeType::ToString(changeset.changes));
                        }

                        HotReloadPlugin(standalone, dso_path, arena);
                    }
                }
            }
        }

        PollDeviceChanges(standalone.devices);

        if (options.midi_stdin && !options.screenshot_region &&
            standalone.stdin_midi.eof.Load(LoadMemoryOrder::Acquire)) {
            if (!stdin_tail_start)
                stdin_tail_start = StdinTailStart {
                    .time = TimePoint::Now(),
                    .frame = standalone.output_level.frames_rendered.Load(LoadMemoryOrder::Relaxed),
                };
            if (StdinTailFinished(standalone, options.tail, *stdin_tail_start)) standalone.quit = true;
        }

        if (!standalone.gui_view) {
            SleepThisThread(16);
        } else {
            auto const st = UpdateGui(standalone);
            if (st != windowing::Status::Success && st != windowing::Status::Failure) return ErrorCode {st};
        }

        scratch_arena.Reset();
    }

    return k_success;
}

enum class Command : u8 { Gui, Render, Screenshot, Count };

constexpr CommandLineArgDefinition k_clap_plugin_path_arg_def {
    .key = "clap-plugin-path",
    .description = "Path to an external CLAP plugin to load instead of the built-in one.",
    .value_type = "path",
    .num_values = 1,
};

constexpr CommandLineArgDefinition k_preset_arg_def {
    .key = "preset",
    .description = "Path to a Floe preset file (.floe-preset) to load on startup.",
    .value_type = "path",
    .num_values = 1,
};

constexpr CommandLineArgDefinition k_fixed_window_size_arg_def {
    .key = "fixed-window-size",
    .description =
        "Force a fixed (non-resizable) window width in pixels; the height follows the GUI's 10:7 aspect ratio. Must be a multiple of 10. Floe doesn't shrink the window to fit the screen, but the window manager may; a warning is printed if the window ends up a different size.",
    .value_type = "width",
    .num_values = 1,
};

constexpr CommandLineArgDefinition k_tempo_arg_def {
    .key = "tempo",
    .description = "Host tempo in BPM, e.g. '96.5'. Default 120.",
    .value_type = "bpm",
    .num_values = 1,
};

static consteval CommandLineArgDefinition WithId(CommandLineArgDefinition def, auto id) {
    def.id = (u32)id;
    return def;
}

enum class GuiArgId : u8 {
    ClapPluginPath,
    Preset,
    FixedWindowSize,
    Tempo,
    ForceMidiChannelZero,
    MidiStdin,
    Tail,
    Headless,
    AppId,
    UiDump,
    Count,
};

constexpr auto k_gui_arg_defs = MakeCommandLineArgDefs<GuiArgId>({
    {
        .id = (u32)GuiArgId::ClapPluginPath,
        .key = k_clap_plugin_path_arg_def.key,
        .description =
            "Path to an external CLAP plugin to load instead of the built-in one - this file is watched and the plugin is hot-reloaded if it changes.",
        .value_type = "path",
        .num_values = 1,
    },
    WithId(k_preset_arg_def, GuiArgId::Preset),
    WithId(k_fixed_window_size_arg_def, GuiArgId::FixedWindowSize),
    WithId(k_tempo_arg_def, GuiArgId::Tempo),
    {
        .id = (u32)GuiArgId::ForceMidiChannelZero,
        .key = "force-midi-channel-zero",
        .description = "Rewrite all incoming MIDI messages to channel 0.",
    },
    {
        .id = (u32)GuiArgId::MidiStdin,
        .key = "midi-stdin",
        .description =
            "Read raw MIDI bytes (status + data) from stdin and feed them to the plugin instead of opening a PortMidi input device. Exits on stdin EOF.",
    },
    {
        .id = (u32)GuiArgId::Tail,
        .key = "tail",
        .description =
            "How long to keep going after stdin closes with --midi-stdin. Either seconds, e.g. '2.5', or a threshold, e.g. '-90dB', meaning until the output has stayed below it for 3 seconds. Default 0.25.",
        .value_type = "seconds|dB",
        .num_values = 1,
    },
    {
        .id = (u32)GuiArgId::Headless,
        .key = "headless",
        .description = "Run without a GUI.",
    },
    {
        .id = (u32)GuiArgId::AppId,
        .key = "app-id",
        .description =
            "Override the windowing system class/app ID (Wayland xdg-shell app_id, X11 WM_CLASS, Windows window class). Defaults to 'org.floe-audio.floe'.",
        .value_type = "id",
        .num_values = 1,
    },
    {
        .id = (u32)GuiArgId::UiDump,
        .key = "ui-dump",
        .description =
            "Write a JSON description of the GUI to the given path whenever it changes: window size, whether anything is still loading, and every interactive element's window-pixel rect with its text, name, value and tooltip. For automation tools that drive the GUI.",
        .value_type = "path",
        .num_values = 1,
    },
});

enum class RenderArgId : u8 { Events, ClapPluginPath, Preset, SampleRate, Gain, Tail, Tempo, Count };

constexpr auto k_render_arg_defs = MakeCommandLineArgDefs<RenderArgId>({
    {
        .id = (u32)RenderArgId::Events,
        .key = "events",
        .description =
            "MIDI events to render. Text file, one event per line: '<seconds> <status> <data...>' with hex MIDI bytes, e.g. '1.5 90 3C 64'. '#' starts a comment. Time 0 is the first sample after the preset has loaded.",
        .value_type = "path",
        .required = true,
        .num_values = 1,
    },
    WithId(k_clap_plugin_path_arg_def, RenderArgId::ClapPluginPath),
    WithId(k_preset_arg_def, RenderArgId::Preset),
    {
        .id = (u32)RenderArgId::SampleRate,
        .key = "sample-rate",
        .description = "Sample rate of the output. Default 48000.",
        .value_type = "hz",
        .num_values = 1,
    },
    {
        .id = (u32)RenderArgId::Gain,
        .key = "gain",
        .description =
            "Gain applied to the output before it's written, so hot sounds don't clip, e.g. '--gain -12'. Default 0.",
        .value_type = "dB",
        .num_values = 1,
    },
    {
        .id = (u32)RenderArgId::Tail,
        .key = "tail",
        .description =
            "How long to keep going after the last event. Either seconds, e.g. '2.5', or a threshold, e.g. '-90dB', meaning until the output has stayed below it for 3 seconds (trailing silence is trimmed). Default -90dB.",
        .value_type = "seconds|dB",
        .num_values = 1,
    },
    WithId(k_tempo_arg_def, RenderArgId::Tempo),
});

constexpr auto k_render_positionals = Array {
    PositionalArgDefinition {.name = "output-flac",
                             .description = "Path of the 24-bit stereo FLAC to write."},
};

enum class ScreenshotArgId : u8 { ClapPluginPath, Preset, FixedWindowSize, MidiStdin, Count };

constexpr auto k_screenshot_arg_defs = MakeCommandLineArgDefs<ScreenshotArgId>({
    WithId(k_clap_plugin_path_arg_def, ScreenshotArgId::ClapPluginPath),
    WithId(k_preset_arg_def, ScreenshotArgId::Preset),
    WithId(k_fixed_window_size_arg_def, ScreenshotArgId::FixedWindowSize),
    {
        .id = (u32)ScreenshotArgId::MidiStdin,
        .key = "midi-stdin",
        .description =
            "Read raw MIDI bytes (status + data) from stdin and feed them to the plugin, e.g. to show held notes.",
    },
});

constexpr auto k_screenshot_positionals = Array {
    PositionalArgDefinition {.name = "output-png", .description = "Path of the PNG to write."},
    PositionalArgDefinition {
        .name = "name",
        .description =
            "Put the GUI into the state of a named screenshot (e.g. 'perform') and capture only its region. An unknown name, such as 'list', prints all the names. Append ':full' (e.g. 'perform:full') to capture the whole window in that state. Without a name, the whole window is captured as it is.",
        .required = false,
    },
};

constexpr auto k_subcommands = MakeSubcommands<Command>({
    {
        .id = (u32)Command::Gui,
        .name = "gui",
        .description = "Run Floe in a window, with audio and MIDI devices.",
        .args = k_gui_arg_defs,
    },
    {
        .id = (u32)Command::Render,
        .name = "render",
        .description = "Render MIDI events to a FLAC file as fast as possible, without a GUI.",
        .args = k_render_arg_defs,
        .positionals = k_render_positionals,
    },
    {
        .id = (u32)Command::Screenshot,
        .name = "screenshot",
        .description =
            "Render the GUI offscreen, write a PNG of it, then exit. The window is 1800 pixels wide unless --fixed-window-size is given, so preferences can't change the picture.",
        .args = k_screenshot_arg_defs,
        .positionals = k_screenshot_positionals,
    },
});

static ValueOrError<Optional<UiSize>, int> FixedWindowSizeArgValue(CommandLineArg const& arg) {
    auto const width = TRY(IntArgValue(arg, k_min_gui_width, k_max_gui_width));
    if (!width) return Optional<UiSize> {};
    if (*width % k_gui_aspect_ratio.width != 0) {
        StdPrintF(StdStream::Err,
                  "Error: --{} must be a multiple of {} (got '{}')\n",
                  arg.info.key,
                  k_gui_aspect_ratio.width,
                  *width);
        return 1;
    }
    auto const size = SizeWithAspectRatio((u16)*width, k_gui_aspect_ratio);
    ASSERT_EQ(size.width, *width);
    return Optional<UiSize> {size};
}

static ValueOrError<RenderTail, int> TailArgValue(CommandLineArg const& arg, RenderTail default_tail) {
    auto const text = arg.Value();
    if (!text) return default_tail;
    auto const tail = ParseRenderTail(*text);
    if (!tail) {
        StdPrintF(StdStream::Err,
                  "Error: --{} must be seconds from 0 to 3600 or a threshold like -90dB (got '{}')\n",
                  arg.info.key,
                  *text);
        return 1;
    }
    return *tail;
}

static ValueOrError<RunOptions, int> GuiRunOptions(ParsedSubcommand const& parsed) {
    auto const arg = [&](GuiArgId id) -> CommandLineArg const& { return parsed.args[ToInt(id)]; };

    if (arg(GuiArgId::Tail).was_provided && !arg(GuiArgId::MidiStdin).was_provided) {
        StdPrintF(StdStream::Err, "Error: --tail requires --midi-stdin\n");
        return 1;
    }

    RunOptions const defaults {};
    return RunOptions {
        .tail = TRY(TailArgValue(arg(GuiArgId::Tail), defaults.tail)),
        .dso_path = arg(GuiArgId::ClapPluginPath).Value(),
        .force_midi_channel_zero = arg(GuiArgId::ForceMidiChannelZero).was_provided,
        .preset_path = arg(GuiArgId::Preset).Value(),
        .fixed_window_size = TRY(FixedWindowSizeArgValue(arg(GuiArgId::FixedWindowSize))),
        .app_id = arg(GuiArgId::AppId).Value(),
        .ui_dump_path = arg(GuiArgId::UiDump).Value(),
        .tempo_bpm = TRY(FloatArgValue(arg(GuiArgId::Tempo), 20, 999)).ValueOr(defaults.tempo_bpm),
        .headless = arg(GuiArgId::Headless).was_provided,
        .midi_stdin = arg(GuiArgId::MidiStdin).was_provided,
    };
}

static ValueOrError<RunOptions, int> RenderRunOptions(ParsedSubcommand const& parsed) {
    auto const arg = [&](RenderArgId id) -> CommandLineArg const& { return parsed.args[ToInt(id)]; };

    f32 gain_db = 0;
    if (auto const text = arg(RenderArgId::Gain).Value()) {
        auto const parsed_gain = ParseRenderGainDb(*text);
        if (!parsed_gain) {
            StdPrintF(StdStream::Err, "Error: --gain must be from -60 to 24 dB (got '{}')\n", *text);
            return 1;
        }
        gain_db = *parsed_gain;
    }

    RunOptions const defaults {};
    return RunOptions {
        .offline_render =
            OfflineRenderOptions {
                .out_flac_path = parsed.positionals[0],
                .events_path = *arg(RenderArgId::Events).Value(),
                .sample_rate = TRY(FloatArgValue(arg(RenderArgId::SampleRate), 8000, 384000)).ValueOr(48000),
                .gain_db = gain_db,
            },
        .tail = TRY(TailArgValue(arg(RenderArgId::Tail), RenderTailUntilSilent {.threshold_db = -90})),
        .dso_path = arg(RenderArgId::ClapPluginPath).Value(),
        .preset_path = arg(RenderArgId::Preset).Value(),
        .tempo_bpm = TRY(FloatArgValue(arg(RenderArgId::Tempo), 20, 999)).ValueOr(defaults.tempo_bpm),
    };
}

static ValueOrError<RunOptions, int> ScreenshotRunOptions(ParsedSubcommand const& parsed) {
    auto const arg = [&](ScreenshotArgId id) -> CommandLineArg const& { return parsed.args[ToInt(id)]; };

    return RunOptions {
        .dso_path = arg(ScreenshotArgId::ClapPluginPath).Value(),
        .screenshot_region = parsed.positionals.size > 1 ? parsed.positionals[1] : "window"_s,
        .screenshot_out_path = parsed.positionals[0],
        .preset_path = arg(ScreenshotArgId::Preset).Value(),
        .fixed_window_size =
            TRY(FixedWindowSizeArgValue(arg(ScreenshotArgId::FixedWindowSize)))
                .ValueOr(SizeWithAspectRatio(k_screenshot_default_width, k_gui_aspect_ratio)),
        .midi_stdin = arg(ScreenshotArgId::MidiStdin).was_provided,
    };
}

static int Main(ArgsCstr args) {
    GlobalInit({
        .init_error_reporting = true,
        .set_main_thread = true,
        .panic_response = PanicResponse::Abort,
    });
    DEFER { GlobalDeinit({.shutdown_error_reporting = true}); };

    // TODO: we should have a OS abstraction for setting the interupt handler (CTRL+C) so we can gracefully
    // exit the program.

    Arena arena {PageAllocator::Instance()};
    auto const parsed = TRY(
        ParseCommandLineSubcommandsStandard(arena,
                                            args,
                                            k_subcommands,
                                            {
                                                .description = "Runs Floe outside of a DAW, for development.",
                                                .version = FLOE_VERSION_STRING,
                                                .default_command = "gui",
                                            }));

    auto const options = ({
        RunOptions result {};
        switch ((Command)parsed.id) {
            case Command::Gui: result = TRY(GuiRunOptions(parsed)); break;
            case Command::Render: result = TRY(RenderRunOptions(parsed)); break;
            case Command::Screenshot: result = TRY(ScreenshotRunOptions(parsed)); break;
            case Command::Count: PanicIfReached();
        }
        result;
    });

    auto const o = Run(options, arena);
    if (o.HasError()) {
        StdPrintF(StdStream::Err, "Error: {}\n", o.Error());
        return 1;
    }
    return 0;
}

int main(int argc, char** argv) {
    auto _ = EnterLogicalMainThread();
    return Main({argc, argv});
}
