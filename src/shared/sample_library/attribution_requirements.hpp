// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "sample_library.hpp"

// Floe provides an up-to-date list of all sounds that require crediting the authors. It synchronises this
// list with other instances of Floe using shared memory. This is necessary because sometimes DAWs will load
// plugins in separate processes. Providing the definitive list of attributions makes using CC-BY sounds very
// easy for example.

struct AttributionRequirementsState {
    u64 const instance_id = (u64)NanosecondsSinceEpoch();
    Optional<LockableSharedMemory>& shared_attributions_store;
    MallocArrayList<char> formatted_text {}; // empty if none needed
    Atomic<TimePoint> last_update_time {};
};

struct AttributionsStore {
    struct Item {
        u64 instance_id;
        u32 time_seconds_since_epoch;
        String title;
        Optional<String> license_name;
        Optional<String> license_url;
        String attributed_to;
        Optional<String> attribution_url;
    };

    enum class Mode : u8 { Read, Write };

    bool SerialiseNumber(Integral auto& value) {
        if (mode == Mode::Read) {
            if (pos + sizeof(value) > data.size) return false;
            __builtin_memcpy_inline(&value, data.data + pos, sizeof(value));
            pos += sizeof(value);
            return true;
        } else {
            if (pos + sizeof(value) > data.size) return false;
            __builtin_memcpy_inline(data.data + pos, &value, sizeof(value));
            pos += sizeof(value);
            return true;
        }
    }

    bool SerialiseString(String& str, Arena& arena);

    bool SerialiseString(Optional<String>& str, Arena& arena);

    bool Serialise(ArrayList<Item>& items, Arena& arena);

    Mode mode;
    Span<u8> data;
    u32 pos;
};

void DeinitAttributionRequirements(AttributionRequirementsState& engine, Arena& scratch_arena);

void UpdateAttributionText(AttributionRequirementsState& reqs,
                           Arena& scratch_arena,
                           Span<sample_lib::Instrument const*> insts,
                           sample_lib::ImpulseResponse const* ir);

bool AttributionTextNeedsUpdate(AttributionRequirementsState const& reqs);

void MarkNeedsAttributionTextUpdate(AttributionRequirementsState& reqs);
