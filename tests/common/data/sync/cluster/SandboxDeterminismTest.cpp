#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "common/data/sync/sandbox/Sandbox.h"

namespace sandbox_determinism_support {
    struct ReplayResult {
        std::string eventHash;
        std::string stateVector;
    };

    std::string stateVector(loic::test::Sandbox& sandbox) {
        std::string out;
        for (loic::test::NodeId node = 1; node <= sandbox.nodeCount(); ++node) {
            auto metrics = sandbox.runtime(node).metrics();
            std::vector<std::pair<loic::test::NodeId, std::uint64_t>> applied;
            for (auto const& dataset : metrics.datasets) {
                if (dataset.name != "data:test")
                    continue;
                for (auto const& [origin, seq] : dataset.appliedVector)
                    applied.emplace_back(origin, static_cast<std::uint64_t>(seq));
            }
            std::sort(applied.begin(), applied.end());
            out += std::to_string(node) + ":";
            for (auto const& [origin, seq] : applied) {
                out += std::to_string(origin) + "," + std::to_string(seq) + ";";
            }
            auto value = sandbox.read(node, "determinism", "row-1", "name");
            out += value ? *value : std::string("<none>");
            out.push_back('|');
        }
        return out;
    }

    ReplayResult run(std::uint64_t seed, std::int64_t settleMs) {
        loic::test::SandboxOptions options;
        options.nodeCount = 3;
        options.seed = seed;
        options.strict = true;
        loic::test::Sandbox sandbox(options);
        sandbox.start();
        sandbox.runFor(3000);
        sandbox.upsert(1, "determinism", "row-1", "name", "alpha");
        sandbox.upsert(2, "determinism", "row-1", "name", "beta");
        sandbox.runFor(settleMs);
        return ReplayResult{ sandbox.eventLogHash(), stateVector(sandbox) };
    }
}

TEST(SandboxDeterminismTest, SameSeedReplaysEventHashAndStateVector) {
    auto first = sandbox_determinism_support::run(71, 4000);
    auto second = sandbox_determinism_support::run(71, 4000);
    EXPECT_EQ(first.eventHash, second.eventHash);
    EXPECT_EQ(first.stateVector, second.stateVector);
    EXPECT_NE(first.eventHash.find_first_not_of('0'), std::string::npos);
}

TEST(SandboxDeterminismTest, DifferentSeedStillConverges) {
    loic::test::SandboxOptions options;
    options.nodeCount = 3;
    options.seed = 99;
    options.strict = true;
    loic::test::Sandbox sandbox(options);
    sandbox.start();
    sandbox.runFor(3000);
    sandbox.upsert(1, "determinism", "row-1", "name", "alpha");
    sandbox.upsert(3, "determinism", "row-2", "name", "gamma");
    ASSERT_TRUE(sandbox.waitConverged(30000));
    auto value = sandbox.read(2, "determinism", "row-1", "name");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "alpha");
}
