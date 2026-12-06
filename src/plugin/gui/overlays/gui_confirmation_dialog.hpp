// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/foundation.hpp"
#include "os/misc.hpp"

#include "gui/core/gui_fwd.hpp"

enum class ConfirmationDialogResult : u8 {
    Cancel,
    Ok,
};

struct ConfirmationDialogState {
    static constexpr imgui::Id k_id = SourceLocationHash();
    String title {};
    String body_text {};
    TrivialFixedSizeFunction<64, void(ConfirmationDialogResult)> callback {};
    ArenaAllocator arena {Malloc::Instance(), 0, 512};
};

// Resets the arena and clears the previous dialog; returns the arena for the title, body and callback
// captures.
ArenaAllocator& BeginConfirmationDialog(ConfirmationDialogState& state);
void DoConfirmationDialog(GuiBuilder& builder, ConfirmationDialogState& state);
void CancelConfirmationDialog(ConfirmationDialogState& state);
