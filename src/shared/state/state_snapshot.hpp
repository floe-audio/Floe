// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/descriptors/effect_descriptors.hpp"
#include "shared/descriptors/param_descriptors.hpp"
#include "shared/sample_library/tags.hpp"
#include "shared/state/macros.hpp"

#include "arp_step.hpp"
#include "curve_map.hpp"
#include "instrument.hpp"

struct StateMetadata {
    bool operator==(StateMetadata const& other) const = default;
    bool operator!=(StateMetadata const& other) const = default;
    TagsBitset tags {};
    BoundedString<k_max_preset_author_size> author {};
    BoundedString<k_max_preset_description_size> description {};
};

struct StateMetadataRef {
    TagsBitset tags {};
    String author {};
    String description {};
};

// Settings + MIDI CC mappings describing how a DAW instance performs: reset/keyswitch/seed behaviour and
// which CCs control which parameters. Captured together in a named perf_profile::Profile.
struct PerformanceControls {
    struct Settings {
        bool operator==(Settings const&) const = default;
        bool operator!=(Settings const&) const = default;

        // Bit-fields keep the struct small enough for a lock-free Atomic<PerformanceControls::Settings>.
        bool reset_on_transport : 1 {true};
        bool mpe_enabled : 1 {false}; // Interpret incoming MIDI as MPE (per-note bend, press and slide)
        u16 mpe_smoothing_ms {30}; // 0-500, slew time for per-note press/slide
        Optional<u7> reset_keyswitch {}; // MIDI note that triggers a reset, or nullopt for disabled
        u8 seed {0}; // 0-99, determines what the master PRNG resets to
    };

    bool operator==(PerformanceControls const&) const = default;
    bool operator!=(PerformanceControls const&) const = default;

    Settings settings {};
    Array<Bitset<128>, k_num_parameters> param_learned_ccs {};
};

// Fields that aren't part of the audible patch. Typically excluded from state equality checks.
struct StateExtras {
    bool operator==(StateExtras const& other) const = default;
    bool operator!=(StateExtras const& other) const = default;

    BoundedString<k_max_instance_id_size> instance_id {};
    PerformanceControls performance_controls {};

    // For DAW state only. Preset files always get their name from the filename.
    BoundedString<k_max_preset_name_size> display_name {};
    BoundedString<k_max_preset_name_size> display_category {};

    // Stable identifier of the preset this state was loaded from - if any. UUID embedded in the preset
    // file when present; otherwise a content-derived fallback. Lets us identify the source preset and
    // track whether state has been modified since loading.
    u64 preset_uuid {}; // 0 == none. Filled automatically when decoding a preset.
    bool modified_from_preset {};
};

// Everything that makes a state what it is. Comparing 2 of these answers "is this the same preset?".
struct StatePatch {
    f32& LinearParam(ParamIndex index) { return param_values[ToInt(index)]; }
    f32 LinearParam(ParamIndex index) const { return param_values[ToInt(index)]; }

    bool operator==(StatePatch const& other) const = default;
    bool operator!=(StatePatch const& other) const = default;

    Optional<sample_lib::IrId> ir_id {};
    InitialisedArray<InstrumentId, k_num_layers> inst_ids {InstrumentType::None};
    Array<f32, k_num_parameters> param_values {};
    Array<EffectType, k_num_effect_types> fx_order {};
    Bitset<k_num_effect_types> fx_visible {};
    StateMetadata metadata {};
    Array<CurveMap::Points, k_num_layers> velocity_curve_points {};
    Array<HarmonyIntervalsBitset, k_num_layers> harmony_intervals {};
    Array<Array<ArpStep, k_arp_max_steps>, k_num_layers> arp_steps {};
    Array<SliceArpConfig, k_num_layers> slice_arp_configs {};
    MacroNames macro_names {};
    MacroDestinations macro_destinations {};
};

struct StateSnapshot : StatePatch {
    bool operator==(StateSnapshot const& other) const = default;
    bool operator!=(StateSnapshot const& other) const = default;

    StatePatch const& Patch() const { return *this; }

    StateExtras extras {};
};

enum class StateSource : u8 {
    PresetFile,
    Daw,
    InMemorySource, // Such as from an undo system.
    GeneratedVariation, // A new snapshot generated programmatically.
};

[[maybe_unused]] static auto PrintInstrumentId(InstrumentId id) {
    BoundedString<100> result;
    switch (id.tag) {
        case InstrumentType::None: WriteAdvance(result, "None"_s); break;
        case InstrumentType::WaveformSynth:
            FormatAdvanceTruncating(result, "WaveformSynth: {}"_s, id.Get<WaveformType>());
            break;
        case InstrumentType::Sampler: {
            auto const& inst = id.Get<sample_lib::InstrumentId>();
            auto const lib_name = sample_lib::LookupLibraryIdString(inst.library).ValueOr("?"_s);
            FormatAdvanceTruncating(result, "Sampler: {}/{}"_s, lib_name, inst.inst_id);
            break;
        }
    }
    return result;
}

void AppendDiffDescription(MemoryWriter& out, StateSnapshot const& old_state, StateSnapshot const& new_state);

// Trades everything belonging to the 2 layers: instrument, parameters, velocity curve, harmony, arp steps
// and slice arp config. Macro destinations are remapped so the layers keep sounding the same. Fields that
// belong to the slot rather than the layer - such as learned MIDI CCs - stay where they are.
void SwapLayers(StateSnapshot& snapshot, u8 layer_a, u8 layer_b);

struct MacroSection {
    bool operator==(MacroSection const&) const = default;
    u8 macro_index;
};

struct MacroDestinationSection {
    bool operator==(MacroDestinationSection const&) const = default;
    u8 macro_index;
    u8 destination_index;
};

struct InstrumentSection {
    bool operator==(InstrumentSection const&) const = default;
    u8 layer_index;
};

struct ParamSection {
    bool operator==(ParamSection const&) const = default;
    ParamIndex param;
};

struct VelocityCurveSection {
    bool operator==(VelocityCurveSection const&) const = default;
    u8 layer_index;
};

struct EnvelopeSection {
    enum class Kind : u8 { Volume, Filter };
    bool operator==(EnvelopeSection const&) const = default;
    u8 layer_index;
    Kind kind;
};

struct LayerSection {
    bool operator==(LayerSection const&) const = default;
    u8 layer_index;
};

struct ModuleTabSection {
    bool operator==(ModuleTabSection const&) const = default;
    ParameterModule scope;
    ParameterModule subtab;
};

struct EqBandSection {
    bool operator==(EqBandSection const&) const = default;
    ParameterModule scope;
    u8 band;
};

struct EffectSection {
    bool operator==(EffectSection const&) const = default;
    EffectType type;
};

struct FxRackSection {
    bool operator==(FxRackSection const&) const = default;
};

struct AllLayersSection {
    bool operator==(AllLayersSection const&) const = default;
};

struct AllMacrosSection {
    bool operator==(AllMacrosSection const&) const = default;
};

enum class StateSnapshotSectionKind : u8 {
    Param,
    Macro,
    MacroDestination,
    Instrument,
    VelocityCurve,
    Envelope,
    Layer,
    ModuleTab,
    EqBand,
    Effect,
    FxRack,
    AllLayers,
    AllMacros,
};

using StateSnapshotSection =
    TaggedUnion<StateSnapshotSectionKind,
                TypeAndTag<ParamSection, StateSnapshotSectionKind::Param>,
                TypeAndTag<MacroSection, StateSnapshotSectionKind::Macro>,
                TypeAndTag<MacroDestinationSection, StateSnapshotSectionKind::MacroDestination>,
                TypeAndTag<InstrumentSection, StateSnapshotSectionKind::Instrument>,
                TypeAndTag<VelocityCurveSection, StateSnapshotSectionKind::VelocityCurve>,
                TypeAndTag<EnvelopeSection, StateSnapshotSectionKind::Envelope>,
                TypeAndTag<LayerSection, StateSnapshotSectionKind::Layer>,
                TypeAndTag<ModuleTabSection, StateSnapshotSectionKind::ModuleTab>,
                TypeAndTag<EqBandSection, StateSnapshotSectionKind::EqBand>,
                TypeAndTag<EffectSection, StateSnapshotSectionKind::Effect>,
                TypeAndTag<FxRackSection, StateSnapshotSectionKind::FxRack>,
                TypeAndTag<AllLayersSection, StateSnapshotSectionKind::AllLayers>,
                TypeAndTag<AllMacrosSection, StateSnapshotSectionKind::AllMacros>>;

struct ApplySectionOptions {
    // Leave the target's enablement alone: an effect's On parameter and whether it's in the rack.
    bool preserve_enablement;
    String undo_name = "Apply section"_s;
};

// Calls the function with every parameter in the source section, paired with its equivalent in the target
// section. Does nothing if the sections aren't compatible.
void ForEachSectionParam(StateSnapshotSection const& source_section,
                         StateSnapshotSection const& target_section,
                         FunctionRef<void(ParamIndex source, ParamIndex target)> function);

// Copies everything belonging to the section, leaving the rest of the target alone. Does nothing if the
// sections aren't compatible.
void CopySection(StateSnapshot& target,
                 StateSnapshot const& source,
                 StateSnapshotSection const& source_section,
                 StateSnapshotSection const& target_section);

StateSnapshot const& DefaultStateSnapshot();
