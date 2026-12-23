// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "gui/framework/gui_builder.hpp"

struct GuiState;

// The menu for the layer as a whole. Shown when the box is right-clicked, or straight away if open is true.
void DoLayerMenu(GuiState& g, Box const& box, u8 layer_index, bool open);
String LayerMenuTooltip(GuiState& g, u8 layer_index);

// The menu for just the layer's Instrument.
void DoInstSelectorRightClickMenu(GuiState& g, Box selector_button, u8 layer_index);
