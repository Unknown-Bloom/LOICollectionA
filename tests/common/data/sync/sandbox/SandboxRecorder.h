#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Sandbox.h"

namespace loic::test {
    class SandboxRecorder {
    public:
        explicit SandboxRecorder(SandboxOptions const& options);

        Sandbox& sandbox();
        Sandbox const& sandbox() const;
        SandboxOptions const& options() const noexcept;

        void start();
        void startNode(NodeId id);
        void stopNode(NodeId id);
        void restartNode(NodeId id);
        void runFor(std::int64_t ms);
        void upsert(
            NodeId id, std::string_view table, std::string_view key,
            std::string_view field, std::string_view value
        );
        void upsertIn(
            NodeId id, std::string_view dataset, std::string_view table,
            std::string_view key, std::string_view field, std::string_view value
        );
        std::optional<std::string> read(
            NodeId id, std::string_view table, std::string_view key, std::string_view field
        );
        std::optional<std::string> readIn(
            NodeId id, std::string_view dataset, std::string_view table,
            std::string_view key, std::string_view field
        );
        bool trimJournal(
            NodeId id, std::string_view dataset,
            LOICollection::data::sync::OriginId origin,
            LOICollection::data::sync::Seq upTo
        );

        void setLatency(std::int64_t latencyMs);
        void setDropRate(double rate);
        void setDuplicateRate(double rate);
        void setReorderRate(double rate);
        void partition(std::vector<NodeId> const& a, std::vector<NodeId> const& b);
        void heal();
        void blackhole(NodeId node, bool enabled = true);
        void halfOpen(NodeId node, bool enabled = true);
        void resetLink(NodeId first, NodeId second);

        [[nodiscard]] std::string replayScript() const;
        [[nodiscard]] std::size_t operationCount() const noexcept;

    private:
        struct Operation {
            enum class Type {
                Start,
                StartNode,
                StopNode,
                RestartNode,
                RunFor,
                Upsert,
                UpsertIn,
                TrimJournal,
                SetLatency,
                SetDropRate,
                SetDuplicateRate,
                SetReorderRate,
                Partition,
                Heal,
                Blackhole,
                HalfOpen,
                ResetLink
            };

            Type type = Type::Start;
            NodeId node = 0;
            NodeId other = 0;
            std::int64_t i64 = 0;
            std::uint64_t u64 = 0;
            double rate = 0.0;
            bool flag = false;
            std::string text1;
            std::string text2;
            std::string text3;
            std::string text4;
            std::vector<NodeId> nodesA;
            std::vector<NodeId> nodesB;
        };

        void record(Operation operation);

        SandboxOptions mOptions;
        std::unique_ptr<Sandbox> mSandbox;
        std::vector<Operation> mOperations;
    };
}
