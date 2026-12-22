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

Arena& BeginConfirmationDialog(ConfirmationDialogState& state) {
    state.title = {};
    state.body_text = {};
    state.callback = nullptr;
    state.arena.Reset();
    return state.arena;
}

static void ConfirmationDialogContent(GuiBuilder& builder, ConfirmationDialogState& state) {
    auto const panel = DoBox(builder,
                             {
                                 .size = k_fill,
                                 .padding = {.lrtb = k_default_spacing},
                                 .gap = k_default_spacing,
                                 .direction = Direction::Column,
                                 .cross_align = CrossAlign::Start,
                             });

    DoBox(builder,
          panel,
          {
              .text = state.body_text,
              .font = FontType::Body,
              .text_overflow = TextOverflow::Wrap,
              .size = {k_fill, k_hug},
          });

    auto const buttons_container = DoBox(builder,
                                         panel,
                                         {
                                             .size = {k_fill, k_hug},
                                             .gap = k_default_spacing,
                                             .direction = Direction::Row,
                                             .align = Align::End,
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
                                      root,
                                      {
                                          .size = {k_fill, k_fill},
                                          .align = Align::Middle,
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
