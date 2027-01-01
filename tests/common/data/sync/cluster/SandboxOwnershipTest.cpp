#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "common/data/sync/sandbox/Sandbox.h"

TEST(SandboxOwnershipTest, OfflineOwnerRejectsWritesAndKeepsOwnership) {
    using namespace LOICollection::data::sync;
    loic::test::SandboxOptions options;
    options.nodeCount = 3;
    options.seed = 61;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.read(1, "ownership", "probe", "name");
    for (loic::test::NodeId node = 1; node <= 3; ++node)
        sandbox.runtime(node).setTablePolicy("data:test", "ownership", SyncTablePolicy::KeyOwner);

    auto owner = sandbox.runtime(1).rowOwner("data:test", "ownership", "row-1");
    ASSERT_GE(owner, 1u);
    ASSERT_LE(owner, 3u);
    auto nonOwner = owner == 1 ? 2 : 1;

    sandbox.start();
    sandbox.runFor(2500);
    sandbox.stopNode(owner);

    auto before = sandbox.runtime(nonOwner).metrics().policyRejected;
    EXPECT_THROW(
        sandbox.upsert(nonOwner, "ownership", "row-1", "name", "offline-rejected"),
        std::runtime_error
    );
    EXPECT_GE(sandbox.runtime(nonOwner).metrics().policyRejected, before + 1);

    sandbox.restartNode(owner);
    sandbox.runFor(1500);
    EXPECT_EQ(sandbox.runtime(1).rowOwner("data:test", "ownership", "row-1"), owner);
    sandbox.upsert(owner, "ownership", "row-1", "name", "owner-write");
    ASSERT_TRUE(sandbox.waitConverged(60000));
    for (loic::test::NodeId node = 1; node <= 3; ++node) {
        auto value = sandbox.read(node, "ownership", "row-1", "name");
        ASSERT_TRUE(value.has_value());
        EXPECT_EQ(*value, "owner-write");
    }
}
