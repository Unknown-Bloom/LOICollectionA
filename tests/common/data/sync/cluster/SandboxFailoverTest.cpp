#include <string>

#include <gtest/gtest.h>

#include "common/data/sync/sandbox/Sandbox.h"

namespace sandbox_failover_support {
    loic::test::NodeId latestLeader(loic::test::SandboxLog const& logs) {
        loic::test::NodeId leader = 0;
        auto marker = std::string(" became leader at term ");
        for (auto const& entry : logs.entries()) {
            auto position = entry.message.find(marker);
            if (position == std::string::npos)
                continue;
            auto prefix = std::string("DatabaseSync node ");
            if (!entry.message.starts_with(prefix))
                continue;
            auto idText = entry.message.substr(prefix.size(), position - prefix.size());
            try {
                leader = static_cast<loic::test::NodeId>(std::stoull(idText));
            } catch (...) {
            }
        }
        return leader;
    }
}

TEST(SandboxFailoverTest, LeaderStopElectsNewLeaderAndWritesResume) {
    loic::test::SandboxOptions options;
    options.nodeCount = 3;
    options.seed = 41;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(4000);

    auto firstLeader = sandbox_failover_support::latestLeader(sandbox.logs());
    ASSERT_NE(firstLeader, 0u);

    sandbox.stopNode(firstLeader);
    bool elected = false;
    for (int attempt = 0; attempt < 20 && !elected; ++attempt) {
        sandbox.runFor(500);
        auto nextLeader = sandbox_failover_support::latestLeader(sandbox.logs());
        if (nextLeader != 0 && nextLeader != firstLeader)
            elected = true;
    }
    EXPECT_TRUE(elected);

    auto writer = firstLeader == 1 ? 2 : 1;
    sandbox.upsert(writer, "failover", "row-1", "name", "after-election");
    sandbox.runFor(3000);
    auto reader = writer == 2 ? 3 : 2;
    auto value = sandbox.read(reader, "failover", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "after-election");

    sandbox.restartNode(firstLeader);
    ASSERT_TRUE(sandbox.waitConverged(60000));
    auto recovered = sandbox.read(firstLeader, "failover", "row-1", "name");
    ASSERT_TRUE(recovered.has_value());
    EXPECT_EQ(*recovered, "after-election");
}

TEST(SandboxFailoverTest, RestartCatchesUpMissedWrites) {
    loic::test::SandboxOptions options;
    options.nodeCount = 3;
    options.seed = 42;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(2500);

    sandbox.stopNode(3);
    sandbox.upsert(1, "catchup", "row-1", "name", "while-offline");
    sandbox.runFor(2000);
    sandbox.restartNode(3);

    ASSERT_TRUE(sandbox.waitConverged(60000));
    auto value = sandbox.read(3, "catchup", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "while-offline");
}
