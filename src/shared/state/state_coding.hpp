// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "state_snapshot.hpp"

#define FLOE_PRESET_FILE_EXTENSION ".floe-preset"

struct StateVersions {
    Version floe_version {};
    u16 state_version {};
};

struct CodeStateArguments {
    enum class Mode : u8 { Decode, Encode };

    Mode mode;
    FunctionRef<ErrorCodeOr<void>(void* data, usize bytes)> read_or_write_data;
    StateSource source;
    bool write_experimental_params;
    // When decoding, skip the legacy→modern param remapping. No effect when encoding.
    bool skip_param_adaptation;
    StateVersions* out_versions;
};

// "Code" as in decode/encode
ErrorCodeOr<void> CodeState(StateSnapshot& state, CodeStateArguments const& args);

enum class PresetFormat : u8 { Floe, Mirage, Count };

Optional<PresetFormat> PresetFormatFromPath(String path);

ErrorCodeOr<void> DecodeMirageJsonState(StateSnapshot& state,
                                        Arena& scratch_arena,
                                        String json_data,
                                        bool adapt_for_latest_version = true);

struct DecodeStateOptions {
    bool skip_param_adaptation = false;
    StateVersions* out_versions = nullptr;
};

ErrorCodeOr<StateSnapshot>
DecodeFromMemory(Span<u8 const> data, StateSource source, DecodeStateOptions options = {});

ErrorCodeOr<StateSnapshot>
LoadPresetFile(String filepath, Arena& scratch_arena, DecodeStateOptions options = {});

ErrorCodeOr<StateSnapshot>
LoadPresetFile(PresetFormat format, Reader& reader, Arena& scratch_arena, DecodeStateOptions options = {});

// The caller is responsible for setting state.extras.preset_uuid before calling - that value is what
// gets embedded in the file and becomes the preset's identity.
ErrorCodeOr<void> SavePresetFile(String path, StateSnapshot const& state, bool write_experimental_params);

enum class PresetNameError : u8 { Empty, TooLong, InvalidCharacters, AlreadyExists };

// Whether the name works as a filename on every OS. 'name' should have no surrounding whitespace.
Optional<PresetNameError> ValidatePresetName(String name, usize max_size, Span<String const> existing_names);

String PresetNameErrorString(PresetNameError error);

// True if a state file at this format version was written before preset_uuid embedding existed -
// i.e. its identity is the content-derived fallback that the loader populates on read.
bool PresetFilePredatesEmbeddedUuid(u16 state_version);
