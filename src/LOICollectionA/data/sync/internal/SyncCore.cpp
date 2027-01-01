#include <algorithm>
#include <chrono>
#include <string>
#include <utility>

#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sync/internal/SyncCore.h"

#include "LOICollectionA/data/sync/SyncClock.h"
#include "LOICollectionA/data/sync/SyncRandom.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/SyncSource.h"

namespace LOICollection::data::sync::service_detail {
    SyncCore::SyncCore(SyncConfig const& cfg, SyncRuntime& rt)
        : config(cfg), runtime(rt), io(makeShared<asio::io_context>()),
          floodSeen(cfg.spine.floodDedupEntries) {
        std::vector<NodeId> ids;
        ids.reserve(cfg.nodes.size());
        for (auto const& node : cfg.nodes)
            ids.push_back(node.id);
        if (cfg.nodeId != 0 && std::find(ids.begin(), ids.end(), cfg.nodeId) == ids.end())
            ids.push_back(cfg.nodeId);
        this->topology = SpineTopology(std::move(ids), cfg.spine.fanout, cfg.spine.maxHops);
    }

    ISyncClock& SyncCore::clock() const noexcept {
        return this->runtime.clock();
    }

    ISyncRandom& SyncCore::random() const noexcept {
        return this->runtime.random();
    }

    std::int64_t SyncCore::nowMs() const noexcept {
        return this->runtime.clock().steadyMs();
    }

    void SyncCore::notify() {
        this->runtime.clock().wakeAll();
    }

    void SyncCore::waitDelay(std::int64_t ms) {
        if (ms <= 0)
            return;
        this->runtime.clock().sleepUntil(this->nowMs() + ms);
    }

    bool SyncCore::isAllowedNode(NodeId id) const noexcept {
        return id != 0 && (id == this->config.nodeId || this->config.findNode(id));
    }

    std::optional<std::array<std::uint8_t, 32>> SyncCore::publicKeyFor(NodeId node) const {
        auto nodeCfg = this->config.findNode(node);
        if (!nodeCfg)
            return std::nullopt;
        if (!nodeCfg->publicKey.empty()) {
            auto expected = SyncCrypto::fromHex32(nodeCfg->publicKey);
            if (expected.has_value())
                return expected;
            return std::nullopt;
        }
        return this->trustStore.lookup(node);
    }

    bool SyncCore::wallAhead(std::int64_t wall, std::int64_t nowMs) const noexcept {
        if (this->config.maxHlcSkewMs <= 0)
            return false;
        return wall > nowMs + static_cast<std::int64_t>(this->config.maxHlcSkewMs);
    }

    bool SyncCore::hlcWithinWindow(Hlc const& hlc, std::int64_t nowMs) const noexcept {
        if (this->config.maxHlcSkewMs <= 0)
            return true;
        auto skew = static_cast<std::int64_t>(this->config.maxHlcSkewMs);
        return hlc.wall >= nowMs - skew && !this->wallAhead(hlc.wall, nowMs);
    }

    bool SyncCore::validChangeSetRows(ChangeSet const& changeSet, std::int64_t nowMs) const noexcept {
        for (auto const& row : changeSet.rows) {
            if (row.origin != 0 && row.origin != changeSet.origin)
                return false;
            if (this->wallAhead(row.hlc.wall, nowMs))
                return false;
            if (row.kind == ChangeKind::Upsert) {
                if (!row.versions.empty() && row.versions.size() != row.cells.size())
                    return false;
            } else if (!row.cells.empty() || !row.versions.empty()) {
                return false;
            }
            for (auto const& version : row.versions) {
                if (version.node != changeSet.origin)
                    return false;
                if (this->wallAhead(version.wall, nowMs))
                    return false;
            }
        }
        return true;
    }

    int SyncCore::handshakeClockSkewBudgetMs() const noexcept {
        return this->config.handshakeClockSkewMs >= 1000 ? this->config.handshakeClockSkewMs : 60000;
    }

    bool SyncCore::timestampFresh(std::int64_t timestampMs) const noexcept {
        auto now = this->clock().wallMs();
        auto skew = static_cast<std::int64_t>(this->handshakeClockSkewBudgetMs());
        return timestampMs >= now - skew && timestampMs <= now + skew;
    }

    void SyncCore::warnThrottled(std::string const& key, std::string const& message) {
        auto now = this->nowMs();
        bool emit = false;
        {
            std::lock_guard lock(this->logMutex);
            if (this->logThrottle.size() > kLogThrottleEntries)
                this->logThrottle.clear();
            auto it = this->logThrottle.find(key);
            if (it == this->logThrottle.end() || now - it->second >= kLogThrottleMs) {
                this->logThrottle[key] = now;
                emit = true;
            }
        }
        if (emit)
            this->runtime.logWarn(message);
    }

    std::shared_ptr<ISyncSource> SyncCore::sourceFor(DatasetState const& dataset) {
        std::string_view kind = dataset.kind.empty() ? std::string_view("sqlite") : std::string_view(dataset.kind);
        return SyncSourceRegistry::getInstance().source(kind);
    }
}
