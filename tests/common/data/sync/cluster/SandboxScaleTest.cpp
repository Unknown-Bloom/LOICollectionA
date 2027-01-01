#include <string>

#include <gtest/gtest.h>

#include "common/data/sync/sandbox/Sandbox.h"

TEST(SandboxScaleTest, FiveNodesConvergeWithinVirtualBudget) {
    loic::test::SandboxOptions options;
    options.nodeCount = 5;
    options.seed = 81;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    ASSERT_TRUE(sandbox.waitConverged(20000));
    for (loic::test::NodeId node = 1; node <= 5; ++node)
        sandbox.upsert(node, "scale", "row-" + std::to_string(node), "name", "value-" + std::to_string(node));
    ASSERT_TRUE(sandbox.waitConverged(60000));
    auto value = sandbox.read(1, "scale", "row-5", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "value-5");
}

TEST(SandboxScaleTest, DISABLED_SlowThirtyNodesConverge) {
    loic::test::SandboxOptions options;
    options.nodeCount = 30;
    options.seed = 82;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    ASSERT_TRUE(sandbox.waitConverged(120000));
    sandbox.upsert(1, "scale", "row-1", "name", "thirty");
    ASSERT_TRUE(sandbox.waitConverged(120000));
    auto value = sandbox.read(30, "scale", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "thirty");
}
