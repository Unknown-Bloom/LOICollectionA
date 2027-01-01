#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "LOICollectionA/data/sync/SyncTypes.h"

TEST(SyncOwnershipTest, ScoreIsDeterministicAndNodeSensitive) {
    using namespace LOICollection::data::sync;
    auto first = ownershipScore("data:market", "orders", "x:1001", 2);
    auto second = ownershipScore("data:market", "orders", "x:1001", 2);
    EXPECT_EQ(first, second);
    EXPECT_NE(first, ownershipScore("data:market", "orders", "x:1001", 3));
    EXPECT_NE(first, ownershipScore("data:market", "orders", "x:1002", 2));
    EXPECT_NE(first, ownershipScore("data:market", "items", "x:1001", 2));
    EXPECT_NE(first, ownershipScore("json:cdk", "orders", "x:1001", 2));
}

TEST(SyncOwnershipTest, SelectionPicksHighestScoreRegardlessOfNodeOrder) {
    using namespace LOICollection::data::sync;
    std::array<NodeId, 3> forward{ 4, 1, 2 };
    std::array<NodeId, 3> reversed{ 2, 4, 1 };
    auto selected = selectRowOwner("data:market", "orders", "x:1001", forward, 1);
    EXPECT_EQ(selected, selectRowOwner("data:market", "orders", "x:1001", reversed, 1));
    NodeId expected = 0;
    std::uint64_t expectedScore = 0;
    for (NodeId node : forward) {
        auto score = ownershipScore("data:market", "orders", "x:1001", node);
        if (expected == 0 || score > expectedScore || (score == expectedScore && node < expected)) {
            expected = node;
            expectedScore = score;
        }
    }
    EXPECT_EQ(selected, expected);
}

TEST(SyncOwnershipTest, SelectionSpreadsKeysAcrossNodes) {
    using namespace LOICollection::data::sync;
    std::vector<NodeId> nodes{ 1, 2, 3, 4 };
    std::array<int, 4> counts{};
    for (int i = 0; i < 4000; ++i) {
        auto key = "x:" + std::to_string(10000 + i);
        auto owner = selectRowOwner("data:market", "orders", key, nodes, 1);
        ASSERT_GE(owner, 1u);
        ASSERT_LE(owner, 4u);
        counts[owner - 1] += 1;
    }
    for (int count : counts)
        EXPECT_GT(count, 700);
}

TEST(SyncOwnershipTest, SelectionFallsBackWhenNoNodeIsUsable) {
    using namespace LOICollection::data::sync;
    std::span<NodeId const> empty{};
    EXPECT_EQ(selectRowOwner("data:market", "orders", "x:1", empty, 7), 7u);
    std::array<NodeId, 2> zeroes{ 0, 0 };
    EXPECT_EQ(selectRowOwner("data:market", "orders", "x:1", zeroes, 9), 9u);
    std::array<NodeId, 2> single{ 0, 5 };
    EXPECT_EQ(selectRowOwner("data:market", "orders", "x:1", single, 9), 5u);
}
