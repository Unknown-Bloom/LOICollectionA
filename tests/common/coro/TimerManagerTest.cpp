#include <gtest/gtest.h>

#include <chrono>
#include <atomic>
#include <future>
#include <thread>

#include "common/coro/MockExecutor.h"

#include "LOICollectionA/coro/TimerManager.h"

using namespace std::chrono_literals;

class TimerManagerTest : public ::testing::Test {
protected:
    void SetUp() override {
        executor_ = std::make_unique<MockExecutor>();
        manager_ = std::make_shared<TimerManager>(*executor_);
    }

    std::unique_ptr<MockExecutor> executor_;
    std::shared_ptr<TimerManager> manager_;
};

TEST_F(TimerManagerTest, ScheduleExecutesCallback) {
    bool called = false;
    manager_->schedule("t1", 100ms, [&]() -> void {
        called = true;
    });

    EXPECT_TRUE(manager_->has("t1"));

    executor_->advanceTime(100ms);

    EXPECT_TRUE(called);
    EXPECT_FALSE(manager_->has("t1"));
}

TEST_F(TimerManagerTest, CancelPreventsExecution) {
    bool called = false;
    manager_->schedule("t2", 100ms, [&]() -> void {
        called = true;
    });
    manager_->cancel("t2");

    executor_->advanceTime(200ms);

    EXPECT_FALSE(called);
    EXPECT_FALSE(manager_->has("t2"));
}

TEST_F(TimerManagerTest, OverwriteCancelsPrevious) {
    int value = 0;
    manager_->schedule("id", 50ms, [&]() -> void {
        value = 1;
    });
    manager_->schedule("id", 100ms, [&]() -> void {
        value = 2;
    });

    executor_->advanceTime(50ms);

    EXPECT_EQ(value, 0);

    executor_->advanceTime(50ms);
    
    EXPECT_EQ(value, 2);
}

TEST_F(TimerManagerTest, LoopReschedulesAndStopsOnCancel) {
    int count = 0;
    manager_->loopSchedule("loop", 100ms, [&]() -> void {
        ++count;
    });

    executor_->advanceTime(100ms);
    EXPECT_EQ(count, 1);
    EXPECT_TRUE(manager_->has("loop"));

    manager_->cancelAndWait("loop");

    executor_->advanceTime(500ms);
    EXPECT_EQ(count, 1);
    EXPECT_FALSE(manager_->has("loop"));
}

TEST_F(TimerManagerTest, CancelAndWaitAllClearsPendingTimers) {
    int called = 0;
    manager_->schedule("a", 10ms, [&]() -> void {
        ++called;
    });
    manager_->schedule("b", 20ms, [&]() -> void {
        ++called;
    });

    manager_->cancelAndWaitAll();

    executor_->advanceTime(100ms);
    EXPECT_EQ(called, 0);
    EXPECT_FALSE(manager_->has("a"));
    EXPECT_FALSE(manager_->has("b"));
}

TEST_F(TimerManagerTest, CancelAndWaitWaitsForRunningCallback) {
    std::promise<void> started;
    std::promise<void> release;
    std::atomic<bool> cancelStarted{ false };
    std::atomic<bool> cancelReturned{ false };

    manager_->schedule("running", 100ms, [&started, &release]() -> void {
        started.set_value();
        release.get_future().wait();
    });

    std::thread runner([this]() -> void {
        executor_->advanceTime(100ms);
    });

    started.get_future().wait();

    std::thread canceller([this, &cancelStarted, &cancelReturned]() -> void {
        cancelStarted.store(true, std::memory_order_release);
        manager_->cancelAndWait("running");
        cancelReturned.store(true, std::memory_order_release);
    });

    while (!cancelStarted.load(std::memory_order_acquire)) {}

    std::this_thread::sleep_for(50ms);
    EXPECT_FALSE(cancelReturned.load(std::memory_order_acquire));

    release.set_value();
    canceller.join();
    runner.join();

    EXPECT_TRUE(cancelReturned.load(std::memory_order_acquire));
    EXPECT_FALSE(manager_->has("running"));
}
