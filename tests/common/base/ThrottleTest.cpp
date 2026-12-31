#include <gtest/gtest.h>

#include <chrono>
#include <atomic>
#include <thread>
#include <vector>

#include "LOICollectionA/base/Throttle.h"

using namespace std::chrono_literals;

TEST(ThrottleTest, AllowInitiallyTrue) {
    Throttle throttle(1s);

    EXPECT_TRUE(throttle.allow());
}

TEST(ThrottleTest, ConsecutiveCallsWithinInterval) {
    Throttle throttle(1s);

    ASSERT_TRUE(throttle.allow());
    EXPECT_FALSE(throttle.allow());
}

TEST(ThrottleTest, ResetEnablesAllow) {
    Throttle throttle(1s);

    throttle.allow();

    EXPECT_FALSE(throttle.allow());

    throttle.reset();

    EXPECT_TRUE(throttle.allow());
}

TEST(ThrottleTest, OperatorCallable) {
    Throttle throttle(1s);

    int counter = 0;
    bool executed = throttle([&] { ++counter; });

    EXPECT_TRUE(executed);
    EXPECT_EQ(counter, 1);

    executed = throttle([&] { ++counter; });

    EXPECT_FALSE(executed);
    EXPECT_EQ(counter, 1);
}

TEST(ThrottleTest, GetIntervalAndLastExecution) {
    Throttle throttle(500ms);

    EXPECT_EQ(throttle.getInterval(), 500ms);

    auto before = std::chrono::steady_clock::now();

    throttle.allow();
    
    auto last = throttle.getLastExecution();
    EXPECT_GE(last, before);
}

TEST(ThrottleTest, ConcurrentCallsAllowOnlyOne) {
    Throttle throttle(60s);
    std::atomic<bool> start{ false };
    std::atomic<int> allowed{ 0 };
    std::vector<std::thread> workers;

    for (int t = 0; t < 8; ++t) {
        workers.emplace_back([&throttle, &start, &allowed]() {
            while (!start.load(std::memory_order_acquire)) {}

            for (int i = 0; i < 500; ++i)
                if (throttle.allow())
                    allowed.fetch_add(1, std::memory_order_relaxed);
        });
    }

    start.store(true, std::memory_order_release);

    for (auto& worker : workers)
        worker.join();

    EXPECT_EQ(allowed.load(), 1);
}
