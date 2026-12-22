// Copyright 2018-2024 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/container/span.hpp"
#include "base/foundation/error/error_code.hpp"
#include "base/foundation/memory/allocators.hpp"

struct ErrorWithPath {
    ErrorWithPath Clone(Allocator& alloc, CloneType clone_type) const {
        return {
            .path = path.Clone(alloc, clone_type),
            .error = error,
        };
    }

    String path;
    ErrorCode error;
};
