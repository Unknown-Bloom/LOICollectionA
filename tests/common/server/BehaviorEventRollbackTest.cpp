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

namespace {
    BehaviorEventRestoreTarget makeTarget(int dimension, int x, int y, int z, std::int64_t id) {
        return BehaviorEventRestoreTarget{
            BehaviorEventPosition{ dimension, x, y, z },
            std::nullopt,
            std::nullopt,
            std::vector<std::int64_t>{ id }
        };
    }
}

TEST(BehaviorEventRollbackTest, SubChunkBatchesKeepTargetsTogether) {
    std::vector<BehaviorEventRestoreTarget> targets{
        makeTarget(0, 0, 0, 0, 1),
        makeTarget(0, 16, 0, 0, 2),
        makeTarget(0, 1, 0, 0, 3),
        makeTarget(0, 0, 0, 16, 4),
        makeTarget(1, 0, 0, 0, 5)
    };

    auto batches = BehaviorEventRollback::arrangeBySubChunk(targets, 10);
    ASSERT_EQ(batches.size(), 1);
    EXPECT_EQ(batches[0].begin, 0);
    EXPECT_EQ(batches[0].end, 5);

    ASSERT_EQ(targets.size(), 5);
    EXPECT_EQ(targets[0].ids, (std::vector<std::int64_t>{ 1 }));
    EXPECT_EQ(targets[1].ids, (std::vector<std::int64_t>{ 3 }));
    EXPECT_EQ(targets[2].ids, (std::vector<std::int64_t>{ 4 }));
    EXPECT_EQ(targets[3].ids, (std::vector<std::int64_t>{ 2 }));
    EXPECT_EQ(targets[4].ids, (std::vector<std::int64_t>{ 5 }));
}

TEST(BehaviorEventRollbackTest, SubChunkBatchesRespectTargetLimit) {
    std::vector<BehaviorEventRestoreTarget> targets{
        makeTarget(0, 0, 0, 0, 1),
        makeTarget(0, 16, 0, 0, 2),
        makeTarget(0, 1, 0, 0, 3),
        makeTarget(0, 0, 0, 16, 4),
        makeTarget(1, 0, 0, 0, 5)
    };

    auto batches = BehaviorEventRollback::arrangeBySubChunk(targets, 3);
    ASSERT_EQ(batches.size(), 2);
    EXPECT_EQ(batches[0].begin, 0);
    EXPECT_EQ(batches[0].end, 3);
    EXPECT_EQ(batches[0].size(), 3);
    EXPECT_EQ(batches[1].begin, 3);
    EXPECT_EQ(batches[1].end, 5);
    EXPECT_EQ(batches[1].size(), 2);

    std::vector<std::pair<BehaviorEventSubChunkKey, std::size_t>> keys;
    for (std::size_t batchIndex = 0; batchIndex < batches.size(); ++batchIndex) {
        for (std::size_t position = batches[batchIndex].begin; position < batches[batchIndex].end; ++position)
            keys.emplace_back(BehaviorEventRollback::subChunkKey(targets[position].position), batchIndex);
    }

    for (std::size_t i = 1; i < keys.size(); ++i) {
        if (keys[i].first == keys[i - 1].first) {
            EXPECT_EQ(keys[i].second, keys[i - 1].second);
        }
    }

    EXPECT_EQ(targets[batches[0].begin].ids, (std::vector<std::int64_t>{ 1 }));
    EXPECT_EQ(targets[batches[1].begin].ids, (std::vector<std::int64_t>{ 2 }));
}

TEST(BehaviorEventRollbackTest, OversizedSubChunkStaysInSingleBatch) {
    std::vector<BehaviorEventRestoreTarget> targets{
        makeTarget(0, 0, 0, 0, 1),
        makeTarget(0, 1, 0, 0, 2),
        makeTarget(0, 2, 0, 0, 3),
        makeTarget(0, 16, 0, 0, 4)
    };

    auto batches = BehaviorEventRollback::arrangeBySubChunk(targets, 2);
    ASSERT_EQ(batches.size(), 2);
    EXPECT_EQ(batches[0].begin, 0);
    EXPECT_EQ(batches[0].end, 3);
    EXPECT_EQ(batches[0].size(), 3);
    EXPECT_EQ(batches[1].begin, 3);
    EXPECT_EQ(batches[1].end, 4);
    EXPECT_EQ(batches[1].size(), 1);

    EXPECT_EQ(targets[0].ids, (std::vector<std::int64_t>{ 1 }));
    EXPECT_EQ(targets[1].ids, (std::vector<std::int64_t>{ 2 }));
    EXPECT_EQ(targets[2].ids, (std::vector<std::int64_t>{ 3 }));
    EXPECT_EQ(targets[3].ids, (std::vector<std::int64_t>{ 4 }));
}

TEST(BehaviorEventRollbackTest, EmptyAndZeroLimitBatches) {
    std::vector<BehaviorEventRestoreTarget> empty;
    EXPECT_TRUE(BehaviorEventRollback::arrangeBySubChunk(empty).empty());

    std::vector<BehaviorEventRestoreTarget> sameSubChunk{
        makeTarget(0, 0, 0, 0, 1),
        makeTarget(0, 1, 0, 0, 2)
    };

    auto batches = BehaviorEventRollback::arrangeBySubChunk(sameSubChunk, 0);
    ASSERT_EQ(batches.size(), 1);
    EXPECT_EQ(batches[0].begin, 0);
    EXPECT_EQ(batches[0].end, 2);

    std::vector<BehaviorEventRestoreTarget> differentSubChunks{
        makeTarget(0, 0, 0, 0, 1),
        makeTarget(0, 16, 0, 0, 2)
    };

    auto split = BehaviorEventRollback::arrangeBySubChunk(differentSubChunks, 0);
    ASSERT_EQ(split.size(), 2);
    EXPECT_EQ(split[0].size(), 1);
    EXPECT_EQ(split[1].size(), 1);
}
