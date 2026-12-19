// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/container/contiguous.hpp"
#include "foundation/container/span.hpp"
#include "foundation/universal_defs.hpp"

PUBLIC constexpr usize Kb(usize kb) { return kb * 1024; }
PUBLIC constexpr usize Mb(usize mb) { return mb * 1024 * 1024; }
PUBLIC constexpr usize Gb(usize gb) { return gb * 1024 * 1024 * 1024; }

PUBLIC inline void ZeroMemory(Span<u8> bytes) {
    for (auto& b : bytes)
        b = 0;
}
PUBLIC inline void ZeroMemory(void* ptr, usize num_bytes) { ZeroMemory({(u8*)ptr, num_bytes}); }

PUBLIC inline void FillMemory(Span<u8> bytes, u8 value) {
    for (auto& b : bytes)
        b = value;
}
PUBLIC inline void FillMemory(void* ptr, u8 value, usize num_bytes) {
    FillMemory({(u8*)ptr, num_bytes}, value);
}

PUBLIC ALWAYS_INLINE void CopyMemory(void* destination, void const* source, usize num_bytes) {
    __builtin_memcpy(destination, source, num_bytes);
}

PUBLIC inline void CopyMemory(Span<u8> destination, Span<u8 const> source) {
    ASSERT(destination.size >= source.size);
    for (auto const i : Range(source.size))
        destination[i] = source[i];
}

// aka memmove
PUBLIC inline void MoveMemory(void* destination, void const* source, usize num_bytes) {
    if (destination == source) return;
    if (destination < source)
        for (auto const i : Range(num_bytes))
            ((u8*)destination)[i] = ((u8 const*)source)[i];
    else
        for (usize i = num_bytes - 1; i != usize(-1); --i)
            ((u8*)destination)[i] = ((u8 const*)source)[i];
}

PUBLIC inline bool MemoryIsEqual(void const* a, void const* b, usize num_bytes) {
    auto bytes_a = (u8 const*)a;
    auto bytes_b = (u8 const*)b;
    for (auto const i : Range(num_bytes))
        if (bytes_a[i] != bytes_b[i]) return false;
    return true;
}

constexpr usize NumBitsNeededToStore(unsigned long long val) {
    if (val == 0) return 1;
    return (sizeof(val) * 8) - (usize)__builtin_clzll(val);
}

static constexpr usize k_max_alignment = sizeof(void*) * 2;

// Minimum offset between two objects to avoid false sharing
// https://en.cppreference.com/w/cpp/thread/hardware_destructive_interference_size
// https://en.wikipedia.org/wiki/False_sharing
// The cppreference page suggests that, in certain cases, separating data accessed by multiple threads
// by this value can speed up things by 6x. FreeBSD's buf_ring.h uses this technique.
static constexpr usize k_destructive_interference_size = __GCC_DESTRUCTIVE_SIZE;

PUBLIC constexpr bool IsPowerOfTwo(usize v) { return !(v & (v - 1)); }
PUBLIC constexpr usize Power2Modulo(usize x, usize y) { return x & (y - 1); }

// https://jameshfisher.com/2018/03/30/round-up-power-2/
template <UnsignedInt T>
PUBLIC constexpr T NextPowerOf2(T x) {
    if (x <= 1) return 1;
    return 1 << ((u8)(sizeof(T) * 8) - (u8)__builtin_clzg(x - 1));
}

// Finds the next value that is aligned to 'alignment'
PUBLIC constexpr usize AlignForward(usize value, usize alignment) {
    return __builtin_align_up(value, alignment);
}

// returns true if the pointer is aligned to a multiple of 'alignment'
PUBLIC ALWAYS_INLINE constexpr bool IsAligned(void const* pointer, usize alignment) {
    return __builtin_is_aligned(pointer, alignment);
}

PUBLIC constexpr usize BytesToAddForAlignment(uintptr ptr, usize alignment) {
    ASSERT(IsPowerOfTwo(alignment));
    auto const m1 = alignment - 1;
    auto const aligned = ((ptr + m1) & ~m1);
    return aligned - ptr;
}

template <typename Type>
PUBLIC constexpr Span<u8 const> AsBytes(Type const& obj) {
    return {(u8 const*)&obj, sizeof(Type)};
}

// Nothing checks that src fits: dest's size isn't known.
template <typename DestType, typename Type>
PUBLIC constexpr void WriteAndIncrement(UnsignedInt auto& pos, DestType* dest, Type const& src) {
    if constexpr (requires(Type t) {
                      typename Type::ValueType;
                      requires sizeof(typename Type::ValueType) == sizeof(DestType);
                      { t.size } -> Convertible<usize>;
                      { t.data } -> Convertible<typename Type::ValueType const*>;
                  }) {
        __builtin_memcpy(&dest[pos], src.data, src.size * sizeof(DestType));
        pos += src.size;
    } else if constexpr ((Fundamental<Type> || Trivial<Type>) && sizeof(Type) == sizeof(DestType)) {
        dest[pos] = (DestType)src;
        pos += 1;
    } else {
        static_assert(false);
    }
}

// src must fit.
template <typename DestType, typename Type>
PUBLIC constexpr void WriteAndIncrement(UnsignedInt auto& pos, Span<DestType> dest, Type const& src) {
    ASSERT(pos <= dest.size);
    if constexpr (requires {
                      { src.size } -> Convertible<usize>;
                  })
        ASSERT(src.size <= dest.size - pos);
    else
        ASSERT(pos != dest.size);
    WriteAndIncrement(pos, dest.data, src);
}

// src must fit.
template <ContiguousContainer DestType, typename Type>
PUBLIC constexpr void WriteAndIncrement(UnsignedInt auto& pos, DestType& dest, Type const& src) {
    WriteAndIncrement(pos, Span<typename DestType::ValueType> {dest.data, dest.size}, src);
}

// Whatever doesn't fit in dest is dropped.
PUBLIC constexpr void WriteFittingAndIncrement(UnsignedInt auto& pos, Span<char> dest, String src) {
    ASSERT(pos <= dest.size);
    WriteAndIncrement(pos, dest.data, src.SubSpan(0, dest.size - pos));
}

// Replaces the contents of dest. Whatever doesn't fit is dropped.
PUBLIC constexpr void AssignFitting(UnsignedInt auto& size, Span<char> dest, String src) {
    size = 0;
    WriteFittingAndIncrement(size, dest, src);
}
