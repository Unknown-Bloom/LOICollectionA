#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "LOICollectionA/include/server/Plugins/web/WebHub.h"

using namespace LOICollection::server::Plugins;

namespace WebHubTestSupport {
    WebChatMessage message(const std::string& id, long long time) {
        WebChatMessage value;
        value.id = id;
        value.uuid = "uuid";
        value.name = "alice";
        value.content = "hello";
        value.formatted = "alice: hello";
        value.time = time;
        return value;
    }
}

TEST(WebHubTest, HistoryLimitAndCursor) {
    WebHub hub(2);
    hub.appendChat(WebHubTestSupport::message("m1", 1));
    hub.appendChat(WebHubTestSupport::message("m2", 2));
    hub.appendChat(WebHubTestSupport::message("m3", 3));

    auto all = hub.history("", 10);
    ASSERT_EQ(all.size(), 2u);
    EXPECT_EQ(all.at(0).id, "m2");
    EXPECT_EQ(all.at(1).id, "m3");

    auto before = hub.history("m3", 10);
    ASSERT_EQ(before.size(), 1u);
    EXPECT_EQ(before.front().id, "m2");

    auto latest = hub.history("", 1);
    ASSERT_EQ(latest.size(), 1u);
    EXPECT_EQ(latest.front().id, "m3");

    auto unknown = hub.history("missing", 10);
    ASSERT_EQ(unknown.size(), 2u);
    EXPECT_EQ(unknown.at(0).id, "m2");
    EXPECT_EQ(unknown.at(1).id, "m3");
}

TEST(WebHubTest, PublishChatAppendsMessage) {
    WebHub hub(4);
    hub.publishChat(WebHubTestSupport::message("m1", 1));
    hub.publishChat(WebHubTestSupport::message("m2", 2));

    auto history = hub.history("", 10);
    ASSERT_EQ(history.size(), 2u);
    EXPECT_EQ(history.at(0).id, "m1");
    EXPECT_EQ(history.at(1).id, "m2");
    EXPECT_EQ(hub.connectionCount(), 0u);
    EXPECT_EQ(hub.sessionConnectionCount("missing"), 0u);
    hub.disconnectSession("missing");
    hub.closeAll();
}
