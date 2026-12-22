// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "undo.hpp"

#include "base/testing/test_framework.hpp"

UndoHistory::UndoHistory(Allocator& a, u32 max_steps)
    : allocator(a)
    , max_steps(max_steps)
    , slots(a.Alloc<UndoableStep>(max_steps + 1).data) {
    ASSERT(max_steps);
}

UndoHistory::~UndoHistory() {
    if (slots) allocator.Free(Span<u8> {(u8*)slots, (max_steps + 1) * sizeof(UndoableStep)});
}

UndoableStep& UndoHistory::Step(u32 index) {
    ASSERT(index < size);
    return slots[(oldest_slot + index) % (max_steps + 1)];
}

UndoableStep const& UndoHistory::Step(u32 index) const {
    ASSERT(index < size);
    return slots[(oldest_slot + index) % (max_steps + 1)];
}

bool UndoHistory::CanUndo() const { return cursor > 1; }
bool UndoHistory::CanRedo() const { return cursor < size; }

Optional<String> UndoHistory::NextUndoName() const {
    if (!CanUndo()) return k_nullopt;
    return Step(cursor - 1).name.Items();
}

Optional<String> UndoHistory::NextRedoName() const {
    if (!CanRedo()) return k_nullopt;
    return Step(cursor).name.Items();
}

void UndoHistory::Clear() {
    oldest_slot = 0;
    size = 0;
    cursor = 0;
}

UndoableStep& UndoHistory::Pending() {
    ASSERT(size <= max_steps);
    return slots[(oldest_slot + size) % (max_steps + 1)];
}

void UndoHistory::CommitPending() {
    auto const& pending = Pending();

    if (cursor) {
        auto& current = Step(cursor - 1);
        if (current.snapshot == pending.snapshot) {
            if (pending.is_pinned_snapshot_anchor) current.is_pinned_snapshot_anchor = true;
            return;
        }
    }

    if (cursor != size) {
        // The pending slot is after the redoable steps, so it has to move down to replace them.
        Step(cursor) = pending;
        size = cursor;
    }
    ++size;
    cursor = size;

    if (size > max_steps) {
        oldest_slot = (oldest_slot + 1) % (max_steps + 1);
        --size;
        --cursor;
    }
}

UndoableStep const& UndoHistory::Undo() {
    ASSERT(CanUndo());
    --cursor;
    return Step(cursor - 1);
}

UndoableStep const& UndoHistory::Redo() {
    ASSERT(CanRedo());
    ++cursor;
    return Step(cursor - 1);
}

UndoableStep const* UndoHistory::CurrentAnchor() const {
    for (auto index = cursor; index > 0; --index) {
        auto const& step = Step(index - 1);
        if (step.is_pinned_snapshot_anchor) return &step;
    }
    return nullptr;
}

TEST_CASE(TestUndoHistory) {
    UndoHistory history {tester.scratch_arena, 4};

    // Steps are told apart by their snapshot, so each name gets its own.
    auto const record = [&](char c, bool is_pinned_snapshot_anchor = false) {
        auto& step = history.Pending();
        step = {};
        AssignTruncating(step.name, String {&c, 1});
        step.snapshot.param_values[0] = (f32)c;
        step.is_pinned_snapshot_anchor = is_pinned_snapshot_anchor;
        history.CommitPending();
    };

    SUBCASE("empty") {
        CHECK(!history.CanUndo());
        CHECK(!history.CanRedo());
        CHECK(!history.NextUndoName());
        CHECK(!history.NextRedoName());
        CHECK(!history.CurrentAnchor());
    }

    SUBCASE("the first step can't be undone") {
        record('a');
        CHECK(!history.CanUndo());
        CHECK(!history.CanRedo());
    }

    SUBCASE("undo and redo walk the timeline") {
        record('a');
        record('b');
        record('c');
        REQUIRE(history.CanUndo());
        CHECK_EQ(*history.NextUndoName(), "c"_s);
        CHECK(!history.CanRedo());

        CHECK_EQ(history.Undo().name.Items(), "b"_s);
        CHECK_EQ(*history.NextUndoName(), "b"_s);
        CHECK_EQ(*history.NextRedoName(), "c"_s);

        CHECK_EQ(history.Undo().name.Items(), "a"_s);
        CHECK(!history.CanUndo());
        CHECK_EQ(*history.NextRedoName(), "b"_s);

        CHECK_EQ(history.Redo().name.Items(), "b"_s);
        CHECK_EQ(history.Redo().name.Items(), "c"_s);
        CHECK(!history.CanRedo());
    }

    SUBCASE("recording after an undo drops the redoable steps") {
        record('a');
        record('b');
        record('c');
        history.Undo();
        history.Undo();
        record('d');
        CHECK(!history.CanRedo());
        CHECK_EQ(*history.NextUndoName(), "d"_s);
        CHECK_EQ(history.Undo().name.Items(), "a"_s);
        CHECK_EQ(history.Redo().name.Items(), "d"_s);
    }

    SUBCASE("a step matching the current one isn't added") {
        record('a');
        record('b');
        record('b');
        CHECK_EQ(history.size, 2u);

        SUBCASE("and keeps the redoable steps") {
            history.Undo();
            record('a');
            REQUIRE(history.CanRedo());
            CHECK_EQ(history.Redo().name.Items(), "b"_s);
        }

        SUBCASE("but still marks the current one as an anchor") {
            CHECK(!history.CurrentAnchor());
            record('b', true);
            CHECK_EQ(history.size, 2u);
            REQUIRE(history.CurrentAnchor());
            CHECK_EQ(history.CurrentAnchor()->name.Items(), "b"_s);
        }
    }

    SUBCASE("the oldest steps are evicted when full") {
        for (auto const c : "abcdefg"_s)
            record(c);
        CHECK_EQ(history.size, 4u);
        CHECK_EQ(history.Step(0).name.Items(), "d"_s);
        CHECK_EQ(*history.NextUndoName(), "g"_s);

        CHECK_EQ(history.Undo().name.Items(), "f"_s);
        CHECK_EQ(history.Undo().name.Items(), "e"_s);
        CHECK_EQ(history.Undo().name.Items(), "d"_s);
        CHECK(!history.CanUndo());

        record('h');
        CHECK_EQ(history.size, 2u);
        CHECK_EQ(history.Undo().name.Items(), "d"_s);
    }

    SUBCASE("the current anchor is the most recent one at or before the cursor") {
        record('a', true);
        record('b');
        record('c', true);
        CHECK_EQ(history.CurrentAnchor()->name.Items(), "c"_s);
        history.Undo();
        CHECK_EQ(history.CurrentAnchor()->name.Items(), "a"_s);
        history.Redo();
        CHECK_EQ(history.CurrentAnchor()->name.Items(), "c"_s);
    }

    SUBCASE("clear") {
        record('a');
        record('b');
        history.Clear();
        CHECK(!history.CanUndo());
        record('x');
        CHECK_EQ(history.Step(0).name.Items(), "x"_s);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterUndoHistoryTests) { REGISTER_TEST(TestUndoHistory); }
