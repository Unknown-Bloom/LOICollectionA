#include <string>

#include <gtest/gtest.h>

#include "common/data/sync/sandbox/Sandbox.h"

TEST(SandboxFaultTest, PartitionHealsAndConvergesBothSides) {
    loic::test::SandboxOptions options;
    options.nodeCount = 3;
    options.seed = 31;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(2500);

    sandbox.network().partition({ 1 }, { 2, 3 });
    sandbox.upsert(1, "partition", "row-1", "name", "alpha");
    sandbox.upsert(2, "partition", "row-2", "name", "beta");
    sandbox.runFor(2000);
    sandbox.network().heal();

    ASSERT_TRUE(sandbox.waitConverged(60000));
    auto row1 = sandbox.read(3, "partition", "row-1", "name");
    auto row2 = sandbox.read(1, "partition", "row-2", "name");
    ASSERT_TRUE(row1.has_value());
    ASSERT_TRUE(row2.has_value());
    EXPECT_EQ(*row1, "alpha");
    EXPECT_EQ(*row2, "beta");
}

TEST(SandboxFaultTest, LossLatencyReorderDuplicateStillConverge) {
    loic::test::SandboxOptions options;
    options.nodeCount = 3;
    options.seed = 32;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.network().setLatency(20);
    sandbox.network().setDropRate(0.03);
    sandbox.network().setDuplicateRate(0.05);
    sandbox.network().setReorderRate(0.05);

    sandbox.start();
    sandbox.runFor(3000);
    sandbox.upsert(1, "faulty", "row-1", "name", "one");
    sandbox.upsert(2, "faulty", "row-2", "name", "two");

    ASSERT_TRUE(sandbox.waitConverged(120000));
    auto row1 = sandbox.read(3, "faulty", "row-1", "name");
    auto row2 = sandbox.read(3, "faulty", "row-2", "name");
    ASSERT_TRUE(row1.has_value());
    ASSERT_TRUE(row2.has_value());
    EXPECT_EQ(*row1, "one");
    EXPECT_EQ(*row2, "two");
}
