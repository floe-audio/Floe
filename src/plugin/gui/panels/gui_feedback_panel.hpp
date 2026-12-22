// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "gui/overlays/gui_notifications.hpp"

struct FeedbackPanelState {
    static constexpr u64 k_panel_id = HashFnv1a("feedback-panel");
    BoundedString<Kb(4)> description {};
    BoundedString<64> email {};
    bool send_diagnostic_data {true};
};

struct FeedbackPanelContext {
    Notifications& notifications;
};

void DoFeedbackPanel(GuiBuilder& builder, FeedbackPanelContext& context, FeedbackPanelState& state);
