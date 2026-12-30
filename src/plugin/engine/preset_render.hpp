// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "servers/sample_library_server.hpp"

// Renders what a preset sounds like when a note is played, using an AudioProcessor of its own so that nothing
// that's currently loaded or playing is affected.

struct PresetRenderOptions {
    String preset_path;
    sample_lib_server::Server& sample_library_server;
    f32 sample_rate;
    FunctionRef<bool()> is_cancelled; // Polled often, from the calling thread.
};

struct PresetRender {
    Span<f32x2> frames {}; // From the PageAllocator, the caller must free it.
    f32 sample_rate {};
};

// Nullopt if it was cancelled, if the preset or anything it uses couldn't be loaded, or if it's silent.
//
// Blocks while the preset's samples load. They load on the sample library server's thread pool, so this must
// not be called from one of that pool's threads: if every one of them was waiting here, nothing could load.
// [any thread that isn't the main thread, the audio thread or in the server's thread pool]
Optional<PresetRender> RenderPreset(PresetRenderOptions const& options);
