#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "LOICollectionA/data/sync/internal/SyncTransport.h"
#include "common/data/sync/sandbox/Sandbox.h"
#include "common/data/sync/sandbox/SandboxExecutor.h"
#include "common/data/sync/sandbox/SandboxNetwork.h"
#include "common/data/sync/sandbox/SandboxRandom.h"
#include "common/data/sync/sandbox/SandboxScheduler.h"

namespace sandbox_transport_support {
    using Socket = LOICollection::data::sync::service_detail::ISyncSocket;
    using loic::test::SandboxExecutorState;
    using loic::test::SandboxNetwork;
    using loic::test::SandboxNodeContext;
    using loic::test::SandboxRandom;
    using loic::test::SandboxScheduler;
    using loic::test::SandboxTransport;

    std::shared_ptr<SandboxNodeContext> makeContext(
        SandboxScheduler& scheduler, SandboxRandom& random,
        SandboxNetwork& network, loic::test::NodeId node
    ) {
        auto context = std::make_shared<SandboxNodeContext>();
        context->scheduler = &scheduler;
        context->random = &random;
        context->network = &network;
        context->nodeId = node;
        context->state = std::make_shared<SandboxExecutorState>();
        return context;
    }

    struct TransportPair {
        SandboxScheduler scheduler;
        SandboxRandom random;
        SandboxNetwork network;
        std::shared_ptr<SandboxNodeContext> context1;
        std::shared_ptr<SandboxNodeContext> context2;
        std::shared_ptr<SandboxTransport> transport1;
        std::shared_ptr<SandboxTransport> transport2;
        std::shared_ptr<Socket> client;
        std::shared_ptr<Socket> server;
        std::string error;

        explicit TransportPair(std::uint16_t port)
            : scheduler(true),
              random(scheduler, 201),
              network(scheduler, random),
              context1(makeContext(scheduler, random, network, 1)),
              context2(makeContext(scheduler, random, network, 2)),
              transport1(std::make_shared<SandboxTransport>(context1)),
              transport2(std::make_shared<SandboxTransport>(context2)) {
            auto started = this->transport2->start(
                "127.0.0.1", port,
                [this](std::shared_ptr<Socket> socket, std::string const&) -> void {
                    this->server = std::move(socket);
                }
            );
            if (!started.has_value())
                this->error = started.error().message();
            this->transport1->dial(
                "127.0.0.1", port,
                [this](std::shared_ptr<Socket> socket, std::string const& dialError) -> void {
                    if (dialError.empty())
                        this->client = std::move(socket);
                    else
                        this->error = dialError;
                }
            );
            this->scheduler.runFor(10);
        }
    };
}

TEST(SandboxTransportTest, PartialReadsAndCrossChunkFramingPreserveStream) {
    sandbox_transport_support::TransportPair pair(29201);
    ASSERT_TRUE(pair.error.empty()) << pair.error;
    ASSERT_TRUE(pair.client);
    ASSERT_TRUE(pair.server);
    pair.network.setMaxWriteChunk(3);

    std::string const payload = "abcdefghij";
    std::size_t written = 0;
    pair.scheduler.runInline(1, [&]() -> void {
        while (written < payload.size()) {
            auto count = pair.client->writeSome(payload.data() + written, payload.size() - written);
            ASSERT_GT(count, 0);
            ASSERT_LE(count, 3);
            written += static_cast<std::size_t>(count);
        }
    });
    EXPECT_EQ(written, payload.size());

    std::string received;
    pair.scheduler.runInline(2, [&]() -> void {
        char buffer[2];
        while (received.size() < payload.size()) {
            auto count = pair.server->readSome(buffer, sizeof(buffer));
            ASSERT_GT(count, 0);
            ASSERT_LE(count, 2);
            received.append(buffer, static_cast<std::size_t>(count));
        }
    });
    EXPECT_EQ(received, payload);
}

TEST(SandboxTransportTest, BackpressureReturnsZeroAndResumesAfterRead) {
    sandbox_transport_support::TransportPair pair(29202);
    ASSERT_TRUE(pair.error.empty()) << pair.error;
    ASSERT_TRUE(pair.client);
    ASSERT_TRUE(pair.server);
    pair.network.setMaxBufferedBytes(4);

    pair.scheduler.runInline(1, [&]() -> void {
        EXPECT_EQ(pair.client->writeSome("abcdefghij", 10), 4);
        EXPECT_EQ(pair.client->writeSome("efghij", 6), 0);
    });

    std::string firstRead;
    pair.scheduler.runInline(2, [&]() -> void {
        char buffer[8]{};
        auto count = pair.server->readSome(buffer, 3);
        ASSERT_EQ(count, 3);
        firstRead.append(buffer, 3);
    });
    EXPECT_EQ(firstRead, "abc");

    pair.scheduler.runInline(1, [&]() -> void {
        EXPECT_EQ(pair.client->writeSome("efghij", 6), 3);
        EXPECT_EQ(pair.client->writeSome("j", 1), 0);
    });

    std::string secondRead;
    pair.scheduler.runInline(2, [&]() -> void {
        char buffer[8]{};
        while (secondRead.size() < 4) {
            auto count = pair.server->readSome(buffer, 4 - secondRead.size());
            ASSERT_GT(count, 0);
            secondRead.append(buffer, static_cast<std::size_t>(count));
        }
    });
    EXPECT_EQ(secondRead, "defg");

    pair.scheduler.runInline(1, [&]() -> void {
        EXPECT_EQ(pair.client->writeSome("hij", 3), 3);
    });
    std::string thirdRead;
    pair.scheduler.runInline(2, [&]() -> void {
        char buffer[8]{};
        while (thirdRead.size() < 3) {
            auto count = pair.server->readSome(buffer, 3 - thirdRead.size());
            ASSERT_GT(count, 0);
            thirdRead.append(buffer, static_cast<std::size_t>(count));
        }
    });
    EXPECT_EQ(thirdRead, "hij");
}

TEST(SandboxTransportTest, TruncatedWriteClosesAfterPartialBytes) {
    sandbox_transport_support::TransportPair pair(29203);
    ASSERT_TRUE(pair.error.empty()) << pair.error;
    ASSERT_TRUE(pair.client);
    ASSERT_TRUE(pair.server);
    pair.network.truncateNextWrite(1, 2, 3);

    pair.scheduler.runInline(1, [&]() -> void {
        EXPECT_EQ(pair.client->writeSome("abcdef", 6), 3);
        EXPECT_EQ(pair.client->writeSome("x", 1), -1);
    });
    pair.scheduler.runInline(2, [&]() -> void {
        char buffer[8]{};
        EXPECT_EQ(pair.server->readSome(buffer, sizeof(buffer)), 3);
        EXPECT_EQ(std::string(buffer, 3), "abc");
        EXPECT_EQ(pair.server->readSome(buffer, sizeof(buffer)), -1);
    });
}

TEST(SandboxTransportTest, DialFailureReportsErrorAndCanRetry) {
    using namespace loic::test;
    SandboxScheduler scheduler(true);
    SandboxRandom random(scheduler, 202);
    SandboxNetwork network(scheduler, random);
    auto context1 = sandbox_transport_support::makeContext(scheduler, random, network, 1);
    auto context2 = sandbox_transport_support::makeContext(scheduler, random, network, 2);
    auto transport1 = std::make_shared<SandboxTransport>(context1);
    auto transport2 = std::make_shared<SandboxTransport>(context2);

    std::string firstError;
    transport1->dial("127.0.0.1", 29204, [&](auto, std::string const& error) -> void {
        firstError = error;
    });
    scheduler.runFor(10);
    EXPECT_FALSE(firstError.empty());

    std::shared_ptr<sandbox_transport_support::Socket> accepted;
    auto started = transport2->start(
        "127.0.0.1", 29204,
        [&](auto socket, std::string const&) -> void { accepted = std::move(socket); }
    );
    ASSERT_TRUE(started.has_value());

    std::shared_ptr<sandbox_transport_support::Socket> dialed;
    std::string secondError;
    transport1->dial("127.0.0.1", 29204, [&](auto socket, std::string const& error) -> void {
        if (error.empty())
            dialed = std::move(socket);
        else
            secondError = error;
    });
    scheduler.runFor(10);
    EXPECT_TRUE(secondError.empty());
    ASSERT_TRUE(dialed);
    ASSERT_TRUE(accepted);
}

TEST(SandboxTransportTest, FragmentedWritesWithBackpressureStillConverge) {
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 203;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.network().setMaxWriteChunk(7);
    sandbox.network().setMaxBufferedBytes(64);
    sandbox.network().setLatency(5);
    sandbox.start();
    sandbox.upsert(1, "transport", "row-1", "name", std::string(160, 'x'));
    ASSERT_TRUE(sandbox.waitConverged(60000));
    auto value = sandbox.read(2, "transport", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, std::string(160, 'x'));
}

TEST(SandboxTransportTest, TruncatedFrameDuringSyncRecovers) {
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 204;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(2500);
    sandbox.network().truncateNextWrite(1, 2, 5);
    sandbox.upsert(1, "transport", "row-1", "name", "after-truncation");
    ASSERT_TRUE(sandbox.waitConverged(60000));
    auto value = sandbox.read(2, "transport", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "after-truncation");
}

TEST(SandboxTransportTest, DialFailureRetriesWhenPeerStartsLater) {
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 205;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.startNode(1);
    sandbox.runFor(1200);
    sandbox.startNode(2);
    sandbox.upsert(1, "transport", "row-1", "name", "late-peer");
    ASSERT_TRUE(sandbox.waitConverged(40000));
    auto value = sandbox.read(2, "transport", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "late-peer");
}
