#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "common/data/sync/sandbox/Sandbox.h"

namespace sandbox_election_support {
    struct LeaderRecord {
        loic::test::NodeId leader = 0;
        std::uint64_t term = 0;
    };

    LeaderRecord latestLeader(loic::test::Sandbox& sandbox) {
        LeaderRecord result;
        auto prefix = std::string("DatabaseSync node ");
        auto marker = std::string(" became leader at term ");
        for (auto const& entry : sandbox.logs().entries()) {
            if (!entry.message.starts_with(prefix))
                continue;
            auto position = entry.message.find(marker);
            if (position == std::string::npos)
                continue;
            try {
                auto idText = entry.message.substr(prefix.size(), position - prefix.size());
                auto termText = entry.message.substr(position + marker.size());
                result.leader = static_cast<loic::test::NodeId>(std::stoull(idText));
                result.term = static_cast<std::uint64_t>(std::stoull(termText));
            } catch (...) {
            }
        }
        return result;
    }

    bool anyNodeLog(
        loic::test::Sandbox& sandbox, loic::test::NodeId node, std::string const& fragment
    ) {
        for (auto const& entry : sandbox.logs().entries(node))
            if (entry.message.find(fragment) != std::string::npos)
                return true;
        return false;
    }

    bool waitForNewLeader(
        loic::test::Sandbox& sandbox, loic::test::NodeId previous,
        LeaderRecord& out, int attempts = 24
    ) {
        for (int attempt = 0; attempt < attempts; ++attempt) {
            sandbox.runFor(500);
            auto current = latestLeader(sandbox);
            if (current.leader != 0 && current.leader != previous) {
                out = current;
                return true;
            }
        }
        return false;
    }
}

TEST(SandboxElectionTest, RestartedOldLeaderLearnsNewTerm) {
    loic::test::SandboxOptions options;
    options.nodeCount = 3;
    options.seed = 301;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(4000);

    auto first = sandbox_election_support::latestLeader(sandbox);
    ASSERT_NE(first.leader, 0u);
    sandbox.stopNode(first.leader);

    sandbox_election_support::LeaderRecord second;
    ASSERT_TRUE(sandbox_election_support::waitForNewLeader(sandbox, first.leader, second));
    EXPECT_GT(second.term, first.term);

    sandbox.restartNode(first.leader);
    sandbox.runFor(3000);
    EXPECT_EQ(sandbox_election_support::latestLeader(sandbox).leader, second.leader);

    auto discovered = "DatabaseSync discovered leader node " + std::to_string(second.leader);
    EXPECT_TRUE(sandbox_election_support::anyNodeLog(sandbox, first.leader, discovered));

    sandbox.upsert(first.leader, "election", "row-1", "name", "old-leader-write");
    ASSERT_TRUE(sandbox.waitConverged(30000));
    auto value = sandbox.read(second.leader, "election", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "old-leader-write");
}

TEST(SandboxElectionTest, IsolatedLeaderStepsDownAfterReconnect) {
    loic::test::SandboxOptions options;
    options.nodeCount = 3;
    options.seed = 302;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(4000);

    auto first = sandbox_election_support::latestLeader(sandbox);
    ASSERT_NE(first.leader, 0u);
    std::vector<loic::test::NodeId> others;
    for (loic::test::NodeId node = 1; node <= 3; ++node)
        if (node != first.leader)
            others.push_back(node);
    sandbox.network().partition({ first.leader }, others);

    sandbox_election_support::LeaderRecord second;
    ASSERT_TRUE(sandbox_election_support::waitForNewLeader(sandbox, first.leader, second));
    EXPECT_GT(second.term, first.term);
    EXPECT_NE(second.leader, first.leader);

    sandbox.network().heal();
    sandbox.runFor(3000);
    EXPECT_EQ(sandbox_election_support::latestLeader(sandbox).leader, second.leader);
    auto changed = "DatabaseSync leader changed from node " + std::to_string(first.leader)
        + " to node " + std::to_string(second.leader);
    EXPECT_TRUE(sandbox_election_support::anyNodeLog(sandbox, first.leader, changed));

    sandbox.upsert(first.leader, "election", "row-1", "name", "after-heal");
    ASSERT_TRUE(sandbox.waitConverged(30000));
    auto value = sandbox.read(second.leader, "election", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "after-heal");
}

TEST(SandboxElectionTest, SplitVoteWithoutQuorumElectsNobodyUntilHeal) {
    loic::test::SandboxOptions options;
    options.nodeCount = 4;
    options.seed = 303;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.network().partition({ 1, 2 }, { 3, 4 });
    sandbox.start();
    sandbox.runFor(8000);
    EXPECT_EQ(sandbox_election_support::latestLeader(sandbox).leader, 0u);

    sandbox.network().heal();
    bool elected = false;
    for (int attempt = 0; attempt < 30 && !elected; ++attempt) {
        sandbox.runFor(500);
        if (sandbox_election_support::latestLeader(sandbox).leader != 0)
            elected = true;
    }
    ASSERT_TRUE(elected);
    sandbox.upsert(1, "election", "row-1", "name", "after-split-vote");
    ASSERT_TRUE(sandbox.waitConverged(30000));
    auto value = sandbox.read(4, "election", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "after-split-vote");
}

TEST(SandboxElectionTest, MinorityPartitionCannotFormSecondLeader) {
    loic::test::SandboxOptions options;
    options.nodeCount = 5;
    options.seed = 304;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(4000);

    auto first = sandbox_election_support::latestLeader(sandbox);
    ASSERT_NE(first.leader, 0u);
    loic::test::NodeId partner = first.leader == 1 ? 2 : 1;
    std::vector<loic::test::NodeId> minority{ first.leader, partner };
    std::vector<loic::test::NodeId> majority;
    for (loic::test::NodeId node = 1; node <= 5; ++node)
        if (node != first.leader && node != partner)
            majority.push_back(node);
    sandbox.network().partition(minority, majority);

    sandbox_election_support::LeaderRecord second;
    ASSERT_TRUE(sandbox_election_support::waitForNewLeader(sandbox, first.leader, second));
    EXPECT_GT(second.term, first.term);
    bool inMajority = false;
    for (auto node : majority)
        if (node == second.leader)
            inMajority = true;
    EXPECT_TRUE(inMajority);

    sandbox.network().heal();
    sandbox.runFor(3000);
    EXPECT_EQ(sandbox_election_support::latestLeader(sandbox).leader, second.leader);
    sandbox.upsert(first.leader, "election", "row-1", "name", "from-minority");
    sandbox.upsert(second.leader, "election", "row-2", "name", "from-majority");
    ASSERT_TRUE(sandbox.waitConverged(60000));
    auto firstValue = sandbox.read(5, "election", "row-1", "name");
    auto secondValue = sandbox.read(5, "election", "row-2", "name");
    ASSERT_TRUE(firstValue.has_value());
    ASSERT_TRUE(secondValue.has_value());
    EXPECT_EQ(*firstValue, "from-minority");
    EXPECT_EQ(*secondValue, "from-majority");
}

TEST(SandboxElectionTest, IsolatedFollowerPreVoteDoesNotInflateTerm) {
    loic::test::SandboxOptions options;
    options.nodeCount = 3;
    options.seed = 305;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(4000);

    auto first = sandbox_election_support::latestLeader(sandbox);
    ASSERT_NE(first.leader, 0u);
    loic::test::NodeId follower = first.leader == 2 ? 3 : 2;
    loic::test::NodeId partner = 6 - first.leader - follower;
    sandbox.network().partition({ follower }, { first.leader, partner });
    sandbox.runFor(6000);

    auto isolated = sandbox_election_support::latestLeader(sandbox);
    EXPECT_EQ(isolated.leader, first.leader);
    EXPECT_EQ(isolated.term, first.term);

    sandbox.network().heal();
    sandbox.runFor(4000);
    auto healed = sandbox_election_support::latestLeader(sandbox);
    EXPECT_EQ(healed.leader, first.leader);
    EXPECT_EQ(healed.term, first.term);
}

TEST(SandboxElectionTest, LeaderStepsDownAfterQuorumLossWhilePartitioned) {
    loic::test::SandboxOptions options;
    options.nodeCount = 3;
    options.seed = 306;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(4000);

    auto first = sandbox_election_support::latestLeader(sandbox);
    ASSERT_NE(first.leader, 0u);
    std::vector<loic::test::NodeId> others;
    for (loic::test::NodeId node = 1; node <= 3; ++node)
        if (node != first.leader)
            others.push_back(node);
    sandbox.network().partition({ first.leader }, others);
    sandbox.runFor(5000);

    auto steppedDown = "stepped down at term " + std::to_string(first.term) + " (quorum lost)";
    EXPECT_TRUE(sandbox_election_support::anyNodeLog(sandbox, first.leader, steppedDown));
}

TEST(SandboxElectionTest, SingleNodeElectsItself) {
    loic::test::SandboxOptions options;
    options.nodeCount = 1;
    options.seed = 307;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(4000);

    auto leader = sandbox_election_support::latestLeader(sandbox);
    EXPECT_EQ(leader.leader, 1u);
    EXPECT_GE(leader.term, 1u);
    sandbox.upsert(1, "election", "row-1", "name", "solo");
    auto value = sandbox.read(1, "election", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "solo");
}

TEST(SandboxElectionTest, CorruptElectionStateBlocksElection) {
    loic::test::SandboxOptions options;
    options.nodeCount = 1;
    options.seed = 308;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    {
        auto path = sandbox.nodeDir(1) / "election_state";
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output << "corrupted-state\n";
    }
    sandbox.start();
    sandbox.runFor(4000);
    EXPECT_EQ(sandbox_election_support::latestLeader(sandbox).leader, 0u);
    EXPECT_TRUE(sandbox_election_support::anyNodeLog(
        sandbox, 1, "DatabaseSync election state file is corrupt"
    ));
}

TEST(SandboxElectionTest, RestartedNodeKeepsPersistedTerm) {
    loic::test::SandboxOptions options;
    options.nodeCount = 3;
    options.seed = 309;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(4000);

    auto first = sandbox_election_support::latestLeader(sandbox);
    ASSERT_NE(first.leader, 0u);
    loic::test::NodeId partner = first.leader == 1 ? 2 : 1;
    loic::test::NodeId third = 6 - first.leader - partner;
    sandbox.stopNode(third);
    sandbox.stopNode(first.leader);
    sandbox.runFor(1000);
    sandbox.restartNode(first.leader);

    sandbox_election_support::LeaderRecord next;
    bool electedAfterRestart = false;
    for (int attempt = 0; attempt < 30 && !electedAfterRestart; ++attempt) {
        sandbox.runFor(500);
        auto current = sandbox_election_support::latestLeader(sandbox);
        if (current.leader != 0 && current.term > first.term) {
            next = current;
            electedAfterRestart = true;
        }
    }
    ASSERT_TRUE(electedAfterRestart);
    EXPECT_GT(next.term, first.term);
    EXPECT_TRUE(next.leader == first.leader || next.leader == partner);
}
