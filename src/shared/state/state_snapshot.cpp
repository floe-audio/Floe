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
