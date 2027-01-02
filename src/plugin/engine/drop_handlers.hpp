// Copyright 2027 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/misc.hpp"
#include "base/os/threading.hpp"

#include "shared/descriptors/constants.hpp"
#include "shared/sample_library/sample_library.hpp"
#include "shared/state/instrument.hpp"

// Three small features that let another program work with Floe using nothing but files:
// 1. Handler registration: a program says which kinds of file it can take.
// 2. Dropped files: files dropped on a layer that we can't open ourselves are copied to a folder for a
//    handler to pick up.
// 3. Messages: a program asks this instance to load an instrument or show some text.
//
// Linux only for now. Everything read from disk is untrusted.

struct Engine;

namespace drops {

constexpr s64 k_format_version = 1;
constexpr usize k_max_handlers = 4;
constexpr u32 k_max_files_per_drop = 32;
constexpr usize k_max_message_text_size = 300;
constexpr usize k_max_json_file_size = Kb(16);
constexpr f64 k_wake_interval_seconds = 3;
constexpr f64 k_give_up_seconds = 30;
constexpr f64 k_handlers_reread_interval_seconds = 5;
constexpr f64 k_folder_touch_interval_seconds = 60 * 60;
constexpr s128 k_stale_message_folder_ns = (s128)24 * 60 * 60 * 1'000'000'000;
constexpr usize k_max_waiting_drops = 8;

// 16 hex digits. IDs that we read can be longer, in which case they just never match one of ours.
using Id = BoundedString<32>;

Id MakeRandomId();

struct Handler {
    bool Accepts(String extension) const; // No dot, any case.

    BoundedString<128> id;
    BoundedString<64> name;
    BoundedString<1024> executable;
    BoundedArray<BoundedString<16>, 32> extensions; // Lowercase, no dot.
    u32 max_files = 1;
};

using HandlerList = BoundedArray<Handler, k_max_handlers>;

// Null if anything about it is wrong. expected_id is the file's name without its extension.
Optional<Handler> ParseHandlerRegistration(String json, String expected_id, Arena& scratch_arena);

// The part after the last dot, if it's short and only letters and digits. Empty otherwise.
String DroppedFileExtension(String path);

// The first handler, by ID, that takes every one of the files. The list must be sorted by ID.
Handler const* HandlerForFiles(Span<Handler const> handlers, Span<String const> paths);

struct DropFile {
    String file; // Name inside the drop's folder.
    String original_name;
};

struct DropDescription {
    String handler_id;
    Span<DropFile const> files;
    String floe_id;
    u8 layer_index;
};

ErrorCodeOr<void> WriteDropJson(Writer& writer, DropDescription const& drop);

enum class MessageType : u8 { LoadInstrument, ShowMessage };

struct Message {
    MessageType type;
    Optional<u8> layer_index; // Always set for LoadInstrument.
    Id drop_id; // Empty if the message isn't about a drop.

    // LoadInstrument
    BoundedString<400> library_file; // Relative to the Libraries folder, checked by IsSafeRelativePath.
    BoundedString<k_max_library_id_size> library_id;
    BoundedString<k_max_instrument_id_size> instrument_id;

    // ShowMessage
    BoundedString<k_max_message_text_size> text;
    bool offer_open;
};

// Null if we don't understand it.
Optional<Message> ParseMessage(String json, Arena& scratch_arena);

// A relative path of plain names: it can't lead outside the folder it's joined to, other than through links,
// which are checked separately.
bool IsSafeRelativePath(String path);

struct PendingDrop {
    Id drop_id;
    Handler handler;
    BoundedString<96> display_name;
    InstrumentId instrument_when_dropped {InstrumentType::None};
};

struct UserMessage {
    BoundedString<64> title;
    BoundedString<k_max_message_text_size> text;
    Optional<Handler> handler_to_open;
};

struct State {
    // Main thread.
    Array<Optional<PendingDrop>, k_num_layers> pending_drops {};
    Optional<UserMessage> message_for_gui {}; // The GUI takes it when it's open.
    Optional<Handler> handler_for_open_button {}; // For the message that the GUI is showing.

    // Any thread, guarded by the mutex.
    Mutex mutex {};
    HandlerList handlers {}; // Sorted by ID.
    struct DropJob;
    Arena job_arena {PageAllocator::Instance()};
    BoundedArray<DropJob*, k_max_waiting_drops> queued_jobs {};

    Atomic<bool> handlers_reread_requested {};

    // Polling thread.
    struct WaitingDrop {
        Id drop_id;
        decltype(Handler::executable) executable;
        TimePoint started;
        TimePoint last_wake;
    };
    bool initialised {};
    Id floe_id {};
    Arena path_arena {PageAllocator::Instance()};
    String drops_folder {};
    String messages_folder {}; // For all instances.
    String own_messages_folder {};
    String libraries_folder {};
    Optional<String> registration_folder {}; // Null where handlers aren't implemented.
    BoundedArray<WaitingDrop, k_max_waiting_drops> waiting_drops {};
    TimePoint last_handlers_read {};
    TimePoint last_folder_touch {};
};

// [main-thread]
HandlerList Handlers(State& state);

// Copies the files for the handler in the background and shows the layer as waiting. Replaces any drop that
// the layer is already waiting for.
void StartDrop(Engine& engine, Handler const& handler, Span<String const> paths, u8 layer_index);

// Brings the handler's window to the front.
void OpenHandler(Handler const& handler);

void Deinit(Engine& engine);

// [polling-thread]
void OnPollThread(Engine& engine);

} // namespace drops
