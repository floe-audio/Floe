// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/container/array.hpp"
#include "foundation/container/span.hpp"
#include "foundation/error/error_code.hpp"
#include "foundation/memory/allocators.hpp"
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

// Writing to memory can't fail, so code that knows it has one of the memory-backed writers below uses these
// rather than the error-returning functions on its writer.
#define INFALLIBLE_APPEND_FUNCTIONS                                                                          \
    void AppendBytes(Span<u8 const> bytes) {                                                                 \
        auto const outcome = writer.WriteBytes(bytes);                                                       \
        ASSERT_HOT(!outcome.HasError());                                                                     \
    }                                                                                                        \
    void AppendByte(u8 byte) {                                                                               \
        auto const outcome = writer.WriteByte(byte);                                                         \
        ASSERT_HOT(!outcome.HasError());                                                                     \
    }                                                                                                        \
    void Append(Span<char const> chars) { AppendBytes(chars.ToByteSpan()); }                                 \
    void AppendChar(char c) { AppendByte((u8)c); }                                                           \
    void AppendCharRepeated(char c, usize count) {                                                           \
        auto const outcome = writer.WriteCharRepeated(c, count);                                             \
        ASSERT_HOT(!outcome.HasError());                                                                     \
    }

// Based on Zig's std.Io.Writer.Allocating. Owns a growing allocation, and the writer's buffer is that whole
// allocation, so writes are an inline copy and drain only runs to grow it. buffer_used is the length of
// what's been written: Flush() is a no-op and DiscardBuffered() clears everything. Pass &writer to anything
// taking a Writer&, then read back with Written().
struct AllocatingWriter {
    explicit AllocatingWriter(Allocator& allocator) : allocator(allocator) {
        writer.object = this;
        writer.drain = Drain;
    }
    // Takes ownership of an allocation made with the allocator, and continues writing after its first
    // 'used' bytes.
    AllocatingWriter(Allocator& allocator, Span<u8> allocation, usize used) : AllocatingWriter(allocator) {
        ASSERT(used <= allocation.size);
        writer.buffer = allocation;
        writer.buffer_used = used;
    }
    NON_COPYABLE_AND_MOVEABLE(AllocatingWriter);

    ~AllocatingWriter() { FreeAllocation(); }

    Span<u8> Written() const { return {writer.buffer.data, writer.buffer_used}; }
    String WrittenString() const { return {(char const*)writer.buffer.data, writer.buffer_used}; }

    INFALLIBLE_APPEND_FUNCTIONS

    void Clear() { writer.buffer_used = 0; }

    void Reserve(usize capacity) {
        if (capacity > writer.buffer.size) Grow(capacity);
    }

    // Transfers ownership of the written bytes to the caller, shrunk to fit, and leaves the writer empty.
    Span<u8> ToOwnedSpan() {
        auto const size = writer.buffer_used;
        if (!size) {
            FreeAllocation();
            return {};
        }
        auto result = writer.buffer;
        if (result.size > size) {
            result = allocator.Resize({
                .allocation = writer.buffer,
                .new_size = size,
                .move_memory_handler = Allocator::MoveMemoryHandlerForType<u8>(&size),
            });
        }
        writer.buffer = {};
        writer.buffer_used = 0;
        return {result.data, size};
    }
    struct OwnedAllocation {
        Span<u8> allocation;
        usize used;
    };

    // Transfers ownership of the whole allocation to the caller, without shrinking it, and leaves the writer
    // empty.
    OwnedAllocation ToOwnedAllocation() {
        OwnedAllocation const result {writer.buffer, writer.buffer_used};
        writer.buffer = {};
        writer.buffer_used = 0;
        return result;
    }

    MutableString ToOwnedString() {
        auto const bytes = ToOwnedSpan();
        return {(char*)bytes.data, bytes.size};
    }

    static ErrorCodeOr<void> Drain(Writer& writer, Span<u8 const> bytes) {
        auto& self = *(AllocatingWriter*)writer.object;
        ASSERT(&self.writer == &writer);
        if (!bytes.size) return k_success;

        auto const old_allocation = writer.buffer;
        auto const required_size = writer.buffer_used + bytes.size;
        self.Grow(Max<usize>(64, old_allocation.size + (old_allocation.size / 2), required_size));
        if (writer.buffer.data != old_allocation.data)
            ASSERT(bytes.data >= old_allocation.data + old_allocation.size ||
                       bytes.data + bytes.size <= old_allocation.data,
                   "bytes being written came from the writer's freed allocation");

        CopyMemory(writer.buffer.data + writer.buffer_used, bytes.data, bytes.size);
        writer.buffer_used = required_size;
        return k_success;
    }

    void Grow(usize new_capacity) {
        writer.buffer = allocator.Reallocate<u8>(new_capacity, writer.buffer, writer.buffer_used, true);
        ASSERT(writer.buffer.size >= new_capacity);
    }

    void FreeAllocation() {
        if (writer.buffer.size) allocator.Free(writer.buffer);
        writer.buffer = {};
        writer.buffer_used = 0;
    }

    Allocator& allocator;
    Writer writer {};
};

// Based on Zig's std.Io.Writer.fixed. The writer's buffer is the caller's storage, so writes are an inline
// copy and buffer_used is the length of what's been written: Flush() is a no-op and DiscardBuffered() clears
// everything. Bytes that don't fit are dropped and 'truncated' is set. Pass &writer to anything taking a
// Writer&, then read back with Written().
struct FixedWriter {
    explicit FixedWriter(Span<u8> storage) {
        writer.buffer = storage;
        writer.object = this;
        writer.drain = Drain;
    }
    explicit FixedWriter(Span<char> storage) : FixedWriter(storage.ToByteSpan()) {}
    NON_COPYABLE_AND_MOVEABLE(FixedWriter);

    ~FixedWriter() { writer.buffer_used = 0; }

    Span<u8> Written() const { return {writer.buffer.data, writer.buffer_used}; }
    String WrittenString() const { return {(char const*)writer.buffer.data, writer.buffer_used}; }

    INFALLIBLE_APPEND_FUNCTIONS

    void Clear() {
        writer.buffer_used = 0;
        truncated = false;
    }

    static ErrorCodeOr<void> Drain(Writer& writer, Span<u8 const> bytes) {
        auto& self = *(FixedWriter*)writer.object;
        ASSERT(&self.writer == &writer);
        auto const fitting_size = Min(bytes.size, writer.buffer.size - writer.buffer_used);
        if (fitting_size) CopyMemory(writer.buffer.data + writer.buffer_used, bytes.data, fitting_size);
        writer.buffer_used += fitting_size;
        if (fitting_size != bytes.size) self.truncated = true;
        return k_success;
    }

    Writer writer {};
    bool truncated {};
};

#undef INFALLIBLE_APPEND_FUNCTIONS

template <typename T>
concept MemoryWriter = Same<T, AllocatingWriter> || Same<T, FixedWriter>;
