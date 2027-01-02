#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <thread>

#include "LOICollectionA/include/server/Plugins/web/WebDispatch.h"

using namespace LOICollection::server::Plugins;

TEST(WebDispatchTest, TimesOutWhenGameThreadDoesNotRespond) {
    WebDispatch dispatch(30);
    auto slot = dispatch.submit([]() -> WebDispatchOutcome {
        WebDispatchOutcome outcome;
        outcome.ok = true;
        outcome.status = 200;
        return outcome;
    });

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!WebDispatch::done(slot) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));

    ASSERT_TRUE(WebDispatch::done(slot));
    auto outcome = WebDispatch::take(slot);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.status, 504);
    EXPECT_EQ(outcome.code, "request_timeout");
}

TEST(WebDispatchTest, StopCompletesPendingSlots) {
    WebDispatch dispatch(5000);
    auto slot = dispatch.submit([]() -> WebDispatchOutcome {
        WebDispatchOutcome outcome;
        outcome.ok = true;
        outcome.status = 200;
        return outcome;
    });

    EXPECT_GE(dispatch.pending(), 1u);
    dispatch.stop();
    EXPECT_EQ(dispatch.pending(), 0u);
    ASSERT_TRUE(WebDispatch::done(slot));
    auto outcome = WebDispatch::take(slot);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.code, "request_timeout");
}

TEST(WebDispatchTest, SubmitAfterStopFailsImmediately) {
    WebDispatch dispatch(100);
    dispatch.stop();
    auto slot = dispatch.submit([]() -> WebDispatchOutcome {
        WebDispatchOutcome outcome;
        outcome.ok = true;
        outcome.status = 200;
        return outcome;
    });

    ASSERT_TRUE(WebDispatch::done(slot));
    auto outcome = WebDispatch::take(slot);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.code, "internal_error");
}

TEST(WebDispatchTest, QueueBackpressureRejectsWhenFull) {
    WebDispatch dispatch(5000, 2);
    auto first = dispatch.submit([]() -> WebDispatchOutcome {
        WebDispatchOutcome outcome;
        outcome.ok = true;
        outcome.status = 200;
        return outcome;
    });
    auto second = dispatch.submit([]() -> WebDispatchOutcome {
        WebDispatchOutcome outcome;
        outcome.ok = true;
        outcome.status = 200;
        return outcome;
    });
    auto third = dispatch.submit([]() -> WebDispatchOutcome {
        WebDispatchOutcome outcome;
        outcome.ok = true;
        outcome.status = 200;
        return outcome;
    });

    EXPECT_EQ(dispatch.pending(), 2u);
    ASSERT_TRUE(WebDispatch::done(third));
    auto outcome = WebDispatch::take(third);
    EXPECT_FALSE(outcome.ok);
    EXPECT_EQ(outcome.status, 503);
    EXPECT_EQ(outcome.code, "queue_full");
    dispatch.stop();
}
