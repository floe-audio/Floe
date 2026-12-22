// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/app/persistent_store.hpp"

#include "gui/framework/gui_imgui.hpp"

namespace prefs {
struct Preferences;
}
struct Engine;

struct ScreenshotPrepContext {
    imgui::Context& imgui;
    prefs::Preferences& prefs;
    Engine& engine;
};

template <typename State>
struct GuiSubsystem {
    void (*encode)(State const&, imgui::Context&, persistent_store::StoreTable&, Arena&) = nullptr;
    void (*decode)(State&, imgui::Context&, persistent_store::StoreTable const&) = nullptr;
};
