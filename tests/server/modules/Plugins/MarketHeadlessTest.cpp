#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <unordered_map>

#include <ll/api/service/Bedrock.h>
#include <ll/api/thread/ServerThreadExecutor.h>

#include <mc/world/level/Level.h>
#include <mc/world/item/ItemStack.h>
#include <mc/world/actor/player/Player.h>

#include "LOICollectionA/base/ServiceProvider.h"
#include "LOICollectionA/base/Wrapper.h"
#include "LOICollectionA/ConfigPlugin.h"
#include "LOICollectionA/data/sqlite/block/BlockRepository.h"
#include "LOICollectionA/data/sqlite/block/TypedTable.h"
#include "LOICollectionA/include/server/Plugins/market/MarketPlugin.h"
#include "LOICollectionA/include/server/Plugins/types/market/MarketSchema.h"
#include "LOICollectionA/include/server/Plugins/wallet/WalletPlugin.h"
#include "LOICollectionA/utils/mc-server/ScoreboardUtils.h"

using namespace LOICollection::server::Plugins;
using LOICollection::data::clearTypedTable;

class MarketHeadlessTest : public testing::Test {
protected:
    void SetUp() override {
        if (!MarketPlugin::getShared()->isValid())
            GTEST_SKIP() << "MarketPlugin is not valid";

        auto config = ServiceProvider::getInstance().getService<ReadOnlyWrapper<Config::C_Config>>("Config")->get();
        this->mConfig = config.ServerConfig.Plugins.Market;
    }

    void TearDown() override {
        if (!MarketPlugin::getShared()->isValid())
            return;

        MarketPlugin::getShared()->clearStoreRankCache();
        EXPECT_TRUE(MarketPlugin::getShared()->setExecutor(ll::thread::ServerThreadExecutor::getDefault()).has_value());

        auto db = MarketPlugin::getShared()->getDatabase();
        for (const char* table : { "Blacklist", "Item", "Store", "StoreItem", "StoreSale", "StoreReview", "StoreWanted", "StoreAuction" }) {
            EXPECT_TRUE(clearTypedTable(*db, table).has_value());
        }
        EXPECT_TRUE(clearTypedTable(*ServiceProvider::getInstance().getService<BlockRepository>("SettingsDB"), "Market").has_value());

        if (WalletPlugin::getShared()->isValid()) {
            auto settings = ServiceProvider::getInstance().getService<BlockRepository>("SettingsDB");
            for (const char* table : { "Wallet", "WalletLedger", "WalletFee", "WalletBank" })
                EXPECT_TRUE(clearTypedTable(*settings, table).has_value());
        }
    }

    bool seedListing(const std::string& id, const std::string& name, long long price, const std::string& introduce = "") {
        auto table = ItemTable::open(*MarketPlugin::getShared()->getDatabase(), "Item");
        if (!table.has_value())
            return false;

        std::unordered_map<std::string, std::string> row = {
            { "name", name },
            { "icon", "minecraft:grass_block" },
            { "introduce", introduce },
            { "data", "{Count:4b,Name:\"minecraft:grass_block\"}" },
            { "player_name", "seller" },
            { "player_uuid", "00000000-0000-0000-0000-000000000010" },
            { "score", std::to_string(price) },
        };
        return table->setRow(id, row).has_value();
    }

    Config::C_Market mConfig;
};

TEST_F(MarketHeadlessTest, ListingsPageSearchSortAndCursor) {
    ASSERT_TRUE(this->seedListing("1000", "alpha", 300, "first"));
    ASSERT_TRUE(this->seedListing("2000", "beta", 100, "second"));
    ASSERT_TRUE(this->seedListing("3000", "gamma", 200, "third"));

    auto market = MarketPlugin::getShared();

    auto first = market->getListingsPage("", "new", "", 2);
    ASSERT_TRUE(first.has_value()) << first.error().message();
    ASSERT_EQ(first->items.size(), 2u);
    EXPECT_EQ(first->items[0].id, "3000");
    EXPECT_EQ(first->items[1].id, "2000");
    EXPECT_EQ(first->items[0].quantity, 4);
    EXPECT_TRUE(first->hasMore);

    auto second = market->getListingsPage("", "new", first->nextCursor, 2);
    ASSERT_TRUE(second.has_value());
    ASSERT_EQ(second->items.size(), 1u);
    EXPECT_EQ(second->items[0].id, "1000");
    EXPECT_FALSE(second->hasMore);

    auto byPrice = market->getListingsPage("", "price_asc", "", 10);
    ASSERT_TRUE(byPrice.has_value());
    ASSERT_EQ(byPrice->items.size(), 3u);
    EXPECT_EQ(byPrice->items[0].id, "2000");
    EXPECT_EQ(byPrice->items[1].id, "3000");
    EXPECT_EQ(byPrice->items[2].id, "1000");

    auto searched = market->getListingsPage("beta", "new", "", 10);
    ASSERT_TRUE(searched.has_value());
    ASSERT_EQ(searched->items.size(), 1u);
    EXPECT_EQ(searched->items[0].name, "beta");
}

TEST_F(MarketHeadlessTest, BuyListingHeadlessFlow) {
    if (!WalletPlugin::getShared()->isValid())
        GTEST_SKIP() << "WalletPlugin is not valid";

    auto seller = ll::service::getLevel()->getPlayer("test_player");
    ASSERT_TRUE(seller);

    bool createdScoreboard = false;
    if (!ScoreboardUtils::hasScoreboard(this->mConfig.TargetScoreboard)) {
        createdScoreboard = true;
        ScoreboardUtils::create(this->mConfig.TargetScoreboard);
    }
    ScoreboardUtils::setScore(*seller, this->mConfig.TargetScoreboard, 0);

    ItemStack itemStack;
    itemStack.reinit("minecraft:grass_block", 1, 0);
    ASSERT_TRUE(MarketPlugin::getShared()->addItem(*seller, itemStack, "grass_block", "minecraft:grass_block", "desc", 100).has_value());

    auto items = MarketPlugin::getShared()->getItems(*seller);
    ASSERT_TRUE(items.has_value());
    ASSERT_FALSE(items->empty());
    std::string listingId = items->front();

    std::string buyerUuid = "00000000-0000-0000-0000-000000000020";
    ASSERT_TRUE(WalletPlugin::getShared()->credit(buyerUuid, 500).has_value());

    auto purchased = MarketPlugin::getShared()->buyListingHeadless(buyerUuid, "buyer", listingId);
    ASSERT_TRUE(purchased.has_value()) << purchased.error().message();
    EXPECT_EQ(purchased->price, 100);
    EXPECT_EQ(purchased->itemName, "grass_block");
    EXPECT_FALSE(purchased->itemData.empty());
    EXPECT_EQ(purchased->sellerUuid, seller->getUuid().asString());

    EXPECT_FALSE(MarketPlugin::getShared()->hasItem(listingId).value());
    EXPECT_EQ(WalletPlugin::getShared()->getBalance(buyerUuid).value(), 400);
    EXPECT_EQ(ScoreboardUtils::getScore(*seller, this->mConfig.TargetScoreboard), 100);

    auto second = MarketPlugin::getShared()->buyListingHeadless(buyerUuid, "buyer", listingId);
    ASSERT_FALSE(second.has_value());
    EXPECT_EQ(second.error().as<ll::ErrorCodeError>().ec, MarketPlugin::makeErrorCode(MarketPluginErrorCode::ItemNotFound));

    ASSERT_TRUE(MarketPlugin::getShared()->addItem(*seller, itemStack, "grass_block", "minecraft:grass_block", "expensive", 1000).has_value());
    auto itemsAfter = MarketPlugin::getShared()->getItems(*seller);
    ASSERT_TRUE(itemsAfter.has_value());
    ASSERT_FALSE(itemsAfter->empty());
    std::string expensiveId = itemsAfter->front();

    auto insufficient = MarketPlugin::getShared()->buyListingHeadless(buyerUuid, "buyer", expensiveId);
    ASSERT_FALSE(insufficient.has_value());
    EXPECT_EQ(insufficient.error().as<ll::ErrorCodeError>().ec, WalletPlugin::makeErrorCode(WalletPluginErrorCode::InsufficientBalance));
    EXPECT_TRUE(MarketPlugin::getShared()->hasItem(expensiveId).value());
    EXPECT_EQ(WalletPlugin::getShared()->getBalance(buyerUuid).value(), 400);

    if (createdScoreboard)
        ScoreboardUtils::remove(this->mConfig.TargetScoreboard);
}
