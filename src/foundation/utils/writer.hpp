// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/container/array.hpp"
#include "foundation/container/span.hpp"
#include "foundation/error/error_code.hpp"
#include "foundation/universal_defs.hpp"
#include "foundation/utils/memory.hpp"

// The buffer design is based on Zig's std.Io.Writer
// https://github.com/ziglang/zig
// Copyright (c) Zig contributors
// SPDX-License-Identifier: MIT
//
// Writes go into the buffer inline; the drain function is only called when the buffer can't hold them. A
// writer without a buffer drains every write immediately. A writer with a buffer must be flushed (or
// discarded) before it's destroyed.
struct Writer {
    // Must consume buffer[0..buffer_used] then bytes, and reset buffer_used to 0. Bytes may instead be left
    // in the buffer if they fit. If it fails, buffer_used is left as-is.
    using DrainFunction = ErrorCodeOr<void> (*)(Writer& writer, Span<u8 const> bytes);

    Writer() = default;
    Writer(Writer&&) = default;
    Writer& operator=(Writer&&) = default;
    NON_COPYABLE(Writer);

    ~Writer() { ASSERT(buffer_used == 0, "missing Flush()"); }

    ErrorCodeOr<void> WriteBytes(Span<u8 const> bytes) {
        if (bytes.size <= buffer.size - buffer_used) [[likely]] {
            if (bytes.size) CopyMemory(buffer.data + buffer_used, bytes.data, bytes.size);
            buffer_used += bytes.size;
            return k_success;
        }
        return drain(*this, bytes);
    }
    ErrorCodeOr<void> WriteByte(u8 byte) {
        if (buffer_used < buffer.size) [[likely]] {
            buffer.data[buffer_used++] = byte;
            return k_success;
        }
        return drain(*this, {&byte, 1});
    }
    ErrorCodeOr<void> WriteChar(char c) { return WriteByte((u8)c); }
    ErrorCodeOr<void> WriteChars(Span<char const> cs) { return WriteBytes(cs.ToByteSpan()); }

    ErrorCodeOr<void> WriteCharRepeated(char c, usize count) {
        Array<u8, 32> bytes;
        FillMemory(bytes, (u8)c);

        usize remaining = count;
        while (remaining > 0) {
            auto const to_write = Min(remaining, bytes.size);
            TRY(WriteBytes(Span<u8 const> {bytes}.SubSpan(0, to_write)));
            remaining -= to_write;
        }
        return k_success;
    }

    // If it fails, the buffered bytes are kept.
    ErrorCodeOr<void> Flush() {
        if (!buffer_used) return k_success;
        return drain(*this, {});
    }

    void DiscardBuffered() { buffer_used = 0; }

    void FlushOrDiscard() {
        auto _ = Flush();
        DiscardBuffered();
    }

    Span<u8> buffer {};
    usize buffer_used {};
    DrainFunction drain {};
    void* object {};
};

using WriterSinkFunction = ErrorCodeOr<void>(void* object, Span<u8 const> bytes);

// A writer that sends bytes to k_sink, buffering them in 'buffer' if it's not empty.
template <WriterSinkFunction* k_sink>
PUBLIC Writer WriterForSink(void* object, Span<u8> buffer = {}) {
    Writer result;
    result.buffer = buffer;
    result.object = object;
    result.drain = [](Writer& writer, Span<u8 const> bytes) -> ErrorCodeOr<void> {
        if (writer.buffer_used) {
            TRY(k_sink(writer.object, {writer.buffer.data, writer.buffer_used}));
            writer.buffer_used = 0;
        }
        if (bytes.size > writer.buffer.size) return k_sink(writer.object, bytes);
        if (bytes.size) CopyMemory(writer.buffer.data, bytes.data, bytes.size);
        writer.buffer_used = bytes.size;
        return k_success;
    };
    return result;
}
