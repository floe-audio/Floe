// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_pinned_view_toggle.hpp"

#include "engine/engine.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"

void DoPinnedViewToggle(GuiState& g, Box parent) {
    auto const viewing_pinned = ViewingPinnedSnapshot(g.engine);
    auto const modified = StateModifiedFromPinned(g);
    auto const has_comparison = viewing_pinned || modified;
    auto const original_selected = viewing_pinned || !modified;

    auto const left_label = "Original"_s;
    auto const right_label = "Modified"_s;
    auto const segment_width = 70.0f;
    auto const height = k_mid_button_height;
    auto const font_size_scale = 1.0f;

    constexpr f32 k_track_padding = 2;
    auto const scale = [&](u32 a) { return (u8)((a * (has_comparison ? 255u : 95u)) / 255u); };

    auto const track = DoBox(
        g.builder,
        parent,
        {
            .size = {(segment_width * 2) + (k_track_padding * 2), height},
            .padding = {.lr = k_track_padding, .tb = k_track_padding},
            .direction = Direction::Row,
            .align = Align::Middle,
            .fill = has_comparison ? Colours {ColSet {
                                         .base = Col {.c = Col::White, .alpha = scale(18)},
                                         .hot = Col {.c = Col::White, .alpha = scale(26)},
                                         .active = Col {.c = Col::White, .alpha = scale(34)},
                                     }}
                                   : Colours {Col {.c = Col::White, .alpha = scale(18)}},
            .radius = k_corner_rounding,
            .button = has_comparison,
            .tooltip =
                viewing_pinned
                    ? "You're hearing the original: the preset as it was last loaded or saved. Switch back to Modified to return to your changes.\n\nCareful: editing anything while viewing the original discards your modifications, but you can always use the Undo button in the top panel."_s
                : modified
                    ? "Flick between your modified version and the original: the preset as it was last loaded or saved. It's an easy way to check whether your changes are actually an improvement.\n\nCareful: editing anything while viewing the original discards your modifications, but you can always use the Undo button in the top panel."_s
                    : "Compare your changes against the preset. Once you've modified something, this lets you flick between the preset as it was last loaded or saved and your modified version, so you can hear exactly what your changes have done."_s,
        });

    auto const do_segment = [&](String label, bool selected, u64 segment_id) {
        auto const cell = DoBox(g.builder,
                                track,
                                {
                                    .id_extra = segment_id,
                                    .size = {segment_width, k_fill},
                                    .align = Align::Middle,
                                    .cross_align = CrossAlign::Middle,
                                    .fill = selected ? Colours {Col {.c = Col::White, .alpha = scale(40)}}
                                                     : Colours {Col {.c = Col::None}},
                                    .radius = k_corner_rounding * 0.85f,
                                });
        DoBox(g.builder,
              cell,
              {
                  .text = label,
                  .font = FontType::Body,
                  .font_size = font_size_scale != 1.0f ? k_font_body_size * font_size_scale : 0,
                  .text_colour = Col {.c = Col::White, .alpha = scale(selected ? 240 : 130)},
              });
    };

    do_segment(left_label, original_selected, 0);
    do_segment(right_label, !original_selected, 1);

    if (track.button_fired) TogglePinnedView(g.engine);
}
