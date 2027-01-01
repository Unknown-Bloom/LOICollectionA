#include <algorithm>
#include <string>

#include "LOICollectionA/data/sync/SyncConfig.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"

namespace LOICollection::data::sync {
    ll::Expected<void> SyncConfig::validate() const {
        if (!this->enabled)
            return {};

        if (this->secret.size() < 32)
            return ll::makeStringError("database sync secret must be at least 32 bytes");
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

        return {};
    }
}
