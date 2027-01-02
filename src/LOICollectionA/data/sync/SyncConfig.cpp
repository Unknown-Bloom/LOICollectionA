#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>

#include "LOICollectionA/data/sync/SyncConfig.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"

namespace LOICollection::data::sync {
    std::uint16_t SyncConfig::defaultPort(NodeId id) noexcept {
        if (id == 0 || id > 65535u - SyncConfig::basePort + 1u)
            return 0;
        return static_cast<std::uint16_t>(SyncConfig::basePort + (id - 1u));
    }

    SyncConfig SyncConfig::withDefaults() const {
        SyncConfig resolved = *this;
        if (resolved.port == 0)
            resolved.port = SyncConfig::defaultPort(resolved.nodeId);
        for (auto& node : resolved.nodes) {
            if (node.port == 0)
                node.port = SyncConfig::defaultPort(node.id);
        }
        bool hasSelf = false;
        for (auto const& node : resolved.nodes) {
            if (node.id == resolved.nodeId) {
                hasSelf = true;
                break;
            }
        }
        if (!hasSelf && resolved.nodeId != 0) {
            SyncNodeConfig self;
            self.id = resolved.nodeId;
            self.address = resolved.bindAddress == "0.0.0.0" ? "127.0.0.1" : resolved.bindAddress;
            self.port = resolved.port;
            resolved.nodes.push_back(std::move(self));
        }
        return resolved;
    }

    ll::Expected<void> SyncConfig::validate() const {
        if (!this->enabled)
            return {};
        return this->withDefaults().validateResolved();
    }

    ll::Expected<void> SyncConfig::validateResolved() const {

        if (this->secret.size() < 32)
            return ll::makeStringError("database sync secret must be at least 32 bytes");
        std::array<std::size_t, 256> counts{};
        for (unsigned char ch : this->secret)
            ++counts[ch];
        double entropy = 0.0;
        std::size_t distinct = 0;
        double total = static_cast<double>(this->secret.size());
        for (double c : counts) {
            if (c <= 0.0)
                continue;
            ++distinct;
            double p = c / total;
            entropy -= p * (std::log(p) / std::log(2.0));
        }
        if (distinct < 10 || entropy < 3.5)
            return ll::makeStringError(
                "database sync secret entropy is too low; use at least 32 random bytes encoded as hex"
            );
        if (this->nodeId == 0)
            return ll::makeStringError("database sync node id must not be zero");
        if (this->nodes.empty())
            return ll::makeStringError("database sync nodes must not be empty");
        if (!this->findNode(this->nodeId))
            return ll::makeStringError("database sync node id is missing from nodes");

        for (std::size_t i = 0; i < this->nodes.size(); ++i) {
            auto const& node = this->nodes[i];
            if (node.id == 0 || node.address.empty() || node.port == 0)
                return ll::makeStringError("database sync node entry is invalid");
            if (!node.publicKey.empty()) {
                auto decodedKey = SyncCrypto::fromHex32(node.publicKey);
                if (!decodedKey.has_value())
                    return ll::makeStringError("database sync node public key must be 64 hex characters");
            }
            for (std::size_t j = i + 1; j < this->nodes.size(); ++j)
                if (this->nodes[j].id == node.id)
                    return ll::makeStringError("database sync node id is duplicated");
        }

        if (this->handshakeTimeoutMs < 1000 || this->maxConcurrentHandshakes < 1
            || this->handshakeClockSkewMs < 1000 || this->maxHlcSkewMs < 0)
            return ll::makeStringError("database sync handshake security limits are invalid");

        if (this->port == 0 || this->bindAddress.empty())
            return ll::makeStringError("database sync listen address is invalid");
        if (this->tree.maxDepth <= 0 || this->tree.maxChildren <= 0)
            return ll::makeStringError("database sync tree limits are invalid");
        if (this->election.heartbeatMs <= 0 || this->election.leaseTtlMs <= 0
            || this->election.electionTimeoutMinMs <= 0
            || this->election.electionTimeoutMinMs > this->election.electionTimeoutMaxMs)
            return ll::makeStringError("database sync election timings are invalid");
        if (this->journal.retentionHours < 0 || this->journal.maxEntries <= 0
            || this->journal.offlineGraceMinutes < 0)
            return ll::makeStringError("database sync journal limits are invalid");
        if (this->transport.batchBytes < 1024 || this->transport.maxFrameBytes < 4096
            || this->transport.batchWindowMs < 0
            || this->transport.maxBatchLeaves == 0 || this->transport.maxBatchLeaves > 128
            || this->transport.packBytes < 4096
            || static_cast<std::uint64_t>(this->transport.batchBytes) > this->transport.packBytes
            || this->transport.packBytes + 256 > this->transport.maxFrameBytes
            || this->transport.ioThreads < 1 || this->transport.workerThreads < 1
            || this->transport.queueBytes < 4096
            || this->transport.frameDeadlineMs < 100 || this->transport.writeStallMs < 100)
            return ll::makeStringError("database sync transport limits are invalid");
        if (this->spine.fanout < 1 || this->spine.maxHops < 1
            || this->spine.floodDedupEntries < 64)
            return ll::makeStringError("database sync spine limits are invalid");
        if (this->repair.digestIntervalSeconds < 0
            || this->repair.snapshotPageBytes < 1024 || this->repair.snapshotStageBytes < 4096
            || this->repair.snapshotResumeWindowMs < 1000
            || this->repair.maxInboundSnapshots < 1)
            return ll::makeStringError("database sync repair limits are invalid");
        if (this->repair.maxInboundSnapshotBytesPerSecond < 0)
            return ll::makeStringError("database sync repair snapshot rate limit must not be negative");
        if (this->playerFence.mode != "Off" && this->playerFence.mode != "BestEffort"
            && this->playerFence.mode != "Quorum")
            return ll::makeStringError("database sync player fence mode is invalid");
        if (this->playerFence.timeoutMs < 100 || this->playerFence.batchWindowMs < 0)
            return ll::makeStringError("database sync player fence timings are invalid");
        if (this->diagnostics.intervalSeconds <= 0
            || this->diagnostics.alertThrottleSeconds < 0
            || this->diagnostics.lagWarnMs < 0)
            return ll::makeStringError("database sync diagnostics limits are invalid");
        if (this->diagnostics.format != "Text" && this->diagnostics.format != "Json")
            return ll::makeStringError("database sync diagnostics format must be Text or Json");
        for (auto const& item : this->tablePolicies) {
            if (item.dataset.empty() || item.table.empty())
                return ll::makeStringError("database sync table policy target is empty");
            if (static_cast<std::uint8_t>(item.policy) > static_cast<std::uint8_t>(SyncTablePolicy::KeyOwner))
                return ll::makeStringError("database sync table policy is invalid");
        }

        return {};
    }
}
