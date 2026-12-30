// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/os/threading.hpp"
#include "base/threading/error_notifications.hpp"

#include "shared/app/final_binary_type.hpp"
#include "shared/app/preferences.hpp"
#include "shared/descriptors/constants.hpp"

#include "clap/ext/gui.h"
#include "clap/ext/thread-check.h"
#include "config.h"
#include "plugin/gui/windowing/windowing.hpp"

constexpr char const* k_supported_gui_api =
    IS_WINDOWS ? CLAP_WINDOW_API_WIN32 : (IS_MACOS ? CLAP_WINDOW_API_COCOA : CLAP_WINDOW_API_X11);

// Non-standard clap_plugin_gui API: no window, the GUI renders into an offscreen framebuffer. Never given a
// parent; the host drives updates via timer-support.
constexpr char const* k_floe_offscreen_gui_api = "floe-offscreen";

// CLAP uses logical pixels on macOS or physical pixel on Windows/Linux. The windowing layer always uses
// physical pixels, so a host that sizes one of its views (our standalone) needs to convert. The plugin itself
// uses the functions in app_window_sizes.hpp. See gui.h definitions of CLAP_WINDOW_API_WIN32,
// CLAP_WINDOW_API_COCOA, CLAP_WINDOW_API_X11.
PUBLIC UiSize PhysicalPixelsToClapPixels(windowing::View* view, UiSize size) {
    ASSERT(g_is_logical_main_thread);
    ASSERT(view);
    if constexpr (IS_MACOS) {
        auto scale_factor = windowing::GetScaleFactor(view);
        if (scale_factor > 0) {
            size.width = CheckedCast<u16>(Round(size.width / scale_factor));
            size.height = CheckedCast<u16>(Round(size.height / scale_factor));
        }
    }
    return size;
}

PUBLIC Optional<UiSize> ClapPixelsToPhysicalPixels(windowing::View* view, u32 width, u32 height) {
    ASSERT(g_is_logical_main_thread);
    ASSERT(view);
    if constexpr (IS_MACOS) {
        auto scale_factor = windowing::GetScaleFactor(view);
        if (scale_factor > 0) {
            width = u32(Round(width * scale_factor));
            height = u32(Round(height * scale_factor));
        }
    }
    if (width > LargestRepresentableValue<u16>() || height > LargestRepresentableValue<u16>())
        return k_nullopt;
    return UiSize {(u16)width, (u16)height};
}

// We use the clap extension interface for our plugin and "host" (wrapper) to communicate to each other.
static constexpr char k_floe_clap_extension_id[] = "floe.floe";
static constexpr char k_floe_standalone_host_name[] = "Floe Standalone";
static constexpr char k_floe_standalone_default_app_id[] = "org.floe-audio.floe";

enum class HostDeviceType : u8 { AudioOutput, MidiInput, AudioBackend };

enum class HostDeviceStatus : u8 { Ok, NotConnected, Unavailable };

struct HostDeviceInfo {
    u64 id; // Session-scoped hash of the platform identifier; never 0 for enumerated devices.
    String name; // Display name.
    bool is_default; // Enumerated devices: is the system default. current_device: no explicit selection.

    // MidiInput only: any number of them can be enabled at once.
    bool is_enabled;
    HostDeviceStatus status;
};

struct FloeClapExtensionHost {
    // Optional. If null, the plugin creates its own.
    void* windowing_world;
    void* context;

    // The host has fixed the window size: don't shrink it to fit the screen or resize it from preferences.
    bool fixed_window_size;

    // If set, used in place of the scale factor of the display.
    f64 scale_factor_for_testing;

    ThreadsafeErrorNotifications* error_notifications;

    // All main-thread only.
    u32 (*num_devices)(FloeClapExtensionHost const* host, HostDeviceType type);
    bool (*device_info)(FloeClapExtensionHost const* host,
                        HostDeviceType type,
                        u32 index,
                        HostDeviceInfo* out);
    // AudioOutput and AudioBackend only.
    void (*current_device)(FloeClapExtensionHost const* host, HostDeviceType type, HostDeviceInfo* out);
    bool (*device_has_error)(FloeClapExtensionHost const* host, HostDeviceType type);
    // AudioOutput and AudioBackend only. id == 0 means default device
    void (*set_device)(FloeClapExtensionHost const* host, HostDeviceType type, u64 id);
    void (*set_midi_input_enabled)(FloeClapExtensionHost const* host, u64 id, bool enabled);
    void (*refresh_devices)(FloeClapExtensionHost const* host);

    f64 (*get_tempo)(FloeClapExtensionHost const* host);
    void (*set_tempo)(FloeClapExtensionHost const* host, f64 tempo_bpm);
};

struct FloeClapExtension {
    bool (*state_change_is_pending)(clap_plugin const* plugin) = nullptr;
    bool (*save_gui_state)(clap_plugin const* plugin, Writer& writer) = nullptr;
    bool (*load_gui_state)(clap_plugin const* plugin, String bytes) = nullptr;
    bool (*request_screenshot)(clap_plugin const* plugin, String id_name, String out_path) = nullptr;
    bool (*screenshot_request_pending)(clap_plugin const* plugin) = nullptr;
    // Whether the last request ended without a screenshot being written.
    bool (*screenshot_request_failed)(clap_plugin const* plugin) = nullptr;
    bool (*load_preset_file)(clap_plugin const* plugin, String path) = nullptr;
    bool (*set_ui_dump_path)(clap_plugin const* plugin, String out_path) = nullptr;
};

enum class IsThreadResult : u8 { No, Yes, Unknown };

inline IsThreadResult IsMainThread(clap_host const& host) {
    // Whilst the CLAP-wrapper does support thread-check, it's untrustworthy. We only trust the value of
    // direct CLAP thread-check.
    if (g_final_binary_type == FinalBinaryType::Clap) {
        if (auto const thread_check =
                (clap_host_thread_check const*)host.get_extension(&host, CLAP_EXT_THREAD_CHECK);
            thread_check)
            return thread_check->is_main_thread(&host) ? IsThreadResult::Yes : IsThreadResult::No;
    }
    return IsThreadResult::Unknown;
}

inline IsThreadResult IsAudioThread(clap_host const& host) {
    if (auto const thread_check =
            (clap_host_thread_check const*)host.get_extension(&host, CLAP_EXT_THREAD_CHECK);
        thread_check)
        return thread_check->is_audio_thread(&host) ? IsThreadResult::Yes : IsThreadResult::No;
    else {
        // We can't know for sure without the host's extension since the CLAP spec allows there to be multiple
        // audio threads.
        return IsThreadResult::Unknown;
    }
}

extern clap_plugin_descriptor const g_plugin_info;

// can return null
clap_plugin const* CreateFloeInstance(clap_host const* clap_host);

void OnPollThread(FloeInstanceIndex index);

// These are totally safe with regards to threads and lifetimes since they just work with global atomic bools.
// The GUI doesn't even have to exist.
// [threadsafe]
void RequestGuiUpdate(FloeInstanceIndex index);
bool ConsumeGuiUpdateRequest(FloeInstanceIndex index);
void OnPreferenceChanged(FloeInstanceIndex index, prefs::Key const& key, prefs::Value const* value);

char const* WindowEventString(windowing::EventType type);
