#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "common/data/sync/sandbox/Sandbox.h"

namespace sandbox_convergence_support {
    std::string valueForNode(loic::test::NodeId node) {
        return "value-" + std::to_string(node);
    }
}

TEST(SandboxConvergenceTest, FiveNodesConcurrentWritesConvergeByLww) {
    loic::test::SandboxOptions options;
    options.nodeCount = 5;
    options.seed = 21;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(3000);

    for (loic::test::NodeId node = 1; node <= 5; ++node)
        sandbox.upsert(node, "lww", "shared-row", "name", sandbox_convergence_support::valueForNode(node));

    ASSERT_TRUE(sandbox.waitConverged(30000));
    auto first = sandbox.read(1, "lww", "shared-row", "name");
    ASSERT_TRUE(first.has_value());
    for (loic::test::NodeId node = 1; node <= 5; ++node) {
        auto value = sandbox.read(node, "lww", "shared-row", "name");
        ASSERT_TRUE(value.has_value());
        EXPECT_EQ(*value, *first);
    }
}

TEST(SandboxConvergenceTest, KeyOwnerRejectsNonOwnerAndAcceptsOwner) {
    using namespace LOICollection::data::sync;
    loic::test::SandboxOptions options;
    options.nodeCount = 3;
    options.seed = 22;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.read(1, "owned", "probe", "name");
    for (loic::test::NodeId node = 1; node <= 3; ++node)
        sandbox.runtime(node).setTablePolicy("data:test", "owned", SyncTablePolicy::KeyOwner);

    auto owner = sandbox.runtime(1).rowOwner("data:test", "owned", "row-1");
    ASSERT_GE(owner, 1u);
    ASSERT_LE(owner, 3u);
    auto nonOwner = owner == 1 ? 2 : 1;

    sandbox.start();
    sandbox.runFor(2500);
    auto before = sandbox.runtime(nonOwner).metrics().policyRejected;
    EXPECT_THROW(
        sandbox.upsert(nonOwner, "owned", "row-1", "name", "rejected"),
        std::runtime_error
    );
    EXPECT_GE(sandbox.runtime(nonOwner).metrics().policyRejected, before + 1);

    sandbox.upsert(owner, "owned", "row-1", "name", "accepted");
    ASSERT_TRUE(sandbox.waitConverged(30000));
    for (loic::test::NodeId node = 1; node <= 3; ++node) {
        auto value = sandbox.read(node, "owned", "row-1", "name");
        ASSERT_TRUE(value.has_value());
        EXPECT_EQ(*value, "accepted");
    }
}
