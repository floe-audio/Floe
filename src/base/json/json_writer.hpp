// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

namespace json {

enum class WrittenType : u8 {
    None,
    OpenContainer,
    CloseContainer,
    Value,
    Key,
};

struct WriteContext {
    Writer& out;
    bool add_whitespace {true};

    WrittenType last_type {WrittenType::None};
    int current_indent {0};
};

// We assume UTF-8. Bytes of a multi-byte sequence are all >= 0x80 so they can be copied verbatim; only ASCII
// needs escaping.
ErrorCodeOr<void> EncodeString(String str, Writer& out);

String EncodeString(String str, Allocator& alloc);

namespace detail {

ErrorCodeOr<void> Append(WriteContext& ctx, char c);

ErrorCodeOr<void> Append(WriteContext& ctx, String str);

ErrorCodeOr<void> WriteIndent(WriteContext& ctx);

ErrorCodeOr<void> WriteValueIndent(WriteContext& ctx);

template <typename T>
[[maybe_unused]] static ErrorCodeOr<void> WriteFloat(WriteContext& ctx, T val) {
    constexpr usize k_buf_size = 128;
    char buffer[k_buf_size];
    char const* format;
    if constexpr (Same<T, f32>)
        format = "%.9g";
    else
        format = "%.17g";
    auto const num_written = stbsp_snprintf(buffer, k_buf_size, format, (f64)val);
    auto str = String(buffer, (usize)num_written);
    if (auto dot_index = Find(str, '.')) {
        if (ContainsOnly(str.SubSpan(*dot_index + 1), '0')) str = {str.data, *dot_index};
    }
    return Append(ctx, str);
}

ErrorCodeOr<void> WriteOpenContainer(WriteContext& ctx, char c);

ErrorCodeOr<void> WriteCloseContainer(WriteContext& ctx, char c);

} // namespace detail

void ResetWriter(WriteContext& ctx);

ErrorCodeOr<void> WriteKey(WriteContext& ctx, String key);

//
PUBLIC ErrorCodeOr<void> WriteObjectBegin(WriteContext& ctx) { return detail::WriteOpenContainer(ctx, '{'); }
PUBLIC ErrorCodeOr<void> WriteObjectEnd(WriteContext& ctx) { return detail::WriteCloseContainer(ctx, '}'); }

PUBLIC ErrorCodeOr<void> WriteArrayBegin(WriteContext& ctx) { return detail::WriteOpenContainer(ctx, '['); }
PUBLIC ErrorCodeOr<void> WriteArrayEnd(WriteContext& ctx) { return detail::WriteCloseContainer(ctx, ']'); }

//
ErrorCodeOr<void> WriteKeyObjectBegin(WriteContext& ctx, String key);
ErrorCodeOr<void> WriteKeyArrayBegin(WriteContext& ctx, String key);

//
PUBLIC ErrorCodeOr<void> WriteValue(WriteContext& ctx, Integral auto val) {
    using namespace detail;
    TRY(WriteValueIndent(ctx));
    return Append(ctx, IntToString(val, {.base = IntToStringOptions::Base::Decimal}));
}

PUBLIC ErrorCodeOr<void> WriteValue(WriteContext& ctx, FloatingPoint auto val) {
    using namespace detail;
    TRY(WriteValueIndent(ctx));
    return WriteFloat(ctx, val);
}

ErrorCodeOr<void> WriteValue(WriteContext& ctx, bool val);

ErrorCodeOr<void> WriteNull(WriteContext& ctx);

ErrorCodeOr<void> WriteValue(WriteContext& ctx, String val);

// RFC 3339 UTC string
ErrorCodeOr<void> WriteValue(WriteContext& ctx, DateAndTime val);

//

template <typename Type>
concept TypeWithWriteValue = requires(WriteContext& ctx, Type val) {
    { WriteValue(ctx, val) };
};

PUBLIC ErrorCodeOr<void> WriteKeyValue(WriteContext& ctx, String key, TypeWithWriteValue auto val) {
    TRY(WriteKey(ctx, key));
    return WriteValue(ctx, val);
}

ErrorCodeOr<void> WriteKeyNull(WriteContext& ctx, String key);

// Passing a string literal was getting incorrectly interpreted as a bool,
// so we specialise for that case.
template <usize N>
PUBLIC ErrorCodeOr<void> WriteValue(WriteContext& ctx, char const (&arr)[N]) {
    return WriteValue(ctx, String(arr));
}

template <typename Type>
requires(!CharacterType<Type>)
PUBLIC ErrorCodeOr<void> WriteValue(WriteContext& ctx, Span<Type> const& val) {
    TRY(WriteArrayBegin(ctx));
    for (auto const& v : val)
        TRY(WriteValue(ctx, v));
    TRY(WriteArrayEnd(ctx));
    return k_success;
}

template <usize N>
PUBLIC ErrorCodeOr<void> WriteKeyValue(WriteContext& ctx, String key, char const (&arr)[N]) {
    return WriteKeyValue(ctx, key, String(arr));
}

// Taken by reference so that the whole of the fixed storage isn't copied.
template <usize k_capacity>
PUBLIC ErrorCodeOr<void> WriteValue(WriteContext& ctx, BoundedString<k_capacity> const& val) {
    return WriteValue(ctx, val.Items());
}

template <usize k_capacity>
PUBLIC ErrorCodeOr<void> WriteKeyValue(WriteContext& ctx, String key, BoundedString<k_capacity> const& val) {
    return WriteKeyValue(ctx, key, val.Items());
}

} // namespace json
