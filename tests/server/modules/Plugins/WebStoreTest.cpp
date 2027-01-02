#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <ll/api/io/LoggerRegistry.h>

#include "LOICollectionA/data/sqlite/block/BlockRepository.h"

#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

#include "common/TestSupport.h"
#include "common/data/StorageTestSupport.h"

using namespace LOICollection::server::Plugins;

class WebStoreTest : public testing::Test {
protected:
    void SetUp() override {
        this->mPath = storage_test_support::tempDb("web-store", "main");
        auto repo = BlockRepository::open(this->mPath.string(), 2);
        ASSERT_TRUE(repo.has_value()) << repo.error().message();
        this->mRepo = repo.value();
        this->mLogger = ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA");
        ASSERT_NE(this->mLogger, nullptr);
        this->mStore = std::make_unique<WebStore>(this->mRepo, this->mLogger);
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
    std::unique_ptr<WebStore> mStore;
};

TEST_F(WebStoreTest, BindCodeLifecycle) {
    auto created = this->mStore->createBindCode("hash_a", "u1", "alice", 1000, 100);
    ASSERT_TRUE(created.has_value()) << created.error().message();

    auto fetched = this->mStore->getBindCode("hash_a");
    ASSERT_TRUE(fetched.has_value());
    ASSERT_TRUE(fetched->has_value());
    EXPECT_EQ(fetched->value().uuid, "u1");
    EXPECT_EQ(fetched->value().name, "alice");
    EXPECT_EQ(fetched->value().expireAt, 1000);

    auto replaced = this->mStore->createBindCode("hash_b", "u1", "alice", 2000, 150);
    ASSERT_TRUE(replaced.has_value());
    auto oldCode = this->mStore->getBindCode("hash_a");
    ASSERT_TRUE(oldCode.has_value());
    EXPECT_FALSE(oldCode->has_value());

    auto replacedSame = this->mStore->createBindCode("hash_b", "u1", "alice", 3000, 200);
    ASSERT_TRUE(replacedSame.has_value());
    auto updated = this->mStore->getBindCode("hash_b");
    ASSERT_TRUE(updated.has_value());
    ASSERT_TRUE(updated->has_value());
    EXPECT_EQ(updated->value().expireAt, 3000);
    EXPECT_EQ(updated->value().createdAt, 200);

    ASSERT_TRUE(this->mStore->createBindCode("hash_c", "u2", "bob", 500, 100).has_value());
    auto purged = this->mStore->purgeExpired(600);
    ASSERT_TRUE(purged.has_value());
    EXPECT_TRUE(purged->empty());
    auto expired = this->mStore->getBindCode("hash_c");
    ASSERT_TRUE(expired.has_value());
    EXPECT_FALSE(expired->has_value());
}

TEST_F(WebStoreTest, PurgeExpiredClearsAllTables) {
    ASSERT_TRUE(this->mStore->createBindCode("bind_expired", "u1", "alice", 50, 10).has_value());
    ASSERT_TRUE(this->mStore->createBindCode("bind_live", "u2", "bob", 500, 10).has_value());

    WebSession expired;
    expired.tokenHash = "sess_expired";
    expired.uuid = "u1";
    expired.name = "alice";
    expired.createdAt = 10;
    expired.expireAt = 50;
    ASSERT_TRUE(this->mStore->createSession(expired, 5).has_value());

    WebSession live = expired;
    live.tokenHash = "sess_live";
    live.expireAt = 500;
    ASSERT_TRUE(this->mStore->createSession(live, 5).has_value());

    ASSERT_TRUE(this->mStore->beginIdempotency("idem_expired", "u1", "transfer", 10, 50).has_value());
    ASSERT_TRUE(this->mStore->beginIdempotency("idem_live", "u1", "transfer", 10, 500).has_value());

    auto purged = this->mStore->purgeExpired(100);
    ASSERT_TRUE(purged.has_value());
    ASSERT_EQ(purged->size(), 1u);
    EXPECT_EQ(purged->front(), "sess_expired");

    auto bindExpired = this->mStore->getBindCode("bind_expired");
    ASSERT_TRUE(bindExpired.has_value());
    EXPECT_FALSE(bindExpired->has_value());
    auto bindLive = this->mStore->getBindCode("bind_live");
    ASSERT_TRUE(bindLive.has_value());
    EXPECT_TRUE(bindLive->has_value());

    auto sessionExpired = this->mStore->getSession("sess_expired");
    ASSERT_TRUE(sessionExpired.has_value());
    EXPECT_FALSE(sessionExpired->has_value());
    auto sessionLive = this->mStore->getSession("sess_live");
    ASSERT_TRUE(sessionLive.has_value());
    EXPECT_TRUE(sessionLive->has_value());

    auto idemExpired = this->mStore->beginIdempotency("idem_expired", "u1", "transfer", 100, 600);
    ASSERT_TRUE(idemExpired.has_value());
    EXPECT_EQ(idemExpired->state, WebIdempotencyState::Acquired);
    auto idemLive = this->mStore->beginIdempotency("idem_live", "u1", "transfer", 100, 600);
    ASSERT_TRUE(idemLive.has_value());
    EXPECT_EQ(idemLive->state, WebIdempotencyState::Pending);
}

TEST_F(WebStoreTest, SessionLifecycleAndEviction) {
    WebSession session;
    session.uuid = "u1";
    session.name = "alice";

    for (int i = 0; i < 3; ++i) {
        session.tokenHash = "token_" + std::to_string(i);
        session.createdAt = 100 + i;
        session.expireAt = 1000 + i;
        auto evicted = this->mStore->createSession(session, 3);
        ASSERT_TRUE(evicted.has_value()) << evicted.error().message();
        EXPECT_TRUE(evicted->empty());
    }

    session.tokenHash = "token_3";
    session.createdAt = 200;
    session.expireAt = 2000;
    auto evicted = this->mStore->createSession(session, 3);
    ASSERT_TRUE(evicted.has_value());
    ASSERT_EQ(evicted->size(), 1u);
    EXPECT_EQ(evicted->front(), "token_0");

    auto oldest = this->mStore->getSession("token_0");
    ASSERT_TRUE(oldest.has_value());
    EXPECT_FALSE(oldest->has_value());

    auto touched = this->mStore->touchSession("token_3", 777);
    ASSERT_TRUE(touched.has_value());
    auto loaded = this->mStore->getSession("token_3");
    ASSERT_TRUE(loaded.has_value());
    ASSERT_TRUE(loaded->has_value());
    EXPECT_EQ(loaded->value().lastSeenAt, 777);

    auto purged = this->mStore->purgeExpired(3000);
    ASSERT_TRUE(purged.has_value());
    ASSERT_EQ(purged->size(), 3u);
    auto after = this->mStore->getSession("token_3");
    ASSERT_TRUE(after.has_value());
    EXPECT_FALSE(after->has_value());

    ASSERT_TRUE(this->mStore->createSession(session, 3).has_value());
    ASSERT_TRUE(this->mStore->deleteSession("token_3").has_value());
    auto deleted = this->mStore->getSession("token_3");
    ASSERT_TRUE(deleted.has_value());
    EXPECT_FALSE(deleted->has_value());
}

TEST_F(WebStoreTest, IdempotencyStateMachine) {
    auto first = this->mStore->beginIdempotency("key1", "u1", "transfer", 100, 700);
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->state, WebIdempotencyState::Acquired);

    auto pending = this->mStore->beginIdempotency("key1", "u1", "transfer", 110, 700);
    ASSERT_TRUE(pending.has_value());
    EXPECT_EQ(pending->state, WebIdempotencyState::Pending);

    ASSERT_TRUE(this->mStore->completeIdempotency("key1", "{\"ok\":true}").has_value());
    auto completed = this->mStore->beginIdempotency("key1", "u1", "transfer", 120, 700);
    ASSERT_TRUE(completed.has_value());
    EXPECT_EQ(completed->state, WebIdempotencyState::Completed);
    EXPECT_EQ(completed->response, "{\"ok\":true}");

    auto expired = this->mStore->beginIdempotency("key1", "u1", "transfer", 800, 1400);
    ASSERT_TRUE(expired.has_value());
    EXPECT_EQ(expired->state, WebIdempotencyState::Acquired);

    ASSERT_TRUE(this->mStore->failIdempotency("key1").has_value());
    auto retried = this->mStore->beginIdempotency("key1", "u1", "transfer", 810, 1410);
    ASSERT_TRUE(retried.has_value());
    EXPECT_EQ(retried->state, WebIdempotencyState::Acquired);
}

TEST_F(WebStoreTest, ConcurrentIdempotencyAcquiresOnce) {
    std::atomic<int> acquired{ 0 };
    std::atomic<int> pending{ 0 };
    std::atomic<int> failed{ 0 };

    test_support::runConcurrently(8, [this, &acquired, &pending, &failed](std::size_t) {
        auto result = this->mStore->beginIdempotency("race-key", "u1", "transfer", 100, 700);
        if (!result.has_value()) {
            failed.fetch_add(1);
            return;
        }
        if (result->state == WebIdempotencyState::Acquired)
            acquired.fetch_add(1);
        else if (result->state == WebIdempotencyState::Pending)
            pending.fetch_add(1);
    });

    EXPECT_EQ(failed.load(), 0);
    EXPECT_EQ(acquired.load(), 1);
    EXPECT_EQ(pending.load(), 7);
}

TEST_F(WebStoreTest, AdminFlagsPersisted) {
    ASSERT_TRUE(this->mStore->createBindCode("hash_admin", "u1", "alice", 1000, 100, true).has_value());
    ASSERT_TRUE(this->mStore->createBindCode("hash_user", "u2", "bob", 1000, 100, false).has_value());

    auto adminBind = this->mStore->getBindCode("hash_admin");
    ASSERT_TRUE(adminBind.has_value());
    ASSERT_TRUE(adminBind->has_value());
    EXPECT_TRUE(adminBind->value().admin);

    auto userBind = this->mStore->getBindCode("hash_user");
    ASSERT_TRUE(userBind.has_value());
    ASSERT_TRUE(userBind->has_value());
    EXPECT_FALSE(userBind->value().admin);

    WebSession session;
    session.tokenHash = "token_admin";
    session.uuid = "u1";
    session.name = "alice";
    session.createdAt = 100;
    session.expireAt = 500;
    session.lastSeenAt = 100;
    session.admin = true;
    ASSERT_TRUE(this->mStore->createSession(session, 3).has_value());

    auto stored = this->mStore->getSession("token_admin");
    ASSERT_TRUE(stored.has_value());
    ASSERT_TRUE(stored->has_value());
    EXPECT_TRUE(stored->value().admin);
}

TEST_F(WebStoreTest, BindAttemptLifecycle) {
    auto fresh = this->mStore->getBindAttempt("bind:key");
    ASSERT_TRUE(fresh.has_value());
    EXPECT_EQ(fresh->failures, 0);
    EXPECT_EQ(fresh->lockedUntil, 0);

    WebBindAttempt attempt;
    attempt.key = "bind:key";
    attempt.failures = 4;
    attempt.lockedUntil = 900;
    attempt.updatedAt = 500;
    ASSERT_TRUE(this->mStore->setBindAttempt(attempt).has_value());

    auto loaded = this->mStore->getBindAttempt("bind:key");
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->failures, 4);
    EXPECT_EQ(loaded->lockedUntil, 900);
    EXPECT_EQ(loaded->updatedAt, 500);

    ASSERT_TRUE(this->mStore->clearBindAttempt("bind:key").has_value());
    auto cleared = this->mStore->getBindAttempt("bind:key");
    ASSERT_TRUE(cleared.has_value());
    EXPECT_EQ(cleared->failures, 0);

    ASSERT_TRUE(this->mStore->setBindAttempt(attempt).has_value());
    ASSERT_TRUE(this->mStore->purgeExpired(500 + 86400).has_value());
    auto purged = this->mStore->getBindAttempt("bind:key");
    ASSERT_TRUE(purged.has_value());
    EXPECT_EQ(purged->failures, 0);
}

TEST_F(WebStoreTest, SessionListAndRevoke) {
    WebSession first;
    first.tokenHash = "token_1";
    first.uuid = "u1";
    first.name = "alice";
    first.createdAt = 100;
    first.expireAt = 1000;
    first.lastSeenAt = 100;
    ASSERT_TRUE(this->mStore->createSession(first, 5).has_value());

    WebSession second = first;
    second.tokenHash = "token_2";
    second.createdAt = 200;
    ASSERT_TRUE(this->mStore->createSession(second, 5).has_value());

    WebSession third = first;
    third.tokenHash = "token_3";
    third.uuid = "u2";
    third.name = "bob";
    third.createdAt = 300;
    ASSERT_TRUE(this->mStore->createSession(third, 5).has_value());

    auto sessions = this->mStore->listSessions();
    ASSERT_TRUE(sessions.has_value());
    ASSERT_EQ(sessions->size(), 3u);
    EXPECT_EQ(sessions->at(0).tokenHash, "token_3");
    EXPECT_EQ(sessions->at(1).tokenHash, "token_2");
    EXPECT_EQ(sessions->at(2).tokenHash, "token_1");

    auto removed = this->mStore->deleteSessionsByUuid("u1");
    ASSERT_TRUE(removed.has_value());
    ASSERT_EQ(removed->size(), 2u);
    auto remaining = this->mStore->listSessions();
    ASSERT_TRUE(remaining.has_value());
    ASSERT_EQ(remaining->size(), 1u);
    EXPECT_EQ(remaining->front().tokenHash, "token_3");

    auto missing = this->mStore->deleteSessionsByUuid("missing");
    ASSERT_TRUE(missing.has_value());
    EXPECT_TRUE(missing->empty());
}

TEST_F(WebStoreTest, AuditLogLifecycle) {
    ASSERT_TRUE(this->mStore->appendAudit(WebAuditEntry{ .id = "a1", .time = 100, .actorUuid = "u1", .actorName = "alice", .action = "auth.bind", .target = "web", .detail = "player" }).has_value());
    ASSERT_TRUE(this->mStore->appendAudit(WebAuditEntry{ .id = "a2", .time = 200, .actorUuid = "u2", .actorName = "bob", .action = "admin.revoke_player", .target = "u1", .detail = "sessions=1" }).has_value());
    ASSERT_TRUE(this->mStore->appendAudit(WebAuditEntry{ .id = "a3", .time = 300, .actorUuid = "u1", .actorName = "alice", .action = "auth.logout", .target = "u1", .detail = "" }).has_value());

    auto latest = this->mStore->listAudit("", 2);
    ASSERT_TRUE(latest.has_value());
    ASSERT_EQ(latest->size(), 2u);
    EXPECT_EQ(latest->at(0).id, "a3");
    EXPECT_EQ(latest->at(1).id, "a2");

    auto older = this->mStore->listAudit("a2", 10);
    ASSERT_TRUE(older.has_value());
    ASSERT_EQ(older->size(), 1u);
    EXPECT_EQ(older->front().id, "a1");

    ASSERT_TRUE(this->mStore->purgeAudit(199).has_value());
    auto remaining = this->mStore->listAudit("", 10);
    ASSERT_TRUE(remaining.has_value());
    ASSERT_EQ(remaining->size(), 2u);
    EXPECT_EQ(remaining->at(0).id, "a3");
    EXPECT_EQ(remaining->at(1).id, "a2");
}
