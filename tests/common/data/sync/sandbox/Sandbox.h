#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "LOICollectionA/data/sync/SyncConfig.h"
#include "LOICollectionA/data/sync/SyncTypes.h"
#include "SandboxLog.h"
#include "SandboxNetwork.h"
#include "SandboxScheduler.h"

namespace LOICollection::data::sync {
    class SyncRuntime;
}

namespace loic::test {
    using NodeId = LOICollection::data::sync::NodeId;

    struct SandboxOptions {
        std::size_t nodeCount = 3;
        std::uint64_t seed = 1;
        bool strict = true;
        std::vector<std::string> datasets{ "data:test" };
        std::function<void(LOICollection::data::sync::SyncConfig&)> configureNodes;
    };

    class Sandbox {
    public:
        explicit Sandbox(SandboxOptions const& options = {});
        ~Sandbox();

        Sandbox(Sandbox const&) = delete;
        Sandbox& operator=(Sandbox const&) = delete;

        void start();
        void startNode(NodeId id);
        LOICollection::data::sync::SyncRuntime& runtime(NodeId id);
        SandboxNetwork& network();
        SandboxScheduler& scheduler();
        SandboxLog& logs();

        void stopNode(NodeId id);
        void restartNode(NodeId id);
        void runFor(std::int64_t ms);
        bool converged();
        bool waitConverged(std::int64_t maxMs);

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

        std::filesystem::path nodeDir(NodeId id) const;
        std::uint16_t port(NodeId id) const;
        std::size_t messageCount() const noexcept;
        std::string eventLogHash() const;
        [[nodiscard]] std::size_t nodeCount() const noexcept;

    private:
        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
