#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "common/data/sync/sandbox/SandboxRecorder.h"

namespace sandbox_recorder_support {
    std::uint64_t splitmixNext(std::uint64_t& state) {
        std::uint64_t z = (state += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }

    loic::test::NodeId pickRunningNode(std::uint64_t& state, std::array<bool, 4> const& stopped) {
        for (int attempt = 0; attempt < 8; ++attempt) {
            auto node = static_cast<loic::test::NodeId>(1 + splitmixNext(state) % 3);
            if (!stopped[static_cast<std::size_t>(node)])
                return node;
        }
        return 1;
    }

    void verifyNoFork(
        loic::test::SandboxRecorder& recorder, std::vector<std::string> const& keys
    ) {
        auto& sandbox = recorder.sandbox();
        for (auto const& key : keys) {
            for (char const* field : { "name", "value" }) {
                auto reference = sandbox.read(1, "items", key, field);
                for (loic::test::NodeId node = 2; node <= sandbox.nodeCount(); ++node) {
                    auto observed = sandbox.read(node, "items", key, field);
                    if (observed != reference) {
                        ADD_FAILURE() << "fork detected seed=" << recorder.options().seed
                                      << " node=" << node << " key=" << key
                                      << " field=" << field << "\n" << recorder.replayScript();
                        return;
                    }
                }
            }
        }
    }
}

TEST(SandboxRecorderTest, RecorderProducesReplayableScript) {
    loic::test::SandboxOptions options;
    options.nodeCount = 2;
    options.seed = 401;
    options.strict = true;
    loic::test::SandboxRecorder recorder(options);
    recorder.start();
    recorder.runFor(1500);
    recorder.upsert(1, "items", "row-1", "name", "hello");
    recorder.setLatency(5);
    recorder.setDropRate(0.01);
    recorder.heal();
    recorder.setLatency(0);
    recorder.setDropRate(0);
    ASSERT_TRUE(recorder.sandbox().waitConverged(30000));

    auto script = recorder.replayScript();
    EXPECT_NE(script.find("recorder.start();"), std::string::npos);
    EXPECT_NE(script.find("recorder.runFor(1500);"), std::string::npos);
    EXPECT_NE(script.find("\"row-1\""), std::string::npos);
    EXPECT_NE(script.find("\"hello\""), std::string::npos);
    EXPECT_NE(script.find("recorder.setDropRate("), std::string::npos);
    EXPECT_GE(recorder.operationCount(), 7u);
}

TEST(SandboxRecorderTest, RandomizedWorkloadsConvergeWithoutForkAcrossFiftySeeds) {
    for (std::uint64_t seed = 1; seed <= 50; ++seed) {
        loic::test::SandboxOptions options;
        options.nodeCount = 3;
        options.seed = 5000 + seed;
        options.strict = true;
        loic::test::SandboxRecorder recorder(options);
        recorder.start();
        recorder.runFor(1800);

        std::uint64_t state = seed * 0x9e3779b97f4a7c15ull + 17;
        std::array<bool, 4> stopped{};
        std::vector<std::string> keys;
        int steps = 10 + static_cast<int>(sandbox_recorder_support::splitmixNext(state) % 6);
        bool faultActive = false;
        for (int step = 0; step < steps; ++step) {
            if (faultActive && step >= steps / 2 + 3) {
                recorder.setLatency(0);
                recorder.setDropRate(0);
                recorder.setDuplicateRate(0);
                recorder.setReorderRate(0);
                faultActive = false;
            }
            auto action = sandbox_recorder_support::splitmixNext(state) % 10;
            if (action < 5) {
                auto node = sandbox_recorder_support::pickRunningNode(state, stopped);
                auto key = "row-" + std::to_string(sandbox_recorder_support::splitmixNext(state) % 6);
                auto field = (sandbox_recorder_support::splitmixNext(state) % 2 == 0)
                    ? "name" : "value";
                auto value = "s" + std::to_string(seed) + "-" + std::to_string(step) + "-"
                    + std::to_string(sandbox_recorder_support::splitmixNext(state) % 1000);
                recorder.upsert(node, "items", key, field, value);
                keys.push_back(key);
            } else if (action < 8) {
                recorder.runFor(80 + static_cast<std::int64_t>(
                    sandbox_recorder_support::splitmixNext(state) % 400
                ));
            } else if (action == 8) {
                bool anyStopped = false;
                for (int node = 1; node <= 3; ++node)
                    if (stopped[static_cast<std::size_t>(node)])
                        anyStopped = true;
                if (!anyStopped) {
                    auto node = static_cast<loic::test::NodeId>(
                        1 + sandbox_recorder_support::splitmixNext(state) % 3
                    );
                    recorder.stopNode(node);
                    stopped[static_cast<std::size_t>(node)] = true;
                } else {
                    recorder.runFor(150);
                }
            } else {
                bool restarted = false;
                for (int node = 1; node <= 3 && !restarted; ++node) {
                    if (!stopped[static_cast<std::size_t>(node)])
                        continue;
                    recorder.restartNode(static_cast<loic::test::NodeId>(node));
                    stopped[static_cast<std::size_t>(node)] = false;
                    restarted = true;
                }
                if (!restarted) {
                    auto node = sandbox_recorder_support::pickRunningNode(state, stopped);
                    auto key = "row-" + std::to_string(
                        sandbox_recorder_support::splitmixNext(state) % 6
                    );
                    recorder.upsert(node, "items", key, "value", "extra-" + std::to_string(step));
                    keys.push_back(key);
                }
            }
            if (!faultActive && step == steps / 2
                && sandbox_recorder_support::splitmixNext(state) % 3 == 0) {
                recorder.setLatency(10);
                recorder.setDropRate(0.015);
                recorder.setDuplicateRate(0.02);
                recorder.setReorderRate(0.02);
                faultActive = true;
            }
        }
        for (int node = 1; node <= 3; ++node)
            if (stopped[static_cast<std::size_t>(node)])
                recorder.restartNode(static_cast<loic::test::NodeId>(node));
        if (faultActive) {
            recorder.setLatency(0);
            recorder.setDropRate(0);
            recorder.setDuplicateRate(0);
            recorder.setReorderRate(0);
        }
        recorder.heal();
        recorder.runFor(1500);

        if (!recorder.sandbox().waitConverged(90000)) {
            ADD_FAILURE() << "seed " << seed << " did not converge\n" << recorder.replayScript();
            return;
        }
        sandbox_recorder_support::verifyNoFork(recorder, keys);
        if (::testing::Test::HasFailure())
            return;
    }
}
