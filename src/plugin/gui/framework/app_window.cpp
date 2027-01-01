// Copyright 2024-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app_window.hpp"

#include <clap/ext/posix-fd-support.h>
#include <clap/ext/timer-support.h>
#include <clap/host.h>
#include <stb_image_write.h>

#include "base/foundation/foundation.hpp"
#include "base/json/json_writer.hpp"
#include "base/os/filesystem.hpp"

#include "shared/app/error_reporting.hpp"

#include "aspect_ratio.hpp"
#include "clap_interface/plugin.hpp"
#include "engine/engine.hpp"
#include "gui/core/gui_prefs.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/windowing/windowing.hpp"
#include "gui_frame.hpp"
#include "renderer_native.hpp"

ErrorCodeCategory const app_window_error_code {
    .category_id = "APPW",
    .message = [](Writer& writer, ErrorCode code) -> ErrorCodeOr<void> {
        String str {};
        switch ((AppWindowErrorCode)code.code) {
            case AppWindowErrorCode::UnknownError: str = "unknown error"; break;
            case AppWindowErrorCode::Unsupported: str = "unsupported"; break;
            case AppWindowErrorCode::BackendFailed: str = "backend init failed"; break;
            case AppWindowErrorCode::RegistrationFailed: str = "registration failed"; break;
            case AppWindowErrorCode::RealizeFailed: str = "realize failed"; break;
            case AppWindowErrorCode::SetFormatFailed: str = "set format failed"; break;
            case AppWindowErrorCode::CreateContextFailed: str = "create context failed"; break;
        }
        return writer.WriteChars(str);
    },
};

static ErrorCodeOr<void> Required(windowing::Status status) {
    switch (status) {
        case windowing::Status::Success: return k_success;

        case windowing::Status::Unsupported: return ErrorCode {AppWindowErrorCode::Unsupported};
        case windowing::Status::Failure:
        case windowing::Status::UnknownError: return ErrorCode {AppWindowErrorCode::UnknownError};
        case windowing::Status::BackendFailed: return ErrorCode {AppWindowErrorCode::BackendFailed};
        case windowing::Status::RegistrationFailed: return ErrorCode {AppWindowErrorCode::RegistrationFailed};
        case windowing::Status::RealizeFailed: return ErrorCode {AppWindowErrorCode::RealizeFailed};
        case windowing::Status::SetFormatFailed: return ErrorCode {AppWindowErrorCode::SetFormatFailed};
        case windowing::Status::CreateContextFailed:
            return ErrorCode {AppWindowErrorCode::CreateContextFailed};

        // Bugs
        case windowing::Status::BadBackend: Panic("Invalid or missing backend");
        case windowing::Status::BadConfiguration: Panic("Invalid view configuration");
        case windowing::Status::BadParameter: Panic("Invalid parameter");
    }
    return k_success;
}

UiSize DefaultUiSizeInternal(UiSize screen_size, f32 dpi) {
    ASSERT(dpi > 2 && dpi < 2000);
    UiSize const max_size {
        CheckedCast<u16>(screen_size.width * k_max_gui_size_screen_fraction),
        CheckedCast<u16>(screen_size.height * k_max_gui_size_screen_fraction),
    };

    auto result = SizeWithAspectRatio(CheckedCast<u16>(k_default_gui_width_inches * dpi), k_gui_aspect_ratio);

    LogDebug(ModuleName::Gui,
             "dpi {}, screen size {}, max size {}, proposed size {}",
             dpi,
             screen_size,
             max_size,
             result);

    if (result.width > max_size.width || result.height > max_size.height) {
        auto const constrained = NearestAspectRatioSizeInsideSize(max_size, k_gui_aspect_ratio);
        LogDebug(ModuleName::Gui, "constrained to max size: {}", constrained);
        if (constrained) result = *constrained;
    }

    if (result.width < k_min_gui_width) result = SizeWithAspectRatio(k_min_gui_width, k_gui_aspect_ratio);

    return result;
}

enum class SetTimerType : u8 { Start, Stop };

static void RegisterClapTimer(AppWindow& window) {
    if (window.clap_timer_id) return;
    if (auto const timer_support_extension =
            (clap_host_timer_support const*)window.host.get_extension(&window.host, CLAP_EXT_TIMER_SUPPORT);
        timer_support_extension && timer_support_extension->register_timer) {
        clap_id timer_id;
        if (timer_support_extension->register_timer(&window.host,
                                                    (u32)(1000.0 / k_gui_refresh_rate_hz),
                                                    &timer_id)) {
            window.clap_timer_id = timer_id;
        } else
            LogError(ModuleName::Gui, "failed to register timer");
    }
}

static void SetTimers(AppWindow& window, SetTimerType type) {
    switch (type) {
        case SetTimerType::Start: {
            // Offscreen, the host's CLAP timer is the only thing that drives updates.
            if (window.offscreen) {
                RegisterClapTimer(window);
                break;
            }

            // Set the timer if not already running.
            if (!window.update_timer_running) {
                if (auto const status = windowing::StartTimer(*window.view,
                                                              window.k_update_timer_id,
                                                              1.0 / (f64)k_gui_refresh_rate_hz);
                    status == windowing::Status::Success) {
                    window.update_timer_running = true;
                } else {
                    ReportError(ErrorLevel::Warning,
                                SourceLocationHash(),
                                "Failed to start update timer: {}",
                                ({
                                    String s {};
                                    switch (status) {
                                        case windowing::Status::Failure:
                                            s = "timers not supported by system";
                                            break;
                                        case windowing::Status::UnknownError: s = "unknown failure"; break;
                                        default: Panic("unexpected windowing status");
                                    }
                                    s;
                                }));
                };
            }

            // Set the CLAP timer/fd if not already done.
            // https://nakst.gitlab.io/tutorial/clap-part-3.html
            if constexpr (IS_LINUX) {
                if (!window.clap_posix_fd) {
                    if (auto const posix_fd_extension =
                            (clap_host_posix_fd_support const*)
                                window.host.get_extension(&window.host, CLAP_EXT_POSIX_FD_SUPPORT);
                        posix_fd_extension && posix_fd_extension->register_fd) {
                        auto const fd = native::DisplayFd(*window.view);
                        ASSERT(fd != -1);
                        if (posix_fd_extension->register_fd(&window.host, fd, CLAP_POSIX_FD_READ))
                            window.clap_posix_fd = fd;
                        else
                            LogError(ModuleName::Gui, "failed to register fd {}", fd);
                    }
                }

                RegisterClapTimer(window);
            }
            break;
        }
        case SetTimerType::Stop: {
            if constexpr (IS_LINUX) {
                if (window.clap_posix_fd) {
                    auto const ext = (clap_host_posix_fd_support const*)window.host.get_extension(
                        &window.host,
                        CLAP_EXT_POSIX_FD_SUPPORT);
                    if (ext && ext->unregister_fd) {
                        bool const success = ext->unregister_fd(&window.host, *window.clap_posix_fd);
                        if (!success) LogError(ModuleName::Gui, "failed to unregister fd");
                    }
                    window.clap_posix_fd = k_nullopt;
                }
            }

            if (window.clap_timer_id) {
                auto const ext =
                    (clap_host_timer_support const*)window.host.get_extension(&window.host,
                                                                              CLAP_EXT_TIMER_SUPPORT);
                if (ext && ext->unregister_timer) {
                    bool const success = ext->unregister_timer(&window.host, *window.clap_timer_id);
                    if (!success) LogError(ModuleName::Gui, "failed to unregister timer");
                }
                window.clap_timer_id = k_nullopt;
            }

            if (window.view) {
                if (window.update_timer_running) {
                    windowing::StopTimer(*window.view, window.k_update_timer_id);
                    window.update_timer_running = false;
                }
                if (window.display_timer_running) {
                    windowing::StopTimer(*window.view, window.k_display_timer_id);
                    window.display_timer_running = false;
                }
            }
            break;
        }
    }
}

inline FloeClapExtensionHost const* CustomFloeHost(clap_host const& host) {
    return (FloeClapExtensionHost const*)host.get_extension(&host, k_floe_clap_extension_id);
}

// Every frame can be slow, which would push everything else out of the log's fixed-size buffer.
static void LogIfSlow(Stopwatch& stopwatch, String message) {
    ASSERT(g_is_logical_main_thread);
    auto const elapsed = stopwatch.MillisecondsElapsed();
    if (elapsed <= 10) return;

    constexpr f64 k_min_seconds_between_logs = 10;
    static Optional<TimePoint> last_log_time {};
    static u32 num_not_logged = 0;
    if (last_log_time && (TimePoint::Now() - *last_log_time) < k_min_seconds_between_logs) {
        ++num_not_logged;
        return;
    }

    LogWarning(ModuleName::Gui,
               "{} took {}ms ({} other slow updates since last logged)",
               message,
               elapsed,
               num_not_logged);
    last_log_time = TimePoint::Now();
    num_not_logged = 0;
}

// Animation frames come from the renderer or the display timer, in time with the display.
static bool FramesFollowDisplay(AppWindow const& window) {
    return window.display_timer_running || (window.renderer && window.renderer->PacesFrames());
}

static void SyncDisplayTimer(AppWindow& window, bool wanted) {
    if (window.offscreen || window.display_timer_unsupported) return;
    wanted = wanted && !window.renderer->PacesFrames();
    if (wanted == window.display_timer_running) return;
    if (wanted) {
        auto const status = windowing::StartDisplayTimer(*window.view, window.k_display_timer_id);
        window.display_timer_running = status == windowing::Status::Success;
        window.display_timer_unsupported = status == windowing::Status::Unsupported;
    } else {
        windowing::StopTimer(*window.view, window.k_display_timer_id);
        window.display_timer_running = false;
    }
}

static bool IsUpdateNeeded(AppWindow& window) {
    bool update_needed = false;

    // Until the GUI has been run, we can't know about its requirements and whether we can be more idle or
    // not.
    if (!window.first_update_made) update_needed = true;

    if (window.gui && ConsumeGuiUpdateRequest(window.gui->engine.instance_index)) update_needed = true;

    if (window.deferred_mouse_events.size) update_needed = true;

    if (window.frame_skipped || (window.renderer && window.renderer->FrameWasLost())) update_needed = true;

    if (window.last_result.wants.update_interval > GuiFrameOutput::UpdateInterval::Sleep) {
        // The update timer takes over if frames that follow the display stall.
        constexpr f64 k_paced_frame_stall_seconds = 0.1;
        if (!FramesFollowDisplay(window) ||
            TimePoint::Now() - window.last_render_time > k_paced_frame_stall_seconds)
            update_needed = true;
    }

    window.last_result.timed_wakeups.RemoveIf([&](u64 const&, TimePoint const& t) {
        if (TimePoint::Now() >= t) {
            update_needed = true;
            return true;
        }
        return false;
    });

    return update_needed;
}

static ModifierFlags CreateModifierFlags(u32 mod_flags) {
    ModifierFlags result {};
    if (mod_flags & windowing::k_mod_shift) result.Set(ModifierKey::Shift);
    if (mod_flags & windowing::k_mod_ctrl) result.Set(ModifierKey::Ctrl);
    if (mod_flags & windowing::k_mod_alt) result.Set(ModifierKey::Alt);
    if (mod_flags & windowing::k_mod_super) result.Set(ModifierKey::Super);
    return result;
}

static bool EventWheel(AppWindow& window, windowing::ScrollEvent const& scroll_event) {
    window.frame_state.modifiers = CreateModifierFlags(scroll_event.state);

    // IMPROVE: support horizontal scrolling
    // Don't check the direction: a trackpad swipe that's not perfectly vertical is
    // ScrollDirection::Smooth.
    if (scroll_event.dy == 0) return false;

    auto const delta_lines = (f32)scroll_event.dy;
    window.frame_state.mouse_scroll_delta_in_lines += delta_lines;
    if (window.last_result.wants.mouse_scroll) return true;
    return false;
}

static bool EventMotion(AppWindow& window, windowing::MotionEvent const& motion_event) {
    window.frame_state.modifiers = CreateModifierFlags(motion_event.state);

    auto const new_cursor_pos = f32x2 {(f32)motion_event.x, (f32)motion_event.y};
    bool result = false;
    window.frame_state.cursor_pos = new_cursor_pos;

    for (auto& btn : window.frame_state.mouse_buttons) {
        if (btn.is_down) {
            if (!btn.is_dragging) btn.dragging_started = true;
            btn.is_dragging = true;
        }
    }

    if (window.last_result.mouse_tracked_rects.size == 0 || window.last_result.wants.mouse_capture ||
        window.last_result.wants.mouse_motion_redraw) {
        result = true;
    } else if (IsUpdateNeeded(window)) {
        return true;
    } else {
        for (auto const i : Range(window.last_result.mouse_tracked_rects.size)) {
            auto& item = window.last_result.mouse_tracked_rects[i];
            bool const mouse_over = item.rect.Contains(window.frame_state.cursor_pos);
            if (mouse_over && !item.mouse_over) {
                // cursor just entered
                item.mouse_over = mouse_over;
                result = true;
                break;
            } else if (!mouse_over && item.mouse_over) {
                // cursor just left
                item.mouse_over = mouse_over;
                result = true;
                break;
            }
        }
    }

    return result;
}

static bool EventPointerIn(AppWindow& window, windowing::CrossingEvent const& crossing_event) {
    window.frame_state.modifiers = CreateModifierFlags(crossing_event.state);

    auto const new_cursor_pos = f32x2 {(f32)crossing_event.x, (f32)crossing_event.y};
    if (All(new_cursor_pos == window.frame_state.cursor_pos)) return false;
    window.frame_state.cursor_pos = new_cursor_pos;
    return true;
}

static bool EventPointerOut(AppWindow& window) {
    // A held button means the interaction continues outside the window: the pointer is grabbed and the
    // active widget must keep tracking it.
    for (auto const& btn : window.frame_state.mouse_buttons)
        if (btn.is_down) return false;

    if (window.frame_state.cursor_pos.x < 0) return false;

    // A negative position is our 'cursor isn't in the window' value; no widget rect contains it so nothing
    // is hovered and tooltips fade away.
    window.frame_state.cursor_pos = {-1, -1};
    return true;
}

static Optional<MouseButton> RemapMouseButton(u32 button) {
    switch (button) {
        case 0: return MouseButton::Left;
        case 1: return MouseButton::Right;
        case 2: return MouseButton::Middle;
    }
    return k_nullopt;
}

static bool EventMouseButton(AppWindow& window,
                             windowing::ButtonEvent const& button_event,
                             bool is_down,
                             TimePoint time) {
    window.frame_state.modifiers = CreateModifierFlags(button_event.state);

    auto const button = RemapMouseButton(button_event.button);
    if (!button) return false;

    auto& btn = window.frame_state.mouse_buttons[ToInt(*button)];

    auto const point = f32x2 {(f32)button_event.x, (f32)button_event.y};
    GuiFrameInput::MouseButtonState::Event const e {
        .point = point,
        .time = time,
        .modifiers = window.frame_state.modifiers,
        .is_double_click = is_down
                               ? (All(Abs(btn.last_press.point - point) < f32x2(7)) &&
                                  (e.time - btn.last_press.time) <= (window.double_click_time_ms / 1000.0))
                               : btn.last_press.is_double_click,
    };

    if (e.is_double_click)
        LogDebug(ModuleName::Gui, "Mouse button {} double-clicked at {}, {}", *button, e.point.x, e.point.y);

    if (is_down) {
        btn.is_down = e;
        btn.last_press = e;
        btn.presses.Append(window.frame_state.event_arena, e);
    } else {
        btn.is_down = k_nullopt;
        btn.last_release = e;
        if (btn.is_dragging) btn.dragging_ended = true;
        btn.is_dragging = false;
        btn.releases.Append(window.frame_state.event_arena, e);
    }

    return true;
}

static bool ApplyMouseEvent(AppWindow& window, DeferredMouseEvent const& mouse_event) {
    auto const& event = mouse_event.event;
    switch (event.type) {
        case windowing::EventType::ButtonPress:
        case windowing::EventType::ButtonRelease:
            return EventMouseButton(window,
                                    event.button,
                                    event.type == windowing::EventType::ButtonPress,
                                    mouse_event.time);
        case windowing::EventType::Motion: return EventMotion(window, event.motion);
        case windowing::EventType::Scroll: return EventWheel(window, event.scroll);
        case windowing::EventType::PointerIn: return EventPointerIn(window, event.crossing);
        case windowing::EventType::PointerOut: return EventPointerOut(window);
        default: PanicIfReached();
    }
    return false;
}

// A frame only sees the current is_down state of each button, so a press and its release arriving before the
// same frame would cancel out.
static bool ConflictsWithUnprocessedInput(GuiFrameInput const& frame_state, windowing::Event const& event) {
    if (event.type != windowing::EventType::ButtonPress && event.type != windowing::EventType::ButtonRelease)
        return false;

    auto const button = RemapMouseButton(event.button.button);
    if (!button) return false;
    auto const& btn = frame_state.Mouse(*button);

    if (event.type == windowing::EventType::ButtonRelease) return btn.presses.size != 0;
    return btn.releases.size != 0;
}

static bool ApplyOrDeferMouseEvent(AppWindow& window, windowing::Event const& event) {
    DeferredMouseEvent const mouse_event {.event = event, .time = TimePoint::Now()};

    // Once one event is deferred, all following ones must be too to keep them in order.
    if (window.deferred_mouse_events.size || ConflictsWithUnprocessedInput(window.frame_state, event)) {
        if (TryAppend(window.deferred_mouse_events, mouse_event)) return true;

        for (auto const& deferred : window.deferred_mouse_events)
            ApplyMouseEvent(window, deferred);
        Clear(window.deferred_mouse_events);
    }

    return ApplyMouseEvent(window, mouse_event);
}

// Returns true if any events were applied.
static bool ApplyDeferredMouseEvents(AppWindow& window) {
    usize num_applied = 0;
    for (auto const& deferred : window.deferred_mouse_events) {
        if (ConflictsWithUnprocessedInput(window.frame_state, deferred.event)) break;
        ApplyMouseEvent(window, deferred);
        ++num_applied;
    }
    Remove(window.deferred_mouse_events, 0, num_applied);
    return num_applied != 0;
}

static bool EventKeyRegular(AppWindow& window, KeyCode key_code, bool is_down, ModifierFlags modifiers) {
    auto& key = window.frame_state.keys[ToInt(key_code)];
    if (is_down) {
        key.presses_or_repeats.Append(window.frame_state.event_arena, {modifiers});
        if (!key.is_down) key.presses.Append(window.frame_state.event_arena, {modifiers});
    } else {
        key.releases.Append(window.frame_state.event_arena, {modifiers});
    }
    key.is_down = is_down;

    if (window.last_result.wants.text_input) return true;
    if (window.last_result.wants.keyboard_keys.Get(ToInt(key_code))) return true;
    return false;
}

static Optional<KeyCode> RemapKeyCode(u32 key) {
    switch (key) {
        case windowing::k_key_tab: return KeyCode::Tab;
        case windowing::k_key_left: return KeyCode::LeftArrow;
        case windowing::k_key_right: return KeyCode::RightArrow;
        case windowing::k_key_up: return KeyCode::UpArrow;
        case windowing::k_key_down: return KeyCode::DownArrow;
        case windowing::k_key_page_up: return KeyCode::PageUp;
        case windowing::k_key_page_down: return KeyCode::PageDown;
        case windowing::k_key_home: return KeyCode::Home;
        case windowing::k_key_end: return KeyCode::End;
        case windowing::k_key_delete: return KeyCode::Delete;
        case windowing::k_key_backspace: return KeyCode::Backspace;
        case windowing::k_key_enter: return KeyCode::Enter;
        case windowing::k_key_escape: return KeyCode::Escape;
        case windowing::k_key_f1: return KeyCode::F1;
        case windowing::k_key_f2: return KeyCode::F2;
        case windowing::k_key_f3: return KeyCode::F3;
        case windowing::k_key_shift_l: return KeyCode::ShiftL;
        case windowing::k_key_shift_r: return KeyCode::ShiftR;
        case 'a': return KeyCode::A;
        case 'c': return KeyCode::C;
        case 'v': return KeyCode::V;
        case 'x': return KeyCode::X;
        case 'y': return KeyCode::Y;
        case 'z': return KeyCode::Z;
        case 'f': return KeyCode::F;
    }
    return k_nullopt;
}

static bool EventKey(AppWindow& window, windowing::KeyEvent const& key_event, bool is_down) {
    LogDebug(ModuleName::Gui,
             "key event: key: {}, state: {}, is_down: {}",
             key_event.key,
             key_event.state,
             is_down);
    window.frame_state.modifiers = CreateModifierFlags(key_event.state);
    if (auto const key_code = RemapKeyCode(key_event.key))
        return EventKeyRegular(window, *key_code, is_down, CreateModifierFlags(key_event.state));
    return false;
}

static bool EventText(AppWindow& window, windowing::TextEvent const& text_event) {
    LogDebug(ModuleName::Gui, "char event: {}", text_event.character);
    window.frame_state.modifiers = CreateModifierFlags(text_event.state);
    AppendOrDrop(window.frame_state.input_utf32_chars, text_event.character);
    if (window.last_result.wants.text_input) return true;
    return false;
}

static void CreateRenderer(AppWindow& window) {
    ZoneScoped;
    auto renderer = CreateNewRenderer(window.renderer_backend);

    auto const outcome = window.offscreen ? renderer->Init(GetSize(window), nullptr, nullptr)
                                          : renderer->Init(GetSize(window),
                                                           (void*)windowing::GetNativeView(*window.view),
                                                           windowing::GetNativeDisplay(*window.view));
    if (outcome.HasError()) {
        LogError(ModuleName::Gui, "Failed to init renderer: {}", outcome.Error());
        delete renderer;
        return;
    }

    window.renderer = renderer;
}

static void DestroyRenderer(AppWindow& window) {
    ZoneScoped;
    if (window.renderer) {
        window.renderer->Deinit();
        delete window.renderer;
        window.renderer = nullptr;
    }
}

// Data offer is where we decide if we want to accept data from the OS.
static bool EventDataOffer(AppWindow& window, windowing::DataOfferEvent const& data_offer) {
    windowing::AcceptOffer(*window.view, data_offer);

    switch (data_offer.clipboard) {
        case windowing::Clipboard::General: return true;

        // We don't find out which files they are until they're dropped, so we accept any. This is called for
        // every movement of the drag, and nothing we draw depends on it, so there's no need for a new frame.
        case windowing::Clipboard::Drag: return false;
    }
    return false;
}

// After we've accepted an offer, we get the data.
static bool EventData(AppWindow& window, windowing::DataEvent const& data_event) {
    auto& frame_state = window.frame_state;
    auto& arena = frame_state.event_arena;
    switch (data_event.clipboard) {
        case windowing::Clipboard::General:
            frame_state.clipboard_text = windowing::GetPastedText(*window.view, arena);
            return frame_state.clipboard_text.size != 0;
        case windowing::Clipboard::Drag:
            for (auto const path : windowing::GetDroppedFiles(*window.view, arena))
                frame_state.dropped_files.Append(arena, path);
            return frame_state.dropped_files.size != 0;
    }
    return false;
}

static void BeginFrame(GuiFrameInput& frame_state, TimePoint time) {
    if (All(frame_state.cursor_pos < f32x2 {0, 0} || frame_state.cursor_pos_prev < f32x2 {0, 0})) {
        // if mouse just appeared or disappeared (negative coordinate) we cancel out movement by setting
        // to zero
        frame_state.cursor_delta = {0, 0};
    } else {
        frame_state.cursor_delta = frame_state.cursor_pos - frame_state.cursor_pos_prev;
    }

    frame_state.current_time = time;

    if (frame_state.time_prev)
        frame_state.delta_time = (f32)(frame_state.current_time - frame_state.time_prev);
    else
        frame_state.delta_time = 0;
}

static void EndFrame(GuiFrameInput& frame_state) {
    frame_state.cursor_pos_prev = frame_state.cursor_pos;
    frame_state.time_prev = frame_state.current_time;
}

static void ClearImpermanentState(GuiFrameInput& frame_state) {
    for (auto& btn : frame_state.mouse_buttons) {
        btn.dragging_started = false;
        btn.dragging_ended = false;
        btn.presses.Clear();
        btn.releases.Clear();
    }

    for (auto& key : frame_state.keys) {
        key.presses.Clear();
        key.releases.Clear();
        key.presses_or_repeats.Clear();
    }

    frame_state.file_picker_results.Clear();
    frame_state.dropped_files.Clear();
    frame_state.input_utf32_chars = {};
    frame_state.mouse_scroll_delta_in_lines = 0;
    frame_state.clipboard_text = {};
    frame_state.event_arena.Reset();
    ++frame_state.update_count;
}

static void ClearImpermanentState(GuiFrameOutput& frame_output) {
    frame_output.wants = {};
    Clear(frame_output.mouse_tracked_rects);
    Clear(frame_output.set_clipboard_text);
    frame_output.file_picker_dialog = k_nullopt;
    frame_output.file_picker_options_arena.Reset();
    Clear(frame_output.draw_lists);
}

static bool WantsKeyboardFocus(GuiFrameOutput& frame_output) {
    return frame_output.wants.text_input || frame_output.wants.keyboard_keys.AnyValuesSet();
}

static void RequestAllKeyboardEvents(AppWindow& window, bool wants_focus) {
    windowing::SetWantsAllKeyboardEvents(
        *window.view,
        wants_focus,
        [](windowing::View& view, windowing::Event const& event) -> bool {
            auto& window = *(AppWindow*)windowing::GetHandle(view);
            switch (event.type) {
                case windowing::EventType::Text: return window.last_result.wants.text_input;
                case windowing::EventType::KeyPress:
                case windowing::EventType::KeyRelease:
                    if (window.last_result.wants.text_input) return true;
                    if (auto const key_code = RemapKeyCode(event.key.key);
                        key_code && window.last_result.wants.keyboard_keys.Get(ToInt(*key_code)))
                        return true;
                    return false;
                default:
            }
            return false;
        });
}

static void HandlePostUpdateRequests(AppWindow& window) {
    if (window.offscreen) return;

    if (window.last_result.wants.cursor_type != window.current_cursor) {
        window.current_cursor = window.last_result.wants.cursor_type;
        windowing::SetCursor(*window.view, ({
            windowing::CursorType cursor = windowing::CursorType::Arrow;
            switch (window.last_result.wants.cursor_type) {
                case CursorType::Default: cursor = windowing::CursorType::Arrow; break;
                case CursorType::Hand: cursor = windowing::CursorType::Hand; break;
                case CursorType::IBeam: cursor = windowing::CursorType::Caret; break;
                case CursorType::AllArrows: cursor = windowing::CursorType::AllScroll; break;
                case CursorType::HorizontalArrows: cursor = windowing::CursorType::LeftRight; break;
                case CursorType::VerticalArrows: cursor = windowing::CursorType::UpDown; break;
                case CursorType::UpLeftDownRight: cursor = windowing::CursorType::UpLeftDownRight; break;
                case CursorType::Count: break;
            }
            cursor;
        }));
    }

    auto const wants_focus = WantsKeyboardFocus(window.last_result);
    if (wants_focus != window.wanted_focus_last_update) RequestAllKeyboardEvents(window, wants_focus);
    window.wanted_focus_last_update = wants_focus;

    if (window.last_result.wants.clipboard_text_paste) {
        LogDebug(ModuleName::Gui, "requesting OS to give us clipboard");
        // IMPORTANT: this will call into our event handler function right from here rather than queue things
        // up.
        windowing::Paste(*window.view);
    }

    if (window.last_result.set_clipboard_text.size) {
        auto& cb = window.last_result.set_clipboard_text;
        LogDebug(ModuleName::Gui, "requesting copy into OS clipboard, size: {}", cb.size);
        windowing::SetClipboardText(*window.view, cb);
    }

    if (window.last_result.file_picker_dialog)
        if (auto const o = native::OpenNativeFilePicker(window, *window.last_result.file_picker_dialog);
            o.HasError()) {
            ReportError(ErrorLevel::Error,
                        SourceLocationHash(),
                        "Failed to open file picker dialog: {}",
                        o.Error());
        }
}

static void FinishScreenshotRequest(AppWindow& window, bool failed) {
    window.last_result.request_screenshot = k_nullopt;
    window.last_result.screenshot_request_failure.size = 0;
    if (window.gui) {
        window.frame_state.requested_screenshot_id_name.size = 0;
        window.frame_state.requested_screenshot_output_path.size = 0;
        window.frame_state.requested_screenshot_full_window = false;
        window.frame_state.requested_screenshot_failed = failed;
    }
}

static void UpdateAndRender(AppWindow& window) {
    if (!window.renderer) return;
    if constexpr (!IS_MACOS) // Doesn't seem to work on macOS.
        if (!window.offscreen && !windowing::GetVisible(*window.view)) return;

    Stopwatch sw {};
    DEFER { LogIfSlow(sw, "GUI update"); };

    auto const window_size = GetSize(window);
    if (window_size.width < k_min_gui_width || window_size.width > k_max_gui_width) {
        // Despite our best efforts, the window size might not be ideal for us.
        // We don't want to handle all the edge cases of tiny or huge windows, so we just don't update.
        return;
    }

    // The timer tries again shortly, or the renderer asks for a redraw sooner.
    if (!window.renderer->ReadyForFrame()) {
        window.frame_skipped = true;
        return;
    }
    window.frame_skipped = false;

    auto const native_window = window.offscreen ? nullptr : (void*)windowing::GetNativeView(*window.view);

    if (window.frame_state.window_size != window_size) {
        // When Floe resizes, all graphics scale up. Resizing is really 'rescaling'. Therefore, we delete our
        // textures if the window size changes so fonts/images are more appropriate for the new window size.
        // Our app knows these resources can disappear at any time and will recreate them.
        window.renderer->DestroyAllTextures();
        window.renderer->DestroyFontTexture();

        // We notify the renderer of the resize here because it gives the renderer freer scope in this
        // Expose event rather than in a Configure event (where some graphics usage might be invalid).
        window.renderer->OnResize(window_size, native_window);
    }

    window.frame_state.renderer = window.renderer;
    window.frame_state.native_window = native_window;
    window.frame_state.window_size = window_size;
    window.frame_state.windowing_view = window.view;
    window.frame_state.window_scale = {
        .scale_factor = window.size_state.configured_physical_size ? window.size_state.configured_scale_factor
                                                                   : ScaleFactor(window),
    };

    constexpr auto k_points_in_width = 1000.0f; // 1000 just because it's easy to work with
    window.frame_state.pixels_per_ww = (f32)window.frame_state.window_size.width / k_points_in_width;

    // Only for frames that start in time with the display.
    auto const paced_frame_time = ({
        Optional<TimePoint> t {};
        if (FramesFollowDisplay(window)) {
            auto const now = TimePoint::Now();
            auto const continues_run = window.last_frame_wanted_next &&
                                       now - window.last_render_time < window.frame_clock.refresh_seconds * 3;
            t = NextFrameTime(window.frame_clock, now, continues_run);
        }
        t;
    });

    u32 num_repeats = 0;
    bool immediate_update_requested = false;
    do {
        // Only give the GUI more input once it has settled from the previous input. For example, a widget
        // needs a frame with the button still held to become active before it can see the release.
        auto const applied_deferred_events = !immediate_update_requested && ApplyDeferredMouseEvents(window);

        // Mostly we'd only expect 1 or 2 updates but we set a hard limit of 4 as a fallback. Draining the
        // deferred queue always makes progress, so it doesn't count towards the limit.
        if (!applied_deferred_events && num_repeats++ >= 4) {
            LogWarning(ModuleName::Gui, "GUI update loop repeated too many times");
            break;
        }

        ZoneNamedN(repeat, "Update", true);

        BeginFrame(window.frame_state, paced_frame_time ? *paced_frame_time : TimePoint::Now());

        {
            ClearImpermanentState(window.last_result);

            SetGuiIo(&window.frame_state, &window.last_result);
            DEFER { SetGuiIo(nullptr, nullptr); };

            GuiUpdate(*window.gui);
        }

        EndFrame(window.frame_state);

        // Clear the state ready for new events, and to ensure they're only processed once.
        ClearImpermanentState(window.frame_state);

        // It's important to do this after clearing the impermanent state because this might add new events to
        // the frame.
        HandlePostUpdateRequests(window);

        immediate_update_requested =
            window.last_result.wants.update_interval == GuiFrameOutput::UpdateInterval::ImmediatelyUpdate;
    } while (immediate_update_requested || window.deferred_mouse_events.size);

    if (window.last_result.draw_lists.size) {
        ZoneNamedN(render, "render", true);
        auto const wants_next_frame =
            window.last_result.wants.update_interval >= GuiFrameOutput::UpdateInterval::Animate;
        auto o = window.renderer->Render(window.last_result.draw_lists,
                                         window_size,
                                         window.frame_state.native_window,
                                         wants_next_frame);
        window.last_render_time = TimePoint::Now();
        window.last_frame_wanted_next = wants_next_frame;
        SyncDisplayTimer(window, wants_next_frame);
        if (o.HasError()) LogError(ModuleName::Gui, "GUI render failed: {}", o.Error());

        if (window.last_result.request_screenshot) {
            Arena scratch {PageAllocator::Instance()};
            auto const& req = *window.last_result.request_screenshot;
            bool failed = false;
            if (auto const shot = window.renderer->Screenshot(window.last_result.draw_lists,
                                                              req.rect,
                                                              window_size,
                                                              scratch)) {
                auto const path = ({
                    String candidate_path = req.output_path;
                    if (!candidate_path.size) {
                        auto const dir = KnownDirectoryWithSubdirectories(scratch,
                                                                          KnownDirectoryType::Documents,
                                                                          Array {"Floe"_s, "Screenshots"},
                                                                          k_nullopt,
                                                                          {.create = true});
                        for (int file_number = 1;; ++file_number) {
                            candidate_path = Format(scratch, "{}/floe-{}.png", dir, file_number);
                            auto const t = GetFileType(candidate_path);
                            if (!t.HasValue() || t.Value() != FileType::File) break;
                        }
                    }
                    candidate_path;
                });
                if (!stbi_write_png(NullTerminated(path, scratch),
                                    shot->size.width,
                                    shot->size.height,
                                    3,
                                    shot->rgb.data,
                                    shot->size.width * 3)) {
                    LogError(ModuleName::Gui, "Failed to write the screenshot");
                    LogDebug(ModuleName::Gui, "Screenshot path: {}", path);
                    failed = true;
                } else {
                    LogInfo(ModuleName::Gui, "Saved screenshot");

                    auto const ext = path::Extension(path);
                    auto const json_path =
                        FormatJoin(scratch, Array {path.SubSpan(0, path.size - ext.size), ".json"_s});

                    if (!req.overlays.size) {
                        // A previous capture of this screenshot may have had overlays.
                        if (auto const d =
                                Delete(json_path,
                                       {.type = DeleteOptions::Type::File, .fail_if_not_exists = false});
                            d.HasError())
                            LogError(ModuleName::Gui, "Failed to delete stale overlay JSON: {}", d.Error());
                    } else {
                        AllocatingWriter json_out {scratch};
                        json::WriteContext ctx {.out = json_out.writer, .add_whitespace = true};
                        auto const write_json = [&]() -> ErrorCodeOr<void> {
                            TRY(json::WriteObjectBegin(ctx));
                            TRY(json::WriteKeyValue(ctx, "width", shot->size.width));
                            TRY(json::WriteKeyValue(ctx, "height", shot->size.height));
                            TRY(json::WriteKeyArrayBegin(ctx, "overlays"));
                            auto const inv_w = 1.0f / req.rect.w;
                            auto const inv_h = 1.0f / req.rect.h;
                            for (auto const& o : req.overlays) {
                                TRY(json::WriteObjectBegin(ctx));
                                TRY(json::WriteKeyValue(ctx, "name", o.name));
                                TRY(json::WriteKeyValue(ctx, "x", (o.rect.x - req.rect.x) * inv_w));
                                TRY(json::WriteKeyValue(ctx, "y", (o.rect.y - req.rect.y) * inv_h));
                                TRY(json::WriteKeyValue(ctx, "w", o.rect.w * inv_w));
                                TRY(json::WriteKeyValue(ctx, "h", o.rect.h * inv_h));
                                TRY(json::WriteObjectEnd(ctx));
                            }
                            TRY(json::WriteArrayEnd(ctx));
                            TRY(json::WriteObjectEnd(ctx));
                            return k_success;
                        };
                        MUST(write_json());
                        if (auto const w = WriteFile(json_path, json_out.WrittenString()); w.HasError())
                            LogError(ModuleName::Gui, "Failed to write overlay JSON: {}", w.Error());
                        else
                            LogInfo(ModuleName::Gui, "Saved overlay JSON");
                    }
                }
            } else {
                LogError(ModuleName::Gui, "The renderer couldn't capture the screenshot");
                failed = true;
            }
            FinishScreenshotRequest(window, failed);
        }
    }

    if (window.last_result.screenshot_request_failure.size) {
        LogError(ModuleName::Gui, "Screenshot failed: {}", window.last_result.screenshot_request_failure);
        FinishScreenshotRequest(window, true);
    }

    window.first_update_made = true;
}

static void SaveWindowWidthPreference(AppWindow& window);

static windowing::Status EventHandler(windowing::View& view, windowing::Event const& event) {
    ZoneScoped;
    ZoneNameF("%s", WindowEventString(event.type));
    if (PanicOccurred()) return windowing::Status::Failure;

    if (!EnterLogicalMainThread()) return windowing::Status::Failure;
    DEFER { LeaveLogicalMainThread(); };

    try {
        auto& window = *(AppWindow*)windowing::GetHandle(view);
        ScopedLogInstance const log_instance {window.instance_index};

        bool post_redisplay = false;

        switch (event.type) {
            case windowing::EventType::Nothing: break;

            case windowing::EventType::Realize: {
                LogDebug(ModuleName::Gui, "realize: {}", DumpStruct(event.any));
                CreateRenderer(window);
                window.frame_state.window_size = GetSize(window);
                break;
            }

            case windowing::EventType::Unrealize: {
                LogDebug(ModuleName::Gui, "unrealize {}", DumpStruct(event.any));
                DestroyRenderer(window);
                break;
            }

            // resized or moved
            case windowing::EventType::Configure: {
                auto const& configure = event.configure;

                // Despite our best efforts, the window size might not be ideal for us. The OS can allow
                // windows to be resized to non-aspect-ratio sizes or tiny sizes. We need to handle this.
                //
                // The scale factor is read now rather than cached because it's the one that the windowing
                // layer and the OS used to arrive at this physical size.
                OnWindowConfigured(window.size_state,
                                   {(u16)configure.width, (u16)configure.height},
                                   ScaleFactor(window));
                SaveWindowWidthPreference(window);
                break;
            }

            case windowing::EventType::Update: {
                break;
            }

            case windowing::EventType::Expose: {
                // On Windows, this event handler might be called from inside itself.
                if (window.inside_update) return windowing::Status::Success;

                window.inside_update = true;
                UpdateAndRender(window);
                window.inside_update = false;
                break;
            }

            case windowing::EventType::Close: {
                // If we support floating windows, we might need to call the host's closed() function here.
                LogDebug(ModuleName::Gui, "close event");
                break;
            }

            case windowing::EventType::FocusIn: break;
            case windowing::EventType::FocusOut: {
                window.frame_state.keys = {};
                window.frame_state.modifiers = {};
                break;
            }

            case windowing::EventType::KeyPress: {
                post_redisplay = EventKey(window, event.key, true);
                break;
            }

            case windowing::EventType::KeyRelease: {
                post_redisplay = EventKey(window, event.key, false);
                break;
            }

            case windowing::EventType::Text: {
                post_redisplay = EventText(window, event.text);
                break;
            }

            case windowing::EventType::ButtonPress:
            case windowing::EventType::ButtonRelease:
                if (WantsKeyboardFocus(window.last_result)) RequestAllKeyboardEvents(window, true);
                [[fallthrough]];
            case windowing::EventType::PointerIn:
            case windowing::EventType::PointerOut:
            case windowing::EventType::Motion:
            case windowing::EventType::Scroll: {
                post_redisplay = ApplyOrDeferMouseEvent(window, event);
                break;
            }

            case windowing::EventType::Timer: {
                if (event.timer.id == window.k_display_timer_id) {
                    post_redisplay =
                        window.last_result.wants.update_interval > GuiFrameOutput::UpdateInterval::Sleep ||
                        IsUpdateNeeded(window);
                } else if (event.timer.id == window.k_update_timer_id) {
                    post_redisplay = IsUpdateNeeded(window);
                    // There's no reliable notification for the scale factor changing (the window moving
                    // to another display, or first appearing on one) across all platforms and hosts, and
                    // checking is cheap.
                    if (SyncSizeWithScaleFactor(window)) post_redisplay = true;
                    if (native::PollNativeFilePicker(window)) post_redisplay = true;
                }
                break;
            }

            case windowing::EventType::DataOffer: {
                post_redisplay = EventDataOffer(window, event.offer);
                break;
            }

            case windowing::EventType::Data: {
                post_redisplay = EventData(window, event.data);
                break;
            }

            case windowing::EventType::Client: {
                post_redisplay =
                    native::NativeFilePickerOnClientMessage(window, event.client.data1, event.client.data2);
                break;
            }

            case windowing::EventType::LoopEnter: {
                break;
            }
            case windowing::EventType::LoopLeave: {
                break;
            }
        }

        if (post_redisplay) windowing::ObscureView(view);

        return windowing::Status::Success;
    } catch (PanicException) {
        return windowing::Status::Failure;
    }
}

// Always from the OS, for the display the window is on. A host can tell us a scale factor through CLAP's
// set_scale, but not every host or plugin-format wrapper does, and we can't check those that do.
f64 ScaleFactor(AppWindow& window, void* native_parent_hint) {
    if (window.offscreen) return 1;
    if (auto const floe_host = CustomFloeHost(window.host);
        floe_host && IsUsableScaleFactor(floe_host->scale_factor_for_testing))
        return floe_host->scale_factor_for_testing;
    auto const scale_factor = native::ScaleFactor(window, native_parent_hint);
    return IsUsableScaleFactor(scale_factor) ? scale_factor : 1.0;
}

WindowScale ScaleOfWindow(AppWindow& window, void* native_parent_hint) {
    return {.scale_factor = ScaleFactor(window, native_parent_hint)};
}

static bool HostFixesWindowSize(AppWindow const& window) {
    auto const floe_host = CustomFloeHost(window.host);
    return floe_host && floe_host->fixed_window_size;
}

static bool ViewIsRealised(AppWindow const& window) {
    return window.view && windowing::GetNativeView(*window.view);
}

static void* NativeHandleForScreen(AppWindow& window, void* native_parent_hint) {
    void* handle = window.view ? (void*)windowing::GetNativeView(*window.view) : nullptr;
    if (!handle) handle = native_parent_hint;
    if (!handle && window.view) handle = (void*)windowing::GetParent(*window.view);
    return handle;
}

UiSize DefaultClapSize(AppWindow& window, void* native_parent_hint) {
    return native::DefaultClapSize(NativeHandleForScreen(window, native_parent_hint));
}

Optional<UiSize> ScreenSizeForWindow(AppWindow& window, void* native_handle_hint) {
    return native::ScreenSizeClapPixels(window.view, NativeHandleForScreen(window, native_handle_hint));
}

UiSize PreferredClapSize(AppWindow& window, void* native_parent_hint) {
    auto const scale = ScaleOfWindow(window, native_parent_hint);
    auto const logical_width = DesiredLogicalWindowWidth(window.prefs, scale.scale_factor);
    auto const size = logical_width ? ClapSizeFromLogicalWidth(*logical_width, scale)
                                    : DefaultClapSize(window, native_parent_hint);
    if (window.offscreen) return size;
    return ClampWindowSizeToScreen(size, ScreenSizeForWindow(window, native_parent_hint));
}

static void SaveWindowWidthPreference(AppWindow& window) {
    auto const clap_size = CurrentClapSize(window.size_state);
    if (!clap_size) return;
    WindowScale const scale {.scale_factor = window.size_state.configured_scale_factor};
    // The OS can give us sizes that we can't use; they're not something to remember.
    if (!IsUsableClapSize(*clap_size, scale)) return;
    // We save the actual size because it's likely that this size is the user's request. The preference is
    // stored unclamped; screen-clamping happens wherever the preference is applied.
    prefs::SetValue(window.prefs,
                    SettingDescriptor(GuiPreference::WindowWidth),
                    (s64)LogicalWidthFromClapWidth(clap_size->width, scale),
                    {.dont_send_on_change_event = true});
}

static bool ApplyClapSizeToView(AppWindow& window, UiSize clap_size) {
    auto const physical_size = PhysicalSizeFromClapSize(clap_size, ScaleOfWindow(window));
    if (!ViewIsRealised(window)) {
        // The size the view is created with.
        return windowing::SetSizeHint(*window.view,
                                      windowing::SizeHint::Default,
                                      physical_size.width,
                                      physical_size.height) == windowing::Status::Success;
    }
    // With no usable scale factor (the host's window is off every screen, say) the view can't be
    // sized.
    // The size is kept in requested_clap_size and applied by SyncSizeWithScaleFactor once there is one.
    if (!IsUsableScaleFactor(native::ScaleFactor(window, nullptr))) return true;

    auto const status = windowing::SetSizeHint(*window.view,
                                               windowing::SizeHint::Current,
                                               physical_size.width,
                                               physical_size.height);
    return status == windowing::Status::Success;
}

bool SetClapSize(AppWindow& window, UiSize new_size) {
    if (window.offscreen) {
        window.offscreen_size = new_size;
        return true;
    }
    window.size_state.requested_clap_size = new_size;
    window.size_state.requested_scale_factor = 0;
    return ApplyClapSizeToView(window, new_size);
}

UiSize GetClapSize(AppWindow& window, void* native_parent_hint) {
    if (window.offscreen) return window.offscreen_size;
    if (auto const size = CurrentClapSize(window.size_state)) return *size;
    // What we tell the host is binding: it sizes its window from it. Recomputing it later could give a
    // different answer (the screen with keyboard focus might have changed, for example).
    auto const size = PreferredClapSize(window, native_parent_hint);
    window.size_state.requested_clap_size = size;
    window.size_state.requested_scale_factor = ScaleFactor(window, native_parent_hint);
    return size;
}

UiSize GetSize(AppWindow& window) {
    if (window.offscreen) return window.offscreen_size;
    if (window.size_state.configured_physical_size) return *window.size_state.configured_physical_size;
    return PhysicalSizeFromClapSize(GetClapSize(window), ScaleOfWindow(window));
}

bool RequestClapSizeFromHost(AppWindow& window, UiSize new_size) {
    auto const host_gui = (clap_host_gui const*)window.host.get_extension(&window.host, CLAP_EXT_GUI);
    if (!host_gui || !host_gui->request_resize) return false;
    if (!host_gui->request_resize(&window.host, new_size.width, new_size.height)) return false;
    // "If the host returns true the new size is accepted, the host doesn't have to call set_size()."
    if (auto const current = CurrentClapSize(window.size_state); !current || *current != new_size)
        SetClapSize(window, new_size);
    return true;
}

bool SyncSizeWithScaleFactor(AppWindow& window) {
    if (window.offscreen || !ViewIsRealised(window)) return false;
    // The scale factor can't be known in some states, such as when the host's window is off every screen.
    if (!IsUsableScaleFactor(native::ScaleFactor(window, nullptr))) return false;

    auto& state = window.size_state;

    if (!state.configured_physical_size) {
        // Realised but not yet configured. The size we're waiting on belongs to the scale factor the
        // window has now, should that change before the size arrives.
        if (state.requested_clap_size && !IsUsableScaleFactor(state.requested_scale_factor))
            state.requested_scale_factor = ScaleFactor(window);
        // An earlier attempt to size the view might not have been possible.
        if (state.requested_clap_size) ApplyClapSizeToView(window, *state.requested_clap_size);
        return state.configured_physical_size.HasValue();
    }
    auto const scale_factor = ScaleFactor(window);
    auto const change = ChangeForScaleFactor(state, scale_factor);
    if (!change) return false;

    LogInfo(ModuleName::Gui,
            "Scale factor changed from {} to {}; window should be {} physical pixels, {} CLAP pixels",
            state.configured_scale_factor,
            scale_factor,
            change->physical_size,
            change->clap_size);

    // Where CLAP pixels are logical, the host's window doesn't need to change. Otherwise it does.
    auto const host_resize_accepted = ({
        bool accepted = false;
        if (!change->clap_size_changed)
            ApplyClapSizeToView(window, change->clap_size);
        else if (!HostFixesWindowSize(window))
            accepted = RequestClapSizeFromHost(window, change->clap_size);
        accepted;
    });

    // The windowing system might not configure us synchronously, or at all (the host refused the new size,
    // for example). Either way this scale factor is now accounted for.
    if (state.configured_scale_factor != scale_factor) {
        OnWindowConfigured(state,
                           state.clap_pixels_are_logical ? change->physical_size
                                                         : *state.configured_physical_size,
                           scale_factor);
        // If a resize is on its way, the size is saved when it arrives.
        if (!host_resize_accepted) SaveWindowWidthPreference(window);
    }

    return true;
}

constexpr auto k_legacy_renderer_backend = IS_WINDOWS ? RendererBackend::Direct3D9 : RendererBackend::OpenGl;

static RendererBackend ChooseRendererBackend(bool offscreen) {
    if constexpr (FLOE_RENDERER_NATIVE)
        return NativeRendererSupported(offscreen) ? RendererBackend::Native : k_legacy_renderer_backend;

    return k_legacy_renderer_backend;
}

ErrorCodeOr<void> Init(AppWindow& window) {
    Trace(ModuleName::Gui);

    ASSERT(window.view == nullptr);
    ASSERT(window.renderer == nullptr);
    ASSERT(!window.gui);
    ASSERT(!window.clap_timer_id);
    ASSERT(!window.clap_posix_fd);

    window.view = windowing::NewView();
    if (window.view == nullptr) return ErrorCode {AppWindowErrorCode::UnknownError};
    windowing::SetViewString(*window.view, windowing::StringHint::ClassName, AppWindow::k_window_class_name);

    windowing::SetViewHint(*window.view, windowing::ViewHint::Resizable, true);
    windowing::SetPositionHint(*window.view, windowing::PositionHint::Default, 0, 0);

    auto const default_size = PhysicalSizeFromClapSize(DefaultClapSize(window), ScaleOfWindow(window));
    windowing::SetSizeHint(*window.view,
                           windowing::SizeHint::Default,
                           default_size.width,
                           default_size.height);

    auto const min_size = SizeWithAspectRatio(k_min_gui_width, k_gui_aspect_ratio);
    ASSERT(min_size.width >= k_min_gui_width);
    windowing::SetSizeHint(*window.view, windowing::SizeHint::Min, min_size.width, min_size.height);

    auto const max_size = SizeWithAspectRatio(k_max_gui_width, k_gui_aspect_ratio);
    windowing::SetSizeHint(*window.view, windowing::SizeHint::Max, max_size.width, max_size.height);

    windowing::SetSizeHint(*window.view,
                           windowing::SizeHint::FixedAspect,
                           k_gui_aspect_ratio.width,
                           k_gui_aspect_ratio.height);

    windowing::SetHandle(*window.view, &window);
    windowing::SetEventFunc(*window.view, EventHandler);

    window.renderer_backend = ChooseRendererBackend(false);

    LogInfo(ModuleName::Gui, "Selected backend {}", EnumToString(window.renderer_backend));

    switch (window.renderer_backend) {
        case RendererBackend::OpenGl: {
            if constexpr (!IS_WINDOWS) {
                windowing::SetBackend(*window.view, windowing::GlBackend());
                TRY(Required(
                    windowing::SetViewHint(*window.view, windowing::ViewHint::ContextVersionMajor, 3)));
                TRY(Required(
                    windowing::SetViewHint(*window.view, windowing::ViewHint::ContextVersionMinor, 3)));
                TRY(Required(windowing::SetViewHint(*window.view,
                                                    windowing::ViewHint::ContextProfile,
                                                    windowing::k_hint_opengl_compatibility_profile)));
                windowing::SetViewHint(*window.view,
                                       windowing::ViewHint::ContextDebug,
                                       RUNTIME_SAFETY_CHECKS_ON);
            } else {
                Panic("Bug: OpenGL is not supported on Windows");
            }
            break;
        }
        case RendererBackend::Native:
        case RendererBackend::Direct3D9: {
            windowing::SetBackend(*window.view, windowing::StubBackend());
            break;
        }
        case RendererBackend::Count: PanicIfReached();
    }

    native::InitNativeState(window);

    return k_success;
}

void Deinit(AppWindow& window) {
    Trace(ModuleName::Gui);

    // Deinit can seemingly run twice: FLOE-F4.
    if (window.native_state) {
        native::DeinitNativeState(window);
        window.native_state = nullptr;
    }

    // Unrealize can synchronously dispatch events, so it must happen before clearing GUI state.
    if (window.view) {
        if (window.update_timer_running) {
            windowing::StopTimer(*window.view, window.k_update_timer_id);
            window.update_timer_running = false;
        }
        if (window.display_timer_running) {
            windowing::StopTimer(*window.view, window.k_display_timer_id);
            window.display_timer_running = false;
        }
        windowing::Unrealize(*window.view);
    }

    SetTimers(window, SetTimerType::Stop);
    if (window.offscreen) DestroyRenderer(window);

    if (window.gui) {
        window.gui.Clear();

        // Free memory.
        window.last_result.draw_list_allocator.Clear();
    }

    if (window.view) {
        windowing::FreeView(*window.view);
        window.view = nullptr;
    }

    OnWindowUnrealised(window.size_state);
    window.first_update_made = false;
    window.wanted_focus_last_update = false;

    window.offscreen = false;
}

bool OffscreenSupported() {
    switch (ChooseRendererBackend(true)) {
        case RendererBackend::Native: return true;
        case RendererBackend::OpenGl:
        case RendererBackend::Direct3D9: return false;
        case RendererBackend::Count: PanicIfReached();
    }
    return false;
}

ErrorCodeOr<void> InitOffscreen(AppWindow& window) {
    Trace(ModuleName::Gui);

    ASSERT(window.view == nullptr);
    ASSERT(window.renderer == nullptr);
    ASSERT(!window.gui);
    ASSERT(OffscreenSupported());

    window.renderer_backend = ChooseRendererBackend(true);
    window.offscreen = true;
    window.offscreen_size = PreferredClapSize(window);
    native::InitNativeState(window);
    return k_success;
}

void OnClapTimer(AppWindow& window, clap_id timer_id) {
    Stopwatch stopwatch {};
    if (window.clap_timer_id && *window.clap_timer_id == timer_id) {
        if (window.offscreen) {
            if (!window.inside_update && IsUpdateNeeded(window)) {
                window.inside_update = true;
                UpdateAndRender(window);
                window.inside_update = false;
            }
        } else {
            windowing::Update(*window.view, 0);
        }
    }
    LogIfSlow(stopwatch, "OnClapTimer");
}

void OnPosixFd(AppWindow& window, int fd) {
    Stopwatch stopwatch {};
    if (window.clap_posix_fd && fd == *window.clap_posix_fd) windowing::Update(*window.view, 0);
    LogIfSlow(stopwatch, "OnPosixFd");
}

ErrorCodeOr<void> SetParent(AppWindow& window, clap_window_t const& new_parent) {
    ASSERT(window.view);
    ASSERT(new_parent.ptr);

    auto const parent = windowing::GetParent(*window.view);
    LogDebug(ModuleName::Gui, "SetParent, current: {}, new: {}", parent, new_parent.ptr);

    if (new_parent.ptr == (void*)parent) return k_success;

    if (parent && new_parent.ptr != (void*)parent) {
        // Pluginval tries to re-parent us. I'm not sure if this is a quirk of Pluginval or if it's more
        // common than that. Either way, we try to support it.
        Deinit(window);
        TRY(Init(window));
    }

    // The size the view will be created with. If the host hasn't asked for or set a size yet, it's decided
    // now, using the parent to find the right display.
    {
        auto const clap_size = GetClapSize(window, new_parent.ptr);
        auto const physical_size = PhysicalSizeFromClapSize(clap_size, ScaleOfWindow(window, new_parent.ptr));
        windowing::SetSizeHint(*window.view,
                               windowing::SizeHint::Default,
                               physical_size.width,
                               physical_size.height);
        windowing::SetSizeHint(*window.view,
                               windowing::SizeHint::Current,
                               physical_size.width,
                               physical_size.height);
    }

    ASSERT(!windowing::GetNativeView(*window.view), "SetParent called after window realised");
    // NOTE: this must be called before Realize(), re-parenting is not supported.
    windowing::SetParent(*window.view, (uintptr)new_parent.ptr);

    return k_success;
}

ErrorCodeOr<void> SetVisible(AppWindow& window, bool visible, Engine& engine) {
    ASSERT(window.view || window.offscreen);

    if (visible) {
        if (window.offscreen) {
            if (!window.renderer) CreateRenderer(window);
            if (!window.renderer) return ErrorCode {AppWindowErrorCode::BackendFailed};
        } else if (!windowing::GetNativeView(*window.view)) {
            // Realise if not already done.
            TRY(Required(windowing::Realize(*window.view)));
            if constexpr (IS_MACOS) {
                // The windowing layer's macOS child views only dispatch Configure once the draw view is
                // reshaped. NSOpenGLView reshapes on init, but the stub view (used by the native renderer)
                // doesn't, so the first drawRect would dispatch Expose before any configure and trip the
                // view-stage assertion. Setting the current size dispatches the configure. It also sizes the
                // view for the display it's actually on: it is realised using the scale factor of whichever
                // screen has keyboard focus.
                if (!ApplyClapSizeToView(window, GetClapSize(window)))
                    return ErrorCode {AppWindowErrorCode::UnknownError};
            }
            window.double_click_time_ms = native::DoubleClickTimeMs(window);

            if (auto const status = windowing::SetAcceptsFileDrops(*window.view, true);
                status != windowing::Status::Success)
                LogWarning(ModuleName::Gui, "File drops are unavailable: {}", ToInt(status));
        }

        // Start timers if needed.
        SetTimers(window, SetTimerType::Start);

        // Create GUI if not already done.
        if (!window.gui) window.gui.Emplace(engine);

    } else {
        window.frame_state.Reset();
        Clear(window.deferred_mouse_events);
        native::CloseNativeFilePicker(window);
        SetTimers(window, SetTimerType::Stop);
    }

    if (window.offscreen) return k_success;

    if (windowing::GetVisible(*window.view) == visible) {
        LogInfo(ModuleName::Gui, "SetVisible called with same visibility state, ignoring");
        return k_success;
    }

    if (visible)
        TRY(Required(windowing::Show(*window.view, windowing::ShowCommand::Passive)));
    else
        TRY(Required(windowing::Hide(*window.view)));

    return k_success;
}
