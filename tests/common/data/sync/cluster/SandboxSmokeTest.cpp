#include <chrono>
#include <string>

#include <gtest/gtest.h>

#include "common/data/sync/sandbox/Sandbox.h"

namespace sandbox_smoke_support {
    std::string runDeterministicScenario(std::uint64_t seed) {
        loic::test::SandboxOptions options;
        options.nodeCount = 2;
        options.seed = seed;
        options.strict = true;
        loic::test::Sandbox sandbox(options);
        sandbox.start();
        sandbox.runFor(2000);
        sandbox.upsert(1, "items", "row-1", "name", "hello");
        sandbox.runFor(2000);
        return sandbox.eventLogHash();
    }
}

TEST(SandboxSmokeTest, TwoNodesConvergeAndPropagate) {
    auto begin = std::chrono::steady_clock::now();
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 7;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(2000);
    EXPECT_TRUE(sandbox.converged());
    sandbox.upsert(1, "items", "row-1", "name", "hello");
    sandbox.runFor(2000);
    auto value = sandbox.read(2, "items", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "hello");
    EXPECT_TRUE(sandbox.converged());
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - begin
    ).count();
    EXPECT_LT(elapsed, 2000);
}

TEST(SandboxSmokeTest, SameSeedReplaysSameEventHash) {
    auto first = sandbox_smoke_support::runDeterministicScenario(11);
    auto second = sandbox_smoke_support::runDeterministicScenario(11);
    EXPECT_EQ(first, second);
}
