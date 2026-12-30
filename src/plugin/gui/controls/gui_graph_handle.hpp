// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "gui/core/gui_fwd.hpp"
#include "gui/framework/gui_frame.hpp"
#include "gui/framework/gui_imgui.hpp"
#include "processor/param.hpp"

// A draggable circle on a display, for editing the parameters that the display is a picture of. Two flavours
// share this: a handle that sits on the feature it moves and is always shown, and an XY pad that covers a
// whole display and only shows its handle while the cursor is over it.

struct GraphHandleDrag {
    // How far the handle has been dragged since the click, in pixels. Holding shift slows it down.
    f32x2 movement;
    Span<f32 const> linear_values_at_click; // Parallel to GraphHandleOptions::params.
};

enum class GraphHandleVisibility : u8 { Always, WhenHovered };

// Handles sit at the values their parameters are set to. The macro-adjusted position is only drawn.
enum class GraphHandleValues : u8 { Set, MacroAdjusted };

constexpr usize k_max_graph_handle_params = 4;

struct GraphHandleOptions {
    imgui::Id id;
    Rect display_window_r; // The whole display: the value popup is placed outside of it.
    // Where a drag can start. If nullopt, it's a square around the handle of grab_radius, in WW.
    Optional<Rect> grab_window_r {};
    f32 grab_radius = 14.0f;
    // The handle can't be dragged out of this, so dragging past an edge and back doesn't leave it trailing
    // behind the cursor.
    Optional<Rect> clamp_window_r {};
    TrivialFunctionRef<f32x2(GraphHandleValues)> handle_pos; // Window coords.
    GraphHandleVisibility visibility;
    Span<DescribedParamValue const> params; // Everything a drag can change.
    // For a handle with one parameter, that moves along a path as the parameter changes: where the handle
    // sits for a linear value, with everything else as it's set. A drag sets the value whose position is
    // nearest the cursor, so the handle follows the cursor as closely as its path allows. on_drag is unused.
    TrivialFunctionRef<f32x2(f32)> path_pos_for_linear_value {};
    // What dragging in each direction changes, for a handle without a path. One of them can be empty.
    String horizontal_name {};
    String vertical_name {};
    DescribedParamValue const* scroll_param = nullptr; // Nullptr if the wheel does nothing.
    Optional<ParamIndex> double_click_param {}; // Opens a text input for this parameter.
    Optional<ParamIndex> on_param {}; // Switched on, if it's off, when the handle is dragged.
    String drag_name; // Names the undo step.
    String tooltip;
    String value_popup_note {};
    bool greyed_out;
    CursorType cursor = CursorType::AllArrows;
    TrivialFunctionRef<void(GraphHandleDrag const&)> on_drag {};
};

// Call after drawing the display. Does nothing if a legacy parameter is overriding any of the parameters.
void DoGraphHandle(GuiState& g, GraphHandleOptions const& options);

// For a parameter that follows the handle along a straight scale: the linear value after dragging by
// movement_pixels, where pixels_for_full_range is the length of the parameter's whole range on screen.
// Negative pixels_for_full_range reverses the direction.
f32 DraggedLinearValue(ParamDescriptor const& info,
                       f32 linear_value_at_click,
                       f32 movement_pixels,
                       f32 pixels_for_full_range);

// A handle over a whole display whose position is the two parameters' positions in their ranges: x_param's
// minimum at the left, y_param's at the bottom.
struct GraphXyPadOptions {
    imgui::Id id;
    Rect viewport_r;
    DescribedParamValue const& x_param;
    DescribedParamValue const& y_param;
    String x_name {}; // If empty, the parameter's name.
    String y_name {};
    Optional<ParamIndex> on_param {};
    String drag_name;
    String tooltip;
    String value_popup_note {};
    bool greyed_out;
};

// Call after drawing the display.
void DoGraphXyPad(GuiState& g, GraphXyPadOptions const& options);
