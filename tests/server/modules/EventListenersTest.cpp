#include <gtest/gtest.h>

#include <string>
#include <vector>

#include <ll/api/event/EventBus.h>

#include "common/TestSupport.h"

#include "LOICollectionA/base/EventListeners.h"

#include "LOICollectionA/include/server/Events/modules/WalletTransferEvent.h"

using namespace LOICollection::modules;
using namespace LOICollection::server::Events;

namespace event_listeners_test {
    inline WalletTransferEvent makeEvent(long long amount = 1) {
        return WalletTransferEvent("from_uuid", "from_name", "to_uuid", "to_name", amount, 0, "test", 0);
    }
}

TEST(EventListenersTest, AddPublishAndReplaceSameName) {
    EventListeners listeners;
    int first = 0;
    int second = 0;

    listeners.add<WalletTransferEvent>("listener", [&](WalletTransferEvent&) -> void { ++first; });

    auto event = event_listeners_test::makeEvent();
    ll::event::EventBus::getInstance().publish(event);
    EXPECT_EQ(first, 1);

    listeners.add<WalletTransferEvent>("listener", [&](WalletTransferEvent&) -> void { ++second; });

    auto replaced = event_listeners_test::makeEvent();
    ll::event::EventBus::getInstance().publish(replaced);
    EXPECT_EQ(first, 1);
    EXPECT_EQ(second, 1);

    listeners.clear();
}

TEST(EventListenersTest, RemoveAndClearStopDelivery) {
    EventListeners listeners;
    int first = 0;
    int second = 0;

    listeners.add<WalletTransferEvent>("first", [&](WalletTransferEvent&) -> void { ++first; });
    listeners.add<WalletTransferEvent>("second", [&](WalletTransferEvent&) -> void { ++second; });

    EXPECT_TRUE(listeners.remove("first"));
    EXPECT_FALSE(listeners.remove("first"));

    auto afterRemove = event_listeners_test::makeEvent();
    ll::event::EventBus::getInstance().publish(afterRemove);
    EXPECT_EQ(first, 0);
    EXPECT_EQ(second, 1);

    listeners.clear();

    auto afterClear = event_listeners_test::makeEvent();
    ll::event::EventBus::getInstance().publish(afterClear);
    EXPECT_EQ(first, 0);
    EXPECT_EQ(second, 1);
}

TEST(EventListenersTest, PriorityOrdersCallbacks) {
    EventListeners listeners;
    std::vector<std::string> order;

    listeners.add<WalletTransferEvent>("normal", [&](WalletTransferEvent&) -> void { order.push_back("normal"); });
    listeners.add<WalletTransferEvent>("high", [&](WalletTransferEvent&) -> void { order.push_back("high"); }, ll::event::EventPriority::Highest);

    auto event = event_listeners_test::makeEvent();
    ll::event::EventBus::getInstance().publish(event);

    EXPECT_EQ(order, (std::vector<std::string>{ "high", "normal" }));

    listeners.clear();
}

TEST(EventListenersTest, ConcurrentAddRemoveAndClearStaySafe) {
    EventListeners listeners;

    test_support::runConcurrently(6, [&](std::size_t thread) {
        for (int i = 0; i < 200; ++i) {
            std::string name = "conc_" + std::to_string(thread) + "_" + std::to_string(i % 8);

            listeners.add<WalletTransferEvent>(name, [](WalletTransferEvent&) -> void {});

            if (i % 3 == 0)
                listeners.remove(name);

            if (thread == 0 && i % 17 == 0)
                listeners.clear();
        }
    });

    listeners.clear();
    EXPECT_FALSE(listeners.remove("conc_0_0"));
}
