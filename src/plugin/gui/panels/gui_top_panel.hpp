// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "gui/core/gui_fwd.hpp"
#include "gui/framework/image.hpp"

struct LogoImageDecode {};

OwnedImageBytes DecodeLogoImage(LogoImageDecode const& request);

void TopPanel(GuiState& g, Rect bounds, GuiFrameContext const& frame_context);
