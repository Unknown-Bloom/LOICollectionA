#include <gtest/gtest.h>

#include <memory>
#include <string>

#include <ll/api/event/EventBus.h>
#include <ll/api/service/Bedrock.h>

#include <mc/world/level/Level.h>
#include <mc/world/actor/player/Player.h>

#include "LOICollectionA/base/ServiceProvider.h"
#include "LOICollectionA/data/sqlite/block/BlockRepository.h"
#include "LOICollectionA/data/sqlite/block/TypedTable.h"
#include "LOICollectionA/include/server/Events/modules/ChatBroadcastEvent.h"
#include "LOICollectionA/include/server/Plugins/ChatPlugin.h"
#include "LOICollectionA/include/server/Plugins/MutePlugin.h"

#include "server/TestSimulatedPlayer.h"

using namespace LOICollection::server::Plugins;
using LOICollection::data::clearTypedTable;

class ChatHeadlessTest : public testing::Test {
protected:
    void SetUp() override {
        if (!ChatPlugin::getShared()->isValid())
            GTEST_SKIP() << "ChatPlugin is not valid";
    }

    void TearDown() override {
        if (!ChatPlugin::getShared()->isValid())
            return;

        auto db = ChatPlugin::getShared()->getDatabase();
        EXPECT_TRUE(clearTypedTable(*db, "Blacklist").has_value());
        EXPECT_TRUE(clearTypedTable(*db, "Titles").has_value());
        EXPECT_TRUE(clearTypedTable(*ServiceProvider::getInstance().getService<BlockRepository>("SettingsDB"), "Chat").has_value());

        if (MutePlugin::getShared()->isValid())
            EXPECT_TRUE(clearTypedTable(*MutePlugin::getShared()->getDatabase(), "Mute").has_value());
    }
};

TEST_F(ChatHeadlessTest, BroadcastPublishesEventAndFormats) {
    auto player = ll::service::getLevel()->getPlayer("test_player");
    ASSERT_TRUE(player);

    struct Captured {
        std::string uuid;
        std::string name;
        std::string content;
        std::string source;
        long long time = 0;
        bool received = false;
    } captured;

    auto listener = ll::event::EventBus::getInstance().emplaceListener<LOICollection::server::Events::ChatBroadcastEvent>(
        [&captured](LOICollection::server::Events::ChatBroadcastEvent& event) -> void {
            captured.uuid = event.getUuid();
            captured.name = event.getName();
            captured.content = event.getContent();
            captured.source = event.getSource();
            captured.time = event.getTime();
            captured.received = true;
        }
    );

    auto result = ChatPlugin::getShared()->broadcastHeadless(
        player->getUuid().asString(), player->getRealName(), "hello web", "web"
    );
    ll::event::EventBus::getInstance().removeListener(listener);

    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result->content, "hello web");
    EXPECT_NE(result->formatted.find(player->getRealName()), std::string::npos);
    EXPECT_NE(result->formatted.find("hello web"), std::string::npos);
    EXPECT_GT(result->time, 0);

    ASSERT_TRUE(captured.received);
    EXPECT_EQ(captured.uuid, player->getUuid().asString());
    EXPECT_EQ(captured.name, player->getRealName());
    EXPECT_EQ(captured.content, "hello web");
    EXPECT_EQ(captured.source, "web");
    EXPECT_EQ(captured.time, result->time);
}

TEST_F(ChatHeadlessTest, MutedPlayerRejected) {
    if (!MutePlugin::getShared()->isValid())
        GTEST_SKIP() << "MutePlugin is not valid";

    TestSimulatedPlayer player("test_web_chat_muted");
    ASSERT_TRUE(player.create());
    Player& actor = *player.getPlayer();

    ASSERT_TRUE(MutePlugin::getShared()->addMute(actor, "test", 3600).has_value());

    auto result = ChatPlugin::getShared()->broadcastHeadless(
        actor.getUuid().asString(), actor.getRealName(), "blocked", "web"
    );
    ASSERT_FALSE(result.has_value());
    ASSERT_TRUE(result.error().isA<ll::ErrorCodeError>());
    EXPECT_EQ(result.error().as<ll::ErrorCodeError>().ec, ChatPlugin::makeErrorCode(ChatPluginErrorCode::Muted));
}
