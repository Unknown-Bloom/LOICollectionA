#include <algorithm>
#include <array>
#include <cmath>
#include <string>

#include "LOICollectionA/data/sync/SyncConfig.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"

namespace LOICollection::data::sync {
    ll::Expected<void> SyncConfig::validate() const {
        if (!this->enabled)
            return {};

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
        if (this->diagnostics.intervalSeconds <= 0
            || this->diagnostics.alertThrottleSeconds < 0
            || this->diagnostics.lagWarnMs < 0)
            return ll::makeStringError("database sync diagnostics limits are invalid");
        for (auto const& item : this->tablePolicies) {
            if (item.dataset.empty() || item.table.empty())
                return ll::makeStringError("database sync table policy target is empty");
            if (static_cast<std::uint8_t>(item.policy) > static_cast<std::uint8_t>(SyncTablePolicy::LocalOnly))
                return ll::makeStringError("database sync table policy is invalid");
        }

        return {};
    }
}
