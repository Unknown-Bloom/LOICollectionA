#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "common/TestSupport.h"
#include "common/data/StorageTestSupport.h"

#include "LOICollectionA/data/json/JsonStorage.h"
#include "LOICollectionA/data/sqlite/block/BlockRepository.h"
#include "LOICollectionA/data/sqlite/block/BlockStore.h"
#include "LOICollectionA/data/sqlite/block/TypedTable.h"
#include "LOICollectionA/data/sqlite/block/WriteBatch.h"
#include "LOICollectionA/data/sqlite/connection/ConnectionPool.h"

using storage_test_support::dropDb;
using storage_test_support::tempDb;

namespace storage_benchmark_test {
    enum class BenchCol { name, level, muted };

    using BenchTable = LOICollection::data::TypedTable<BenchCol, 1>;

    std::string storagePathTag(std::string_view tag) {
        auto base = std::filesystem::temp_directory_path()
            / ("loicollectiona-benchmark-" + std::string(tag));
        std::filesystem::remove_all(base);
        return base.string();
    }
}

namespace LOICollection::data {
    template <>
    struct TypedIndexPolicy<storage_benchmark_test::BenchCol> {
        static constexpr auto kIndexed =
            makeIndexed<storage_benchmark_test::BenchCol,
                        storage_benchmark_test::BenchCol::muted,
                        storage_benchmark_test::BenchCol::level>();
    };
}

TEST(JsonStorageBenchmarkTest, SetGetHasAndKeys) {
    const std::filesystem::path root = storage_benchmark_test::storagePathTag("json-ops");
    const std::filesystem::path file = root / "bench.json";

    JsonStorage storage(file);
    ASSERT_TRUE(storage.load().has_value());

    std::vector<std::string> keys;
    keys.reserve(64);
    for (int i = 0; i < 64; ++i) {
        auto key = "key" + std::to_string(i);
        storage.set(key, i);
        keys.push_back(std::move(key));
    }

    std::size_t hits = 0;

    test_support::benchmark("JsonStorage.set", 20'000, [&](std::size_t i) {
        storage.set("counter", static_cast<int>(i));
    });

    test_support::benchmark("JsonStorage.get", 20'000, [&](std::size_t) {
        auto value = storage.get<int>("counter");
        if (value && *value == 19'999)
            ++hits;
    });

    test_support::benchmark("JsonStorage.has", 20'000, [&](std::size_t i) {
        if (storage.has(keys[i % keys.size()]))
            ++hits;
    });

    test_support::benchmark("JsonStorage.keys", 5'000, [&](std::size_t) {
        if (storage.keys().size() >= keys.size())
            ++hits;
    });

    EXPECT_EQ(hits, 45'000u);

    std::filesystem::remove_all(root);
}

TEST(JsonStorageBenchmarkTest, SaveAndLoad) {
    const std::filesystem::path root = storage_benchmark_test::storagePathTag("json-io");
    const std::filesystem::path file = root / "bench.json";

    JsonStorage storage(file);
    ASSERT_TRUE(storage.load().has_value());

    for (int i = 0; i < 256; ++i)
        storage.set("key" + std::to_string(i), std::string(64, static_cast<char>('a' + i % 26)));

    std::size_t failures = 0;

    test_support::benchmark("JsonStorage.save", 50, [&](std::size_t) {
        if (!storage.save().has_value())
            ++failures;
    });

    test_support::benchmark("JsonStorage.load", 100, [&](std::size_t) {
        JsonStorage fresh(file);
        if (!fresh.load().has_value())
            ++failures;
    });

    EXPECT_EQ(failures, 0u);

    std::filesystem::remove_all(root);
}

TEST(ConnectionPoolBenchmarkTest, AcquireRelease) {
    auto path = tempDb("benchmark", "pool");

    {
        auto pool = ConnectionPool::create(path.string(), 4);
        ASSERT_TRUE(pool.has_value()) << pool.error().message();

        auto warm = (*pool)->acquire(5000);
        ASSERT_TRUE(warm.has_value()) << warm.error().message();
        (*pool)->release(std::move(*warm));

        std::size_t failures = 0;

        test_support::benchmark("ConnectionPool.acquireRelease", 10'000, [&](std::size_t) {
            auto conn = (*pool)->acquire(5000);
            if (!conn) {
                ++failures;
                return;
            }

            (*pool)->release(std::move(*conn));
        });

        EXPECT_EQ(failures, 0u);
    }

    dropDb(path);
}

TEST(ConnectionPoolBenchmarkTest, WriteLock) {
    auto path = tempDb("benchmark", "pool-write");

    {
        auto pool = ConnectionPool::create(path.string(), 2);
        ASSERT_TRUE(pool.has_value()) << pool.error().message();

        std::size_t failures = 0;

        test_support::benchmark("ConnectionPool.writeLock", 50'000, [&](std::size_t) {
            if (!(*pool)->tryAcquireWrite(0)) {
                ++failures;
                return;
            }

            (*pool)->releaseWrite();
        });

        EXPECT_EQ(failures, 0u);
    }

    dropDb(path);
}

class BlockStoreBenchmarkTest : public testing::Test {
protected:
    void SetUp() override {
        this->path = tempDb("benchmark", "blockstore");

        auto repo = BlockRepository::open(this->path.string(), 4);
        ASSERT_TRUE(repo.has_value()) << repo.error().message();
        this->repository = std::move(*repo);
    }

    void TearDown() override {
        this->repository.reset();
        dropDb(this->path);
    }

    std::filesystem::path path;
    std::shared_ptr<BlockRepository> repository;
};

TEST_F(BlockStoreBenchmarkTest, CreateBlock) {
    auto& store = this->repository->store();

    std::size_t created = 0;

    test_support::benchmark("BlockStore.createBlock", 1'000, [&](std::size_t i) {
        auto id = store.createBlock(0, 1, "bench-create-" + std::to_string(i), "bench-payload");
        if (id)
            ++created;
    });

    EXPECT_EQ(created, 1'000u);
}

TEST_F(BlockStoreBenchmarkTest, LoadCachedAndAfterInvalidate) {
    auto& store = this->repository->store();

    std::vector<BlockId> ids;
    std::vector<std::string> names;
    ids.reserve(64);
    names.reserve(64);

    for (int i = 0; i < 64; ++i) {
        auto name = "bench-load-" + std::to_string(i);
        auto id = store.createBlock(0, 2, name, "payload-" + std::to_string(i));
        ASSERT_TRUE(id.has_value()) << id.error().message();
        ids.push_back(*id);
        names.push_back(std::move(name));
    }

    for (auto id : ids)
        ASSERT_TRUE(store.load(id).has_value());

    std::size_t failures = 0;

    test_support::benchmark("BlockStore.loadCached", 10'000, [&](std::size_t i) {
        const std::size_t index = i % ids.size();
        auto record = store.load(ids[index]);
        if (!record || record->name != names[index])
            ++failures;
    });

    test_support::benchmark("BlockStore.loadAfterInvalidate", 500, [&](std::size_t i) {
        const std::size_t index = i % ids.size();
        store.invalidate(ids[index]);

        auto record = store.load(ids[index]);
        if (!record || record->name != names[index])
            ++failures;
    });

    EXPECT_EQ(failures, 0u);
}

TEST_F(BlockStoreBenchmarkTest, SetPayloadAndProp) {
    auto& store = this->repository->store();

    std::vector<BlockId> ids;
    ids.reserve(64);
    for (int i = 0; i < 64; ++i) {
        auto id = store.createBlock(0, 3, "bench-write-" + std::to_string(i));
        ASSERT_TRUE(id.has_value()) << id.error().message();
        ids.push_back(*id);
    }

    std::size_t failures = 0;

    test_support::benchmark("BlockStore.setPayload", 2'000, [&](std::size_t i) {
        if (!store.setPayload(ids[i % ids.size()], "payload-" + std::to_string(i)).has_value())
            ++failures;
    });

    test_support::benchmark("BlockStore.setProp", 2'000, [&](std::size_t i) {
        if (!store.setProp(ids[i % ids.size()], 11, static_cast<std::int64_t>(i)).has_value())
            ++failures;
    });

    EXPECT_EQ(failures, 0u);

    auto record = store.load(ids[0]);
    ASSERT_TRUE(record.has_value()) << record.error().message();
    ASSERT_FALSE(record->props.empty());
    EXPECT_EQ(record->props.front().key, 11u);
}

TEST_F(BlockStoreBenchmarkTest, QueryTextAndInt) {
    auto& store = this->repository->store();

    for (int i = 0; i < 200; ++i) {
        auto id = store.createBlock(0, 4, "bench-query-" + std::to_string(i), "q");
        ASSERT_TRUE(id.has_value()) << id.error().message();

        ASSERT_TRUE(store.setProp(*id, 20, "group" + std::to_string(i % 8)).has_value());
        ASSERT_TRUE(store.setProp(*id, 21, static_cast<std::int64_t>(i)).has_value());
    }

    std::size_t failures = 0;

    test_support::benchmark("BlockStore.queryText", 200, [&](std::size_t) {
        auto rows = store.queryText(0, 20, "group3", 25);
        if (!rows || rows->size() != 25)
            ++failures;
    });

    test_support::benchmark("BlockStore.queryInt", 100, [&](std::size_t) {
        auto rows = store.queryInt(0, 21, 50, 149, 25);
        if (!rows || rows->size() != 25)
            ++failures;
    });

    EXPECT_EQ(failures, 0u);
}

TEST(WriteBatchBenchmarkTest, AppendAndCommit) {
    auto path = tempDb("benchmark", "writebatch");

    {
        auto repo = BlockRepository::open(path.string(), 4);
        ASSERT_TRUE(repo.has_value()) << repo.error().message();
        auto& store = (*repo)->store();

        std::size_t failures = 0;

        test_support::benchmark("WriteBatch.append100Commit", 20, [&](std::size_t batchIndex) {
            auto batch = WriteBatch::begin(store);
            if (!batch) {
                ++failures;
                return;
            }

            for (int i = 0; i < 100; ++i) {
                auto id = (*batch)->append(
                    0, 5,
                    "bench-batch-" + std::to_string(batchIndex) + "-" + std::to_string(i),
                    "p"
                );
                if (!id)
                    ++failures;
            }

            auto committed = (*batch)->commit();
            if (!committed || !*committed)
                ++failures;
        });

        EXPECT_EQ(failures, 0u);

        auto counted = store.countChildren(0, 5);
        ASSERT_TRUE(counted.has_value()) << counted.error().message();
        EXPECT_EQ(counted.value(), 2'000u);
    }

    dropDb(path);
}

TEST(TypedTableBenchmarkTest, SetGetFindAndList) {
    using namespace LOICollection::data;
    using storage_benchmark_test::BenchCol;
    using storage_benchmark_test::BenchTable;

    auto path = tempDb("benchmark", "typed");

    {
        auto repo = BlockRepository::open(path.string(), 4);
        ASSERT_TRUE(repo.has_value()) << repo.error().message();

        auto opened = BenchTable::open(**repo, "bench_players");
        ASSERT_TRUE(opened.has_value()) << opened.error().message();
        auto& table = *opened;

        std::vector<std::string> rowKeys;
        rowKeys.reserve(256);

        for (int i = 0; i < 256; ++i) {
            auto row = "row_" + std::to_string(i);
            ASSERT_TRUE(table.set(row, BenchCol::name, "user" + std::to_string(i)).has_value());
            ASSERT_TRUE(table.set(row, BenchCol::level, i).has_value());
            ASSERT_TRUE(table.set(row, BenchCol::muted, 1).has_value());
            rowKeys.push_back(std::move(row));
        }

        std::size_t failures = 0;

        test_support::benchmark("TypedTable.set", 1'000, [&](std::size_t i) {
            if (!table.set(rowKeys[i % rowKeys.size()], BenchCol::level, static_cast<int>(i)).has_value())
                ++failures;
        });

        test_support::benchmark("TypedTable.get", 5'000, [&](std::size_t i) {
            auto value = table.get<int>(rowKeys[i % rowKeys.size()], BenchCol::level);
            if (!value)
                ++failures;
        });

        test_support::benchmark("TypedTable.find", 100, [&](std::size_t) {
            auto rows = table.find(FindMode::And, { { BenchTable::Key{ BenchCol::muted }, "1" } });
            if (!rows || rows->size() != 256)
                ++failures;
        });

        test_support::benchmark("TypedTable.list", 100, [&](std::size_t) {
            auto rows = table.list();
            if (!rows || rows->size() != 256)
                ++failures;
        });

        EXPECT_EQ(failures, 0u);
    }

    dropDb(path);
}
