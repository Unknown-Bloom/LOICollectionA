#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <string>

#include <ll/api/service/Bedrock.h>
#include <ll/api/thread/ServerThreadExecutor.h>

#include <mc/world/level/Level.h>
#include <mc/world/actor/player/Player.h>

#include "LOICollectionA/base/ServiceProvider.h"
#include "LOICollectionA/base/Wrapper.h"

#include "LOICollectionA/ConfigPlugin.h"
#include "LOICollectionA/data/sqlite/block/BlockRepository.h"
#include "LOICollectionA/data/sqlite/block/TimeFold.h"
#include "LOICollectionA/data/sqlite/block/TypedTable.h"
#include "LOICollectionA/include/server/Plugins/types/wallet/WalletSchema.h"
#include "LOICollectionA/include/server/Plugins/wallet/WalletPlugin.h"
#include "LOICollectionA/utils/mc-server/ScoreboardUtils.h"

#include "server/TestSimulatedPlayer.h"

using namespace LOICollection::server::Plugins;
using LOICollection::data::clearTimeFold;
using LOICollection::data::clearTypedTable;

class WalletHeadlessTest : public testing::Test {
protected:
    void SetUp() override {
        if (!WalletPlugin::getShared()->isValid())
            GTEST_SKIP() << "WalletPlugin is not valid";

        auto config = ServiceProvider::getInstance().getService<ReadOnlyWrapper<Config::C_Config>>("Config")->get();
        this->mConfig = config.ServerConfig.Plugins.Wallet;
    }

    void TearDown() override {
        if (!WalletPlugin::getShared()->isValid())
            return;

        EXPECT_TRUE(WalletPlugin::getShared()->setExecutor(ll::thread::ServerThreadExecutor::getDefault()).has_value());
        auto storage = ServiceProvider::getInstance().getService<BlockRepository>("SettingsDB");

        for (const char* table : { "Wallet", "RedEnvelope", "RedEnvelopeGrab", "WalletFee", "WalletLedger", "WalletBank" }) {
            auto result = clearTypedTable(*storage, table);
            EXPECT_TRUE(result.has_value()) << "Unable to clear data";
        }

        for (const char* fold : { "WalletOutDaily", "WalletEnvelopeSendDaily", "WalletEnvelopeGrabDaily" }) {
            auto result = clearTimeFold(*storage, fold);
            EXPECT_TRUE(result.has_value()) << "Unable to clear time fold";
        }
    }

    Config::C_Wallet mConfig;
};

TEST_F(WalletHeadlessTest, OfflineCreditDebitInvariants) {
    auto wallet = WalletPlugin::getShared();
    std::string uuid = "00000000-0000-0000-0000-000000000003";

    ASSERT_TRUE(wallet->credit(uuid, 500).has_value());

    auto balance = wallet->getBalance(uuid);
    ASSERT_TRUE(balance.has_value());
    EXPECT_EQ(balance.value(), 500);

    auto table = WalletTable::open(*ServiceProvider::getInstance().getService<BlockRepository>("SettingsDB"), "Wallet");
    ASSERT_TRUE(table.has_value());

    auto score = table->get<long long>(uuid, WalletCol::score, 0);
    auto snapshot = table->get<long long>(uuid, WalletCol::balance, 0);
    ASSERT_TRUE(score.has_value());
    ASSERT_TRUE(snapshot.has_value());
    EXPECT_EQ(score.value(), 500);
    EXPECT_EQ(snapshot.value(), 500);

    ASSERT_TRUE(wallet->debit(uuid, 120).has_value());
    EXPECT_EQ(wallet->getBalance(uuid).value(), 380);
    EXPECT_EQ(table->get<long long>(uuid, WalletCol::score, 0).value(), 380);
    EXPECT_EQ(table->get<long long>(uuid, WalletCol::balance, 0).value(), 380);

    auto insufficient = wallet->debit(uuid, 9999);
    ASSERT_FALSE(insufficient.has_value());
    EXPECT_TRUE(insufficient.error().isA<ll::ErrorCodeError>());
    EXPECT_EQ(insufficient.error().as<ll::ErrorCodeError>().ec, WalletPlugin::makeErrorCode(WalletPluginErrorCode::InsufficientBalance));
    EXPECT_EQ(table->get<long long>(uuid, WalletCol::balance, 0).value(), 380);

    auto invalid = wallet->credit(uuid, 0);
    ASSERT_FALSE(invalid.has_value());
    EXPECT_EQ(invalid.error().as<ll::ErrorCodeError>().ec, WalletPlugin::makeErrorCode(WalletPluginErrorCode::InvalidArgument));
}

TEST_F(WalletHeadlessTest, TransferFromOfflineAndLedgerPage) {
    auto wallet = WalletPlugin::getShared();
    std::string payer = "00000000-0000-0000-0000-000000000001";

    ASSERT_TRUE(wallet->credit(payer, 4000).has_value());

    bool createdScoreboard = false;
    if (!ScoreboardUtils::hasScoreboard(this->mConfig.TargetScoreboard)) {
        createdScoreboard = true;
        ScoreboardUtils::create(this->mConfig.TargetScoreboard);
    }

    TestSimulatedPlayer target("test_web_target");
    ASSERT_TRUE(target.create());
    Player& targetPlayer = *target.getPlayer();
    ScoreboardUtils::setScore(targetPlayer, this->mConfig.TargetScoreboard, 0);

    auto transferred = wallet->transferFrom(payer, "payer", targetPlayer.getUuid().asString(), 100, false);
    ASSERT_TRUE(transferred.has_value()) << transferred.error().message();
    EXPECT_EQ(transferred->amount, 100);
    EXPECT_EQ(transferred->received, static_cast<long long>(100 * (1 - this->mConfig.ExchangeRate)));
    EXPECT_EQ(transferred->fee, 100 - transferred->received);
    EXPECT_EQ(transferred->balance, 3900);
    EXPECT_EQ(ScoreboardUtils::getScore(targetPlayer, this->mConfig.TargetScoreboard), transferred->received);

    auto page = wallet->getLedgerPage(payer, "", 10);
    ASSERT_TRUE(page.has_value());
    ASSERT_EQ(page->entries.size(), 1u);
    EXPECT_EQ(page->entries.front().type, "transfer");
    EXPECT_TRUE(page->entries.front().outgoing);
    EXPECT_EQ(page->entries.front().amount, transferred->received);
    EXPECT_FALSE(page->hasMore);

    auto confirmRequired = wallet->transferFrom(payer, "payer", targetPlayer.getUuid().asString(), 2000, false);
    ASSERT_FALSE(confirmRequired.has_value());
    EXPECT_EQ(confirmRequired.error().as<ll::ErrorCodeError>().ec, WalletPlugin::makeErrorCode(WalletPluginErrorCode::ConfirmRequired));

    auto confirmed = wallet->transferFrom(payer, "payer", targetPlayer.getUuid().asString(), 2000, true);
    ASSERT_TRUE(confirmed.has_value()) << confirmed.error().message();

    auto missing = wallet->transferFrom(payer, "payer", "00000000-0000-0000-0000-000000000099", 10, false);
    ASSERT_FALSE(missing.has_value());
    EXPECT_EQ(missing.error().as<ll::ErrorCodeError>().ec, WalletPlugin::makeErrorCode(WalletPluginErrorCode::NotFound));

    ASSERT_TRUE(wallet->debit(payer, wallet->getBalance(payer).value()).has_value());
    auto insufficient = wallet->transferFrom(payer, "payer", targetPlayer.getUuid().asString(), 10, false);
    ASSERT_FALSE(insufficient.has_value());
    EXPECT_EQ(insufficient.error().as<ll::ErrorCodeError>().ec, WalletPlugin::makeErrorCode(WalletPluginErrorCode::InsufficientBalance));

    if (createdScoreboard)
        ScoreboardUtils::remove(this->mConfig.TargetScoreboard);
}

TEST_F(WalletHeadlessTest, OfflineTransferAddsBalanceSnapshot) {
    auto wallet = WalletPlugin::getShared();
    std::string target = "00000000-0000-0000-0000-000000000002";

    auto table = WalletTable::open(*ServiceProvider::getInstance().getService<BlockRepository>("SettingsDB"), "Wallet");
    ASSERT_TRUE(table.has_value());
    ASSERT_TRUE(table->set(target, WalletCol::name, std::string("target")).has_value());
    ASSERT_TRUE(table->set(target, WalletCol::score, 50LL).has_value());
    ASSERT_TRUE(table->set(target, WalletCol::balance, 150LL).has_value());

    ASSERT_TRUE(wallet->transfer(target, 100).has_value());

    EXPECT_EQ(table->get<long long>(target, WalletCol::score, 0).value(), 150);
    EXPECT_EQ(table->get<long long>(target, WalletCol::balance, 0).value(), 250);
    EXPECT_EQ(wallet->getBalance(target).value(), 250);
}
