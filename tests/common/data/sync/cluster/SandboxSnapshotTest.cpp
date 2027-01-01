#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/SyncSource.h"
#include "common/data/sync/sandbox/Sandbox.h"

namespace sandbox_snapshot_support {
    std::string longValue(int index) {
        std::string value(280, static_cast<char>('a' + (index % 26)));
        value += "-" + std::to_string(index);
        return value;
    }

    void seedRows(
        loic::test::Sandbox& sandbox, int count, std::string const& table, std::string const& field
    ) {
        for (int index = 0; index < count; ++index)
            sandbox.upsert(
                1, table, "row-" + std::to_string(index), field, longValue(index)
            );
        sandbox.runFor(5000);
    }

    void trimOriginOne(loic::test::Sandbox& sandbox) {
        bool trimmed = false;
        std::string error;
        sandbox.scheduler().runInline(1, [&]() -> void {
            auto& runtime = sandbox.runtime(1);
            auto* dataset = runtime.dataset("data:test");
            if (!dataset) {
                error = "missing dataset";
                return;
            }
            auto source = runtime.sources().source("sqlite");
            if (!source) {
                error = "missing sqlite source";
                return;
            }
            auto result = source->trimJournal(*dataset, 1, 1);
            if (!result.has_value()) {
                error = result.error().message();
                return;
            }
            trimmed = result->has_value();
        });
        if (!error.empty())
            throw std::runtime_error(error);
        ASSERT_TRUE(trimmed);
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
