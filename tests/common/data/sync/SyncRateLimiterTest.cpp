#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

#include "LOICollectionA/data/sync/SyncRateLimiter.h"

TEST(SyncRateLimiterTest, UnlimitedAlwaysAllows) {
    LOICollection::data::sync::SyncRateLimiter limiter(0);
    EXPECT_TRUE(limiter.unlimited());
    EXPECT_TRUE(limiter.tryAcquire(1u << 30, 0));
    EXPECT_EQ(limiter.available(0), std::numeric_limits<std::uint64_t>::max());
}

TEST(SyncRateLimiterTest, ZeroByteRequestsAlwaysAllow) {
    LOICollection::data::sync::SyncRateLimiter limiter(100);
    EXPECT_TRUE(limiter.tryAcquire(0, 0));
    EXPECT_TRUE(limiter.tryAcquire(0, 1000));
    EXPECT_EQ(limiter.available(0), 100u);
}

TEST(SyncRateLimiterTest, ConsumesWithinInitialBurst) {
    LOICollection::data::sync::SyncRateLimiter limiter(1000);
    EXPECT_EQ(limiter.bytesPerSecond(), 1000u);
    EXPECT_TRUE(limiter.tryAcquire(600, 0));
    EXPECT_FALSE(limiter.tryAcquire(600, 0));
    EXPECT_TRUE(limiter.tryAcquire(400, 0));
    EXPECT_FALSE(limiter.tryAcquire(1, 0));
}

TEST(SyncRateLimiterTest, RefillsProportionallyToElapsedTime) {
    LOICollection::data::sync::SyncRateLimiter limiter(1000);
    ASSERT_TRUE(limiter.tryAcquire(1000, 0));
    EXPECT_EQ(limiter.available(200), 200u);
    EXPECT_FALSE(limiter.tryAcquire(201, 200));
    EXPECT_TRUE(limiter.tryAcquire(200, 200));
    EXPECT_FALSE(limiter.tryAcquire(1, 200));
    EXPECT_TRUE(limiter.tryAcquire(100, 300));
}

TEST(SyncRateLimiterTest, CapsTokensAtOneSecondBurst) {
    LOICollection::data::sync::SyncRateLimiter limiter(1000);
    ASSERT_TRUE(limiter.tryAcquire(1000, 0));
    EXPECT_EQ(limiter.available(10000), 1000u);
    EXPECT_TRUE(limiter.tryAcquire(1001, 10000));
    EXPECT_FALSE(limiter.tryAcquire(1001, 10000));
}

TEST(SyncRateLimiterTest, OversizedRequestNeedsFullBucketAndDrainsIt) {
    LOICollection::data::sync::SyncRateLimiter limiter(100);
    EXPECT_TRUE(limiter.tryAcquire(200, 0));
    EXPECT_FALSE(limiter.tryAcquire(200, 0));
    EXPECT_FALSE(limiter.tryAcquire(200, 500));
    EXPECT_TRUE(limiter.tryAcquire(200, 1000));
    EXPECT_FALSE(limiter.tryAcquire(200, 1000));
}

TEST(SyncRateLimiterTest, ClockRegressionDoesNotRefill) {
    LOICollection::data::sync::SyncRateLimiter limiter(1000);
    ASSERT_TRUE(limiter.tryAcquire(900, 1000));
    EXPECT_EQ(limiter.available(500), 100u);
    EXPECT_FALSE(limiter.tryAcquire(200, 500));
    EXPECT_EQ(limiter.available(1000), 600u);
}

TEST(SyncRateLimiterTest, ReconfigureResetsBurst) {
    LOICollection::data::sync::SyncRateLimiter limiter(100);
    ASSERT_TRUE(limiter.tryAcquire(100, 0));
    limiter.configure(200, 0);
    EXPECT_EQ(limiter.bytesPerSecond(), 200u);
    EXPECT_EQ(limiter.available(0), 200u);
    EXPECT_TRUE(limiter.tryAcquire(200, 0));
}
