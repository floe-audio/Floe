// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "gui/framework/gui_frame.hpp"
#include "gui/framework/renderer.hpp"

struct GuiState;

bool IsScreenshotRequest(String id_name);
bool IsAnyScreenshotInProgress();

void PrepareSubsystemsForScreenshot(GuiState& g);
void MaybeFireScreenshot(GuiState& g);

// Writes the PNG, and a JSON file beside it if there are overlays. Returns false if there is no PNG.
bool WriteScreenshot(Renderer::ScreenshotPixels const& shot,
                     GuiFrameOutput::ScreenshotRequest const& request,
                     Arena& scratch_arena);

// Writes the interactive elements recorded this frame as JSON, if a dump path was requested.
void MaybeWriteUiDump(GuiState& g);
