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
    };

    struct SyncDiagnosticsConfig {
        int intervalSeconds = 60;
        int alertThrottleSeconds = 300;
        int lagWarnMs = 5000;
    };

    struct SyncTablePolicyConfig {
        std::string dataset;
        std::string table;
        SyncTablePolicy policy = SyncTablePolicy::Lww;
    };

    struct SyncConfig {
        bool enabled = false;
        NodeId nodeId = 1;
        std::string bindAddress = "127.0.0.1";
        std::uint16_t port = 24457;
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

        LOICOLLECTION_A_NDAPI ll::Expected<void> validate() const;
    };
}
