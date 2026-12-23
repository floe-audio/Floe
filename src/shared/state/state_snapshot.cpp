// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "state_snapshot.hpp"

void AppendDiffDescription(MemoryWriter& out,
                           StateSnapshot const& old_state,
                           StateSnapshot const& new_state) {
    if (old_state.ir_id != new_state.ir_id) {
        auto const old_lib =
            old_state.ir_id.HasValue()
                ? sample_lib::LookupLibraryIdString(old_state.ir_id.Value().library).ValueOr("?"_s)
                : "null"_s;
        auto const new_lib =
            new_state.ir_id.HasValue()
                ? sample_lib::LookupLibraryIdString(new_state.ir_id.Value().library).ValueOr("?"_s)
                : "null"_s;
        FormatAppend(out,
                     "IR changed, old: {}:{} vs new: {}:{}\n"_s,
                     old_lib,
                     old_state.ir_id.HasValue() ? old_state.ir_id.Value().ir_id.Items() : "null"_s,
                     new_lib,
                     new_state.ir_id.HasValue() ? new_state.ir_id.Value().ir_id.Items() : "null"_s);
    }

    for (auto layer_index : Range(k_num_layers)) {
        if (old_state.inst_ids[layer_index] != new_state.inst_ids[layer_index]) {
            FormatAppend(out,
                         "Layer {}: {} vs {}\n"_s,
                         layer_index,
                         PrintInstrumentId(old_state.inst_ids[layer_index]),
                         PrintInstrumentId(new_state.inst_ids[layer_index]));
        }
    }

    for (auto param_index : Range(k_num_parameters)) {
        if (old_state.param_values[param_index] != new_state.param_values[param_index]) {
            FormatAppend(out,
                         "Param {}: {} vs {}\n"_s,
                         k_param_descriptors[param_index].id_string,
                         old_state.param_values[param_index],
                         new_state.param_values[param_index]);
        }
    }

    if (old_state.fx_order != new_state.fx_order) out.Append("FX order changed\n"_s);
    if (old_state.fx_visible != new_state.fx_visible) out.Append("FX visibility changed\n"_s);

    for (auto cc : Range<usize>(1, 128)) {
        for (auto param_index : Range(k_num_parameters)) {
            if (old_state.extras.performance_controls.param_learned_ccs[param_index].Get(cc) !=
                new_state.extras.performance_controls.param_learned_ccs[param_index].Get(cc)) {
                FormatAppend(out,
                             "CC {}: Param {}: {} vs {}\n"_s,
                             cc,
                             k_param_descriptors[param_index].id_string,
                             old_state.extras.performance_controls.param_learned_ccs[param_index].Get(cc),
                             new_state.extras.performance_controls.param_learned_ccs[param_index].Get(cc));
            }
        }
    }

    if (old_state.metadata.author != new_state.metadata.author)
        FormatAppend(out,
                     "Author changed: {} vs {}\n"_s,
                     old_state.metadata.author,
                     new_state.metadata.author);

    if (old_state.metadata.description != new_state.metadata.description)
        FormatAppend(out,
                     "Description changed: {} vs {}\n"_s,
                     old_state.metadata.description,
                     new_state.metadata.description);

    if (old_state.metadata.tags != new_state.metadata.tags) {
        out.Append("Tags changed:\n"_s);
        for (auto const tag_index : Range(ToInt(TagType::Count)))
            if (old_state.metadata.tags.Get(tag_index))
                FormatAppend(out, "  - {}\n"_s, GetTagInfo((TagType)tag_index).name);
        for (auto const tag_index : Range(ToInt(TagType::Count)))
            if (new_state.metadata.tags.Get(tag_index))
                FormatAppend(out, "  + {}\n"_s, GetTagInfo((TagType)tag_index).name);
    }

    if (old_state.extras.instance_id != new_state.extras.instance_id)
        FormatAppend(out,
                     "instance ID changed: {} vs {}\n"_s,
                     old_state.extras.instance_id,
                     new_state.extras.instance_id);

    if (old_state.extras.display_name != new_state.extras.display_name)
        FormatAppend(out,
                     "display name changed: {} vs {}\n"_s,
                     old_state.extras.display_name,
                     new_state.extras.display_name);

    if (old_state.extras.display_category != new_state.extras.display_category)
        FormatAppend(out,
                     "display category changed: {} vs {}\n"_s,
                     old_state.extras.display_category,
                     new_state.extras.display_category);

    if (old_state.extras.preset_uuid != new_state.extras.preset_uuid)
        FormatAppend(out,
                     "preset uuid changed: {} vs {}\n"_s,
                     old_state.extras.preset_uuid,
                     new_state.extras.preset_uuid);

    if (old_state.extras.modified_from_preset != new_state.extras.modified_from_preset)
        FormatAppend(out,
                     "modified from preset changed: {} vs {}\n"_s,
                     old_state.extras.modified_from_preset,
                     new_state.extras.modified_from_preset);

    for (auto layer_index : Range(k_num_layers))
        if (old_state.velocity_curve_points[layer_index] != new_state.velocity_curve_points[layer_index])
            FormatAppend(out, "Velocity curve points changed for layer {}\n"_s, layer_index);

    for (auto layer_index : Range(k_num_layers))
        if (old_state.harmony_intervals[layer_index] != new_state.harmony_intervals[layer_index])
            FormatAppend(out, "Harmony intervals changed for layer {}\n"_s, layer_index);

    for (auto layer_index : Range(k_num_layers))
        if (old_state.arp_steps[layer_index] != new_state.arp_steps[layer_index])
            FormatAppend(out, "Arp steps changed for layer {}\n"_s, layer_index);

    for (auto layer_index : Range(k_num_layers))
        if (old_state.slice_arp_configs[layer_index] != new_state.slice_arp_configs[layer_index])
            FormatAppend(out, "Slice arp config changed for layer {}\n"_s, layer_index);

    for (auto macro_index : Range(k_num_macros))
        if (old_state.macro_names[macro_index] != new_state.macro_names[macro_index])
            FormatAppend(out,
                         "Macro {} name changed: {} vs {}\n"_s,
                         macro_index,
                         old_state.macro_names[macro_index],
                         new_state.macro_names[macro_index]);

    for (auto macro_index : Range(k_num_macros))
        if (old_state.macro_destinations[macro_index] != new_state.macro_destinations[macro_index])
            FormatAppend(out, "Macro {} destinations changed\n"_s, macro_index);

    if (old_state.extras.performance_controls.settings != new_state.extras.performance_controls.settings)
        out.Append("Performance settings changed\n"_s);
}

void SwapLayers(StateSnapshot& snapshot, u8 layer_a, u8 layer_b) {
    ASSERT(layer_a < k_num_layers);
    ASSERT(layer_b < k_num_layers);
    ASSERT(layer_a != layer_b);

    Swap(snapshot.inst_ids[layer_a], snapshot.inst_ids[layer_b]);
    Swap(snapshot.velocity_curve_points[layer_a], snapshot.velocity_curve_points[layer_b]);
    Swap(snapshot.harmony_intervals[layer_a], snapshot.harmony_intervals[layer_b]);
    Swap(snapshot.arp_steps[layer_a], snapshot.arp_steps[layer_b]);
    Swap(snapshot.slice_arp_configs[layer_a], snapshot.slice_arp_configs[layer_b]);

    for (auto const param_index : Range(k_num_layer_parameters)) {
        auto const layer_param = (LayerParamIndex)param_index;
        Swap(snapshot.LinearParam(ParamIndexFromLayerParamIndex(layer_a, layer_param)),
             snapshot.LinearParam(ParamIndexFromLayerParamIndex(layer_b, layer_param)));
    }

    for (auto& destination_list : snapshot.macro_destinations) {
        for (auto& destination : destination_list.items) {
            if (!destination.param_index) continue;
            auto const layer_param = LayerParamIndexAndLayerFor(*destination.param_index);
            if (!layer_param) continue;
            if (layer_param->layer_num == layer_a)
                destination.param_index = ParamIndexFromLayerParamIndex(layer_b, layer_param->param);
            else if (layer_param->layer_num == layer_b)
                destination.param_index = ParamIndexFromLayerParamIndex(layer_a, layer_param->param);
        }
    }
}

struct EqBandResolved {
    ParamIndex type, freq, reso, gain;
};

static EqBandResolved ResolveEqBand(ParameterModule scope, u8 band) {
    ASSERT(band < 3);
    if (auto const layer = LayerIndexFromModule(scope)) {
        constexpr LayerParamIndex k_lp[3][4] = {
            {LayerParamIndex::EqType1,
             LayerParamIndex::EqFreq1,
             LayerParamIndex::EqResonance1,
             LayerParamIndex::EqGain1},
            {LayerParamIndex::EqType2,
             LayerParamIndex::EqFreq2,
             LayerParamIndex::EqResonance2,
             LayerParamIndex::EqGain2},
            {LayerParamIndex::EqType3,
             LayerParamIndex::EqFreq3,
             LayerParamIndex::EqResonance3,
             LayerParamIndex::EqGain3},
        };
        return {
            ParamIndexFromLayerParamIndex(*layer, k_lp[band][0]),
            ParamIndexFromLayerParamIndex(*layer, k_lp[band][1]),
            ParamIndexFromLayerParamIndex(*layer, k_lp[band][2]),
            ParamIndexFromLayerParamIndex(*layer, k_lp[band][3]),
        };
    }
    ASSERT(scope == ParameterModule::Effect);
    constexpr ParamIndex k_pi[3][4] = {
        {ParamIndex::EqType1, ParamIndex::EqFreq1, ParamIndex::EqResonance1, ParamIndex::EqGain1},
        {ParamIndex::EqType2, ParamIndex::EqFreq2, ParamIndex::EqResonance2, ParamIndex::EqGain2},
        {ParamIndex::EqType3, ParamIndex::EqFreq3, ParamIndex::EqResonance3, ParamIndex::EqGain3},
    };
    return {k_pi[band][0], k_pi[band][1], k_pi[band][2], k_pi[band][3]};
}

void ForEachSectionParam(StateSnapshotSection const& source_section,
                         StateSnapshotSection const& target_section,
                         FunctionRef<void(ParamIndex source, ParamIndex target)> function) {
    if (source_section.tag != target_section.tag) return;

    auto const for_each_in_layer = [&](u8 src_layer, u8 dst_layer) {
        ASSERT(src_layer < k_num_layers && dst_layer < k_num_layers);
        for (auto const param_index : Range(k_num_layer_parameters)) {
            auto const layer_param = (LayerParamIndex)param_index;
            function(ParamIndexFromLayerParamIndex(src_layer, layer_param),
                     ParamIndexFromLayerParamIndex(dst_layer, layer_param));
        }
    };

    auto const for_each_macro = [&](u8 src_macro, u8 dst_macro) {
        ASSERT(src_macro < k_num_macros && dst_macro < k_num_macros);
        function(ParamIndexFromMacroIndex(src_macro), ParamIndexFromMacroIndex(dst_macro));
    };

    switch (source_section.tag) {
        case StateSnapshotSectionKind::MacroDestination:
        case StateSnapshotSectionKind::Instrument:
        case StateSnapshotSectionKind::VelocityCurve: break;
        case StateSnapshotSectionKind::Param: {
            function(source_section.Get<ParamSection>().param, target_section.Get<ParamSection>().param);
            break;
        }
        case StateSnapshotSectionKind::Macro: {
            for_each_macro(source_section.Get<MacroSection>().macro_index,
                           target_section.Get<MacroSection>().macro_index);
            break;
        }
        case StateSnapshotSectionKind::AllMacros: {
            for (auto const macro_index : Range<u8>(k_num_macros))
                for_each_macro(macro_index, macro_index);
            break;
        }
        case StateSnapshotSectionKind::Envelope: {
            auto const src = source_section.Get<EnvelopeSection>();
            auto const dst = target_section.Get<EnvelopeSection>();
            ASSERT(src.layer_index < k_num_layers && dst.layer_index < k_num_layers);
            if (src.kind != dst.kind) break;

            auto const params = ({
                Array<LayerParamIndex, 4> p {};
                switch (src.kind) {
                    case EnvelopeSection::Kind::Volume:
                        p = {LayerParamIndex::VolumeAttack,
                             LayerParamIndex::VolumeDecay,
                             LayerParamIndex::VolumeSustain,
                             LayerParamIndex::VolumeRelease};
                        break;
                    case EnvelopeSection::Kind::Filter:
                        p = {LayerParamIndex::FilterAttack,
                             LayerParamIndex::FilterDecay,
                             LayerParamIndex::FilterSustain,
                             LayerParamIndex::FilterRelease};
                        break;
                }
                p;
            });
            for (auto const layer_param : params)
                function(ParamIndexFromLayerParamIndex(src.layer_index, layer_param),
                         ParamIndexFromLayerParamIndex(dst.layer_index, layer_param));
            break;
        }
        case StateSnapshotSectionKind::Layer: {
            for_each_in_layer(source_section.Get<LayerSection>().layer_index,
                              target_section.Get<LayerSection>().layer_index);
            break;
        }
        case StateSnapshotSectionKind::AllLayers: {
            for (auto const layer_index : Range<u8>(k_num_layers))
                for_each_in_layer(layer_index, layer_index);
            break;
        }
        case StateSnapshotSectionKind::ModuleTab: {
            auto const src = source_section.Get<ModuleTabSection>();
            auto const dst = target_section.Get<ModuleTabSection>();
            if (src.subtab != dst.subtab) break;

            auto const src_layer = LayerIndexFromModule(src.scope);
            auto const dst_layer = LayerIndexFromModule(dst.scope);
            if (src.scope != dst.scope && !(src_layer && dst_layer)) break;

            for (auto const& desc : k_param_descriptors) {
                if (desc.module_parts[0] != src.scope || desc.module_parts[1] != src.subtab) continue;
                auto dst_param = desc.index;
                if (src_layer && dst_layer && *src_layer != *dst_layer) {
                    auto const info = LayerParamIndexAndLayerFor(desc.index);
                    if (!info) continue;
                    dst_param = ParamIndexFromLayerParamIndex(*dst_layer, info->param);
                }
                function(desc.index, dst_param);
            }
            break;
        }
        case StateSnapshotSectionKind::EqBand: {
            auto const src_section = source_section.Get<EqBandSection>();
            auto const dst_section = target_section.Get<EqBandSection>();
            auto const src = ResolveEqBand(src_section.scope, src_section.band);
            auto const dst = ResolveEqBand(dst_section.scope, dst_section.band);
            function(src.type, dst.type);
            function(src.freq, dst.freq);
            function(src.reso, dst.reso);
            function(src.gain, dst.gain);
            break;
        }
        case StateSnapshotSectionKind::Effect: {
            auto const type = source_section.Get<EffectSection>().type;
            if (type != target_section.Get<EffectSection>().type) break;
            auto const module = EffectTypeToParameterModule(type);
            for (auto const& desc : k_param_descriptors)
                if (desc.module_parts[0] == ParameterModule::Effect && desc.module_parts[1] == module)
                    function(desc.index, desc.index);
            break;
        }
        case StateSnapshotSectionKind::FxRack: {
            for (auto const& desc : k_param_descriptors)
                if (desc.module_parts[0] == ParameterModule::Effect) function(desc.index, desc.index);
            break;
        }
    }
}

void CopySection(StateSnapshot& target,
                 StateSnapshot const& source,
                 StateSnapshotSection const& source_section,
                 StateSnapshotSection const& target_section) {
    if (source_section.tag != target_section.tag) return;

    ForEachSectionParam(source_section, target_section, [&](ParamIndex src, ParamIndex dst) {
        target.LinearParam(dst) = source.LinearParam(src);
    });

    auto const copy_arp = [&](u8 src, u8 dst) {
        target.arp_steps[dst] = source.arp_steps[src];
        target.slice_arp_configs[dst] = source.slice_arp_configs[src];
    };
    auto const copy_velocity_curve = [&](u8 src, u8 dst) {
        target.velocity_curve_points[dst] = source.velocity_curve_points[src];
    };
    auto const copy_harmony = [&](u8 src, u8 dst) {
        target.harmony_intervals[dst] = source.harmony_intervals[src];
    };
    auto const copy_layer = [&](u8 src, u8 dst) {
        copy_arp(src, dst);
        copy_velocity_curve(src, dst);
        copy_harmony(src, dst);
        target.inst_ids[dst] = source.inst_ids[src];
    };
    auto const copy_macro = [&](u8 src, u8 dst) {
        target.macro_names[dst] = source.macro_names[src];
        target.macro_destinations[dst] = source.macro_destinations[src];
    };

    switch (source_section.tag) {
        case StateSnapshotSectionKind::Param:
        case StateSnapshotSectionKind::Envelope:
        case StateSnapshotSectionKind::EqBand: break;
        case StateSnapshotSectionKind::Macro: {
            copy_macro(source_section.Get<MacroSection>().macro_index,
                       target_section.Get<MacroSection>().macro_index);
            break;
        }
        case StateSnapshotSectionKind::AllMacros: {
            for (auto const macro_index : Range<u8>(k_num_macros))
                copy_macro(macro_index, macro_index);
            break;
        }
        case StateSnapshotSectionKind::MacroDestination: {
            auto const src = source_section.Get<MacroDestinationSection>();
            auto const dst = target_section.Get<MacroDestinationSection>();
            target.macro_destinations[dst.macro_index].items[dst.destination_index].value =
                source.macro_destinations[src.macro_index].items[src.destination_index].value;
            break;
        }
        case StateSnapshotSectionKind::Instrument: {
            target.inst_ids[target_section.Get<InstrumentSection>().layer_index] =
                source.inst_ids[source_section.Get<InstrumentSection>().layer_index];
            break;
        }
        case StateSnapshotSectionKind::VelocityCurve: {
            copy_velocity_curve(source_section.Get<VelocityCurveSection>().layer_index,
                                target_section.Get<VelocityCurveSection>().layer_index);
            break;
        }
        case StateSnapshotSectionKind::Layer: {
            copy_layer(source_section.Get<LayerSection>().layer_index,
                       target_section.Get<LayerSection>().layer_index);
            break;
        }
        case StateSnapshotSectionKind::AllLayers: {
            for (auto const layer_index : Range<u8>(k_num_layers))
                copy_layer(layer_index, layer_index);
            break;
        }
        case StateSnapshotSectionKind::ModuleTab: {
            auto const src = source_section.Get<ModuleTabSection>();
            auto const dst = target_section.Get<ModuleTabSection>();
            if (src.subtab != dst.subtab) break;

            auto const src_layer = LayerIndexFromModule(src.scope);
            auto const dst_layer = LayerIndexFromModule(dst.scope);
            if (!src_layer || !dst_layer) break;

            switch (src.subtab) {
                case ParameterModule::Arp: copy_arp(*src_layer, *dst_layer); break;
                case ParameterModule::Config: copy_velocity_curve(*src_layer, *dst_layer); break;
                case ParameterModule::Playback: copy_harmony(*src_layer, *dst_layer); break;
                default: break;
            }
            break;
        }
        case StateSnapshotSectionKind::Effect: {
            auto const type = source_section.Get<EffectSection>().type;
            if (type != target_section.Get<EffectSection>().type) break;
            target.fx_visible.SetToValue(ToInt(type), source.fx_visible.Get(ToInt(type)));
            if (type == EffectType::ConvolutionReverb) target.ir_id = source.ir_id;
            break;
        }
        case StateSnapshotSectionKind::FxRack: {
            target.fx_visible = source.fx_visible;
            target.fx_order = source.fx_order;
            target.ir_id = source.ir_id;
            break;
        }
    }
}

StateSnapshot const& DefaultStateSnapshot() {
    static StateSnapshot const state = ({
        StateSnapshot s {};
        for (auto const i : Range(k_num_parameters))
            s.param_values[i] = k_param_descriptors[i].default_linear_value;
        for (auto& velo : s.velocity_curve_points)
            velo = k_default_velocity_curve_points;
        s.macro_names = DefaultMacroNames();
        for (auto const i : Range<u8>(s.fx_order.size))
            s.fx_order[i] = (EffectType)i;
        s.extras.display_name = "Blank Preset";
        s.extras.display_category = {};
        s;
    });
    return state;
}
