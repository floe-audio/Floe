// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "shared/descriptors/param_descriptors.hpp"
#include "shared/sample_library/sample_library.hpp"
#include "shared/state/instrument.hpp"
#include "shared/state/loop_behaviour.hpp"

#include "servers/sample_library_server.hpp"

namespace detail {
LoopBehaviour::Value Behaviour(LoopBehaviourId id);
} // namespace detail

LoopBehaviour ActualLoopBehaviour(Instrument const& inst,
                                  param_values::LoopMode desired_loop_mode,
                                  bool volume_envelope_on);

String LoopModeDescription(param_values::LoopMode mode);
