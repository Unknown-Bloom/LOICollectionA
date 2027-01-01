#include <cstdint>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "common/data/sync/sandbox/Sandbox.h"
#include "common/data/sync/sandbox/SandboxExecutor.h"

namespace sandbox_security_support {
    using namespace LOICollection::data::sync;
    using loic::test::SandboxExecutorState;
    using loic::test::SandboxNodeContext;

    bool hasConnectedLog(loic::test::Sandbox& sandbox) {
        auto marker = std::string("DatabaseSync connected to node ");
        for (auto const& entry : sandbox.logs().entries())
            if (entry.message.starts_with(marker))
                return true;
        return false;
    }

    std::uint64_t totalVerifyFailures(loic::test::Sandbox& sandbox) {
        std::uint64_t total = 0;
        for (loic::test::NodeId node = 1; node <= sandbox.nodeCount(); ++node)
            total += sandbox.runtime(node).metrics().verifyFailures;
        return total;
    }

    NodeIdentity identityOf(loic::test::Sandbox& sandbox, loic::test::NodeId node) {
        auto identity = sandbox.runtime(node).nodeIdentity();
        if (!identity.has_value())
            throw std::runtime_error("missing sandbox identity");
        return *identity;
    }

    void writeTrustStore(
        loic::test::Sandbox& sandbox, loic::test::NodeId node,
        std::vector<std::pair<loic::test::NodeId, std::string>> const& pins
    ) {
        auto path = sandbox.nodeDir(node) / "sync" / "trusted_nodes.json";
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output << "{";
        for (std::size_t index = 0; index < pins.size(); ++index) {
            if (index > 0)
                output << ",";
            output << "\"" << pins[index].first << "\":\"" << pins[index].second << "\"";
        }
        output << "}\n";
    }

    std::string publicKeyHex(NodeIdentity const& identity) {
        return SyncCrypto::toHex(identity.publicKey.data(), identity.publicKey.size());
    }

    std::shared_ptr<SandboxNodeContext> makeFakeContext(
        loic::test::Sandbox& sandbox, loic::test::NodeId node
    ) {
        auto context = std::make_shared<SandboxNodeContext>();
        context->scheduler = &sandbox.scheduler();
        context->random = nullptr;
        context->network = &sandbox.network();
        context->nodeId = node;
        context->state = std::make_shared<SandboxExecutorState>();
        return context;
    }
}

TEST(SandboxSecurityTest, WrongPskIsRejected) {
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 101;
    options.strict = true;
    options.configureNodes = [](LOICollection::data::sync::SyncConfig& config) -> void {
        if (config.nodeId == 2)
            config.secret = "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";
    };
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(2500);
    EXPECT_GT(sandbox_security_support::totalVerifyFailures(sandbox), 0u);
    EXPECT_FALSE(sandbox_security_support::hasConnectedLog(sandbox));
}

TEST(SandboxSecurityTest, TofuPinMismatchIsRejected) {
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 102;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    auto first = sandbox_security_support::identityOf(sandbox, 1);
    sandbox_security_support::writeTrustStore(
        sandbox, 1,
        { { 2, sandbox_security_support::publicKeyHex(first) } }
    );
    sandbox.start();
    sandbox.runFor(2500);
    EXPECT_GT(sandbox_security_support::totalVerifyFailures(sandbox), 0u);
    EXPECT_FALSE(sandbox_security_support::hasConnectedLog(sandbox));
}

TEST(SandboxSecurityTest, SwappedIdentityFilesAreRejectedByPins) {
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 103;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    auto first = sandbox_security_support::identityOf(sandbox, 1);
    auto second = sandbox_security_support::identityOf(sandbox, 2);
    sandbox_security_support::writeTrustStore(
        sandbox, 1,
        { { 2, sandbox_security_support::publicKeyHex(second) } }
    );
    sandbox_security_support::writeTrustStore(
        sandbox, 2,
        { { 1, sandbox_security_support::publicKeyHex(first) } }
    );
    sandbox.network().swapIdentity(1, 2);
    sandbox.start();
    sandbox.runFor(2500);
    EXPECT_GT(sandbox_security_support::totalVerifyFailures(sandbox), 0u);
    EXPECT_FALSE(sandbox_security_support::hasConnectedLog(sandbox));
}

TEST(SandboxSecurityTest, CorruptedHandshakeSignatureIsRejectedThenRetries) {
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 104;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.network().corruptOnce(2, 1, -1, 0x01, 1);
    sandbox.start();
    sandbox.runFor(3500);
    ASSERT_TRUE(sandbox_security_support::hasConnectedLog(sandbox));
    EXPECT_GT(sandbox_security_support::totalVerifyFailures(sandbox), 0u);
    sandbox.upsert(1, "security", "row-1", "name", "after-signature-corruption");
    ASSERT_TRUE(sandbox.waitConverged(30000));
    auto value = sandbox.read(2, "security", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "after-signature-corruption");
}

TEST(SandboxSecurityTest, HandshakeStallTimesOutAndRetries) {
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 105;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.network().delayNextWrite(1, 2, 1200);
    sandbox.start();
    sandbox.runFor(200);
    EXPECT_FALSE(sandbox_security_support::hasConnectedLog(sandbox));
    sandbox.runFor(3500);
    EXPECT_TRUE(sandbox_security_support::hasConnectedLog(sandbox));
    sandbox.upsert(1, "security", "row-1", "name", "after-stall");
    ASSERT_TRUE(sandbox.waitConverged(30000));
    auto value = sandbox.read(2, "security", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "after-stall");
}

TEST(SandboxSecurityTest, ReplayedHandshakeFrameIsRejected) {
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 106;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    std::string captured;
    sandbox.network().captureFrameOnce(1, 2, [&](std::string frame) -> void {
        captured = std::move(frame);
    });
    sandbox.start();
    sandbox.runFor(2500);
    ASSERT_FALSE(captured.empty());

    auto context = sandbox_security_support::makeFakeContext(sandbox, 1);
    loic::test::SandboxTransport fake(context);
    std::shared_ptr<LOICollection::data::sync::service_detail::ISyncSocket> fakeSocket;
    fake.dial("127.0.0.1", sandbox.port(2), [&](auto socket, std::string const& error) -> void {
        if (error.empty())
            fakeSocket = std::move(socket);
    });
    sandbox.runFor(100);
    ASSERT_TRUE(fakeSocket);

    bool written = false;
    sandbox.scheduler().runInline(1, [&]() -> void {
        auto count = fakeSocket->writeSome(captured.data(), captured.size());
        written = count == static_cast<std::int64_t>(captured.size());
    });
    ASSERT_TRUE(written);
    sandbox.runFor(300);

    std::int64_t readResult = 0;
    sandbox.scheduler().runInline(1, [&]() -> void {
        char buffer[64];
        readResult = fakeSocket->readSome(buffer, sizeof(buffer));
    });
    EXPECT_LT(readResult, 0);
}

TEST(SandboxSecurityTest, InjectedGarbageFrameClosesAndRecovers) {
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 107;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(2500);
    ASSERT_TRUE(sandbox_security_support::hasConnectedLog(sandbox));

    sandbox.network().injectFrame(1, 2, std::string(16, static_cast<char>(0x7f)));
    sandbox.runFor(2000);
    sandbox.upsert(1, "security", "row-1", "name", "after-injection");
    ASSERT_TRUE(sandbox.waitConverged(30000));
    auto value = sandbox.read(2, "security", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "after-injection");
    bool sawInjection = false;
    for (auto const& event : sandbox.scheduler().events())
        if (event.type == "net.inject")
            sawInjection = true;
    EXPECT_TRUE(sawInjection);
}

TEST(SandboxSecurityTest, CorruptedApplicationFrameIsRejectedAndRecovers) {
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 108;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(2500);
    ASSERT_TRUE(sandbox_security_support::hasConnectedLog(sandbox));

    auto baseline = sandbox_security_support::totalVerifyFailures(sandbox);
    sandbox.network().corruptOnce(1, 2, -1, 0x01);
    sandbox.upsert(1, "security", "row-1", "name", "after-frame-corruption");
    ASSERT_TRUE(sandbox.waitConverged(30000));
    EXPECT_GT(sandbox_security_support::totalVerifyFailures(sandbox), baseline);
    auto value = sandbox.read(2, "security", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "after-frame-corruption");
}
