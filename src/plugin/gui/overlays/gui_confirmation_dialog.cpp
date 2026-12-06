// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_confirmation_dialog.hpp"

#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_modal.hpp"

static void RunAndClearCallback(ConfirmationDialogState& state, ConfirmationDialogResult result) {
    if (!state.callback) return;
    auto const callback = state.callback;
    state.callback = nullptr;
    callback(result);
}

ArenaAllocator& BeginConfirmationDialog(ConfirmationDialogState& state) {
    state.title = {};
    state.body_text = {};
    state.callback = nullptr;
    state.arena.ResetCursorAndConsolidateRegions();
    return state.arena;
}

static void ConfirmationDialogContent(GuiBuilder& builder, ConfirmationDialogState& state) {
    auto const panel = DoBox(builder,
                             {
                                 .layout {
                                     .size = layout::k_fill_parent,
                                     .contents_padding = {.lrtb = k_default_spacing},
                                     .contents_gap = k_default_spacing,
                                     .contents_direction = layout::Direction::Column,
                                     .contents_align = layout::Alignment::Start,
                                     .contents_cross_axis_align = layout::CrossAxisAlign::Start,
                                 },
                             });

    DoBox(builder,
          {
              .parent = panel,
              .text = state.body_text,
              .wrap_width = k_wrap_to_parent,
              .size_from_text = true,
              .font = FontType::Body,
          });

    auto const buttons_container = DoBox(builder,
                                         {
                                             .parent = panel,
                                             .layout {
                                                 .size = {layout::k_fill_parent, layout::k_hug_contents},
                                                 .contents_gap = k_default_spacing,
                                                 .contents_direction = layout::Direction::Row,
                                                 .contents_align = layout::Alignment::End,
                                             },
                                         });

    if (TextButton(builder, buttons_container, {.text = "Cancel"})) {
        builder.imgui.CloseTopModal();
        RunAndClearCallback(state, ConfirmationDialogResult::Cancel);
    }

    if (TextButton(builder, buttons_container, {.text = "OK", .is_default = true})) {
        builder.imgui.CloseTopModal();
        RunAndClearCallback(state, ConfirmationDialogResult::Ok);
    }
}

static void ConfirmationDialog(GuiBuilder& builder, ConfirmationDialogState& state) {
    auto const root = DoModalRootBox(builder);

    DoModalHeader(builder,
                  {
                      .parent = root,
                      .title = state.title,
                  });

    DoModalDivider(builder, root, {.horizontal = true});

    DoBoxViewport(builder,
                  {
                      .run = [&state](GuiBuilder& b) { ConfirmationDialogContent(b, state); },
                      .bounds = DoBox(builder,
                                      {
                                          .parent = root,
                                          .layout {
                                              .size = {layout::k_fill_parent, layout::k_fill_parent},
                                          },
                                      }),
                      .imgui_id = builder.imgui.MakeId("ConfirmDialogContent"),
                      .viewport_config = k_default_modal_subviewport,
                  });
}

void DoConfirmationDialog(GuiBuilder& builder, ConfirmationDialogState& state) {
    if (!builder.imgui.IsModalOpen(state.k_id)) {
        // Closed some other way, such as Escape or clicking outside. Callbacks may own memory, so they must
        // run.
        RunAndClearCallback(state, ConfirmationDialogResult::Cancel);
        return;
    }
    DoBoxViewport(builder,
                  {
                      .run = [&state](GuiBuilder& b) { ConfirmationDialog(b, state); },
                      .bounds = CentredModalRect(f32x2 {380.0f, 300.0f}),
                      .imgui_id = state.k_id,
                      .viewport_config = k_default_modal_viewport,
                  });
}

void CancelConfirmationDialog(ConfirmationDialogState& state) {
    RunAndClearCallback(state, ConfirmationDialogResult::Cancel);
}
