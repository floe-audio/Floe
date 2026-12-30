// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

struct NativeHandleSizes {
    usize thread;
    usize mutex;
    usize recursive_mutex;
    usize cond_var;
    usize sema;
};

static constexpr NativeHandleSizes NativeHandleSizes() {
    if constexpr (IS_LINUX)
        return {.thread = 8, .mutex = 40, .recursive_mutex = 40, .cond_var = 48, .sema = 32};
    else if constexpr (IS_MACOS)
        return {.thread = 8, .mutex = 64, .recursive_mutex = 64, .cond_var = 48, .sema = 4};
    else if constexpr (IS_WINDOWS)
        return {.thread = 8, .mutex = 8, .recursive_mutex = 40, .cond_var = 8, .sema = 8};
    return {.thread = 8, .mutex = 40, .recursive_mutex = 40, .cond_var = 8, .sema = 8};
}

void SleepThisThread(int milliseconds);
void YieldThisThread();

u64 CurrentThreadId(); // signal-safe

void SetCurrentThreadPriorityRealTime();

constexpr static usize k_max_thread_name_size = 16;
// tag_only will tag the thread ID with our thread_local name, rather than attempt to
// set the thread using the OS.
void SetThreadName(String name, bool tag_only);
// The result is a view of either the buffer or storage that lasts as long as the thread. A buffer of
// k_max_thread_name_size is always big enough.
Optional<String> ThreadName(Span<char> buffer, bool tag_only);

// We use this primarily in assertions to check what is the main thread. It's a 'logical' main thread, various
// threads can be the main thread at different times.
extern thread_local u8 g_is_logical_main_thread;

// This is re-entrant safe. If it returns false, there's already a thread that is the logical main thread.
#define PROTECT_MAIN_THREAD_WITH_MUTEX 1
[[nodiscard]] bool EnterLogicalMainThread();
void LeaveLogicalMainThread();

// For a thread that makes its own private instance of something that normally belongs to the main thread:
// satisfies the instance's main-thread assertions without waiting for, or excluding, the real main thread.
// Nothing that's shared with the real main thread can be used in this scope.
struct ScopedPrivateMainThread {
    NON_COPYABLE(ScopedPrivateMainThread);
    ScopedPrivateMainThread() { ++g_is_logical_main_thread; }
    ~ScopedPrivateMainThread() { --g_is_logical_main_thread; }
};

namespace detail {
void AssertThreadNameIsValid(String name);
void SetThreadLocalThreadName(String name);
Optional<String> GetThreadLocalThreadName();
} // namespace detail

struct ThreadStartOptions {
    Optional<usize> stack_size {};
};

class Thread {
  public:
    NON_COPYABLE(Thread);

    Thread();
    ~Thread();

    Thread(Thread&& other);
    Thread& operator=(Thread&& other);

    using StartFunction = TrivialFixedSizeFunction<256, void()>;

    void Start(StartFunction&& function, String name, ThreadStartOptions options = {});
    void Detach();
    void Join();
    bool Joinable() const;

    // Private.
    struct ThreadStartData {
        ThreadStartData(StartFunction&& f, String name, ThreadStartOptions o)
            : start_function(Move(f))
            , options(o) {
            detail::AssertThreadNameIsValid(name);
            Assign(thread_name, name);
        }
        void StartThread() {
            SetThreadName(thread_name, false);
            start_function();
        }

        // private
        StartFunction start_function;
        ThreadStartOptions options;
        BoundedString<k_max_thread_name_size> thread_name {};
    };

  private:
    OpaqueHandle<NativeHandleSizes().thread> m_thread {};
#if !IS_WINDOWS
    bool m_active {};
#endif
};

// This class is based on Jeff Preshing's Semaphore class
// Copyright (c) 2015 Jeff Preshing
// SPDX-License-Identifier: Zlib
// https://github.com/preshing/cpp11-on-multicore
class Semaphore {
  public:
    Semaphore(int initialCount = 0);
    ~Semaphore();
    NON_COPYABLE(Semaphore);

    void Wait();
    bool TryWait();
    bool TimedWait(u64 microseconds);
    void Signal(int count);
    void Signal();

  private:
    OpaqueHandle<NativeHandleSizes().sema> m_sema;
};

// These atomics are just a wrapper around the compiler instrinsics:
// https://gcc.gnu.org/onlinedocs/gcc-4.9.2/gcc/_005f_005fatomic-Builtins.html
//
// It's the same as the C/C++ memory model: https://en.cppreference.com/w/cpp/atomic/memory_order.
//
// Helpful articles on atomics and memory ordering:
// - https://accu.org/journals/overload/32/182/teodorescu/
// - https://dev.to/kprotty/understanding-atomics-and-memory-ordering-2mom
//
// NOTE: __ATOMIC_CONSUME is also available but we're not using it here. cppreference says "The specification
// of release-consume ordering is being revised, and the use of memory_order_consume is temporarily
// discouraged"

enum class LoadMemoryOrder : u8 {
    Relaxed = __ATOMIC_RELAXED,

    // Ensures all memory operations declared after actually happen after it.
    Acquire = __ATOMIC_ACQUIRE,

    // Same as Acquire, except guarantees a single total modification ordering of all the operations that are
    // tagged SequentiallyConsistent. Not commonly needed. It's useful when there's multiple atomic variables
    // at play.
    SequentiallyConsistent = __ATOMIC_SEQ_CST,
};

enum class StoreMemoryOrder : u8 {
    Relaxed = __ATOMIC_RELAXED,

    // Ensures that all memory operations declared before it actually happen before it.
    Release = __ATOMIC_RELEASE,

    // Same as Release, except guarantees a single total modification ordering of all the operations that are
    // tagged SequentiallyConsistent. Not commonly needed. It's useful when there's multiple atomic variables
    // at play.
    SequentiallyConsistent = __ATOMIC_SEQ_CST,
};

// Read-Modify-Write memory order
enum class RmwMemoryOrder : u8 {
    Relaxed = __ATOMIC_RELAXED,
    Acquire = __ATOMIC_ACQUIRE,
    Release = __ATOMIC_RELEASE,
    AcquireRelease = __ATOMIC_ACQ_REL, // both acquire and release
    SequentiallyConsistent = __ATOMIC_SEQ_CST,
};

template <TriviallyCopyable Type>
struct Atomic {
    constexpr Atomic() : raw(Type {}) {}
    constexpr Atomic(Type v) : raw(v) {}
    constexpr Atomic(Type v, StoreMemoryOrder memory_order) { Store(v, memory_order); }

    NON_COPYABLE_AND_MOVEABLE(Atomic);

    ALWAYS_INLINE void Store(Type v, StoreMemoryOrder memory_order) {
        __c11_atomic_store(&raw, v, (int)memory_order);
    }

    ALWAYS_INLINE Type Load(LoadMemoryOrder memory_order) const {
        return __c11_atomic_load(&raw, (int)memory_order);
    }

    // Returns the previous value.
    ALWAYS_INLINE Type Exchange(Type desired, RmwMemoryOrder memory_order) {
        return __c11_atomic_exchange(&raw, desired, (int)memory_order);
    }

    // CompareExchange:
    // - Returns true if the exchange succeeded.
    // - If expected != desired, 'expected' is updated with the actual value.
    // - The failure memory order must not be stronger than the success memory order.
    // - Weak may fail spuriously, strong will not. Use strong unless you are already in a loop that can
    //   handle spurious failures.
    ALWAYS_INLINE bool CompareExchangeWeak(Type& expected,
                                           Type desired,
                                           RmwMemoryOrder success_rmw_memory_order,
                                           LoadMemoryOrder failure_load_memory_order) {
        return __c11_atomic_compare_exchange_weak(&raw,
                                                  &expected,
                                                  desired,
                                                  (int)success_rmw_memory_order,
                                                  (int)failure_load_memory_order);
    }

    ALWAYS_INLINE bool CompareExchangeStrong(Type& expected,
                                             Type desired,
                                             RmwMemoryOrder success_rmw_memory_order,
                                             LoadMemoryOrder failure_load_memory_order) {
        return __c11_atomic_compare_exchange_strong(&raw,
                                                    &expected,
                                                    desired,
                                                    (int)success_rmw_memory_order,
                                                    (int)failure_load_memory_order);
    }

#define ATOMIC_INTEGER_METHOD(name, builtin, op)                                                             \
    template <Integral U = Type>                                                                             \
    ALWAYS_INLINE Type Fetch##name(Type v, RmwMemoryOrder memory_order) {                                    \
        return builtin(&raw, v, (int)memory_order);                                                          \
    }                                                                                                        \
    template <Integral U = Type>                                                                             \
    ALWAYS_INLINE Type name##Fetch(Type v, RmwMemoryOrder memory_order) {                                    \
        return builtin(&raw, v, (int)memory_order) op v;                                                     \
    }

    ATOMIC_INTEGER_METHOD(Add, __c11_atomic_fetch_add, +)
    ATOMIC_INTEGER_METHOD(Sub, __c11_atomic_fetch_sub, -)
    ATOMIC_INTEGER_METHOD(And, __c11_atomic_fetch_and, &)
    ATOMIC_INTEGER_METHOD(Or, __c11_atomic_fetch_or, |)
    ATOMIC_INTEGER_METHOD(Xor, __c11_atomic_fetch_xor, ^)
    ATOMIC_INTEGER_METHOD(Nand, __c11_atomic_fetch_nand, &~)

    static_assert(sizeof(Type) != 0);
    static_assert(__c11_atomic_is_lock_free(sizeof(Type)));

    _Atomic(Type) raw;
};

// futex
enum class WaitResult : u8 { WokenOrSpuriousOrNotExpected, TimedOut };
enum class NumWaitingThreads : u8 { One, All };
// Checks if value == expected, if so, it waits until wake() is called, if not, it returns. Can also return
// spuriously. Similar to std::atomic<>::wait().
WaitResult WaitIfValueIsExpected(Atomic<u32>& value, u32 expected, Optional<u32> timeout_milliseconds = {});
void WakeWaitingThreads(Atomic<u32>& value, NumWaitingThreads num_waiters);

// Same as WaitIfValueIsExpected, but without spurious returns. Returns false if timed out.
bool WaitIfValueIsExpectedStrong(Atomic<u32>& value, u32 expected, Optional<u32> timeout_milliseconds = {});

// Tracks a single timeout across multiple waits.
struct WaitDeadline {
    explicit WaitDeadline(Optional<u32> timeout_milliseconds);

    // Nullopt if there is no timeout, 0 if the timeout has expired. Never rounds down to 0.
    Optional<u32> RemainingMilliseconds() const;

    Optional<u32> timeout_milliseconds;
    s64 start_time_point_raw {};
};

// llvm-project/libc/src/__support/threads/sleep.h
inline static void SpinLoopPause() {
#if defined(__X86_64__)
    __builtin_ia32_pause();
#elif defined(__ARM_ARCH)
    __builtin_arm_isb(0xf);
#endif
}

class AtomicFlag {
  public:
    bool ExchangeTrue(RmwMemoryOrder mem_order) { return __atomic_test_and_set(&m_flag, (int)mem_order); }
    void StoreFalse(StoreMemoryOrder mem_order) { __atomic_clear(&m_flag, (int)mem_order); }

  private:
    bool volatile m_flag {};
};

struct AtomicCountdown {
    NON_COPYABLE(AtomicCountdown);

    explicit AtomicCountdown(u32 initial_value) : counter(initial_value) {}

    void CountDown(u32 steps = 1) {
        auto const current = counter.SubFetch(steps, RmwMemoryOrder::AcquireRelease);
        if (current == 0)
            WakeWaitingThreads(counter, NumWaitingThreads::All);
        else
            ASSERT(current < LargestRepresentableValue<u32>());
    }

    void Increase(u32 steps = 1) { counter.FetchAdd(steps, RmwMemoryOrder::AcquireRelease); }

    bool TryWait() const { return counter.Load(LoadMemoryOrder::Acquire) == 0; }

    WaitResult WaitUntilZero(Optional<u32> timeout_ms = {}) {
        while (true) {
            auto const current = counter.Load(LoadMemoryOrder::Acquire);
            ASSERT(current < LargestRepresentableValue<u32>());
            if (current == 0) return WaitResult::WokenOrSpuriousOrNotExpected;
            if (WaitIfValueIsExpected(counter, current, timeout_ms) == WaitResult::TimedOut)
                return WaitResult::TimedOut;
        }
        return WaitResult::WokenOrSpuriousOrNotExpected;
    }

    Atomic<u32> counter;
};

inline void AtomicThreadFence(RmwMemoryOrder memory_order) { __atomic_thread_fence(int(memory_order)); }
inline void AtomicSignalFence(RmwMemoryOrder memory_order) { __atomic_signal_fence(int(memory_order)); }

struct CallOnceFlag {
    bool Called() const { return v.Load(LoadMemoryOrder::Acquire) == k_called; }
    bool Calling() const { return v.Load(LoadMemoryOrder::Acquire) == k_calling; }
    void Reset() { v.Store(k_not_called, StoreMemoryOrder::Release); }

    static constexpr u32 k_not_called = 0;
    static constexpr u32 k_calling = 1;
    static constexpr u32 k_called = 2;
    Atomic<u32> v = k_not_called;
};

// If the function hasn't been called before, it will call it once, even if multiple threads run this function
// at the same time. In any case, after this function returns, the function has been called.
// Same as pthread_once.
PUBLIC void CallOnce(CallOnceFlag& flag, FunctionRef<void()> function) {
    if (flag.v.Load(LoadMemoryOrder::Acquire) != CallOnceFlag::k_called) {
        // IMPROVE: probably faster to use a mutex here but we want to avoid initialising a global mutex at
        // the moment (pthread_mutex_init, InitializeCriticalSection) because the order of initialisation of
        // global objects with constructors can be bug-prone.

        u32 expected = CallOnceFlag::k_not_called;
        if (flag.v.CompareExchangeStrong(expected,
                                         CallOnceFlag::k_calling,
                                         RmwMemoryOrder::AcquireRelease,
                                         LoadMemoryOrder::Acquire)) {
            function();
            flag.v.Store(CallOnceFlag::k_called, StoreMemoryOrder::Release);
            WakeWaitingThreads(flag.v, NumWaitingThreads::All);
        } else {
            while (flag.v.Load(LoadMemoryOrder::Acquire) != CallOnceFlag::k_called)
                if (WaitIfValueIsExpected(flag.v, CallOnceFlag::k_calling, 4000u) == WaitResult::TimedOut)
                    Panic("Possible recursive call to CallOnce");
        }
    }
    ASSERT_EQ(flag.v.Load(LoadMemoryOrder::Relaxed), CallOnceFlag::k_called);
}

// Futex-based mutex, possibly slower than the pthread/CriticalSection based mutexes, but doesn't require
// any initialisation.
// This based on Zig's Mutex
// https://github.com/ziglang/zig/blob/master/lib/std/Thread/Mutex.zig
// Copyright (c) Zig contributors
// SPDX-License-Identifier: MIT
struct MutexThin {
    static constexpr u32 k_unlocked = 0;
    static constexpr u32 k_locked = 1;
    static constexpr u32 k_contended = 2;

    Atomic<u32> state = k_unlocked;

    // Returns false if timed out.
    bool Lock(Optional<u32> timeout_ms = {}) {
        if (!TryLock()) return LockSlow(timeout_ms);
        return true;
    }

    bool TryLock() {
        u32 expected = k_unlocked;
        return state.CompareExchangeWeak(expected,
                                         k_locked,
                                         RmwMemoryOrder::Acquire,
                                         LoadMemoryOrder::Relaxed);
    }

    // Returns false if timed out.
    bool LockSlow(Optional<u32> timeout_ms = {}) {
        if (state.Load(LoadMemoryOrder::Relaxed) == k_contended) {
            if (WaitIfValueIsExpected(state, k_contended, timeout_ms) == WaitResult::TimedOut) return false;
        }

        while (state.Exchange(k_contended, RmwMemoryOrder::Acquire) != k_unlocked)
            if (WaitIfValueIsExpected(state, k_contended, timeout_ms) == WaitResult::TimedOut) return false;

        return true;
    }

    void Unlock() {
        auto const s = state.Exchange(k_unlocked, RmwMemoryOrder::Release);
        ASSERT(s != k_unlocked);

        if (s == k_contended) WakeWaitingThreads(state, NumWaitingThreads::One);
    }
};

// As above, based on Zig's RecursiveMutex
struct MutexThinRecursive {
    static constexpr u64 k_invalid_thread_id = ~(u64)0;

    MutexThin mutex {};
    Atomic<u64> thread_id = k_invalid_thread_id;
    usize lock_count = 0;

    bool Lock() {
        u64 const current_thread_id = CurrentThreadId();
        if (thread_id.Load(LoadMemoryOrder::Relaxed) != current_thread_id) {
            mutex.Lock();
            ASSERT_EQ(lock_count, 0uz);
            thread_id.Store(current_thread_id, StoreMemoryOrder::Relaxed);
        }
        ++lock_count;
        return true;
    }

    bool TryLock() {
        u64 const current_thread_id = CurrentThreadId();
        if (thread_id.Load(LoadMemoryOrder::Relaxed) != current_thread_id) {
            if (!mutex.TryLock()) return false;
            ASSERT_EQ(lock_count, 0uz);
            thread_id.Store(current_thread_id, StoreMemoryOrder::Relaxed);
        }
        ++lock_count;
        return true;
    }

    void Unlock() {
        ASSERT(lock_count > 0, "Unlocking a mutex that is not locked");
        --lock_count;

        if (lock_count == 0) {
            thread_id.Store(k_invalid_thread_id, StoreMemoryOrder::Relaxed);
            mutex.Unlock();
        }
    }
};

struct CountedInitFlag {
    u32 counter = 0;
    MutexThin mutex {};
};

PUBLIC void CountedInit(CountedInitFlag& flag, FunctionRef<void()> function) {
    flag.mutex.Lock();
    DEFER { flag.mutex.Unlock(); };
    if (flag.counter == 0) function();
    flag.counter += 1;
}

PUBLIC void CountedDeinit(CountedInitFlag& flag, FunctionRef<void()> function) {
    flag.mutex.Lock();
    DEFER { flag.mutex.Unlock(); };
    ASSERT(flag.counter > 0, "mismatched CountedInit/CountedDeinit");
    flag.counter -= 1;
    if (flag.counter == 0) function();
}

struct WorkSignaller {
    void Signal() {
        if (flag.Exchange(k_signalled, RmwMemoryOrder::AcquireRelease) == k_not_signalled)
            WakeWaitingThreads(flag, NumWaitingThreads::One);
    }
    void WaitUntilSignalledOrSpurious(Optional<u32> timeout_milliseconds = {}) {
        if (flag.Exchange(k_not_signalled, RmwMemoryOrder::AcquireRelease) == k_not_signalled)
            WaitIfValueIsExpected(flag, k_not_signalled, timeout_milliseconds);
    }

    void WaitUntilSignalled(Optional<u32> timeout_milliseconds = {}) {
        if (flag.Exchange(k_not_signalled, RmwMemoryOrder::AcquireRelease) == k_not_signalled) do {
                WaitIfValueIsExpected(flag, k_not_signalled, timeout_milliseconds);
            } while (flag.Load(LoadMemoryOrder::Acquire) == k_not_signalled);
    }

    static constexpr u32 k_signalled = 1;
    static constexpr u32 k_not_signalled = 0;

    // We initialise using a release store because other threads need to see the not-signalled state. That
    // isn't guaranteed if we use Atomic<>'s default constructor which is non-atomic. Thread sanitizer picked
    // this up.
    Atomic<u32> flag {k_not_signalled, StoreMemoryOrder::Release};
};

struct Mutex {
    Mutex();
    ~Mutex();
    void Lock();
    bool TryLock();
    void Unlock();

    NON_COPYABLE_AND_MOVEABLE(Mutex);

    OpaqueHandle<NativeHandleSizes().mutex> mutex;
};

struct RecursiveMutex {
    RecursiveMutex();
    ~RecursiveMutex();
    void Lock();
    bool TryLock();
    void Unlock();

    NON_COPYABLE_AND_MOVEABLE(RecursiveMutex);

    OpaqueHandle<NativeHandleSizes().recursive_mutex> mutex;
};

struct ScopedMutexLock {
    ScopedMutexLock(Mutex& l) : mutex(l) { l.Lock(); }
    ~ScopedMutexLock() { mutex.Unlock(); }

    Mutex& mutex;
};

class ConditionVariable {
  public:
    ConditionVariable();
    ~ConditionVariable();

    void Wait(ScopedMutexLock& lock);
    void TimedWait(ScopedMutexLock& lock, u64 wait_ms);
    void WakeOne();
    void WakeAll();

  private:
    OpaqueHandle<NativeHandleSizes().cond_var> m_cond_var;
};

class MovableScopedMutexLock {
  public:
    NON_COPYABLE(MovableScopedMutexLock);

    MovableScopedMutexLock(Mutex& l) : m_l(&l) { l.Lock(); }
    ~MovableScopedMutexLock() {
        if (m_locked) m_l->Unlock();
    }

    MovableScopedMutexLock(MovableScopedMutexLock&& other) : m_locked(other.m_locked), m_l(other.m_l) {
        other.m_l = nullptr;
        other.m_locked = false;
    }

    void Unlock() {
        m_l->Unlock();
        m_locked = false;
    }

  private:
    bool m_locked {true};
    Mutex* m_l;
};

template <typename Type>
class MutexProtected {
  public:
    using ValueType = Type;

    MutexProtected() = default;

    template <typename... Args>
    requires(ConstructibleWithArgs<Type, Args...>)
    constexpr MutexProtected(Args&&... value) : m_value(Forward<Args>(value)...) {}

    decltype(auto) Use(auto&& function) {
        ScopedMutexLock const lock(mutex);
        return function(m_value);
    }

    Type& GetWithoutMutexProtection() { return m_value; }

    Mutex mutex {};

  private:
    Type m_value;
};

class SpinLock {
  public:
    void Lock() {
        while (m_lock_flag.ExchangeTrue(RmwMemoryOrder::Acquire)) {
        }
    }

    bool TryLock() { return !m_lock_flag.ExchangeTrue(RmwMemoryOrder::Acquire); }

    void Unlock() { m_lock_flag.StoreFalse(StoreMemoryOrder::Release); }

  private:
    AtomicFlag m_lock_flag = {};
};

class ScopedSpinLock {
  public:
    ScopedSpinLock(SpinLock& l) : m_l(l) { l.Lock(); }
    ~ScopedSpinLock() { m_l.Unlock(); }

  private:
    SpinLock& m_l;
};

// This is a low-overhead 'future' implementation that uses atomics and futexes. It's quite low-level but also
// low-overhead and uncomplicated.
//
// It wraps a payload (Type) with the machinery for 2 threads to communicate about the filling of the payload:
// you can wait for the result, cancel the operation, check if it's done, etc. For example, it might be used
// by the UI thread and a worker thread to communicate about the result of file-read.
//
// It's designed for a single producer thread and a single consumer thread. It doesn't concern itself with
// memory management. Typically, the consumer thread owns this object, and gives a reference to the producer
// thread.
//
// Futures should almost always call ShutdownAndRelease() before being destroyed.
//
// e.g.:
//
// Consumer thread:
// if (future.IsInactive() && async_work_needed) {
//     future.SetPending();
//
//     AddJobOnWorkerThread([&future, do_slow_work, cleanup_function]() mutable {
//         if (future.TrySetRunning()) { // False if cancelled.
//             auto result = do_slow_work();
//             cleanup_function();
//             future.SetResult(Move(result));
//         } else {
//             cleanup_function();
//         }
//         future.SetProducerDone(); // The consumer may destroy `future` from here.
//     });
// }
//
// // Run periodically on the consumer thread:
// if (auto const result = future.TryReleaseResult()) {
//     // use result...
// }
//
// // Consumer thread:
// if (shutdown_requested) {
//     auto _ = future.ShutdownAndRelease(); // Ensure no worker is using `future`.
// }
//
template <typename Type>
struct Future {
    using ValueType = Type;

    enum class Status : u8 {
        Inactive, // Unscheduled, no result.
        Pending, // Scheduled to be filled but not started yet. Consumer must not read result.
        Running, // Producer is doing the work. Consumer must not read result.
        Finished, // Result is valid.
    };

    // The cancel bit is set/cleared by the consumer thread. The producer never changes it. The producer
    // thread can check for the presence of this bit and cancel work if needed.
    static constexpr u32 k_cancel_bit = 1u << 31;

    // The producer-using bit is set when work is scheduled and cleared by the producer thread in
    // SetProducerDone(). The presence of this bit signifies that the producer is still using the Future and
    // the consumer must not delete it.
    static constexpr u32 k_producer_using_bit = 1u << 30;

    // Set by the producer when it acts on a cancellation that arrived before it started running. From then
    // on the cancellation can't be undone.
    static constexpr u32 k_cancel_acknowledged_bit = 1u << 29;

    static constexpr u32 k_status_mask = ~(k_cancel_bit | k_producer_using_bit | k_cancel_acknowledged_bit);

    static bool IsInProgress(u32 s) {
        return IsAnyOf(s & k_status_mask, Array {(u32)Status::Pending, (u32)Status::Running});
    }
    static bool IsCancelled(u32 s) { return s & k_cancel_bit; }
    static bool IsFinished(u32 s) { return (s & k_status_mask) == (u32)Status::Finished; }
    static bool IsInactive(u32 s) { return (s & k_status_mask) == (u32)Status::Inactive; }
    // Only once this is true may the consumer destroy the Future without waiting. A Future that is no longer
    // in progress can still be in use by the producer until it calls SetProducerDone().
    static bool IsProducerDone(u32 s) { return !IsInProgress(s) && !(s & k_producer_using_bit); }

    // Thread-safe.
    bool IsFinished() const { return IsFinished(status.Load(LoadMemoryOrder::Acquire)); }
    bool HasResult() const { return IsFinished(); }
    bool IsCancelled() const { return IsCancelled(status.Load(LoadMemoryOrder::Acquire)); }
    bool IsInProgress() const { return IsInProgress(status.Load(LoadMemoryOrder::Acquire)); }
    bool IsInactive() const { return IsInactive(status.Load(LoadMemoryOrder::Acquire)); }
    bool IsProducerDone() const { return IsProducerDone(status.Load(LoadMemoryOrder::Acquire)); }
    // Use with the static Is* functions:
    u32 AcquireStatus() const { return status.Load(LoadMemoryOrder::Acquire); }

    // Consumer thread. Extracts the result if finished, resets the Future to Inactive.
    Optional<Type> TryReleaseResult() {
        if (IsFinished()) {
            Type v = Move(RawResult());
            Reset();
            return v;
        } else
            return {};
    }

    // Consumer thread
    Type& Result() {
        ASSERT(IsFinished());
        return RawResult();
    }

    // Consumer thread
    Type ReleaseResult() {
        ASSERT(IsFinished());
        Type v = Move(RawResult());
        Reset();
        return v;
    }

    // Consumer thread
    void Reset() {
        ASSERT(!IsInProgress());
        // Wait for the producer to finish touching this object before we allow it to be reused or
        // destroyed. The producer must call SetProducerDone() very shortly after the status transitions to
        // Finished/Inactive, so this spin is brief.
        SpinUntilProducerDone();
        if constexpr (!TriviallyCopyable<Type>) {
            if (IsFinished()) RawResult().~Type();
        }
        status.Store((u32)Status::Inactive, StoreMemoryOrder::Release);
    }

    // Consumer thread. Returns false if timed out.
    bool WaitUntilProducerDone(Optional<u32> timeout_milliseconds = {}) {
        WaitDeadline const deadline {timeout_milliseconds};
        while (true) {
            auto const s = status.Load(LoadMemoryOrder::Acquire);
            if (IsProducerDone(s)) return true;

            auto const remaining_milliseconds = deadline.RemainingMilliseconds();
            if (remaining_milliseconds && *remaining_milliseconds == 0) return false;

            if (IsInProgress(s))
                WaitIfValueIsExpected(status, s, remaining_milliseconds);
            else
                SpinLoopPause(); // Clearing the producer-using bit doesn't wake waiters.
        }
    }

    // Consumer thread. Doesn't wait, just sets the cancel bit. Returns true if we successfully cancelled,
    bool Cancel() {
        auto const current = status.Load(LoadMemoryOrder::Acquire);

        if (IsInactive(current) || IsFinished(current)) return false;
        if (IsCancelled(current)) return true;

        auto const prev = status.FetchOr(k_cancel_bit, RmwMemoryOrder::AcquireRelease);
        if (!(prev & k_cancel_bit)) {
            // NOTE: if a producer thread was to call this, it would need to wake waiters here.
            return true;
        }

        return false;
    }

    // Consumer thread. Undoes Cancel() so that work which is already scheduled is done after all, rather than
    // having to be scheduled again. Returns true if the work is still pending or running, with no
    // cancellation. Returns false if there's no such work: nothing is scheduled, it has already finished, or
    // the producer has already acted on the cancellation. In that last case, schedule again once the
    // producer is done.
    [[nodiscard]] bool TryUncancel() {
        auto current = status.Load(LoadMemoryOrder::Acquire);
        while (true) {
            if (!IsInProgress(current)) return false;
            if (!(current & k_cancel_bit)) return true;
            if (current & k_cancel_acknowledged_bit) return false;

            if (status.CompareExchangeWeak(current,
                                           current & ~k_cancel_bit,
                                           RmwMemoryOrder::AcquireRelease,
                                           LoadMemoryOrder::Acquire))
                return true;
        }
    }

    // Consumer thread
    // Cancels, waits for finishing if needed and resets the status. Returns the value if there is one. Once
    // this function returns, the producer thread is done with this Future (so long as it honours the Future
    // API).
    [[nodiscard]] Optional<Type> ShutdownAndRelease(Optional<u32> timeout_milliseconds = {}) {
        auto const s = status.Load(LoadMemoryOrder::Acquire);
        switch ((Status)(s & k_status_mask)) {
            case Status::Finished:
                if (s & k_producer_using_bit) SpinUntilProducerDone();
                return ReleaseResult();

            case Status::Inactive: Reset(); return {};

            case Status::Pending:
            case Status::Running: {
                if (!(s & k_cancel_bit)) status.FetchOr(k_cancel_bit, RmwMemoryOrder::AcquireRelease);
                if (!WaitUntilProducerDone(timeout_milliseconds))
                    Panic("Future::ShutdownAndRelease timed out");
                if (IsFinished()) return ReleaseResult();
                Reset();
                return {};
            }
        }
    }

    // Producer thread.
    // Returns true if we successfully set to running, false if we were cancelled. Either way, the producer
    // is still using this object and must call SetProducerDone() when it has finished with it.
    [[nodiscard]] bool TrySetRunning() {
        while (true) {
            auto current = status.Load(LoadMemoryOrder::Acquire);
            ASSERT((current & k_status_mask) == (u32)Status::Pending);
            ASSERT(current & k_producer_using_bit);

            if (current & k_cancel_bit) {
                // The consumer can undo the cancellation right up until we acknowledge it.
                if (status.CompareExchangeWeak(current,
                                               current | k_cancel_acknowledged_bit,
                                               RmwMemoryOrder::AcquireRelease,
                                               LoadMemoryOrder::Acquire))
                    return false;
                continue;
            }

            if (status.CompareExchangeWeak(current,
                                           (u32)Status::Running | k_producer_using_bit,
                                           RmwMemoryOrder::AcquireRelease,
                                           LoadMemoryOrder::Acquire))
                return true;
        }
    }

    // Producer thread. The final step: after this returns, you must not touch this object again and the
    // consumer is free to destroy it. Call it after SetResult(), or after TrySetRunning() returned false.
    void SetProducerDone() {
        auto const current = status.Load(LoadMemoryOrder::Acquire);
        ASSERT(current & k_producer_using_bit);

        switch ((Status)(current & k_status_mask)) {
            case Status::Pending: {
                // We were cancelled before we could start running. We set to Inactive instead of Finished
                // because the Finished state suggests that there is a valid payload. We retain the cancel bit
                // so that a reader can see what happened.
                ASSERT(current & k_cancel_bit);
                ASSERT(current & k_cancel_acknowledged_bit);
                status.Store((u32)Status::Inactive | k_cancel_bit | k_producer_using_bit,
                             StoreMemoryOrder::Release);

                // The producer-using bit ensures we are safe to wake the waiters using the still-valid
                // 'status' memory.
                WakeWaitingThreads(status, NumWaitingThreads::All);
                break;
            }
            case Status::Finished: break;
            case Status::Inactive:
            case Status::Running: PanicIfReached();
        }

        status.FetchAnd(~k_producer_using_bit, RmwMemoryOrder::Release);
    }

    // Producer/consumer thread. This is the first step in scheduling work.
    void SetPending() {
        ASSERT(IsInactive());
        // A producer that saw a cancellation may be about to clear the producer-using bit; the one we set
        // must not be the one it clears.
        SpinUntilProducerDone();
        status.Store((u32)Status::Pending | k_producer_using_bit, StoreMemoryOrder::Release);
    }

    // Producer thread. Sets the result; the consumer can see it from here. The producer is still using
    // this object: it may continue to do so (and to use anything else that the consumer keeps alive until
    // the producer is done) until it calls SetProducerDone().
    void SetResult(Type const& v) {
        PLACEMENT_NEW(&result_storage) Type(v);
        SetFinished();
    }

    // Producer thread. As above.
    void SetResult(Type&& v) {
        PLACEMENT_NEW(&result_storage) Type(Move(v));
        SetFinished();
    }

    // Consumer thread. Private.
    void SpinUntilProducerDone() {
        while (status.Load(LoadMemoryOrder::Acquire) & k_producer_using_bit) {
            // Busy spin - this should be very brief.
            SpinLoopPause();
        }
    }

    // Private.
    Type& RawResult() { return *(Type*)result_storage.data; }

    // Private.
    void SetFinished() {
        while (true) {
            auto current = status.Load(LoadMemoryOrder::Acquire);

            // We should only be here if TrySetRunning succeeded.
            ASSERT((Status)(current & k_status_mask) == Status::Running);
            ASSERT(current & k_producer_using_bit);

            // Try to exchange to finished, ensuring we retain the cancel bit. We might have been cancelled
            // while running - we couldn't act on it, but we retain the information for the reader to see.
            if (status.CompareExchangeWeak(current,
                                           (u32)Status::Finished | k_producer_using_bit |
                                               (current & k_cancel_bit),
                                           RmwMemoryOrder::AcquireRelease,
                                           LoadMemoryOrder::Acquire))
                break;
        }

        WakeWaitingThreads(status, NumWaitingThreads::All);
    }

    ~Future() {
        auto const s = status.Load(LoadMemoryOrder::Relaxed);
        ASSERT(IsProducerDone(s));
        if constexpr (!TriviallyCopyable<Type>) {
            if (IsFinished(s)) RawResult().~Type();
        }
    }

    alignas(Type) Array<u8, sizeof(Type)> result_storage {};
    Atomic<u32> status {(u32)Status::Inactive};
};
