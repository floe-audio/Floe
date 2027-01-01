// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/threading.hpp"

// Goals of this class:
// - Storage for errors that are designed to be displayed to the user.
// - Reader thread (UI thread) can iterate over them with minimal locking.
// - Can be passed to any system in the codebase where they can use it on background threads.
// - Errors have IDs allowing for systems to remove errors if they are no longer relevant.
// - Filling in an error is not done under a lock. Writers can take their time to construct comprehensive
//   error information.
// - Errors can be updated - also not under a lock.
//
// Example:
//
// Writer:
//   auto const my_error_id = HashMultiple(Array {"my-system", filepath});
//
//   if (success) {
//       error_notifications.RemoveError(my_error_id);
//   } else if (auto err = error_notifications.BeginWriteError(id)) {
//       DEFER { error_notifications.EndWriteError(*err); };
//       FormatAdvanceTruncating(err->title,"{}", blah);
//       //...
//   }
//
// Reader:
//   error_notifications.ForEach([&](ThreadsafeErrorNotifications2::Item const& item) {
//      // .. display item on GUI
//   })

struct ThreadsafeErrorNotifications {
    static constexpr u64 k_empty_id = 0;

    // We use the top bit of the ID to signal that the item is being modified.
    static constexpr u64 k_being_modified_bit = 1ull << 63;

    struct Item {
        Atomic<u64> id; // private
        BoundedString<64> title;
        BoundedString<512> message;
        Optional<ErrorCode> error_code;
    };

    static u64 ClearSpecialBits(u64 id) {
        // IDs mustn't have the special bits.
        id &= ~k_being_modified_bit;
        return id;
    }

    // Writer thread.
    // Finds or creates an item with the given id.
    // Must NOT be called with the same id whilst already 'begun'. You must call EndWriteError unless it
    // returns null.
    Item* BeginWriteError(u64 id);

    // Writer thread.
    // Commits the error item, and logs its title and error code. Don't put personal information such as file
    // paths in the title: it belongs in the message, which isn't logged.
    static void EndWriteError(Item& item);

    // Writer thread.
    bool RemoveError(u64 id);

    static bool ItemReadable(u64 id) {
        if (id == k_empty_id) return false;
        if (id & k_being_modified_bit) return false;
        return true;
    }

    enum class ItemIterationResult : u8 {
        Continue,
        Stop,
        Remove,
    };

    // Reader thread.
    void ForEach(FunctionRef<ItemIterationResult(Item const&)> func);

    bool HasErrors();

    Mutex mutex {};
    Array<Item, 20> items {};
};
