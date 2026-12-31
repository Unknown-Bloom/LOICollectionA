#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

#include "common/TestSupport.h"
#include "common/coro/MockExecutor.h"

#include "LOICollectionA/coro/TimerManager.h"

using namespace std::chrono_literals;

TEST(TimerManagerStressTest, ConcurrentScheduleCancelAndAdvanceStaySafe) {
    MockExecutor executor;
    auto manager = std::make_shared<TimerManager>(executor);

    std::atomic<bool> stop{ false };
    std::atomic<int> fired{ 0 };

    std::thread advancer([&]() {
        while (!stop.load(std::memory_order_acquire))
            executor.advanceTime(10ms);
    });

    test_support::runConcurrently(6, [&](std::size_t thread) {
        for (int i = 0; i < 400; ++i) {
            std::string id = "stress_" + std::to_string(thread) + "_" + std::to_string(i % 16);

            manager->schedule(id, std::chrono::milliseconds(1 + (i % 5)), [&]() -> void {
                fired.fetch_add(1, std::memory_order_relaxed);
            });

            if (i % 3 == 0)
                manager->cancel(id);
            else if (i % 7 == 0)
                manager->cancelAndWait(id);
        }
    });

    stop.store(true, std::memory_order_release);
    advancer.join();
    manager->cancelAndWaitAll();

    for (std::size_t thread = 0; thread < 6; ++thread)
        for (int i = 0; i < 16; ++i)
            EXPECT_FALSE(manager->has("stress_" + std::to_string(thread) + "_" + std::to_string(i)));
}

TEST(TimerManagerStressTest, ConcurrentScheduleSameIdRunsOnlyLatest) {
    MockExecutor executor;
    auto manager = std::make_shared<TimerManager>(executor);

    std::atomic<int> fired{ 0 };

    test_support::runConcurrently(8, [&](std::size_t) {
        for (int i = 0; i < 200; ++i)
            manager->schedule("same", 10ms, [&]() -> void {
                fired.fetch_add(1, std::memory_order_relaxed);
            });
    });

    EXPECT_TRUE(manager->has("same"));

    executor.advanceTime(10ms);

    EXPECT_EQ(fired.load(), 1);
    EXPECT_FALSE(manager->has("same"));
}

TEST(TimerManagerStressTest, ConcurrentCancelAndWaitOnLoopingTimer) {
    MockExecutor executor;
    auto manager = std::make_shared<TimerManager>(executor);

    std::atomic<int> ticks{ 0 };
    manager->loopSchedule("loop", 5ms, [&]() -> void {
        ticks.fetch_add(1, std::memory_order_relaxed);
    });

    for (int round = 0; round < 20; ++round)
        executor.advanceTime(5ms);

    const int before = ticks.load();

    test_support::runConcurrently(8, [&](std::size_t) {
        manager->cancelAndWait("loop");
    });

    executor.advanceTime(100ms);

    EXPECT_EQ(ticks.load(), before);
    EXPECT_FALSE(manager->has("loop"));
}

TEST(TimerManagerStressTest, CancelAndWaitAllRacesWithSchedule) {
    MockExecutor executor;
    auto manager = std::make_shared<TimerManager>(executor);

    std::atomic<bool> stop{ false };
    std::atomic<int> fired{ 0 };

    std::thread advancer([&]() {
        while (!stop.load(std::memory_order_acquire)) {
            executor.advanceTime(1ms);
            manager->cancelAndWaitAll();
        }
    });

    test_support::runConcurrently(6, [&](std::size_t thread) {
        for (int i = 0; i < 500; ++i) {
            std::string id = "race_" + std::to_string(thread) + "_" + std::to_string(i % 8);

            manager->schedule(id, 0ms, [&]() -> void {
                fired.fetch_add(1, std::memory_order_relaxed);
            });
        }
    });

    stop.store(true, std::memory_order_release);
    advancer.join();
    manager->cancelAndWaitAll();

    EXPECT_FALSE(manager->has("race_0_0"));
}

TEST(TimerManagerBenchmarkTest, ScheduleAndFire) {
    MockExecutor executor;
    auto manager = std::make_shared<TimerManager>(executor);

    std::size_t fired = 0;

    test_support::benchmark("TimerManager.scheduleAndFire", 10'000, [&](std::size_t i) {
        manager->schedule("bench_" + std::to_string(i), 1ms, [&]() -> void {
            ++fired;
        });
        executor.advanceTime(1ms);
    });

    EXPECT_EQ(fired, 10'000u);
    EXPECT_FALSE(manager->has("bench_0"));
}

TEST(TimerManagerBenchmarkTest, ScheduleAndCancel) {
    MockExecutor executor;
    auto manager = std::make_shared<TimerManager>(executor);

    test_support::benchmark("TimerManager.scheduleCancel", 20'000, [&](std::size_t) {
        manager->schedule("cancel_bench", 1s, []() -> void {});
        manager->cancel("cancel_bench");
    });
}
