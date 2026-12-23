// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/filesystem.hpp"

#include "shared/state/state_snapshot.hpp"

// A section preset stores one part of Floe's state, such as a layer, an effect or a layer's LFO tab. The file
// is a small header saying which type of section it's for, followed by a complete preset state in which
// everything outside the section is default. That way they get the same backwards compatibility as presets.

#define FLOE_SECTION_PRESET_FILE_EXTENSION ".floe-section"

constexpr usize k_max_section_preset_name_size = 100;

struct SectionPresetType {
    String id; // Stored in files: never change.
    String folder_name;
};

// Not every section can have presets: see the implementation. The type doesn't depend on which layer the
// section belongs to.
Optional<SectionPresetType> SectionPresetTypeForSection(StateSnapshotSection const& section);

// The section that a preset's data is stored in: the same section but always in the first layer.
StateSnapshotSection StoredSectionFor(StateSnapshotSection const& section);

// A state that's default except for the given section of the source, which is put in StoredSectionFor().
StateSnapshot SectionPresetState(StateSnapshot const& source, StateSnapshotSection const& section);

// The state should be from SectionPresetState().
ErrorCodeOr<void> EncodeSectionPreset(Writer& writer,
                                      StateSnapshot const& state,
                                      String type_id,
                                      bool write_experimental_params);

Optional<String> SectionPresetTypeIdOfData(Span<u8 const> data);

// Fails if the data is for a different type of section.
ErrorCodeOr<StateSnapshot> DecodeSectionPreset(Span<u8 const> data, String expected_type_id);

enum class SectionPresetNameError : u8 { Empty, TooLong, InvalidCharacters, AlreadyExists };

// 'name' should have no surrounding whitespace.
Optional<SectionPresetNameError> ValidateSectionPresetName(String name, Span<String const> existing_names);

// Sorted names of the presets in the folder. A folder that doesn't exist has no presets.
ErrorCodeOr<Span<String>> ListSectionPresets(String folder, Arena& arena);
