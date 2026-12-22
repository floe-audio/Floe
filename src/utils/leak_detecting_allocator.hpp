// Copyright 2018-2024 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/container/array_list.hpp"
#include "foundation/memory/allocators.hpp"
#include "foundation/universal_defs.hpp"
#include "os/threading.hpp"
#include "utils/debug/debug.hpp"

struct Allocation {
    Span<u8> data;
    Optional<StacktraceStack> stack_trace;
};

class LeakDetectingAllocator : public Allocator {
  public:
    ~LeakDetectingAllocator();

    Span<u8> DoAlloc(usize size, usize alignment) override;
    bool DoTryResizeInPlace(Span<u8> allocation, usize new_size) override;
    void DoFree(Span<u8> allocation) override;

  private:
    Mutex m_lock {};
    MallocArrayList<Allocation> m_allocations {};
};
