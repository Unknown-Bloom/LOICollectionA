#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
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
        int flushIntervalMs = 50;
        std::int64_t batchBytes = 262144;
        std::size_t maxFrameBytes = 8u << 20;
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
        int playerShards = 64;
        SyncTreeConfig tree;
        SyncElectionConfig election;
        SyncJournalConfig journal;
        SyncTransportConfig transport;

        [[nodiscard]] bool quorum(std::size_t count) const noexcept {
            return count > 0 && count >= (this->nodes.size() / 2 + 1);
        }

        [[nodiscard]] bool hasDataset(std::string_view dataset) const {
            for (auto const& item : this->datasets)
                if (item == dataset)
                    return true;
            return false;
        }

        [[nodiscard]] SyncNodeConfig const* findNode(NodeId id) const noexcept {
            for (auto const& node : this->nodes)
                if (node.id == id)
                    return &node;
            return nullptr;
        }

        LOICOLLECTION_A_NDAPI ll::Expected<void> validate() const;
    };
}
