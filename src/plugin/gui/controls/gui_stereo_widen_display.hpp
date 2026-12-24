// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "gui/core/gui_fwd.hpp"

struct StereoWidenDisplayState {};

// Picture of the stereo image at the current Width and Mode. The handle on the edge of the image drags
// Width left/right.
void DoStereoWidenDisplay(GuiState& g, Rect viewport_r, bool greyed_out);
