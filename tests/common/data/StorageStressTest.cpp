#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "common/TestSupport.h"
#include "common/data/StorageTestSupport.h"

#include "LOICollectionA/data/json/JsonStorage.h"
#include "LOICollectionA/data/sqlite/block/BlockError.h"
#include "LOICollectionA/data/sqlite/block/BlockRepository.h"
#include "LOICollectionA/data/sqlite/block/BlockStore.h"
#include "LOICollectionA/data/sqlite/block/TypedTable.h"
#include "LOICollectionA/data/sqlite/block/WriteBatch.h"
#include "LOICollectionA/data/sqlite/connection/ConnectionPool.h"

using storage_test_support::dropDb;
using storage_test_support::payloadText;
using storage_test_support::tempDb;

namespace storage_stress_test {
    enum class StressCol { name, level, muted };

    using StressTable = LOICollection::data::TypedTable<StressCol, 1>;

    bool isSeedPayload(std::string const& text) {
        return text.rfind("seed-", 0) == 0;
    }

    bool isWriterPayload(std::string const& text, std::size_t threads) {
        for (std::size_t thread = 0; thread < threads; ++thread)
            if (text == "writer-" + std::to_string(thread))
                return true;

        return false;
    }
}

namespace LOICollection::data {
    template <>
    struct TypedIndexPolicy<storage_stress_test::StressCol> {
        static constexpr auto kIndexed =
            makeIndexed<storage_stress_test::StressCol,
                        storage_stress_test::StressCol::muted,
                        storage_stress_test::StressCol::level>();
    };
}

TEST(ConnectionPoolStressTest, ConcurrentMixedAcquireReleaseStaysBounded) {
    auto path = tempDb("stress", "pool-mixed");

    {
        auto pool = ConnectionPool::create(path.string(), 3);
        ASSERT_TRUE(pool.has_value()) << pool.error().message();

        std::atomic<int> failures = 0;

        test_support::runConcurrently(12, [&](std::size_t) {
            for (int i = 0; i < 250; ++i) {
                auto conn = (*pool)->acquire(5000);
                if (!conn) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }

                if ((*pool)->activeTransaction() != nullptr)
                    failures.fetch_add(1, std::memory_order_relaxed);

                (*pool)->release(std::move(*conn));
            }
        });

        EXPECT_EQ(failures.load(), 0);
    }

    dropDb(path);
}

TEST(ConnectionPoolStressTest, WriteLockNeverAdmitsTwoHolders) {
    auto path = tempDb("stress", "pool-writer");

    {
        auto pool = ConnectionPool::create(path.string(), 2);
        ASSERT_TRUE(pool.has_value()) << pool.error().message();

        std::atomic<int> holders = 0;
        std::atomic<int> overlaps = 0;
        std::atomic<int> failures = 0;
        std::atomic<int> acquired = 0;

        test_support::runConcurrently(8, [&](std::size_t) {
            for (int i = 0; i < 150; ++i) {
                bool locked = false;

                for (int attempt = 0; attempt < 400 && !locked; ++attempt) {
                    if (!(*pool)->tryAcquireWrite(1)) {
                        std::this_thread::yield();
                        continue;
                    }

                    locked = true;

                    if (holders.fetch_add(1, std::memory_order_acq_rel) != 0)
                        overlaps.fetch_add(1, std::memory_order_relaxed);

                    std::this_thread::yield();

                    holders.fetch_sub(1, std::memory_order_acq_rel);
                    (*pool)->releaseWrite();
                    acquired.fetch_add(1, std::memory_order_relaxed);
                }

                if (!locked)
                    failures.fetch_add(1, std::memory_order_relaxed);
            }
        });

        EXPECT_EQ(overlaps.load(), 0);
        EXPECT_EQ(failures.load(), 0);
        EXPECT_EQ(acquired.load(), 8 * 150);
    }

    dropDb(path);
}

TEST(ConnectionPoolStressTest, ExhaustedPoolTimesOutAndRecovers) {
    auto path = tempDb("stress", "pool-timeout");

    {
        auto pool = ConnectionPool::create(path.string(), 1);
        ASSERT_TRUE(pool.has_value()) << pool.error().message();

        auto held = (*pool)->acquire(5000);
        ASSERT_TRUE(held.has_value()) << held.error().message();

        std::atomic<bool> timedOut = false;

        std::thread waiter([&]() {
            auto conn = (*pool)->acquire(30);
            if (conn)
                return;

            auto& err = conn.error();
            timedOut.store(
                err.isA<ll::ErrorCodeError>()
                    && err.as<ll::ErrorCodeError>().ec == BlockError::makeErrorCode(BlockError::BlockErrorCode::PoolTimeout),
                std::memory_order_relaxed
            );
        });

        waiter.join();
        EXPECT_TRUE(timedOut.load());

        (*pool)->release(std::move(*held));

        auto recovered = (*pool)->acquire(1000);
        ASSERT_TRUE(recovered.has_value()) << recovered.error().message();
        (*pool)->release(std::move(*recovered));
    }

    dropDb(path);
}

class BlockStoreStressTest : public testing::Test {
protected:
    void SetUp() override {
        this->path = tempDb("stress", "blockstore");

        auto repo = BlockRepository::open(this->path.string(), 6);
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

TEST_F(BlockStoreStressTest, ConcurrentMixedWorkloadStaysConsistent) {
    auto& store = this->repository->store();

    constexpr int kBlocks = 48;
    std::vector<BlockId> ids;
    std::vector<std::string> seeds;
    ids.reserve(kBlocks);
    seeds.reserve(kBlocks);

    for (int i = 0; i < kBlocks; ++i) {
        auto seed = "seed-" + std::to_string(i);
        auto id = store.createBlock(0, 2, "mix-" + std::to_string(i), seed);
        ASSERT_TRUE(id.has_value()) << id.error().message();

        ASSERT_TRUE(store.setProp(*id, 3, static_cast<std::int64_t>(i)).has_value());
        ASSERT_TRUE(store.setProp(*id, 4, "group" + std::to_string(i % 4)).has_value());

        ids.push_back(*id);
        seeds.push_back(std::move(seed));
    }

    std::atomic<int> failures = 0;

    test_support::runConcurrently(8, [&](std::size_t thread) {
        if (thread < 4) {
            const std::string payload = "writer-" + std::to_string(thread);

            for (int i = 0; i < 150; ++i) {
                const BlockId id = ids[(thread * 37 + i * 7) % kBlocks];

                switch (i % 3) {
                    case 0:
                        if (!store.setPayload(id, payload).has_value())
                            failures.fetch_add(1, std::memory_order_relaxed);
                        break;
                    case 1:
                        if (!store.setProp(id, 100 + static_cast<PropKey>(thread), static_cast<std::int64_t>(i)).has_value())
                            failures.fetch_add(1, std::memory_order_relaxed);
                        break;
                    default: {
                        auto record = store.load(id);
                        if (!record) {
                            failures.fetch_add(1, std::memory_order_relaxed);
                            break;
                        }

                        auto text = payloadText(record->payload);
                        if (!storage_stress_test::isSeedPayload(text)
                            && !storage_stress_test::isWriterPayload(text, 4))
                            failures.fetch_add(1, std::memory_order_relaxed);
                        break;
                    }
                }
            }

            return;
        }

        for (int i = 0; i < 300; ++i) {
            const BlockId id = ids[(thread * 13 + i * 5) % kBlocks];
            auto record = store.load(id);

            if (!record) {
                failures.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            auto text = payloadText(record->payload);
            if (!storage_stress_test::isSeedPayload(text)
                && !storage_stress_test::isWriterPayload(text, 4))
                failures.fetch_add(1, std::memory_order_relaxed);

            if (i % 10 == 0) {
                auto counted = store.countChildren(0, 2);
                if (!counted || counted.value() != kBlocks)
                    failures.fetch_add(1, std::memory_order_relaxed);

                auto rows = store.queryText(0, 4, "group1", 16);
                if (!rows || rows.value().empty())
                    failures.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });

    EXPECT_EQ(failures.load(), 0);

    for (int i = 0; i < kBlocks; ++i) {
        auto record = store.load(ids[i]);
        ASSERT_TRUE(record.has_value()) << record.error().message();

        auto text = payloadText(record->payload);
        EXPECT_TRUE(text == seeds[i] || storage_stress_test::isWriterPayload(text, 4)) << text;
    }

    auto counted = store.countChildren(0, 2);
    ASSERT_TRUE(counted.has_value()) << counted.error().message();
    EXPECT_EQ(counted.value(), static_cast<std::size_t>(kBlocks));
}

TEST_F(BlockStoreStressTest, ConcurrentInvalidationChurnKeepsCachedReadsCorrect) {
    auto& store = this->repository->store();

    constexpr int kBlocks = 32;
    std::vector<BlockId> ids;
    std::vector<std::string> names;
    ids.reserve(kBlocks);
    names.reserve(kBlocks);

    for (int i = 0; i < kBlocks; ++i) {
        auto name = "inv-" + std::to_string(i);
        auto id = store.createBlock(0, 6, name, "seed-" + std::to_string(i));
        ASSERT_TRUE(id.has_value()) << id.error().message();

        ids.push_back(*id);
        names.push_back(std::move(name));
    }

    for (auto id : ids)
        ASSERT_TRUE(store.load(id).has_value());

    std::atomic<int> failures = 0;

    test_support::runConcurrently(6, [&](std::size_t thread) {
        if (thread == 0 || thread == 5) {
            const std::string payload = "writer-" + std::to_string(thread);

            for (int i = 0; i < 200; ++i) {
                if (!store.setPayload(ids[i % kBlocks], payload).has_value())
                    failures.fetch_add(1, std::memory_order_relaxed);
            }

            return;
        }

        if (thread == 1) {
            for (int i = 0; i < 300; ++i) {
                store.invalidate(ids[i % kBlocks]);

                if (i % 3 == 0)
                    store.invalidateName(0, names[i % kBlocks]);
                if (i % 16 == 0)
                    store.invalidateAll();
            }

            return;
        }

        for (int i = 0; i < 400; ++i) {
            const std::size_t index = (thread * 11 + i) % kBlocks;
            auto record = store.load(ids[index]);

            if (!record) {
                failures.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            auto text = payloadText(record->payload);
            if (!storage_stress_test::isSeedPayload(text)
                && !storage_stress_test::isWriterPayload(text, 6))
                failures.fetch_add(1, std::memory_order_relaxed);

            if (i % 20 == 0) {
                auto byName = store.load(0, names[index]);
                if (!byName || byName->id != ids[index])
                    failures.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });

    EXPECT_EQ(failures.load(), 0);

    auto counted = store.countChildren(0, 6);
    ASSERT_TRUE(counted.has_value()) << counted.error().message();
    EXPECT_EQ(counted.value(), static_cast<std::size_t>(kBlocks));
}

TEST_F(BlockStoreStressTest, ConcurrentWriteBatchesSerializeWithoutLoss) {
    auto& store = this->repository->store();

    constexpr int kThreads = 4;
    constexpr int kBatches = 10;
    constexpr int kRows = 20;

    std::atomic<int> failures = 0;

    test_support::runConcurrently(kThreads, [&](std::size_t thread) {
        for (int batchIndex = 0; batchIndex < kBatches; ++batchIndex) {
            auto batch = WriteBatch::begin(store);
            if (!batch) {
                failures.fetch_add(1, std::memory_order_relaxed);
                return;
            }

            for (int row = 0; row < kRows; ++row) {
                auto id = (*batch)->append(
                    0, 7,
                    "stress-wb-" + std::to_string(thread) + "-"
                        + std::to_string(batchIndex) + "-" + std::to_string(row),
                    "p"
                );

                if (!id)
                    failures.fetch_add(1, std::memory_order_relaxed);
            }

            auto committed = (*batch)->commit();
            if (!committed || !*committed)
                failures.fetch_add(1, std::memory_order_relaxed);
        }
    });

    EXPECT_EQ(failures.load(), 0);

    auto counted = store.countChildren(0, 7);
    ASSERT_TRUE(counted.has_value()) << counted.error().message();
    EXPECT_EQ(counted.value(), static_cast<std::size_t>(kThreads * kBatches * kRows));

    std::unordered_set<std::size_t> seen;
    for (std::size_t thread = 0; thread < kThreads; ++thread) {
        for (int batchIndex = 0; batchIndex < kBatches; ++batchIndex) {
            for (int row = 0; row < kRows; ++row) {
                auto name = "stress-wb-" + std::to_string(thread) + "-"
                    + std::to_string(batchIndex) + "-" + std::to_string(row);
                auto record = store.load(0, name);
                if (!record) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }

                seen.insert(static_cast<std::size_t>(record->id));
            }
        }
    }

    EXPECT_EQ(failures.load(), 0);
    EXPECT_EQ(seen.size(), static_cast<std::size_t>(kThreads * kBatches * kRows));
}

TEST(JsonStorageStressTest, ConcurrentReadsWritesAndSavesStayValid) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "loicollectiona-stress-json";
    std::filesystem::remove_all(root);

    {
        JsonStorage storage(root / "shared.json");
        ASSERT_TRUE(storage.load().has_value());
        storage.set("shared", 0);

        std::atomic<int> failures = 0;

        test_support::runConcurrently(8, [&](std::size_t thread) {
            if (thread % 2 == 0) {
                for (int i = 0; i < 200; ++i) {
                    const std::string key =
                        "t" + std::to_string(thread) + "_" + std::to_string(i % 32);

                    storage.set(key, i);
                    storage.set("shared", i);

                    if (i % 20 == 0 && !storage.save().has_value())
                        failures.fetch_add(1, std::memory_order_relaxed);
                }

                return;
            }

            for (int i = 0; i < 300; ++i) {
                auto shared = storage.get<int>("shared");
                if (!shared)
                    failures.fetch_add(1, std::memory_order_relaxed);

                if (storage.has("missing-key"))
                    failures.fetch_add(1, std::memory_order_relaxed);

                if (storage.keys().empty())
                    failures.fetch_add(1, std::memory_order_relaxed);

                if (!storage.get().contains("shared"))
                    failures.fetch_add(1, std::memory_order_relaxed);
            }
        });

        EXPECT_EQ(failures.load(), 0);
        EXPECT_TRUE(storage.get().contains("shared"));
    }

    JsonStorage reloaded(root / "shared.json");
    ASSERT_TRUE(reloaded.load().has_value());

    auto shared = reloaded.get<int>("shared");
    EXPECT_TRUE(shared.has_value());
    EXPECT_GE(reloaded.keys().size(), 1u);

    std::filesystem::remove_all(root);
}

TEST(TypedTableStressTest, ConcurrentCellWritesAndQueriesKeepRowsVisible) {
    using namespace LOICollection::data;
    using storage_stress_test::StressCol;
    using storage_stress_test::StressTable;

    auto path = tempDb("stress", "typed");

    {
        auto repo = BlockRepository::open(path.string(), 6);
        ASSERT_TRUE(repo.has_value()) << repo.error().message();

        auto opened = StressTable::open(**repo, "stress_players");
        ASSERT_TRUE(opened.has_value()) << opened.error().message();
        auto& table = *opened;

        constexpr int kRows = 64;
        std::vector<std::string> rows;
        rows.reserve(kRows);

        for (int i = 0; i < kRows; ++i) {
            auto row = "row_" + std::to_string(i);
            ASSERT_TRUE(table.set(row, StressCol::name, "user" + std::to_string(i)).has_value());
            ASSERT_TRUE(table.set(row, StressCol::level, 0).has_value());
            ASSERT_TRUE(table.set(row, StressCol::muted, 1).has_value());
            rows.push_back(std::move(row));
        }

        std::atomic<int> failures = 0;

        test_support::runConcurrently(6, [&](std::size_t thread) {
            if (thread < 4) {
                for (int i = 0; i < 120; ++i) {
                    const std::string& row = rows[(thread * 17 + i) % kRows];
                    if (!table.set(row, StressCol::level, static_cast<int>(thread * 100 + i)).has_value())
                        failures.fetch_add(1, std::memory_order_relaxed);
                }

                return;
            }

            for (int i = 0; i < 80; ++i) {
                auto found = table.find(
                    FindMode::And, { { StressTable::Key{ StressCol::muted }, "1" } }
                );
                if (!found || found->size() != kRows)
                    failures.fetch_add(1, std::memory_order_relaxed);

                auto listed = table.list();
                if (!listed || listed->size() != kRows)
                    failures.fetch_add(1, std::memory_order_relaxed);

                auto level = table.get<int>(rows[i % kRows], StressCol::level);
                if (!level || *level < 0)
                    failures.fetch_add(1, std::memory_order_relaxed);
            }
        });

        EXPECT_EQ(failures.load(), 0);
    }

    dropDb(path);
}
