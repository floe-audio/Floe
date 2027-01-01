// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "preferences.hpp"

#include "base/diagnostics/logger.hpp"
#include "base/json/json_reader.hpp"
#include "base/os/filesystem.hpp"
#include "base/os/misc.hpp"
#include "base/testing/test_framework.hpp"

#include "shared/app/common_errors.hpp"
#include "shared/descriptors/param_descriptors.hpp"
#include "shared/descriptors/preference_descriptors.hpp"

#include "error_reporting.hpp"

namespace prefs {

static bool IsKeyValid(String key) {
    if (key.size == 0) return false;
    if (key.size > k_max_key_size) return false;
    return true;
}

static bool IsKeyValid(Key const& key) {
    switch (key.tag) {
        case KeyType::GlobalString: return IsKeyValid(key.Get<String>());
        case KeyType::GlobalInt: return true;
        case KeyType::Sectioned: {
            auto const k = key.Get<SectionedKey>();
            if (!IsKeyValid(k.section)) return false;
            switch (k.key.tag) {
                case KeyValueType::String: return IsKeyValid(k.key.Get<String>());
                case KeyValueType::Int: return true;
            }
        }
    }
    PanicIfReached();
    return false;
}

u64 HashKey(Key const& key) {
    switch (key.tag) {
        case KeyType::GlobalString: return HashFnv1a(key.Get<String>());
        case KeyType::GlobalInt: return HashFnv1a(key.Get<s64>());
        case KeyType::Sectioned: {
            auto const k = key.Get<SectionedKey>();
            auto hash = HashInitFnv1a();
            HashUpdateFnv1a(hash, k.section);
            switch (k.key.tag) {
                case KeyValueType::String: HashUpdateFnv1a(hash, k.key.Get<String>()); break;
                case KeyValueType::Int: HashUpdateFnv1a(hash, k.key.Get<s64>()); break;
            }
            return hash;
        }
    }
    PanicIfReached();
    return 0;
}

ErrorCodeOr<void> CustomValueToString(Writer& writer, ValueUnion const& key, FormatOptions options) {
    switch (key.tag) {
        case ValueType::String: return ValueToString(writer, key.Get<String>(), options);
        case ValueType::Int: return ValueToString(writer, key.Get<s64>(), options);
        case ValueType::Bool: return ValueToString(writer, key.Get<bool>(), options);
    }
    return k_success;
}

ErrorCodeOr<void> CustomValueToString(Writer& writer, Key const& key, FormatOptions options) {
    switch (key.tag) {
        case KeyType::GlobalString: return ValueToString(writer, key.Get<String>(), options);
        case KeyType::GlobalInt: return ValueToString(writer, key.Get<s64>(), options);
        case KeyType::Sectioned: {
            auto const k = key.Get<SectionedKey>();
            Array<char, 32> int_key_buffer;
            String key_str {};
            switch (k.key.tag) {
                case KeyValueType::String: key_str = k.key.Get<String>(); break;
                case KeyValueType::Int:
                    key_str = {int_key_buffer.data, IntToString(k.key.Get<s64>(), int_key_buffer.data)};
                    break;
            }

            auto const size = 1 + k.section.size + 2 + key_str.size;
            TRY(PadToRequiredWidthIfNeeded(writer, options, size));
            TRY(writer.WriteChars("["));
            TRY(ValueToString(writer, k.section, options));
            TRY(writer.WriteChars("]."));
            TRY(ValueToString(writer, key_str, options));
            return k_success;
        }
    }
}

struct FileLine {
    enum class Type : u8 { Ignored, SectionHeader, KeyValue };
    String text {}; // Without the line ending.
    Type type {};
    String section {}; // SectionHeader only.
    Key key {""_s}; // KeyValue only.
    String value_text {}; // KeyValue only. Points into text. Can be empty.
};

static FileLine ParseLine(String text, Optional<String> current_section) {
    FileLine result {.text = text};

    auto const line = WhitespaceStrippedStart(text);
    if (line.size == 0 || line[0] == ';') return result;

    if (line[0] == '[') {
        auto maybe_section = WhitespaceStrippedEnd(line);
        if (Last(maybe_section) == ']') {
            maybe_section.RemovePrefix(1);
            maybe_section.RemoveSuffix(1);
            if (IsKeyValid(maybe_section)) {
                result.type = FileLine::Type::SectionHeader;
                result.section = maybe_section;
                return result;
            }
        }
    }

    auto const equals = Find(line, '=');
    if (!equals) return result;

    auto const key = WhitespaceStrippedEnd(line.SubSpan(0, *equals));
    if (!IsKeyValid(key)) return result;

    auto const key_int = ParseInt(key, ParseIntBase::Decimal);
    if (current_section) {
        result.key = SectionedKey {*current_section, key};
        if (key_int) result.key = SectionedKey {*current_section, *key_int};
    } else {
        result.key = key;
        if (key_int) result.key = (s64)*key_int;
    }

    result.type = FileLine::Type::KeyValue;
    result.value_text = WhitespaceStrippedEnd(WhitespaceStrippedStart(line.SubSpan(*equals + 1)));
    return result;
}

static ValueUnion ParseValue(Key const& key, String value_text) {
    // Otherwise a name such as "123" or "true" wouldn't be a string.
    if (auto const info = FindPreferenceInfo(key))
        if (info->type == PreferenceType::Text || info->type == PreferenceType::Path) return value_text;

    if (IsEqualToCaseInsensitiveAscii(value_text, "true"_s)) return true;
    if (IsEqualToCaseInsensitiveAscii(value_text, "false"_s)) return false;
    usize num_chars_read = {};
    if (auto const v = ParseInt(value_text, ParseIntBase::Decimal, &num_chars_read, false);
        v && num_chars_read == value_text.size)
        return (s64)*v;
    return value_text;
}

void ForEachKeyValueLine(String file_data,
                         FunctionRef<void(Key const& key, Optional<ValueUnion> const& value)> callback) {
    Optional<String> section {};
    for (auto const text : SplitIterator {.whole = file_data, .token = '\n', .skip_consecutive = true}) {
        auto const line = ParseLine(text, section);
        switch (line.type) {
            case FileLine::Type::Ignored: break;
            case FileLine::Type::SectionHeader: section = line.section; break;
            case FileLine::Type::KeyValue: {
                Optional<ValueUnion> value {};
                if (line.value_text.size) value = ParseValue(line.key, line.value_text);
                callback(line.key, value);
                break;
            }
        }
    }
}

PreferencesTable ParsePreferencesFile(String file_data, Arena& arena) {
    if (file_data.size == 0) return {};
    ASSERT(arena.ContainsPointer((u8 const*)file_data.data));

    DynamicHashTable<Key, Value*, HashKey> table {arena, 24};

    ForEachKeyValueLine(file_data, [&](Key const& key, Optional<ValueUnion> const& parsed_value) {
        if (!parsed_value) return;

        // We don't need to clone strings because we've asserted they're already in the arena.
        auto const value = arena.New<Value>(*parsed_value);

        if (auto v = table.Find(key)) {
            bool already_present = false;
            for (auto existing_value = *v; existing_value; existing_value = existing_value->next)
                if (*existing_value == *value) {
                    already_present = true;
                    break;
                }
            if (!already_present) SinglyLinkedListPrepend(*v, value);
        } else
            table.Insert(key, value);
    });

    return table.ToOwnedTable();
}

static Key CloneKey(Key const& k, auto&& clone_string) {
    switch (k.tag) {
        case KeyType::GlobalString: return clone_string(k.Get<String>());
        case KeyType::GlobalInt: return k.Get<s64>();
        case KeyType::Sectioned: {
            SectionedKey result = k.Get<SectionedKey>();
            result.section = clone_string(result.section);
            switch (result.key.tag) {
                case KeyValueType::String: result.key = clone_string(result.key.Get<String>()); break;
                case KeyValueType::Int: break;
            }
            return result;
        }
    }
    PanicIfReached();
    return ""_s;
}

static void AddLegacyLibraryFolder(PreferencesTable& table, Arena& arena, String library_path) {
    auto const dir = path::Directory(library_path);
    if (!dir || !path::IsAbsolute(*dir)) return;

    auto existing = table.Find(PreferenceKey(Preference::ExtraLibrariesFolder));
    if (existing) {
        // skip if already exists
        for (auto v = *existing; v; v = v->next)
            if (auto const path = v->TryGet<String>(); path && path::Equal(*path, *dir)) return;

        SinglyLinkedListPrepend(*existing, arena.New<Value>((String)arena.Clone(*dir)));
    } else
        table.InsertGrowIfNeeded(arena,
                                 PreferenceKey(Preference::ExtraLibrariesFolder),
                                 arena.New<Value>((String)arena.Clone(*dir)));
}

static void
AddLegacyCcToParamMapping(PreferencesTable& table, Arena& arena, u8 cc_num, String legacy_param_id) {
    auto const result = ParamFromLegacyId(legacy_param_id);
    if (!result || result->tag != ParamExistance::StillExists) return;

    auto const key = SectionedKey {k_obsolete_cc_to_param_id_section, (s64)cc_num};
    auto const value = (s64)k_param_descriptors[ToInt(result->GetFromTag<ParamExistance::StillExists>())].id;

    auto const existing = table.Find(key);
    if (existing) {
        for (auto v = *existing; v; v = v->next)
            if (*v == value) return;
        SinglyLinkedListPrepend(*existing, arena.New<Value>(value));
    } else {
        bool const inserted = table.InsertGrowIfNeeded(arena, key, arena.New<Value>(value));
        ASSERT(inserted);
    }
}

// Read tolerantly: unknown keys and values of an unexpected type are ignored.
static VoidOrError<json::ReadError>
ReadLegacyPreferences(String file_data, PreferencesTable& table, Arena& arena) {
    ArenaStartingFixed<1000> scratch_arena {PageAllocator::Instance()};
    json::ReadContext ctx {.text = file_data, .scratch = scratch_arena};

    TRY(json::BeginObject(ctx));
    while (auto const json_key = TRY(json::NextKey(ctx))) {
        if (*json_key == "presets_folder"_s) {
            auto const folder = TRY(json::ReadStringOrSkip(ctx));
            if (!folder) continue;
            // The old format only allowed for a single presets folder so we can just set it directly.
            if (path::IsAbsolute(*folder) && IsValidUtf8(*folder))
                table.InsertGrowIfNeeded(arena,
                                         PreferenceKey(Preference::ExtraPresetsFolder),
                                         arena.New<Value>((String)arena.Clone(*folder)));
        } else if (*json_key == "libraries"_s) {
            if (!TRY(json::BeginArrayOrSkip(ctx))) continue;
            while (TRY(json::NextElement(ctx))) {
                if (!TRY(json::BeginObjectOrSkip(ctx))) continue;
                while (auto const library_key = TRY(json::NextKey(ctx))) {
                    if (*library_key != "path"_s) {
                        TRY(json::SkipValue(ctx));
                        continue;
                    }
                    if (auto const library_path = TRY(json::ReadStringOrSkip(ctx)))
                        AddLegacyLibraryFolder(table, arena, *library_path);
                }
            }
        } else if (*json_key == "default_ccs"_s) {
            if (!TRY(json::BeginObjectOrSkip(ctx))) continue;
            while (auto const cc_key = TRY(json::NextKey(ctx))) {
                auto const cc_num = ParseInt(*cc_key, ParseIntBase::Decimal);
                if (!cc_num || *cc_num <= 0 || *cc_num > 127) {
                    TRY(json::SkipValue(ctx));
                    continue;
                }
                if (!TRY(json::BeginArrayOrSkip(ctx))) continue;
                while (TRY(json::NextElement(ctx)))
                    if (auto const legacy_param_id = TRY(json::ReadStringOrSkip(ctx)))
                        AddLegacyCcToParamMapping(table, arena, (u8)*cc_num, *legacy_param_id);
            }
        } else if (*json_key == "gui_settings"_s) {
            if (!TRY(json::BeginObjectOrSkip(ctx))) continue;
            while (auto const gui_key = TRY(json::NextKey(ctx))) {
                // Let's ignore the old UI size because it's not in pixels - it might be logical units on
                // macOS. We can't easily convert that here without information about the screen and the
                // main-thread. Floe has reasonable default for size, and is easily resizable anyway.
                if constexpr (false) {
                    if (*gui_key == "GUISize"_s) {
                        if (auto const gui_size_index = TRY(json::ReadIntOrSkip(ctx))) {
                            // We used to set the window size based on an index in an array.
                            constexpr s64 k_window_width_presets[] = {580, 690, 800, 910, 1020, 1130, 1240};
                            auto const preset_index =
                                Clamp<s64>(*gui_size_index, 0, (s64)ArraySize(k_window_width_presets) - 1);
                            table.InsertGrowIfNeeded(arena,
                                                     PreferenceKey(Preference::ObsoleteWindowWidth),
                                                     arena.New<Value>(k_window_width_presets[preset_index]));
                        }
                        continue;
                    }
                }

                if (*gui_key == "KeyboardOctave"_s) {
                    if (auto const octave = TRY(json::ReadIntOrSkip(ctx)))
                        table.InsertGrowIfNeeded(arena,
                                                 PreferenceKey(Preference::ObsoleteKeyboardOctave),
                                                 arena.New<Value>(*octave));
                } else if (*gui_key == "ShowKeyboard"_s) {
                    if (auto const show_keyboard = TRY(json::ReadBoolOrSkip(ctx)))
                        table.InsertGrowIfNeeded(arena,
                                                 PreferenceKey(Preference::ObsoleteShowKeyboard),
                                                 arena.New<Value>(*show_keyboard));
                } else if (*gui_key == "ShowTooltips"_s) {
                    if (auto const show_tooltips = TRY(json::ReadBoolOrSkip(ctx)))
                        table.InsertGrowIfNeeded(arena,
                                                 PreferenceKey(Preference::ShowTooltips),
                                                 arena.New<Value>(*show_tooltips));
                } else if (*gui_key == "HighContrast"_s) {
                    if (auto const high_contrast = TRY(json::ReadBoolOrSkip(ctx)))
                        table.InsertGrowIfNeeded(arena,
                                                 PreferenceKey(Preference::HighContrastGui),
                                                 arena.New<Value>(*high_contrast));
                } else {
                    TRY(json::SkipValue(ctx));
                }
            }
        } else {
            TRY(json::SkipValue(ctx));
        }
    }
    TRY(json::ExpectEnd(ctx));

    return k_success;
}

PreferencesTable ParseLegacyPreferencesFile(String file_data, Arena& arena) {
    ASSERT(file_data.size < k_max_file_size);
    ASSERT(arena.ContainsPointer((u8 const*)file_data.data));

    PreferencesTable table {};

    auto const o = ReadLegacyPreferences(file_data, table, arena);
    if (o.HasError()) {
        // If the JSON is invalid we can't do anything about it, we'll just have to start with empty prefs.
        return table;
    }

    return table;
}

ErrorCodeOr<ReadResult> ReadEntirePreferencesFile(String path, Arena& arena) {
    LogDebug(ModuleName::Preferences, "Reading preferences file: {}", path);

    auto file = TRY(OpenFile(path,
                             {
                                 .capability = FileMode::Capability::Read,
                                 .win32_share = FileMode::Share::ReadWrite | FileMode::Share::DeleteRename,
                                 .creation = FileMode::Creation::OpenExisting,
                             }));
    // Best-effort: some network filesystems don't support locks, and our writes replace the file atomically
    // so we can't see a half-written one.
    auto _ = file.Lock({.type = FileLockOptions::Type::Shared});
    DEFER { auto _ = file.Unlock(); };

    if (TRY(file.FileSize()) >= k_max_file_size) return ErrorCode {CommonError::InvalidFileFormat};

    auto const file_last_modified = TRY(file.LastModifiedTimeNsSinceEpoch());
    auto const file_data = TRY(file.ReadWholeFile(arena));

    return ReadResult {
        .file_data = file_data,
        .file_last_modified = file_last_modified,
    };
}

static ErrorCodeOr<void> WriteKeyValLine(KeyValueUnion const& key, ValueUnion const& value, Writer& writer) {
    switch (key.tag) {
        case KeyValueType::String: TRY(writer.WriteChars(key.Get<String>())); break;
        case KeyValueType::Int: TRY(FormatAppendRaw(writer, key.Get<s64>())); break;
    }
    TRY(writer.WriteChars(" = "));
    switch (value.tag) {
        case ValueType::String: {
            auto const s = value.Get<String>();
            TRY(writer.WriteChars(s));
            break;
        }
        case ValueType::Int: {
            auto const i = value.Get<s64>();
            TRY(FormatAppendRaw(writer, i));
            break;
        }
        case ValueType::Bool: {
            auto const b = value.Get<bool>();
            TRY(writer.WriteChars(b ? "true"_s : "false"));
            break;
        }
    }
    TRY(writer.WriteChars("\n"));

    return k_success;
}

static ErrorCodeOr<void>
WriteKeyValLineValueList(KeyValueUnion const& key, Value const* value_list, Writer& writer) {
    for (auto value = value_list; value; value = value->next)
        TRY(WriteKeyValLine(key, *value, writer));
    return k_success;
}

#define ALLOW_UNSAFE_POINTER_TAGGING                                                                         \
    __attribute__((no_sanitize("pointer-overflow"))) __attribute__((no_sanitize("alignment")))

ErrorCodeOr<void> WritePreferencesTable(PreferencesTable const& table, Writer& writer) {
    // We use a 'pointer tagging' technique with value->next to track keys that we have written. This avoids
    // the need to allocate any tracking data.
    static_assert(alignof(Value*) != 1);
    auto const set_dirty = [](Value* value) ALLOW_UNSAFE_POINTER_TAGGING {
        value->next = (Value*)((uintptr)value->next + 1);
    };
    auto const clear_dirty = [](Value* value) ALLOW_UNSAFE_POINTER_TAGGING {
        value->next = (Value*)((uintptr)value->next - 1);
    };
    auto const is_dirty = [](Value* value) ALLOW_UNSAFE_POINTER_TAGGING {
        return !IsAligned(value->next, alignof(Value*));
    };

    // Un-dirty, including when a write fails part way through.
    bool all_written = false;
    DEFER {
        for (auto const [key, value_list, _] : table) {
            if (all_written) ASSERT(is_dirty(value_list));
            if (is_dirty(value_list)) clear_dirty(value_list);
        }
    };

    // Write sectionless keys first
    for (auto const [key, value_list, _] : table) {
        KeyValueUnion key_value {""_s};
        switch (key.tag) {
            case KeyType::GlobalString: key_value = key.Get<String>(); break;
            case KeyType::GlobalInt: key_value = key.Get<s64>(); break;
            case KeyType::Sectioned: continue;
        }

        TRY(WriteKeyValLineValueList(key_value, value_list, writer));
        set_dirty(value_list);
    }

    // Write sectioned keys
    for (auto const [key_union, value_list, _] : table) {
        if (is_dirty(value_list)) continue;

        String section {};

        switch (key_union.tag) {
            case KeyType::GlobalString:
            case KeyType::GlobalInt: PanicIfReached();
            case KeyType::Sectioned: section = key_union.Get<SectionedKey>().section; break;
        }

        TRY(writer.WriteChars("\n["));
        TRY(writer.WriteChars(section));
        TRY(writer.WriteChars("]\n"));

        // Write all keys in this section
        for (auto const [other_key_union, other_value_list, _] : table) {
            if (is_dirty(other_value_list)) continue;

            switch (other_key_union.tag) {
                case KeyType::GlobalString:
                case KeyType::GlobalInt: PanicIfReached();
                case KeyType::Sectioned: break;
            }

            auto const [other_section, other_key] = other_key_union.Get<SectionedKey>();
            if (section != other_section) continue;

            TRY(WriteKeyValLineValueList(other_key, other_value_list, writer));
            set_dirty(other_value_list);
        }
    }

    all_written = true;
    return k_success;
}

struct EditableLine : FileLine {
    String ending {};
    bool removed {};
    bool had_key_removed {}; // SectionHeader only.
};

struct FileLocation {
    Optional<String> section;
    KeyValueUnion key;
};

static FileLocation LocationInFile(Key const& key) {
    switch (key.tag) {
        case KeyType::GlobalString: return {.section = k_nullopt, .key = key.Get<String>()};
        case KeyType::GlobalInt: return {.section = k_nullopt, .key = key.Get<s64>()};
        case KeyType::Sectioned: {
            auto const& sectioned = key.Get<SectionedKey>();
            return {.section = sectioned.section, .key = sectioned.key};
        }
    }
    PanicIfReached();
    return {.section = k_nullopt, .key = ""_s};
}

static String ValueText(ValueUnion const& value, Arena& arena) {
    switch (value.tag) {
        case ValueType::String: return value.Get<String>();
        case ValueType::Int: return Format(arena, "{}", value.Get<s64>());
        case ValueType::Bool: return value.Get<bool>() ? "true"_s : "false"_s;
    }
    PanicIfReached();
    return {};
}

static bool IsBlank(FileLine const& line) { return WhitespaceStrippedStart(line.text).size == 0; }

// Where a key that isn't in the file should go. Adds the section if needed.
static usize IndexForNewKey(ArrayList<EditableLine>& lines, Optional<String> section, Arena& arena) {
    Optional<usize> first_header {};
    Optional<usize> last_in_section {};
    Optional<String> current_section {};
    for (auto const [line_index, line] : Enumerate(lines)) {
        if (line.removed) continue;
        switch (line.type) {
            case FileLine::Type::Ignored: continue;
            case FileLine::Type::SectionHeader:
                current_section = line.section;
                if (!first_header) first_header = line_index;
                break;
            case FileLine::Type::KeyValue: break;
        }
        if (current_section == section) last_in_section = line_index;
    }

    if (last_in_section) return *last_in_section + 1;

    if (section) {
        if (lines.size && !IsBlank(Last(lines))) Append(lines, arena, {});
        EditableLine header {};
        header.text = Format(arena, "[{}]", *section);
        header.type = FileLine::Type::SectionHeader;
        header.section = *section;
        Append(lines, arena, header);
        return lines.size;
    }

    if (!first_header) return lines.size;

    // Comments directly above a section's header belong to the section.
    auto index = *first_header;
    while (index && lines[index - 1].type == FileLine::Type::Ignored && !IsBlank(lines[index - 1]))
        --index;
    if (!index || !IsBlank(lines[index - 1]))
        Insert(lines, arena, index, {});
    else
        while (index && IsBlank(lines[index - 1]))
            --index;
    return index;
}

static void ApplyEdit(ArrayList<EditableLine>& lines, FileEdit const& edit, Arena& arena) {
    auto const location = LocationInFile(edit.key);
    auto const value_text = edit.type == FileEditType::RemoveKey ? String {} : ValueText(edit.value, arena);

    // Text is compared too because the type can change when a value is read back: the string "12" for
    // example.
    auto const has_value = [&](EditableLine const& line) {
        return line.value_text == WhitespaceStripped(value_text) ||
               ParseValue(line.key, line.value_text) == edit.value;
    };

    auto const remove_line = [&](usize line_index) {
        lines[line_index].removed = true;
        for (auto index = line_index; index-- != 0;)
            if (lines[index].type == FileLine::Type::SectionHeader) {
                lines[index].had_key_removed = true;
                break;
            }
    };

    Optional<usize> last_with_key {};
    bool value_present = false;
    for (auto const line_index : Range(lines.size)) {
        auto& line = lines[line_index];
        if (line.removed || line.type != FileLine::Type::KeyValue || line.key != edit.key) continue;

        switch (edit.type) {
            case FileEditType::SetKey: {
                if (last_with_key) {
                    remove_line(line_index);
                    continue;
                }
                if (!has_value(line)) {
                    auto const value_start = (usize)(line.value_text.data - line.text.data);
                    auto const before = line.text.SubSpan(0, value_start);
                    auto const after = line.text.SubSpan(value_start + line.value_text.size);
                    line.text = Format(arena, "{}{}{}", before, value_text, after);
                    line.value_text = line.text.SubSpan(value_start, value_text.size);
                }
                value_present = true;
                break;
            }
            case FileEditType::AddValue:
                if (has_value(line)) value_present = true;
                break;
            case FileEditType::RemoveValue:
                if (has_value(line)) remove_line(line_index);
                break;
            case FileEditType::RemoveKey: remove_line(line_index); break;
        }
        last_with_key = line_index;
    }

    switch (edit.type) {
        case FileEditType::SetKey:
        case FileEditType::AddValue: break;
        case FileEditType::RemoveValue:
        case FileEditType::RemoveKey: return;
    }
    if (value_present) return;

    auto const index = last_with_key ? *last_with_key + 1 : IndexForNewKey(lines, location.section, arena);

    AllocatingWriter writer {arena};
    MUST(WriteKeyValLine(location.key, edit.value, writer.writer));
    EditableLine new_line {};
    (FileLine&)new_line = ParseLine(TrimEndIfMatches((String)writer.ToOwnedString(), '\n'), location.section);
    Insert(lines, arena, index, new_line);
}

static void RemoveEmptiedSections(ArrayList<EditableLine>& lines) {
    for (auto const header_index : Range(lines.size)) {
        if (!lines[header_index].had_key_removed) continue;

        auto end = header_index + 1;
        bool empty = true;
        for (; end != lines.size && lines[end].type != FileLine::Type::SectionHeader; ++end)
            if (!lines[end].removed && !IsBlank(lines[end])) empty = false;
        if (!empty) continue;

        for (auto const line_index : Range(header_index, end))
            lines[line_index].removed = true;
    }
}

String ApplyEditsToFileData(String file_data, Span<FileEdit const> edits, Arena& arena) {
    ArrayList<EditableLine> lines {};
    {
        Optional<String> section {};
        for (usize cursor = 0; cursor != file_data.size;) {
            auto const newline = Find(file_data, '\n', cursor);
            auto const end = newline ? *newline + 1 : file_data.size;
            auto const whole_line = file_data.SubSpan(cursor, end - cursor);
            cursor = end;

            auto const text = TrimEndIfMatches(TrimEndIfMatches(whole_line, '\n'), '\r');
            EditableLine line {};
            (FileLine&)line = ParseLine(text, section);
            line.ending = newline ? whole_line.SubSpan(text.size) : ""_s;
            if (line.type == FileLine::Type::SectionHeader) section = line.section;
            Append(lines, arena, line);
        }
    }
    auto const default_ending = lines.size && lines[0].ending == "\r\n"_s ? "\r\n"_s : "\n"_s;

    for (auto const& edit : edits)
        ApplyEdit(lines, edit, arena);
    RemoveEmptiedSections(lines);

    AllocatingWriter writer {arena};
    for (auto const& line : lines) {
        if (line.removed) continue;
        MUST(writer.writer.WriteChars(line.text));
        MUST(writer.writer.WriteChars(line.ending.size ? line.ending : default_ending));
    }
    return writer.ToOwnedString();
}

ErrorCodeOr<void>
WritePreferencesFile(PreferencesTable const& table, String path, Optional<s128> set_last_modified) {
    ArenaStartingFixed<Kb(4)> scratch_arena {Malloc::Instance()};
    AllocatingWriter writer {scratch_arena};
    MUST(WritePreferencesTable(table, writer.writer));
    return WritePreferencesFileData(writer.WrittenString(), path, set_last_modified);
}

ErrorCodeOr<void> WritePreferencesFileData(String data, String path, Optional<s128> set_last_modified) {
    LogDebug(ModuleName::Preferences, "Writing preferences file: {}", path);

    // We wouldn't be able to read it back.
    if (data.size >= k_max_file_size) return ErrorCode {CommonError::InvalidFileFormat};

    // The watcher keeps ignoring our self-writes because the final file has exactly this modified time.
    return WriteFileAtomically(path,
                               data,
                               {
                                   .set_last_modified_ns = set_last_modified,
                                   .everyone_read_write = true,
                               });
}

Optional<s64> LookupInt(PreferencesTable const& table, Key const& key) {
    if (auto const v = table.Find(key)) {
        if ((*v)->tag == ValueType::Int) return (*v)->Get<s64>();
    }
    return k_nullopt;
}

Optional<bool> LookupBool(PreferencesTable const& table, Key const& key) {
    if (auto const v = table.Find(key)) {
        if ((*v)->tag == ValueType::Bool) return (*v)->Get<bool>();
    }
    return k_nullopt;
}

Optional<String> LookupString(PreferencesTable const& table, Key const& key) {
    if (auto const v = table.Find(key)) {
        if ((*v)->tag == ValueType::String) return (*v)->Get<String>();
    }
    return k_nullopt;
}

Value const* LookupValues(PreferencesTable const& table, Key const& key) {
    if (auto const v = table.Find(key)) return *v;
    return nullptr;
}

ValidateResult ValidatedOrDefault(ValueUnion const& value, Descriptor const& descriptor) {
    if (value.tag != descriptor.value_requirements.tag) return {descriptor.default_value, true};
    switch (value.tag) {
        case ValueType::Int: {
            auto const info = descriptor.value_requirements.Get<Descriptor::IntRequirements>();
            auto val = value.Get<s64>();
            if (info.validator && !info.validator(val)) return {descriptor.default_value, true};
            return {val, val == descriptor.default_value.Get<s64>()};
        }
        case ValueType::Bool: return {value, false};
        case ValueType::String: {
            auto const info = descriptor.value_requirements.Get<Descriptor::StringRequirements>();
            auto val = value.Get<String>();
            if (info.validator && !info.validator(val)) return {descriptor.default_value, true};
            return {val, val == descriptor.default_value.Get<String>()};
        }
    }
}

ValidateResult GetValue(PreferencesTable const& table, Descriptor const& descriptor) {
    auto const v_ptr = table.Find(descriptor.key);
    if (!v_ptr) return {descriptor.default_value, true};
    auto const& v = **v_ptr;
    return ValidatedOrDefault(v, descriptor);
}

bool GetBool(PreferencesTable const& table, Descriptor const& descriptor) {
    ASSERT(descriptor.value_requirements.tag == ValueType::Bool);
    return GetValue(table, descriptor).value.Get<bool>();
}

s64 GetInt(PreferencesTable const& table, Descriptor const& descriptor) {
    ASSERT(descriptor.value_requirements.tag == ValueType::Int);
    return GetValue(table, descriptor).value.Get<s64>();
}

String GetString(PreferencesTable const& table, Descriptor const& descriptor) {
    ASSERT(descriptor.value_requirements.tag == ValueType::String);
    return GetValue(table, descriptor).value.Get<String>();
}

template <typename Type>
static usize GetValuesTemplate(PreferencesTable const& table, Descriptor const& descriptor, Span<Type> out) {
    auto const v_ptr = table.Find(descriptor.key);
    if (!v_ptr) return 0;
    if (!*v_ptr) return 0;
    auto const& v = **v_ptr;

    usize pos = 0;
    for (auto node = &v; node; node = node->next) {
        auto const validated = ValidatedOrDefault(*node, descriptor);
        if (validated.is_default) continue;
        if constexpr (Same<Type, ValueUnion>)
            out[pos++] = validated.value;
        else
            out[pos++] = validated.value.Get<Type>();
        if (pos == out.size) break;
    }

    return pos;
}

usize GetValues(PreferencesTable const& table, Descriptor const& descriptor, Span<ValueUnion> out) {
    return GetValuesTemplate(table, descriptor, out);
}
usize GetValues(PreferencesTable const& table, Descriptor const& descriptor, Span<bool> out) {
    return GetValuesTemplate(table, descriptor, out);
}
usize GetValues(PreferencesTable const& table, Descriptor const& descriptor, Span<s64> out) {
    return GetValuesTemplate(table, descriptor, out);
}
usize GetValues(PreferencesTable const& table, Descriptor const& descriptor, Span<String> out) {
    return GetValuesTemplate(table, descriptor, out);
}

Optional<ValueUnion> Match(Key const& key, Value const* value_list, Descriptor const& descriptor) {
    if (key != descriptor.key) return k_nullopt;

    // If the key matches, but the value is nullptr, the value was removed, we should return the default
    // value.
    if (value_list == nullptr) return descriptor.default_value;

    // Otherwise, validate and constrain the value.
    return ValidatedOrDefault(*value_list, descriptor).value;
}

Optional<bool> MatchBool(Key const& key, Value const* value_list, Descriptor const& descriptor) {
    ASSERT(descriptor.value_requirements.tag == ValueType::Bool);
    if (auto const v = Match(key, value_list, descriptor)) return v->Get<bool>();
    return k_nullopt;
}

Optional<s64> MatchInt(Key const& key, Value const* value_list, Descriptor const& descriptor) {
    ASSERT(descriptor.value_requirements.tag == ValueType::Int);
    if (auto const v = Match(key, value_list, descriptor)) return v->Get<s64>();
    return k_nullopt;
}

Optional<String> MatchString(Key const& key, Value const* value_list, Descriptor const& descriptor) {
    ASSERT(descriptor.value_requirements.tag == ValueType::String);
    if (auto const v = Match(key, value_list, descriptor)) return v->Get<String>();
    return k_nullopt;
}

template <typename Type>
static Optional<usize>
MatchValuesTemplate(Key const& key, Value const* value_list, Descriptor const& descriptor, Span<Type> out) {
    if (key != descriptor.key) return k_nullopt;

    usize pos = 0;
    for (auto node = value_list; node; node = node->next) {
        auto const validated = ValidatedOrDefault(*node, descriptor);
        if (validated.is_default) continue;
        if constexpr (Same<Type, ValueUnion>)
            out[pos++] = validated.value;
        else
            out[pos++] = validated.value.Get<Type>();
        if (pos == out.size) break;
    }

    return pos;
}

Optional<usize>
MatchValues(Key const& key, Value const* value_list, Descriptor const& descriptor, Span<ValueUnion> out) {
    return MatchValuesTemplate(key, value_list, descriptor, out);
}
Optional<usize>
MatchValues(Key const& key, Value const* value_list, Descriptor const& descriptor, Span<bool> out) {
    return MatchValuesTemplate(key, value_list, descriptor, out);
}
Optional<usize>
MatchValues(Key const& key, Value const* value_list, Descriptor const& descriptor, Span<String> out) {
    return MatchValuesTemplate(key, value_list, descriptor, out);
}
Optional<usize>
MatchValues(Key const& key, Value const* value_list, Descriptor const& descriptor, Span<s64> out) {
    return MatchValuesTemplate(key, value_list, descriptor, out);
}

static void MarkChanged(Preferences& prefs, Key const& key, Value const* value, auto const& options) {
    if (!options.dont_send_on_change_event)
        if (prefs.on_change) prefs.on_change(key, value);
}

static ValueUnion CloneValueUnion(ValueUnion const& v, PathPool& pool, Arena& arena) {
    ValueUnion result = v;
    if (v.tag == ValueType::String) result = pool.Clone(v.Get<String>(), arena);
    return result;
}

static void FreeValueUnion(ValueUnion const& v, PathPool& pool) {
    if (v.tag == ValueType::String) pool.Free(v.Get<String>());
}

Key CloneKey(Key const& key, Arena& arena) {
    return CloneKey(key, [&](String s) -> String { return arena.Clone(s); });
}

static Key CloneKey(Key const& k, PathPool& pool, Arena& arena) {
    return CloneKey(k, [&](String s) { return pool.Clone(s, arena); });
}

static void FreeKey(Key const& k, PathPool& pool) {
    switch (k.tag) {
        case KeyType::GlobalString: pool.Free(k.Get<String>()); break;
        case KeyType::GlobalInt: break;
        case KeyType::Sectioned: {
            auto const sectioned_key = k.Get<SectionedKey>();
            pool.Free(sectioned_key.section);
            switch (sectioned_key.key.tag) {
                case KeyValueType::String: pool.Free(sectioned_key.key.Get<String>()); break;
                case KeyValueType::Int: break;
            }
            break;
        }
    }
}

static bool Supersedes(FileEdit const& newer, FileEdit const& older) {
    if (newer.key != older.key) return false;
    switch (newer.type) {
        case FileEditType::SetKey:
        case FileEditType::RemoveKey: return true;
        case FileEditType::AddValue:
        case FileEditType::RemoveValue: break;
    }
    switch (older.type) {
        case FileEditType::SetKey:
        case FileEditType::RemoveKey: return false;
        case FileEditType::AddValue:
        case FileEditType::RemoveValue: break;
    }
    return newer.value == older.value;
}

static FileEdit CloneEdit(Preferences& prefs, FileEdit const& edit) {
    return {
        .type = edit.type,
        .key = CloneKey(edit.key, prefs.path_pool, prefs.arena),
        .value = CloneValueUnion(edit.value, prefs.path_pool, prefs.arena),
    };
}

static void FreeEdit(Preferences& prefs, FileEdit const& edit) {
    FreeKey(edit.key, prefs.path_pool);
    FreeValueUnion(edit.value, prefs.path_pool);
}

static void RecordEdit(Preferences& prefs, FileEdit const& edit, auto const& options) {
    if (options.dont_mark_as_changed) return;
    if constexpr (RUNTIME_SAFETY_CHECKS_ON)
        if (prefs.only_known_keys &&
            (edit.type == FileEditType::SetKey || edit.type == FileEditType::AddValue))
            ASSERT(IsKnownPreferenceKey(edit.key), "add the key to preference_descriptors.hpp");
    prefs.write_to_file_needed = true;

    auto const cloned = CloneEdit(prefs, edit);
    RemoveValueIf(prefs.unsaved_edits, [&](FileEdit const& existing) {
        if (!Supersedes(cloned, existing)) return false;
        FreeEdit(prefs, existing);
        return true;
    });
    Append(prefs.unsaved_edits, prefs.arena, cloned);

    if (edit.type == FileEditType::SetKey || edit.type == FileEditType::RemoveKey) {
        usize num_kept = 0;
        for (auto const& problem : prefs.file_problems)
            if (problem.key != edit.key) prefs.file_problems[num_kept++] = problem;
        if (num_kept != prefs.file_problems.size) {
            prefs.file_problems = prefs.file_problems.SubSpan(0, num_kept);
            ++prefs.file_problems_version;
        }
    }
}

static Value* AllocateValue(Preferences& prefs, ValueUnion const& value) {
    if (prefs.free_values) {
        auto result = prefs.free_values;
        prefs.free_values = prefs.free_values->next;
        *result = {value};
        return result;
    }
    return prefs.arena.New<Value>(value);
}

static void AddValueNodeToFreeList(Preferences& prefs, Value* value) {
    value->next = prefs.free_values;
    prefs.free_values = value;
}

void SetValue(Preferences& prefs, Key const& key, ValueUnion const& value, SetValueOptions options) {
    ASSERT(IsKeyValid(key));
    Value* new_value {};

    auto const existing_values_ptr = prefs.Find(key);
    if (existing_values_ptr) {
        auto const existing_values = *existing_values_ptr;
        ASSERT(existing_values);

        // If there's only one value and it's the same as the new value, we don't need to do anything.
        if (existing_values->next == nullptr && *existing_values == value) return;

        // Clone before freeing because value might reference one of the existing values.
        auto const cloned_value = CloneValueUnion(value, prefs.path_pool, prefs.arena);

        // Free the content of all existing values
        for (auto node = existing_values; node;) {
            FreeValueUnion(*node, prefs.path_pool);

            // We will reuse the first node, but for the others, we should add them to the free_values
            // list.
            if (node == existing_values) {
                node = node->next;
            } else {
                auto next = node->next;
                AddValueNodeToFreeList(prefs, node);
                node = next;
            }
        }

        // We can reuse the first node.
        *existing_values = {cloned_value};
        new_value = existing_values;
    } else {
        if (options.overwrite_only) return;

        new_value = AllocateValue(prefs, CloneValueUnion(value, prefs.path_pool, prefs.arena));

        auto const inserted = prefs.InsertGrowIfNeeded(
            prefs.arena,
            options.clone_key_string ? CloneKey(key, prefs.path_pool, prefs.arena) : key,
            new_value);
        ASSERT(inserted);
    }

    RecordEdit(prefs, {.type = FileEditType::SetKey, .key = key, .value = *new_value}, options);
    MarkChanged(prefs, key, new_value, options);
}

void SetValue(Preferences& prefs,
              Descriptor const& descriptor,
              ValueUnion const& value,
              SetValueOptions options) {
    auto const [v, is_default] = ValidatedOrDefault(value, descriptor);
    // If the value is default, we don't need to write it unless it already exists in the file. If it already
    // exists in the file it might have been set deliberately by the user. Whatever the reason, it's a
    // stronger intention than deferring to the default value, and we should explicitly signal that it has a
    // new value.
    if (is_default) options.overwrite_only = true;
    SetValue(prefs, descriptor.key, v, options);
}

bool AddValue(Preferences& prefs, Key const& key, ValueUnion const& value, SetValueOptions options) {
    ASSERT(IsKeyValid(key));
    Value* first_node {};
    Value* new_node {};

    auto existing_values_ptr = prefs.Find(key);
    if (existing_values_ptr) {
        auto const existing_values = *existing_values_ptr;
        ASSERT(existing_values);

        // Skip if the value already exists
        for (auto v = existing_values; v; v = v->next)
            if (*v == value) return false;

        auto last = existing_values;
        for (; last->next; last = last->next)
            if (*last == value) return false;
        ASSERT(last->next == nullptr);

        new_node = AllocateValue(prefs, CloneValueUnion(value, prefs.path_pool, prefs.arena));
        last->next = new_node;
        first_node = existing_values;
    } else {
        if (options.overwrite_only) return false;

        new_node = AllocateValue(prefs, CloneValueUnion(value, prefs.path_pool, prefs.arena));
        first_node = new_node;
        auto const inserted = prefs.InsertGrowIfNeeded(
            prefs.arena,
            options.clone_key_string ? CloneKey(key, prefs.path_pool, prefs.arena) : key,
            first_node);
        ASSERT(inserted);
    }

    RecordEdit(prefs, {.type = FileEditType::AddValue, .key = key, .value = *new_node}, options);
    MarkChanged(prefs, key, first_node, options);
    return true;
}

void AddValue(Preferences& preferences,
              Descriptor const& descriptor,
              ValueUnion const& value,
              SetValueOptions options) {
    auto const [v, is_default] = ValidatedOrDefault(value, descriptor);

    // The default_value of a descriptor in a multi-value situation isn't really a default value, it's just a
    // marker that the value is not set. We should not add it.
    if (is_default) return;

    AddValue(preferences, descriptor.key, v, options);
}

static bool
RemoveValuesIf(Preferences& prefs, Key const& key, RemoveValueOptions options, auto&& should_remove_value) {
    ASSERT(IsKeyValid(key));
    auto const existing_element = prefs.FindElement(key);
    if (!existing_element) return false;
    auto& existing_values = existing_element->data;

    bool removed = false;
    SinglyLinkedListRemoveIf(
        existing_values,
        [&](ValueUnion const& node) { return should_remove_value(node); },
        [&](Value* node) {
            RecordEdit(prefs, {.type = FileEditType::RemoveValue, .key = key, .value = *node}, options);
            FreeValueUnion(*node, prefs.path_pool);
            AddValueNodeToFreeList(prefs, node);
            removed = true;
        });

    if (removed) {
        if (existing_values == nullptr) {
            // Freed last because key might be the stored key.
            auto const stored_key = existing_element->key;
            prefs.DeleteElement(existing_element);
            MarkChanged(prefs, key, nullptr, options);
            FreeKey(stored_key, prefs.path_pool);
        } else {
            MarkChanged(prefs, key, existing_values, options);
        }
    }

    return removed;
}

bool RemoveValue(Preferences& prefs, Key const& key, ValueUnion const& value, RemoveValueOptions options) {
    return RemoveValuesIf(prefs, key, options, [&](ValueUnion const& node) { return node == value; });
}

bool RemoveValue(Preferences& prefs,
                 Descriptor const& descriptor,
                 ValueUnion const& value,
                 RemoveValueOptions options) {
    return RemoveValuesIf(prefs, descriptor.key, options, [&](ValueUnion const& node) {
        auto const validated = ValidatedOrDefault(node, descriptor);
        return !validated.is_default && validated.value == value;
    });
}

void Remove(Preferences& prefs, Key const& key, RemoveValueOptions options) {
    ASSERT(IsKeyValid(key));
    auto const existing_element = prefs.FindElement(key);
    if (!existing_element) return;

    RecordEdit(prefs, {.type = FileEditType::RemoveKey, .key = key}, options);

    for (auto node = existing_element->data; node;) {
        FreeValueUnion(*node, prefs.path_pool);
        auto next = node->next;
        node->next = prefs.free_values;
        prefs.free_values = node;
        node = next;
    }

    // Freed last because key might be the stored key.
    auto const stored_key = existing_element->key;
    prefs.DeleteElement(existing_element);
    MarkChanged(prefs, key, nullptr, options);
    FreeKey(stored_key, prefs.path_pool);
}

static void UpdateFileProblems(Preferences& prefs, String file_data) {
    prefs.file_problems_arena.Reset();
    prefs.file_problems = FindPreferencesFileProblems(file_data, prefs.file_problems_arena);
    ++prefs.file_problems_version;
}

Optional<usize> Init(Preferences& prefs, Span<String const> possible_paths) {
    ASSERT(prefs.size == 0, "already init");

    Optional<usize> path_index_loaded {};
    for (auto const [index, path] : Enumerate(possible_paths)) {
        auto const read_result = TRY_OR(ReadEntirePreferencesFile(path, prefs.arena), {
            if (index == 0 && error != FilesystemError::PathDoesNotExist) {
                LogWarning(ModuleName::Preferences, "failed to read existing preferences file: {}", error);
                prefs.read_error = error;
                break;
            }
            if (error == FilesystemError::PathDoesNotExist || error == FilesystemError::AccessDenied ||
                error == FilesystemError::NotPermittedBySystem ||
                error == FilesystemError::UsedByAnotherProcess)
                continue;
            LogWarning(ModuleName::Preferences, "failed to read preferences file: {}", error);
            continue;
        });
        prefs.last_known_file_modified_time = read_result.file_last_modified;

        if (path::Equal(path::Extension(path), ".json"_s))
            (PreferencesTable&)prefs = ParseLegacyPreferencesFile(read_result.file_data, prefs.arena);
        else {
            (PreferencesTable&)prefs = ParsePreferencesFile(read_result.file_data, prefs.arena);
            UpdateFileProblems(prefs, read_result.file_data);
        }
        path_index_loaded = index;
        break;
    }

    auto watcher = CreateDirectoryWatcher(prefs.watcher_arena);
    if (watcher.HasValue())
        prefs.watcher.Emplace(watcher.ReleaseValue());
    else
        ReportError(ErrorLevel::Warning,
                    SourceLocationHash(),
                    "failed to create preferences directory watcher: {}",
                    watcher.Error());

    return path_index_loaded;
}

void Deinit(Preferences& prefs) {
    prefs.on_change = {};
    if (prefs.watcher.HasValue()) DestoryDirectoryWatcher(prefs.watcher.Value());
}

bool FileWriteNeeded(Preferences const& prefs) { return prefs.write_to_file_needed && !prefs.read_error; }

bool FileWriteDue(Preferences const& prefs) {
    if (!FileWriteNeeded(prefs)) return false;
    return !prefs.write_error ||
           prefs.last_write_error_time + k_file_write_retry_interval_seconds <= TimePoint::Now();
}

constexpr auto k_new_file_header =
    "; Floe's preferences. You can edit this file while Floe is open. All the settings are listed here:\n"
    "; https://floe.audio/docs/reference/preferences-file\n\n"_s;

Optional<FileWrite> TakeFileWriteIfNeeded(Preferences& prefs, Arena& arena) {
    if (!FileWriteNeeded(prefs)) return k_nullopt;
    prefs.write_to_file_needed = false;
    prefs.write_in_progress = true;

    FileWrite result {
        .path = arena.Clone(PreferencesFilepath()),
        .arena = &arena,
        .last_modified_ns = NanosecondsSinceEpoch(),
        .previous_last_modified_ns = prefs.last_known_file_modified_time,
    };
    prefs.last_known_file_modified_time = result.last_modified_ns;

    auto edits = arena.Clone(prefs.unsaved_edits.Items());
    for (auto& edit : edits) {
        auto const pooled = edit;
        edit.key = CloneKey(pooled.key, arena);
        if (auto const s = pooled.value.TryGet<String>()) edit.value = (String)arena.Clone(*s);
        FreeEdit(prefs, pooled);
    }
    Clear(prefs.unsaved_edits);
    result.edits = edits;

    AllocatingWriter writer {arena};
    MUST(writer.writer.WriteChars(k_new_file_header));
    MUST(WritePreferencesTable(prefs, writer.writer));
    result.data_for_new_file = writer.ToOwnedString();
    return result;
}

static ErrorCodeOr<ReadResult> ReadFileForEditing(String path, Arena& arena) {
    // On Windows, another program such as a text editor can briefly have the file to itself.
    constexpr u8 k_attempts = IS_WINDOWS ? 5 : 1;
    for (auto const attempt_index : Range(k_attempts)) {
        auto const outcome = ReadEntirePreferencesFile(path, arena);
        if (outcome.HasValue() || outcome.Error() != FilesystemError::UsedByAnotherProcess ||
            attempt_index == k_attempts - 1)
            return outcome;
        SleepThisThread(20);
    }
    PanicIfReached();
    return ErrorCode {FilesystemError::UsedByAnotherProcess};
}

ErrorCodeOr<FileWriteResult> PerformFileWrite(FileWrite const& write) {
    auto const existing = TRY_OR(ReadFileForEditing(write.path, *write.arena), {
        if (error != FilesystemError::PathDoesNotExist) return error;
        TRY(WritePreferencesFileData(write.data_for_new_file, write.path, write.last_modified_ns));
        return FileWriteResult {};
    });

    auto const new_data = ApplyEditsToFileData(existing.file_data, write.edits, *write.arena);
    TRY(WritePreferencesFileData(new_data, write.path, write.last_modified_ns));

    FileWriteResult result {};
    if (existing.file_last_modified != write.previous_last_modified_ns) result.merged_data = new_data;
    return result;
}

// Our unsaved changes are kept: they're applied on top.
static void LoadFileData(Preferences& prefs, String file_data, Arena& scratch_arena) {
    auto const data = ApplyEditsToFileData(file_data, prefs.unsaved_edits, scratch_arena);
    auto const new_table = ParsePreferencesFile(data, scratch_arena);
    UpdateFileProblems(prefs, data);
    ReplacePreferences(prefs, new_table, {.remove_keys_not_in_new_table = true});
}

static bool IsCausedByUsersSystem(ErrorCode error) {
    return error == FilesystemError::DiskFull || error == FilesystemError::AccessDenied ||
           error == FilesystemError::NotPermittedBySystem;
}

void OnFileWriteFinished(Preferences& prefs,
                         FileWrite const& write,
                         ErrorCodeOr<FileWriteResult> const& outcome) {
    prefs.write_in_progress = false;

    if (outcome.HasValue()) {
        prefs.write_error = k_nullopt;
        if (auto const& merged_data = outcome.Value().merged_data) {
            Arena scratch_arena {Malloc::Instance()};
            LoadFileData(prefs, *merged_data, scratch_arena);
        }
        return;
    }

    auto const error = outcome.Error();
    if (!IsCausedByUsersSystem(error))
        ReportError(ErrorLevel::Error, SourceLocationHash(), "failed to write preferences file: {}", error);
    else if (!prefs.write_error)
        LogWarning(ModuleName::Preferences, "failed to write preferences file: {}", error);

    // Put the edits back, before any that were made during the write.
    for (auto index = write.edits.size; index-- != 0;) {
        auto const& edit = write.edits[index];
        bool superseded = false;
        for (auto const& newer : prefs.unsaved_edits)
            if (Supersedes(newer, edit)) superseded = true;
        if (!superseded) Prepend(prefs.unsaved_edits, prefs.arena, CloneEdit(prefs, edit));
    }

    prefs.last_known_file_modified_time = write.previous_last_modified_ns;
    prefs.write_to_file_needed = true;
    prefs.write_error = error;
    prefs.last_write_error_time = TimePoint::Now();
}

void CreateFileIfNeeded(Preferences& prefs) {
    if (prefs.write_in_progress) return;
    if (auto const type = GetFileType(PreferencesFilepath());
        type.HasValue() || type.Error() != FilesystemError::PathDoesNotExist)
        return;
    prefs.write_to_file_needed = true;
    WriteIfNeeded(prefs);
}

void WriteIfNeeded(Preferences& prefs) {
    Arena arena {Malloc::Instance()};
    auto const write = TakeFileWriteIfNeeded(prefs, arena);
    if (!write) return;
    OnFileWriteFinished(prefs, *write, PerformFileWrite(*write));
}

void ReplacePreferences(Preferences& prefs, PreferencesTable const& new_table, ReplaceOptions options) {
    if (options.remove_keys_not_in_new_table) {
        for (auto const [key, value, _] : prefs)
            if (!new_table.Find(key)) Remove(prefs, key, {.dont_mark_as_changed = true});
    }

    for (auto const [key, new_value_list, _] : new_table) {

        bool changed = false;

        if (auto existing_value_list_ptr = prefs.Find(key)) {
            auto const existing_value_list = *existing_value_list_ptr;

            // Add new values that don't already exist.
            for (auto new_v = new_value_list; new_v; new_v = new_v->next)
                if (AddValue(prefs,
                             key,
                             *new_v,
                             {.clone_key_string = true,
                              .dont_send_on_change_event = true,
                              .dont_mark_as_changed = true}))
                    changed = true;

            // Remove all old values that no longer exist.
            for (auto old_v = existing_value_list; old_v;) {
                auto const next = old_v->next;
                DEFER { old_v = next; };

                bool exists_in_new_values = false;
                for (auto new_v = new_value_list; new_v; new_v = new_v->next) {
                    if (*(ValueUnion const*)old_v == *(ValueUnion const*)new_v) {
                        exists_in_new_values = true;
                        break;
                    }
                }
                if (!exists_in_new_values) {
                    RemoveValue(prefs,
                                key,
                                *old_v,
                                {.dont_send_on_change_event = true, .dont_mark_as_changed = true});
                    changed = true;
                }
            }
        } else {
            for (auto v = new_value_list; v; v = v->next)
                AddValue(prefs,
                         key,
                         *v,
                         {.clone_key_string = true,
                          .dont_send_on_change_event = true,
                          .dont_mark_as_changed = true});
            changed = true;
        }

        // To avoid sending a change event for every key-value pair, we only send one event per key.
        if (changed) MarkChanged(prefs, key, *prefs.Find(key), SetValueOptions {});
    }
}

static void ReloadFromFile(Preferences& prefs, String path) {
    auto const read_result = TRY_OR(ReadEntirePreferencesFile(path, prefs.watcher_scratch), {
        if (error == FilesystemError::PathDoesNotExist)
            prefs.read_error = k_nullopt; // There's nothing to lose by writing.
        else
            prefs.read_error = error;
        return;
    });
    LoadFileData(prefs, read_result.file_data, prefs.watcher_scratch);

    prefs.last_known_file_modified_time = read_result.file_last_modified;
    prefs.write_to_file_needed = prefs.unsaved_edits.size != 0;
    prefs.read_error = k_nullopt;
    if (!prefs.write_to_file_needed) prefs.write_error = k_nullopt;
}

void PollForExternalChanges(Preferences& prefs, PollForExternalChangesOptions options) {
    // The file might not have our changes yet. The watcher holds on to events until we next poll.
    if (prefs.write_in_progress) return;

    if (prefs.read_error) {
        if (!options.ignore_rate_limiting &&
            (prefs.last_watcher_poll_time + k_file_watcher_poll_interval_seconds) > TimePoint::Now())
            return;
        DEFER { prefs.last_watcher_poll_time = TimePoint::Now(); };
        DEFER { prefs.watcher_scratch.Reset(); };
        ReloadFromFile(prefs, options.override_write_path.ValueOr(PreferencesFilepath()));
        return;
    }

    if (!prefs.watcher) return;

    if (!options.ignore_rate_limiting)
        if ((prefs.last_watcher_poll_time + k_file_watcher_poll_interval_seconds) > TimePoint::Now()) return;
    DEFER { prefs.last_watcher_poll_time = TimePoint::Now(); };

    auto const path = options.override_write_path.ValueOr(PreferencesFilepath());
    auto const dir = *path::Directory(path);

    DirectoryToWatch const watch_dir {
        .path = dir,
        .recursive = false,
    };
    auto const changes = TRY_OR(PollDirectoryChanges(prefs.watcher.Value(),
                                                     {
                                                         .dirs_to_watch = Array {watch_dir},
                                                         .result_arena = prefs.watcher_scratch,
                                                         .scratch_arena = prefs.watcher_scratch,
                                                     }),
                                {
                                    ReportError(ErrorLevel::Warning,
                                                SourceLocationHash(),
                                                "failed to poll for preferences changes: {}",
                                                error);
                                });
    DEFER { prefs.watcher_scratch.Reset(); };

    for (auto const& change : changes) {
        for (auto const& subpath : change.subpath_changesets) {
            if (!path::Equal(subpath.subpath, path::Filename(path))) continue;

            // We ignore changes that are older or the same as our last known modification time.
            auto const file_last_modified = TRY_OR(LastModifiedTimeNsSinceEpoch(path), return);
            if (file_last_modified <= prefs.last_known_file_modified_time) continue;

            ReloadFromFile(prefs, path);
            return;
        }
    }
}

TEST_CASE(TestLegacyPreferences) {
    ArrayList<char> json {};
    Assign(json,
           tester.scratch_arena,
           R"foo({
    "presets_folder": "{ROOT}Presets",
    "use_old_param_mapping": false,
    "dismiss_all_notifications": false,
    "mirage_version": "2.1.0",
    "libraries": [
        {
            "name": "Slow",
            "path": "{ROOT}mdatas/slow.mdata"
        },
        {
            "name": "Wraith",
            "path": "{ROOT}mdatas/wraith.mdata"
        },
        {
            "name": "VMB",
            "path": "{ROOT}other_mdatas/vmb.mdata"
        }
    ],
    "default_ccs": {
        "1": [
            "MastVol"
        ]
    },
    "gui_settings": {
        "DismissedNotfications": [
            "Slow library released",
            "Arctic Strings library released"
        ],
        "GUISize": 3,
        "HideMarketing": true,
        "KeyboardOctave": 0,
        "NewsPrefsDecided": false,
        "PresetRandomMode": 0,
        "ShowKeyboard": true,
        "ShowTooltips": true,
        "HighContrast": false,
        "SortLibsAlpha": false
    }
})foo"_s);
    auto const root_dir = IS_WINDOWS ? "C:/"_s : "/";
    ReplaceSpan(json, tester.scratch_arena, "{ROOT}"_s, root_dir);

    auto const table = ParseLegacyPreferencesFile(json, tester.scratch_arena);

    {
        auto const v = LookupValues(table, PreferenceKey(Preference::ExtraLibrariesFolder));
        REQUIRE(v);
        CHECK(v->next);

        auto const expected_dir_1 = Format(tester.scratch_arena, "{}mdatas"_s, root_dir);
        auto const expected_dir_2 = Format(tester.scratch_arena, "{}other_mdatas"_s, root_dir);

        usize num_dirs = 0;
        for (auto i = &*v; i; i = i->next) {
            ++num_dirs;
            ASSERT(num_dirs < 100);
            auto const path = i->Get<String>();
            if (path != expected_dir_1 && path != expected_dir_2) {
                TEST_FAILED("library path wrong: {}", path);
                break;
            }
        }

        CHECK_EQ(num_dirs, 2u);
    }

    CHECK(*LookupBool(table, PreferenceKey(Preference::ObsoleteShowKeyboard)));
    CHECK(*LookupBool(table, PreferenceKey(Preference::ShowTooltips)));
    CHECK(!*LookupBool(table, PreferenceKey(Preference::HighContrastGui)));
    CHECK_EQ(*LookupInt(table, PreferenceKey(Preference::ObsoleteKeyboardOctave)), 0);

    CHECK(*LookupString(table, PreferenceKey(Preference::ExtraPresetsFolder)) ==
          Format(tester.scratch_arena, "{}Presets"_s, root_dir));

    {
        auto const v = LookupValues(table,
                                    SectionedKey {
                                        .section = k_obsolete_cc_to_param_id_section,
                                        .key = (s64)1,
                                    });
        REQUIRE(v);
        CHECK(!v->next);
        REQUIRE(v->tag == ValueType::Int);
        CHECK_EQ(v->Get<s64>(), k_param_descriptors[ToInt(ParamIndex::MasterVolume)].id);
    }

    return k_success;
}

TEST_CASE(TestLegacyPreferencesEscapedPaths) {
    // Mirage on Windows wrote paths with escaped backslashes. "\/" is used here to exercise the same JSON
    // unescaping on every OS.
    ArrayList<char> json {};
    Assign(json,
           tester.scratch_arena,
           R"foo({
    "presets_folder": "{ROOT}\/Mirage Presets",
    "libraries": [
        {
            "name": "Slow",
            "path": "{ROOT}\/Mirage Libraries\/slow.mdata"
        },
        {
            "name": "Wraith",
            "path": "{ROOT}\/Other Libraries\/wraith.mdata"
        }
    ]
})foo"_s);
    auto const root_dir = IS_WINDOWS ? "C:"_s : ""_s;
    ReplaceSpan(json, tester.scratch_arena, "{ROOT}"_s, root_dir);

    auto const table = ParseLegacyPreferencesFile(json, tester.scratch_arena);

    auto const expected_presets_dir = Format(tester.scratch_arena, "{}/Mirage Presets"_s, root_dir);
    auto const expected_lib_dir_1 = Format(tester.scratch_arena, "{}/Mirage Libraries"_s, root_dir);
    auto const expected_lib_dir_2 = Format(tester.scratch_arena, "{}/Other Libraries"_s, root_dir);

    {
        auto const presets_folder = LookupString(table, PreferenceKey(Preference::ExtraPresetsFolder));
        REQUIRE(presets_folder);
        CHECK_EQ(*presets_folder, expected_presets_dir);
    }

    {
        auto const v = LookupValues(table, PreferenceKey(Preference::ExtraLibrariesFolder));
        REQUIRE(v);

        usize num_dirs = 0;
        for (auto i = &*v; i; i = i->next) {
            ++num_dirs;
            REQUIRE(num_dirs < 100);
            auto const path = i->Get<String>();
            CHECK(path == expected_lib_dir_1 || path == expected_lib_dir_2);
        }
        CHECK_EQ(num_dirs, 2u);
    }

    return k_success;
}

TEST_CASE(TestApplyEditsToFileData) {
    auto& arena = tester.scratch_arena;
    auto const apply = [&](String file_data, Span<FileEdit const> edits) {
        return ApplyEditsToFileData(file_data, edits, arena);
    };
    auto const set = [](Key key, ValueUnion value) {
        return FileEdit {.type = FileEditType::SetKey, .key = key, .value = value};
    };
    auto const add = [](Key key, ValueUnion value) {
        return FileEdit {.type = FileEditType::AddValue, .key = key, .value = value};
    };
    auto const remove_value = [](Key key, ValueUnion value) {
        return FileEdit {.type = FileEditType::RemoveValue, .key = key, .value = value};
    };
    auto const remove_key = [](Key key) { return FileEdit {.type = FileEditType::RemoveKey, .key = key}; };

    constexpr String k_file = "; My settings\n"
                              "\n"
                              "zebra = 1\n"
                              "  apple=two  \n"
                              "this line means nothing\n"
                              "empty =\n"
                              "folder = /a\n"
                              "folder = /b\n"
                              "\n"
                              "; About the section\n"
                              "[section]\n"
                              "key = true ; not a comment\n"
                              "10 = 5\n"_s;

    SUBCASE("no edits") {
        CHECK_EQ(apply(k_file, {}), k_file);
        CHECK_EQ(apply("", {}), ""_s);
    }

    SUBCASE("unrelated lines are kept") {
        CHECK_EQ(apply(k_file,
                       Array {
                           set("apple"_s, "three"_s),
                           set("empty"_s, false),
                           remove_value("folder"_s, "/a"_s),
                           add("folder"_s, "/c"_s),
                           add("folder"_s, "/b"_s),
                           set("new"_s, (s64)-3),
                           set(SectionedKey {"section"_s, (s64)10}, (s64)6),
                           set(SectionedKey {"section"_s, "new"_s}, "x"_s),
                           set(SectionedKey {"other"_s, "key"_s}, "y"_s),
                           remove_key("missing"_s),
                       }),
                 "; My settings\n"
                 "\n"
                 "zebra = 1\n"
                 "  apple=three  \n"
                 "this line means nothing\n"
                 "empty =false\n"
                 "folder = /b\n"
                 "folder = /c\n"
                 "new = -3\n"
                 "\n"
                 "; About the section\n"
                 "[section]\n"
                 "key = true ; not a comment\n"
                 "10 = 6\n"
                 "new = x\n"
                 "\n"
                 "[other]\n"
                 "key = y\n"_s);
    }

    SUBCASE("set replaces all values") {
        CHECK_EQ(apply("a = 1\nb = 2\na = 3\n", Array {set("a"_s, (s64)4)}), "a = 4\nb = 2\n"_s);
        CHECK_EQ(apply("a = 1\nb = 2\na = 3\n", Array {set("a"_s, (s64)3)}), "a = 3\nb = 2\n"_s);
    }

    SUBCASE("edits are applied in order") {
        CHECK_EQ(apply("a = 1\n", Array {remove_key("a"_s), add("a"_s, (s64)2), add("a"_s, (s64)3)}),
                 "a = 2\na = 3\n"_s);
        CHECK_EQ(apply("a = 1\n", Array {add("a"_s, (s64)2), remove_value("a"_s, (s64)2)}), "a = 1\n"_s);
    }

    SUBCASE("values are matched however they're written") {
        CHECK_EQ(apply("a = TRUE\n", Array {set("a"_s, true)}), "a = TRUE\n"_s);
        CHECK_EQ(apply("a = TRUE\n", Array {remove_value("a"_s, true)}), ""_s);
        CHECK_EQ(apply("a = 12\n", Array {remove_value("a"_s, "12"_s)}), ""_s);
    }

    SUBCASE("line endings") {
        CHECK_EQ(apply("a = 1\r\nb = 2\r\n", Array {set("a"_s, (s64)3), set("c"_s, (s64)4)}),
                 "a = 3\r\nb = 2\r\nc = 4\r\n"_s);
        CHECK_EQ(apply("a = 1", Array {set("b"_s, (s64)2)}), "a = 1\nb = 2\n"_s);
    }

    SUBCASE("empty file") {
        CHECK_EQ(apply("", Array {set("a"_s, (s64)1)}), "a = 1\n"_s);
        CHECK_EQ(apply("", Array {set(SectionedKey {"s"_s, "a"_s}, (s64)1)}), "[s]\na = 1\n"_s);
    }

    SUBCASE("a global key never ends up in a section") {
        CHECK_EQ(apply("[s]\na = 1\n", Array {set("b"_s, (s64)2)}), "b = 2\n\n[s]\na = 1\n"_s);
        CHECK_EQ(apply("; about s\n[s]\na = 1\n", Array {set("b"_s, (s64)2)}),
                 "b = 2\n\n; about s\n[s]\na = 1\n"_s);
        CHECK_EQ(apply("; title\n\n[s]\na = 1\n", Array {set("b"_s, (s64)2)}),
                 "; title\nb = 2\n\n[s]\na = 1\n"_s);
    }

    SUBCASE("the same key in different sections") {
        CHECK_EQ(apply("a = 1\n[s]\na = 1\n[t]\na = 1\n", Array {set(SectionedKey {"s"_s, "a"_s}, (s64)2)}),
                 "a = 1\n[s]\na = 2\n[t]\na = 1\n"_s);
    }

    SUBCASE("emptied sections are removed") {
        CHECK_EQ(
            apply("a = 1\n\n[s]\nb = 1\n\n[t]\nc = 1\n", Array {remove_key(SectionedKey {"s"_s, "b"_s})}),
            "a = 1\n\n[t]\nc = 1\n"_s);
        CHECK_EQ(apply("[s]\n; keep me\nb = 1\n", Array {remove_key(SectionedKey {"s"_s, "b"_s})}),
                 "[s]\n; keep me\n"_s);
        CHECK_EQ(apply("[s]\nb = 1\n",
                       Array {
                           remove_key(SectionedKey {"s"_s, "b"_s}),
                           set(SectionedKey {"s"_s, "c"_s}, (s64)2),
                       }),
                 "[s]\nc = 2\n"_s);
    }

    return k_success;
}

TEST_CASE(TestPreferences) {
    SUBCASE("text settings are text whatever they look like") {
        auto const table = ParsePreferencesFile(tester.scratch_arena.Clone("preset-author = 007\n"
                                                                           "[performance-profile.abc]\n"
                                                                           "name = True\n"_s),
                                                tester.scratch_arena);
        CHECK_EQ(LookupString(table, "preset-author"_s).ValueOr(""_s), "007"_s);
        CHECK_EQ(LookupString(table, SectionedKey {"performance-profile.abc"_s, "name"_s}).ValueOr(""_s),
                 "True"_s);
    }

    SUBCASE("read/write basics") {

#if IS_WINDOWS
#define ROOT "C:/"
#else
#define ROOT "/"
#endif

        struct KeyVal {
            Key key;
            ValueUnion value;
        };
        auto const keyvals = ArrayT<KeyVal>({
            {PreferenceKey(Preference::ShowTooltips), true},
            {PreferenceKey(Preference::ObsoleteKeyboardOctave), (s64)0},
            {SectionedKey {.section = "section", .key = "key1"_s}, true},
            {SectionedKey {.section = "section", .key = "key2"_s}, false},
            {PreferenceKey(Preference::ObsoleteShowKeyboard), true},
            {PreferenceKey(Preference::ObsoleteWindowWidth), (s64)1200},
            {SectionedKey {.section = k_obsolete_cc_to_param_id_section, .key = (s64)10}, (s64)1},
            {SectionedKey {.section = k_obsolete_cc_to_param_id_section, .key = (s64)10}, (s64)3},
            {SectionedKey {.section = k_obsolete_cc_to_param_id_section, .key = (s64)10}, (s64)4},
            {"unknown_key"_s, "unknown value"_s},
            {"unknown_key"_s, "unknown value"_s},
            {PreferenceKey(Preference::ExtraLibrariesFolder), ROOT "Libraries"_s},
            {PreferenceKey(Preference::ExtraLibrariesFolder), ROOT "Floe Libraries"_s},
            {PreferenceKey(Preference::ExtraPresetsFolder), ROOT "Projects/Test"_s},

        });

        AllocatingWriter file_data {tester.scratch_arena};
        {
            Preferences prefs;
            for (auto const& kv : keyvals)
                AddValue(prefs, kv.key, kv.value, {});
            MUST(WritePreferencesTable(prefs, file_data.writer));
            tester.log.Debug("file_data: {}", file_data.WrittenString());
        }

        auto const prefs = ParsePreferencesFile(file_data.WrittenString(), tester.scratch_arena);

        for (auto const& kv : keyvals) {
            CAPTURE(kv.key);

            ArrayList<ValueUnion> expected_values;
            for (auto const& other_kv : keyvals)
                if (kv.key == other_kv.key)
                    AppendIfNotAlreadyThere(expected_values, tester.scratch_arena, other_kv.value);
            CAPTURE(expected_values.Items());

            auto value_list = LookupValues(prefs, kv.key);
            REQUIRE(value_list);

            usize num_values = 0;
            for (auto value = value_list; value; value = value->next) {
                ++num_values;
                if (!Contains(expected_values, *value)) {
                    TEST_FAILED("value not expected key: {}, value: {}, expected_values: {}",
                                kv.key,
                                *value,
                                expected_values.Items());
                }
            }

            CHECK_EQ(num_values, expected_values.size);
        }

        // Check for some specific values
        CHECK(*LookupBool(prefs, SectionedKey {.section = "section", .key = "key1"_s}) == true);
        CHECK(*LookupBool(prefs, SectionedKey {.section = "section", .key = "key2"_s}) == false);
    }

    SUBCASE("file read/write") {
        auto const filename = tests::TempFilename(tester);
        constexpr String k_file_data = "key1 = value1\nkey2 = value2\n"_s;
        TRY(WriteFile(filename, k_file_data));

        {
            auto const file_data = TRY(ReadEntirePreferencesFile(filename, tester.scratch_arena));
            CHECK_EQ(file_data.file_data, k_file_data);

            auto const table = ParsePreferencesFile(file_data.file_data, tester.scratch_arena);
            CHECK_EQ(table.size, 2u);
            CHECK_EQ(*LookupString(table, "key1"_s), "value1"_s);
            CHECK_EQ(*LookupString(table, "key2"_s), "value2"_s);

            TRY(WritePreferencesFile(table, filename));
        }

        // Read again
        {
            auto const file_data = TRY(ReadEntirePreferencesFile(filename, tester.scratch_arena));
            CHECK_EQ(file_data.file_data, k_file_data);
        }

        // Overwrite with a smaller file.
        {
            auto const smaller_table =
                ParsePreferencesFile(tester.scratch_arena.Clone("only = one\n"_s), tester.scratch_arena);
            TRY(WritePreferencesFile(smaller_table, filename));

            auto const file_data = TRY(ReadEntirePreferencesFile(filename, tester.scratch_arena));
            auto const table = ParsePreferencesFile(file_data.file_data, tester.scratch_arena);
            CHECK_EQ(table.size, 1u);
            CHECK_EQ(*LookupString(table, "only"_s), "one"_s);
        }

        // set_last_modified is honoured exactly.
        {
            auto const table =
                ParsePreferencesFile(tester.scratch_arena.Clone(k_file_data), tester.scratch_arena);
            s128 const mtime = 1234567890000000000;
            TRY(WritePreferencesFile(table, filename, mtime));
            CHECK_EQ(TRY(LastModifiedTimeNsSinceEpoch(filename)), mtime);
        }

        // Lots of favourites can be read back.
        {
            constexpr s64 k_num_values = 2000;
            Preferences prefs;
            for (auto const value : Range(k_num_values))
                AddValue(prefs, "favourite-item"_s, LargestRepresentableValue<s64>() - value);
            TRY(WritePreferencesFile(prefs, filename));

            auto const file_data = TRY(ReadEntirePreferencesFile(filename, tester.scratch_arena));
            auto const table = ParsePreferencesFile(file_data.file_data, tester.scratch_arena);
            s64 num_values = 0;
            for (auto value = LookupValues(table, "favourite-item"_s); value; value = value->next)
                ++num_values;
            CHECK_EQ(num_values, k_num_values);
        }

        // A file that's too big to read back isn't written.
        {
            auto const before = TRY(ReadEntireFile(filename, tester.scratch_arena));
            auto const too_big = tester.scratch_arena.Alloc<char>(k_max_file_size);
            for (auto& c : too_big)
                c = 'a';
            CHECK(WritePreferencesFileData(too_big, filename, k_nullopt).HasError());
            CHECK_EQ(TRY(ReadEntireFile(filename, tester.scratch_arena)), before);
        }

        // No temp file is left behind.
        {
            auto const entries = TRY(FindEntriesInFolder(tester.scratch_arena,
                                                         *path::Directory(filename),
                                                         {
                                                             .options {.wildcard = "*"_s},
                                                             .recursive = false,
                                                             .only_file_type = FileType::File,
                                                         }));
            for (auto const& entry : entries)
                CHECK(!ContainsSpan(entry.subpath, k_temporary_directory_prefix));
        }
    }

    SUBCASE("values are recycled") {
        Preferences prefs;
        CHECK(prefs.free_values == nullptr);

        for (auto _ : Range(10)) {
            AddValue(prefs, "key"_s, "value"_s);
            RemoveValue(prefs, "key"_s, "value"_s);
        }

        // There should be exactly one value in the free list.
        REQUIRE(prefs.free_values);
        CHECK(prefs.free_values->next == nullptr);
    }

    static constexpr String k_key = "key";
    static constexpr String k_alpha = "alpha"_s;
    static constexpr String k_beta = "beta"_s;
    static constexpr String k_gamma = "gamma"_s;

    SUBCASE("change listener") {
        Preferences prefs;

        // on_change is a fixed size function object that only has room for one pointer, so we combine our
        // necessary data into a single object.
        struct OnChangeContext {
            tests::Tester& tester;
            BoundedArray<String, 3> expected_values;
        } callback_ctx {tester, {}};

        prefs.on_change = [&callback_ctx](Key key, Value const* value) {
            auto& tester = callback_ctx.tester;
            CHECK_EQ(key, k_key);
            usize num_values = 0;
            for (auto v = value; v; v = v->next) {
                CAPTURE(v->Get<String>());
                ++num_values;
                // Values are unordered, so we just check that all expected values are present.
                CHECK(Contains(callback_ctx.expected_values, v->Get<String>()));
            }
            CHECK_EQ(num_values, callback_ctx.expected_values.size);
        };

        auto const set_expected_callback = [&](Span<String const> expected_values) {
            Assign(callback_ctx.expected_values, expected_values);
        };

        SUBCASE("set") {
            set_expected_callback(Array {k_alpha});
            SetValue(prefs, k_key, k_alpha);

            // replace with a new value
            set_expected_callback(Array {k_beta});
            SetValue(prefs, k_key, k_beta);

            // add a second value
            set_expected_callback(Array {k_beta, k_gamma});
            AddValue(prefs, k_key, k_gamma);
        }

        SUBCASE("simple add and remove") {
            set_expected_callback(Array {k_alpha});
            AddValue(prefs, k_key, k_alpha);

            set_expected_callback({});
            RemoveValue(prefs, k_key, k_alpha);
        }

        SUBCASE("add multiple") {
            set_expected_callback(Array {k_alpha});
            AddValue(prefs, k_key, k_alpha);

            set_expected_callback(Array {k_alpha, k_beta});
            AddValue(prefs, k_key, k_beta);

            SUBCASE("remove alpha first") {
                set_expected_callback(Array {k_beta});
                RemoveValue(prefs, k_key, k_alpha);

                set_expected_callback({});
                RemoveValue(prefs, k_key, k_beta);
            }

            SUBCASE("remove beta first") {
                set_expected_callback(Array {k_alpha});
                RemoveValue(prefs, k_key, k_beta);

                set_expected_callback({});
                RemoveValue(prefs, k_key, k_alpha);
            }

            SUBCASE("remove key") {
                set_expected_callback({});
                Remove(prefs, k_key, {});
            }
        }
    }

    SUBCASE("replace entire prefs") {
        Preferences prefs1;
        Preferences prefs2;

        SUBCASE("one value change") {
            AddValue(prefs1, k_key, k_alpha);
            AddValue(prefs2, k_key, k_beta);

            // We're expecting one on_change callback for the value change.
            prefs1.on_change = [&tester](Key key, Value const* value) {
                CHECK_EQ(key, k_key);
                CHECK_EQ(value->Get<String>(), k_beta);
                CHECK(value->next == nullptr);
            };
            ReplacePreferences(prefs1, prefs2, {});

            CHECK_EQ(prefs1.size, 1u);
            CHECK_EQ(*LookupString(prefs1, k_key), k_beta);
        }

        SUBCASE("multiple values replaced") {
            AddValue(prefs1, k_key, k_alpha);
            AddValue(prefs1, k_key, k_beta);
            AddValue(prefs1, k_key, k_gamma);

            AddValue(prefs2, k_key, k_beta);
            AddValue(prefs2, k_key, k_gamma);

            // We should receive a callback for the key containing 2 values.
            prefs1.on_change = [&tester](Key key, Value const* value) {
                CHECK_EQ(key, k_key);
                usize num_values = 0;
                for (auto v = value; v; v = v->next) {
                    ++num_values;
                    CHECK(Contains(Array {k_beta, k_gamma}, v->Get<String>()));
                }
                CHECK_EQ(num_values, 2u);
            };
            ReplacePreferences(prefs1, prefs2, {});

            CHECK_EQ(prefs1.size, 1u);
            CHECK_EQ(*LookupString(prefs1, k_key), k_beta);
        }

        SUBCASE("new key added") {
            AddValue(prefs2, k_key, k_alpha);

            prefs1.on_change = [&tester](Key key, Value const* value) {
                CHECK_EQ(key, k_key);
                CHECK_EQ(value->Get<String>(), k_alpha);
                CHECK(value->next == nullptr);
            };
            ReplacePreferences(prefs1, prefs2, {});
        }

        SUBCASE("existing keys retain") {
            AddValue(prefs1, k_key, k_alpha);

            AddValue(prefs2, "other_key"_s, k_beta);

            ReplacePreferences(prefs1, prefs2, {.remove_keys_not_in_new_table = false});

            // The existing key should still be present, along with the new key.
            CHECK_EQ(prefs1.size, 2u);
            CHECK_EQ(*LookupString(prefs1, k_key), k_alpha);
            CHECK_EQ(*LookupString(prefs1, "other_key"_s), k_beta);
        }

        SUBCASE("existing keys removed") {
            AddValue(prefs1, k_key, k_alpha);

            AddValue(prefs2, "other_key"_s, k_beta);

            ReplacePreferences(prefs1, prefs2, {.remove_keys_not_in_new_table = true});

            // The existing key should be removed, and the new key should be present.
            CHECK_EQ(prefs1.size, 1u);
            CHECK_EQ(*LookupString(prefs1, "other_key"_s), k_beta);
        }
    }

    SUBCASE("an unreadable file isn't overwritten, and is loaded once it's readable") {
        auto const filepath = tests::TempFilename(tester);
        auto const legacy_filepath = tests::TempFilename(tester);
        TRY(WriteFile(legacy_filepath, "key1 = legacy\n"_s));

        // A folder can't be read as a file.
        TRY(CreateDirectory(filepath, {}));

        Preferences prefs;
        CHECK(!Init(prefs, Array {(String)filepath, legacy_filepath}));
        DEFER { Deinit(prefs); };
        CHECK(prefs.read_error);
        CHECK_EQ(prefs.size, 0u);

        SetValue(prefs, "key1"_s, "unsaved"_s, {.clone_key_string = true});
        CHECK(!TakeFileWriteIfNeeded(prefs, tester.scratch_arena));

        PollForExternalChanges(prefs, {.ignore_rate_limiting = true, .override_write_path = filepath});
        CHECK(prefs.read_error);
        CHECK_EQ(*LookupString(prefs, "key1"_s), "unsaved"_s);

        TRY(Delete(filepath, {.type = DeleteOptions::Type::DirectoryOnlyIfEmpty}));

        SUBCASE("file restored") {
            TRY(WriteFile(filepath, "key1 = value1\nkey2 = value2\n"_s));
            PollForExternalChanges(prefs, {.ignore_rate_limiting = true, .override_write_path = filepath});
            CHECK(!prefs.read_error);
            CHECK_EQ(*LookupString(prefs, "key1"_s), "unsaved"_s);
            CHECK_EQ(*LookupString(prefs, "key2"_s), "value2"_s);
            CHECK(FileWriteNeeded(prefs));
        }

        SUBCASE("file removed") {
            PollForExternalChanges(prefs, {.ignore_rate_limiting = true, .override_write_path = filepath});
            CHECK(!prefs.read_error);
            CHECK_EQ(*LookupString(prefs, "key1"_s), "unsaved"_s);
            CHECK(FileWriteNeeded(prefs));
        }
    }

    SUBCASE("a failed write is retried") {
        Preferences prefs;
        prefs.last_known_file_modified_time = 1;
        SetValue(prefs, "key1"_s, "value1"_s, {.clone_key_string = true});

        auto const folder = tests::TempFilename(tester);
        auto const filepath = path::Join(tester.scratch_arena, Array {folder, "prefs.ini"_s});

        auto write = TakeFileWriteIfNeeded(prefs, tester.scratch_arena);
        REQUIRE(write);
        write->path = filepath;
        CHECK(!FileWriteNeeded(prefs));

        SUBCASE("unsaved changes are kept") {
            auto const outcome = PerformFileWrite(*write);
            REQUIRE(outcome.HasError());
            OnFileWriteFinished(prefs, *write, outcome);
            CHECK(prefs.write_error);
            CHECK(prefs.last_known_file_modified_time == 1);
            CHECK(FileWriteNeeded(prefs));
            CHECK(!FileWriteDue(prefs));

            prefs.last_write_error_time = TimePoint::Now() + -(k_file_write_retry_interval_seconds + 1);
            CHECK(FileWriteDue(prefs));

            TRY(CreateDirectory(folder));
            write = TakeFileWriteIfNeeded(prefs, tester.scratch_arena);
            REQUIRE(write);
            write->path = filepath;
            OnFileWriteFinished(prefs, *write, PerformFileWrite(*write));
            CHECK(!prefs.write_error);
            CHECK(!FileWriteNeeded(prefs));
            CHECK_EQ(TRY(ReadEntireFile(filepath, tester.scratch_arena)),
                     Format(tester.scratch_arena, "{}key1 = value1\n"_s, k_new_file_header));
        }

        SUBCASE("changes made during the write are kept on top") {
            TRY(CreateDirectory(folder));
            TRY(WriteFile(filepath, "key1 = old\nkey2 = old\nlist = a\n"_s));

            SetValue(prefs, "key2"_s, "value2"_s, {.clone_key_string = true});
            AddValue(prefs, "list"_s, "b"_s, {.clone_key_string = true});
            OnFileWriteFinished(prefs, *write, ErrorCode {FilesystemError::AccessDenied});
            SetValue(prefs, "key2"_s, "value3"_s, {.clone_key_string = true});
            CHECK_EQ(prefs.unsaved_edits.size, 3u);

            write = TakeFileWriteIfNeeded(prefs, tester.scratch_arena);
            REQUIRE(write);
            write->path = filepath;
            OnFileWriteFinished(prefs, *write, PerformFileWrite(*write));
            CHECK_EQ(TRY(ReadEntireFile(filepath, tester.scratch_arena)),
                     "key1 = value1\nkey2 = value3\nlist = a\nlist = b\n"_s);
        }

        SUBCASE("a newer change to the same key replaces the failed one") {
            SetValue(prefs, "key1"_s, "value2"_s, {.clone_key_string = true});
            OnFileWriteFinished(prefs, *write, ErrorCode {FilesystemError::AccessDenied});
            REQUIRE_EQ(prefs.unsaved_edits.size, 1u);
            CHECK(prefs.unsaved_edits[0].value == ValueUnion {"value2"_s});
        }
    }

    SUBCASE("saving only changes what we changed") {
        auto const filepath = tests::TempFilename(tester);
        TRY(WriteFile(filepath, "; comment\nshared = 1\n\nfavourite = 1\nfavourite = 2\n"_s));

        Preferences prefs1;
        Preferences prefs2;
        REQUIRE(Init(prefs1, Array {filepath}) == 0u);
        DEFER { Deinit(prefs1); };
        REQUIRE(Init(prefs2, Array {filepath}) == 0u);
        DEFER { Deinit(prefs2); };

        auto const save = [&](Preferences& prefs) {
            auto write = TakeFileWriteIfNeeded(prefs, tester.scratch_arena);
            REQUIRE(write);
            write->path = filepath;
            auto const outcome = PerformFileWrite(*write);
            REQUIRE(outcome.HasValue());
            OnFileWriteFinished(prefs, *write, outcome);
        };

        SUBCASE("two writers that haven't seen each other's changes") {
            SetValue(prefs1, "shared"_s, (s64)5);
            AddValue(prefs1, "favourite"_s, (s64)3);
            RemoveValue(prefs2, "favourite"_s, (s64)1);
            AddValue(prefs2, "favourite"_s, (s64)4);

            save(prefs1);
            save(prefs2);
            CHECK_EQ(TRY(ReadEntireFile(filepath, tester.scratch_arena)),
                     "; comment\nshared = 5\n\nfavourite = 2\nfavourite = 3\nfavourite = 4\n"_s);

            // The second writer has picked up the first's changes, without needing to save again.
            CHECK_EQ(*LookupInt(prefs2, "shared"_s), 5);
            CHECK_EQ((LookupValues<s64, 5>(prefs2, "favourite"_s).size), 3u);
            CHECK(!FileWriteNeeded(prefs2));
        }

        SUBCASE("only external changes are reported when merging") {
            static u32 num_changes;
            num_changes = 0;
            SetValue(prefs1, "shared"_s, (s64)5);
            save(prefs1);
            SetValue(prefs2, "mine"_s, true);
            prefs2.on_change = [](Key const& key, Value const*) {
                if (key == "shared"_s)
                    ++num_changes;
                else
                    num_changes += 100;
            };
            save(prefs2);
            CHECK_EQ(num_changes, 1u);
        }

        SUBCASE("an external change is loaded while we have unsaved changes") {
            // The first poll starts the watcher.
            PollForExternalChanges(prefs2, {.ignore_rate_limiting = true, .override_write_path = filepath});

            SetValue(prefs1, "shared"_s, (s64)5);
            save(prefs1);
            AddValue(prefs2, "favourite"_s, (s64)3);

            for (auto _ : Range(25)) {
                PollForExternalChanges(prefs2,
                                       {.ignore_rate_limiting = true, .override_write_path = filepath});
                if (LookupInt(prefs2, "shared"_s) == 5) break;
                SleepThisThread(1);
            }
            CHECK_EQ(*LookupInt(prefs2, "shared"_s), 5);
            CHECK_EQ((LookupValues<s64, 5>(prefs2, "favourite"_s).size), 3u);
            CHECK(FileWriteNeeded(prefs2));
        }

        SUBCASE("changes that aren't marked as changed aren't saved") {
            SetValue(prefs1, "shared"_s, (s64)5, {.dont_mark_as_changed = true});
            SetValue(prefs1, "mine"_s, true);
            save(prefs1);
            CHECK_EQ(TRY(ReadEntireFile(filepath, tester.scratch_arena)),
                     "; comment\nshared = 1\n\nfavourite = 1\nfavourite = 2\nmine = true\n"_s);
        }

        SUBCASE("everything is written if the file is gone") {
            TRY(Delete(filepath, {.type = DeleteOptions::Type::File}));
            RemoveValue(prefs1, "favourite"_s, (s64)1);
            save(prefs1);
            auto const data = TRY(ReadEntireFile(filepath, tester.scratch_arena));
            CHECK(ContainsSpan(data, "shared = 1\n"_s));
            CHECK(ContainsSpan(data, "favourite = 2\n"_s));
            CHECK(!ContainsSpan(data, "favourite = 1\n"_s));
            CHECK_EQ(FindPreferencesFileProblems(data, tester.scratch_arena).size, 0u);
        }
    }

    SUBCASE("file watcher poll") {
        auto const filepath = tests::TempFilename(tester);

        constexpr String k_file_data = "key1 = value1\nkey2 = value2\n"_s;
        TRY(WriteFile(filepath, k_file_data));

        Preferences prefs;

        auto const path_index_used = Init(prefs, Array {filepath});
        REQUIRE(path_index_used == 0);
        DEFER { Deinit(prefs); };

        CHECK(!prefs.write_to_file_needed);

        CHECK_EQ(prefs.size, 2u);
        CHECK_EQ(*LookupString(prefs, "key1"_s), "value1"_s);
        CHECK_EQ(*LookupString(prefs, "key2"_s), "value2"_s);

        auto const last_know_modified_time = prefs.last_known_file_modified_time;
        PollForExternalChanges(prefs, {.ignore_rate_limiting = true, .override_write_path = filepath});
        CHECK(!prefs.write_to_file_needed);
        CHECK_EQ(last_know_modified_time, prefs.last_known_file_modified_time);

        CHECK_EQ(prefs.size, 2u);
        CHECK_EQ(*LookupString(prefs, "key1"_s), "value1"_s);
        CHECK_EQ(*LookupString(prefs, "key2"_s), "value2"_s);

        // Add a new key.
        {
            auto const t1 = NanosecondsSinceEpoch();
            {
                auto f = TRY(OpenFile(filepath,
                                      {
                                          .capability = FileMode::Capability::Append,
                                          .win32_share = FileMode::Share::Read,
                                          .creation = FileMode::Creation::OpenExisting,
                                      }));
                TRY(f.Write("key3 = value3\n"_s));
                TRY(f.Flush());
                // We need to explicitly set the last modified time because otherwise the OS might only update
                // it lazily - and our subsequent check might not see the change.
                TRY(f.SetLastModifiedTimeNsSinceEpoch(NanosecondsSinceEpoch()));
            }
            auto const t2 = TRY(LastModifiedTimeNsSinceEpoch(filepath));
            CAPTURE(t1);
            CAPTURE(t2);
            REQUIRE(t2 > t1);
        }

        for (auto _ : Range(25)) {
            CHECK(!prefs.write_to_file_needed);
            PollForExternalChanges(prefs, {.ignore_rate_limiting = true, .override_write_path = filepath});
            if (prefs.size != 2) break;
            SleepThisThread(1); // wait for the file watcher to pick up the change
        }

        CHECK_EQ(prefs.size, 3u);
        CHECK_EQ(*LookupString(prefs, "key1"_s), "value1"_s);
        CHECK_EQ(*LookupString(prefs, "key2"_s), "value2"_s);
        CHECK_EQ(*LookupString(prefs, "key3"_s), "value3"_s);

        // Replace the value of key1, remove everything else.
        {
            auto const t1 = NanosecondsSinceEpoch();
            TRY(WriteFile(filepath, "key1 = value4\n"_s));
            TRY(SetLastModifiedTimeNsSinceEpoch(filepath, NanosecondsSinceEpoch()));
            auto const t2 = TRY(LastModifiedTimeNsSinceEpoch(filepath));
            REQUIRE(t2 > t1);
        }

        for (auto _ : Range(25)) {
            PollForExternalChanges(prefs, {.ignore_rate_limiting = true, .override_write_path = filepath});
            CHECK(!prefs.write_to_file_needed);
            if (LookupString(prefs, "key1"_s) == "value4"_s) break;
            SleepThisThread(1); // wait for the file watcher to pick up the change
        }

        CHECK_EQ(prefs.size, 1u);
        CHECK_EQ(*LookupString(prefs, "key1"_s), "value4"_s);
    }

    SUBCASE("descriptor") {
        Descriptor int_descriptor {
            .key = "key"_s,
            .value_requirements =
                Descriptor::IntRequirements {
                    .validator =
                        [](s64& value) {
                            value = Clamp<s64>(value, 0, 10);
                            return true;
                        },
                },
            .default_value = (s64)5,
            .gui_label = "Key"_s,
            .long_description = "This is a key"_s,
        };
        SUBCASE("int") {
            auto const validate = [&](s64 value) {
                return ValidatedOrDefault(value, int_descriptor).value.Get<s64>();
            };

            SUBCASE("basics") {
                CHECK_EQ(validate(5), 5);
                CHECK_EQ(validate(0), 0);

                // value should be clamped to the range
                CHECK_EQ(validate(100), 10);
                CHECK_EQ(validate(-100), 0);
            }

            SUBCASE("no clamp") {
                int_descriptor.value_requirements.Get<Descriptor::IntRequirements>().validator =
                    [](s64& value) {
                        if (value < 0) return false;
                        if (value > 10) return false;
                        return true;
                    };
                CHECK_EQ(validate(100), 5);
                CHECK_EQ(validate(-100), 5);
            }

            SUBCASE("custom constrainer") {
                int_descriptor.value_requirements.Get<Descriptor::IntRequirements>().validator =
                    [](s64& value) {
                        value = 7;
                        return true;
                    };
                CHECK_EQ(validate(100), 7);
                CHECK_EQ(validate(5), 7);
            }
        }

        SUBCASE("string") {
            Descriptor descriptor {
                .key = "key"_s,
                .value_requirements =
                    Descriptor::StringRequirements {
                        .validator =
                            [](String& value) {
                                if (value.size < 2) return false;
                                if (value.size > 10) return false;
                                return true;
                            },
                    },
                .default_value = "default"_s,
                .gui_label = "Key"_s,
                .long_description = "This is a key"_s,
            };
            auto const validate = [&](String value) {
                return ValidatedOrDefault(value, descriptor).value.Get<String>();
            };

            CHECK_EQ(validate("value"), "value"_s);
            CHECK_EQ(validate("valuevaluevalue"), "default"_s); // too long
            CHECK_EQ(validate("v"), "default"_s); // too short

            // ensure_utf8
            descriptor.value_requirements.Get<Descriptor::StringRequirements>().validator =
                [](String& value) { return IsValidUtf8(value); };
            CHECK_EQ(validate("value"), "value"_s);
            CHECK_EQ(validate("value\xFF"), "default"_s);

            // ensure_absolute_path
            descriptor.value_requirements.Get<Descriptor::StringRequirements>().validator =
                [](String& value) { return path::IsAbsolute(value); };
            if constexpr (IS_WINDOWS)
                CHECK_EQ(validate("C:\\value"), "C:\\value"_s);
            else
                CHECK_EQ(validate("/value"), "/value"_s);
            CHECK_EQ(validate("value"), "default"_s);
        }

        SUBCASE("get value") {
            PreferencesTable prefs;
            SUBCASE("not present") {
                auto const result = GetValue(prefs, int_descriptor);
                CHECK(result.is_default);
                CHECK_EQ(result.value.Get<s64>(), 5);
            }

            SUBCASE("already valid") {
                prefs.InsertGrowIfNeeded(tester.scratch_arena,
                                         int_descriptor.key,
                                         tester.scratch_arena.New<Value>((s64)7));
                auto const result = GetValue(prefs, int_descriptor);
                CHECK(!result.is_default);
                CHECK_EQ(result.value.Get<s64>(), 7);
            }

            SUBCASE("invalid") {
                prefs.InsertGrowIfNeeded(tester.scratch_arena,
                                         int_descriptor.key,
                                         tester.scratch_arena.New<Value>((s64)100));
                auto const result = GetValue(prefs, int_descriptor);
                CHECK(!result.is_default);
                CHECK_EQ(result.value.Get<s64>(), 10);
            }

            SUBCASE("wrong type") {
                prefs.InsertGrowIfNeeded(tester.scratch_arena,
                                         int_descriptor.key,
                                         tester.scratch_arena.New<Value>("value"_s));
                auto const result = GetValue(prefs, int_descriptor);
                CHECK(result.is_default);
                CHECK_EQ(result.value.Get<s64>(), 5);
            }

            SUBCASE("multiple") {
                prefs.InsertGrowIfNeeded(tester.scratch_arena,
                                         int_descriptor.key,
                                         tester.scratch_arena.New<Value>((s64)7));
                auto v = prefs.Find(int_descriptor.key);
                SinglyLinkedListPrepend(*v, tester.scratch_arena.New<Value>((s64)8));
                SinglyLinkedListPrepend(*v, tester.scratch_arena.New<Value>("foo"_s));
                SinglyLinkedListPrepend(*v, tester.scratch_arena.New<Value>((s64)100));

                BoundedArray<s64, 5> buffer {};
                buffer.size = buffer.Capacity();
                auto const num_written = GetValues(prefs, int_descriptor, buffer);
                CHECK_EQ(num_written, 3u);
                buffer.size = num_written;
                CHECK(Contains(buffer, 7));
                CHECK(Contains(buffer, 8));
                CHECK(Contains(buffer, 10));
            }

            SUBCASE("bounded array filled to capacity") {
                constexpr usize k_capacity = 4;
                prefs.InsertGrowIfNeeded(tester.scratch_arena,
                                         int_descriptor.key,
                                         tester.scratch_arena.New<Value>((s64)0));
                auto v = prefs.Find(int_descriptor.key);
                for (auto const value_index : Range(k_capacity))
                    SinglyLinkedListPrepend(*v, tester.scratch_arena.New<Value>((s64)value_index + 1));

                auto const values = GetValues<s64, k_capacity>(prefs, int_descriptor);
                CHECK_EQ(values.size, k_capacity);
            }
        }

        SUBCASE("remove by validated value") {
            Preferences prefs;
            Descriptor const trimming_descriptor {
                .key = "key"_s,
                .value_requirements =
                    Descriptor::StringRequirements {
                        .validator =
                            [](String& value) {
                                value = TrimEndIfMatches(value, '/');
                                return value.size != 0;
                            },
                    },
                .default_value = ""_s,
            };
            AddValue(prefs, trimming_descriptor.key, "foo/"_s);
            AddValue(prefs, trimming_descriptor.key, "foo"_s);
            AddValue(prefs, trimming_descriptor.key, "bar"_s);

            CHECK(RemoveValue(prefs, trimming_descriptor, "foo"_s));
            auto const remaining = LookupValues(prefs, trimming_descriptor.key);
            REQUIRE(remaining);
            CHECK_EQ(remaining->Get<String>(), "bar"_s);
            CHECK(!remaining->next);

            CHECK(!RemoveValue(prefs, trimming_descriptor, "foo"_s));
        }

        SUBCASE("match") {
            PreferencesTable prefs;
            SUBCASE("finds matching value") {
                prefs.InsertGrowIfNeeded(tester.scratch_arena,
                                         int_descriptor.key,
                                         tester.scratch_arena.New<Value>((s64)7));

                auto const& first_item = *(*prefs.begin()).value;
                auto const opt = Match(int_descriptor.key, &first_item, int_descriptor);
                REQUIRE(opt);
                CHECK_EQ(opt->Get<s64>(), 7);
            }

            SUBCASE("doesn't find non-existing") {
                Value value = {"string"_s};
                auto const opt = Match("foo"_s, &value, int_descriptor);
                CHECK(!opt);
            }

            SUBCASE("constrains matching value") {
                prefs.InsertGrowIfNeeded(tester.scratch_arena,
                                         int_descriptor.key,
                                         tester.scratch_arena.New<Value>((s64)100));

                auto const& first_item = *(*prefs.begin()).value;
                auto const opt = Match(int_descriptor.key, &first_item, int_descriptor);
                REQUIRE(opt);
                CHECK_EQ(opt->Get<s64>(), 10);
            }
        }
    }

    SUBCASE("store a long string") {
        Preferences prefs;
        auto long_string = tester.scratch_arena.Alloc<char>(1000);
        for (auto& c : long_string)
            c = 'a';
        AddValue(prefs, "key"_s, (String)long_string);
        CHECK_EQ(*LookupString(prefs, "key"_s), long_string);
    }

    return k_success;
}

} // namespace prefs

TEST_REGISTRATION(RegisterPreferencesTests) {
    REGISTER_TEST(prefs::TestLegacyPreferences);
    REGISTER_TEST(prefs::TestLegacyPreferencesEscapedPaths);
    REGISTER_TEST(prefs::TestApplyEditsToFileData);
    REGISTER_TEST(prefs::TestPreferences);
}
