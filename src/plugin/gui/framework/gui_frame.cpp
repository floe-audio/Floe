// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_frame.hpp"

#include "base/testing/test_framework.hpp"

// Intervals are noisy, in early and late pairs, and some span more than one refresh: a frame took too long,
// or the display went without one. So we average only those that are near the typical single-refresh
// interval, which is too coarse to use by itself.
static void LearnRefreshInterval(FrameClock& clock, f64 interval) {
    if (interval <= 0 || interval > 0.1) return;
    auto& ring = clock.recent_intervals;
    ring[clock.num_recent_intervals++ % ring.size] = interval;
    if (clock.num_recent_intervals < ring.size / 8) return;

    auto const typical = ({
        auto sorted = ring;
        auto const num = Min((usize)clock.num_recent_intervals, ring.size);
        Sort(sorted.data, num, [](f64 a, f64 b) { return a < b; });
        // Enough of the intervals are a single refresh for this to be one, if not a typical one.
        auto const short_interval = sorted[num / 8];
        auto num_single = num;
        while (sorted[num_single - 1] > short_interval * 1.75)
            --num_single;
        sorted[num_single / 2];
    });

    // For example, the window moved to a display with a different rate.
    if (Abs(clock.refresh_seconds - typical) > typical * 0.25) {
        clock.refresh_seconds = typical;
        clock.num_refresh_samples = 0;
    }

    if (Abs(interval - typical) < typical * 0.3) {
        // The first samples are averaged so that it's quickly learnt.
        clock.num_refresh_samples = Min(clock.num_refresh_samples + 1, 500u);
        clock.refresh_seconds += (interval - clock.refresh_seconds) / clock.num_refresh_samples;
    }
}

TimePoint NextFrameTime(FrameClock& clock, TimePoint start, bool continues_run) {
    auto const previous_start = clock.previous_start;
    clock.previous_start = start;

    auto result = start + clock.refresh_seconds;
    if (continues_run && previous_start) {
        auto const interval = start - previous_start;
        LearnRefreshInterval(clock, interval);

        // Counted from the previous result rather than the previous start, which had its own jitter.
        auto const num_refreshes = Max(1.0, Round((result - clock.previous_result) / clock.refresh_seconds));
        auto const predicted = clock.previous_result + (num_refreshes * clock.refresh_seconds);
        auto const error = result - predicted;
        if (Abs(error) <= clock.refresh_seconds) result = predicted + (error * 0.02);

        // Resyncing after the clock ran ahead, such as when the display became faster.
        result = Max(result, clock.previous_result);
    }

    clock.previous_result = result;
    return result;
}

void GuiFrameInput::Reset() {
    cursor_pos = {-1, -1};
    cursor_pos_prev = {};
    cursor_delta = {};
    mouse_scroll_delta_in_lines = {};
    mouse_buttons = {};
    modifiers = {};
    keys = {};
    clipboard_text = {};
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

TEST_CASE(TestFrameClock) {
    auto const k_refresh = 1.0 / 59.91;
    // Lateness in hearing about each frame, up to a tenth of a refresh either way.
    u64 seed = 1;
    auto const jitter = [&]() { return ((f64)RandomIntInRange<u32>(seed, 0, 1000) / 1000.0 - 0.5) * 0.2; };

    auto const run = [&](FrameClock& clock, TimePoint begin, u32 num_frames, f64 refresh) {
        Optional<TimePoint> previous {};
        f64 max_step_error = 0;
        for (auto const frame_index : Range(num_frames)) {
            auto const start = begin + ((frame_index + 0.25 + jitter()) * refresh);
            auto const time = NextFrameTime(clock, start, frame_index != 0);
            CHECK(time > start);
            if (previous && frame_index > 120)
                max_step_error = Max(max_step_error, Abs((time - *previous) - refresh));
            previous = time;
        }
        return max_step_error;
    };

    SUBCASE("steps evenly despite jitter") {
        FrameClock clock {};
        auto const max_step_error = run(clock, TimePoint {1'000'000'000}, 600, k_refresh);
        CHECK_APPROX_EQ(clock.refresh_seconds, k_refresh, 0.0002);
        CHECK_LT(max_step_error, 0.0005);
    }

    SUBCASE("learns a faster display") {
        FrameClock clock {};
        auto const max_step_error = run(clock, TimePoint {1'000'000'000}, 600, 1.0 / 144);
        CHECK_APPROX_EQ(clock.refresh_seconds, 1.0 / 144, 0.0002);
        CHECK_LT(max_step_error, 0.0005);
    }

    SUBCASE("learns the display when frames often miss a refresh") {
        FrameClock clock {};
        auto const refresh = 1.0 / 120;
        auto start = TimePoint {1'000'000'000};
        Optional<TimePoint> previous {};
        f64 max_step_error = 0;
        // Only the intervals of one refresh are averaged, so it takes longer to learn.
        for (auto const frame_index : Range(900u)) {
            auto const num_refreshes = RandomIntInRange<u32>(seed, 0, 9) < 6 ? 2 : 1;
            start = start + (num_refreshes * refresh);
            auto const time = NextFrameTime(clock, start + (jitter() * refresh), frame_index != 0);
            if (previous && frame_index > 300) {
                auto const step = time - *previous;
                max_step_error = Max(max_step_error, Abs(step - (Round(step / refresh) * refresh)));
            }
            previous = time;
        }
        CHECK_APPROX_EQ(clock.refresh_seconds, refresh, 0.0002);
        CHECK_LT(max_step_error, 0.0005);
    }

    SUBCASE("a missed refresh is a whole step") {
        FrameClock clock {.refresh_seconds = k_refresh, .num_refresh_samples = 100};
        auto const begin = TimePoint {1'000'000'000};
        auto const first = NextFrameTime(clock, begin, false);
        auto const second = NextFrameTime(clock, begin + k_refresh, true);
        auto const after_gap = NextFrameTime(clock, begin + (3 * k_refresh), true);
        CHECK_APPROX_EQ(second - first, k_refresh, 0.0001);
        CHECK_APPROX_EQ(after_gap - second, 2 * k_refresh, 0.0001);
    }

    SUBCASE("never goes backwards when the display becomes faster") {
        FrameClock clock {};
        auto begin = TimePoint {1'000'000'000};
        run(clock, begin, 300, 1.0 / 60);
        begin = begin + (300.0 / 60);
        Optional<TimePoint> previous {};
        for (auto const frame_index : Range(300u)) {
            auto const time =
                NextFrameTime(clock, begin + ((frame_index + 0.25 + jitter()) * (1.0 / 120)), true);
            if (previous) CHECK(time >= *previous);
            previous = time;
        }
        CHECK_APPROX_EQ(clock.refresh_seconds, 1.0 / 120, 0.0002);
    }

    SUBCASE("a new run starts from the real time") {
        FrameClock clock {.refresh_seconds = k_refresh, .num_refresh_samples = 100};
        auto const begin = TimePoint {1'000'000'000};
        NextFrameTime(clock, begin, false);
        auto const later = begin + 5.0;
        CHECK_APPROX_EQ(NextFrameTime(clock, later, false) - later, k_refresh, 0.000001);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterGuiFrameTests) { REGISTER_TEST(TestFrameClock); }
