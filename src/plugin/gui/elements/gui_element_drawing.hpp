// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "dsp/peak_meter.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/framework/colours.hpp"
#include "gui/framework/gui_builder.hpp"
#include "gui/framework/gui_imgui.hpp"

// Drawing functions always need window coordinates, not viewport coordinates.

void DrawDropShadow(DrawList& draw_list, Rect r, DropShadowOptions const& options = {});

// The body of a control such as a button or value field. Works over any colour, including translucent ones.
void DrawControlSurface(imgui::Context const& imgui,
                        Rect r,
                        u32 colour,
                        ControlSurfaceOptions const& options = {});

// The strip that a row of GuiSurface::Light tabs sits in, drawn over its fill.
void DrawTabTrack(imgui::Context const& imgui, Rect r);
void DrawSelectedTabEdge(imgui::Context const& imgui, Rect r);

// Three diagonal lines filling the rect's bottom-right triangle, the classic corner grip.
void DrawResizeCornerGrip(imgui::Context const& imgui, Rect r, u32 colour);

// 1px except on very large GUIs. Whole pixels only: fractional widths render unevenly without anti-aliasing.
inline f32 HairlineThickness() { return Max(1.0f, Floor(WwToPixels(0.5f))); }

// For anti-aliased curves: base_pixels except on very large GUIs, growing smoothly from there.
inline f32 CurveLineThickness(f32 base_pixels) { return Max(base_pixels, WwToPixels(base_pixels / 2)); }

// Graph-like displays share these so that they all read as the same kind of surface.
void DrawGraphBackground(imgui::Context const& imgui, Rect window_r, u32 colour = ToU32(k_graph_back_col));

// The fill between a curve and its baseline. points must be ordered by x.
void DrawGraphArea(imgui::Context const& imgui,
                   Span<f32x2 const> points,
                   f32 baseline_y,
                   u32 colour = ToU32(k_graph_area_col));

// Draw before the curve's line.
void DrawGraphLineGlow(imgui::Context const& imgui,
                       Span<f32x2 const> points,
                       u32 line_colour,
                       f32 line_thickness);

void DrawGraphHandle(imgui::Context const& imgui, f32x2 pos, f32 radius, u32 colour);

// A ring where a macro has carried a graph handle to. Draws nothing if that's where the handle already is.
// Draw before the handle itself.
void DrawMacroAdjustedGraphHandle(imgui::Context const& imgui, f32x2 set_pos, f32x2 adjusted_pos, f32 radius);

struct VoiceMarkerLineOptions {
    f32 opacity = 1;
    u32 col = ToU32(k_voice_marker_col);
};
void DrawVoiceMarkerLine(imgui::Context const& imgui,
                         f32x2 pos,
                         f32 height,
                         f32 left_min,
                         Optional<Line> upper_line,
                         VoiceMarkerLineOptions const& options);

struct DrawParameterTextInputOptions {
    GuiSurface surface = GuiSurface::Glass;
    bool draw_border = true;
};

void DrawParameterTextInput(imgui::Context const& imgui,
                            Rect r,
                            imgui::TextInputResult const& result,
                            DrawParameterTextInputOptions const& options = {});

struct DrawTextInputConfig {
    Col text_col = {.c = Col::Text};
    Col cursor_col = {.c = Col::Text};
    Col selection_col = {.c = Col::Highlight, .alpha = 128};
};

void DrawTextInput(imgui::Context& imgui,
                   imgui::TextInputResult const& result,
                   DrawTextInputConfig const& config = {});

struct DrawKnobOptions {
    u32 highlight_col;
    u32 line_col;
    Optional<f32> overload_position;
    Optional<f32> outer_arc_percent;
    Span<f32 const> voice_blips_01 {}; // Per-voice markers drawn on the outer arc.
    bool greyed_out;
    bool is_fake;
    bool bidirectional;
};

void DrawKnob(imgui::Context& imgui, imgui::Id id, Rect r, f32 percent, DrawKnobOptions const& style);

struct DrawPeakMeterOptions {
    bool flash_when_clipping;
    bool show_db_markers = true;
    bool show_min_max_markers = false; // Also draws markers at min_db and max_db.
    f32 min_db = -60.0f;
    f32 max_db = 10.0f;
    f32 marker_interval_db = 12.0f;
    int gap_px = 2;

    // If false, the meter is drawn in a single colour throughout, with no yellow/red warning zones or
    // overload background tint. Use this where a hot reading doesn't itself indicate a problem, e.g. a
    // per-layer meter measured before layers are summed and before any master effect runs.
    bool show_warning_zones = true;

    // The warning-coloured region runs from this level up to 0dB. Ignored if show_warning_zones is false.
    f32 yellow_zone_min_db = -12.0f;

    // Draws a horizontal line across the channels at this level, e.g. a limiter threshold or ceiling.
    Optional<f32> marker_db {};
    u32 marker_col = 0; // 0 uses the default peak colour.
    String marker_description {}; // What the line means, for the tooltip. E.g. "Ceiling".

    // If the true level is above this but would otherwise be below min_db (and so not drawn at all),
    // draw a 1px sliver at the bottom of the meter to indicate there's still some signal present.
    Optional<f32> low_signal_threshold_db {};
};

struct DrawGainReductionMeterOptions {
    f32 gain_reduction_db;
    u32 col;
    f32 max_reduction_db = 12.0f; // The reduction level at which the bar is full.
    String effect_name {}; // What's doing the reducing, for the tooltip. E.g. "limiter".
};

// Single downward bar from 0dB showing how much an effect is currently attenuating.
void DrawGainReductionMeter(imgui::Context& imgui, Rect r, DrawGainReductionMeterOptions const& options);

struct DrawLoudnessMeterOptions {
    f32 short_term_lufs; // bar fill
    f32 momentary_lufs; // marker line
    f32 target_min_lufs; // extent of the good-colour region of the fill
    f32 target_max_lufs;
    f32 fade_lu = 6.0f; // distance beyond the target band over which the good colour fades to quiet/hot
    f32 min_lufs = -44.0f;
    f32 max_lufs = -8.0f;
};

// Single bar of short-term loudness with a momentary marker. The fill is a gradient: good within the target
// band, fading to quiet below it and hot above it.
void DrawLoudnessMeter(imgui::Context& imgui, Rect r, DrawLoudnessMeterOptions const& options);

struct DrawVerticalSliderOptions {
    u32 highlight_col;
    u32 line_col;
    Optional<f32> modulation_percent; // If set, draws a line at this position showing the modulated value.
    Span<f32 const> voice_blips_01 {}; // Per-voice markers drawn on the channel.
    bool greyed_out;
    bool is_fake;
};

void DrawVerticalSlider(imgui::Context& imgui,
                        imgui::Id id,
                        Rect r,
                        f32 percent,
                        DrawVerticalSliderOptions const& options);

void DrawPeakMeter(imgui::Context& imgui,
                   Rect r,
                   StereoPeakMeter const* level,
                   DrawPeakMeterOptions const& options);

void DrawOverlayTooltipForRect(imgui::Context const& imgui, Fonts& fonts, DrawTooltipArgs const& args);

void DrawLightScrollbars(imgui::Context const& imgui, imgui::ViewportScrollbars const& bars);
void DrawDarkScrollbars(imgui::Context const& imgui, imgui::ViewportScrollbars const& bars);
void DrawGlassScrollbars(imgui::Context const& imgui, imgui::ViewportScrollbars const& bars);

void DrawFullscreenDim(imgui::Context const& imgui);

// Panels that float over the main UI (browsers, dark popups): a lighter dim than a full modal, and an
// outline of a black edge with a highlight inside it so the border stays clear over any background.
constexpr Col k_floating_panel_outline_edge_col {.c = Col::Black};
constexpr Col k_floating_panel_outline_highlight_col {.c = Col::White, .alpha = 58};
void DrawFloatingPanelDim(imgui::Context const& imgui);
void DrawFloatingPanelOutline(imgui::Context const& imgui, Rect r, f32 rounding);

void DrawModalViewportBackgroundWithFullscreenDim(imgui::Context const& imgui);
void DrawOverlayViewportBackground(imgui::Context const& imgui);
void DrawLightPopupMenuBackground(imgui::Context const& imgui);
void DrawDarkPopupMenuBackground(imgui::Context const& imgui);
