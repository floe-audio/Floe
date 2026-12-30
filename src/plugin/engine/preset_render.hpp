// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/state/state_snapshot.hpp"

#include "servers/sample_library_server.hpp"

// Renders what a preset sounds like when a note is played, using an AudioProcessor of its own so that nothing
// that's currently loaded or playing is affected.

struct PresetRenderOptions {
    sample_lib_server::Server& sample_library_server;
    f32 sample_rate;
    FunctionRef<bool()> is_cancelled; // Polled often, from the calling thread.
};

struct PresetRender {
    Span<f32x2> frames {}; // From the PageAllocator, the caller must free it.
    f32 sample_rate {};
};

// Nullopt if it was cancelled, if anything the state uses couldn't be loaded, or if it's silent.
//
// Blocks while the state's samples load. They load on the sample library server's thread pool, so this must
// not be called from one of that pool's threads: if every one of them was waiting here, nothing could load.
// [any thread that isn't the main thread, the audio thread or in the server's thread pool]
Optional<PresetRender> RenderState(StateSnapshot const& state, PresetRenderOptions const& options);

// Same as RenderState, but also nullopt if the file couldn't be loaded.
Optional<PresetRender> RenderPreset(String preset_path, PresetRenderOptions const& options);

// A state for hearing an instrument as it sounds when it's loaded into an otherwise untouched Floe.
StateSnapshot StateForInstrument(sample_lib::InstrumentId const& id);
