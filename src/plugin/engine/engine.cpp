// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "engine.hpp"

#include <clap/ext/params.h>

#include "base/foundation/foundation.hpp"
#include "base/os/filesystem.hpp"
#include "base/testing/test_framework.hpp"

#include "shared/app/common_errors.hpp"
#include "shared/app/preferences.hpp"
#include "shared/descriptors/constants.hpp"
#include "shared/descriptors/param_descriptors.hpp"
#include "shared/descriptors/preference_descriptors.hpp"
#include "shared/sample_library/attribution_requirements.hpp"
#include "shared/sample_library/sample_library.hpp"
#include "shared/state/instrument.hpp"
#include "shared/state/state_coding.hpp"
#include "shared/state/state_snapshot.hpp"

#include "clap/ext/timer-support.h"
#include "clap_interface/plugin.hpp"
#include "dsp/arpeggiator.hpp"
#include "dsp/eq_bands.hpp"
#include "engine/default_preset.hpp"
#include "engine/favourite_items.hpp"
#include "engine/loop_modes.hpp"
#include "processor/layer_processor.hpp"
#include "servers/sample_library_server.hpp"
#include "shared_engine_systems.hpp"

static void NotifyListener(Engine& engine) {
    if (engine.listener) engine.listener->OnEngineChange();
}

String PinnedPresetFolderName(Engine const& engine) {
    String folder_name {};
    if (auto const& preset_path = engine.pinned_snapshot.preset_path; preset_path.size) {
        if (auto const dir = path::Directory(preset_path)) folder_name = path::Filename(*dir);
    } else {
        if (auto const& cat = engine.pinned_snapshot.state.extras.display_category; cat.size)
            folder_name = cat;
    }
    return StripNumberedPrefix(folder_name);
}

Optional<sample_lib::LibraryId> LibraryForOverallBackground(Engine const& engine) {
    ASSERT(g_is_logical_main_thread);

    Array<Optional<sample_lib::LibraryId>, k_num_layers> lib_ids {};
    for (auto [layer_index, l] : Enumerate<u32>(engine.processor.layer_processors))
        lib_ids[layer_index] = engine.processor.layer_processors[layer_index].LibId();

    Optional<sample_lib::LibraryId> first_lib_id {};
    for (auto const& lib_id : lib_ids) {
        if (!lib_id) continue;
        if (!first_lib_id) {
            first_lib_id = *lib_id;
            break;
        }
    }

    if (!first_lib_id) return k_default_background_lib_id;

    for (auto const& lib_id : lib_ids) {
        if (!lib_id) continue;
        if (*lib_id != *first_lib_id) return k_default_background_lib_id;
    }

    return *first_lib_id;
}

static void UpdateAttributionText(Engine& engine, Arena& scratch_arena) {
    ASSERT(g_is_logical_main_thread);

    BoundedArray<sample_lib::Instrument const*, k_num_layers> insts {};
    for (auto& l : engine.processor.layer_processors)
        if (auto opt_i =
                l.instrument.TryGet<sample_lib_server::ResourcePointer<sample_lib::LoadedInstrument>>())
            Append(insts, &(*opt_i)->instrument);

    sample_lib::ImpulseResponse const* ir = nullptr;
    sample_lib_server::ResourcePointer<sample_lib::Library> ir_lib {};
    DEFER { ir_lib.Release(); }; // IMPORTANT: release before we return
    if (engine.processor.main_params.BoolValue(ParamIndex::ConvolutionReverbOn)) {
        if (auto const ir_id = engine.processor.convo.ir_id) {
            ir_lib =
                sample_lib_server::FindLibraryRetained(engine.shared_engine_systems.sample_library_server,
                                                       ir_id->library);
            if (ir_lib) {
                if (auto const found_ir = ir_lib->irs_by_id.Find(ir_id->ir_id)) ir = *found_ir;
            }
        }
    }

    UpdateAttributionText(engine.attribution_requirements, scratch_arena, insts, ir);
}

static void FillStateExtrasFromPath(StateSnapshot& state, String preset_path) {
    AssignTruncating(state.extras.display_name, path::FilenameWithoutExtension(preset_path));
    AssignTruncating(state.extras.display_category, path::Filename(path::Directory(preset_path).ValueOr({})));
}

static void SetPinnedSnapshot(Engine& engine, StateSnapshot const& state, String preset_path) {
    if (preset_path.size) {
        ASSERT(IsValidUtf8(preset_path));
        ASSERT(path::IsAbsolute(preset_path));
    }
    engine.pinned_snapshot.state = state;
    engine.pinned_snapshot.preset_path = OwnedString::Clone(preset_path);
    engine.pinned_snapshot.preset_path_needs_lookup = preset_path.size == 0;
    ASSERT(engine.pinned_snapshot.state.extras.display_name.size);
}

static void AfterStateChanged(Engine& engine) {
    NotifyListener(engine);
    engine.host.request_callback(&engine.host);
    engine.pending_state_change.Clear();
    engine.loading_default_preset = false;
}

// Use an empty pointer to clear the IR.
static void SetConvolutionIr(Engine& engine, sample_lib_server::ResourcePointer<sample_lib::LoadedIr> ir) {
    ASSERT(g_is_logical_main_thread);
    ir.Retain();
    engine.loaded_ir.Release();
    engine.loaded_ir = ir;
    SetConvolutionIrAudioData(engine.processor,
                              ir ? ir->audio_data : nullptr,
                              ir ? ir->ir.audio_props : sample_lib::ImpulseResponse::AudioProperties {});
}

void LoadState(Engine& engine, StateSnapshot const& state, LoadStateOptions const& opts) {
    auto const preset_path = opts.preset_path;
    auto const source = opts.source;
    auto const update_pinned_snapshot = opts.update_pinned_snapshot;
    ZoneScoped;
    ASSERT(g_is_logical_main_thread);

    ++engine.state_generation;
    engine.loading_default_preset = false;
    DiscardPending(engine.preset_file_load);

    if (source == StateSource::Daw && state.extras.instance_id.size)
        SetInstanceId(engine.autosave_state, state.extras.instance_id);

    auto const async = ({
        bool a = false;
        for (auto const& i : state.inst_ids) {
            if (i.tag == InstrumentType::Sampler) {
                a = true;
                break;
            }
        }
        if (state.ir_id) a = true;
        a;
    });

    if (!async) {
        for (auto [layer_index, i] : Enumerate<u32>(state.inst_ids)) {
            engine.processor.layer_processors[layer_index].instrument_id = i;
            auto const set_inst_opts = SetInstrumentOptions {
                .wipe_arp_slice_config = opts.source == StateSource::GeneratedVariation,
            };
            switch (i.tag) {
                case InstrumentType::None:
                    SetInstrument(engine.processor, layer_index, InstrumentType::None, set_inst_opts);
                    break;
                case InstrumentType::WaveformSynth:
                    SetInstrument(engine.processor,
                                  layer_index,
                                  i.GetFromTag<InstrumentType::WaveformSynth>(),
                                  set_inst_opts);
                    break;
                case InstrumentType::Sampler: PanicIfReached(); break;
            }
        }

        ASSERT(!state.ir_id.HasValue());
        engine.processor.convo.ir_id = k_nullopt;
        SetConvolutionIr(engine, {});

        engine.state_metadata = state.metadata;
        engine.macro_names = state.macro_names;
        engine.fx_visible = state.fx_visible;
        ApplyState(engine.processor, state, source);
        if (update_pinned_snapshot) SetPinnedSnapshot(engine, state, preset_path);

        MarkNeedsAttributionTextUpdate(engine.attribution_requirements);
        AfterStateChanged(engine);
    } else {
        engine.pending_state_change.Emplace();
        auto& pending = *engine.pending_state_change;
        pending.snapshot = state;
        pending.preset_path = OwnedString::Clone(preset_path);
        pending.source = source;
        pending.update_pinned_snapshot_on_complete = update_pinned_snapshot;

        for (auto [layer_index, i] : Enumerate<u32>(state.inst_ids)) {
            engine.processor.layer_processors[layer_index].instrument_id = i;

            if (i.tag != InstrumentType::Sampler) continue;

            auto const async_id =
                sample_lib_server::SendAsyncLoadRequest(engine.shared_engine_systems.sample_library_server,
                                                        engine.sample_lib_server_async_channel,
                                                        sample_lib_server::LoadRequestInstrumentIdWithLayer {
                                                            .id = i.Get<sample_lib::InstrumentId>(),
                                                            .layer_index = layer_index,
                                                        });
            Append(pending.requests, async_id);
        }

        engine.processor.convo.ir_id = state.ir_id;
        if (state.ir_id) {
            auto const async_id =
                sample_lib_server::SendAsyncLoadRequest(engine.shared_engine_systems.sample_library_server,
                                                        engine.sample_lib_server_async_channel,
                                                        *state.ir_id);
            Append(pending.requests, async_id);
        }
    }
}

static Instrument InstrumentFromPendingState(Engine::PendingStateChange const& pending_state_change,
                                             u32 layer_index) {
    auto const inst_id = pending_state_change.snapshot.inst_ids[layer_index];

    Instrument instrument = InstrumentType::None;
    switch (inst_id.tag) {
        case InstrumentType::None: break;
        case InstrumentType::WaveformSynth: {
            instrument = inst_id.GetFromTag<InstrumentType::WaveformSynth>();
            break;
        }
        case InstrumentType::Sampler: {
            for (auto const& r : pending_state_change.retained_results) {
                auto const loaded_inst =
                    r.TryExtract<sample_lib_server::ResourcePointer<sample_lib::LoadedInstrument>>();

                if (loaded_inst && inst_id.GetFromTag<InstrumentType::Sampler>() == **loaded_inst)
                    instrument = *loaded_inst;
            }
            break;
        }
    }
    return instrument;
}

static sample_lib_server::ResourcePointer<sample_lib::LoadedIr>
IrFromPendingState(Engine::PendingStateChange const& pending_state_change) {
    auto const ir_id = pending_state_change.snapshot.ir_id;
    if (!ir_id) return {};
    for (auto const& r : pending_state_change.retained_results) {
        auto const loaded_ir = r.TryExtract<sample_lib_server::ResourcePointer<sample_lib::LoadedIr>>();
        if (loaded_ir && *ir_id == **loaded_ir) return *loaded_ir;
    }
    return {};
}

// Setting an instrument ends the layer's voices, and setting an IR restarts the reverb. When a library is
// read again we get new objects for everything in it, but most are usually the same as what we already have.
static bool IsAlreadyInUse(LayerProcessor const& layer, sample_lib::LoadedInstrument const& inst) {
    auto const current =
        layer.instrument.TryGet<sample_lib_server::ResourcePointer<sample_lib::LoadedInstrument>>();
    return current && sample_lib::IsEquivalent(**current, inst);
}

static bool IsAlreadyInUse(Engine const& engine, sample_lib::LoadedIr const& ir) {
    return engine.loaded_ir && sample_lib::IsEquivalent(*engine.loaded_ir, ir);
}

static void CompletePendingStateLoad(Engine& engine) {
    ZoneScoped;
    ASSERT(g_is_logical_main_thread);

    auto& pending_state_change = *engine.pending_state_change;

    for (auto const layer_index : Range(k_num_layers)) {
        auto const& layer = engine.processor.layer_processors[layer_index];
        auto instrument = InstrumentFromPendingState(pending_state_change, layer_index);
        if (auto const loaded_inst =
                instrument.TryGet<sample_lib_server::ResourcePointer<sample_lib::LoadedInstrument>>();
            loaded_inst && IsAlreadyInUse(layer, **loaded_inst))
            instrument = layer.instrument;
        SetInstrument(
            engine.processor,
            layer_index,
            instrument,
            {.wipe_arp_slice_config = pending_state_change.source == StateSource::GeneratedVariation});
    }
    if (auto const ir = IrFromPendingState(pending_state_change); !ir || !IsAlreadyInUse(engine, *ir))
        SetConvolutionIr(engine, ir);
    engine.state_metadata = pending_state_change.snapshot.metadata;
    engine.macro_names = pending_state_change.snapshot.macro_names;
    engine.fx_visible = pending_state_change.snapshot.fx_visible;

    // IMPORTANT: we clear the pending state before applying the new state because some hosts, such as Bitwig,
    // will call our param get_value during the call to rescan that we make, and we want our get_value to
    // correctly use the new values.
    auto const source = pending_state_change.source;
    if (pending_state_change.update_pinned_snapshot_on_complete) {
        SetPinnedSnapshot(engine, pending_state_change.snapshot, pending_state_change.preset_path);
        engine.pending_state_change.Clear();
        ApplyState(engine.processor, engine.pinned_snapshot.state, source);
    } else {
        auto const snapshot = pending_state_change.snapshot;
        engine.pending_state_change.Clear();
        ApplyState(engine.processor, snapshot, source);
    }
    AfterStateChanged(engine);
}

static sample_lib_server::RequestId
RequestInstrument(Engine& engine, u32 layer_index, sample_lib::InstrumentId const& inst_id) {
    return SendAsyncLoadRequest(engine.shared_engine_systems.sample_library_server,
                                engine.sample_lib_server_async_channel,
                                sample_lib_server::LoadRequestInstrumentIdWithLayer {
                                    .id = inst_id,
                                    .layer_index = layer_index,
                                });
}

static void RequestConvolutionIr(Engine& engine, sample_lib::IrId const& ir_id) {
    SendAsyncLoadRequest(engine.shared_engine_systems.sample_library_server,
                         engine.sample_lib_server_async_channel,
                         ir_id);
}

// Requests new versions of whatever we're using from the library. This isn't an edit that the user made, so
// it isn't an undoable step.
static void SampleLibraryChanged(Engine& engine, sample_lib::LibraryId library_id) {
    ZoneScoped;
    ASSERT(g_is_logical_main_thread);

    auto const current_ir_id = engine.processor.convo.ir_id;
    if (current_ir_id.HasValue()) {
        if (current_ir_id->library == library_id) RequestConvolutionIr(engine, *current_ir_id);
    }

    for (auto [layer_index, l] : Enumerate<u32>(engine.processor.layer_processors)) {
        if (auto const i = l.instrument_id.TryGet<sample_lib::InstrumentId>()) {
            if (i->library != library_id) continue;
            auto const request_id = RequestInstrument(engine, layer_index, *i);
            auto const is_empty = l.instrument.tag == InstrumentType::None;
            engine.late_instrument_requests[layer_index] =
                is_empty ? Optional<sample_lib_server::RequestId> {request_id} : k_nullopt;
        }
    }
}

static void SampleLibraryResourceLoaded(Engine& engine, sample_lib_server::LoadResult result) {
    ZoneScoped;
    ASSERT(g_is_logical_main_thread);

    enum class Source : u8 { OneOff, PartOfPendingStateChange, LastInPendingStateChange, Count };

    auto const source = ({
        Source s {Source::OneOff};
        if (engine.pending_state_change) {
            auto& requests = engine.pending_state_change->requests;
            if (auto const opt_index = FindIf(requests, [&](sample_lib_server::RequestId const& id) {
                    return id == result.id;
                })) {
                s = Source::PartOfPendingStateChange;
                Remove(requests, *opt_index);
                if (requests.size == 0) s = Source::LastInPendingStateChange;
            }
        }
        s;
    });

    switch (source) {
        case Source::OneOff: {
            if (result.result.tag != sample_lib_server::LoadResult::ResultType::Success) break;

            auto const resource = result.result.Get<sample_lib_server::Resource>();
            switch (resource.tag) {
                case sample_lib_server::LoadRequestType::Instrument: {
                    auto const loaded_inst =
                        resource.Get<sample_lib_server::ResourcePointer<sample_lib::LoadedInstrument>>();

                    for (auto [layer_index, l] : Enumerate<u32>(engine.processor.layer_processors)) {
                        if (auto const i = l.instrument_id.TryGet<sample_lib::InstrumentId>()) {
                            if (*i == *loaded_inst && !IsAlreadyInUse(l, *loaded_inst)) {
                                // The slices that came with the state were made for this instrument.
                                auto const is_late = Contains(engine.late_instrument_requests, result.id);
                                SetInstrument(engine.processor,
                                              layer_index,
                                              loaded_inst,
                                              {.wipe_arp_slice_config = !is_late});
                            }
                        }
                    }
                    break;
                }
                case sample_lib_server::LoadRequestType::Ir: {
                    auto const loaded_ir =
                        resource.Get<sample_lib_server::ResourcePointer<sample_lib::LoadedIr>>();

                    auto const current_ir_id = engine.processor.convo.ir_id;
                    if (current_ir_id.HasValue()) {
                        if (*current_ir_id == *loaded_ir && !IsAlreadyInUse(engine, *loaded_ir))
                            SetConvolutionIr(engine, loaded_ir);
                    }
                    break;
                }
            }
            break;
        }
        case Source::PartOfPendingStateChange: {
            result.Retain();
            Append(engine.pending_state_change->retained_results, result);
            break;
        }
        case Source::LastInPendingStateChange: {
            result.Retain();
            Append(engine.pending_state_change->retained_results, result);
            CompletePendingStateLoad(engine);
            break;
        }
        case Source::Count: PanicIfReached(); break;
    }

    NotifyListener(engine);
    engine.host.request_callback(&engine.host);
}

// A state that's still loading is already the current state as far as anyone asking is concerned.
StateSnapshot CurrentStateSnapshot(Engine& engine) {
    auto const& pending = engine.pending_state_change;
    auto snapshot = pending ? pending->snapshot : CaptureStateSnapshot(engine.processor);

    if (pending) {
        // Only DAW state replaces the performance controls; anything else leaves the live ones in effect.
        if (pending->source != StateSource::Daw)
            CapturePerformanceControls(engine.processor, snapshot.extras.performance_controls);
    } else {
        snapshot.metadata = engine.state_metadata;
        snapshot.macro_names = engine.macro_names;
        snapshot.fx_visible = engine.fx_visible;

        auto const& pinned = engine.pinned_snapshot.state;
        snapshot.extras.display_name = pinned.extras.display_name;
        snapshot.extras.display_category = pinned.extras.display_category;
        snapshot.extras.preset_uuid = pinned.extras.preset_uuid;
        snapshot.extras.modified_from_preset =
            pinned.extras.modified_from_preset || snapshot.Patch() != pinned.Patch();
    }

    snapshot.extras.instance_id = InstanceId(engine.autosave_state);
    ASSERT(snapshot.extras.display_name.size);

    return snapshot;
}

void CurrentStateSnapshot(Engine& engine, StateSnapshot& out) {
    ASSERT(&out != &engine.pinned_snapshot.state);
    // Constructing rather than assigning lets the snapshot be built directly in `out`.
    PLACEMENT_NEW(&out) StateSnapshot(CurrentStateSnapshot(engine));
}

static void CopyLayerArpState(Engine& engine, StateSnapshot const& source, u8 src_layer, u8 dst_layer) {
    ArpApplyState(engine.processor.layer_processors[dst_layer].arp_state,
                  source.arp_steps[src_layer],
                  source.slice_arp_configs[src_layer]);
}

static void CopyLayerVelocity(Engine& engine, StateSnapshot const& source, u8 src_layer, u8 dst_layer) {
    engine.processor.layer_processors[dst_layer].velocity_curve_map.SetNewPoints(
        source.velocity_curve_points[src_layer]);
}

static void CopyLayerHarmony(Engine& engine, StateSnapshot const& source, u8 src_layer, u8 dst_layer) {
    engine.processor.layer_processors[dst_layer].harmony_intervals.AssignBlockwise(
        source.harmony_intervals[src_layer]);
}

static void SendMacroDestination(AudioProcessor& processor, u8 macro_index, u8 dest_index) {
    auto const& dest = processor.main_macro_destinations[macro_index].items[dest_index];
    auto& event = processor.macro_dest_inbox[macro_index][dest_index];
    event.Produce(!dest.param_index
                      ? audio_thread_inbox::MacroDestinationUpdate::ProduceOptions {.clear = true}
                      : audio_thread_inbox::MacroDestinationUpdate::ProduceOptions {
                            .new_value = dest.value,
                            .new_param_index = dest.param_index,
                        });
}

static void ApplyMacro(Engine& engine, StateSnapshot const& source, u8 src, u8 dst) {
    engine.macro_names[dst] = source.macro_names[src];
    engine.processor.main_macro_destinations[dst] = source.macro_destinations[src];
    for (auto const d : Range<u8>(k_max_macro_destinations))
        SendMacroDestination(engine.processor, dst, d);
}

static void ApplyLayer(Engine& engine, StateSnapshot const& source, u8 src, u8 dst) {
    CopyLayerArpState(engine, source, src, dst);
    CopyLayerVelocity(engine, source, src, dst);
    CopyLayerHarmony(engine, source, src, dst);
    LoadInstrument(engine, dst, source.inst_ids[src]);
}

void ApplySectionOfState(Engine& engine,
                         StateSnapshot const& source,
                         StateSnapshotSection const& source_section,
                         StateSnapshotSection const& target_section,
                         ApplySectionOptions options) {
    ASSERT(g_is_logical_main_thread);
    if (source_section.tag != target_section.tag) return;

    BeginUndoableStep(engine, options.undo_name);
    DEFER { EndUndoableStep(engine); };

    ForEachSectionParam(source_section, target_section, [&](ParamIndex src, ParamIndex dst) {
        if (options.preserve_enablement && IsEffectOnParam(dst)) return;
        auto const& dst_range = k_param_descriptors[ToInt(dst)].linear_range;
        SetParameterValue(engine.processor,
                          dst,
                          Clamp(source.param_values[ToInt(src)], dst_range.min, dst_range.max),
                          {});
    });

    // Everything that isn't a parameter. CopySection() is the equivalent for snapshots.
    switch (source_section.tag) {
        case StateSnapshotSectionKind::Param:
        case StateSnapshotSectionKind::Envelope:
        case StateSnapshotSectionKind::EqBand: break;
        case StateSnapshotSectionKind::Macro: {
            ApplyMacro(engine,
                       source,
                       source_section.Get<MacroSection>().macro_index,
                       target_section.Get<MacroSection>().macro_index);
            break;
        }
        case StateSnapshotSectionKind::AllMacros: {
            for (auto const macro_index : Range<u8>(k_num_macros))
                ApplyMacro(engine, source, macro_index, macro_index);
            break;
        }
        case StateSnapshotSectionKind::MacroDestination: {
            auto const src = source_section.Get<MacroDestinationSection>();
            auto const dst = target_section.Get<MacroDestinationSection>();
            ASSERT(src.macro_index < k_num_macros && dst.macro_index < k_num_macros);
            ASSERT(src.destination_index < k_max_macro_destinations &&
                   dst.destination_index < k_max_macro_destinations);

            engine.processor.main_macro_destinations[dst.macro_index].items[dst.destination_index].value =
                source.macro_destinations[src.macro_index].items[src.destination_index].value;
            SendMacroDestination(engine.processor, dst.macro_index, dst.destination_index);
            break;
        }
        case StateSnapshotSectionKind::Instrument: {
            auto const src = source_section.Get<InstrumentSection>().layer_index;
            auto const dst = target_section.Get<InstrumentSection>().layer_index;
            ASSERT(src < k_num_layers && dst < k_num_layers);
            LoadInstrument(engine, dst, source.inst_ids[src]);
            break;
        }
        case StateSnapshotSectionKind::VelocityCurve: {
            auto const src = source_section.Get<VelocityCurveSection>().layer_index;
            auto const dst = target_section.Get<VelocityCurveSection>().layer_index;
            ASSERT(src < k_num_layers && dst < k_num_layers);
            CopyLayerVelocity(engine, source, src, dst);
            break;
        }
        case StateSnapshotSectionKind::Layer: {
            ApplyLayer(engine,
                       source,
                       source_section.Get<LayerSection>().layer_index,
                       target_section.Get<LayerSection>().layer_index);
            break;
        }
        case StateSnapshotSectionKind::AllLayers: {
            for (auto const layer_index : Range<u8>(k_num_layers))
                ApplyLayer(engine, source, layer_index, layer_index);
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
                case ParameterModule::Arp: CopyLayerArpState(engine, source, *src_layer, *dst_layer); break;
                case ParameterModule::Config:
                    CopyLayerVelocity(engine, source, *src_layer, *dst_layer);
                    break;
                case ParameterModule::Playback:
                    CopyLayerHarmony(engine, source, *src_layer, *dst_layer);
                    break;
                default: break;
            }
            break;
        }
        case StateSnapshotSectionKind::Effect: {
            auto const type = source_section.Get<EffectSection>().type;
            if (type != target_section.Get<EffectSection>().type) break;

            if (!options.preserve_enablement)
                engine.fx_visible.SetToValue(ToInt(type), source.fx_visible.Get(ToInt(type)));
            if (type == EffectType::ConvolutionReverb) LoadConvolutionIr(engine, source.ir_id);
            break;
        }
        case StateSnapshotSectionKind::FxRack: {
            if (!options.preserve_enablement) engine.fx_visible = source.fx_visible;
            engine.processor.desired_effects_order.Store(EncodeEffectsArray(source.fx_order),
                                                         StoreMemoryOrder::Release);
            engine.processor.inbox_flags.FetchOr(audio_thread_inbox::FxOrderChanged, RmwMemoryOrder::Release);
            engine.processor.host.request_process(&engine.processor.host);
            LoadConvolutionIr(engine, source.ir_id);
            break;
        }
    }

    NotifyListener(engine);
    engine.host.request_callback(&engine.host);
}

StateSnapshot const* PinnedPresetState(Engine const& engine) {
    if (engine.pinned_snapshot.state.extras.preset_uuid == 0) return nullptr;
    return &engine.pinned_snapshot.state;
}

bool StateModifiedFromPinned(Engine& engine) {
    auto const current = CurrentStateSnapshot(engine);
    bool const changed = current.extras.modified_from_preset;

    if constexpr (!PRODUCTION_BUILD) {
        auto const& last = engine.pending_state_change ? engine.pending_state_change->snapshot
                                                       : engine.pinned_snapshot.state;
        engine.state_change_description.size = 0;
        if (changed) {
            FixedWriter description {engine.state_change_description.data};
            AppendDiffDescription(description, last, current);
            engine.state_change_description.size = description.writer.buffer_used;
        }
    }

    return changed;
}

bool IsBlankState(Engine& engine) {
    return CurrentStateSnapshot(engine).Patch() == DefaultStateSnapshot().Patch();
}

sample_lib::ImpulseResponse const* CurrentIr(Engine const& engine,
                                             sample_lib_server::LibrariesTable const& retained_libraries) {
    ASSERT(g_is_logical_main_thread);
    if (!engine.processor.convo.ir_id) return nullptr;

    auto const& id = *engine.processor.convo.ir_id;
    auto const lib = retained_libraries.Find(id.library);
    if (!lib) return nullptr;

    auto const ir = (*lib)->irs_by_id.Find(id.ir_id);
    if (!ir) return nullptr;

    return *ir;
}

String IrName(Engine const& engine, sample_lib_server::LibrariesTable const& retained_libraries) {
    ASSERT(g_is_logical_main_thread);
    if (!engine.processor.convo.ir_id) return "None"_s;
    auto const& id = *engine.processor.convo.ir_id;

    auto const current = CurrentIr(engine, retained_libraries);
    if (!current) return id.ir_id;
    return current->name;
}

// one-off load
void LoadConvolutionIr(Engine& engine, Optional<sample_lib::IrId> ir_id) {
    ASSERT(g_is_logical_main_thread);
    engine.processor.convo.ir_id = ir_id;

    if (ir_id)
        RequestConvolutionIr(engine, *ir_id);
    else {
        MarkNeedsAttributionTextUpdate(engine.attribution_requirements);
        engine.host.request_callback(&engine.host);
        SetConvolutionIr(engine, {});
    }

    if (!engine.undoable_step_depth) RecordUndoableStep(engine, ir_id ? "Load IR"_s : "Clear IR"_s);
}

// one-off load
void LoadInstrument(Engine& engine, u32 layer_index, InstrumentId inst_id) {
    ASSERT(g_is_logical_main_thread);
    engine.processor.layer_processors[layer_index].instrument_id = inst_id;

    switch (inst_id.tag) {
        case InstrumentType::Sampler:
            RequestInstrument(engine, layer_index, inst_id.GetFromTag<InstrumentType::Sampler>());
            break;
        case InstrumentType::None: {
            MarkNeedsAttributionTextUpdate(engine.attribution_requirements);
            SetInstrument(engine.processor,
                          layer_index,
                          InstrumentType::None,
                          {.wipe_arp_slice_config = true});
            break;
        }
        case InstrumentType::WaveformSynth:
            MarkNeedsAttributionTextUpdate(engine.attribution_requirements);
            SetInstrument(engine.processor,
                          layer_index,
                          inst_id.Get<WaveformType>(),
                          {.wipe_arp_slice_config = true});
            break;
    }

    if (!engine.undoable_step_depth) RecordUndoableStep(engine, "Load instrument"_s);
}

void LoadInstruments(Engine& engine,
                     Array<Optional<sample_lib::InstrumentId>, k_num_layers> const& new_ids,
                     String undo_name) {
    ASSERT(g_is_logical_main_thread);

    bool any = false;
    for (auto const& id : new_ids)
        if (id) {
            any = true;
            break;
        }
    if (!any) return;

    auto snapshot = CurrentStateSnapshot(engine);
    for (auto const layer_index : Range(k_num_layers))
        if (auto const& id = new_ids[layer_index]) snapshot.inst_ids[layer_index] = *id;
    snapshot.slice_arp_configs = {};

    LoadState(engine, snapshot, {.source = StateSource::GeneratedVariation, .update_pinned_snapshot = false});
    RecordUndoableStep(engine, undo_name);
}

void SwapLayers(Engine& engine, u8 layer_a, u8 layer_b) {
    ASSERT(g_is_logical_main_thread);

    auto snapshot = CurrentStateSnapshot(engine);
    SwapLayers(snapshot, layer_a, layer_b);

    LoadState(engine, snapshot, {.source = StateSource::GeneratedVariation, .update_pinned_snapshot = false});
    RecordUndoableStep(engine, "Swap layers"_s);
}

static void AddUndoStep(Engine& engine, String name, bool is_pinned_snapshot_anchor) {
    ASSERT(g_is_logical_main_thread);
    auto& step = engine.undo_history.Pending();
    AssignTruncating(step.name, name);
    CurrentStateSnapshot(engine, step.snapshot);
    step.is_pinned_snapshot_anchor = is_pinned_snapshot_anchor;
    engine.undo_history.CommitPending();
}

bool ViewingPinnedSnapshot(Engine const& engine) { return engine.stashed_modifications.HasValue(); }

void TogglePinnedView(Engine& engine) {
    ASSERT(g_is_logical_main_thread);

    if (engine.stashed_modifications) {
        LoadState(engine,
                  *engine.stashed_modifications,
                  {.source = StateSource::InMemorySource, .update_pinned_snapshot = false});
        // Clears the stash.
        RecordUndoableStep(engine, "View modifications"_s);
        return;
    }

    if (!StateModifiedFromPinned(engine)) return;

    CurrentStateSnapshot(engine, engine.stashed_modifications.ValueOrCreate());
    LoadState(engine,
              engine.pinned_snapshot.state,
              {
                  .source = StateSource::InMemorySource,
                  .preset_path = engine.pinned_snapshot.preset_path,
                  .update_pinned_snapshot = false,
              });
    AddUndoStep(engine, "View preset"_s, false);
}

// ================================================================================================
// Preset file operations
//
// Reading and writing happens on the thread pool via AsyncOperations; results are collected in OnMainThread.
// Any whole-state change discards pending loads. A save always reports its outcome, but only pins the saved
// state if nothing has replaced the whole state since it was requested.

Engine::PresetFileLoadResult Engine::ReadPresetFile(PresetFileLoad const& request) {
    String const path = request.path;
    // The file might have been moved or be on an unmounted drive. That's not worth nagging about.
    if (request.is_default_preset && GetFileType(path).ValueOr(FileType::Directory) != FileType::File)
        return k_nullopt;
    Arena scratch_arena {PageAllocator::Instance(), Kb(16)};
    return LoadPresetFile(path, scratch_arena);
}

ErrorCodeOr<void> Engine::WritePresetFile(PresetFileSave const& request) {
    return SavePresetFile(request.path, request.state, request.write_experimental_params);
}

static void RequestPresetFileLoad(Engine& engine, String path, bool is_default_preset) {
    ASSERT(g_is_logical_main_thread);
    ASSERT(path.size);
    // A pending save shouldn't pin its state over the preset that's about to load.
    ++engine.state_generation;
    engine.loading_default_preset = is_default_preset;

    auto& pending = NewRequest(engine.preset_file_load);
    pending.request = {.path = pending.arena.Clone(path), .is_default_preset = is_default_preset};
    Submit(engine.preset_file_load, engine.shared_engine_systems.thread_pool, pending);
}

static void OnPresetFileLoaded(Engine& engine,
                               Engine::PresetFileLoad const& request,
                               Engine::PresetFileLoadResult& result) {
    if (request.is_default_preset) engine.loading_default_preset = false;
    if (!result) return;
    auto& outcome = *result;

    String const path = request.path;
    auto const error_id = HashMultiple(Array {"preset-load"_s, path});

    if (outcome.HasValue()) {
        auto& state = outcome.Value();
        // Clearing first means the preset's undo anchor replaces the initial blank state, so undo can't step
        // back to blank.
        if (request.is_default_preset) engine.undo_history.Clear();
        FillStateExtrasFromPath(state, path);
        LoadState(engine,
                  state,
                  {
                      .source = StateSource::PresetFile,
                      .preset_path = path,
                  });
        engine.error_notifications.RemoveError(error_id);
        LogInfo(ModuleName::Main, "preset file read");
        RecordUndoableStep(engine, path::FilenameWithoutExtension(path), true);
        if (request.is_default_preset) engine.loading_default_preset = engine.pending_state_change.HasValue();
    } else if (auto err = engine.error_notifications.BeginWriteError(error_id)) {
        DEFER { engine.error_notifications.EndWriteError(*err); };
        WriteAdvanceTruncating(err->title, "Failed to load preset"_s);
        WriteAdvanceTruncating(err->message, path);
        err->error_code = outcome.Error();
    }
}

static void
OnPresetFileSaved(Engine& engine, Engine::PresetFileSave& request, ErrorCodeOr<void> const& outcome) {
    String const path = request.path;
    auto const error_id = HashMultiple(Array {"preset-save"_s, path});

    if (outcome.Succeeded()) {
        engine.error_notifications.RemoveError(error_id);
        LogInfo(ModuleName::Main, "preset file saved");
        if (request.state_generation != engine.state_generation) return;

        // The file we just wrote is now this snapshot's origin: clear the modified flag so the GUI no longer
        // shows "modified". preset_uuid was set when the save was requested and is what's embedded in the
        // file.
        auto& state = request.state;
        state.extras.modified_from_preset = false;
        FillStateExtrasFromPath(state, path);
        SetPinnedSnapshot(engine, state, path);
        RecordUndoableStep(engine, path::FilenameWithoutExtension(path), true);
    } else if (auto err = engine.error_notifications.BeginWriteError(error_id)) {
        DEFER { engine.error_notifications.EndWriteError(*err); };
        WriteAdvanceTruncating(err->title, "Failed to save preset"_s);
        WriteAdvanceTruncating(err->message, path);
        err->error_code = outcome.Error();
    }
}

void LoadPresetFromFile(Engine& engine, String path) { RequestPresetFileLoad(engine, path, false); }

Optional<String> PendingPresetFilePath(Engine const& engine) {
    if (auto const request = PendingRequest(engine.preset_file_load)) return request->path;
    return k_nullopt;
}

bool PresetFileLoadInProgress(Engine const& engine) { return PendingRequest(engine.preset_file_load); }

void LoadDefaultPresetIfNeeded(Engine& engine) {
    ASSERT(g_is_logical_main_thread);
    if (engine.default_preset_load_attempted) return;
    if (engine.host_state_received) return;
    engine.default_preset_load_attempted = true;

    auto const default_preset = ResolveDefaultPreset(engine.shared_engine_systems.prefs);
    if (!default_preset) return;

    RequestPresetFileLoad(engine, default_preset->path, true);
}

void SaveCurrentStateToFile(Engine& engine, String path) {
    ASSERT(g_is_logical_main_thread);
    ASSERT(path.size);
    ASSERT(IsValidUtf8(path));
    ASSERT(path::IsAbsolute(path));

    auto& pending = NewRequest(engine.preset_file_save);
    auto& request = pending.request;
    request.path = pending.arena.Clone(path);
    CurrentStateSnapshot(engine, request.state);
    request.state_generation = engine.state_generation;
    request.write_experimental_params = prefs::GetBool(engine.shared_engine_systems.prefs,
                                                       PreferenceDescriptor(Preference::ExperimentalParams));

    // Mint a new UUID only when the snapshot has none, or the user is saving to a different
    // file than the currently-pinned one. An empty pinned preset_path is treated as "unknown",
    // not "different": a DAW project restore can carry a valid preset_uuid before the lazy
    // path lookup runs, and overwriting the UUID would orphan favourites and sibling instances.
    auto const save_to_different_file =
        engine.pinned_snapshot.preset_path.size && !path::Equal(engine.pinned_snapshot.preset_path, path);
    if (save_to_different_file || request.state.extras.preset_uuid == 0) {
        auto seed = RandomSeed();
        request.state.extras.preset_uuid = RandomU64(seed);
    }

    Submit(engine.preset_file_save, engine.shared_engine_systems.thread_pool, pending);
}

void SetPinnedPresetPath(Engine& engine, String path) {
    ASSERT(g_is_logical_main_thread);
    ASSERT(path.size);
    ASSERT(IsValidUtf8(path));
    ASSERT(path::IsAbsolute(path));
    FillStateExtrasFromPath(engine.pinned_snapshot.state, path);
    engine.pinned_snapshot.preset_path = OwnedString::Clone(path);
    engine.pinned_snapshot.preset_path_needs_lookup = false;
    NotifyListener(engine);
}

void RunFunctionOnMainThread(Engine& engine, ThreadsafeFunctionQueue::Function function) {
    if (auto thread_check =
            (clap_host_thread_check const*)engine.host.get_extension(&engine.host, CLAP_EXT_THREAD_CHECK)) {
        if (thread_check->is_main_thread(&engine.host)) {
            function();
            return;
        }
    }
    engine.main_thread_callbacks.Push(function);
    engine.host.request_callback(&engine.host);
}

// Gives the host time to send us its state before we decide this is a fresh instance.
static void LoadDefaultPresetAfterActivationIfNeeded(Engine& engine) {
    if (engine.default_preset_load_attempted || engine.host_state_received) return;
    if (!engine.processor.activated) {
        engine.first_seen_activated_at = {};
        return;
    }

    constexpr f64 k_delay_seconds = 1.5;
    if (!engine.first_seen_activated_at) {
        engine.first_seen_activated_at = TimePoint::Now();
        engine.request_main_thread_callback_at.Store(engine.first_seen_activated_at + k_delay_seconds,
                                                     StoreMemoryOrder::Release);
        return;
    }
    if (engine.first_seen_activated_at.SecondsFromNow() < k_delay_seconds) return;

    LoadDefaultPresetIfNeeded(engine);
}

void OnMainThread(Engine& engine) {
    ArenaStartingFixed<4000> scratch_arena {PageAllocator::Instance()};
    while (auto f = engine.main_thread_callbacks.TryPop(scratch_arena))
        (*f)();

    {
        auto& thread_pool = engine.shared_engine_systems.thread_pool;
        if (auto done = TryCollect(engine.preset_file_load, thread_pool))
            OnPresetFileLoaded(engine, done->request, done->result);
        if (auto done = TryCollect(engine.preset_file_save, thread_pool))
            OnPresetFileSaved(engine, done->request, done->result);
    }

    while (auto r = engine.sample_lib_server_async_channel.results.TryPop()) {
        SampleLibraryResourceLoaded(engine, *r);
        r->Release();
        MarkNeedsAttributionTextUpdate(engine.attribution_requirements);
    }
    if (AttributionTextNeedsUpdate(engine.attribution_requirements))
        UpdateAttributionText(engine, scratch_arena);

    if (HasLegacyFavourites(engine.shared_engine_systems.prefs)) {
        auto& server = engine.shared_engine_systems.sample_library_server;
        sample_lib_server::RequestScanningOfUnscannedFolders(server);
        if (!sample_lib_server::AreLibrariesScanning(server))
            MigrateLegacyFavourites(engine.shared_engine_systems.prefs, server);
        else
            // Let's try again in a bit.
            engine.request_main_thread_callback_at.Store(TimePoint::Now() + 2.0, StoreMemoryOrder::Release);
    }

    if (HasLegacyPresetFavourites(engine.shared_engine_systems.prefs)) {
        auto& preset_server = engine.shared_engine_systems.preset_server;
        StartScanningIfNeeded(preset_server);
        if (!AreFoldersScanning(preset_server))
            MigrateLegacyPresetFavourites(engine.shared_engine_systems.prefs, preset_server);
        else
            engine.request_main_thread_callback_at.Store(TimePoint::Now() + 2.0, StoreMemoryOrder::Release);
    }

    LoadDefaultPresetAfterActivationIfNeeded(engine);

    if (AutosaveNeeded(engine.autosave_state, engine.shared_engine_systems.prefs))
        QueueAutosave(engine.autosave_state, CurrentStateSnapshot(engine));
}

void Engine::OnProcessorChange(ChangeFlags flags) {
    if (flags & ProcessorListener::IrChanged) MarkNeedsAttributionTextUpdate(attribution_requirements);

    if (g_is_logical_main_thread) {
        NotifyListener(*this);
        return;
    }

    // Audio-thread: the listener is main-thread only, so we just wake the GUI. Meter, note and status changes
    // happen almost every block and only the GUI cares about them, so they don't warrant a host callback.
    RequestGuiUpdate(instance_index);
    if (flags & (ProcessorListener::InstrumentChanged | ProcessorListener::IrChanged))
        RequestCoalescedHostCallback(processor);
}

static AudioProcessorOptions ProcessorOptionsFromPreferences(prefs::PreferencesTable const& prefs) {
    return {
        .performance_controls = perf_profile::DefaultOrFallback(prefs).controls,
        .show_lufs_meter = prefs::GetBool(prefs, PreferenceDescriptor(Preference::ShowLufsMeter)),
    };
}

Engine::Engine(clap_host const& host,
               SharedEngineSystems& shared_engine_systems,
               FloeInstanceIndex instance_index)
    : host(host)
    , shared_engine_systems(shared_engine_systems)
    , instance_index(instance_index)
    , processor(host, *this, ProcessorOptionsFromPreferences(shared_engine_systems.prefs))
    , sample_lib_server_async_channel {sample_lib_server::OpenAsyncCommsChannel(
          shared_engine_systems.sample_library_server,
          {
              .error_notifications = error_notifications,
              .result_added_callback = [&engine = *this]() { engine.host.request_callback(&engine.host); },
              .library_changed_callback =
                  [&engine = *this](sample_lib::LibraryId lib_id) {
                      engine.main_thread_callbacks.Push(
                          [lib_id, &engine]() { SampleLibraryChanged(engine, lib_id); });
                      engine.host.request_callback(&engine.host);
                  },
          })}
    , preset_file_load {
          .policy = AsyncOperationPolicy::NewestWins,
          .work = ReadPresetFile,
          .wake = [this]() { this->host.request_callback(&this->host); },
      }
    , preset_file_save {
          .policy = AsyncOperationPolicy::InOrder,
          .work = WritePresetFile,
          .wake = [this]() { this->host.request_callback(&this->host); },
      } {

    InitAutosaveState(autosave_state, shared_engine_systems.prefs, random_seed, pinned_snapshot.state);

    {
        auto& step = undo_history.Pending();
        step.name = "Init";
        step.snapshot = pinned_snapshot.state;
        step.is_pinned_snapshot_anchor = true;
        undo_history.CommitPending();
    }

    {
        if (auto const timer_support =
                (clap_host_timer_support const*)host.get_extension(&host, CLAP_EXT_TIMER_SUPPORT);
            timer_support && timer_support->register_timer) {
            clap_id id;
            if (timer_support->register_timer(&host, 1000, &id)) timer_id = id;
        }
    }
    shared_engine_systems.StartPollingThreadIfNeeded();
}

Engine::~Engine() {
    ArenaStartingFixed<1000> scratch_arena {PageAllocator::Instance()};
    Shutdown(preset_file_load, shared_engine_systems.thread_pool);
    Shutdown(preset_file_save,
             shared_engine_systems.thread_pool); // Finishes every save: they're the user's work.
    DeinitAttributionRequirements(attribution_requirements, scratch_arena);
    package::ShutdownJobs(package_install_jobs);
    drops::Deinit(*this);

    loaded_ir.Release();
    sample_lib_server::CloseAsyncCommsChannel(shared_engine_systems.sample_library_server,
                                              sample_lib_server_async_channel);

    if (timer_id) {
        if (auto const timer_support =
                (clap_host_timer_support const*)host.get_extension(&host, CLAP_EXT_TIMER_SUPPORT);
            timer_support && timer_support->unregister_timer)
            timer_support->unregister_timer(&host, *timer_id);
    }
}

void OnTimer(Engine& engine, clap_id timer_id) {
    ASSERT(g_is_logical_main_thread);
    if (engine.timer_id != timer_id) return;
    OnMainThread(engine);

    // In case the host dropped a request, which would otherwise leave the request flag stuck.
    if (engine.processor.host_callback_requested.Load(LoadMemoryOrder::Acquire))
        engine.host.request_callback(&engine.host);
}

void OnPollThread(Engine& engine) {
    // If we don't have a timer, we shall use this thread to trigger regular main thread calls.
    if (!engine.timer_id) {
        if (engine.last_poll_thread_time.SecondsFromNow() >= 0.5) {
            engine.last_poll_thread_time = TimePoint::Now();
            engine.host.request_callback(&engine.host);
        }
    }

    {
        auto const now = TimePoint::Now();
        auto t = engine.request_main_thread_callback_at.Load(LoadMemoryOrder::Acquire);
        while (true) {
            if (t.Raw() == 0) break;
            if (now < t) break;
            if (engine.request_main_thread_callback_at.CompareExchangeWeak(t,
                                                                           TimePoint {},
                                                                           RmwMemoryOrder::AcquireRelease,
                                                                           LoadMemoryOrder::Acquire)) {
                engine.host.request_callback(&engine.host);
                break;
            }
        }
    }

    AutosaveToFileIfNeeded(engine.autosave_state, engine.shared_engine_systems.paths);

    drops::OnPollThread(engine);
}

void OnPreferenceChanged(Engine& engine, prefs::Key const& key, prefs::Value const* value) {
    ASSERT(g_is_logical_main_thread);
    OnPreferenceChanged(engine.autosave_state, key, value);

    if (auto const enabled =
            prefs::MatchBool(key, value, PreferenceDescriptor(Preference::ExperimentalParams))) {
        if (!*enabled) {
            // Default-out all experimental params.
            for (auto const i : Range(k_num_parameters)) {
                auto const& desc = k_param_descriptors[i];
                if (desc.flags.experimental) {
                    SetParameterValue(engine.processor,
                                      (ParamIndex)i,
                                      desc.default_linear_value,
                                      {.host_should_not_record = true});
                }
            }
        }
    }

    if (auto const show_lufs_meter =
            prefs::MatchBool(key, value, PreferenceDescriptor(Preference::ShowLufsMeter))) {
        engine.processor.show_lufs_meter.Store(*show_lufs_meter, StoreMemoryOrder::Relaxed);
        // Discard the stale reading from before metering was paused, so re-enabling doesn't briefly show
        // a snapshot from whenever it was last on.
        if (*show_lufs_meter) ResetLufsMeter(engine.processor);
    }
}

usize MegabytesUsedBySamples(Engine const& engine) {
    usize result = 0;
    for (auto& l : engine.processor.layer_processors) {
        if (auto i = l.instrument.TryGet<sample_lib_server::ResourcePointer<sample_lib::LoadedInstrument>>())
            for (auto& d : (*i)->audio_datas)
                result += d->RamUsageBytes();
    }
    if (engine.loaded_ir) result += engine.loaded_ir->audio_data->RamUsageBytes();

    return result / (1024 * 1024);
}

void SetToDefaultState(Engine& engine) {
    LoadState(engine, DefaultStateSnapshot(), {.source = StateSource::GeneratedVariation});
    RecordUndoableStep(engine, "Reset"_s, true);
}

bool SaveHostState(Engine& engine, clap_ostream const& stream) {
    auto state = CurrentStateSnapshot(engine);
    ASSERT(state.extras.instance_id.size);
    auto outcome = CodeState(
        state,
        CodeStateArguments {
            .mode = CodeStateArguments::Mode::Encode,
            .read_or_write_data = [&](void* data, usize bytes) -> ErrorCodeOr<void> {
                u64 bytes_written = 0;
                while (bytes_written != bytes) {
                    ASSERT(bytes_written < bytes);
                    auto const n =
                        stream.write(&stream, (u8 const*)data + bytes_written, bytes - bytes_written);
                    if (n < 0) return ErrorCode(CommonError::PluginHostError);
                    bytes_written += (u64)n;
                }
                return k_success;
            },
            .source = StateSource::Daw,
            .write_experimental_params = prefs::GetBool(engine.shared_engine_systems.prefs,
                                                        PreferenceDescriptor(Preference::ExperimentalParams)),
        });

    auto const error_id = SourceLocationHash();

    if (outcome.HasError()) {
        if (auto err = engine.error_notifications.BeginWriteError(error_id)) {
            DEFER { engine.error_notifications.EndWriteError(*err); };
            WriteAdvanceTruncating(err->title, "Failed to save state for DAW"_s);
            err->error_code = outcome.Error();
        }
        return false;
    }

    engine.error_notifications.RemoveError(error_id);
    return true;
}

bool LoadHostState(Engine& engine, clap_istream const& stream) {
    StateSnapshot state {};
    auto const outcome =
        CodeState(state,
                  CodeStateArguments {
                      .mode = CodeStateArguments::Mode::Decode,
                      .read_or_write_data = [&](void* data, usize bytes) -> ErrorCodeOr<void> {
                          u64 bytes_read = 0;
                          while (bytes_read != bytes) {
                              ASSERT(bytes_read < bytes);
                              auto const n = stream.read(&stream, (u8*)data + bytes_read, bytes - bytes_read);
                              if (n == 0) return ErrorCode(CommonError::InvalidFileFormat); // unexpected EOF
                              if (n < 0) return ErrorCode(CommonError::PluginHostError);
                              bytes_read += (u64)n;
                          }
                          return k_success;
                      },
                      .source = StateSource::Daw,
                  });

    auto const error_id = SourceLocationHash();

    if (outcome.HasError()) {
        if (auto err = engine.error_notifications.BeginWriteError(error_id)) {
            DEFER { engine.error_notifications.EndWriteError(*err); };
            WriteAdvanceTruncating(err->title, "Failed to load state for DAW"_s);
            err->error_code = outcome.Error();
        }
        return false;
    }

    engine.error_notifications.RemoveError(error_id);
    // Fallback display name for legacy DAW state that doesn't carry one.
    if (state.extras.display_name.size == 0) state.extras.display_name = "DAW State";
    engine.host_state_received = true;
    LoadState(engine, state, {.source = StateSource::Daw});
    engine.undo_history.Clear();
    RecordUndoableStep(engine, state.extras.display_name, true);
    return true;
}

void RecordUndoableStep(Engine& engine, String name, bool is_pinned_snapshot_anchor) {
    engine.stashed_modifications.Clear();
    AddUndoStep(engine, name, is_pinned_snapshot_anchor);
}

void Engine::OnParamChange(ProcessorListener::ParamChange change, ParamIndex param) {
    switch (change) {
        case ProcessorListener::ValueChanged:
            if (!undoable_step_depth) RecordUndoableStep(*this, k_param_descriptors[ToInt(param)].name);
            break;
        case ProcessorListener::GestureBegin:
            BeginUndoableStep(*this, k_param_descriptors[ToInt(param)].name);
            break;
        case ProcessorListener::GestureEnd: EndUndoableStep(*this); break;
    }
}

void BeginUndoableStep(Engine& engine, String name) {
    ASSERT(g_is_logical_main_thread);
    if (engine.undoable_step_depth == 0) AssignTruncating(engine.pending_undoable_step_name, name);
    ++engine.undoable_step_depth;
}

void EndUndoableStep(Engine& engine) {
    ASSERT(g_is_logical_main_thread);
    ASSERT(engine.undoable_step_depth);
    if (--engine.undoable_step_depth == 0) RecordUndoableStep(engine, engine.pending_undoable_step_name);
}

// Sets the engine's pinned snapshot to the one from the undo history's current anchor. The path is left
// empty so the existing preset_path_needs_lookup mechanism resolves it from preset_uuid. If no anchor is
// reachable (e.g. the oldest scrolled off the history), the pinned snapshot is left untouched.
static void RestorePinnedSnapshotFromAnchor(Engine& engine) {
    if (auto const anchor = engine.undo_history.CurrentAnchor())
        SetPinnedSnapshot(engine, anchor->snapshot, ""_s);
}

void Undo(Engine& engine) {
    ASSERT(g_is_logical_main_thread);
    ASSERT(engine.undo_history.CanUndo());
    engine.stashed_modifications.Clear();
    auto const& entry = engine.undo_history.Undo();
    LoadState(engine,
              entry.snapshot,
              {.source = StateSource::InMemorySource, .update_pinned_snapshot = false});
    RestorePinnedSnapshotFromAnchor(engine);
}

void Redo(Engine& engine) {
    ASSERT(g_is_logical_main_thread);
    ASSERT(engine.undo_history.CanRedo());
    engine.stashed_modifications.Clear();
    auto const& entry = engine.undo_history.Redo();
    LoadState(engine,
              entry.snapshot,
              {.source = StateSource::InMemorySource, .update_pinned_snapshot = false});
    RestorePinnedSnapshotFromAnchor(engine);
}

//=================================================
//  _______        _
// |__   __|      | |
//    | | ___  ___| |_ ___
//    | |/ _ \/ __| __/ __|
//    | |  __/\__ \ |_\__ \
//    |_|\___||___/\__|___/
//
//=================================================

TEST_CASE(TestSampleLibraryReload) {
    auto& arena = tester.scratch_arena;

    auto const libraries_folder = tests::TempFolderUnique(tester);
    auto const library_folder = path::Join(arena, Array {libraries_folder, "Reload Test"_s});
    auto const lua_path = path::Join(arena, Array {(String)library_folder, "floe.lua"_s});
    auto const audio_path = path::Join(arena, Array {(String)library_folder, "sample.flac"_s});
    TRY(CreateDirectory(library_folder, {.create_intermediate_directories = true}));

    auto const test_audio = [&](String filename) {
        return path::Join(arena, Array {TestFilesFolder(tester), "audio"_s, filename});
    };
    TRY(CopyFile(test_audio("16bit-mono.flac"_s), audio_path, ExistingDestinationHandling::Overwrite));

    struct LibraryOptions {
        u8 root_key = 60;
        bool extra_instrument = false;
        f32 ir_gain_db = 0;
    };
    auto const write_library = [&](LibraryOptions const& options) -> ErrorCodeOr<void> {
        auto const lua = Format(arena,
                                R"aaa(
local library = floe.new_library({{
    name = "Reload Test",
    tagline = "Tagline",
    author = "Tester",
}})
local function add(name, root_key)
    local instrument = floe.new_instrument(library, {{ name = name }})
    floe.add_region(instrument, {{ path = "sample.flac", root_key = root_key }})
end
add("Main", {})
{}
floe.add_ir(library, {{ name = "Ir", path = "sample.flac", audio_properties = {{ gain_db = {} }} }})
return library
)aaa",
                                options.root_key,
                                options.extra_instrument ? "add(\"Extra\", 60)"_s : ""_s,
                                options.ir_gain_db);
        TRY(WriteFileAtomically(lua_path, lua));
        return k_success;
    };
    TRY(write_library({}));

    clap_host const host {
        .clap_version = CLAP_VERSION,
        .name = "Test Host",
        .vendor = "Tester",
        .url = "",
        .version = "1",
        .get_extension = [](clap_host const*, char const*) -> void const* { return nullptr; },
        .request_restart = [](clap_host const*) {},
        .request_process = [](clap_host const*) {},
        .request_callback = [](clap_host const*) {},
    };

    REQUIRE(EnterLogicalMainThread());
    DEFER { LeaveLogicalMainThread(); };

    auto shared_engine_systems = Malloc::Instance().New<SharedEngineSystems>();
    DEFER { Malloc::Instance().Delete(shared_engine_systems); };
    auto& server = shared_engine_systems->sample_library_server;
    // We trigger the reads ourselves so that there's exactly one for each change.
    server.disable_file_watching.Store(true, StoreMemoryOrder::Relaxed);
    sample_lib_server::SetExtraScanFolders(server, Array {(String)libraries_folder});

    auto engine_ptr = Malloc::Instance().New<Engine>(host, *shared_engine_systems, (FloeInstanceIndex)0);
    DEFER { Malloc::Instance().Delete(engine_ptr); };
    auto& engine = *engine_ptr;

    auto const run_until = [&](auto&& condition) {
        auto const start = TimePoint::Now();
        while (start.SecondsFromNow() < 30) {
            OnMainThread(engine);
            if (condition()) return true;
            SleepThisThread(5);
        }
        return false;
    };

    using InstrumentPointer = sample_lib_server::ResourcePointer<sample_lib::LoadedInstrument>;
    auto const current_instrument = [&]() -> sample_lib::LoadedInstrument const* {
        auto const inst = engine.Layer(0).instrument.TryGet<InstrumentPointer>();
        return inst ? inst->resource : nullptr;
    };

    auto const library_id = sample_lib::IdFromAuthorAndName("Tester", "Reload Test");
    LoadInstrument(engine, 0, sample_lib::InstrumentId {.library = library_id, .inst_id = "Main"});
    LoadConvolutionIr(engine, sample_lib::IrId {.library = library_id, .ir_id = "Ir"});
    REQUIRE(run_until([&]() { return current_instrument() && engine.loaded_ir; }));

    auto const original_instrument = current_instrument();
    auto const original_ir = engine.loaded_ir.resource;
    auto const original_undo_size = engine.undo_history.size;

    auto& slice_start_offset = engine.Layer(0).arp_state.slice_start_offset;
    slice_start_offset.Store(3, StoreMemoryOrder::Relaxed);

    // Waits for the new version of the library, and for the engine to have dealt with the resulting loads.
    auto const reload_library = [&]() {
        auto const library_file_hash = [&]() {
            auto lib = sample_lib_server::FindLibraryRetained(server, library_id);
            DEFER { lib.Release(); };
            return lib ? lib->file_hash : 0;
        };
        auto const previous_hash = library_file_hash();
        auto const previous_request_id = server.request_id_counter.Load(LoadMemoryOrder::Relaxed);
        sample_lib_server::RescanFolder(server, libraries_folder);
        // The engine requests both its instrument and its IR.
        if (!run_until([&]() {
                return library_file_hash() != previous_hash &&
                       server.request_id_counter.Load(LoadMemoryOrder::Relaxed) >= previous_request_id + 2;
            }))
            return false;
        // Nothing observable happens when the engine keeps what it has, so give it time to do otherwise.
        auto const requested_at = TimePoint::Now();
        return run_until([&]() { return requested_at.SecondsFromNow() > 0.3; });
    };

    SUBCASE("unrelated change keeps what is loaded") {
        TRY(write_library({.extra_instrument = true}));
        REQUIRE(reload_library());
        CHECK(current_instrument() == original_instrument);
        CHECK(engine.loaded_ir.resource == original_ir);
        CHECK_EQ(slice_start_offset.Load(LoadMemoryOrder::Relaxed), 3u);
        CHECK_EQ(engine.undo_history.size, original_undo_size);

        // Loading a state gives us the new library's objects too.
        LoadState(engine,
                  CurrentStateSnapshot(engine),
                  {.source = StateSource::InMemorySource, .update_pinned_snapshot = false});
        REQUIRE(run_until([&]() { return !engine.pending_state_change; }));
        CHECK(current_instrument() == original_instrument);
        CHECK(engine.loaded_ir.resource == original_ir);
    }

    SUBCASE("changed instrument is replaced") {
        TRY(write_library({.root_key = 72}));
        REQUIRE(reload_library());
        REQUIRE(run_until([&]() { return current_instrument() != original_instrument; }));
        CHECK_EQ(current_instrument()->instrument.regions[0].root_key, 72);
        CHECK(engine.loaded_ir.resource == original_ir);
        CHECK_EQ(engine.undo_history.size, original_undo_size);
    }

    SUBCASE("changed IR is replaced") {
        TRY(write_library({.ir_gain_db = -6}));
        REQUIRE(reload_library());
        CHECK(run_until([&]() { return engine.loaded_ir.resource != original_ir; }));
        CHECK(current_instrument() == original_instrument);
    }

    SUBCASE("changed audio is replaced") {
        TRY(CopyFile(test_audio("16bit-stereo.flac"_s), audio_path, ExistingDestinationHandling::Overwrite));
        // The server only reads libraries again if their Lua has changed.
        TRY(write_library({.extra_instrument = true}));
        REQUIRE(reload_library());
        REQUIRE(run_until([&]() { return current_instrument() != original_instrument; }));
        CHECK_EQ(current_instrument()->audio_datas[0]->channels, 2);
        CHECK(run_until([&]() { return engine.loaded_ir.resource != original_ir; }));
    }

    SUBCASE("reloading keeps the modifications that are set aside while viewing the pinned snapshot") {
        engine.stashed_modifications.Emplace(CurrentStateSnapshot(engine));
        TRY(write_library({.root_key = 72}));
        REQUIRE(reload_library());
        CHECK(ViewingPinnedSnapshot(engine));
    }

    return k_success;
}

TEST_CASE(TestLoadsInstrumentOnceMissingLibraryIsInstalled) {
    auto& arena = tester.scratch_arena;

    auto const libraries_folder = tests::TempFolderUnique(tester);

    // Only on_main_thread calls that we've requested happen in hosts.
    static Atomic<bool> callback_requested {};
    callback_requested.Store(false, StoreMemoryOrder::Relaxed);
    clap_host const host {
        .clap_version = CLAP_VERSION,
        .name = "Test Host",
        .vendor = "Tester",
        .url = "",
        .version = "1",
        .get_extension = [](clap_host const*, char const*) -> void const* { return nullptr; },
        .request_restart = [](clap_host const*) {},
        .request_process = [](clap_host const*) {},
        .request_callback =
            [](clap_host const*) { callback_requested.Store(true, StoreMemoryOrder::Release); },
    };

    REQUIRE(EnterLogicalMainThread());
    DEFER { LeaveLogicalMainThread(); };

    auto shared_engine_systems = Malloc::Instance().New<SharedEngineSystems>();
    DEFER { Malloc::Instance().Delete(shared_engine_systems); };
    auto& server = shared_engine_systems->sample_library_server;
    // We trigger the read ourselves so that there's exactly one.
    server.disable_file_watching.Store(true, StoreMemoryOrder::Relaxed);
    sample_lib_server::SetExtraScanFolders(server, Array {(String)libraries_folder});

    auto engine_ptr = Malloc::Instance().New<Engine>(host, *shared_engine_systems, (FloeInstanceIndex)0);
    DEFER { Malloc::Instance().Delete(engine_ptr); };
    auto& engine = *engine_ptr;

    auto const run_until = [&](auto&& condition) {
        auto const start = TimePoint::Now();
        while (start.SecondsFromNow() < 30) {
            if (callback_requested.Exchange(false, RmwMemoryOrder::AcquireRelease)) OnMainThread(engine);
            if (condition()) return true;
            SleepThisThread(5);
        }
        return false;
    };

    auto const library_id = sample_lib::IdFromAuthorAndName("Tester", "Late Test");
    sample_lib::InstrumentId const inst_id {.library = library_id, .inst_id = "Main"};

    auto state = CurrentStateSnapshot(engine);
    // Two layers, because loading one instrument sets every layer that wants it.
    for (auto const layer_index : Range(2u)) {
        state.inst_ids[layer_index] = inst_id;
        state.slice_arp_configs[layer_index].start_offset = 3;
    }
    state.ir_id = sample_lib::IrId {.library = library_id, .ir_id = "Ir"};
    LoadState(engine, state, {.source = StateSource::InMemorySource, .update_pinned_snapshot = false});
    REQUIRE(run_until([&]() { return !engine.pending_state_change; }));
    CHECK(engine.Layer(0).instrument.tag == InstrumentType::None);
    CHECK(!engine.loaded_ir);
    CHECK(engine.error_notifications.HasErrors());
    auto const undo_size = engine.undo_history.size;

    auto const library_folder = path::Join(arena, Array {libraries_folder, "Late Test"_s});
    TRY(CreateDirectory(library_folder, {.create_intermediate_directories = true}));
    TRY(CopyFile(path::Join(arena, Array {TestFilesFolder(tester), "audio"_s, "16bit-mono.flac"_s}),
                 path::Join(arena, Array {(String)library_folder, "sample.flac"_s}),
                 ExistingDestinationHandling::Overwrite));
    TRY(WriteFileAtomically(path::Join(arena, Array {(String)library_folder, "floe.lua"_s}),
                            R"aaa(
local library = floe.new_library({
    name = "Late Test",
    tagline = "Tagline",
    author = "Tester",
})
local instrument = floe.new_instrument(library, { name = "Main" })
floe.add_region(instrument, { path = "sample.flac", root_key = 60 })
floe.add_ir(library, { name = "Ir", path = "sample.flac" })
return library
)aaa"_s));
    sample_lib_server::RescanFolder(server, libraries_folder);

    REQUIRE(run_until([&]() {
        return engine.Layer(0).instrument.tag == InstrumentType::Sampler &&
               engine.Layer(1).instrument.tag == InstrumentType::Sampler && engine.loaded_ir;
    }));
    for (auto const layer_index : Range(2u))
        CHECK_EQ(engine.Layer(layer_index).arp_state.slice_start_offset.Load(LoadMemoryOrder::Relaxed), 3u);
    CHECK(!engine.error_notifications.HasErrors());
    CHECK_EQ(engine.undo_history.size, undo_size);

    return k_success;
}

TEST_REGISTRATION(RegisterEngineTests) {
    REGISTER_TEST(TestSampleLibraryReload);
    REGISTER_TEST(TestLoadsInstrumentOnceMissingLibraryIsInstalled);
}
