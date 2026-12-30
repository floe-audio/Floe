// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/foundation/foundation.hpp"

#include "aspect_ratio.hpp"

constexpr UiSize k_gui_aspect_ratio = {10, 7};

constexpr u16 k_min_gui_width = SizeWithAspectRatio(300, k_gui_aspect_ratio).width;
constexpr u32 k_max_gui_width =
    SizeWithAspectRatio(LargestRepresentableValue<u16>() - k_gui_aspect_ratio.width, k_gui_aspect_ratio)
        .width;

// Smaller than k_min_gui_width because that is in physical pixels: fewer logical pixels on a scaled display.
constexpr u16 k_min_logical_window_width = 100;

constexpr f32 k_max_window_screen_fraction = 0.95f;

// Bounds a window size to a fraction of the screen, preserving the aspect ratio (rounding down, never up).
// If the screen is unknown or absurdly small, the size is returned unchanged. Idempotent.
constexpr UiSize ClampWindowSizeToScreen(UiSize size, Optional<UiSize> screen_size) {
    if (!screen_size) return size;

    auto const min_size = SizeWithAspectRatio(k_min_gui_width, k_gui_aspect_ratio);
    UiSize const max_size {
        (u16)((f32)screen_size->width * k_max_window_screen_fraction),
        (u16)((f32)screen_size->height * k_max_window_screen_fraction),
    };
    if (max_size.width < min_size.width || max_size.height < min_size.height) return size;

    if (size.width <= max_size.width && size.height <= max_size.height) return size;

    if (auto const clamped = NearestAspectRatioSizeInsideSize(max_size, k_gui_aspect_ratio);
        clamped && clamped->width >= k_min_gui_width)
        return *clamped;
    return min_size;
}

static_assert(ClampWindowSizeToScreen({2000, 1400}, k_nullopt) == UiSize {2000, 1400});
static_assert(ClampWindowSizeToScreen({1000, 700}, UiSize {1920, 1080}) == UiSize {1000, 700});
static_assert(ClampWindowSizeToScreen({65520, 45864}, UiSize {1920, 1080}) == UiSize {1460, 1022});
static_assert(ClampWindowSizeToScreen(ClampWindowSizeToScreen({65520, 45864}, UiSize {1920, 1080}),
                                      UiSize {1920, 1080}) ==
              ClampWindowSizeToScreen({65520, 45864}, UiSize {1920, 1080}));
static_assert(ClampWindowSizeToScreen({1000, 700}, UiSize {200, 140}) == UiSize {1000, 700});
static_assert(ClampWindowSizeToScreen({1000, 700}, UiSize {0, 0}) == UiSize {1000, 700});

// Window size units
// =====================================================================================================
// - Logical pixels: independent of the display's scale factor, so a logical size looks the same on any
//   display. The unit of the saved window-width preference.
// - Physical pixels: logical pixels multiplied by the display's scale factor. The unit of rendering, input
//   events and the windowing layer.
// - CLAP pixels: the unit of the CLAP GUI API. Logical on macOS, physical on Windows and X11. See the
//   CLAP_WINDOW_API_ definitions in clap/ext/gui.h.
//
// The size negotiated with the host, in CLAP pixels, is the source of truth for the window size. The scale
// factor can be wrong (before the window is on a screen) and can change (the window moves to another
// display), so physical sizes are always derived from the CLAP size, never the other way around.

constexpr bool k_clap_pixels_are_logical = IS_MACOS;

struct WindowScale {
    constexpr f64 PhysicalPixelsPerClapPixel() const { return clap_pixels_are_logical ? scale_factor : 1.0; }
    constexpr f64 ClapPixelsPerLogicalPixel() const { return clap_pixels_are_logical ? 1.0 : scale_factor; }

    f64 scale_factor = 1; // Physical pixels per logical pixel.
    bool clap_pixels_are_logical = k_clap_pixels_are_logical;
};

constexpr bool IsUsableScaleFactor(f64 scale_factor) { return scale_factor >= 0.25 && scale_factor <= 16; }

constexpr u16 ScaleDimension(u16 value, f64 multiplier) {
    auto const scaled = ((f64)value * multiplier) + 0.5;
    if (scaled >= (f64)LargestRepresentableValue<u16>()) return LargestRepresentableValue<u16>();
    return (u16)scaled;
}

constexpr UiSize PhysicalSizeFromClapSize(UiSize clap_size, WindowScale scale) {
    auto const multiplier = scale.PhysicalPixelsPerClapPixel();
    return {ScaleDimension(clap_size.width, multiplier), ScaleDimension(clap_size.height, multiplier)};
}

constexpr UiSize ClapSizeFromPhysicalSize(UiSize physical_size, WindowScale scale) {
    auto const multiplier = 1.0 / scale.PhysicalPixelsPerClapPixel();
    return {ScaleDimension(physical_size.width, multiplier),
            ScaleDimension(physical_size.height, multiplier)};
}

constexpr u16 LogicalWidthFromClapWidth(u16 clap_width, WindowScale scale) {
    return ScaleDimension(clap_width, 1.0 / scale.ClapPixelsPerLogicalPixel());
}

// Whether we can render a window of this size.
constexpr bool IsUsableClapSize(UiSize clap_size, WindowScale scale) {
    auto const physical_width = PhysicalSizeFromClapSize(clap_size, scale).width;
    return physical_width >= k_min_gui_width && physical_width <= k_max_gui_width;
}

// Sizes are conformed to the aspect ratio in CLAP pixels, the unit of the negotiation with the host, so that
// the host and Floe always agree exactly on the size.
constexpr UiSize ClapSizeFromLogicalWidth(u16 logical_width, WindowScale scale) {
    auto const clap_pixels_per_physical_pixel = 1.0 / scale.PhysicalPixelsPerClapPixel();
    auto const min_clap_width = ScaleDimension(k_min_gui_width, clap_pixels_per_physical_pixel);
    auto const max_clap_width = ScaleDimension((u16)k_max_gui_width, clap_pixels_per_physical_pixel);
    auto const clap_width = Clamp(ScaleDimension(logical_width, scale.ClapPixelsPerLogicalPixel()),
                                  min_clap_width,
                                  max_clap_width);
    auto result = SizeWithAspectRatio(clap_width, k_gui_aspect_ratio);
    while (PhysicalSizeFromClapSize(result, scale).width < k_min_gui_width)
        result = {(u16)(result.width + k_gui_aspect_ratio.width),
                  (u16)(result.height + k_gui_aspect_ratio.height)};
    while (PhysicalSizeFromClapSize(result, scale).width > k_max_gui_width)
        result = {(u16)(result.width - k_gui_aspect_ratio.width),
                  (u16)(result.height - k_gui_aspect_ratio.height)};
    return result;
}

// The largest aspect-ratio size that fits inside the given size. nullopt if there's no usable size.
constexpr Optional<UiSize> UsableClapSizeInside(UiSize32 clap_size, WindowScale scale) {
    auto const conformed = NearestAspectRatioSizeInsideSize32(clap_size, k_gui_aspect_ratio);
    if (!conformed) return k_nullopt;
    if (conformed->width > LargestRepresentableValue<u16>() ||
        conformed->height > LargestRepresentableValue<u16>())
        return k_nullopt;
    UiSize const result {(u16)conformed->width, (u16)conformed->height};
    if (!IsUsableClapSize(result, scale)) return k_nullopt;
    return result;
}

// The CLAP size that keeps the window looking the same size after the scale factor changes. Where CLAP
// pixels are logical that's the same CLAP size: only the physical size changes.
constexpr UiSize ClapSizeForNewScale(UiSize clap_size, WindowScale old_scale, WindowScale new_scale) {
    if (new_scale.clap_pixels_are_logical) return clap_size;
    if (old_scale.scale_factor == new_scale.scale_factor) return clap_size;
    return ClapSizeFromLogicalWidth(LogicalWidthFromClapWidth(clap_size.width, old_scale), new_scale);
}

// macOS, 2x display: a 500x350 point window is 1000x700 physical pixels.
static_assert(PhysicalSizeFromClapSize({500, 350}, {.scale_factor = 2, .clap_pixels_are_logical = true}) ==
              UiSize {1000, 700});
static_assert(ClapSizeFromPhysicalSize({1000, 700}, {.scale_factor = 2, .clap_pixels_are_logical = true}) ==
              UiSize {500, 350});
static_assert(ClapSizeFromLogicalWidth(1000, {.scale_factor = 2, .clap_pixels_are_logical = true}) ==
              UiSize {1000, 700});
// Windows, 150% display: CLAP pixels are physical.
static_assert(PhysicalSizeFromClapSize({1500, 1050},
                                       {.scale_factor = 1.5, .clap_pixels_are_logical = false}) ==
              UiSize {1500, 1050});
static_assert(LogicalWidthFromClapWidth(1500, {.scale_factor = 1.5, .clap_pixels_are_logical = false}) ==
              1000);
static_assert(ClapSizeFromLogicalWidth(1000, {.scale_factor = 1.5, .clap_pixels_are_logical = false}) ==
              UiSize {1500, 1050});

// What we know about a window's size. The windowing system tells us sizes in physical pixels ('configures'
// us); we remember the scale factor that was in effect at that moment so the CLAP size can be recovered
// exactly, whatever the scale factor is now.
struct WindowSizeState {
    // Set by us or the host; used until the windowing system first configures the window.
    Optional<UiSize> requested_clap_size {};
    // If the requested size was worked out by us for a particular scale factor (rather than chosen by the
    // host), this is it; else 0. It's a guess when made before the window exists.
    f64 requested_scale_factor {};

    Optional<UiSize> configured_physical_size {};
    f64 configured_scale_factor {};
    bool clap_pixels_are_logical = k_clap_pixels_are_logical;
};

void OnWindowConfigured(WindowSizeState& state, UiSize physical_size, f64 scale_factor);
void OnWindowUnrealised(WindowSizeState& state);

// nullopt if no size has been requested or configured yet.
Optional<UiSize> CurrentClapSize(WindowSizeState const& state);

struct ScaleFactorChange {
    UiSize clap_size;
    UiSize physical_size;
    // The CLAP size is different to before, so the host needs to resize its window too.
    bool clap_size_changed;
};

// The window's physical size was configured under a different scale factor to the current one: the window
// has moved to a display with a different scale factor, the display's settings changed, or the scale
// factor was a guess because the window wasn't on a screen yet. Returns what's needed to keep the window
// looking the same size, or nullopt if nothing needs to change.
Optional<ScaleFactorChange> ChangeForScaleFactor(WindowSizeState const& state, f64 current_scale_factor);

// A step that is a multiple of the GUI aspect ratio width, but large enough that doing +1 step
// feels like a reasonable change.
constexpr u16 k_window_width_step = []() {
    u16 step = k_gui_aspect_ratio.width;
    while (step < 100)
        step += k_gui_aspect_ratio.width;
    return step;
}();
