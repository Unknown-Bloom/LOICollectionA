#include <gtest/gtest.h>

#include "LOICollectionA/include/server/Plugins/web/WebStatus.h"

using namespace LOICollection::server::Plugins;

TEST(WebStatusTest, CollectsBasicStatus) {
    auto status = collectWebServerStatus(7, 3, 123, true);
    EXPECT_EQ(status.nodeId, 7);
    EXPECT_EQ(status.onlinePlayers, 3);
    EXPECT_EQ(status.uptimeSeconds, 123);
    EXPECT_EQ(status.clusterOnlineNodes, 1);
    EXPECT_TRUE(status.syncEnabled);
    EXPECT_GE(status.cpuPercent, 0.0);
    EXPECT_LE(status.cpuPercent, 100.0);
    EXPECT_GE(status.memoryPercent, 0.0);
    EXPECT_LE(status.memoryPercent, 100.0);
    EXPECT_GE(status.memoryTotalMb, status.memoryUsedMb);
    EXPECT_GE(status.memoryTotalMb, 0.0);
}

TEST(WebStatusTest, HandlesZeroAndNegativeUptime) {
    auto status = collectWebServerStatus(1, 0, -5, false);
    EXPECT_EQ(status.nodeId, 1);
    EXPECT_EQ(status.onlinePlayers, 0);
    EXPECT_EQ(status.uptimeSeconds, 0);
    EXPECT_FALSE(status.syncEnabled);
}
