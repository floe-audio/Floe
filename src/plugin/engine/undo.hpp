// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/foundation.hpp"

#include "common_infrastructure/state/state_snapshot.hpp"

struct Engine;

constexpr u32 k_undo_max_entries = 200;
constexpr usize k_undoable_step_name_max_size = 64;

struct UndoableStep {
    BoundedString<k_undoable_step_name_max_size> name;
    StateSnapshot snapshot;

    // Marks a baseline-establishing event (preset load, DAW state load, default reset, save). When undo/redo
    // navigation lands on or crosses such an entry, the engine's pinned snapshot moves to the most recent
    // anchor at or before the current position.
    bool is_pinned_snapshot_anchor = false;
};

static_assert(TriviallyCopyable<UndoableStep>);

// A single timeline of steps with a cursor on the current one. Undo and redo only move the cursor; the steps
// after it are the redoable ones. Steps are large, so nothing here copies one unless it has to.
struct UndoHistory {
    NON_COPYABLE(UndoHistory);

    UndoHistory(Allocator& a, u32 max_steps = k_undo_max_entries);
    ~UndoHistory();

    bool CanUndo() const;
    bool CanRedo() const;
    Optional<String> NextUndoName() const;
    Optional<String> NextRedoName() const;
    void Clear();

    // Recording is in 2 parts so that a step can be built in place: fill in every field of Pending(), then
    // call CommitPending(). A step whose snapshot matches the current one isn't added. Adding a step drops
    // the redoable ones.
    UndoableStep& Pending();
    void CommitPending();

    // Returns the step that has become current. It's valid until the next CommitPending().
    UndoableStep const& Undo();
    UndoableStep const& Redo();

    // The most recent pinned-snapshot anchor at or before the current step, or null if it's no longer in the
    // history.
    UndoableStep const* CurrentAnchor() const;

    UndoableStep& Step(u32 index);
    UndoableStep const& Step(u32 index) const;

    Allocator& allocator;
    u32 const max_steps;
    UndoableStep* slots {}; // max_steps + 1 of them, so that there's always a free one for Pending().
    u32 oldest_slot {};
    u32 size {}; // Includes the redoable steps.
    u32 cursor {}; // Number of steps up to and including the current one.
};
