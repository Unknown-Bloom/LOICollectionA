#include <cstdint>
#include <string>

#include <gtest/gtest.h>

#include "LOICollectionA/data/sync/SyncConfig.h"

namespace sync_config_test {
    using namespace LOICollection::data::sync;

    SyncConfig validConfig() {
        SyncConfig config;
        config.enabled = true;
        config.nodeId = 1;
        config.bindAddress = "127.0.0.1";
        config.port = 24457;
        config.secret = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
        config.nodes.push_back(SyncNodeConfig{ 1, "127.0.0.1", 24457, "" });
        config.nodes.push_back(SyncNodeConfig{ 2, "127.0.0.1", 24458, "" });
        return config;
    }
}

TEST(SyncConfigTest, DisabledConfigSkipsValidation) {
    LOICollection::data::sync::SyncConfig config;
    EXPECT_TRUE(config.validate().has_value());
}

TEST(SyncConfigTest, AcceptsValidConfiguration) {
    auto config = sync_config_test::validConfig();
    EXPECT_TRUE(config.validate().has_value());
}

TEST(SyncConfigTest, DefaultsMatchDocumentedOperationalValues) {
    LOICollection::data::sync::SyncConfig config;
    EXPECT_EQ(config.bindAddress, "127.0.0.1");
    EXPECT_EQ(config.port, 0);
    EXPECT_EQ(config.diagnostics.format, "Text");
    EXPECT_EQ(config.repair.maxInboundSnapshotBytesPerSecond, 0);
    EXPECT_EQ(config.transport.ioThreads, 2);
    EXPECT_EQ(config.transport.workerThreads, 4);
    EXPECT_EQ(config.transport.maxBatchLeaves, 128u);
    EXPECT_EQ(config.repair.maxInboundSnapshots, 2);
}

TEST(SyncConfigTest, AcceptsJsonDiagnosticsFormat) {
    auto config = sync_config_test::validConfig();
    config.diagnostics.format = "Json";
    EXPECT_TRUE(config.validate().has_value());
}

TEST(SyncConfigTest, RejectsUnknownDiagnosticsFormat) {
    auto config = sync_config_test::validConfig();
    config.diagnostics.format = "Yaml";
    auto validated = config.validate();
    ASSERT_FALSE(validated.has_value());
    EXPECT_NE(validated.error().message().find("diagnostics format"), std::string::npos);
}

TEST(SyncConfigTest, AcceptsZeroSnapshotRateLimitAsUnlimited) {
    auto config = sync_config_test::validConfig();
    config.repair.maxInboundSnapshotBytesPerSecond = 0;
    EXPECT_TRUE(config.validate().has_value());
}

TEST(SyncConfigTest, AcceptsPositiveSnapshotRateLimit) {
    auto config = sync_config_test::validConfig();
    config.repair.maxInboundSnapshotBytesPerSecond = 1048576;
    EXPECT_TRUE(config.validate().has_value());
}

TEST(SyncConfigTest, RejectsNegativeSnapshotRateLimit) {
    auto config = sync_config_test::validConfig();
    config.repair.maxInboundSnapshotBytesPerSecond = -1;
    auto validated = config.validate();
    ASSERT_FALSE(validated.has_value());
    EXPECT_NE(validated.error().message().find("rate limit"), std::string::npos);
}

TEST(SyncConfigTest, RejectsDuplicateNodeIds) {
    auto config = sync_config_test::validConfig();
    config.nodes.push_back(LOICollection::data::sync::SyncNodeConfig{ 2, "127.0.0.1", 24459, "" });
    auto validated = config.validate();
    ASSERT_FALSE(validated.has_value());
    EXPECT_NE(validated.error().message().find("duplicated"), std::string::npos);
}

TEST(SyncConfigTest, ResolvesDerivedPortsAndMissingSelfEntry) {
    auto config = sync_config_test::validConfig();
    config.nodeId = 3;
    config.port = 0;
    config.nodes.clear();
    config.nodes.push_back(LOICollection::data::sync::SyncNodeConfig{ 1, "10.0.0.1", 0, "" });
    config.nodes.push_back(LOICollection::data::sync::SyncNodeConfig{ 2, "10.0.0.2", 0, "" });
    EXPECT_TRUE(config.validate().has_value());

    auto resolved = config.withDefaults();
    EXPECT_EQ(resolved.port, 24459);
    ASSERT_EQ(resolved.nodes.size(), 3u);
    EXPECT_EQ(resolved.nodes[0].port, 24457);
    EXPECT_EQ(resolved.nodes[1].port, 24458);
    EXPECT_EQ(resolved.nodes[2].id, 3u);
    EXPECT_EQ(resolved.nodes[2].port, 24459);
    EXPECT_EQ(resolved.nodes[2].address, "127.0.0.1");
}

TEST(SyncConfigTest, KeepsExplicitPortsAndSelfEntry) {
    auto config = sync_config_test::validConfig();
    auto resolved = config.withDefaults();
    EXPECT_EQ(resolved.port, 24457);
    EXPECT_EQ(resolved.nodes.size(), 2u);
    EXPECT_EQ(resolved.nodes[0].port, 24457);
    EXPECT_EQ(resolved.nodes[1].port, 24458);
}

TEST(SyncConfigTest, RejectsUnderivablePort) {
    auto config = sync_config_test::validConfig();
    config.nodeId = 50000;
    config.port = 0;
    config.nodes.clear();
    config.nodes.push_back(LOICollection::data::sync::SyncNodeConfig{ 50000, "10.0.0.1", 0, "" });
    EXPECT_FALSE(config.validate().has_value());
}

TEST(SyncConfigTest, RejectsLowEntropySecret) {
    auto config = sync_config_test::validConfig();
    config.secret = std::string(40, 'a');
    auto validated = config.validate();
    ASSERT_FALSE(validated.has_value());
    EXPECT_NE(validated.error().message().find("entropy"), std::string::npos);
}

TEST(SyncConfigTest, RejectsOutOfRangeTransportLimits) {
    auto leaves = sync_config_test::validConfig();
    leaves.transport.maxBatchLeaves = 129;
    EXPECT_FALSE(leaves.validate().has_value());

    auto workers = sync_config_test::validConfig();
    workers.transport.workerThreads = 0;
    EXPECT_FALSE(workers.validate().has_value());

    auto frame = sync_config_test::validConfig();
    frame.transport.maxFrameBytes = 1024;
    EXPECT_FALSE(frame.validate().has_value());

    auto batch = sync_config_test::validConfig();
    batch.transport.batchBytes = static_cast<std::int64_t>(batch.transport.packBytes) + 1;
    EXPECT_FALSE(batch.validate().has_value());
}

TEST(SyncConfigTest, RejectsInvalidRepairAndDiagnosticsLimits) {
    auto snapshots = sync_config_test::validConfig();
    snapshots.repair.maxInboundSnapshots = 0;
    EXPECT_FALSE(snapshots.validate().has_value());

    auto interval = sync_config_test::validConfig();
    interval.diagnostics.intervalSeconds = 0;
    EXPECT_FALSE(interval.validate().has_value());

    auto lag = sync_config_test::validConfig();
    lag.diagnostics.lagWarnMs = -1;
    EXPECT_FALSE(lag.validate().has_value());
}

TEST(SyncConfigTest, RejectsUnknownTablePolicy) {
    auto config = sync_config_test::validConfig();
    config.tablePolicies.push_back(
        LOICollection::data::sync::SyncTablePolicyConfig{
            "data:market", "orders", static_cast<LOICollection::data::sync::SyncTablePolicy>(99)
        }
    );
    EXPECT_FALSE(config.validate().has_value());
}

TEST(SyncConfigTest, AcceptsKeyOwnerTablePolicy) {
    auto config = sync_config_test::validConfig();
    config.tablePolicies.push_back(
        LOICollection::data::sync::SyncTablePolicyConfig{
            "data:market", "orders", LOICollection::data::sync::SyncTablePolicy::KeyOwner
        }
    );
    EXPECT_TRUE(config.validate().has_value());
}
