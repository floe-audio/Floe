// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/filesystem.hpp"
#include "base/os/misc.hpp"

// Preferences are stored in the INI file format.
//
// This is for anything we want to persist between sessions, e.g. window size, extra library folders, etc.
//
// Primarily, preferences are controlled by the user through the GUI. However, we also support users manually
// editing the preferences file. We use a directory watcher and a diff algorithm to detect changes to the file
// and update the preferences accordingly. This is also necessary in the case that there are multiple
// processes running Floe at the same time (this can happen in some DAWs).
//
// The keys that Floe uses, and their types, defaults and limits, are in preference_descriptors.hpp. The file
// can contain anything though, so values have to be validated when they're read. Keys that we don't know are
// kept: they might be from a newer version.
//
// We want preferences to be both forwards and backwards compatible because sometimes multiple versions of
// Floe can be installed at the same type (for example, when using multiple plugin folders, DAWs can sometimes
// load the plugin from either version). This isn't a common scenario but it's one that can sometimes occur.
// We want both old and new versions of Floe to be able to read and write the preferences file without losing
// any data.
//
// INI is not a strict format. These are our specific rules:
// - 'key = value\n' syntax. Spaces or tabs around the = are ignored.
// - Key and value must be on the same line.
// - There's no escaping of special characters.
// - There's no quoting of strings.
// - The same key can appear multiple times with different values, in which case the same key has multiple
//   values (an array). These values are unordered. Duplicate values for the same key are ignored.
// - Keys and sections must be <= k_max_key_size long.
// - Sections are in square brackets on line of their own: [Section Name].
// - Comments are lines starting with a semicolon.
// - We don't enforce a format for keys, but prefer keys-with-dashes.
//
// Preferences are kept in a hash table. The key is a string/int or a section + key string/int pair. The value
// is a linked list. You can loop over the table to get all the key-value pairs.

namespace prefs {

constexpr usize k_max_file_size = Mb(1); // We neither read nor write anything this big.
constexpr usize k_max_key_size = 50; // also for sections
constexpr f64 k_file_watcher_poll_interval_seconds = 1;
constexpr f64 k_file_write_retry_interval_seconds = 10;

enum class ValueType : u8 {
    String,
    Int,
    Bool,
};

using ValueUnion = TaggedUnion<ValueType,
                               TypeAndTag<String, ValueType::String>,
                               TypeAndTag<s64, ValueType::Int>,
                               TypeAndTag<bool, ValueType::Bool>>;

struct Value : ValueUnion {
    bool operator==(ValueUnion const& v) const { return (ValueUnion const&)*this == v; }
    Value* next {};
};

enum class KeyValueType : u8 {
    String,
    Int,
};

using KeyValueUnion =
    TaggedUnion<KeyValueType, TypeAndTag<String, KeyValueType::String>, TypeAndTag<s64, KeyValueType::Int>>;

struct SectionedKey {
    bool operator==(SectionedKey const& other) const = default;
    String section;
    KeyValueUnion key;
};

// NOTE: GlobalString and GlobalInt could be combined and stored using KeyValueUnion, but it makes the API a
// little less ergonomic because we'd then have to explicitly specify the KeyValueUnion type when creating a
// key, rather than just String or s64.
enum class KeyType : u8 { GlobalString, GlobalInt, Sectioned };

// Our HashTable implementation currently requires keys to be default constructible.
constexpr auto TaggedUnionDefaultValue(KeyType) { return ""_s; }

using Key = TaggedUnion<KeyType,
                        TypeAndTag<String, KeyType::GlobalString>,
                        TypeAndTag<s64, KeyType::GlobalInt>,
                        TypeAndTag<SectionedKey, KeyType::Sectioned>>;

ErrorCodeOr<void> CustomValueToString(Writer& writer, Key const& key, FormatOptions options);
ErrorCodeOr<void> CustomValueToString(Writer& writer, ValueUnion const& key, FormatOptions options);
u64 HashKey(Key const& key);

using PreferencesTable = HashTable<Key, Value*, HashKey>;

PreferencesTable ParsePreferencesFile(String file_data, Arena& arena);
PreferencesTable ParseLegacyPreferencesFile(String file_data, Arena& arena);

// Invokes the callback for each 'key = value' line, in the order of the file. The value is nullopt if there's
// nothing after the '='. Strings point into file_data.
void ForEachKeyValueLine(String file_data,
                         FunctionRef<void(Key const& key, Optional<ValueUnion> const& value)> callback);

Key CloneKey(Key const& key, Arena& arena);

struct ReadResult {
    String file_data;
    s128 file_last_modified {};
};
ErrorCodeOr<ReadResult> ReadEntirePreferencesFile(String path, Arena& arena);

// A line that someone has probably typed by mistake. Keys that we don't know aren't problems: they might be
// from a newer version of Floe.
struct FileProblem {
    enum class Type : u8 {
        InvalidValue, // The value is ignored, or is changed to be in range.
        MisplacedKey, // It belongs at the top of the file but is in a section, where it does nothing.
    };
    Type type;
    Key key; // For MisplacedKey, this includes the section that it's wrongly in.
};

enum class FileEditType : u8 {
    SetKey, // Replaces all of the key's values.
    AddValue,
    RemoveValue,
    RemoveKey, // The value is unused.
};

struct FileEdit {
    FileEditType type;
    Key key;
    ValueUnion value {false};
};

// Changes only the lines that the edits are about. Everything else is kept exactly as it was: comments, blank
// lines, ordering, and lines that we don't understand.
String ApplyEditsToFileData(String file_data, Span<FileEdit const> edits, Arena& arena);

ErrorCodeOr<void> WritePreferencesTable(PreferencesTable const& table, Writer& writer);
ErrorCodeOr<void> WritePreferencesFile(PreferencesTable const& table,
                                       String path,
                                       Optional<s128> set_last_modified = NanosecondsSinceEpoch());
// Any thread.
ErrorCodeOr<void> WritePreferencesFileData(String data, String path, Optional<s128> set_last_modified);

// NOTE: you shouldn't trust the values you get from any of the Lookup functions. They could be manually
// modified in the file, or they could be from a different version of Floe that had different uses of the same
// key. Therefore, you should always validate the values before using them.

// These functions assume that the key has a single value (or no value). If you want to lookup multiple
// values, then use LookupValues.
Optional<s64> LookupInt(PreferencesTable const& table, Key const& key);
Optional<bool> LookupBool(PreferencesTable const& table, Key const& key);
Optional<String> LookupString(PreferencesTable const& table, Key const& key);

// Can return null. Value is an intrusive linked list. Iterate through it using 'next'.
// The order of values is always undefined. There's guaranteed to not be duplicate values for a key.
Value const* LookupValues(PreferencesTable const& table, Key const& key);

// Invokes 'callback(leaf)' for every section named "<prefix>.<leaf>", where 'leaf' is everything after the
// prefix and its dot (so "a.b.c" under prefix "a" yields "b.c"). Useful for storing a list of records under a
// shared dotted section prefix, where the leaf is each record's id. The callback may be invoked more than
// once for the same section (once per key in it); handle duplicates yourself if that matters.
PUBLIC void ForEachSubsectionLeaf(PreferencesTable const& table, String prefix, auto&& callback) {
    for (auto const [key, _, _] : table) {
        auto const sectioned = key.template TryGet<SectionedKey>();
        if (!sectioned) continue;
        auto const section = sectioned->section;
        if (section.size <= prefix.size + 1) continue;
        if (section[prefix.size] != '.') continue;
        if (section.SubSpan(0, prefix.size) != prefix) continue;
        callback(section.SubSpan(prefix.size + 1));
    }
}

// Values that don't fit are dropped.
template <typename Type, usize k_size>
PUBLIC void ValuesToArray(Value const* value_list, BoundedArray<Type, k_size>& array) {
    for (auto value = value_list; value; value = value->next)
        if (auto const v = value->TryGet<Type>())
            if (!Contains(array, *v)) AppendOrDrop(array, *v);
}

template <typename Type>
PUBLIC void ValuesToArray(Value const* value_list, ArrayList<Type>& array, Allocator& allocator) {
    for (auto value = value_list; value; value = value->next)
        if (auto const v = value->TryGet<Type>()) AppendIfNotAlreadyThere(array, allocator, *v);
}

// Values that don't fit are dropped.
template <typename Type, usize k_size>
PUBLIC void LookupValues(PreferencesTable const& table, Key const& key, BoundedArray<Type, k_size>& array) {
    Clear(array);
    if (auto v = LookupValues(table, key)) ValuesToArray(v, array);
}

template <typename Type>
PUBLIC void
LookupValues(PreferencesTable const& table, Key const& key, ArrayList<Type>& array, Allocator& allocator) {
    Clear(array);
    if (auto v = LookupValues(table, key)) ValuesToArray(v, array, allocator);
}

template <typename Type, usize k_size>
PUBLIC BoundedArray<Type, k_size> LookupValues(PreferencesTable const& table, Key const& key) {
    BoundedArray<Type, k_size> result;
    LookupValues(table, key, result);
    return result;
}

// =================================================================================================
// Higher-level API
// =================================================================================================

// Validators are functions that validator or constrain a value. Returns true if value is valid.
// If false, the value will be replaced with the default value. 'value' is a reference, you can modify
// it and return true if you want to keep the value.
using IntValidator = TrivialFixedSizeFunction<32, bool(s64& value)>;
using StringValidator = TrivialFixedSizeFunction<32, bool(String& value)>;

// Information for validating and constraining individual values.
// Can't be constexpr sadly because of the TaggedUnion and validators.
// Primarily used for single-value keys, however, you can use it for multi-value keys validation too. In that
// case, default_value is not really a default value, but instead a special indicator that the value does not
// pass validation.
struct Descriptor {
    struct IntRequirements {
        IntValidator validator {}; // optional
    };

    struct StringRequirements {
        StringValidator validator {}; // optional
    };

    using ValueRequirements = TaggedUnion<ValueType,
                                          TypeAndTag<IntRequirements, ValueType::Int>,
                                          TypeAndTag<StringRequirements, ValueType::String>>;

    Key key;
    ValueRequirements value_requirements;
    ValueUnion default_value;
    String gui_label;
    String long_description;
};

struct ValidateResult {
    ValueUnion value;
    bool is_default; // Saves you from having to do a comparison with the default value.
};

// Returns the valid, constrained value or the default value if not. In a multi-value setting the default
// value means the value is invalid.
ValidateResult ValidatedOrDefault(ValueUnion const& value, Descriptor const& descriptor);

// Looks up the single value, if it exists and validates it, otherwise returns the default value.
// Guaranteed to return the value in the correct type.
ValidateResult GetValue(PreferencesTable const& table, Descriptor const& descriptor);
bool GetBool(PreferencesTable const& table, Descriptor const& descriptor);
s64 GetInt(PreferencesTable const& table, Descriptor const& descriptor);
String GetString(PreferencesTable const& table, Descriptor const& descriptor);

// Fills 'out' with valid values matching the descriptor. Returns the number of values written.
usize GetValues(PreferencesTable const& table, Descriptor const& descriptor, Span<ValueUnion> out);
usize GetValues(PreferencesTable const& table, Descriptor const& descriptor, Span<bool> out);
usize GetValues(PreferencesTable const& table, Descriptor const& descriptor, Span<s64> out);
usize GetValues(PreferencesTable const& table, Descriptor const& descriptor, Span<String> out);

template <typename Type, usize k_size>
PUBLIC BoundedArray<Type, k_size> GetValues(PreferencesTable const& table, Descriptor const& descriptor) {
    BoundedArray<Type, k_size> result;
    result.size = k_size;
    result.size = GetValues(table, descriptor, result);
    return result;
}

// If the key doesn't match the descriptor, returns nullopt. Else it returns the validated, constrained, or
// default value. Useful inside the on_change callback.
Optional<ValueUnion> Match(Key const& key, Value const* value_list, Descriptor const& descriptor);
Optional<bool> MatchBool(Key const& key, Value const* value_list, Descriptor const& descriptor);
Optional<s64> MatchInt(Key const& key, Value const* value_list, Descriptor const& descriptor);
Optional<String> MatchString(Key const& key, Value const* value_list, Descriptor const& descriptor);

Optional<usize>
MatchValues(Key const& key, Value const* value_list, Descriptor const& descriptor, Span<ValueUnion> out);
Optional<usize>
MatchValues(Key const& key, Value const* value_list, Descriptor const& descriptor, Span<bool> out);
Optional<usize>
MatchValues(Key const& key, Value const* value_list, Descriptor const& descriptor, Span<String> out);
Optional<usize>
MatchValues(Key const& key, Value const* value_list, Descriptor const& descriptor, Span<s64> out);

// Edited over time.
struct Preferences : PreferencesTable {
    Arena arena {PageAllocator::Instance()};
    PathPool path_pool {};

    // Where the file is read from and saved to. Set by Init: the first of its possible paths.
    String path {};
    Value* free_values {};

    // We use track the last modified time so we can detect if the file has been changed externally or by our
    // own write operation.
    s128 last_known_file_modified_time {};
    bool write_to_file_needed {};

    // What's changed since the last write. We save these rather than the whole table so that we don't undo
    // changes made to the file by other processes or by hand. The strings are in the path_pool.
    ArrayList<FileEdit> unsaved_edits {};

    // Between TakeFileWriteIfNeeded and OnFileWriteFinished.
    bool write_in_progress {};

    // Checks that we only save keys that are documented: those in preference_descriptors.hpp.
    bool only_known_keys {};

    // Found the last time the file was loaded, less any that have since been fixed by changing the value.
    Arena file_problems_arena {PageAllocator::Instance()};
    Span<FileProblem> file_problems {};
    u32 file_problems_version {}; // Increments when file_problems changes.

    // Set while the file exists but can't be read. We don't write in this state because we'd be replacing the
    // user's preferences with defaults. PollForExternalChanges retries the read.
    Optional<ErrorCode> read_error {};

    // Set while there are changes that we failed to write. The write is retried.
    Optional<ErrorCode> write_error {};
    TimePoint last_write_error_time {};

    // If value is null it means the key was removed. Also remember Value is a linked list if you are
    // expecting multiple values.
    TrivialFixedSizeFunction<8, void(Key const& key, Value const* value_list)> on_change {};

    // Watcher
    Arena watcher_scratch {PageAllocator::Instance()};
    Arena watcher_arena {PageAllocator::Instance()};
    Optional<DirectoryWatcher> watcher;
    TimePoint last_watcher_poll_time {};
};

struct SetValueOptions {
    bool clone_key_string {};
    bool dont_send_on_change_event {};
    bool dont_mark_as_changed {};
    bool overwrite_only {}; // do nothing if the key doesn't exist already
};

// The value will be allocated in the arena/path_pool (the string is cloned).
// Sets the value of key to the single value 'value'. If the key already has any values, they will be
// replaced.
void SetValue(Preferences& preferences,
              Key const& key,
              ValueUnion const& value,
              SetValueOptions options = {});
void SetValue(Preferences& preferences,
              Descriptor const& descriptor,
              ValueUnion const& value,
              SetValueOptions options = {});

// Same as SetValue in all ways, except instead of replacing all/eny values, this logic is used: if the key
// already has value(s), each value will be compared to the new value; if the new value matches any of the
// existing values, nothing will be added.
bool AddValue(Preferences& preferences,
              Key const& key,
              ValueUnion const& value,
              SetValueOptions options = {});
void AddValue(Preferences& preferences,
              Descriptor const& descriptor,
              ValueUnion const& value,
              SetValueOptions options = {});

struct RemoveValueOptions {
    bool dont_send_on_change_event {};
    bool dont_mark_as_changed {};
};

// The value will be compared to all values for the given key, if it matches it will be removed.
// If the last value is removed, the key will be removed.
bool RemoveValue(Preferences& preferences,
                 Key const& key,
                 ValueUnion const& value,
                 RemoveValueOptions options = {});

// Removes every value that validates to 'value'. Stored text that the validator would normalise (a
// hand-edited file for example) is matched by its normalised form.
bool RemoveValue(Preferences& preferences,
                 Descriptor const& descriptor,
                 ValueUnion const& value,
                 RemoveValueOptions options = {});

// Remove key and all values associated with it.
void Remove(Preferences& preferences, Key const& key, RemoveValueOptions options = {});

struct ReplaceOptions {
    // Whether keys in the exsiting preferences should be removed if they don't exist in the new table. Keys
    // that do exist in the new table always entirely replace all existing values.
    bool remove_keys_not_in_new_table {};
};

// Entirely replaces the preferences table with a new one. Doesn't mark anything as needing saving. Emits
// minimal on_change notifications for all keys/value that have changed.
void ReplacePreferences(Preferences& preferences,
                        PreferencesTable const& new_table,
                        ReplaceOptions options = {});

// Inits the object. Reads and parses the file. possible_paths should be sorted in order of preference. The
// first is the most preferred, and is where changes are saved. Returns the index of the path that was used,
// or nullopt if no path was used.
// If the first path exists but can't be read then no path is used, and read_error is set.
Optional<usize> Init(Preferences& preferences, Span<String const> possible_paths);
void Deinit(Preferences& preferences);

struct FileWrite {
    Span<FileEdit const> edits {};
    String data_for_new_file {}; // All preferences, used if the file doesn't exist.
    String path {};
    Arena* arena {};
    s128 last_modified_ns {};
    s128 previous_last_modified_ns {};
};

struct FileWriteResult {
    // The file's new contents, if it had been changed by something else since we last read it.
    Optional<String> merged_data {};
};

bool FileWriteNeeded(Preferences const& preferences);
bool FileWriteDue(Preferences const& preferences); // FileWriteNeeded, but waits between retries.

// Takes the unsaved changes if FileWriteNeeded, so the file can be written on another thread. The arena holds
// the request and the result. It must not be used by anything else during PerformFileWrite.
Optional<FileWrite> TakeFileWriteIfNeeded(Preferences& preferences, Arena& arena);

// Any thread. Reads the file, applies our changes to it, and replaces it. There's no lock between processes:
// if another one replaces the file in the moment between our read and our write, its change is lost.
ErrorCodeOr<FileWriteResult> PerformFileWrite(FileWrite const& write);

// Call with the result of every PerformFileWrite, on the thread that owns the preferences.
void OnFileWriteFinished(Preferences& preferences,
                         FileWrite const& write,
                         ErrorCodeOr<FileWriteResult> const& outcome);

void WriteIfNeeded(Preferences& preferences);

// There might not be a file, if nothing has been changed from its default.
void CreateFileIfNeeded(Preferences& preferences);

struct PollForExternalChangesOptions {
    bool ignore_rate_limiting {};
};

void PollForExternalChanges(Preferences& preferences, PollForExternalChangesOptions options = {});

} // namespace prefs
