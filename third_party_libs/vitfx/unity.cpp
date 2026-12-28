// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// Compiles the whole library as one file: the sources share the same slow-to-parse headers.

#include "src/synthesis/effects/reverb.cpp"
#include "src/synthesis/effects/phaser.cpp"
#include "src/synthesis/effects/delay.cpp"
#include "src/synthesis/effects/compressor.cpp"
#include "src/synthesis/framework/processor.cpp"
#include "src/synthesis/framework/processor_router.cpp"
#include "src/synthesis/framework/value.cpp"
#include "src/synthesis/framework/feedback.cpp"
#include "src/synthesis/framework/operators.cpp"
#include "src/synthesis/filters/phaser_filter.cpp"
#include "src/synthesis/filters/synth_filter.cpp"
#include "wrapper.cpp"
