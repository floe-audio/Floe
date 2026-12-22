// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "leak_detecting_allocator.hpp"

#include "base/diagnostics/logger.hpp"
#include "base/foundation/memory/allocators.hpp"
#include "base/foundation/universal_defs.hpp"

LeakDetectingAllocator::~LeakDetectingAllocator() {
    ArenaStartingFixed<1000> scratch_arena {Malloc::Instance()};
    for (auto& i : m_allocations) {
        if (!i.stack_trace)
            LogDebug({}, "ERROR: memory leak detected of {} bytes, no stacktrace available", i.data.size);
        else {
            LogDebug({},
                     "ERROR: memory leak detected of {} bytes, allocated at location:\n{}",
                     i.data.size,
                     StacktraceString(*i.stack_trace, scratch_arena, {.ansi_colours = true}));
        }
    }

    ASSERT_EQ(m_allocations.size, 0u);
}

Span<u8> LeakDetectingAllocator::DoAlloc(usize size, usize alignment) {
    auto const result = Malloc::Instance().AllocBytesOversized(size, alignment);
    {
        ScopedMutexLock const lock(m_lock);
        Append(m_allocations, {result, CurrentStacktrace().ReleaseValueOr({})});
    }
    FillMemory(result, 0xcd); // fill it with unusual data
    return result;
}

bool LeakDetectingAllocator::DoTryResizeInPlace(Span<u8> allocation, usize new_size) {
    if (!Malloc::Instance().TryResizeInPlace(allocation, new_size)) return false;
    ScopedMutexLock const lock(m_lock);
    for (auto& tracked : m_allocations)
        if (tracked.data.data == allocation.data) {
            tracked.data.size = new_size;
            return true;
        }
    PanicIfReached();
    return true;
}

void LeakDetectingAllocator::DoFree(Span<u8> allocation) {
    Malloc::Instance().Free(allocation);
    ScopedMutexLock const lock(m_lock);
    auto const removed = RemoveValueIf(m_allocations, [allocation](Allocation const& v) {
        return allocation.data == v.data.data;
    });
    ASSERT(removed != 0);
}
