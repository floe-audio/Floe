// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/state/instrument.hpp"
#include "shared/state/macros.hpp"

#include "param.hpp"

struct AudioProcessor;

// Everything outside of a parameter's own value that decides whether it can be heard.
struct ParamActivityContext {
    Parameters const& params;
    Array<InstrumentType, k_num_layers> instrument_types;
    Array<bool, k_num_layers> arp_forced_on; // Sliced instruments always run the arpeggiator.
    bool mpe_enabled;
};

// Main thread.
ParamActivityContext CreateParamActivityContext(AudioProcessor const& processor);

// Empty if the parameter has an effect on the sound. Otherwise, a short lowercase clause saying what's
// stopping it, such as "filter is off". Switches that turn a section on are active themselves.
String ParamInactiveReason(ParamActivityContext const& context, ParamIndex param_index);

// Empty if turning the macro changes the sound.
String MacroInactiveReason(ParamActivityContext const& context,
                           MacroDestinations const& destinations,
                           u8 macro_index);
