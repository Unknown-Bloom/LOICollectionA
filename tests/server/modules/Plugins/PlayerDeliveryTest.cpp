#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <string>

#include <ll/api/io/LoggerRegistry.h>

#include "LOICollectionA/data/sqlite/block/BlockRepository.h"

#include "LOICollectionA/include/server/Plugins/PlayerDelivery.h"

#include "common/data/StorageTestSupport.h"

using namespace LOICollection::server::Plugins;

class PlayerDeliveryTest : public testing::Test {
protected:
    void SetUp() override {
        this->mPath = storage_test_support::tempDb("player-delivery", "market");
        auto repo = BlockRepository::open(this->mPath.string(), 2);
        ASSERT_TRUE(repo.has_value()) << repo.error().message();
        this->mRepo = repo.value();
        this->mLogger = ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA");
        ASSERT_NE(this->mLogger, nullptr);
        this->mStore = std::make_unique<PlayerDeliveryStore>(this->mRepo, this->mLogger);
        auto created = this->mStore->createTables();
        ASSERT_TRUE(created.has_value()) << created.error().message();
    }

    void TearDown() override {
        this->mStore.reset();
        this->mRepo.reset();
        storage_test_support::dropDb(this->mPath);
    }

    std::filesystem::path mPath;
    std::shared_ptr<BlockRepository> mRepo;
    std::shared_ptr<ll::io::Logger> mLogger;
    std::unique_ptr<PlayerDeliveryStore> mStore;
};

TEST_F(PlayerDeliveryTest, EnqueueListAndOrdering) {
    PlayerDelivery first;
    first.id = "d1";
    first.uuid = "u1";
    first.name = "alice";
    first.type = "market_item";
    first.data = "{Count:1}";
    first.source = "listing1";
    first.createdAt = 200;
    auto firstId = this->mStore->enqueue(first);
    ASSERT_TRUE(firstId.has_value());
    EXPECT_EQ(firstId.value(), "d1");

    PlayerDelivery second = first;
    second.id = "d2";
    second.createdAt = 100;
    second.source = "listing2";
    ASSERT_TRUE(this->mStore->enqueue(second).has_value());

    PlayerDelivery other = first;
    other.id = "d3";
    other.uuid = "u2";
    other.createdAt = 50;
    ASSERT_TRUE(this->mStore->enqueue(other).has_value());

    auto listed = this->mStore->list("u1", 100, 300);
    ASSERT_TRUE(listed.has_value());
    ASSERT_EQ(listed->size(), 2u);
    EXPECT_EQ(listed->at(0).id, "d2");
    EXPECT_EQ(listed->at(1).id, "d1");
    EXPECT_EQ(listed->at(0).type, "market_item");
    EXPECT_EQ(listed->at(0).source, "listing2");

    auto generated = first;
    generated.id.clear();
    auto generatedId = this->mStore->enqueue(generated);
    ASSERT_TRUE(generatedId.has_value());
    EXPECT_EQ(generatedId.value().size(), 16u);
}

TEST_F(PlayerDeliveryTest, ClaimPreventsDuplicatesAndReassignsAfterTimeout) {
    PlayerDelivery delivery;
    delivery.id = "d1";
    delivery.uuid = "u1";
    delivery.name = "alice";
    delivery.type = "market_item";
    delivery.data = "{Count:1}";
    delivery.source = "listing1";
    delivery.createdAt = 50;
    ASSERT_TRUE(this->mStore->enqueue(delivery).has_value());

    auto firstClaim = this->mStore->claim("d1", 1, 100, 300);
    ASSERT_TRUE(firstClaim.has_value());
    EXPECT_TRUE(firstClaim.value());

    auto duplicate = this->mStore->claim("d1", 2, 200, 300);
    ASSERT_TRUE(duplicate.has_value());
    EXPECT_FALSE(duplicate.value());

    auto hidden = this->mStore->list("u1", 200, 300);
    ASSERT_TRUE(hidden.has_value());
    EXPECT_TRUE(hidden->empty());

    auto reassigned = this->mStore->claim("d1", 2, 400, 300);
    ASSERT_TRUE(reassigned.has_value());
    EXPECT_TRUE(reassigned.value());

    auto claimedFresh = this->mStore->list("u1", 400, 300);
    ASSERT_TRUE(claimedFresh.has_value());
    EXPECT_TRUE(claimedFresh->empty());

    auto visible = this->mStore->list("u1", 700, 300);
    ASSERT_TRUE(visible.has_value());
    ASSERT_EQ(visible->size(), 1u);
    EXPECT_EQ(visible->front().claimedBy, 2);

    ASSERT_TRUE(this->mStore->remove("d1").has_value());
    auto empty = this->mStore->list("u1", 400, 300);
    ASSERT_TRUE(empty.has_value());
    EXPECT_TRUE(empty->empty());

    auto missing = this->mStore->claim("missing", 1, 100, 300);
    ASSERT_TRUE(missing.has_value());
    EXPECT_FALSE(missing.value());
}
