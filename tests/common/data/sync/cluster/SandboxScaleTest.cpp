#include <cstddef>
#include <cstdint>
#include <string>

#include <gtest/gtest.h>

#include "common/data/sync/sandbox/Sandbox.h"

namespace sandbox_scale_support {
    struct ScaleBudget {
        std::int64_t connectVirtualMs = 0;
        std::int64_t writeVirtualMs = 0;
        std::size_t connectMessages = 0;
        std::size_t writeMessages = 0;
    };

    bool clusterReady(loic::test::Sandbox& sandbox) {
        for (loic::test::NodeId node = 1; node <= sandbox.nodeCount(); ++node) {
            bool connected = false;
            bool leaderKnown = false;
            for (auto const& entry : sandbox.logs().entries(node)) {
                if (entry.message.find("DatabaseSync connected to node ") != std::string::npos)
                    connected = true;
                if (entry.message.find(" became leader at term ") != std::string::npos
                    || entry.message.find(" discovered leader node ") != std::string::npos)
                    leaderKnown = true;
            }
            if (!connected || !leaderKnown)
                return false;
        }
        return true;
    }

    void runMatrixCase(std::size_t nodeCount, std::uint64_t seed, ScaleBudget const& budget) {
        loic::test::SandboxOptions options;
        options.nodeCount = nodeCount;
        options.seed = seed;
        options.strict = true;
        loic::test::Sandbox sandbox(options);

        auto startMs = sandbox.scheduler().nowMs();
        auto baseMessages = sandbox.messageCount();
        sandbox.start();
        bool ready = false;
        for (int attempt = 0; attempt < 1000 && !ready; ++attempt) {
            if (clusterReady(sandbox)) {
                ready = true;
                break;
            }
            sandbox.runFor(25);
        }
        ASSERT_TRUE(ready) << "nodes=" << nodeCount << " connect phase did not converge";
        auto connectedMs = sandbox.scheduler().nowMs();
        auto connectedMessages = sandbox.messageCount();
        EXPECT_LE(connectedMs - startMs, budget.connectVirtualMs);
        EXPECT_LE(connectedMessages - baseMessages, budget.connectMessages);

        for (loic::test::NodeId node = 1; node <= nodeCount; ++node) {
            sandbox.upsert(
                node, "scale", "row-" + std::to_string(node), "name",
                "value-" + std::to_string(node)
            );
        }
        ASSERT_TRUE(sandbox.waitConverged(budget.writeVirtualMs))
            << "nodes=" << nodeCount << " write phase did not converge";
        auto convergedMs = sandbox.scheduler().nowMs();
        auto convergedMessages = sandbox.messageCount();
        EXPECT_LE(convergedMs - connectedMs, budget.writeVirtualMs);
        EXPECT_LE(convergedMessages - connectedMessages, budget.writeMessages);

        auto value = sandbox.read(nodeCount, "scale", "row-1", "name");
        ASSERT_TRUE(value.has_value());
        EXPECT_EQ(*value, "value-1");
        auto last = sandbox.read(1, "scale", "row-" + std::to_string(nodeCount), "name");
        ASSERT_TRUE(last.has_value());
        EXPECT_EQ(*last, "value-" + std::to_string(nodeCount));
    }
}

TEST(SandboxScaleTest, FiveNodesConvergeWithinVirtualBudget) {
    sandbox_scale_support::runMatrixCase(5, 81, { 5000, 1000, 500, 100 });
}

TEST(SandboxScaleTest, TenNodesSlowConvergeWithinBudget) {
    sandbox_scale_support::runMatrixCase(10, 810, { 5000, 1000, 1200, 300 });
}

TEST(SandboxScaleTest, TwentyNodesSlowConvergeWithinBudget) {
    sandbox_scale_support::runMatrixCase(20, 820, { 5000, 1000, 3000, 800 });
}

TEST(SandboxScaleTest, ThirtyNodesSlowConvergeWithinBudget) {
    sandbox_scale_support::runMatrixCase(30, 830, { 5000, 1000, 6000, 1500 });
}
