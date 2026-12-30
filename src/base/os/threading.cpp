// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "threading.hpp"

#include "base/diagnostics/tracy_wrapped.hpp"
#include "base/foundation/foundation.hpp"
#include "base/testing/test_framework.hpp"

thread_local BoundedString<k_max_thread_name_size> g_thread_name {};

// We have 2 possible modes:
// - No mutex - just check for concurrent access and return false if there is.
// - Mutex - protect the main thread with a mutex so there is no possible way for concurrent access.
//
// As a plugin, we can't trust the host. Host's SHOULD not have multiple 'main threads' at the same time. This
// actually seems to be strict requirement of both CLAP and VST3 spec. But some hosts do not follow this rule.
//
// For example, pluginval and JUCE's hosting code "My VST3 HostApplication". This is not a hypothetical - it's
// been found in production.
//
// It actually quite simple to protect from this error by using a mutex. The performance cost should be
// incredibly low; correctly behaving hosts will have no contention at all, and incorrectly behaving hosts
// will just have a mutex lock/unlock around the main thread code.

thread_local u8 g_is_logical_main_thread = 0;

#if PROTECT_MAIN_THREAD_WITH_MUTEX
// We use a thin mutex so that we don't have an object that needs a constructor and destructor.
static MutexThinRecursive g_logical_main_thread_mutex {};
#else
static Atomic<u8> g_inside_main_thread {};
#endif

[[nodiscard]] bool EnterLogicalMainThread() {
#if PROTECT_MAIN_THREAD_WITH_MUTEX
    g_logical_main_thread_mutex.Lock();
#else
    // We check for concurrent access. If there is, we return false.
    auto expected = g_is_logical_main_thread;
    if (!g_inside_main_thread.CompareExchangeStrong(expected,
                                                    expected + 1,
                                                    RmwMemoryOrder::AcquireRelease,
                                                    LoadMemoryOrder::Relaxed)) [[unlikely]] {
        // The thread_local and the atomic variable are not in sync meaning there's already a thread
        // that's the logical main thread.
        return false;
    }

#endif
    ++g_is_logical_main_thread;
    return true;
}

// Only called if EnterLogicalMainThread() returned true.
void LeaveLogicalMainThread() {
#if PROTECT_MAIN_THREAD_WITH_MUTEX
    g_logical_main_thread_mutex.Unlock();
#else
    g_inside_main_thread.FetchSub(1, RmwMemoryOrder::Release);
#endif
    --g_is_logical_main_thread;
}

namespace detail {

void AssertThreadNameIsValid(String name) {
    ASSERT(name.size < k_max_thread_name_size, "Thread name is too long");
    for (auto c : name)
        ASSERT(c != ' ' && c != '_' && !IsUppercaseAscii(c),
               "Thread names must be lowercase and not contain spaces");
}

void SetThreadLocalThreadName(String name) {
    AssertThreadNameIsValid(name);
    Assign(g_thread_name, name);
    g_thread_name.data[g_thread_name.size] = '\0';
    tracy::SetThreadName(g_thread_name.data.data);
}

Optional<String> GetThreadLocalThreadName() {
    if (!g_thread_name.size) return k_nullopt;
    return g_thread_name.Items();
}

} // namespace detail

WaitDeadline::WaitDeadline(Optional<u32> timeout_milliseconds)
    : timeout_milliseconds(timeout_milliseconds)
    , start_time_point_raw(timeout_milliseconds ? TimePoint::Now().Raw() : 0) {}

Optional<u32> WaitDeadline::RemainingMilliseconds() const {
    if (!timeout_milliseconds) return k_nullopt;
    auto const elapsed_milliseconds =
        SecondsToMilliseconds(TimePoint::Now() - TimePoint {start_time_point_raw});
    auto const remaining_milliseconds = (f64)*timeout_milliseconds - elapsed_milliseconds;
    if (remaining_milliseconds <= 0) return 0u;
    return Min((u32)Ceil(remaining_milliseconds), *timeout_milliseconds);
}

bool WaitIfValueIsExpectedStrong(Atomic<u32>& value, u32 expected, Optional<u32> timeout_milliseconds) {
    WaitDeadline const deadline {timeout_milliseconds};

    while (value.Load(LoadMemoryOrder::Acquire) == expected) {
        auto const remaining_milliseconds = deadline.RemainingMilliseconds();
        if (remaining_milliseconds && *remaining_milliseconds == 0) return false;
        WaitIfValueIsExpected(value, expected, remaining_milliseconds);
    }

    return true;
}

TEST_CASE(TestFuture) {
    SUBCASE("future lifecycle states") {
        Future<int> future;

        // Initially inactive
        CHECK(future.IsInactive());
        CHECK(!future.IsFinished());
        CHECK(!future.IsInProgress());
        CHECK(!future.IsCancelled());

        // Set to pending
        future.SetPending();
        CHECK(!future.IsInactive());
        CHECK(future.IsInProgress());
        CHECK(!future.IsFinished());

        // Simulate TrySetRunning success
        CHECK(future.TrySetRunning());
        CHECK(future.IsInProgress());
        CHECK(!future.IsFinished());

        // Set result
        future.SetResult(123);
        CHECK(!future.IsInProgress());
        CHECK(future.IsFinished());
        CHECK(future.HasResult());
        CHECK_EQ(future.Result(), 123);

        // The producer still holds the future until it says otherwise.
        CHECK(!future.IsProducerDone());
        future.SetProducerDone();
        CHECK(future.IsProducerDone());
        CHECK_EQ(future.Result(), 123);

        // Reset back to inactive
        future.Reset();
        CHECK(future.IsInactive());
        CHECK(!future.IsFinished());
    }

    SUBCASE("future cancellation before running") {
        Future<int> future;
        future.SetPending();

        CHECK(future.Cancel());
        CHECK(future.IsCancelled());
        CHECK(future.IsInProgress());

        CHECK(!future.IsProducerDone());

        // TrySetRunning should fail, leaving the future in the producer's hands.
        CHECK(!future.TrySetRunning());
        CHECK(future.IsCancelled());
        CHECK(future.IsInProgress());
        CHECK(!future.IsProducerDone());

        future.SetProducerDone();
        CHECK(future.IsCancelled());
        CHECK(future.IsInactive());
        CHECK(future.IsProducerDone());
    }

    SUBCASE("producer is not done while the producer-using bit is set") {
        using F = Future<int>;
        CHECK(F::IsProducerDone((u32)F::Status::Inactive));
        CHECK(F::IsProducerDone((u32)F::Status::Inactive | F::k_cancel_bit));
        CHECK(F::IsProducerDone((u32)F::Status::Finished));
        CHECK(!F::IsProducerDone((u32)F::Status::Inactive | F::k_cancel_bit | F::k_producer_using_bit));
        CHECK(!F::IsProducerDone((u32)F::Status::Finished | F::k_producer_using_bit));
        CHECK(!F::IsProducerDone((u32)F::Status::Pending | F::k_producer_using_bit));
        CHECK(!F::IsProducerDone((u32)F::Status::Running | F::k_producer_using_bit));
    }

    SUBCASE("future cancellation after finishing") {
        Future<int> future;
        future.SetPending();
        CHECK(future.TrySetRunning());
        future.SetResult(456);
        future.SetProducerDone();

        // Cancel after finishing should return false
        CHECK(!future.Cancel());
        CHECK(future.IsFinished());
        CHECK_EQ(future.Result(), 456);
    }

    SUBCASE("multiple cancel calls") {
        Future<int> future;
        future.SetPending();

        CHECK(future.Cancel());
        CHECK(future.IsCancelled());

        // Second cancel should still return true (already cancelled)
        CHECK(future.Cancel());
        CHECK(future.IsCancelled());

        CHECK(!future.TrySetRunning());
        future.SetProducerDone();

        CHECK(!future.ShutdownAndRelease());
        CHECK(future.IsInactive());
        CHECK(!future.IsCancelled());
    }

    SUBCASE("uncancel before the producer starts keeps the scheduled work") {
        Future<int> future;
        future.SetPending();
        CHECK(future.Cancel());

        CHECK(future.TryUncancel());
        CHECK(!future.IsCancelled());
        CHECK(future.IsInProgress());

        CHECK(future.TrySetRunning());
        future.SetResult(5);
        future.SetProducerDone();
        CHECK_EQ(*future.ShutdownAndRelease(), 5);
    }

    SUBCASE("uncancel fails once the producer has acted on the cancellation") {
        Future<int> future;
        future.SetPending();
        CHECK(future.Cancel());
        CHECK(!future.TrySetRunning());

        CHECK(!future.TryUncancel());
        CHECK(future.IsCancelled());
        CHECK(future.IsInProgress());

        future.SetProducerDone();
        CHECK(!future.TryUncancel());
        CHECK(future.IsInactive());

        // It can be scheduled again.
        future.SetPending();
        CHECK(!future.IsCancelled());
        CHECK(future.TrySetRunning());
        future.SetResult(6);
        future.SetProducerDone();
        CHECK_EQ(*future.ShutdownAndRelease(), 6);
    }

    SUBCASE("uncancel while running") {
        Future<int> future;
        future.SetPending();
        CHECK(future.TrySetRunning());
        CHECK(future.Cancel());

        CHECK(future.TryUncancel());
        CHECK(!future.IsCancelled());

        future.SetResult(7);
        future.SetProducerDone();
        CHECK(!future.IsCancelled());
        CHECK_EQ(*future.ShutdownAndRelease(), 7);
    }

    SUBCASE("uncancel with no work in progress") {
        Future<int> future;
        CHECK(!future.TryUncancel());

        future.SetPending();
        CHECK(future.TryUncancel());

        CHECK(future.TrySetRunning());
        future.SetResult(8);
        future.SetProducerDone();
        CHECK(!future.TryUncancel());
        CHECK_EQ(*future.ShutdownAndRelease(), 8);
    }

    SUBCASE("uncancel racing with the producer either keeps the work or reports that it was dropped") {
        constexpr u32 k_num_rounds = 2000;
        Future<u32> future;
        Atomic<u32> round_ready {(u32)-1};
        Thread producer;

        producer.Start(
            [&]() {
                for (auto const round : Range(k_num_rounds)) {
                    // Spinning makes for a close race, but where threads take turns to run, such as under
                    // Valgrind, it only delays the other thread.
                    for (u32 num_spins = 0; round_ready.Load(LoadMemoryOrder::Acquire) != round; ++num_spins)
                        if (num_spins < 1000)
                            SpinLoopPause();
                        else
                            YieldThisThread();
                    if (future.TrySetRunning()) future.SetResult(round);
                    future.SetProducerDone();
                }
            },
            "future-thread");
        DEFER { producer.Join(); };

        for (auto const round : Range(k_num_rounds)) {
            future.SetPending();
            CHECK(future.Cancel());
            round_ready.Store(round, StoreMemoryOrder::Release);

            auto const work_kept = future.TryUncancel();
            CHECK(future.WaitUntilProducerDone(10000u));
            auto const result = future.ShutdownAndRelease();
            CHECK_EQ(result.HasValue(), work_kept);
            if (result) CHECK_EQ(*result, round);
        }
    }

    SUBCASE("waiting") {
        Future<int> future;
        Thread thread;

        future.SetPending();

        thread.Start(
            [&future]() {
                ASSERT(future.TrySetRunning());
                SleepThisThread(20);
                future.SetResult(100);
                future.SetProducerDone();
            },
            "future-thread");
        DEFER { thread.Join(); };

        CHECK(future.WaitUntilProducerDone(2000u));
        CHECK(future.IsFinished());
        CHECK_EQ(future.Result(), 100);
    }

    SUBCASE("wait times out while pending") {
        // See the macOS note in TestFutex.
        if constexpr (!IS_MACOS) {
            Future<int> future;
            future.SetPending();

            Stopwatch const stopwatch;
            CHECK(!future.WaitUntilProducerDone(20u));
            CHECK(stopwatch.MillisecondsElapsed() >= 19.0);

            CHECK(future.TrySetRunning());
            future.SetResult(1);
            future.SetProducerDone();
            CHECK(future.WaitUntilProducerDone(0u));
            CHECK_EQ(*future.ShutdownAndRelease(), 1);
        }
    }

    SUBCASE("wait timeout covers the producer's work after setting the result") {
        Future<int> future;
        Atomic<bool> producer_may_finish {false};
        Thread thread;

        future.SetPending();

        thread.Start(
            [&future, &producer_may_finish]() {
                ASSERT(future.TrySetRunning());
                future.SetResult(100);
                while (!producer_may_finish.Load(LoadMemoryOrder::Acquire))
                    SleepThisThread(1);
                future.SetProducerDone();
            },
            "future-thread");
        DEFER { thread.Join(); };

        while (!future.IsFinished())
            YieldThisThread();

        Stopwatch const stopwatch;
        CHECK(!future.WaitUntilProducerDone(20u));
        CHECK(stopwatch.MillisecondsElapsed() >= 19.0);
        CHECK(!future.IsProducerDone());

        producer_may_finish.Store(true, StoreMemoryOrder::Release);
        CHECK(future.WaitUntilProducerDone(5000u));
        CHECK_EQ(*future.ShutdownAndRelease(), 100);
    }

    SUBCASE("non-trivially-copyable type") {
        static int g_dtor_count;
        struct Tracked {
            Tracked(int v) : value(v) {}
            Tracked(Tracked const& other) : value(other.value) {}
            Tracked(Tracked&& other) : value(other.value) { other.value = -1; }
            ~Tracked() { g_dtor_count++; }
            Tracked& operator=(Tracked const&) = delete;
            Tracked& operator=(Tracked&&) = delete;
            int value;
        };

        g_dtor_count = 0;
        {
            Future<Tracked> future;
            future.SetPending();
            CHECK(future.TrySetRunning());
            future.SetResult(Tracked {42});
            future.SetProducerDone();
            CHECK_EQ(future.Result().value, 42);

            auto result = future.ReleaseResult();
            CHECK_EQ(result.value, 42);
            CHECK(future.IsInactive());
        }
        CHECK(g_dtor_count > 0);

        g_dtor_count = 0;
        {
            Future<Tracked> future;
            future.SetPending();
            CHECK(future.TrySetRunning());
            future.SetResult(Tracked {99});
            future.SetProducerDone();
        }
        CHECK(g_dtor_count > 0);
    }

    SUBCASE("stress test") {
        Future<u32> future;
        Thread producer;
        Atomic<u32> consumer_round_ready {(u32)-1};
        Atomic<u32> producer_round_ready {(u32)-1};
        constexpr u32 k_num_rounds = 2000;

        auto const random_pause = [](auto& seed) {
            if (RandomIntInRange(seed, 0, 3) != 0) return;

            switch (RandomIntInRange(seed, 0, 3)) {
                case 0:
                case 1: YieldThisThread(); break;
                case 2: SleepThisThread(RandomIntInRange(seed, 0, 2)); break;
                case 3: SpinLoopPause(); break;
            }
        };

        producer.Start(
            [&]() {
                auto seed = RandomSeed();

                for (auto const round : Range(k_num_rounds)) {
                    // Wait for consumer to be ready for this round
                    while (consumer_round_ready.Load(LoadMemoryOrder::Acquire) != round)
                        WaitIfValueIsExpected(consumer_round_ready,
                                              consumer_round_ready.Load(LoadMemoryOrder::Relaxed),
                                              1000u);

                    // Signal producer ready
                    producer_round_ready.Store(round, StoreMemoryOrder::Release);
                    WakeWaitingThreads(producer_round_ready, NumWaitingThreads::All);

                    random_pause(seed);

                    if (future.TrySetRunning()) {
                        ASSERT(future.IsInProgress());
                        ASSERT(!future.IsFinished());

                        random_pause(seed); // Work simulation

                        future.SetResult(round);

                        random_pause(seed); // Post-SetResult work simulation
                    }

                    future.SetProducerDone();
                    // We cannot touch the future at this point.
                }
            },
            "producer");

        auto seed = RandomSeed();

        for (auto const round : Range(k_num_rounds)) {
            CHECK(future.IsInactive());
            future.SetPending();

            // Signal consumer ready
            consumer_round_ready.Store(round, StoreMemoryOrder::Release);
            WakeWaitingThreads(consumer_round_ready, NumWaitingThreads::All);

            // Wait for producer to be ready for this round
            while (producer_round_ready.Load(LoadMemoryOrder::Acquire) != round)
                WaitIfValueIsExpected(producer_round_ready,
                                      producer_round_ready.Load(LoadMemoryOrder::Relaxed),
                                      1000u);

            random_pause(seed);

            switch (RandomIntInRange(seed, 0, 2)) {
                case 0: { // Cancel
                    auto const cancelled = future.Cancel();
                    if (cancelled) CHECK(future.IsCancelled());

                    CHECK(future.WaitUntilProducerDone(5000u));
                    if (cancelled) CHECK(future.IsCancelled());
                    if (future.IsInactive()) {
                        // Fine, the producer was cancelled before starting.
                    } else if (future.IsFinished()) {
                        // Didn't manage to change before producer set result, but still safe.
                        REQUIRE(future.HasResult());
                        CHECK(future.Result() == round);
                        future.Reset();
                    }

                    break;
                }
                case 1: { // Wait for result
                    CHECK(future.WaitUntilProducerDone(5000u));

                    // Should have correctly completed.
                    REQUIRE(future.HasResult());
                    CHECK(future.Result() == round);
                    future.Reset();

                    break;
                }
                case 2: { // ShutdownAndRelease
                    if (auto const result = future.ShutdownAndRelease()) CHECK(*result == round);

                    CHECK(future.IsInactive());
                    CHECK(!future.IsCancelled());
                    break;
                }
            }
        }

        producer.Join();
    }

    return k_success;
}

TEST_CASE(TestCallOnce) {
    CallOnceFlag flag {};
    int i = 0;
    CHECK(!flag.Called());
    CallOnce(flag, [&]() { i = 1; });
    CHECK(flag.Called());
    CHECK_EQ(i, 1);
    CallOnce(flag, [&]() { i = 2; });
    CHECK_EQ(i, 1);
    return k_success;
}

int g_global_int = 0;

TEST_CASE(TestThread) {
    Thread thread;
    REQUIRE(!thread.Joinable());

    thread.Start(
        []() {
            g_global_int = 1;
            SleepThisThread(1);
        },
        "test-thread");

    REQUIRE(thread.Joinable());
    thread.Join();

    REQUIRE(g_global_int == 1);
    return k_success;
}

TEST_CASE(TestScopedPrivateMainThread) {
    Thread thread;
    Array<bool, 3> was_main {};
    thread.Start(
        [&was_main]() {
            was_main[0] = g_is_logical_main_thread != 0;
            {
                ScopedPrivateMainThread const private_main_thread {};
                was_main[1] = g_is_logical_main_thread != 0;
            }
            was_main[2] = g_is_logical_main_thread != 0;
        },
        "private-main");
    // Joining while this thread is the real main thread shows that neither excludes the other.
    CHECK(g_is_logical_main_thread);
    thread.Join();
    CHECK(!was_main[0]);
    CHECK(was_main[1]);
    CHECK(!was_main[2]);
    return k_success;
}

TEST_CASE(TestMutex) {
    Mutex m;
    m.Lock();
    m.TryLock();
    m.Unlock();
    return k_success;
}

TEST_CASE(TestFutex) {
    SUBCASE("basic wait and wake") {
        for (auto const wake_mode : Array {NumWaitingThreads::One, NumWaitingThreads::All}) {
            Atomic<u32> atomic {0};

            Thread thread;
            thread.Start(
                [&]() {
                    SleepThisThread(1);
                    atomic.Store(1, StoreMemoryOrder::Release);
                    WakeWaitingThreads(atomic, wake_mode);
                },
                "thread");

            auto const timed_out = !WaitIfValueIsExpectedStrong(atomic, 0, {});
            CHECK(!timed_out);

            thread.Join();
        }
    }

    SUBCASE("timeout when not woken") {
        // For some reason, the Futex implementation on macOS hangs indefinitely here. Perhaps it's simply
        // that their API is not designed to work when waiting on a value that is never changed. The API is
        // undocumented so we'll never know.
        if constexpr (!IS_MACOS) {
            Atomic<u32> atomic {0};
            CHECK(!WaitIfValueIsExpectedStrong(atomic, 0, 1u));
        }
    }
    return k_success;
}

TEST_REGISTRATION(RegisterThreadingTests) {
    REGISTER_TEST(TestFuture);
    REGISTER_TEST(TestCallOnce);
    REGISTER_TEST(TestThread);
    REGISTER_TEST(TestScopedPrivateMainThread);
    REGISTER_TEST(TestMutex);
    REGISTER_TEST(TestFutex);
}
