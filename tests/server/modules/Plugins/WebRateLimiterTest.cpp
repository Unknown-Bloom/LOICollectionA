#include <gtest/gtest.h>

#include <chrono>

#include "LOICollectionA/modules/server/Plugins/web/WebServer.h"

using namespace LOICollection::server::Plugins;

TEST(WebRateLimiterTest, BucketThresholdsAndWindow) {
    WebRateLimiter limiter(16);
    auto start = WebRateLimiter::Clock::now();

    EXPECT_TRUE(limiter.allowAt("scope", "key", 2.0, 1.0, 1.0, start));
    EXPECT_TRUE(limiter.allowAt("scope", "key", 2.0, 1.0, 1.0, start));
    EXPECT_FALSE(limiter.allowAt("scope", "key", 2.0, 1.0, 1.0, start));

    EXPECT_TRUE(limiter.allowAt("scope", "key", 2.0, 1.0, 1.0, start + std::chrono::seconds(1)));
    EXPECT_FALSE(limiter.allowAt("scope", "key", 2.0, 1.0, 1.0, start + std::chrono::seconds(1)));
    EXPECT_TRUE(limiter.allowAt("scope", "key", 2.0, 1.0, 1.0, start + std::chrono::seconds(2)));

    EXPECT_TRUE(limiter.allowAt("scope", "other", 1.0, 1.0, 1.0, start));
    EXPECT_TRUE(limiter.allowAt("other-scope", "key", 1.0, 1.0, 1.0, start));
}

TEST(WebRateLimiterTest, EntryLimitAndClear) {
    WebRateLimiter limiter(3);
    auto now = WebRateLimiter::Clock::now();

    EXPECT_TRUE(limiter.allowAt("scope", "a", 1.0, 1.0, 1.0, now));
    EXPECT_TRUE(limiter.allowAt("scope", "b", 1.0, 1.0, 1.0, now));
    EXPECT_TRUE(limiter.allowAt("scope", "c", 1.0, 1.0, 1.0, now));
    EXPECT_EQ(limiter.size(), 3u);

    EXPECT_TRUE(limiter.allowAt("scope", "d", 1.0, 1.0, 1.0, now));
    EXPECT_EQ(limiter.size(), 3u);

    limiter.clear();
    EXPECT_EQ(limiter.size(), 0u);
}
