// Copyright 2024-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/memory/allocators.hpp"
#include "foundation/utils/linked_list.hpp"

#include "span.hpp"

// Makes string allocations reusable within an arena. The lifetime is managed by the arena, but you can
// (optionally) Clone/Free individual strings within that lifetime to avoid lots of reallocations. It avoids
// having make everything RAII ready (std C++ style).
struct PathPool {
    struct Path {
        MutableString buffer;
        Path* next {};
    };

    String Clone(String string, Allocator& arena, usize min_size = 64) {
        auto const path = ({
            Path* reusable = nullptr;
            Path* prev_free = nullptr;
            for (auto free_path = free_list; free_path != nullptr; free_path = free_path->next) {
                if (free_path->buffer.size >= string.size) {
                    SinglyLinkedListRemove(free_list, free_path, prev_free);
                    reusable = free_path;
                    break;
                }
                prev_free = free_path;
            }
            if (!reusable) {
                reusable = arena.NewUninitialised<Path>();
                reusable->buffer = arena.AllocateExactSizeUninitialised<char>(Max(string.size, min_size));
            }
            reusable;
        });

        SinglyLinkedListPrepend(used_list, path);
        CopyMemory(path->buffer.data, string.data, string.size);
        return {path->buffer.data, string.size};
    }

    // It is ok if the string is not in the pool.
    void Free(String string) {
        Path* prev = nullptr;
        for (auto path = used_list; path != nullptr; path = path->next) {
            if (path->buffer.data == string.data) {
                SinglyLinkedListRemove(used_list, path, prev);
                SinglyLinkedListPrepend(free_list, path);
                return;
            }
            prev = path;
        }
    }

    Path* used_list {};
    Path* free_list {};
};
