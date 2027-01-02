// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "threading.hpp"

ErrorCode ErrnoErrorCode(s64 error_code,
                         char const* info_for_developer = nullptr,
                         SourceLocation source_location = SourceLocation::Current());

// Strings can be empty
struct OsInfo {
    BoundedString<48> name; // never empty
    BoundedString<48> version;
    BoundedString<96> pretty_name;
    BoundedString<32> build;
    BoundedString<32> kernel_version;
    BoundedString<96> distribution_name; // linux only
    BoundedString<32> distribution_version; // linux only
    BoundedString<96> distribution_pretty_name; // linux only
};
OsInfo GetOsInfo();

String GetFileBrowserAppName();

struct SystemStats {
    static constexpr String Arch() {
        switch (k_arch) {
            case Arch::X86_64: return "x86_64"_s; break;
            case Arch::Aarch64: return "aarch64"_s; break;
        }
        return "";
    }
    u32 num_logical_cpus = 0;
    u32 page_size = 0;
    BoundedString<256> cpu_name {};
    double frequency_mhz = 0;
    usize total_ram_bytes = 0;
};

SystemStats GetSystemStats();

PUBLIC SystemStats const& CachedSystemStats() {
    static SystemStats const stats = GetSystemStats();
    return stats;
}

int CurrentProcessId();

void OpenFolderInFileBrowser(String path);
void OpenFileInDefaultApp(String path);
void OpenUrlInBrowser(String url);

// Starts a program that carries on by itself: we don't wait for it, it isn't left as our child, and it gets
// none of our open files. Returns once it's started, without knowing whether the program then ran properly.
// Linux only: macOS and Windows return an error.
ErrorCodeOr<void> StartDetachedProcess(String executable_path, Span<String const> arguments);

u64 RandomSeed();

void* AllocatePages(usize bytes);
void FreePages(void* ptr, usize bytes);
void TryShrinkPages(void* ptr, usize old_size, usize new_size);

// Malloc-like allocator but with alignment support.
struct Memory {
    Memory() = default;
    Memory(void* data, usize size) : data(data), size(size) {}
    Memory(Span<u8> span) : data(span.data), size(span.size) {}
    operator Span<u8>() const { return {(u8*)data, size}; }
    void* data;
    usize size;
};
struct AllocOptions {
    usize size;
    usize align = k_max_alignment;
    bool zero = false;
};
// IMPORTANT: the returned Memory.size may be larger than the requested size.
// If zero is false, the returned memory is uninitialised.
Memory GlobalAllocOversizeAllowed(AllocOptions options);
struct ReallocOptions {
    usize size;
    usize align = k_max_alignment;
};
Memory GlobalReallocOversizeAllowed(Memory allocation, ReallocOptions options);
void GlobalFree(Memory allocation);
void GlobalFreeNoSize(void* ptr);

// NOT thread-safe. Use only in single-threaded contexts. We use getenv() on Unix.
Optional<MutableString> GetEnvironmentVariable(char const* name, Allocator& a);
Optional<MutableString> GetEnvironmentVariable(String name, Allocator& a);

// LockableSharedMemory is never closed, we rely on the OS to clean it up which usually happens after reboot.
// The memory is shared between processes.
struct LockableSharedMemory {
    Span<u8> data; // initialised to 0
    OpaqueHandle<IS_WINDOWS ? 16 : 8> native;
};

// name must be alphanumeric 32 characters or less
ErrorCodeOr<LockableSharedMemory> CreateLockableSharedMemory(String name, usize size);
void LockSharedMemory(LockableSharedMemory& memory);
void UnlockSharedMemory(LockableSharedMemory& memory);

// Be careful with relative paths on Windows, they might not work as expected. Better to use abs paths.
enum class LibraryHandle : uintptr {};
ErrorCodeOr<LibraryHandle> LoadLibrary(String path);
ErrorCodeOr<void*> SymbolFromLibrary(LibraryHandle library, String symbol_name);
void UnloadLibrary(LibraryHandle library);

bool IsRunningUnderWine();

void WindowsRaiseException(u32 code);

// We can also use __builtin_debugtrap().
bool IsRunningUnderDebugger();

class Malloc final : public Allocator {
  public:
    Span<u8> DoAlloc(usize size, usize alignment) override {
        auto const mem = GlobalAllocOversizeAllowed({.size = size, .align = alignment});
        return {(u8*)mem.data, mem.size};
    }

    bool DoTryResizeInPlace(Span<u8> allocation, usize new_size) override {
        return new_size < allocation.size;
    }

    void DoFree(Span<u8> allocation) override {
        if constexpr (RUNTIME_SAFETY_CHECKS_ON) FillMemory(allocation.data, 0xCD, allocation.size);
        GlobalFree(allocation);
    }

    static Allocator& Instance() {
        static Malloc a;
        return a;
    }
};

// Allocate whole pages at a time: 4kb or 16kb each; this is the smallest size that the OS gives out.
class PageAllocator final : public Allocator {
    static usize AlignUpToPageSize(usize size) {
        auto const page_size = CachedSystemStats().page_size;
        ASSERT(page_size);
        return AlignForward(size, page_size);
    }

  public:
    Span<u8> DoAlloc(usize size, usize alignment) override {
        auto const request_page_size = AlignUpToPageSize(size);
        auto const mem = AllocatePages(request_page_size);
        if (mem == nullptr) return {};
        ASSERT_EQ(__builtin_align_up((u8*)mem, alignment), (u8*)mem);
        return {(u8*)mem, request_page_size};
    }

    bool DoTryResizeInPlace(Span<u8> allocation, usize new_size) override {
        auto const allocated_size = AlignUpToPageSize(allocation.size);
        if (new_size > allocation.size) return new_size <= allocated_size;
        TryShrinkPages(allocation.data, allocated_size, new_size);
        return true;
    }

    void DoFree(Span<u8> allocation) override {
        if (allocation.size == 0) return;
        FreePages(allocation.data, AlignUpToPageSize(allocation.size));
    }

    static Allocator& Instance() {
        static PageAllocator a;
        return a;
    }
};

template <typename Type>
using MallocArrayList = OwningArrayList<Type, Malloc>;

template <typename Type>
using PageArrayList = OwningArrayList<Type, PageAllocator>;

using OwnedString = OwnedSpan<char, Malloc>;

enum class StdStream : u8 { Out, Err };

// Unbuffered, signal-safe on Unix
ErrorCodeOr<void> StdPrint(StdStream stream, String str);
// A non-empty buffer means the writer must be flushed.
Writer StdWriter(StdStream stream, Span<u8> buffer = {});

Mutex& StdStreamMutex(StdStream stream);

void StdPrintErased(StdStream stream, String format, Span<FormatArg const> args);
void StdPrintErasedLocked(StdStream stream, String format, Span<FormatArg const> args);

template <typename... Args>
void StdPrintF(StdStream stream, String format, Args const&... args) {
    StdPrintErased(stream, format, ERASED_FORMAT_ARGS(args));
}
template <typename... Args>
void StdPrintFLocked(StdStream stream, String format, Args const&... args) {
    StdPrintErasedLocked(stream, format, ERASED_FORMAT_ARGS(args));
}

ErrorCodeOr<String> ReadAllStdin(Allocator& allocator);

enum class StdinReadResult : u8 { GotByte, Timeout, Eof, Error };
StdinReadResult ReadStdinByte(u8& out, u32 timeout_ms);

bool StdinIsTty();

s128 NanosecondsSinceEpoch(); // signal-safe
s64 MicrosecondsSinceEpoch(); // signal-safe
s128 NanosecondsSinceEpoch(DateAndTime const&);
DateAndTime LocalTimeFromNanosecondsSinceEpoch(s128 nanoseconds); // not signal-safe
DateAndTime UtcTimeFromNanosecondsSinceEpoch(s128 nanoseconds); // signal-safe

PUBLIC inline DateAndTime LocalTimeNow() {
    return LocalTimeFromNanosecondsSinceEpoch(NanosecondsSinceEpoch());
}

PUBLIC inline DateAndTime UtcTimeNow() { return UtcTimeFromNanosecondsSinceEpoch(NanosecondsSinceEpoch()); }

inline DateAndTime LocalTimeFromMicrosecondsSinceEpoch(s64 microseconds) {
    return LocalTimeFromNanosecondsSinceEpoch((s128)microseconds * 1'000);
}
inline DateAndTime UtcTimeFromMicrosecondsSinceEpoch(s64 microseconds) {
    return UtcTimeFromNanosecondsSinceEpoch((s128)microseconds * 1'000);
}

// RFC 3339, YYYY-MM-DDThh:mm:ss.sssZ
ErrorCodeOr<void> IsoUtcTimestamp(DateAndTime date, Writer& writer);

// A point in time. It has no defined reference. You can't get seconds-from-Epoch from it, for example.
class TimePoint {
  public:
    TimePoint() {}
    explicit TimePoint(s64 t) : m_time(t) {}
    static TimePoint Now();

    f64 SecondsFromNow() const { return Now() - *this; }
    s64 Raw() const { return m_time; }

    // returns seconds
    friend f64 operator-(TimePoint lhs, TimePoint rhs);
    friend TimePoint operator+(TimePoint t, f64 seconds);

    explicit operator bool() const { return m_time != 0; }

    constexpr bool operator<(TimePoint const& other) const { return m_time < other.m_time; }
    constexpr bool operator<=(TimePoint const& other) const { return m_time <= other.m_time; }
    constexpr bool operator>(TimePoint const& other) const { return m_time > other.m_time; }
    constexpr bool operator>=(TimePoint const& other) const { return m_time >= other.m_time; }
    constexpr bool operator==(TimePoint const& other) const { return m_time == other.m_time; }

  private:
    s64 m_time {};
};

f64 operator-(TimePoint lhs, TimePoint rhs);
TimePoint operator+(TimePoint t, f64 s);

struct Stopwatch {
    Stopwatch() : start(TimePoint::Now()) {}
    f64 SecondsElapsed() const { return TimePoint::Now() - start; }
    f64 MicrosecondsElapsed() const { return SecondsToMicroseconds(SecondsElapsed()); }
    f64 MillisecondsElapsed() const { return SecondsToMilliseconds(SecondsElapsed()); }
    void Reset() { start = TimePoint::Now(); }

    TimePoint start;
};

PUBLIC ErrorCodeOr<void> CustomValueToString(Writer& writer, Stopwatch value, FormatOptions options) {
    char buffer[32];
    auto const size =
        CheckedCast<usize>(stbsp_snprintf(buffer, sizeof(buffer), "%.4f ms", value.MillisecondsElapsed()));
    TRY(PadToRequiredWidthIfNeeded(writer, options, size));
    return writer.WriteChars({buffer, size});
}
