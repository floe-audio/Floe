// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "base/foundation/foundation.hpp"

#include "shared/descriptors/param_descriptors.hpp"
#include "shared/state/macros.hpp"

#include "gui/framework/gui_builder.hpp"

struct GuiState;

struct MacrosGuiState {
    // If set, we're in 'macro destination select mode'. The value is the index of the macro that we want to
    // connect.
    Optional<u8> macro_destination_select_mode {};

    // The destination knob that is currently active. We use this to highlight the parameters that it's linked
    // to.
    struct DestinationKnob {
        MacroDestination& dest;
        Rect r;
    };
    Optional<DestinationKnob> active_destination_knob {};

    BoundedArray<TrivialFixedSizeFunction<64, void(GuiState&)>, 4> draw_overlays {};

    struct HotDestinationParam {
        Rect r {};
        ParamIndex param_index;
    };
    Optional<HotDestinationParam> hot_destination_param {};

    // If set, open a text editor for this destination knob on the next frame.
    struct DestinationTextEditor {
        u8 macro_index;
        u8 destination_index;
    };
    Optional<DestinationTextEditor> destination_text_editor_to_open {};

    // If set, open the range editor popup for this destination knob on the next frame.
    struct DestinationRangeEditor {
        u8 macro_index;
        u8 destination_index;
    };
    Optional<DestinationRangeEditor> range_editor_to_open {};

    bool range_editor_keeps_current_value = false;

    // Captured when a range knob starts dragging so every frame of the drag solves from the same starting
    // state.
    struct RangeEditDragStart {
        Array<f32, k_num_parameters> param_values;
        MacroDestinations macros;
    };
    Optional<RangeEditDragStart> range_edit_drag_start {};

    // Set each frame by whatever wants to audition a macro position; sent to the audio thread at the end of
    // the frame.
    Optional<MacroPositionOverride> macro_audition_request {};

    imgui::Id open_remove_destination_button_id {0};

    // A macro that's shown in the edit GUI despite controlling nothing yet, so that it can be given its
    // first destination.
    Optional<u8> revealed_empty_macro {};
    bool scroll_to_revealed_macro = false;
};

using ShownMacros = BoundedArray<u8, k_num_macros>;

// The first few macros are always shown. The rest are only shown once they control something.
ShownMacros ShownMacroIndices(MacroDestinations const& destinations, Optional<u8> also_show = {});

// Fills the bounds with a viewport that scrolls sideways when there are too many macros to fit.
void DoMacrosEditGui(GuiState& g, Box const& bounds);

void OverlayMacroDestinationRegion(GuiState& g, Rect window_r, ParamIndex param_index);

void MacroGuiBeginFrame(GuiState& g);
void MacroGuiEndFrame(GuiState& g);
