// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "gui/core/gui_fwd.hpp"

struct LimiterDisplayState {};

// Static curve of the limiter: how output level follows input level at the current Gain and Ceiling, with a
// live marker at the current input level. Not interactive.
void DoLimiterDisplay(GuiState& g, Rect viewport_r, bool greyed_out);
