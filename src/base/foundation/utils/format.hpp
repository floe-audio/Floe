// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <stb_sprintf.h>

#include "base/foundation/container/array_list.hpp"
#include "base/foundation/container/bounded_string.hpp"
#include "base/foundation/container/span.hpp"
#include "base/foundation/container/tagged_union.hpp"
#include "base/foundation/error/error_code.hpp"
#include "base/foundation/universal_defs.hpp"
#include "base/foundation/utils/geometry.hpp"
#include "base/foundation/utils/random.hpp"
#include "base/foundation/utils/string.hpp"
#include "base/foundation/utils/time.hpp"
#include "base/foundation/utils/writer.hpp"

/*

IMPROVE: use the type-system and structs to configure format options instead of character codes. e.g.:
    Format("Float is {}", Arg(5.92013f, {.float_precision = 2}));
    Format("Int is {}", Arg(2340931, .{.hex = true, .show_plus = true}));
Instead of:
    Format("{.2}", 5.92013f);
    Format("{x+}", 2340931);
It's more verbose but I think it could be a system that is more more extensible and easier to understand. We
can put whatever we want in the Args options struct rather than having to use character codes.


Simple string formatting that covers the cases that we need for now. Uses python-like curly braces for
formatting.

Cool feature: you can wrap an argument to the format function with DumpStruct to dump the struct using
clang's __builtin_dump_struct, useful for debugging. e.g. Format("{}", DumpStruct(my_object));

Format (..., "{}: {}", val, "hi");

Inside the {} you can have various things as shown in the table below.
- <number> means any integer.

type                 | code       | description
-------------------------------------------------------------------------------------------------------------
any                  | <number>   | THIS MUST BE FIRST. The minimum number of characters for the value. This
                                  | is padded with spaces unless this number starts with a 0. e.g. 4 (padded
                                  | with spaces) or 04 (padded with 0).
f32 or f64           | g          | Auto-float (uses scientific notation if needed)
f32 or f64           | .<number>  | float precision e.g. {.2}
integer              | x          | Hexadecimal (lowercase)
integer              | X          | Hexadecimal (uppercase)
integer              | +          | Show a + if the number is positive
ErrorCode            | u          | Don't print the debug info of the error
DateAndTime          | t          | Print as RFC 3339 with UTC timezone

*/

constexpr usize k_rfc3339_utc_size = "YYYY-MM-ddTHH:mm:ss.sssZ"_s.size;

struct FormatOptions {
    bool auto_float_format = false;
    bool lowercase_hex = false;
    bool uppercase_hex = false;
    bool show_plus = false;
    String float_precision {};
    bool is_string_literal {};
    bool error_debug_info = true;
    u64 required_width {};
    char padding_character {};
    bool rfc3339_utc = false;
};

PUBLIC constexpr ErrorCodeOr<void>
PadToRequiredWidthIfNeeded(Writer& writer, FormatOptions options, usize size) {
    if (options.required_width && size < options.required_width)
        TRY(writer.WriteCharRepeated(options.padding_character, options.required_width - size));
    return k_success;
}

template <Scalar Type>
constexpr auto ScalarToInt(Type x) {
    if constexpr (Pointer<Type>)
        return (uintptr)x;
    else if constexpr (Enum<Type>)
        return (UnderlyingType<Type>)x;
    else
        return x;
}

template <typename T>
concept TypeWithCustomValueToString =
    requires(T value, Writer& writer, FormatOptions options) { CustomValueToString(writer, value, options); };

struct IntToStringOptions {
    enum class Base : u8 { Decimal, Hexadecimal, Base32 };
    Base base = Base::Decimal;
    bool include_sign = false;
    bool capitalize = false;
};

template <Integral IntType>
PUBLIC constexpr usize IntToString(IntType num, char* buffer, IntToStringOptions options = {}) {
    if (num == 0) {
        buffer[0] = '0';
        return 1;
    }

    using UnsignedType = MakeUnsigned<IntType>;

    UnsignedType base {};
    switch (options.base) {
        case IntToStringOptions::Base::Decimal: base = 10; break;
        case IntToStringOptions::Base::Hexadecimal: base = 16; break;
        case IntToStringOptions::Base::Base32: base = 32; break;
    }

    bool const is_negative = SignedInt<IntType> && num < 0;
    // Negating in the unsigned type so that the minimum value doesn't overflow.
    auto magnitude = is_negative ? (UnsignedType)(UnsignedType(0) - (UnsignedType)num) : (UnsignedType)num;

    // Start with the end of the buffer
    char* ptr = buffer;

    do {
        *ptr++ = (options.capitalize ? "0123456789ABCDEFGHIJKLMNPQRSTVWX"
                                     : "0123456789abcdefghijklmnpqrstvwx")[magnitude % base];
        magnitude /= base;
    } while (magnitude != 0);

    if constexpr (SignedInt<IntType>) {
        if (is_negative)
            *ptr++ = '-';
        else if (options.include_sign)
            *ptr++ = '+';
    }

    *ptr = '\0';

    // Reverse the string
    auto const length = (usize)(ptr - buffer);
    char* start = buffer;
    char* end = buffer + length - 1;
    while (start < end) {
        char const temp = *start;
        *start = *end;
        *end = temp;
        start++;
        end--;
    }

    return length;
}

template <Integral IntType>
PUBLIC constexpr BoundedString<32> IntToString(IntType num, IntToStringOptions options = {}) {
    BoundedString<32> result {};
    result.size = IntToString(num, result.data.data, options);
    return result;
}

template <Struct T>
struct DumpStructWrapper {
    T const& value;
};
template <typename T>
constexpr DumpStructWrapper<T> DumpStruct(T const& x) {
    return {x};
}

struct DumpStructContext {
    Writer& writer;
    usize pos {};
    char buffer[4000];
};

static constexpr void DumpStructSprintf(DumpStructContext& ctx, char const* format, auto... args) {
    auto const size_remaining = (int)(ArraySize(ctx.buffer) - ctx.pos);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-security"
#pragma clang diagnostic ignored "-Wdouble-promotion"
    auto const n = stbsp_snprintf(ctx.buffer + ctx.pos, size_remaining, format, args...);
#pragma clang diagnostic pop

    ASSERT(n >= 0);

    auto const num_written = Min(size_remaining, n);
    ctx.pos += (usize)num_written;
}

enum class FormatArgKind : u8 { SignedInt, UnsignedInt, Float, String, Char, Nullopt, Custom };

struct FormatArg;

namespace details {

using WriteCustomFunction = ErrorCodeOr<void> (*)(Writer& writer,
                                                  void const* value,
                                                  FormatOptions const& options);

struct CustomFormatArg {
    void const* value;
    WriteCustomFunction write;
};
struct StringFormatArg {
    char const* data;
    usize size;
};

} // namespace details

// A type-erased argument. It doesn't own anything: it must not outlive the value it was made from.
struct FormatArg {
    FormatArgKind kind;
    union {
        s64 signed_int;
        u64 unsigned_int;
        f64 floating_point;
        char character;
        details::StringFormatArg string;
        details::CustomFormatArg custom;
    };
};

ErrorCodeOr<void> WriteFormatArg(Writer& writer, FormatArg const& arg, FormatOptions const& options);
ErrorCodeOr<void> FormatArgsToWriter(Writer& writer, String format, Span<FormatArg const> args);

template <typename T>
PUBLIC ErrorCodeOr<void> ValueToString(Writer& writer, T const& value, FormatOptions const& options);

namespace details {

ErrorCodeOr<void> WriteErrorCode(Writer& writer, void const* value, FormatOptions const& options);
ErrorCodeOr<void> WriteDateAndTime(Writer& writer, void const* value, FormatOptions const& options);
ErrorCodeOr<void> WriteSourceLocation(Writer& writer, void const* value, FormatOptions const& options);

template <typename Type>
PUBLIC ErrorCodeOr<void> WriteCustom(Writer& writer, void const* erased_value, FormatOptions const& options) {
    auto const& value = *(Type const*)erased_value;

    if constexpr (TypeWithCustomValueToString<Type>) {
        return CustomValueToString(writer, value, options);
    }

    else if constexpr (IsSpecializationOf<Type, TaggedUnion>) {
        ErrorCodeOr<void> result = k_success;
        value.Visit([&](auto const& x) { result = ValueToString(writer, x, options); });
        return result;
    }

    else if constexpr (Integral<Type> && sizeof(Type) > sizeof(u64)) {
        char buffer[64];
        auto const size = IntToString(value,
                                      buffer,
                                      {
                                          .base = (options.lowercase_hex || options.uppercase_hex)
                                                      ? IntToStringOptions::Base::Hexadecimal
                                                      : IntToStringOptions::Base::Decimal,
                                          .include_sign = options.show_plus,
                                          .capitalize = options.uppercase_hex,
                                      });
        TRY(PadToRequiredWidthIfNeeded(writer, options, size));
        TRY(writer.WriteChars(String {buffer, size}));
        return k_success;
    }

    else if constexpr (IsSpecializationOf<Type, Span>) {
        // IMPROVE: support width option
        ASSERT(options.required_width == 0);
        TRY(writer.WriteChar('{'));
        for (auto const& i : value) {
            TRY(ValueToString(writer, i, options));
            if (&i != &Last(value)) TRY(writer.WriteChars(", "_s));
        }
        TRY(writer.WriteChar('}'));
        return k_success;
    }

    else if constexpr (IsSpecializationOf<Type, DumpStructWrapper>) {
        DumpStructContext ctx {.writer = writer};
        // NOLINTNEXTLINE(readability-redundant-parentheses): false positive
        __builtin_dump_struct(&value.value, DumpStructSprintf, ctx);
        if (ctx.pos != ArraySize(ctx.buffer)) --ctx.pos;
        TRY(writer.WriteChars(String {ctx.buffer, ctx.pos}));
        return k_success;
    }

    else if constexpr (Same<Type, Rect>) {
        // IMPROVE: support width option
        ASSERT(options.required_width == 0);
        TRY(writer.WriteChar('('));
        TRY(ValueToString(writer, value.pos, options));
        TRY(writer.WriteChars(", "_s));
        TRY(ValueToString(writer, value.size, options));
        TRY(writer.WriteChar(')'));
        return k_success;
    }

    else if constexpr (Same<Type, UiSize>) {
        // IMPROVE: support width option
        ASSERT(options.required_width == 0);
        TRY(writer.WriteChar('('));
        TRY(ValueToString(writer, value.width, options));
        TRY(writer.WriteChars(", "_s));
        TRY(ValueToString(writer, value.height, options));
        TRY(writer.WriteChar(')'));
        return k_success;
    }

    else if constexpr (Vector<Type>) {
        ASSERT(options.required_width == 0); // IMPROVE: support width option
        constexpr auto k_num_elements = NumVectorElements<Type>();
        TRY(writer.WriteChar('('));
        for (auto const i : Range(k_num_elements)) {
            TRY(ValueToString(writer, value[i], options));
            if (i != k_num_elements - 1) TRY(writer.WriteChars(", "_s));
        }
        TRY(writer.WriteChar(')'));
        return k_success;
    }

    else
        static_assert(
            false,
            "Unsupported type for formatting, either add it to the function or define CustomValueToString function for it");

    PanicIfReached();
    return k_success;
}

template <typename T>
PUBLIC_INLINE FormatArg MakeFormatArg(T const& value) {
    using Type = RemoveCV<T>;

    auto const from_string = [](String str) {
        return FormatArg {.kind = FormatArgKind::String, .string = {str.data, str.size}};
    };
    auto const from_custom = [&](WriteCustomFunction write) {
        return FormatArg {.kind = FormatArgKind::Custom, .custom = {&value, write}};
    };

    if constexpr (TypeWithCustomValueToString<Type>)
        return from_custom(WriteCustom<Type>);
    else if constexpr (IsSpecializationOf<Type, Optional>) {
        if (value.HasValue()) return MakeFormatArg(*value);
        return {.kind = FormatArgKind::Nullopt, .unsigned_int = 0};
    } else if constexpr (FloatingPoint<Type>) {
        static_assert(sizeof(Type) <= sizeof(f64));
        return {.kind = FormatArgKind::Float, .floating_point = (f64)value};
    } else if constexpr (Same<Type, char>)
        return {.kind = FormatArgKind::Char, .character = value};
    else if constexpr (Same<Type, bool>)
        return from_string(value ? "true"_s : "false"_s);
    else if constexpr (Same<Type, SourceLocation>)
        return from_custom(WriteSourceLocation);
    else if constexpr (Same<Type, DateAndTime>)
        return from_custom(WriteDateAndTime);
    else if constexpr (Convertible<Type, String> || ConstructibleWithArgs<String, Type>)
        return from_string(String {value});
    else if constexpr (Convertible<Type, char const*>)
        return from_string(FromNullTerminated(value));
    else if constexpr (EnumWithCount<Type>)
        return from_string(EnumToString(value));
    else if constexpr (IsSpecializationOf<Type, TaggedUnion>)
        return from_custom(WriteCustom<Type>);
    else if constexpr (Integral<Type> || Enum<Type> || Convertible<AddConst<Type>, void const*>) {
        auto const integer = ScalarToInt(value);
        using IntType = RemoveCV<decltype(integer)>;
        if constexpr (sizeof(IntType) > sizeof(u64))
            return from_custom(WriteCustom<Type>);
        else if constexpr (SignedInt<IntType>)
            return {.kind = FormatArgKind::SignedInt, .signed_int = (s64)integer};
        else
            return {.kind = FormatArgKind::UnsignedInt, .unsigned_int = (u64)integer};
    } else if constexpr (Same<Type, ErrorCode>)
        return from_custom(WriteErrorCode);
    else
        return from_custom(WriteCustom<Type>);
}

template <usize k_num_args>
struct FormatArgArray {
    operator Span<FormatArg const>() const { return {items, k_num_args}; }
    FormatArg items[k_num_args ? k_num_args : 1];
};

MutableString FormatArgsToOwnedString(Allocator& allocator, String format, Span<FormatArg const> args);
struct FormatToFixedResult {
    usize size;
    bool truncated;
};
FormatToFixedResult FormatArgsToFixed(Span<char> dest, String format, Span<FormatArg const> args);
AllocatingWriter::OwnedAllocation FormatArgsToAllocation(Allocator& allocator,
                                                         Span<u8> allocation,
                                                         usize used,
                                                         String format,
                                                         Span<FormatArg const> args);
void FormatArgsToMemoryWriter(MemoryWriter& writer, String format, Span<FormatArg const> args);

} // namespace details

template <typename T>
PUBLIC ErrorCodeOr<void> ValueToString(Writer& writer, T const& value, FormatOptions const& options) {
    return WriteFormatArg(writer, details::MakeFormatArg(value), options);
}

// Converts a parameter pack to something that can be passed as a Span<FormatArg const>. It refers to the
// args, so only use it directly in a function call. A macro rather than a function so that there isn't
// another template instantiation for every combination of argument types.
#define ERASED_FORMAT_ARGS(args)                                                                             \
    details::FormatArgArray<sizeof...(args)> {                                                               \
        {                                                                                                    \
            details::MakeFormatArg(args)...                                                                  \
        }                                                                                                    \
    }

// Writer
//=================================================
template <typename... Args>
PUBLIC ErrorCodeOr<void> FormatToWriter(Writer& writer, String format, Args const&... args) {
    return FormatArgsToWriter(writer, format, ERASED_FORMAT_ARGS(args));
}

// Whatever doesn't fit in dest is dropped.
template <UnsignedInt PosType, typename... Args>
PUBLIC void FormatAdvanceTruncating(PosType& pos, Span<char> dest, String format, Args const&... args) {
    ASSERT(pos <= dest.size);
    pos += (PosType)details::FormatArgsToFixed(dest.SubSpan(pos), format, ERASED_FORMAT_ARGS(args)).size;
}

// Whatever doesn't fit in dest is dropped.
template <usize k_capacity, typename... Args>
PUBLIC void FormatAdvanceTruncating(BoundedString<k_capacity>& dest, String format, Args const&... args) {
    auto const result = details::FormatArgsToFixed(Span<char> {dest.data}.SubSpan(dest.size),
                                                   format,
                                                   ERASED_FORMAT_ARGS(args));
    dest.size += result.size;
    if (result.truncated) DropPartialUtf8CharacterAtEnd(dest);
}

// Returns false, leaving dest as it was, if the formatted text doesn't fit.
template <usize k_capacity, typename... Args>
[[nodiscard]] PUBLIC bool
TryFormatAdvance(BoundedString<k_capacity>& dest, String format, Args const&... args) {
    auto const result = details::FormatArgsToFixed(Span<char> {dest.data}.SubSpan(dest.size),
                                                   format,
                                                   ERASED_FORMAT_ARGS(args));
    if (result.truncated) return false;
    dest.size += result.size;
    return true;
}

// The formatted text must fit.
template <usize k_capacity, typename... Args>
PUBLIC void FormatAdvance(BoundedString<k_capacity>& dest, String format, Args const&... args) {
    auto const fits = TryFormatAdvance(dest, format, args...);
    ASSERT(fits);
}

template <typename... Args>
PUBLIC inline ErrorCodeOr<void> FormatAppendLine(Writer& writer, String format, Args const&... args) {
    TRY(FormatToWriter(writer, format, args...));
    TRY(writer.WriteChar('\n'));
    return k_success;
}

PUBLIC inline ErrorCodeOr<void> FormatAppendRaw(Writer& writer, auto const& arg) {
    return ValueToString(writer, arg, FormatOptions {});
}

PUBLIC inline ErrorCodeOr<void> FormatAppendLineRaw(Writer& writer, auto const& arg) {
    TRY(ValueToString(writer, arg, FormatOptions {}));
    TRY(writer.WriteChar('\n'));
    return k_success;
}

// Char buffer
// We tend to ignore writer errors here because we don't handle memory allocation failure anyways
//=================================================
namespace details {

// The list's allocation is lent to the writer for the duration, so the list is empty while formatting.
template <AllocatedList ListType, typename... Args>
requires(Same<typename ListType::ValueType, char>)
PUBLIC inline void
AppendFormatted(ListType& output, Allocator& allocator, String format, Args const&... args) {
    auto const lent_allocation = output.AllocatedSpan();
    auto const lent_used = output.size;
    output.items = {};
    output.capacity_bytes = 0;
    auto const returned =
        FormatArgsToAllocation(allocator, lent_allocation, lent_used, format, ERASED_FORMAT_ARGS(args));
    output.items = {(char*)returned.allocation.data, returned.used};
    output.capacity_bytes = returned.allocation.size;
}

} // namespace details

template <typename... Args>
PUBLIC inline void
FormatAppend(ArrayList<char>& output, Allocator& allocator, String format, Args const&... args) {
    Reserve(output, allocator, output.size + (format.size * 2));
    details::AppendFormatted(output, allocator, format, args...);
}

template <typename AllocatorSource, typename... Args>
PUBLIC inline void
FormatAppend(OwningArrayList<char, AllocatorSource>& output, String format, Args const&... args) {
    Reserve(output, output.size + (format.size * 2));
    details::AppendFormatted(output, AllocatorSource::Instance(), format, args...);
}

// Replaces the contents.
template <typename... Args>
PUBLIC inline void
FormatAssign(ArrayList<char>& output, Allocator& allocator, String format, Args const&... args) {
    Clear(output);
    FormatAppend(output, allocator, format, args...);
}

// Replaces the contents.
template <typename AllocatorSource, typename... Args>
PUBLIC inline void
FormatAssign(OwningArrayList<char, AllocatorSource>& output, String format, Args const&... args) {
    Clear(output);
    FormatAppend(output, format, args...);
}

template <typename... Args>
PUBLIC inline void FormatAppend(MemoryWriter& output, String format, Args const&... args) {
    details::FormatArgsToMemoryWriter(output, format, ERASED_FORMAT_ARGS(args));
}

// The formatted text must fit.
template <usize k_size, typename... Args>
PUBLIC_INLINE BoundedString<k_size> FormatInline(String format, Args const&... args) {
    BoundedString<k_size> result;
    FormatAdvance(result, format, args...);
    return result;
}

// Whatever doesn't fit is dropped.
template <usize k_size, typename... Args>
PUBLIC_INLINE BoundedString<k_size> FormatInlineTruncating(String format, Args const&... args) {
    BoundedString<k_size> result;
    FormatAdvanceTruncating(result, format, args...);
    return result;
}

template <typename... Args>
PUBLIC inline MutableString Format(Allocator& a, String format, Args const&... args) {
    return details::FormatArgsToOwnedString(a, format, ERASED_FORMAT_ARGS(args));
}

//=================================================
struct StringReplacement {
    String find;
    String replacement;
};

PUBLIC MutableString FormatStringReplace(Allocator& a,
                                         String text,
                                         Span<StringReplacement const> replacements) {
    if (replacements.size == 0) return a.Clone(text);

    ArrayList<char> result {};
    Reserve(result, a, text.size * 2 / 3);

    while (text.size) {
        bool found = false;
        for (auto r : replacements) {
            if (StartsWithSpan(text, r.find)) {
                AppendSpan(result, a, r.replacement);
                text.RemovePrefix(r.find.size);
                found = true;
            }
        }
        if (!found) {
            Append(result, a, text[0]);
            text.RemovePrefix(1);
        }
    }

    return ToOwnedSpan(result, a);
}

PUBLIC MutableString FormatJoin(Allocator& a, Span<String const> strings, String separator = {}) {
    if (strings.size == 0) return {};

    auto const total_size = TotalSize(strings) + (separator.size * (strings.size - 1));
    auto result = a.Alloc<char>(total_size);
    usize pos = 0;
    for (auto const [i, part] : Enumerate(strings)) {
        WriteAdvance(pos, result, part);
        if (separator.size && i != strings.size - 1) WriteAdvance(pos, result, separator);
    }

    return result;
}

[[nodiscard]] PUBLIC MutableString FormatJoinAppendResizeAllocation(Allocator& a,
                                                                    MutableString allocated_path,
                                                                    Span<String const> strings,
                                                                    String separator = {}) {
    if (!strings.size) return allocated_path;
    auto result = a.Realloc(allocated_path,
                            allocated_path.size,
                            allocated_path.size + TotalSize(strings) + (separator.size * (strings.size - 1)));
    usize pos = allocated_path.size;
    for (auto const [i, part] : Enumerate(strings)) {
        WriteAdvance(pos, result, part);
        if (separator.size && i != strings.size - 1) WriteAdvance(pos, result, separator);
    }

    return result;
}

// Whatever doesn't fit is dropped.
template <usize k_size>
PUBLIC_INLINE BoundedString<k_size> FormatJoinInlineTruncating(Span<String const> strings,
                                                               String separator = {}) {
    BoundedString<k_size> result;
    for (auto const [i, part] : Enumerate(strings)) {
        if (result.size == k_size) break;
        WriteAdvanceTruncating(result, part);
        if (separator.size && i != strings.size - 1) WriteAdvanceTruncating(result, separator);
    }

    return result;
}

// The result is a view of the buffer, which must be at least 16 bytes.
PUBLIC String PrettyFileSize(Span<char> buffer, f64 size) {
    ASSERT(buffer.size >= 16);
    char const* units[] = {"B", "kB", "MB", "GB", "TB", "PB"};
    u32 unit = 0;

    // Max string: "1024.00 PB" (10 chars)
    if (size >= 1024.0 * 1024.0 * 1024.0 * 1024.0 * 1024.0 * 1024.0) return {};

    while (size >= 1024.0 && unit < 5) {
        size /= 1024.0;
        unit++;
    }

    auto const num_written =
        stbsp_snprintf(buffer.data, 16, unit >= 3 ? "%.2f %s" : "%.0f %s", size, units[unit]);
    ASSERT(num_written >= 0 && num_written < 16);
    return {buffer.data, (usize)num_written};
}

PUBLIC_INLINE BoundedString<16> PrettyFileSize(f64 size) {
    BoundedString<16> result;
    result.size = PrettyFileSize(Span<char> {result.data}, size).size;
    return result;
}

constexpr usize k_uuid_size = 32;

using UuidArray = Array<char, k_uuid_size>;

// Write 32 chars, using all 8 bytes of each u64
PUBLIC void Uuid(u64& seed, char* out) {
    for (usize i = 0; i < 4; i++) {
        u64 const r = RandomU64(seed);
        for (usize j = 0; j < 8; j++)
            out[(i * 8) + j] = "0123456789abcdef"[r >> (j * 4) & 0xf];
    }
}

PUBLIC String Uuid(u64& seed, Allocator& a) {
    auto result = a.Alloc<char>(k_uuid_size);
    Uuid(seed, result.data);
    return result;
}

PUBLIC UuidArray Uuid(u64& seed) {
    UuidArray result;
    Uuid(seed, (char*)result.data);
    return result;
}
