// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app_window_sizes.hpp"

#include "base/testing/test_framework.hpp"

void OnWindowConfigured(WindowSizeState& state, UiSize physical_size, f64 scale_factor) {
    ASSERT(IsUsableScaleFactor(scale_factor));

    // The first configure, giving us the size we asked for - but we worked that size out for a scale
    // factor that turned out to be wrong. Where CLAP pixels are physical that makes it the wrong size, so
    // we record the size as belonging to the scale factor it was made for; ChangeForScaleFactor will then
    // correct it. Where CLAP pixels are logical the size is right whatever the scale factor.
    auto const made_for_another_scale_factor =
        !state.configured_physical_size && !state.clap_pixels_are_logical && state.requested_clap_size &&
        IsUsableScaleFactor(state.requested_scale_factor) && physical_size == *state.requested_clap_size;

    state.configured_physical_size = physical_size;
    state.configured_scale_factor =
        made_for_another_scale_factor ? state.requested_scale_factor : scale_factor;
    state.requested_scale_factor = 0;
}

void OnWindowUnrealised(WindowSizeState& state) {
    if (auto const clap_size = CurrentClapSize(state)) {
        state.requested_clap_size = *clap_size;
        state.requested_scale_factor = state.configured_scale_factor;
    }
    state.configured_physical_size = k_nullopt;
    state.configured_scale_factor = 0;
}

Optional<UiSize> CurrentClapSize(WindowSizeState const& state) {
    if (state.configured_physical_size)
        return ClapSizeFromPhysicalSize(*state.configured_physical_size,
                                        {
                                            .scale_factor = state.configured_scale_factor,
                                            .clap_pixels_are_logical = state.clap_pixels_are_logical,
                                        });
    return state.requested_clap_size;
}

Optional<ScaleFactorChange> ChangeForScaleFactor(WindowSizeState const& state, f64 current_scale_factor) {
    if (!state.configured_physical_size) return k_nullopt;
    if (!IsUsableScaleFactor(current_scale_factor)) return k_nullopt;
    if (current_scale_factor == state.configured_scale_factor) return k_nullopt;

    WindowScale const old_scale {
        .scale_factor = state.configured_scale_factor,
        .clap_pixels_are_logical = state.clap_pixels_are_logical,
    };
    WindowScale const new_scale {
        .scale_factor = current_scale_factor,
        .clap_pixels_are_logical = state.clap_pixels_are_logical,
    };

    auto const old_clap_size = ClapSizeFromPhysicalSize(*state.configured_physical_size, old_scale);
    auto const new_clap_size = ClapSizeForNewScale(old_clap_size, old_scale, new_scale);

    return ScaleFactorChange {
        .clap_size = new_clap_size,
        .physical_size = PhysicalSizeFromClapSize(new_clap_size, new_scale),
        .clap_size_changed = new_clap_size != old_clap_size,
    };
}

TEST_CASE(TestClampWindowSizeToScreen) {
    UiSize const screen {1920, 1080};

    // Unknown or degenerate screens: unchanged.
    CHECK(ClampWindowSizeToScreen({2000, 1400}, k_nullopt) == UiSize {2000, 1400});
    CHECK(ClampWindowSizeToScreen({1000, 700}, UiSize {0, 0}) == UiSize {1000, 700});
    CHECK(ClampWindowSizeToScreen({1000, 700}, UiSize {200, 140}) == UiSize {1000, 700});

    // Fits: unchanged.
    CHECK(ClampWindowSizeToScreen({1000, 700}, screen) == UiSize {1000, 700});

    // Oversized: bounded, aspect ratio preserved, never rounded up.
    auto const clamped = ClampWindowSizeToScreen({65520, 45864}, screen);
    CHECK(IsAspectRatio(clamped, k_gui_aspect_ratio));
    CHECK_LTE(clamped.width, (u16)((f32)screen.width * k_max_window_screen_fraction));
    CHECK_LTE(clamped.height, (u16)((f32)screen.height * k_max_window_screen_fraction));
    CHECK_GTE(clamped.width, k_min_gui_width);

    // Idempotent.
    CHECK(ClampWindowSizeToScreen(clamped, screen) == clamped);

    return k_success;
}

// A stand-in for the windowing system and host, enough to play out sequences of events against the sizing
// logic. It behaves like an embedded view: the view's frame is in CLAP pixels (points on macOS) and the
// windowing system reports the frame multiplied by the display's scale factor.
struct SimulatedWindow {
    WindowScale Scale() const {
        return {.scale_factor = display_scale_factor,
                .clap_pixels_are_logical = state.clap_pixels_are_logical};
    }

    // The host or Floe sets the view's size.
    void SetClapSize(UiSize clap_size) {
        state.requested_clap_size = clap_size;
        state.requested_scale_factor = 0;
        view_frame_clap = clap_size;
        OnWindowConfigured(state, PhysicalSizeFromClapSize(clap_size, Scale()), display_scale_factor);
        saved_logical_width = LogicalWidthFromClapWidth(CurrentClapSize(state)->width, Scale());
    }

    // The periodic check. Returns true if something changed.
    bool Tick() {
        auto const change = ChangeForScaleFactor(state, display_scale_factor);
        if (!change) return false;
        if (change->clap_size_changed) {
            ++num_host_resize_requests;
            if (host_accepts_resizes) {
                host_window_clap = change->clap_size;
                SetClapSize(change->clap_size);
                return true;
            }
            OnWindowConfigured(state, *state.configured_physical_size, display_scale_factor);
        } else {
            SetClapSize(change->clap_size);
        }
        saved_logical_width = LogicalWidthFromClapWidth(CurrentClapSize(state)->width, Scale());
        return true;
    }

    // What the user sees: the fraction of the host's window that the GUI covers, 1 being exactly right.
    // More than 1 is the GUI overflowing the window (cropped), less than 1 is the GUI in a corner of it.
    f64 CoverageOfHostWindow() const { return (f64)view_frame_clap.width / (f64)host_window_clap.width; }

    WindowSizeState state {};
    f64 display_scale_factor = 1;
    UiSize view_frame_clap {};
    UiSize host_window_clap {};
    bool host_accepts_resizes = true;
    u32 num_host_resize_requests = 0;
    u16 saved_logical_width = 0;
};

static SimulatedWindow
OpenSimulatedWindow(bool clap_pixels_are_logical, f64 scale_factor, u16 logical_width) {
    SimulatedWindow window {
        .state = {.clap_pixels_are_logical = clap_pixels_are_logical},
        .display_scale_factor = scale_factor,
    };
    auto const clap_size = ClapSizeFromLogicalWidth(logical_width, window.Scale());
    window.host_window_clap = clap_size;
    window.SetClapSize(clap_size);
    return window;
}

TEST_CASE(TestWindowSizeUnits) {
    SUBCASE("logical widths round-trip through CLAP sizes at any scale factor") {
        for (auto const clap_pixels_are_logical : Array {false, true}) {
            for (auto const scale_factor : Array {1.0, 1.25, 1.5, 1.75, 2.0, 2.5, 3.0}) {
                WindowScale const scale {
                    .scale_factor = scale_factor,
                    .clap_pixels_are_logical = clap_pixels_are_logical,
                };
                for (u16 logical_width = 400; logical_width < 3000; logical_width += 7) {
                    auto const clap_size = ClapSizeFromLogicalWidth(logical_width, scale);
                    REQUIRE(IsAspectRatio(clap_size, k_gui_aspect_ratio));
                    REQUIRE(IsUsableClapSize(clap_size, scale));

                    // Saving the size and reopening must give the same size, or the window would creep
                    // each session.
                    auto const saved = LogicalWidthFromClapWidth(clap_size.width, scale);
                    REQUIRE(ClapSizeFromLogicalWidth(saved, scale) == clap_size);

                    // Never further from what was asked for than one aspect-ratio step.
                    auto const logical_error = (f64)saved - (f64)logical_width;
                    REQUIRE(Abs(logical_error) <= (f64)k_gui_aspect_ratio.width);
                }
            }
        }
    }

    SUBCASE("tiny and huge logical widths give usable sizes") {
        for (auto const clap_pixels_are_logical : Array {false, true}) {
            for (auto const scale_factor : Array {1.0, 2.0, 3.0}) {
                WindowScale const scale {
                    .scale_factor = scale_factor,
                    .clap_pixels_are_logical = clap_pixels_are_logical,
                };
                for (auto const logical_width : Array<u16, 4> {0, 1, 100, 65535})
                    CHECK(IsUsableClapSize(ClapSizeFromLogicalWidth(logical_width, scale), scale));
            }
        }
    }

    SUBCASE("usable size inside") {
        WindowScale const mac_2x {.scale_factor = 2, .clap_pixels_are_logical = true};
        CHECK(UsableClapSizeInside({505, 354}, mac_2x) == UiSize {500, 350});
        CHECK(UsableClapSizeInside({500, 350}, mac_2x) == UiSize {500, 350});
        // 140 points is 280 physical pixels: too small to render.
        CHECK(!UsableClapSizeInside({140, 98}, mac_2x).HasValue());
        CHECK(!UsableClapSizeInside({0, 0}, mac_2x).HasValue());
        CHECK(!UsableClapSizeInside({70000, 49000}, mac_2x).HasValue());
    }

    return k_success;
}

TEST_CASE(TestWindowSizeAcrossScaleFactors) {
    SUBCASE("macOS: moving between a 2x and a 1x display keeps the size in points") {
        auto window = OpenSimulatedWindow(true, 2, 800);
        CHECK(*CurrentClapSize(window.state) == UiSize {800, 560});
        CHECK(*window.state.configured_physical_size == UiSize {1600, 1120});

        for (auto _ : Range(3)) {
            // Dragged to the 1x display. Nothing tells us; the next tick notices.
            window.display_scale_factor = 1;
            CHECK(window.Tick());
            CHECK(!window.Tick());
            CHECK(*CurrentClapSize(window.state) == UiSize {800, 560});
            CHECK(*window.state.configured_physical_size == UiSize {800, 560});
            CHECK_EQ(window.CoverageOfHostWindow(), 1.0);

            // And back.
            window.display_scale_factor = 2;
            CHECK(window.Tick());
            CHECK(!window.Tick());
            CHECK(*CurrentClapSize(window.state) == UiSize {800, 560});
            CHECK(*window.state.configured_physical_size == UiSize {1600, 1120});
            CHECK_EQ(window.CoverageOfHostWindow(), 1.0);
        }

        // The host's window never needed to change, and nor did the saved size.
        CHECK_EQ(window.num_host_resize_requests, 0u);
        CHECK_EQ(window.saved_logical_width, 800);
    }

    SUBCASE("macOS: a wrong scale factor guess before the view is in a window") {
        // An AU view is created outside of any window, so the scale factor comes from the screen with
        // keyboard focus: the 2x laptop screen here.
        auto window = OpenSimulatedWindow(true, 2, 1000);
        CHECK(*window.state.configured_physical_size == UiSize {2000, 1400});

        // The host then puts the view in a window on a 1x display.
        window.display_scale_factor = 1;
        CHECK(window.Tick());
        CHECK(*CurrentClapSize(window.state) == UiSize {1000, 700});
        CHECK(*window.state.configured_physical_size == UiSize {1000, 700});
        CHECK_EQ(window.num_host_resize_requests, 0u);
        CHECK_EQ(window.saved_logical_width, 1000);
    }

    SUBCASE("macOS: the host resizes while the scale factor is stale") {
        auto window = OpenSimulatedWindow(true, 2, 800);
        window.display_scale_factor = 1;
        // Before any tick, the host sets a new size (in points).
        window.host_window_clap = {900, 630};
        window.SetClapSize({900, 630});
        CHECK(!window.Tick());
        CHECK(*window.state.configured_physical_size == UiSize {900, 630});
        CHECK_EQ(window.saved_logical_width, 900);
    }

    SUBCASE("macOS: the same saved size opens the same on any display") {
        auto const on_laptop = OpenSimulatedWindow(true, 2, 800);
        auto const on_external = OpenSimulatedWindow(true, 1, on_laptop.saved_logical_width);
        CHECK(*CurrentClapSize(on_external.state) == *CurrentClapSize(on_laptop.state));
        CHECK_EQ(on_external.saved_logical_width, on_laptop.saved_logical_width);
    }

    SUBCASE("Windows: moving to a display with a different scale factor resizes the window") {
        auto window = OpenSimulatedWindow(false, 1, 1000);
        CHECK(*CurrentClapSize(window.state) == UiSize {1000, 700});

        window.display_scale_factor = 1.5;
        CHECK(window.Tick());
        CHECK(!window.Tick());
        CHECK(*CurrentClapSize(window.state) == UiSize {1500, 1050});
        CHECK(window.host_window_clap == UiSize {1500, 1050});
        CHECK_EQ(window.num_host_resize_requests, 1u);
        CHECK_EQ(window.saved_logical_width, 1000);

        window.display_scale_factor = 1;
        CHECK(window.Tick());
        CHECK(*CurrentClapSize(window.state) == UiSize {1000, 700});
        CHECK_EQ(window.saved_logical_width, 1000);
    }

    SUBCASE("Windows: repeatedly moving between displays doesn't make the size drift") {
        for (u16 logical_width = 500; logical_width < 1500; logical_width += 13) {
            auto window = OpenSimulatedWindow(false, 1, logical_width);
            auto const original_size = *CurrentClapSize(window.state);
            for (auto _ : Range(4)) {
                for (auto const scale_factor : Array {1.25, 1.5, 2.0, 1.75, 1.0}) {
                    window.display_scale_factor = scale_factor;
                    window.Tick();
                    REQUIRE(IsAspectRatio(*CurrentClapSize(window.state), k_gui_aspect_ratio));
                }
            }
            REQUIRE(*CurrentClapSize(window.state) == original_size);
        }
    }

    SUBCASE("Windows: the host resizes us itself when the scale factor changes") {
        auto window = OpenSimulatedWindow(false, 1, 1000);
        // The host handles the change before our tick, giving us the size it worked out.
        window.display_scale_factor = 2;
        window.host_window_clap = {2000, 1400};
        window.SetClapSize({2000, 1400});
        // We must not scale again on top of that.
        CHECK(!window.Tick());
        CHECK(*CurrentClapSize(window.state) == UiSize {2000, 1400});
        CHECK_EQ(window.num_host_resize_requests, 0u);
        CHECK_EQ(window.saved_logical_width, 1000);
    }

    SUBCASE("Windows: a host that refuses to resize is asked once, not forever") {
        auto window = OpenSimulatedWindow(false, 1, 1000);
        window.host_accepts_resizes = false;
        window.display_scale_factor = 2;
        CHECK(window.Tick());
        CHECK(!window.Tick());
        CHECK(!window.Tick());
        CHECK_EQ(window.num_host_resize_requests, 1u);
        // We stay the size the host has us at, and that's what gets remembered.
        CHECK(*CurrentClapSize(window.state) == UiSize {1000, 700});
        CHECK_EQ(window.CoverageOfHostWindow(), 1.0);
        CHECK_EQ(window.saved_logical_width, 500);
    }

    SUBCASE("a size worked out for a wrong guess of the scale factor") {
        for (auto const clap_pixels_are_logical : Array {false, true}) {
            SimulatedWindow window {
                .state = {.clap_pixels_are_logical = clap_pixels_are_logical},
                .display_scale_factor = 1.5,
            };

            // Before the window existed, we guessed that the scale factor would be 1 and told the host
            // our size on that basis. The host made its window and ours that size.
            auto const clap_size = ClapSizeFromLogicalWidth(
                1000,
                {.scale_factor = 1, .clap_pixels_are_logical = clap_pixels_are_logical});
            window.state.requested_clap_size = clap_size;
            window.state.requested_scale_factor = 1;
            window.host_window_clap = clap_size;
            window.view_frame_clap = clap_size;
            OnWindowConfigured(window.state, PhysicalSizeFromClapSize(clap_size, window.Scale()), 1.5);

            if (clap_pixels_are_logical) {
                // The size was right all along.
                CHECK(!window.Tick());
                CHECK(*CurrentClapSize(window.state) == UiSize {1000, 700});
                CHECK(*window.state.configured_physical_size == UiSize {1500, 1050});
                CHECK_EQ(window.num_host_resize_requests, 0u);
            } else {
                // 1000 physical pixels is too small on this display; it's corrected once.
                CHECK(window.Tick());
                CHECK(!window.Tick());
                CHECK(*CurrentClapSize(window.state) == UiSize {1500, 1050});
                CHECK_EQ(window.num_host_resize_requests, 1u);
                CHECK_EQ(window.saved_logical_width, 1000);
            }
        }
    }

    SUBCASE("a size chosen by the host isn't second-guessed") {
        SimulatedWindow window {.state = {.clap_pixels_are_logical = false}, .display_scale_factor = 1.5};
        window.host_window_clap = {1000, 700};
        window.SetClapSize({1000, 700});
        CHECK(!window.Tick());
        CHECK_EQ(window.num_host_resize_requests, 0u);
    }

    SUBCASE("unrealising keeps the size; unusable scale factors are ignored") {
        auto window = OpenSimulatedWindow(true, 2, 800);
        CHECK(!ChangeForScaleFactor(window.state, 0).HasValue());
        CHECK(!ChangeForScaleFactor(window.state, 1000).HasValue());

        OnWindowUnrealised(window.state);
        CHECK(!window.state.configured_physical_size.HasValue());
        CHECK(*CurrentClapSize(window.state) == UiSize {800, 560});
        CHECK(!ChangeForScaleFactor(window.state, 1).HasValue());

        WindowSizeState const empty {};
        CHECK(!CurrentClapSize(empty).HasValue());
    }

    return k_success;
}

TEST_REGISTRATION(RegisterAppWindowSizeTests) {
    REGISTER_TEST(TestClampWindowSizeToScreen);
    REGISTER_TEST(TestWindowSizeUnits);
    REGISTER_TEST(TestWindowSizeAcrossScaleFactors);
}
