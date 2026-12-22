// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/universal_defs.hpp"

template <usize k_size>
struct OpaqueHandle {
    template <typename T, typename Self>
    CopyConst<Self, T>& As(this Self&& self) {
        static_assert(sizeof(T) == k_size);
        static_assert(alignof(T) <= __alignof__(data));
        return *(CopyConst<Self, T>*)(void const*)self.data;
    }
    alignas(8) u8 data[k_size];
};
