// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "undo.hpp"

#include "tests/framework.hpp"

UndoStepRing::UndoStepRing(Allocator& a, u32 cap) : allocator(a), capacity(cap) {
    auto const span = allocator.AllocateExactSizeUninitialised<UndoableStep>(capacity);
    items = span.data;
}

UndoStepRing::~UndoStepRing() {
    if (items) allocator.Free(Span<u8> {(u8*)items, capacity * sizeof(UndoableStep)});
}

void UndoStepRing::PushEvictOldest(UndoableStep const& entry) {
    if (size == capacity) {
        head = (head + 1) % capacity;
        --size;
    }
    items[(head + size) % capacity] = entry;
    ++size;
}

UndoableStep UndoStepRing::PopTop() {
    ASSERT(size);
    auto const result = items[(head + size - 1) % capacity];
    --size;
    return result;
}

UndoableStep const& UndoStepRing::Top() const {
    ASSERT(size);
    return items[(head + size - 1) % capacity];
}

UndoableStep& UndoStepRing::At(u32 i) {
    ASSERT(i < size);
    return items[(head + i) % capacity];
}

UndoableStep const& UndoStepRing::At(u32 i) const {
    ASSERT(i < size);
    return items[(head + i) % capacity];
}

void UndoStepRing::Clear() {
    head = 0;
    size = 0;
}

bool UndoHistory::CanUndo() const { return undo.Size() > 1; }
bool UndoHistory::CanRedo() const { return redo.Size(); }

Optional<String> UndoHistory::NextUndoName() const {
    if (!CanUndo()) return k_nullopt;
    return undo.Top().name.Items();
}

Optional<String> UndoHistory::NextRedoName() const {
    if (!CanRedo()) return k_nullopt;
    return redo.Top().name.Items();
}

void UndoHistory::Clear() {
    undo.Clear();
    redo.Clear();
}

void UndoHistory::Record(UndoableStep const& step) {
    if (undo.Size() && undo.Top().snapshot == step.snapshot) {
        if (step.is_pinned_snapshot_anchor) undo.At(undo.Size() - 1).is_pinned_snapshot_anchor = true;
        return;
    }
    undo.PushEvictOldest(step);
    redo.Clear();
}

UndoableStep UndoHistory::Undo() {
    ASSERT(CanUndo());
    auto const popped = undo.PopTop();
    redo.PushEvictOldest(popped);
    return undo.Top();
}

UndoableStep UndoHistory::Redo() {
    ASSERT(CanRedo());
    auto const popped = redo.PopTop();
    undo.PushEvictOldest(popped);
    return popped;
}

TEST_CASE(TestUndoStepRing) {
    UndoStepRing ring {tester.scratch_arena, 4};

    REQUIRE(!ring.Size());
    REQUIRE_EQ(ring.Size(), 0u);

    auto make = [](char c) {
        UndoableStep e {};
        AssignTruncating(e.name, String {&c, 1});
        return e;
    };

    SUBCASE("push/pop LIFO") {
        ring.PushEvictOldest(make('a'));
        ring.PushEvictOldest(make('b'));
        ring.PushEvictOldest(make('c'));
        REQUIRE_EQ(ring.Size(), 3u);
        REQUIRE_EQ(ring.Top().name.Items(), "c"_s);

        auto top = ring.PopTop();
        REQUIRE_EQ(top.name.Items(), "c"_s);
        REQUIRE_EQ(ring.Top().name.Items(), "b"_s);

        REQUIRE_EQ(ring.PopTop().name.Items(), "b"_s);
        REQUIRE_EQ(ring.PopTop().name.Items(), "a"_s);
        REQUIRE(!ring.Size());
    }

    SUBCASE("eviction at cap drops oldest") {
        ring.PushEvictOldest(make('a'));
        ring.PushEvictOldest(make('b'));
        ring.PushEvictOldest(make('c'));
        ring.PushEvictOldest(make('d'));
        REQUIRE_EQ(ring.Size(), 4u);
        REQUIRE_EQ(ring.At(0).name.Items(), "a"_s);

        ring.PushEvictOldest(make('e'));
        REQUIRE_EQ(ring.Size(), 4u);
        REQUIRE_EQ(ring.At(0).name.Items(), "b"_s);
        REQUIRE_EQ(ring.At(3).name.Items(), "e"_s);
        REQUIRE_EQ(ring.Top().name.Items(), "e"_s);

        ring.PushEvictOldest(make('f'));
        REQUIRE_EQ(ring.At(0).name.Items(), "c"_s);
        REQUIRE_EQ(ring.Top().name.Items(), "f"_s);
    }

    SUBCASE("clear") {
        ring.PushEvictOldest(make('a'));
        ring.PushEvictOldest(make('b'));
        ring.Clear();
        REQUIRE(!ring.Size());

        ring.PushEvictOldest(make('x'));
        REQUIRE_EQ(ring.At(0).name.Items(), "x"_s);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterUndoHistoryTests) { REGISTER_TEST(TestUndoStepRing); }
