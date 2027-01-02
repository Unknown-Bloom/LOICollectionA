#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <string>

#include <ll/api/io/LoggerRegistry.h>

#include "LOICollectionA/ConfigPlugin.h"
#include "LOICollectionA/data/sqlite/block/BlockRepository.h"

#include "LOICollectionA/include/server/Plugins/web/WebAuth.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"
#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

#include "common/data/StorageTestSupport.h"

using namespace LOICollection::server::Plugins;

class WebAuthTest : public testing::Test {
protected:
    void SetUp() override {
        this->mPath = storage_test_support::tempDb("web-auth", "main");
        auto repo = BlockRepository::open(this->mPath.string(), 2);
        ASSERT_TRUE(repo.has_value()) << repo.error().message();
        this->mRepo = repo.value();
        this->mLogger = ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA");
        ASSERT_NE(this->mLogger, nullptr);
        this->mStore = std::make_unique<WebStore>(this->mRepo, this->mLogger);
        ASSERT_TRUE(this->mStore->createTables().has_value());
        this->mOptions.BindCodeTtlSeconds = 300;
        this->mOptions.BindCodeMaxAttempts = 5;
        this->mOptions.SessionTtlHours = 72;
        this->mOptions.MaxSessionsPerPlayer = 3;
        this->mAuth = std::make_unique<WebAuth>(this->mStore.get(), this->mOptions, this->mLogger);
    }

    void TearDown() override {
        this->mAuth.reset();
        this->mStore.reset();
        this->mRepo.reset();
        storage_test_support::dropDb(this->mPath);
    }

    std::filesystem::path mPath;
    std::shared_ptr<BlockRepository> mRepo;
    std::shared_ptr<ll::io::Logger> mLogger;
    std::unique_ptr<WebStore> mStore;
    std::unique_ptr<WebAuth> mAuth;
    Config::C_Web mOptions;
};

TEST_F(WebAuthTest, ValidationHelpers) {
    EXPECT_TRUE(WebAuth::isValidPlayerName("Steve"));
    EXPECT_TRUE(WebAuth::isValidPlayerName("玩家甲"));
    EXPECT_FALSE(WebAuth::isValidPlayerName(""));
    EXPECT_FALSE(WebAuth::isValidPlayerName(" Steve"));
    EXPECT_FALSE(WebAuth::isValidPlayerName("Steve "));
    EXPECT_FALSE(WebAuth::isValidPlayerName("bad\nname"));
    EXPECT_FALSE(WebAuth::isValidPlayerName(std::string(33, 'a')));

    EXPECT_TRUE(WebAuth::isValidListingId("1730000000000000000"));
    EXPECT_TRUE(WebAuth::isValidListingId("listing_A-1"));
    EXPECT_FALSE(WebAuth::isValidListingId(""));
    EXPECT_FALSE(WebAuth::isValidListingId("bad id"));
    EXPECT_FALSE(WebAuth::isValidListingId(std::string(65, 'a')));

    EXPECT_TRUE(WebAuth::isValidIdempotencyKey("abcdef12"));
    EXPECT_TRUE(WebAuth::isValidIdempotencyKey("key-with_underscore-1234"));
    EXPECT_FALSE(WebAuth::isValidIdempotencyKey("short"));
    EXPECT_FALSE(WebAuth::isValidIdempotencyKey("bad key 12345"));

    EXPECT_TRUE(WebAuth::isValidAmount(1));
    EXPECT_TRUE(WebAuth::isValidAmount(999999999));
    EXPECT_FALSE(WebAuth::isValidAmount(0));
    EXPECT_FALSE(WebAuth::isValidAmount(-5));
    EXPECT_FALSE(WebAuth::isValidAmount(1000000000));

    EXPECT_EQ(WebAuth::sanitizeText("a\x01" "b\nc", 3), "abc");
    EXPECT_EQ(WebAuth::sanitizeText("你好世界", 2), "你好");
    EXPECT_EQ(WebAuth::sanitizeText("a你好b", 3), "a你好");
    EXPECT_EQ(WebAuth::sanitizeText("abc", 0), "");
    EXPECT_EQ(WebAuth::sanitizeText("abc", -1), "");

    std::string code = WebAuth::generateBindCode();
    EXPECT_EQ(code.size(), 10u);
    EXPECT_TRUE(WebAuth::isValidBindCode(code));
    EXPECT_EQ(WebAuth::normalizeCode(" ab2cdefghj "), "AB2CDEFGHJ");

    std::string token = WebAuth::generateToken();
    EXPECT_EQ(token.size(), 43u);
    EXPECT_EQ(WebAuth::hashSecret("abc").size(), 64u);
    EXPECT_EQ(WebAuth::hashSecret("abc"), WebAuth::hashSecret("abc"));

    EXPECT_EQ(WebAuth::cookieValue("foo=bar; loi_session=token123; baz=1", "loi_session"), "token123");
    EXPECT_EQ(WebAuth::cookieValue("foo=bar", "loi_session"), "");
    EXPECT_TRUE(WebAuth::sessionCookie("abc", 60, true).find("Secure") != std::string::npos);
    EXPECT_TRUE(WebAuth::sessionCookie("abc", 60, false).find("Secure") == std::string::npos);
}

TEST_F(WebAuthTest, BindAndSessionFlow) {
    long long now = 1000;
    std::string code = WebAuth::generateBindCode();
    ASSERT_TRUE(this->mStore->createBindCode(WebAuth::hashSecret(code), "uuid-1", "alice", now + 300, now).has_value());

    auto bound = this->mAuth->bind(code, "127.0.0.1", now);
    ASSERT_TRUE(bound.has_value()) << bound.error().message();
    EXPECT_EQ(bound->session.uuid, "uuid-1");
    EXPECT_EQ(bound->session.name, "alice");
    EXPECT_EQ(bound->session.expireAt, now + 72 * 3600);

    auto reused = this->mAuth->bind(code, "127.0.0.1", now);
    EXPECT_FALSE(reused.has_value());

    auto authenticated = this->mAuth->authenticate(bound->token, now + 10);
    ASSERT_TRUE(authenticated.has_value());
    EXPECT_EQ(authenticated->uuid, "uuid-1");

    auto expired = this->mAuth->authenticate(bound->token, bound->session.expireAt + 1);
    EXPECT_FALSE(expired.has_value());

    ASSERT_TRUE(this->mAuth->logout(bound->token).has_value());
    auto afterLogout = this->mAuth->authenticate(bound->token, now + 20);
    EXPECT_FALSE(afterLogout.has_value());
}

TEST_F(WebAuthTest, BindRejectsExpiredCode) {
    long long now = 1000;
    std::string code = WebAuth::generateBindCode();
    ASSERT_TRUE(this->mStore->createBindCode(WebAuth::hashSecret(code), "uuid-1", "alice", now + 10, now).has_value());

    auto bound = this->mAuth->bind(code, "127.0.0.1", now + 20);
    EXPECT_FALSE(bound.has_value());
}

TEST_F(WebAuthTest, PersistentLockoutAndAdminFlag) {
    long long now = 1000;
    std::string code = WebAuth::generateBindCode();
    ASSERT_TRUE(this->mStore->createBindCode(WebAuth::hashSecret(code), "uuid-admin", "admin", now + 300, now, true).has_value());

    for (int i = 0; i < 5; ++i) {
        auto failed = this->mAuth->bind("AAAAAAAAAA", "10.0.0.9", now);
        ASSERT_FALSE(failed.has_value());
        EXPECT_EQ(failed.error().as<ll::ErrorCodeError>().ec, WebAuth::makeErrorCode(WebAuthErrorCode::Unauthorized));
    }

    auto locked = this->mAuth->bind(code, "10.0.0.9", now + 10);
    ASSERT_FALSE(locked.has_value());
    EXPECT_EQ(locked.error().as<ll::ErrorCodeError>().ec, WebAuth::makeErrorCode(WebAuthErrorCode::Locked));

    auto other = this->mAuth->bind(code, "10.0.0.10", now + 10);
    ASSERT_TRUE(other.has_value()) << other.error().message();
    EXPECT_TRUE(other->session.admin);

    auto stored = this->mStore->getSession(other->session.tokenHash);
    ASSERT_TRUE(stored.has_value());
    ASSERT_TRUE(stored->has_value());
    EXPECT_TRUE(stored->value().admin);

    auto afterExpiry = this->mAuth->bind("AAAAAAAAAA", "10.0.0.9", now + 1000);
    ASSERT_FALSE(afterExpiry.has_value());
    EXPECT_NE(afterExpiry.error().as<ll::ErrorCodeError>().ec, WebAuth::makeErrorCode(WebAuthErrorCode::Locked));
}

TEST_F(WebAuthTest, HostAndOriginChecks) {
    EXPECT_TRUE(WebServer::validHost("127.0.0.1:8130"));
    EXPECT_TRUE(WebServer::validHost("example.com"));
    EXPECT_FALSE(WebServer::validHost(""));
    EXPECT_FALSE(WebServer::validHost("bad host"));
    EXPECT_FALSE(WebServer::validHost("evil.com/path"));

    EXPECT_EQ(WebServer::originHost("https://example.com:443"), "example.com");
    EXPECT_EQ(WebServer::originHost("http://127.0.0.1:8130/path"), "127.0.0.1:8130");
    EXPECT_EQ(WebServer::originHost("ftp://example.com"), "");
    EXPECT_EQ(WebServer::originHost("http://bad host"), "");

    EXPECT_TRUE(WebServer::originMatchesHost("http://127.0.0.1:8130", "127.0.0.1:8130"));
    EXPECT_TRUE(WebServer::originMatchesHost("https://example.com", "example.com:443"));
    EXPECT_TRUE(WebServer::originMatchesHost("https://example.com:443", "example.com"));
    EXPECT_FALSE(WebServer::originMatchesHost("https://evil.com", "example.com"));
    EXPECT_FALSE(WebServer::originMatchesHost("", "example.com"));

    EXPECT_EQ(WebServer::cspHost("https://example.com/app", "internal"), "example.com");
    EXPECT_EQ(WebServer::cspHost("", "127.0.0.1:8130"), "127.0.0.1:8130");
    EXPECT_EQ(WebServer::cspHost("", "bad host"), "");
}
