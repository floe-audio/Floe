// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <clap/ext/gui.h>
#include <clap/ext/posix-fd-support.h>
#include <clap/ext/timer-support.h>
#include <clap/host.h>

#include "base/foundation/foundation.hpp"

#include "engine/engine.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/framework/app_window_sizes.hpp"
#include "gui/framework/aspect_ratio.hpp"
#include "gui/framework/gui_frame.hpp"
#include "gui/windowing/windowing.hpp"

constexpr bool k_debug_app_window = false;

constexpr f32 k_default_dpi = 96.0f;
constexpr f32 k_default_gui_width_inches = 10.0f;
constexpr f32 k_max_gui_size_screen_fraction = 0.6f;

struct NativeAppWindowState;

struct DeferredMouseEvent {
    windowing::Event event;
    TimePoint time;
};

struct AppWindow {
    static constexpr uintptr k_update_timer_id = 200;
    static constexpr uintptr k_display_timer_id = 201;
    static constexpr String k_window_class_name = "FloeSampler"_s;

    clap_host const& host;
    FloeInstanceIndex const instance_index;
    prefs::Preferences& prefs;

    windowing::View* view {};
    CursorType current_cursor {CursorType::Default};
    RendererBackend renderer_backend {};
    Renderer* renderer {};
    f64 double_click_time_ms {300.0};
    GuiFrameOutput last_result {};
    GuiFrameInput frame_state {};
    BoundedArray<DeferredMouseEvent, 64> deferred_mouse_events {};
    Optional<GuiState> gui {};
    Optional<clap_id> clap_timer_id {};
    Optional<int> clap_posix_fd {};
    bool update_timer_running {};
    bool display_timer_running {}; // Only while animating, if the renderer doesn't pace frames itself.
    bool display_timer_unsupported {};
    // No windowing view: the GUI renders into a framebuffer.
    bool offscreen {};
    UiSize offscreen_size {};
    bool inside_update {};
    bool frame_skipped {}; // An update was due but the renderer was still busy with the previous frame.
    TimePoint last_render_time {};
    bool last_frame_wanted_next {};
    FrameClock frame_clock {};
    bool first_update_made {};
    bool wanted_focus_last_update {};
    WindowSizeState size_state {};
    Arena file_picker_result_arena {Malloc::Instance()};
    NativeAppWindowState* native_state;
};

enum class AppWindowErrorCode : u8 {
    UnknownError,
    Unsupported,
    BackendFailed,
    RegistrationFailed,
    RealizeFailed,
    SetFormatFailed,
    CreateContextFailed,
};

extern ErrorCodeCategory const app_window_error_code;

inline ErrorCodeCategory const& ErrorCategoryForEnum(AppWindowErrorCode) { return app_window_error_code; }

// See app_window_sizes.hpp for the units used here. native_parent_hint is used to find the right display
// before the window exists; it may be null.

// Physical pixels per logical pixel, for the display the window is on. Before the window is on a display
// it's a best guess.
f64 ScaleFactor(AppWindow& window, void* native_parent_hint = nullptr);
WindowScale ScaleOfWindow(AppWindow& window, void* native_parent_hint = nullptr);

// The size for a window when the user hasn't chosen one, CLAP pixels.
UiSize DefaultClapSize(AppWindow& window, void* native_parent_hint = nullptr);

// The size from the user's preferences, else the default; bounded to the screen. CLAP pixels.
UiSize PreferredClapSize(AppWindow& window, void* native_parent_hint = nullptr);

// CLAP pixels. Resolves the screen via the realised view if available, else the given hint (e.g. the
// parent window), else platform fallbacks.
Optional<UiSize> ScreenSizeForWindow(AppWindow& window, void* native_handle_hint = nullptr);

ErrorCodeOr<void> Init(AppWindow& window);
void Deinit(AppWindow& window);

// Alternative to Init: no window, the GUI renders into a framebuffer. Updates are driven by the host's CLAP
// timer. Use the rest of the API as normal, except SetParent.
bool OffscreenSupported();
ErrorCodeOr<void> InitOffscreen(AppWindow& window);

void OnClapTimer(AppWindow& window, clap_id timer_id);

void OnPosixFd(AppWindow& window, int fd);

ErrorCodeOr<void> SetParent(AppWindow& window, clap_window_t const& parent);

// CLAP pixels.
bool SetClapSize(AppWindow& window, UiSize new_size);
UiSize GetClapSize(AppWindow& window, void* native_parent_hint = nullptr);

// Asks the host to resize our window. If it accepts, the size is applied: the host doesn't have to call
// set_size.
bool RequestClapSizeFromHost(AppWindow& window, UiSize new_size);

// If the scale factor isn't the one the window's size was configured with, resizes so that the window
// looks the same size as before. Returns true if anything changed.
bool SyncSizeWithScaleFactor(AppWindow& window);

// Physical pixels.

UiSize GetSize(AppWindow& window);

ErrorCodeOr<void> SetVisible(AppWindow& window, bool visible, Engine& engine);

// We mostly use the windowing layer to abstract away the OS, however we sometimes still need some
// particulars. Internal only.
namespace native {

void InitNativeState(AppWindow&);
void DeinitNativeState(AppWindow&);

// Due to the way Windows, Linux and macOS handle file browsers, we have this design:
// - This function may or may not block, depending on the platform.
// - Either way, it will at some point fill GuiFrameInput::file_picker_results with the selected file paths
//   for the application to consume on its next frame.
ErrorCodeOr<void> OpenNativeFilePicker(AppWindow& window, FilePickerDialogOptions const& options);
void CloseNativeFilePicker(AppWindow& window);

// Returns true to request the platform to update the GUI.
bool NativeFilePickerOnClientMessage(AppWindow& window, uintptr data1, uintptr data2);
// Called regularly from the GUI timer. Returns true to request the platform to update the GUI.
bool PollNativeFilePicker(AppWindow& window);

f64 DoubleClickTimeMs(AppWindow const& window);
// Physical pixels per logical pixel. Only called for windows that aren't offscreen.
f64 ScaleFactor(AppWindow const& window, void* native_parent_hint);

// CLAP pixels. native_window is a best-effort hint for which monitor; may be null.
UiSize DefaultClapSize(void* native_window);

// CLAP pixels. native_window is a best-effort hint for which monitor; may be null. So may view.
Optional<UiSize> ScreenSizeClapPixels(windowing::View const* view, void* native_window);

// Linux only
int DisplayFd(windowing::View const& view);

} // namespace native

// Internal.
UiSize DefaultUiSizeInternal(UiSize screen_size, f32 dpi);
