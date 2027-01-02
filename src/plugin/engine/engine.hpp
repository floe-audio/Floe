// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <clap/id.h>
#include <clap/stream.h>

#include "base/foundation/foundation.hpp"
#include "base/threading/async_operation.hpp"

#include "shared/app/autosave.hpp"
#include "shared/app/performance_profile.hpp"
#include "shared/app/preferences.hpp"
#include "shared/descriptors/constants.hpp"
#include "shared/sample_library/attribution_requirements.hpp"
#include "shared/state/instrument.hpp"
#include "shared/state/macros.hpp"
#include "shared/state/preset_description.hpp"
#include "shared/state/state_snapshot.hpp"

#include "engine/drop_handlers.hpp"
#include "engine/package_installation.hpp"
#include "engine/undo.hpp"
#include "processor/processor.hpp"
#include "servers/sample_library_server.hpp"
#include "shared_engine_systems.hpp"

struct EngineListener {
    virtual void OnEngineChange() = 0; // Called from the main thread.
    virtual ~EngineListener() = default;
};

struct Engine : ProcessorListener {
    struct PendingStateChange {
        ~PendingStateChange() {
            for (auto& r : retained_results)
                r.Release();
        }

        BoundedArray<sample_lib_server::RequestId, k_num_layers + 1> requests;
        BoundedArray<sample_lib_server::LoadResult, k_num_layers + 1> retained_results;
        StateSnapshot snapshot;
        OwnedString preset_path {}; // May be empty
        StateSource source;
        bool update_pinned_snapshot_on_complete = true;
    };

    struct PinnedSnapshot {
        StateSnapshot state {DefaultStateSnapshot()};
        OwnedString preset_path {}; // May be empty

        // We sometimes don't have the full path, but it's worth seeing if it's our known preset index. To
        // avoid wasteful repeated lookup in the preset index, we use this bool to only do it once.
        bool preset_path_needs_lookup {};
    };

    struct PresetFileLoad {
        String path {};
        bool is_default_preset {};
    };
    // Nullopt when a default preset's file is missing: not worth an error.
    using PresetFileLoadResult = Optional<ErrorCodeOr<StateSnapshot>>;

    struct PresetFileSave {
        String path {};
        StateSnapshot state {};
        u32 state_generation {};
        bool write_experimental_params {};
    };

    // Worker thread.
    static PresetFileLoadResult ReadPresetFile(PresetFileLoad const& request);
    static ErrorCodeOr<void> WritePresetFile(PresetFileSave const& request);

    Engine(clap_host const& host,
           SharedEngineSystems& shared_engine_systems,
           FloeInstanceIndex instance_index);
    ~Engine();

    auto& Layer(u32 index) { return processor.layer_processors[index]; }

    void OnProcessorChange(ChangeFlags) override;
    void OnParamChange(ProcessorListener::ParamChange, ParamIndex) override;

    clap_host const& host;
    SharedEngineSystems& shared_engine_systems;
    FloeInstanceIndex const instance_index;
    Arena error_arena {PageAllocator::Instance()};
    ThreadsafeErrorNotifications error_notifications {};
    AudioProcessor processor;

    u64 random_seed = RandomSeed();

    AutosaveState autosave_state {};

    package::InstallJobs package_install_jobs {};

    drops::State drops {};

    AttributionRequirementsState attribution_requirements {
        .shared_attributions_store = shared_engine_systems.shared_attributions_store,
    };
    Optional<clap_id> timer_id {};
    TimePoint last_poll_thread_time {};

    Atomic<TimePoint> request_main_thread_callback_at {};

    BoundedString<PRODUCTION_BUILD ? 0 : 200> state_change_description {};

    ThreadsafeFunctionQueue main_thread_callbacks {.arena = {PageAllocator::Instance()}};

    Optional<PendingStateChange> pending_state_change {};
    // Loads for layers that were left empty because their instrument's library wasn't installed.
    Array<Optional<sample_lib_server::RequestId>, k_num_layers> late_instrument_requests {};
    PinnedSnapshot pinned_snapshot {};

    // Main-thread only. Retained so that the GUI can show the IR's waveform. May temporarily differ from
    // processor.convo.ir_id while a load is in progress, or if it failed.
    sample_lib_server::ResourcePointer<sample_lib::LoadedIr> loaded_ir {};

    // Incremented whenever the whole state is replaced or a preset load is requested. A save that was
    // requested under an older generation doesn't pin its state.
    u32 state_generation {};

    // A fresh instance opens on the default preset, if there is one: when the GUI opens, or shortly after
    // activation if the GUI hasn't opened by then. The DAW sending us state takes precedence. The
    // attempt-latch lives here rather than on the GUI because the GUI is recreated every time the window is
    // reopened.
    bool host_state_received {};
    bool default_preset_load_attempted {};
    TimePoint first_seen_activated_at {};
    bool loading_default_preset {};

    // Holds the modified state set aside while auditioning the pinned snapshot.
    Optional<StateSnapshot> stashed_modifications {};

    StateMetadata state_metadata {};

    // Main-thread only, not persisted. Name of the saved performance profile that the current settings are
    // considered to be following, if any: set when a profile is loaded/saved/overwritten from the
    // performance controls panel, or discovered lazily by matching current settings against saved profiles.
    // Empty if the current settings aren't following a named profile.
    BoundedString<perf_profile::k_max_name_size> loaded_profile_name {};
    // Whether we've already attempted the lazy match-by-content scan, so we don't repeat it every frame the
    // panel is open when nothing matches.
    bool loaded_profile_name_scan_attempted {};

    Bitset<k_num_effect_types> fx_visible {};
    MacroNames macro_names = DefaultMacroNames();

    // Optional listener for engine changes. The GUI sets this when it's active.
    EngineListener* listener {};

    sample_lib_server::AsyncCommsChannel& sample_lib_server_async_channel;

    AsyncOperation<PresetFileLoad, PresetFileLoadResult> preset_file_load;
    AsyncOperation<PresetFileSave, ErrorCodeOr<void>> preset_file_save;

    UndoHistory undo_history {PageAllocator::Instance()};
    u32 undoable_step_depth {};
    BoundedString<k_undoable_step_name_max_size> pending_undoable_step_name {};
};

// [main-thread]
void OnMainThread(Engine& engine);
void OnTimer(Engine& engine, clap_id timer_id);
void OnPreferenceChanged(Engine& engine, prefs::Key const& key, prefs::Value const* value);

// [polling-thread]
void OnPollThread(Engine& engine);

// The state that the host stores in its project.
// [main-thread]
bool SaveHostState(Engine& engine, clap_ostream const& stream);
bool LoadHostState(Engine& engine, clap_istream const& stream);

void RunFunctionOnMainThread(Engine& engine, ThreadsafeFunctionQueue::Function function);

constexpr sample_lib::LibraryId k_default_background_lib_id =
    sample_lib::HashLibraryIdStringWithoutRegistration(FLOE_VENDOR ".default-bg");

Optional<sample_lib::LibraryId> LibraryForOverallBackground(Engine const& engine);

// One-off loading of an IR or instrument.
void LoadConvolutionIr(Engine& engine, Optional<sample_lib::IrId> ir);
void LoadInstrument(Engine& engine, u32 layer_index, InstrumentId instrument_id);

// Load new sampler instruments into multiple layers as a single, synchronised operation: all
// samples are streamed in together and swapped in atomically, and the change is recorded as one
// undo step. Layers with k_nullopt are left unchanged.
void LoadInstruments(Engine& engine,
                     Array<Optional<sample_lib::InstrumentId>, k_num_layers> const& new_ids,
                     String undo_name);

// Trade 2 layers' instruments, parameters and per-layer state, remapping macro destinations so nothing
// changes how the layers sound. Recorded as a single undo step.
void SwapLayers(Engine& engine, u8 layer_a, u8 layer_b);

struct LoadStateOptions {
    StateSource source;
    String preset_path = ""_s;
    bool update_pinned_snapshot = true;
};

// Load a state snapshot into the engine. May be synchronous or async (kicks off sample-library
// requests and completes in CompletePendingStateLoad) depending on whether the snapshot
// references samples or IRs that need to be loaded.
void LoadState(Engine& engine, StateSnapshot const& state, LoadStateOptions const& opts);

// The results point into a library in retained_libraries, so they're only valid while it's retained.
sample_lib::ImpulseResponse const* CurrentIr(Engine const& engine,
                                             sample_lib_server::LibrariesTable const& retained_libraries);
String IrName(Engine const& engine, sample_lib_server::LibrariesTable const& retained_libraries);

usize MegabytesUsedBySamples(Engine const& engine);

StateSnapshot CurrentStateSnapshot(Engine& engine);
// For a snapshot that's going to live in existing storage: overwrites the whole of `out` without copying.
void CurrentStateSnapshot(Engine& engine, StateSnapshot& out);

String PinnedPresetFolderName(Engine const& engine);

void ApplySectionOfState(Engine& engine,
                         StateSnapshot const& source,
                         StateSnapshotSection const& source_section,
                         StateSnapshotSection const& target_section,
                         ApplySectionOptions options = {});

bool StateModifiedFromPinned(Engine& engine);

// True when the current state matches the blank default, ignoring extras. Doesn't consider how the state got
// there: a DAW project that saved an untouched instance counts as blank, as does one reset back to blank.
bool IsBlankState(Engine& engine);

// Returns the pinned snapshot if it originated from a preset, or nullptr if the pinned snapshot is just the
// default initial state.
StateSnapshot const* PinnedPresetState(Engine const& engine);

bool ViewingPinnedSnapshot(Engine const& engine);

// Editing while auditioning the pinned snapshot discards the stash (auto-promote).
void TogglePinnedView(Engine& engine);

// The file is read asynchronously. Errors are reported via the engine's error notifications.
void LoadPresetFromFile(Engine& engine, String path);

// The newest requested preset file that hasn't been read and applied yet.
Optional<String> PendingPresetFilePath(Engine const& engine);
bool PresetFileLoadInProgress(Engine const& engine);

// [main thread] Does nothing unless this is a fresh instance with a default preset.
void LoadDefaultPresetIfNeeded(Engine& engine);

// The file is written asynchronously. Errors are reported via the engine's error notifications.
void SaveCurrentStateToFile(Engine& engine, String path);

// The file that the pinned snapshot came from is at a different path, such as after renaming it.
void SetPinnedPresetPath(Engine& engine, String path);

void SetToDefaultState(Engine& engine);

// ================================================================================================
// Undo system.
//
// AudioProcessor functions ParameterJustStartedMoving/Finished and SetParameterValue will, by default, issue
// appropriate undoable steps to the engine. However, for non-parameters, or for when we want to coalesce
// multiple parameter changes into one step, the GUI needs to use these functions.

// Call once you've made a modification. Pass is_pinned_snapshot_anchor=true for baseline-establishing events
// (preset load, DAW state load, default reset, save) so undo/redo can correctly relocate the pinned
// snapshot when navigating across these boundaries.
void RecordUndoableStep(Engine& engine, String name, bool is_pinned_snapshot_anchor = false);

// Same as RecordUndoableStep except it should be used when multiple SetParameterValue or
// ParameterJustStartedMoving/Finished should be coalesced into a single step.
void BeginUndoableStep(Engine& engine, String name);
void EndUndoableStep(Engine& engine);

void Undo(Engine& engine);
void Redo(Engine& engine);
