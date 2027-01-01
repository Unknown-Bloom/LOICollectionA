#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

namespace LOICollection::data::sync {
    struct SyncNodeConfig {
        NodeId id = 0;
        std::string address;
        std::uint16_t port = 0;
        std::string publicKey;
    };

    struct SyncTreeConfig {
        int maxDepth = 3;
        int maxChildren = 8;
    };

    struct SyncElectionConfig {
        int heartbeatMs = 500;
        int electionTimeoutMinMs = 1200;
        int electionTimeoutMaxMs = 2400;
        int leaseTtlMs = 3000;
    };

    struct SyncJournalConfig {
        int retentionHours = 72;
        int maxEntries = 200000;
        int offlineGraceMinutes = 30;
    };

    struct SyncTransportConfig {
        std::int64_t batchBytes = 262144;
        std::size_t maxFrameBytes = 8u << 20;
        int batchWindowMs = 2;
        std::size_t maxBatchLeaves = 128;
        std::size_t packBytes = 1u << 20;
        int ioThreads = 2;
        int workerThreads = 4;
        std::size_t queueBytes = 4u << 20;
        int frameDeadlineMs = 5000;
        int writeStallMs = 5000;
        bool durableWrites = true;
    };

    struct SyncSpineConfig {
        int fanout = 5;
        int maxHops = 12;
        std::size_t floodDedupEntries = 4096;
    };

    struct SyncRepairConfig {
        int digestIntervalSeconds = 300;
        int snapshotPageBytes = 262144;
        std::size_t snapshotStageBytes = 64u << 20;
        int snapshotResumeWindowMs = 600000;
        int maxInboundSnapshots = 2;
        std::int64_t maxInboundSnapshotBytesPerSecond = 0;
        bool installSnapshot = true;
    };

    struct SyncPlayerFenceConfig {
        std::string mode = "Off";
        int timeoutMs = 1500;
        int batchWindowMs = 10;
    };

    struct SyncDiagnosticsConfig {
        int intervalSeconds = 60;
        int alertThrottleSeconds = 300;
        int lagWarnMs = 5000;
        std::string format = "Text";
    };

    struct SyncTablePolicyConfig {
        std::string dataset;
        std::string table;
        SyncTablePolicy policy = SyncTablePolicy::Lww;
    };

    struct SyncConfig {
        static constexpr std::uint16_t basePort = 24457;

        bool enabled = false;
        NodeId nodeId = 1;
        std::string bindAddress = "127.0.0.1";
        std::uint16_t port = 0;
        std::string secret;
        std::string identityFile;
        std::string trustStoreFile;
        bool trustOnFirstUse = true;
        int handshakeTimeoutMs = 8000;
        int maxConcurrentHandshakes = 64;
        int handshakeClockSkewMs = 60000;
        int maxHlcSkewMs = 60000;
        std::vector<SyncNodeConfig> nodes;
        std::vector<std::string> datasets;
        SyncTreeConfig tree;
        SyncElectionConfig election;
        SyncJournalConfig journal;
        SyncTransportConfig transport;
        SyncSpineConfig spine;
        SyncRepairConfig repair;
        SyncPlayerFenceConfig playerFence;
        SyncDiagnosticsConfig diagnostics;
        std::vector<SyncTablePolicyConfig> tablePolicies;

        [[nodiscard]] bool quorum(std::size_t count) const noexcept {
            return count > 0 && count >= (this->nodes.size() / 2 + 1);
        }

        [[nodiscard]] bool hasDataset(std::string_view dataset) const {
            for (auto const& item : this->datasets)
                if (item == dataset)
                    return true;
            return false;
        }

        [[nodiscard]] observer<SyncNodeConfig const> findNode(NodeId id) const noexcept {
            for (auto const& node : this->nodes)
                if (node.id == id)
                    return &node;
            return {};
        }

        [[nodiscard]] static std::uint16_t defaultPort(NodeId id) noexcept;
        [[nodiscard]] LOICOLLECTION_A_NDAPI SyncConfig withDefaults() const;
        LOICOLLECTION_A_NDAPI ll::Expected<void> validate() const;

    private:
        LOICOLLECTION_A_NDAPI ll::Expected<void> validateResolved() const;
    };
}
