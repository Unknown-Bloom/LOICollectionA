#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#include <optional>

#include "LOICollectionA/include/server/Plugins/behaviorevent/BehaviorEventRollback.h"

using namespace LOICollection::server::Plugins;

namespace {
    BehaviorEventRecord makeRecord(
        std::int64_t id,
        std::int64_t order,
        std::int64_t timestamp,
        int x,
        int y,
        int z,
        int dimension,
        std::optional<std::string> block = std::nullopt,
        std::optional<std::string> entity = std::nullopt
    ) {
        return BehaviorEventRecord{
            .id = id,
            .order = order,
            .timestamp = timestamp,
            .posX = x,
            .posY = y,
            .posZ = z,
            .dimension = dimension,
            .block = std::move(block),
            .entity = std::move(entity)
        };
    }
}

TEST(BehaviorEventRollbackTest, OldestBlockWinsAndEntityIsIndependent) {
    std::vector<BehaviorEventRecord> records{
        makeRecord(1, 100, 10, 1, 64, 1, 0, "stone"),
        makeRecord(2, 200, 10, 1, 64, 1, 0, "chest", "chest_after_destroy"),
        makeRecord(3, 300, 10, 1, 64, 1, 0, std::nullopt, "chest_after_open")
    };

    auto targets = BehaviorEventRollback::merge(records);
    ASSERT_EQ(targets.size(), 1);

    EXPECT_EQ(targets[0].block, "stone");
    EXPECT_EQ(targets[0].entity, "chest_after_destroy");
    EXPECT_EQ(targets[0].ids, (std::vector<std::int64_t>{ 1, 2, 3 }));
}

TEST(BehaviorEventRollbackTest, InputOrderDoesNotMatter) {
    std::vector<BehaviorEventRecord> ordered{
        makeRecord(1, 100, 10, 0, 64, 0, 0, "first"),
        makeRecord(2, 200, 10, 0, 64, 0, 0, "second"),
        makeRecord(3, 300, 10, 0, 64, 0, 0, "third")
    };
    std::vector<BehaviorEventRecord> reversed(ordered.rbegin(), ordered.rend());

    auto left = BehaviorEventRollback::merge(ordered);
    auto right = BehaviorEventRollback::merge(reversed);
    ASSERT_EQ(left.size(), 1);
    ASSERT_EQ(right.size(), 1);

    EXPECT_EQ(left[0].block, "first");
    EXPECT_EQ(right[0].block, "first");
    EXPECT_EQ(left[0].block, right[0].block);
    EXPECT_EQ(left[0].ids, right[0].ids);
}

TEST(BehaviorEventRollbackTest, MissingOrderFallsBackToTimestampAndId) {
    std::vector<BehaviorEventRecord> records{
        makeRecord(9, 0, 10, 0, 0, 0, 0, "newer_id"),
        makeRecord(4, 0, 10, 0, 0, 0, 0, "older_id"),
        makeRecord(7, 0, 20, 0, 0, 0, 0, "later_time")
    };

    auto targets = BehaviorEventRollback::merge(records);
    ASSERT_EQ(targets.size(), 1);
    EXPECT_EQ(targets[0].block, "older_id");
}

TEST(BehaviorEventRollbackTest, ExplicitOrderOutranksLegacyTimestampKey) {
    std::vector<BehaviorEventRecord> records{
        makeRecord(1, 0, 1700000000, 0, 0, 0, 0, "legacy"),
        makeRecord(2, 1700000000500, 1700000000, 0, 0, 0, 0, "explicit")
    };

    auto targets = BehaviorEventRollback::merge(records);
    ASSERT_EQ(targets.size(), 1);
    EXPECT_EQ(targets[0].block, "legacy");
}

TEST(BehaviorEventRollbackTest, EventsWithoutRestoreFieldsAreSkipped) {
    std::vector<BehaviorEventRecord> records{
        makeRecord(1, 100, 10, 0, 0, 0, 0),
        makeRecord(2, 200, 10, 1, 0, 0, 0, "stone")
    };

    auto targets = BehaviorEventRollback::merge(records);
    ASSERT_EQ(targets.size(), 1);
    EXPECT_EQ(targets[0].position, (BehaviorEventPosition{ 0, 1, 0, 0 }));
    EXPECT_EQ(targets[0].ids, (std::vector<std::int64_t>{ 2 }));
}

TEST(BehaviorEventRollbackTest, PositionsAreIndependentAndDeterministic) {
    std::vector<BehaviorEventRecord> records{
        makeRecord(1, 100, 10, 2, 64, 3, 0, "a"),
        makeRecord(2, 200, 10, 2, 64, 3, 0, "b"),
        makeRecord(3, 150, 10, -4, 64, 3, 0, "c"),
        makeRecord(4, 150, 10, 2, 70, 3, 1, "d")
    };

    auto targets = BehaviorEventRollback::merge(records);
    ASSERT_EQ(targets.size(), 3);

    EXPECT_EQ(targets[0].position, (BehaviorEventPosition{ 0, -4, 64, 3 }));
    EXPECT_EQ(targets[0].block, "c");
    EXPECT_EQ(targets[1].position, (BehaviorEventPosition{ 0, 2, 64, 3 }));
    EXPECT_EQ(targets[1].block, "a");
    EXPECT_EQ(targets[2].position, (BehaviorEventPosition{ 1, 2, 70, 3 }));
    EXPECT_EQ(targets[2].block, "d");
}

TEST(BehaviorEventRollbackTest, DuplicateIdsAreCollapsedPerTarget) {
    std::vector<BehaviorEventRecord> records{
        makeRecord(5, 100, 10, 0, 0, 0, 0, "a"),
        makeRecord(5, 100, 10, 0, 0, 0, 0, "a"),
        makeRecord(6, 200, 10, 0, 0, 0, 0, "b")
    };

    auto targets = BehaviorEventRollback::merge(records);
    ASSERT_EQ(targets.size(), 1);
    EXPECT_EQ(targets[0].ids, (std::vector<std::int64_t>{ 5, 6 }));
    EXPECT_EQ(targets[0].block, "a");
}

TEST(BehaviorEventRollbackTest, EntityOnlyWinsWhenNoOlderBlockFieldExists) {
    std::vector<BehaviorEventRecord> records{
        makeRecord(1, 100, 10, 0, 64, 0, 0, std::nullopt, "entity")
    };

    auto targets = BehaviorEventRollback::merge(records);
    ASSERT_EQ(targets.size(), 1);
    EXPECT_FALSE(targets[0].block.has_value());
    EXPECT_EQ(targets[0].entity, "entity");
}
