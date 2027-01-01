// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "shared/app/persistent_store.hpp"
#include "shared/app/preferences.hpp"

namespace check_for_update {

constexpr Version k_no_version = Version {0u};

struct State {
    // Atomic doesn't like a 6-byte value so we pad it to 8 bytes.
    struct PaddedVersion {
        Version version = k_no_version;
        u16 unused_padding {0};
    };
    static_assert(sizeof(PaddedVersion) == 8, "padding might be wrong");

    enum class StateEnum : u8 { Inactive, ShouldCheck, Checked };

    Atomic<StateEnum> state = StateEnum::Inactive;
    Atomic<PaddedVersion> latest_version {}; // stable version
    Atomic<PaddedVersion> latest_version_edge {}; // latest regardless of stable/beta
    Atomic<bool> checking_allowed {false};
};

struct NewVersion {
    Version version {};
    bool is_ignored {false}; // if the user has ignored this version
};
// Main thread
Optional<NewVersion>
NewerVersionAvailable(State& state, prefs::Preferences const& prefs, persistent_store::Store& store);
inline bool
ShowNewVersionIndicator(State& state, prefs::Preferences const& prefs, persistent_store::Store& store) {
    auto const v = NewerVersionAvailable(state, prefs, store);
    return v && !v->is_ignored;
}

// Main thread
void Init(State& state, prefs::Preferences const& prefs);
void IgnoreUpdatesUntilAfter(persistent_store::Store& store, Version version);
void OnPreferenceChanged(State& state, prefs::Key const& key, prefs::Value const* value);

// Threadsafe (probably main thread). CheckForUpdateIfNeeded will not do the HTTP request until after this is
// called, allowing to defer the request until it's actually needed.
void FetchLatestIfNeeded(State& state);

// Main thread. Use with prefs::SetValue, prefs::GetValue.
prefs::Descriptor CheckAllowedPrefDescriptor();
prefs::Descriptor CheckBetaPrefDescriptor();

// Run from background thread. Can be polled, it will only check once.
void CheckForUpdateIfNeeded(State& state);

} // namespace check_for_update
