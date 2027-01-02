#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "LOICollectionA/data/sync/SyncBatch.h"
#include "LOICollectionA/data/sync/SyncProtocol.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/SyncSource.h"
#include "common/data/sync/sandbox/Sandbox.h"

namespace sandbox_snapshot_support {
    std::string longValue(int index) {
        std::string value(280, static_cast<char>('a' + (index % 26)));
        value += "-" + std::to_string(index);
        return value;
    }

    void seedRowsOn(
        loic::test::Sandbox& sandbox, loic::test::NodeId node,
        std::string_view dataset, int count, std::string const& table,
        std::string const& keyPrefix, std::string const& field
    ) {
        for (int index = 0; index < count; ++index)
            sandbox.upsertIn(
                node, dataset, table, keyPrefix + std::to_string(index), field, longValue(index)
            );
    }

    void seedRows(
        loic::test::Sandbox& sandbox, int count, std::string const& table, std::string const& field
    ) {
        seedRowsOn(sandbox, 1, "data:test", count, table, "row-", field);
        sandbox.runFor(5000);
    }

    bool trimJournal(
        loic::test::Sandbox& sandbox, loic::test::NodeId node,
        std::string_view dataset, std::uint64_t origin, std::uint64_t upTo
    ) {
        return sandbox.trimJournal(node, dataset, origin, upTo);
    }

    void trimOriginOne(loic::test::Sandbox& sandbox) {
        ASSERT_TRUE(trimJournal(sandbox, 1, "data:test", 1, 1));
    }
}

TEST(SandboxSnapshotTest, LateNodeInstallsSnapshotAndIsThrottled) {
    loic::test::SandboxOptions options;
    options.nodeCount = 4;
    options.seed = 51;
    options.strict = true;
    options.configureNodes = [](LOICollection::data::sync::SyncConfig& config) -> void {
        config.repair.maxInboundSnapshotBytesPerSecond = 2000;
        config.repair.snapshotPageBytes = 1024;
    };

    loic::test::Sandbox sandbox(options);
    sandbox.read(1, "snapshot", "probe", "name");
    sandbox.startNode(1);
    sandbox.startNode(2);
    sandbox.startNode(3);
    sandbox.runFor(2500);
    sandbox_snapshot_support::seedRows(sandbox, 30, "snapshot", "name");
    auto replicated = sandbox.read(2, "snapshot", "row-0", "name");
    ASSERT_TRUE(replicated.has_value());
    EXPECT_EQ(*replicated, sandbox_snapshot_support::longValue(0));

    sandbox_snapshot_support::trimOriginOne(sandbox);
    sandbox.startNode(4);

    bool sawThrottle = false;
    for (int attempt = 0; attempt < 2000; ++attempt) {
        sandbox.runFor(50);
        if (sandbox.runtime(4).metrics().repairThrottled > 0)
            sawThrottle = true;
        if (sandbox.converged())
            break;
    }
    ASSERT_TRUE(sandbox.converged());
    auto metrics = sandbox.runtime(4).metrics();
    EXPECT_GT(metrics.snapshotRowsReceived, 0u);
    EXPECT_TRUE(sawThrottle);
    auto value = sandbox.read(4, "snapshot", "row-0", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, sandbox_snapshot_support::longValue(0));
    auto last = sandbox.read(4, "snapshot", "row-29", "name");
    ASSERT_TRUE(last.has_value());
    EXPECT_EQ(*last, sandbox_snapshot_support::longValue(29));
}

TEST(SandboxSnapshotTest, RestartMidSnapshotResumesAndConverges) {
    loic::test::SandboxOptions options;
    options.nodeCount = 4;
    options.seed = 52;
    options.strict = true;
    options.configureNodes = [](LOICollection::data::sync::SyncConfig& config) -> void {
        config.repair.maxInboundSnapshotBytesPerSecond = 1000;
        config.repair.snapshotPageBytes = 1024;
    };

    loic::test::Sandbox sandbox(options);
    sandbox.read(1, "snapshot", "probe", "name");
    sandbox.startNode(1);
    sandbox.startNode(2);
    sandbox.startNode(3);
    sandbox.runFor(2500);
    sandbox_snapshot_support::seedRows(sandbox, 40, "snapshot", "name");
    ASSERT_TRUE(sandbox.read(2, "snapshot", "row-0", "name").has_value());

    sandbox_snapshot_support::trimOriginOne(sandbox);
    sandbox.startNode(4);

    bool stoppedMidway = false;
    for (int attempt = 0; attempt < 2000; ++attempt) {
        sandbox.runFor(25);
        auto metrics = sandbox.runtime(4).metrics();
        if (metrics.snapshotBytesReceived > 0 && metrics.snapshotRowsReceived == 0) {
            sandbox.stopNode(4);
            stoppedMidway = true;
            break;
        }
    }
    ASSERT_TRUE(stoppedMidway);

    sandbox.restartNode(4);
    ASSERT_TRUE(sandbox.waitConverged(120000));
    auto value = sandbox.read(4, "snapshot", "row-0", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, sandbox_snapshot_support::longValue(0));
    auto last = sandbox.read(4, "snapshot", "row-39", "name");
    ASSERT_TRUE(last.has_value());
    EXPECT_EQ(*last, sandbox_snapshot_support::longValue(39));
}

TEST(SandboxSnapshotTest, ProviderDisappearsMidSnapshotThenResumes) {
    loic::test::SandboxOptions options;
    options.nodeCount = 4;
    options.seed = 53;
    options.strict = true;
    options.configureNodes = [](LOICollection::data::sync::SyncConfig& config) -> void {
        config.repair.maxInboundSnapshotBytesPerSecond = 1000;
        config.repair.snapshotPageBytes = 1024;
        config.repair.snapshotResumeWindowMs = 2000;
    };

    loic::test::Sandbox sandbox(options);
    sandbox.read(1, "snapshot", "probe", "name");
    sandbox.startNode(1);
    sandbox.startNode(2);
    sandbox.startNode(3);
    sandbox.runFor(2500);
    sandbox_snapshot_support::seedRows(sandbox, 35, "snapshot", "name");
    ASSERT_TRUE(sandbox.read(2, "snapshot", "row-0", "name").has_value());

    sandbox_snapshot_support::trimOriginOne(sandbox);
    sandbox.startNode(4);

    bool providerStopped = false;
    for (int attempt = 0; attempt < 2000; ++attempt) {
        sandbox.runFor(25);
        auto metrics = sandbox.runtime(4).metrics();
        if (metrics.snapshotBytesReceived > 0 && metrics.snapshotRowsReceived == 0) {
            sandbox.stopNode(1);
            providerStopped = true;
            break;
        }
    }
    ASSERT_TRUE(providerStopped);
    sandbox.runFor(500);
    sandbox.restartNode(1);

    ASSERT_TRUE(sandbox.waitConverged(120000));
    auto value = sandbox.read(4, "snapshot", "row-0", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, sandbox_snapshot_support::longValue(0));
    auto last = sandbox.read(4, "snapshot", "row-34", "name");
    ASSERT_TRUE(last.has_value());
    EXPECT_EQ(*last, sandbox_snapshot_support::longValue(34));
}

TEST(SandboxSnapshotTest, MultiDatasetMultiOriginSnapshotUnderThrottle) {
    loic::test::SandboxOptions options;
    options.nodeCount = 4;
    options.seed = 54;
    options.strict = true;
    options.datasets = { "data:test", "data:second" };
    options.configureNodes = [](LOICollection::data::sync::SyncConfig& config) -> void {
        config.repair.maxInboundSnapshotBytesPerSecond = 2000;
        config.repair.snapshotPageBytes = 1024;
        config.repair.snapshotResumeWindowMs = 5000;
    };

    loic::test::Sandbox sandbox(options);
    sandbox.readIn(1, "data:test", "snapshot", "probe", "name");
    sandbox.readIn(1, "data:second", "snapshot", "probe", "name");
    sandbox.startNode(1);
    sandbox.startNode(2);
    sandbox.startNode(3);
    sandbox.runFor(2500);

    sandbox_snapshot_support::seedRowsOn(
        sandbox, 1, "data:test", 20, "snapshot", "row-", "name"
    );
    sandbox_snapshot_support::seedRowsOn(
        sandbox, 2, "data:test", 20, "snapshot", "peer-", "name"
    );
    sandbox_snapshot_support::seedRowsOn(
        sandbox, 1, "data:second", 15, "snapshot", "row-", "name"
    );
    sandbox.runFor(6000);
    ASSERT_TRUE(sandbox.readIn(3, "data:test", "snapshot", "peer-0", "name").has_value());
    ASSERT_TRUE(sandbox.readIn(3, "data:second", "snapshot", "row-0", "name").has_value());

    ASSERT_TRUE(sandbox_snapshot_support::trimJournal(sandbox, 1, "data:test", 1, 1));
    ASSERT_TRUE(sandbox_snapshot_support::trimJournal(sandbox, 1, "data:test", 2, 1));
    ASSERT_TRUE(sandbox_snapshot_support::trimJournal(sandbox, 1, "data:second", 1, 1));
    sandbox.startNode(4);

    bool sawThrottle = false;
    for (int attempt = 0; attempt < 4000; ++attempt) {
        sandbox.runFor(50);
        if (sandbox.runtime(4).metrics().repairThrottled > 0)
            sawThrottle = true;
        if (sandbox.converged())
            break;
    }
    ASSERT_TRUE(sandbox.converged());
    auto metrics = sandbox.runtime(4).metrics();
    EXPECT_GT(metrics.snapshotRowsReceived, 0u);
    EXPECT_TRUE(sawThrottle);

    auto local = sandbox.readIn(4, "data:test", "snapshot", "row-19", "name");
    auto peer = sandbox.readIn(4, "data:test", "snapshot", "peer-19", "name");
    auto second = sandbox.readIn(4, "data:second", "snapshot", "row-14", "name");
    ASSERT_TRUE(local.has_value());
    ASSERT_TRUE(peer.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(*local, sandbox_snapshot_support::longValue(19));
    EXPECT_EQ(*peer, sandbox_snapshot_support::longValue(19));
    EXPECT_EQ(*second, sandbox_snapshot_support::longValue(14));
}

TEST(SandboxSnapshotTest, EmptySnapshotAdvancesAppliedAfterTrim) {
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 56;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.read(1, "emptysnap", "probe", "name");
    sandbox.startNode(1);
    sandbox.runFor(2500);
    sandbox.upsert(1, "emptysnap", "row-1", "name", "deleted-later");
    bool deleted = false;
    sandbox.scheduler().runInline(1, [&]() -> void {
        auto core = sandbox.runtime(1).findTableCore("data:test", "emptysnap");
        if (core.has_value())
            deleted = core->delRow("row-1").has_value();
    });
    ASSERT_TRUE(deleted);
    auto trimmed = sandbox.trimJournal(1, "data:test", 1, 2);
    ASSERT_TRUE(trimmed);

    sandbox.startNode(2);
    ASSERT_TRUE(sandbox.waitConverged(120000));
    auto applied = sandbox.runtime(2).metrics().datasets;
    ASSERT_EQ(applied.size(), 1u);
    bool found = false;
    for (auto const& [origin, seq] : applied[0].appliedVector) {
        if (origin == 1 && seq == 2) {
            found = true;
            break;
        }
    }
    EXPECT_TRUE(found);
}

TEST(SandboxSnapshotTest, ManifestAndPageProofsRejectTamperingAndForgery) {
    using namespace LOICollection::data::sync;
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 55;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    auto first = sandbox.runtime(1).nodeIdentity();
    auto second = sandbox.runtime(2).nodeIdentity();
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());

    std::vector<std::string> pages{ "page-0", "page-1", "page-2" };
    std::vector<std::array<std::uint8_t, 32>> leaves;
    for (auto const& page : pages)
        leaves.push_back(batchLeafHash(page));
    auto root = batchMerkleRoot(leaves);
    for (std::size_t index = 0; index < leaves.size(); ++index) {
        auto proof = batchMerkleProof(leaves, index);
        EXPECT_TRUE(verifyBatchProof(root, leaves[index], index, leaves.size(), proof));
    }
    auto tamperedPage = pages[1];
    tamperedPage[0] ^= 0x01;
    EXPECT_FALSE(verifyBatchProof(
        root, batchLeafHash(tamperedPage), 1, leaves.size(), batchMerkleProof(leaves, 1)
    ));
    auto tamperedProof = batchMerkleProof(leaves, 1);
    tamperedProof[0][0] ^= 0x01;
    EXPECT_FALSE(verifyBatchProof(root, leaves[1], 1, leaves.size(), tamperedProof));

    SnapshotManifestData manifest;
    manifest.dataset = "data:test";
    manifest.origin = 1;
    manifest.generation = 3;
    manifest.watermarkSeq = 7;
    manifest.pageCount = static_cast<std::uint32_t>(pages.size());
    manifest.totalBytes = 21;
    manifest.root = root;
    signSnapshotManifest(manifest, *first);
    EXPECT_TRUE(verifySnapshotManifest(manifest, first->publicKey));

    auto tamperedRoot = manifest;
    tamperedRoot.root[0] ^= 0x01;
    EXPECT_FALSE(verifySnapshotManifest(tamperedRoot, first->publicKey));

    auto forgedOrigin = manifest;
    forgedOrigin.origin = 2;
    EXPECT_FALSE(verifySnapshotManifest(forgedOrigin, first->publicKey));

    auto wrongSigner = manifest;
    signSnapshotManifest(wrongSigner, *second);
    EXPECT_FALSE(verifySnapshotManifest(wrongSigner, first->publicKey));
}
