// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

// A pull-style reader: the caller walks the document and the syntax is validated along the way.
//
//   json::ReadContext ctx {.text = text, .scratch = arena};
//   TRY(json::BeginObject(ctx));
//   while (auto const key = TRY(json::NextKey(ctx))) {
//       if (*key == "name"_s)
//           name = TRY(json::ReadString(ctx));
//       else
//           TRY(json::SkipValue(ctx));
//   }
//   TRY(json::ExpectEnd(ctx));
//
// The document's value, and the value of every key and element, must be consumed by exactly one Read*,
// Begin* or SkipValue call. Strings are valid for as long as both the text and the scratch arena are.

namespace json {

enum class ValueType : u8 { Null, Bool, Number, String, Object, Array };

struct ReaderSettings {
    bool allow_comments = false;
    bool allow_trailing_commas = false;
    bool allow_keys_without_quotes = false;
};

struct ReadError {
    String message;
    usize byte_offset;
};

struct ReadContext {
    String text;
    Arena& scratch;
    ReaderSettings settings {};
    usize pos {};
    bool at_container_start {};
    bool value_pending = true;
};

ValueOrError<ValueType, ReadError> PeekType(ReadContext& ctx);

VoidOrError<ReadError> BeginObject(ReadContext& ctx);
// nullopt when the object has ended.
ValueOrError<Optional<String>, ReadError> NextKey(ReadContext& ctx);

VoidOrError<ReadError> BeginArray(ReadContext& ctx);
// false when the array has ended.
ValueOrError<bool, ReadError> NextElement(ReadContext& ctx);

ValueOrError<String, ReadError> ReadString(ReadContext& ctx);
ValueOrError<bool, ReadError> ReadBool(ReadContext& ctx);
ValueOrError<f64, ReadError> ReadFloat(ReadContext& ctx);
// Fails if the number has a fraction or exponent, or doesn't fit.
ValueOrError<s64, ReadError> ReadInt(ReadContext& ctx);
VoidOrError<ReadError> SkipValue(ReadContext& ctx);

// Fails if anything other than whitespace follows the document's value.
VoidOrError<ReadError> ExpectEnd(ReadContext& ctx);

// For tolerant parsing: if the value isn't of the wanted type it's skipped instead of being an error.
ValueOrError<Optional<String>, ReadError> ReadStringOrSkip(ReadContext& ctx);
ValueOrError<Optional<bool>, ReadError> ReadBoolOrSkip(ReadContext& ctx);
ValueOrError<Optional<s64>, ReadError> ReadIntOrSkip(ReadContext& ctx);
ValueOrError<bool, ReadError> BeginObjectOrSkip(ReadContext& ctx);
ValueOrError<bool, ReadError> BeginArrayOrSkip(ReadContext& ctx);

} // namespace json
