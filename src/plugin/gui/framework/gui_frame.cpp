// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_frame.hpp"

void GuiFrameInput::Reset() {
    cursor_pos = {-1, -1};
    cursor_pos_prev = {};
    cursor_delta = {};
    mouse_scroll_delta_in_lines = {};
    mouse_buttons = {};
    modifiers = {};
    keys = {};
    Clear(clipboard_text);
    Clear(input_utf32_chars);
    dropped_files.Clear();
}

FilePickerDialogOptions::FileFilter FilePickerDialogOptions::FileFilter::Clone(Allocator& a) const {
    return {
        .description = description.Clone(a),
        .wildcard_filters = a.CloneEach(wildcard_filters),
    };
}

FilePickerDialogOptions FilePickerDialogOptions::Clone(Allocator& a) const {
    return {
        .type = type,
        .title = title.Clone(a),
        .default_folder = default_folder.Clone(a),
        .default_filename = default_filename.Clone(a),
        .filters = a.CloneEach(filters),
        .allow_multiple_selection = allow_multiple_selection,
        .force_default_folder = force_default_folder,
    };
}

void GuiFrameOutput::IncreaseUpdateInterval(UpdateInterval r, SourceLocation loc) {
    if (ToInt(r) > ToInt(wants.update_interval)) {
        wants.update_interval = r;
        TracyMessageEx({.colour = 0xffffffff}, "{} {}", __FUNCTION__, loc);
    }
}

void GuiFrameOutput::SetTimedWakeup(u64 id, TimePoint time) {
    if (auto* existing = timed_wakeups.Find(id))
        *existing = time;
    else
        timed_wakeups.Insert(id, time);
}

bool GuiFrameIo::WakeupAtTimedInterval(TimePoint& counter, f64 interval_seconds, u64 id) {
    bool triggered = false;
    if (in.current_time >= counter) {
        counter = in.current_time + interval_seconds;
        triggered = true;
    }
    out.SetTimedWakeup(id, counter);
    return triggered;
}

Rect CentredModalRect(f32x2 size_ww) {
    auto const window_size = GuiIo().in.window_size.ToFloat2();
    auto const size = Min(WwToPixels(size_ww), window_size);
    return {.pos = (window_size - size) / 2, .size = size};
}

GuiFrameInput* g_frame_input {};
GuiFrameOutput* g_frame_output {};

GuiFrameIo GuiIo() { return {*g_frame_input, *g_frame_output}; }
bool GuiIoValid() { return g_frame_input && g_frame_output; }

void SetGuiIo(GuiFrameInput* in, GuiFrameOutput* out) {
    g_frame_input = in;
    g_frame_output = out;
}
