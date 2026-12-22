// Copyright 2018-2024 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/diagnostics/debug.hpp"
#include "base/foundation/container/array_list.hpp"
#include "base/foundation/memory/allocators.hpp"
#include "base/foundation/universal_defs.hpp"
#include "base/os/threading.hpp"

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
