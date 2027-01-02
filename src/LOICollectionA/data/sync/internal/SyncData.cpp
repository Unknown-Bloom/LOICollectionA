#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "LOICollectionA/data/sync/Hlc.h"
#include "LOICollectionA/data/sync/SyncBatch.h"
#include "LOICollectionA/data/sync/SyncCapture.h"
#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncJournal.h"
#include "LOICollectionA/data/sync/SyncRateLimiter.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/SyncSource.h"
#include "LOICollectionA/data/sync/internal/SyncControl.h"
#include "LOICollectionA/data/sync/internal/SyncData.h"

#include "LOICollectionA/data/sync/SyncClock.h"
#include "LOICollectionA/data/sync/internal/SyncFrame.h"
#include "LOICollectionA/data/sync/internal/SyncLink.h"

namespace LOICollection::data::sync::service_detail {
    namespace data_detail {
        constexpr std::size_t kMaxSnapshotPages = 16384;
        constexpr std::size_t kBatchCacheLimit = 512;
        constexpr std::size_t kBatchCachePerKey = 64;

        std::string cacheKey(std::string_view dataset, OriginId origin) {
            return std::string(dataset) + "\x1f" + std::to_string(origin);
        }

        bool sameHash(std::array<std::uint8_t, 32> const& left, std::array<std::uint8_t, 32> const& right) {
            return SyncCrypto::constantTimeEquals(
                std::string_view(reinterpret_cast<char const*>(left.data()), left.size()),
                std::string_view(reinterpret_cast<char const*>(right.data()), right.size())
            );
        }

        std::size_t envelopeApproxBytes(BatchEnvelope const& envelope) {
            std::size_t bytes = 256;
            for (auto const& leaf : envelope.leaves)
                bytes += leaf.payload.size() + 48;
            return bytes;
        }

        std::size_t changeSetApproxBytes(ChangeSet const& changeSet) {
            std::size_t bytes = 64;
            for (auto const& row : changeSet.rows)
                bytes += approximateRowBytes(row);
            return bytes;
        }
    }

    using namespace data_detail;

    struct SyncData::Impl {
        explicit Impl(SyncCore& core);

        void bind(SyncLink& link, SyncControl& control);

        void markDirtyDataset(std::string_view name);
        void markDirtyConnection(NodeId id);
        void onLocalChange(std::string_view dataset, ChangeSet const& changeSet);

        void sendSchemas(std::shared_ptr<Connection> const& conn);
        void sendAllVectors(std::shared_ptr<Connection> const& conn);
        void sendVectors(std::shared_ptr<Connection> const& conn, DatasetState& dataset);
        void sendAck(std::shared_ptr<Connection> const& conn, DatasetState& dataset);

        void handleSchemaList(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleVectors(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleAck(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleChangeBatch(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleRequestRange(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handlePack(std::shared_ptr<Connection> const& conn, std::string const& payload);
        void handleSnapshotManifestRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleSnapshotManifest(std::shared_ptr<Connection> const&, SyncMessage const& message);
        void handleSnapshotPageRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleSnapshotPage(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleDigestSummary(std::shared_ptr<Connection> const& conn, SyncMessage const& message);

        void tick(std::int64_t now);
        void trimJournals(std::int64_t now);
        void pushDigests(std::int64_t now);

    private:
        struct BatchCacheEntry {
            BatchRecord record;
            std::int64_t storedAt = 0;
        };

        struct SnapshotOutbound {
            SnapshotManifestData manifest;
            std::vector<std::string> pages;
            std::int64_t createdAt = 0;
        };

        struct SnapshotInbound {
            SnapshotManifestData manifest;
            std::map<std::uint32_t, std::string> pages;
            std::map<std::uint32_t, std::int64_t> inflight;
            NodeId provider = 0;
            std::int64_t updatedAt = 0;
            std::size_t requested = 0;
            std::size_t bytes = 0;
        };

        std::mutex& stripeFor(std::string_view dataset);
        bool blockedFor(std::shared_ptr<Connection> const& conn, std::string_view dataset);
        void installSnapshotState(SnapshotManifestData const& manifest, std::vector<RowChange> rows);
        void sendPackEnvelopes(
            std::shared_ptr<Connection> const& conn, std::vector<BatchEnvelope> const& envelopes
        );
        void processPack(
            NodeId fromNode, std::string const& payload,
            std::shared_ptr<Connection> const& source = {}
        );
        void retryDeferredPacks(std::int64_t now);
        void tickWorker(std::int64_t now);
        void sealLocalBatches(std::int64_t now);
        void flushOutgoingPacks(bool force);
        void ingestChangeSets(DatasetState& dataset, NodeId ingress, std::vector<ChangeSet> const& changes);
        void cacheBatch(std::string const& dataset, BatchRecord const& record, std::int64_t now);
        void requestMissing(
            std::shared_ptr<Connection> const& conn, DatasetState& dataset,
            std::vector<VectorExtent> const& extents, std::int64_t now
        );
        void requestSnapshotManifest(std::string const& dataset, OriginId origin, std::int64_t now);
        void sendSnapshotManifest(std::shared_ptr<Connection> const& conn, SyncMessage const& request, DatasetState& dataset);
        static SyncMessage manifestMessage(SnapshotManifestData const& manifest);
        static SnapshotManifestData manifestFromMessage(SyncMessage const& message);

        SyncCore& mCore;
        observer<SyncLink> mLink{};
        observer<SyncControl> mControl{};

        std::array<std::mutex, 16> mStripes;
        std::unordered_map<std::string, std::unordered_map<OriginId, std::map<Seq, ChangeSet>>> mPending;

        std::mutex mDirtyMutex;
        std::unordered_set<std::string> mDirtyDatasets;
        std::unordered_set<NodeId> mDirtyConnections;

        std::mutex mStateMutex;
        std::unordered_map<std::string, Seq> mSealedSeq;
        std::unordered_map<std::string, std::int64_t> mDirtySince;
        std::unordered_map<std::string, std::uint64_t> mSnapshotGeneration;
        std::int64_t mLastTrim = 0;
        std::int64_t mLastProbe = 0;
        std::int64_t mLastDigest = 0;
        bool mProbed = false;

        std::mutex mOutgoingMutex;
        std::vector<BatchEnvelope> mOutgoing;
        std::size_t mOutgoingBytes = 0;
        std::int64_t mOutgoingSince = 0;

        std::mutex mCacheMutex;
        std::unordered_map<std::string, std::deque<BatchCacheEntry>> mBatchCache;
        std::size_t mBatchCacheEntries = 0;
        std::unordered_set<std::string> mSeenPackKeys;
        struct DeferredPack {
            NodeId fromNode = 0;
            OriginId origin = 0;
            std::string payload;
            std::int64_t receivedAt = 0;
        };
        std::mutex mDeferredMutex;
        std::vector<DeferredPack> mDeferredPacks;
        std::deque<std::string> mSeenPackOrder;

        std::mutex mSnapshotMutex;
        std::unordered_map<std::string, SnapshotOutbound> mSnapshotOut;
        std::unordered_map<std::string, SnapshotInbound> mSnapshotIn;
        std::unordered_set<std::string> mSnapshotNeedCooldown;
        SyncRateLimiter mSnapshotLimiter;

        std::atomic<bool> mTickBusy{ false };
    };

    SyncData::Impl::Impl(SyncCore& core)
        : mCore(core),
          mSnapshotLimiter(
              core.config.repair.maxInboundSnapshotBytesPerSecond > 0
                  ? static_cast<std::uint64_t>(core.config.repair.maxInboundSnapshotBytesPerSecond)
                  : 0
          ) {}

    void SyncData::Impl::bind(SyncLink& link, SyncControl& control) {
        this->mLink = &link;
        this->mControl = &control;
    }

    std::mutex& SyncData::Impl::stripeFor(std::string_view dataset) {
        return this->mStripes[std::hash<std::string_view>{}(dataset) % this->mStripes.size()];
    }

    bool SyncData::Impl::blockedFor(std::shared_ptr<Connection> const& conn, std::string_view dataset) {
        if (!conn)
            return false;
        std::lock_guard lock(conn->dataMutex);
        return conn->blockedDatasets.contains(std::string(dataset));
    }

    void SyncData::Impl::markDirtyDataset(std::string_view name) {
        std::lock_guard lock(this->mDirtyMutex);
        this->mDirtyDatasets.emplace(name);
    }

    void SyncData::Impl::markDirtyConnection(NodeId id) {
        std::lock_guard lock(this->mDirtyMutex);
        this->mDirtyConnections.insert(id);
    }

    void SyncData::Impl::onLocalChange(std::string_view dataset, ChangeSet const& changeSet) {
        (void)changeSet;
        {
            std::lock_guard lock(this->mStateMutex);
            this->mDirtySince.try_emplace(std::string(dataset), this->mCore.nowMs());
        }
        this->markDirtyDataset(dataset);
    }

    void SyncData::Impl::sendSchemas(std::shared_ptr<Connection> const& conn) {
        SyncMessage message;
        message.nodeId = this->mCore.config.nodeId;
        for (auto dataset : this->mCore.runtime.datasets()) {
            if (!dataset)
                continue;
            for (auto const& [name, schema] : this->mCore.runtime.tableList(dataset->name)) {
                (void)name;
                message.schemas.push_back(schema);
            }
        }
        if (!message.schemas.empty())
            this->mLink->sendMessage(conn, MessageType::SchemaList, message);
    }

    void SyncData::Impl::sendVectors(std::shared_ptr<Connection> const& conn, DatasetState& dataset) {
        if (this->blockedFor(conn, dataset.name))
            return;
        SyncMessage message;
        message.dataset = dataset.name;
        message.nodeId = this->mCore.config.nodeId;
        if (this->mControl)
            this->mControl->stamp(message);

        auto src = this->mCore.sourceFor(dataset);
        if (!src)
            return;

        auto applied = src->listApplied(dataset);
        if (applied.has_value())
            message.applied = std::move(*applied);

        auto extents = src->journalExtents(dataset);
        if (extents.has_value()) {
            message.extents.reserve(extents->size());
            for (auto const& extent : extents.value()) {
                VectorExtent item;
                item.origin = extent.origin;
                item.minSeq = extent.minSeq;
                item.maxSeq = extent.maxSeq;
                item.floorSeq = extent.floorSeq;
                item.hasData = extent.maxSeq != 0 || extent.floorSeq != 0;
                message.extents.push_back(item);
            }
        }

        this->mLink->sendMessage(conn, MessageType::Vectors, std::move(message));
    }

    void SyncData::Impl::sendAllVectors(std::shared_ptr<Connection> const& conn) {
        if (!this->mLink || !conn)
            return;
        for (auto dataset : this->mCore.runtime.datasets())
            if (dataset)
                this->sendVectors(conn, *dataset);
    }

    void SyncData::Impl::sendAck(std::shared_ptr<Connection> const& conn, DatasetState& dataset) {
        if (this->blockedFor(conn, dataset.name))
            return;
        SyncMessage message;
        message.dataset = dataset.name;
        message.nodeId = this->mCore.config.nodeId;
        if (this->mControl)
            this->mControl->stamp(message);
        auto src = this->mCore.sourceFor(dataset);
        if (!src)
            return;
        auto applied = src->listApplied(dataset);
        if (applied.has_value())
            message.applied = std::move(*applied);
        this->mLink->sendMessage(conn, MessageType::Ack, std::move(message));
    }

    void SyncData::Impl::handleSchemaList(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        (void)conn;
        for (auto const& schema : message.schemas) {
            if (schema.dataset.empty() || schema.name.empty())
                continue;
            if (!this->mCore.config.hasDataset(schema.dataset))
                continue;

            auto local = this->mCore.runtime.findTableSchema(schema.dataset, schema.name);
            if (local.has_value()) {
                if (local->fingerprint() != schema.fingerprint()) {
                    {
                        std::lock_guard lock(conn->dataMutex);
                        conn->blockedDatasets.insert(schema.dataset);
                    }
                    this->mCore.runtime.logError(
                        "DatabaseSync schema mismatch for " + schema.dataset + "." + schema.name
                        + " from node " + std::to_string(conn->nodeId) + ", dataset rejected"
                    );
                    return;
                }
                continue;
            }

            auto dataset = this->mCore.runtime.dataset(schema.dataset);
            if (!dataset || !dataset->store || dataset->kind != "sqlite")
                continue;
            auto written = journal::writeSchema(*dataset->store, schema);
            if (!written.has_value())
                this->mCore.runtime.logWarn(
                    "DatabaseSync failed to store remote schema " + schema.dataset + "."
                    + schema.name + ": " + written.error().message()
                );
        }
    }

    void SyncData::Impl::handleVectors(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.dataset.empty() || !this->mCore.config.hasDataset(message.dataset))
            return;
        if (this->blockedFor(conn, message.dataset))
            return;
        auto dataset = this->mCore.runtime.dataset(message.dataset);
        if (!dataset)
            return;
        std::vector<VectorExtent> extentsCopy;
        {
            std::lock_guard lock(conn->dataMutex);
            auto& applied = conn->peerApplied[message.dataset];
            applied.clear();
            for (auto const& [origin, seq] : message.applied)
                if (this->mCore.isAllowedNode(origin))
                    applied[origin] = seq;
            auto& extents = conn->peerExtents[message.dataset];
            extents.clear();
            for (auto const& extent : message.extents)
                if (this->mCore.isAllowedNode(extent.origin))
                    extents.push_back(extent);
            auto& sent = conn->sentMax[message.dataset];
            for (auto const& [origin, seq] : applied) {
                auto it = sent.find(origin);
                if (it != sent.end() && it->second <= seq)
                    sent.erase(it);
            }
            extentsCopy = extents;
        }
        this->requestMissing(conn, *dataset, extentsCopy, this->mCore.nowMs());
    }

    void SyncData::Impl::requestMissing(
        std::shared_ptr<Connection> const& conn, DatasetState& dataset,
        std::vector<VectorExtent> const& extents, std::int64_t now
    ) {
        if (!this->mLink)
            return;
        auto src = this->mCore.sourceFor(dataset);
        if (!src)
            return;
        auto appliedList = src->listApplied(dataset);
        if (!appliedList.has_value())
            return;
        std::unordered_map<OriginId, Seq> ours;
        for (auto const& [origin, seq] : *appliedList)
            ours[origin] = seq;
        for (auto const& extent : extents) {
            auto origin = extent.origin;
            if (origin == 0 || origin == this->mCore.config.nodeId)
                continue;
            if (!extent.hasData)
                continue;
            Seq have = ours.contains(origin) ? ours[origin] : 0;
            if (extent.floorSeq > 0 && have < extent.floorSeq) {
                this->requestSnapshotManifest(dataset.name, origin, now);
                continue;
            }
            Seq minSeq = extent.minSeq == 0 ? 1 : extent.minSeq;
            if (have + 1 < minSeq) {
                this->requestSnapshotManifest(dataset.name, origin, now);
                continue;
            }
            Seq from = std::max(have + 1, minSeq);
            if (extent.maxSeq > have && from <= extent.maxSeq) {
                Seq to = std::min<Seq>(extent.maxSeq, from + kMaxBatchLeaves - 1);
                SyncMessage request;
                request.dataset = dataset.name;
                request.nodeId = this->mCore.config.nodeId;
                request.origin = origin;
                request.fromSeq = from;
                request.toSeq = to;
                if (this->mControl)
                    this->mControl->stamp(request);
                this->mLink->sendMessage(conn, MessageType::RequestRange, request);
            }
        }
    }

    void SyncData::Impl::handleAck(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.dataset.empty() || !this->mCore.config.hasDataset(message.dataset))
            return;
        if (this->blockedFor(conn, message.dataset))
            return;
        {
            std::lock_guard lock(conn->dataMutex);
            auto& applied = conn->peerApplied[message.dataset];
            for (auto const& [origin, seq] : message.applied)
                if (this->mCore.isAllowedNode(origin))
                    applied[origin] = seq;
            auto& sent = conn->sentMax[message.dataset];
            for (auto const& [origin, seq] : applied) {
                auto it = sent.find(origin);
                if (it != sent.end() && it->second <= seq)
                    sent.erase(it);
            }
        }
    }

    void SyncData::Impl::handleChangeBatch(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (this->blockedFor(conn, message.dataset))
            return;
        auto dataset = this->mCore.runtime.dataset(message.dataset);
        if (!dataset)
            return;
        std::vector<ChangeSet> accepted;
        auto nowMs = this->mCore.clock().wallMs();
        for (auto const& changeSet : message.changeSets) {
            if (changeSet.origin == 0 || changeSet.seq == 0
                || changeSet.origin == this->mCore.config.nodeId
                || !this->mCore.config.findNode(changeSet.origin))
                continue;
            auto publicKey = this->mCore.publicKeyFor(changeSet.origin);
            if (!publicKey.has_value())
                continue;
            if (!verifyChangeSetSignature(dataset->name, changeSet, *publicKey)) {
                this->mCore.runtime.recordVerifyFailure();
                continue;
            }
            if (this->mCore.wallAhead(changeSet.hlc.wall, nowMs)
                || !this->mCore.validChangeSetRows(changeSet, nowMs))
                continue;
            accepted.push_back(changeSet);
        }
        if (!accepted.empty())
            this->ingestChangeSets(*dataset, 0, accepted);
    }

    void SyncData::Impl::cacheBatch(std::string const& dataset, BatchRecord const& record, std::int64_t now) {
        std::lock_guard lock(this->mCacheMutex);
        auto& queue = this->mBatchCache[cacheKey(dataset, record.header.origin)];
        for (auto const& entry : queue)
            if (entry.record.header.root == record.header.root)
                return;
        queue.push_back(BatchCacheEntry{ record, now });
        this->mBatchCacheEntries += 1;
        while (queue.size() > kBatchCachePerKey) {
            queue.pop_front();
            if (this->mBatchCacheEntries > 0)
                this->mBatchCacheEntries -= 1;
        }
        while (this->mBatchCacheEntries > kBatchCacheLimit) {
            bool removed = false;
            for (auto it = this->mBatchCache.begin(); it != this->mBatchCache.end();) {
                if (it->second.empty()) {
                    it = this->mBatchCache.erase(it);
                    continue;
                }
                it->second.pop_front();
                this->mBatchCacheEntries -= 1;
                removed = true;
                break;
            }
            if (!removed)
                break;
        }
    }

    void SyncData::Impl::ingestChangeSets(
        DatasetState& dataset, NodeId ingress, std::vector<ChangeSet> const& changes
    ) {
        auto src = this->mCore.sourceFor(dataset);
        if (!src)
            return;
        struct Gap {
            OriginId origin = 0;
            Seq from = 0;
            Seq to = 0;
        };
        std::vector<Gap> gaps;
        {
            std::lock_guard lock(this->stripeFor(dataset.name));
            std::map<OriginId, std::vector<ChangeSet const*>> byOrigin;
            for (auto const& changeSet : changes)
                if (changeSet.origin != 0 && changeSet.seq != 0
                    && changeSet.origin != this->mCore.config.nodeId)
                    byOrigin[changeSet.origin].push_back(&changeSet);
            for (auto& [origin, list] : byOrigin) {
                auto appliedValue = src->readApplied(dataset, origin);
                if (!appliedValue.has_value())
                    continue;
                Seq applied = appliedValue.value();
                auto& pending = this->mPending[dataset.name][origin];
                std::vector<ChangeSet> ready;
                Seq highest = applied;
                for (auto const* changeSet : list) {
                    highest = std::max(highest, changeSet->seq);
                    if (changeSet->seq <= applied)
                        continue;
                    if (changeSet->seq == applied + 1) {
                        ready.push_back(*changeSet);
                        applied = changeSet->seq;
                    } else {
                        pending.insert_or_assign(changeSet->seq, *changeSet);
                    }
                }
                while (true) {
                    auto next = pending.find(applied + 1);
                    if (next == pending.end())
                        break;
                    ready.push_back(std::move(next->second));
                    pending.erase(next);
                    applied = ready.back().seq;
                }
                while (pending.size() > kMaxPendingPerOrigin)
                    pending.erase(std::prev(pending.end()));
                if (!ready.empty()) {
                    auto appliedResult = src->applyBatchMany(dataset, ready, true, true);
                    if (!appliedResult.has_value()) {
                        this->mCore.warnThrottled(
                            "apply:" + dataset.name + ":" + std::to_string(origin),
                            "DatabaseSync apply batch failed for " + dataset.name + " origin "
                            + std::to_string(origin) + ": " + appliedResult.error().message()
                        );
                        continue;
                    }
                    if (!pending.contains(applied + 1) && applied < highest)
                        gaps.push_back(Gap{ origin, applied + 1, std::min<Seq>(highest, applied + kMaxBatchLeaves) });
                } else if (pending.contains(applied + 1)) {
                    continue;
                } else if (applied < highest) {
                    gaps.push_back(Gap{ origin, applied + 1, std::min<Seq>(highest, applied + kMaxBatchLeaves) });
                }
                if (pending.empty())
                    this->mPending[dataset.name].erase(origin);
            }
        }
        if (!this->mLink)
            return;
        for (auto const& gap : gaps) {
            SyncMessage request;
            request.dataset = dataset.name;
            request.nodeId = this->mCore.config.nodeId;
            request.origin = gap.origin;
            request.fromSeq = gap.from;
            request.toSeq = gap.to;
            if (this->mControl)
                this->mControl->stamp(request);
            if (ingress != 0) {
                if (auto conn = this->mLink->connectionFor(ingress))
                    this->mLink->sendMessage(conn, MessageType::RequestRange, request);
            } else {
                this->mLink->sendRouted(gap.origin, MessageType::RequestRange, request);
            }
        }
    }

    void SyncData::Impl::sendPackEnvelopes(
        std::shared_ptr<Connection> const& conn, std::vector<BatchEnvelope> const& envelopes
    ) {
        if (!conn || envelopes.empty())
            return;
        auto budget = std::max<std::size_t>(4096, this->mCore.config.transport.packBytes);
        std::vector<BatchEnvelope> chunk;
        auto flush = [&]() -> void {
            if (chunk.empty())
                return;
            auto encoded = encodePack(chunk);
            if (!encoded.has_value()) {
                this->mCore.warnThrottled(
                    "range-pack:encode",
                    "DatabaseSync range pack encode failed: " + encoded.error().message()
                );
            } else {
                this->mLink->sendPackTo(conn, *encoded);
            }
            chunk.clear();
        };
        for (auto const& envelope : envelopes) {
            if (chunk.size() >= kMaxPackEnvelopes)
                flush();
            chunk.push_back(envelope);
            auto encoded = encodePack(chunk);
            if (encoded.has_value() && encoded->size() <= budget)
                continue;
            chunk.pop_back();
            if (!chunk.empty()) {
                flush();
                chunk.push_back(envelope);
                auto single = encodePack(chunk);
                if (!single.has_value() || single->size() > budget) {
                    this->mCore.warnThrottled(
                        "range-pack:oversized",
                        "DatabaseSync dropped oversized range envelope for node "
                        + std::to_string(conn->nodeId)
                    );
                    chunk.clear();
                }
                continue;
            }
            this->mCore.warnThrottled(
                "range-pack:oversized",
                "DatabaseSync dropped oversized range envelope for node " + std::to_string(conn->nodeId)
            );
            chunk.clear();
        }
        flush();
    }

    void SyncData::Impl::handleRequestRange(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.dataset.empty() || message.origin == 0)
            return;
        auto dataset = this->mCore.runtime.dataset(message.dataset);
        if (!dataset)
            return;
        if (this->blockedFor(conn, message.dataset))
            return;
        if (!this->mCore.config.findNode(message.origin)
            && message.origin != this->mCore.config.nodeId)
            return;
        Seq from = message.fromSeq;
        Seq to = message.toSeq >= from ? message.toSeq : from;
        if (to - from > kMaxBatchLeaves * 8)
            to = from + kMaxBatchLeaves * 8;
        auto src = this->mCore.sourceFor(*dataset);
        if (!src)
            return;
        std::vector<BatchEnvelope> envelopes;

        if (message.origin == this->mCore.config.nodeId) {
            auto changes = src->readJournal(*dataset, message.origin, from, to, kMaxBatchLeaves);
            if (!changes.has_value() || changes->empty())
                return;
            auto envelope = buildFullEnvelope(
                dataset->name, message.origin, *changes, this->mCore.identity
            );
            if (!envelope.has_value())
                return;
            envelopes.push_back(std::move(*envelope));
        } else {
            std::vector<BatchRecord> records;
            {
                std::lock_guard lock(this->mCacheMutex);
                auto it = this->mBatchCache.find(cacheKey(dataset->name, message.origin));
                if (it != this->mBatchCache.end()) {
                    for (auto const& entry : it->second) {
                        if (entry.record.header.lastSeq < from || entry.record.header.firstSeq > to)
                            continue;
                        if (entry.record.leafHashes.size() != entry.record.header.leafCount)
                            continue;
                        records.push_back(entry.record);
                    }
                }
            }
            std::sort(records.begin(), records.end(), [](BatchRecord const& a, BatchRecord const& b) {
                return a.header.firstSeq < b.header.firstSeq;
            });
            for (auto const& record : records) {
                Seq batchFrom = std::max(from, record.header.firstSeq);
                Seq batchTo = std::min(to, record.header.lastSeq);
                auto changes = src->readJournal(
                    *dataset, message.origin, record.header.firstSeq, record.header.lastSeq,
                    record.header.leafCount
                );
                if (!changes.has_value() || changes->size() != record.header.leafCount)
                    continue;
                auto envelope = makePartialEnvelope(record, *changes, batchFrom, batchTo);
                if (!envelope.has_value())
                    continue;
                envelopes.push_back(std::move(*envelope));
            }
            if (envelopes.empty()) {
                this->sendVectors(conn, *dataset);
                return;
            }
        }
        this->sendPackEnvelopes(conn, envelopes);
    }

    void SyncData::Impl::handlePack(std::shared_ptr<Connection> const& conn, std::string const& payload) {
        if (!conn)
            return;
        this->processPack(conn->nodeId, payload, conn);
    }

    void SyncData::Impl::processPack(
        NodeId fromNode, std::string const& payload, std::shared_ptr<Connection> const& source
    ) {
        std::unordered_set<std::string> blocked;
        if (source) {
            std::lock_guard lock(source->dataMutex);
            blocked = source->blockedDatasets;
        }
        auto decoded = decodePack(payload);
        if (!decoded.has_value()) {
            this->mCore.warnThrottled(
                "pack-decode:" + std::to_string(fromNode),
                "DatabaseSync rejected undecodable pack from node " + std::to_string(fromNode)
                + ": " + decoded.error().message()
            );
            return;
        }
        auto nowMs = this->mCore.clock().wallMs();
        auto nowSteady = this->mCore.nowMs();
        bool anyAccepted = false;
        struct Accepted {
            DatasetState* dataset = nullptr;
            std::vector<ChangeSet> changes;
        };
        auto packKey = [](BatchHeader const& header) {
            std::string key = header.dataset;
            key.push_back(':');
            key += std::to_string(header.origin);
            key.push_back(':');
            key += std::to_string(header.firstSeq);
            key.push_back(':');
            key += std::to_string(header.lastSeq);
            key.push_back(':');
            for (std::size_t i = 0; i < 16 && i < header.root.size(); ++i) {
                static constexpr char kHex[] = "0123456789abcdef";
                key.push_back(kHex[header.root[i] >> 4]);
                key.push_back(kHex[header.root[i] & 0x0f]);
            }
            return key;
        };
        std::vector<Accepted> accepted;
        std::vector<BatchEnvelope> forwardable;
        for (auto const& envelope : *decoded) {
            auto const& header = envelope.header;
            if (blocked.contains(header.dataset))
                continue;
            auto key = packKey(header);
            {
                std::lock_guard lock(this->mCacheMutex);
                if (this->mSeenPackKeys.contains(key))
                    continue;
            }
            if (!this->mCore.config.hasDataset(header.dataset))
                continue;
            auto dataset = this->mCore.runtime.dataset(header.dataset);
            if (!dataset)
                continue;
            if (header.origin == 0 || header.origin == this->mCore.config.nodeId
                || !this->mCore.config.findNode(header.origin)) {
                this->mCore.runtime.recordVerifyFailure();
                continue;
            }
            auto publicKey = this->mCore.publicKeyFor(header.origin);
            if (!publicKey.has_value()) {
                auto encoded = encodePack(std::vector<BatchEnvelope>{ envelope });
                if (encoded.has_value()) {
                    std::lock_guard lock(this->mDeferredMutex);
                    if (this->mDeferredPacks.size() >= 64)
                        this->mDeferredPacks.erase(this->mDeferredPacks.begin());
                    this->mDeferredPacks.push_back(DeferredPack{
                        fromNode, header.origin, std::move(*encoded), nowSteady
                    });
                }
                continue;
            }
            std::vector<ChangeSet> changes;
            BatchRecord verifiedRecord;
            auto verified = verifyBatchEnvelope(
                envelope, header.dataset, *publicKey, this->mCore.config.transport.packBytes,
                &changes, &verifiedRecord
            );
            if (!verified.has_value() || !verified.value()) {
                this->mCore.runtime.recordVerifyFailure();
                this->mCore.warnThrottled(
                    "pack-verify:" + std::to_string(fromNode) + ":" + std::to_string(header.origin),
                    "DatabaseSync rejected batch from node " + std::to_string(fromNode)
                    + " claiming origin " + std::to_string(header.origin)
                );
                continue;
            }
            bool valid = true;
            for (auto const& changeSet : changes) {
                if (this->mCore.wallAhead(changeSet.hlc.wall, nowMs)
                    || !this->mCore.validChangeSetRows(changeSet, nowMs)) {
                    valid = false;
                    break;
                }
                if (!changeSet.rows.empty()) {
                    auto lag = nowMs > changeSet.hlc.wall ? nowMs - changeSet.hlc.wall : 0;
                    this->mCore.runtime.recordApplyLagMs(lag);
                }
            }
            if (!valid) {
                this->mCore.runtime.recordVerifyFailure();
                this->mCore.warnThrottled(
                    "pack-content:" + std::to_string(fromNode) + ":" + std::to_string(header.origin),
                    "DatabaseSync rejected batch content from node " + std::to_string(fromNode)
                );
                continue;
            }
            if (!envelope.partial && changes.size() == header.leafCount)
                this->cacheBatch(header.dataset, verifiedRecord, nowSteady);
            anyAccepted = true;
            {
                std::lock_guard lock(this->mCacheMutex);
                if (this->mSeenPackKeys.insert(key).second) {
                    this->mSeenPackOrder.push_back(key);
                    while (this->mSeenPackOrder.size() > 1024) {
                        this->mSeenPackKeys.erase(this->mSeenPackOrder.front());
                        this->mSeenPackOrder.pop_front();
                    }
                }
            }
            forwardable.push_back(envelope);
            accepted.push_back(Accepted{ dataset, std::move(changes) });
        }
        if (!anyAccepted)
            return;
        auto filteredPack = encodePack(forwardable);
        if (filteredPack.has_value())
            this->mLink->forwardPack(*filteredPack, fromNode);
        std::vector<Accepted> merged;
        merged.reserve(accepted.size());
        for (auto& item : accepted) {
            auto existing = std::find_if(
                merged.begin(), merged.end(),
                [&](Accepted const& candidate) -> bool { return candidate.dataset == item.dataset; }
            );
            if (existing == merged.end()) {
                merged.push_back(std::move(item));
                continue;
            }
            existing->changes.reserve(existing->changes.size() + item.changes.size());
            for (auto& changeSet : item.changes)
                existing->changes.push_back(std::move(changeSet));
        }
        for (auto& item : merged)
            this->ingestChangeSets(*item.dataset, fromNode, item.changes);
    }

    void SyncData::Impl::retryDeferredPacks(std::int64_t now) {
        std::vector<DeferredPack> ready;
        {
            std::lock_guard lock(this->mDeferredMutex);
            for (auto it = this->mDeferredPacks.begin(); it != this->mDeferredPacks.end();) {
                if (this->mCore.publicKeyFor(it->origin).has_value()) {
                    ready.push_back(std::move(*it));
                    it = this->mDeferredPacks.erase(it);
                } else if (now - it->receivedAt > 10000) {
                    this->mCore.warnThrottled(
                        "pack-key:" + std::to_string(it->origin),
                        "DatabaseSync dropped pack without pinned key for origin "
                        + std::to_string(it->origin)
                    );
                    it = this->mDeferredPacks.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto const& item : ready)
            this->processPack(item.fromNode, item.payload);
    }

    void SyncData::Impl::handleDigestSummary(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.dataset.empty() || message.digests.empty() || !conn)
            return;
        if (this->blockedFor(conn, message.dataset))
            return;
        auto dataset = this->mCore.runtime.dataset(message.dataset);
        if (!dataset)
            return;
        auto src = this->mCore.sourceFor(*dataset);
        if (!src)
            return;
        auto now = this->mCore.nowMs();
        for (auto const& remote : message.digests) {
            if (remote.origin == 0 || !this->mCore.isAllowedNode(remote.origin))
                continue;
            auto local = src->originDigest(*dataset, remote.origin);
            if (!local.has_value())
                continue;
            if (local->count == remote.count && local->root == remote.root)
                continue;
            this->mCore.runtime.recordDigestMismatch();
            this->mCore.warnThrottled(
                "digest:" + dataset->name + ":" + std::to_string(remote.origin),
                "DatabaseSync digest mismatch on " + dataset->name + " origin "
                + std::to_string(remote.origin) + " with node " + std::to_string(conn->nodeId)
            );
            auto applied = src->readApplied(*dataset, remote.origin);
            Seq localSeq = applied.has_value() ? applied.value() : 0;
            if (localSeq < remote.seq && this->mLink) {
                SyncMessage request;
                request.dataset = dataset->name;
                request.nodeId = this->mCore.config.nodeId;
                request.origin = remote.origin;
                request.fromSeq = localSeq + 1;
                request.toSeq = std::min<Seq>(remote.seq, localSeq + kMaxBatchLeaves);
                if (this->mControl)
                    this->mControl->stamp(request);
                this->mLink->sendRouted(remote.origin, MessageType::RequestRange, request);
            } else {
                this->requestSnapshotManifest(dataset->name, remote.origin, now);
            }
        }
    }

    void SyncData::Impl::pushDigests(std::int64_t now) {
        if (!this->mLink)
            return;
        auto self = this->mCore.config.nodeId;
        for (auto dataset : this->mCore.runtime.datasets()) {
            if (!dataset)
                continue;
            auto src = this->mCore.sourceFor(*dataset);
            if (!src)
                continue;
            auto applied = src->listApplied(*dataset);
            if (!applied.has_value() || applied->empty())
                continue;
            SyncMessage message;
            message.dataset = dataset->name;
            message.nodeId = self;
            for (auto const& [origin, seq] : applied.value()) {
                (void)seq;
                auto digest = src->originDigest(*dataset, origin);
                if (digest.has_value())
                    message.digests.push_back(*digest);
            }
            if (message.digests.empty())
                continue;
            if (this->mControl)
                this->mControl->stamp(message);
            for (auto const& conn : this->mLink->connectionSnapshot()) {
                if (!conn || !conn->alive.load() || !conn->ready.load())
                    continue;
                this->mLink->sendMessage(conn, MessageType::DigestSummary, message);
            }
        }
        (void)now;
    }

    void SyncData::Impl::tick(std::int64_t now) {
        if (!this->mCore.running.load() || this->mCore.stopping.load())
            return;
        if (!this->mCore.executor)
            return;
        if (this->mTickBusy.exchange(true))
            return;
        this->mCore.postWorker([this, now]() -> void {
            if (!this->mCore.stopping.load()) {
                try {
                    this->tickWorker(now);
                } catch (...) {
                }
            }
            this->mTickBusy.store(false);
        });
    }

    void SyncData::Impl::tickWorker(std::int64_t now) {
        if (!this->mProbed) {
            this->mProbed = true;
            this->mLastProbe = now;
            this->mLastDigest = now;
            for (auto dataset : this->mCore.runtime.datasets()) {
                if (!dataset)
                    continue;
                {
                    std::lock_guard lock(this->mStateMutex);
                    this->mDirtySince.try_emplace(dataset->name, now);
                }
                this->markDirtyDataset(dataset->name);
            }
        }
        this->sealLocalBatches(now);
        this->flushOutgoingPacks(false);
        this->retryDeferredPacks(now);

        for (auto const& conn : this->mLink->connectionSnapshot()) {
            if (!conn || !conn->alive.load() || !conn->ready.load())
                continue;
            for (auto dataset : this->mCore.runtime.datasets()) {
                if (!dataset)
                    continue;
                bool due = false;
                {
                    std::lock_guard lock(conn->dataMutex);
                    auto& last = conn->lastVectorSent[dataset->name];
                    if (now - last >= kVectorIntervalMs) {
                        last = now;
                        due = true;
                    }
                }
                if (due)
                    this->sendVectors(conn, *dataset);
            }
        }

        std::vector<SnapshotManifestData> emptySnapshots;
        {
            constexpr std::int64_t kPageRetryMs = 5000;
            std::lock_guard lock(this->mSnapshotMutex);
            auto resumeWindow = static_cast<std::int64_t>(this->mCore.config.repair.snapshotResumeWindowMs);
            for (auto it = this->mSnapshotIn.begin(); it != this->mSnapshotIn.end();) {
                auto& inbound = it->second;
                if (inbound.manifest.pageCount == 0) {
                    emptySnapshots.push_back(inbound.manifest);
                    it = this->mSnapshotIn.erase(it);
                    continue;
                }
                if (now - inbound.updatedAt > resumeWindow) {
                    this->mCore.runtime.logWarn(
                        "DatabaseSync snapshot staging expired for " + inbound.manifest.dataset
                        + " origin " + std::to_string(inbound.manifest.origin)
                    );
                    it = this->mSnapshotIn.erase(it);
                    continue;
                }
                if (inbound.pages.size() >= inbound.manifest.pageCount) {
                    ++it;
                    continue;
                }
                for (auto inflight = inbound.inflight.begin(); inflight != inbound.inflight.end();) {
                    if (now - inflight->second >= kPageRetryMs)
                        inflight = inbound.inflight.erase(inflight);
                    else
                        ++inflight;
                }
                if (inbound.inflight.size() < 2 && this->mLink) {
                    auto pageCount = inbound.manifest.pageCount;
                    std::uint64_t pageBytes = (inbound.manifest.totalBytes + pageCount - 1) / pageCount;
                    if (pageBytes == 0)
                        pageBytes = 1;
                    bool throttled = false;
                    while (inbound.inflight.size() < 2) {
                        std::uint32_t nextPage = 0;
                        bool retry = false;
                        for (std::uint32_t page = 0; page < inbound.requested; ++page) {
                            if (inbound.pages.contains(page) || inbound.inflight.contains(page))
                                continue;
                            nextPage = page;
                            retry = true;
                            break;
                        }
                        if (!retry) {
                            if (inbound.requested >= pageCount)
                                break;
                            nextPage = static_cast<std::uint32_t>(inbound.requested);
                        }
                        if (!this->mSnapshotLimiter.tryAcquire(pageBytes, now)) {
                            throttled = true;
                            break;
                        }
                        SyncMessage request;
                        request.dataset = inbound.manifest.dataset;
                        request.origin = inbound.manifest.origin;
                        request.nodeId = this->mCore.config.nodeId;
                        request.valueA = inbound.manifest.generation;
                        request.valueB = nextPage;
                        if (this->mControl)
                            this->mControl->stamp(request);
                        this->mLink->sendRouted(
                            inbound.provider, MessageType::SnapshotPageRequest, request
                        );
                        inbound.inflight[nextPage] = now;
                        if (!retry)
                            inbound.requested += 1;
                    }
                    if (throttled)
                        this->mCore.runtime.recordRepairThrottled();
                }
                ++it;
            }
        }
        for (auto const& manifest : emptySnapshots)
            if (this->mCore.config.repair.installSnapshot)
                this->installSnapshotState(manifest, {});

        if (now - this->mLastTrim >= kTrimIntervalMs) {
            this->mLastTrim = now;
            this->trimJournals(now);
        }
        if (now - this->mLastProbe >= 30000) {
            this->mLastProbe = now;
            if (this->mControl)
                this->mControl->logClusterProbe();
        }
        auto digestInterval = static_cast<std::int64_t>(
            this->mCore.config.repair.digestIntervalSeconds
        ) * 1000;
        if (digestInterval > 0 && now - this->mLastDigest >= digestInterval) {
            this->mLastDigest = now;
            this->pushDigests(now);
        }
    }

    void SyncData::Impl::sealLocalBatches(std::int64_t now) {
        std::vector<std::string> dirty;
        {
            std::lock_guard lock(this->mDirtyMutex);
            dirty.assign(this->mDirtyDatasets.begin(), this->mDirtyDatasets.end());
            this->mDirtyDatasets.clear();
        }
        if (dirty.empty())
            return;
        auto self = this->mCore.config.nodeId;
        auto maxLeaves = std::max<std::size_t>(1, this->mCore.config.transport.maxBatchLeaves);
        auto byteBudget = this->mCore.config.transport.batchBytes > 0
            ? static_cast<std::size_t>(this->mCore.config.transport.batchBytes)
            : std::numeric_limits<std::size_t>::max();
        auto windowMs = static_cast<std::int64_t>(std::max(0, this->mCore.config.transport.batchWindowMs));
        std::vector<std::string> keep;
        for (auto const& name : dirty) {
            auto dataset = this->mCore.runtime.dataset(name);
            if (!dataset)
                continue;
            auto src = this->mCore.sourceFor(*dataset);
            if (!src)
                continue;
            std::int64_t dirtySince = now;
            {
                std::lock_guard lock(this->mStateMutex);
                auto it = this->mDirtySince.find(name);
                if (it != this->mDirtySince.end())
                    dirtySince = it->second;
            }
            auto extent = src->journalExtentFor(*dataset, self);
            if (!extent.has_value())
                continue;
            if (!extent->has_value() || extent->value().maxSeq == 0) {
                std::lock_guard lock(this->mStateMutex);
                this->mDirtySince.erase(name);
                continue;
            }
            Seq minSeq = extent->value().minSeq;
            Seq floorSeq = extent->value().floorSeq;
            Seq maxSeq = extent->value().maxSeq;
            Seq sealed = 0;
            {
                std::lock_guard lock(this->mStateMutex);
                auto it = this->mSealedSeq.find(name);
                if (it != this->mSealedSeq.end())
                    sealed = it->second;
            }
            Seq base = std::max(sealed, std::max(floorSeq, minSeq == 0 ? Seq{ 0 } : minSeq - 1));
            if (base >= maxSeq) {
                std::lock_guard lock(this->mStateMutex);
                this->mSealedSeq[name] = base;
                this->mDirtySince.erase(name);
                continue;
            }
            bool full = maxSeq - base >= maxLeaves;
            if (!full && now - dirtySince < windowMs) {
                keep.push_back(name);
                continue;
            }
            Seq from = base + 1;
            int produced = 0;
            while (from <= maxSeq && produced < 8) {
                Seq to = std::min<Seq>(maxSeq, from + maxLeaves - 1);
                auto read = src->readJournal(*dataset, self, from, to, maxLeaves);
                if (!read.has_value() || read->empty())
                    break;
                std::vector<ChangeSet> batch;
                std::size_t bytes = 0;
                for (auto& changeSet : *read) {
                    if (changeSet.origin != self)
                        continue;
                    auto size = changeSetApproxBytes(changeSet);
                    if (!batch.empty() && bytes + size > byteBudget)
                        break;
                    bytes += size;
                    batch.push_back(std::move(changeSet));
                }
                if (batch.empty())
                    break;
                BatchRecord record;
                auto envelope = buildFullEnvelope(
                    dataset->name, self, batch, this->mCore.identity, &record
                );
                if (!envelope.has_value()) {
                    this->mCore.warnThrottled(
                        "seal-build:" + dataset->name,
                        "DatabaseSync batch build failed for " + dataset->name + ": " + envelope.error().message()
                    );
                    break;
                }
                this->cacheBatch(dataset->name, record, now);
                sealed = batch.back().seq;
                from = sealed + 1;
                produced += 1;
                {
                    std::lock_guard lock(this->mOutgoingMutex);
                    if (this->mOutgoing.empty())
                        this->mOutgoingSince = now;
                    this->mOutgoingBytes += envelopeApproxBytes(*envelope);
                    this->mOutgoing.push_back(std::move(*envelope));
                }
                {
                    std::lock_guard lock(this->mStateMutex);
                    this->mSealedSeq[name] = sealed;
                }
            }
            if (from <= maxSeq) {
                keep.push_back(name);
            } else {
                std::lock_guard lock(this->mStateMutex);
                this->mDirtySince.erase(name);
            }
        }
        if (!keep.empty()) {
            std::lock_guard lock(this->mDirtyMutex);
            for (auto const& name : keep)
                this->mDirtyDatasets.insert(name);
        }
    }

    void SyncData::Impl::flushOutgoingPacks(bool force) {
        std::vector<BatchEnvelope> envelopes;
        {
            std::lock_guard lock(this->mOutgoingMutex);
            if (this->mOutgoing.empty())
                return;
            auto packBytes = this->mCore.config.transport.packBytes;
            auto windowMs = static_cast<std::int64_t>(std::max(0, this->mCore.config.transport.batchWindowMs));
            auto elapsed = this->mCore.nowMs() - this->mOutgoingSince;
            if (!force && this->mOutgoingBytes < packBytes && elapsed < windowMs)
                return;
            envelopes.swap(this->mOutgoing);
            this->mOutgoingBytes = 0;
        }
        auto packBytes = std::max<std::size_t>(4096, this->mCore.config.transport.packBytes);
        std::vector<BatchEnvelope> chunk;
        auto flushChunk = [&]() -> void {
            if (chunk.empty() || !this->mLink)
                return;
            auto encoded = encodePack(chunk);
            if (!encoded.has_value()) {
                this->mCore.warnThrottled(
                    "pack-encode:local",
                    "DatabaseSync pack encode failed: " + encoded.error().message()
                );
            } else {
                this->mLink->broadcastPack(*encoded);
            }
            chunk.clear();
        };
        for (auto& envelope : envelopes) {
            if (chunk.size() >= kMaxPackEnvelopes)
                flushChunk();
            chunk.push_back(std::move(envelope));
            auto encoded = encodePack(chunk);
            if (encoded.has_value() && encoded->size() <= packBytes)
                continue;
            auto last = std::move(chunk.back());
            chunk.pop_back();
            if (!chunk.empty()) {
                flushChunk();
                chunk.push_back(std::move(last));
                auto single = encodePack(chunk);
                if (!single.has_value() || single->size() > packBytes) {
                    this->mCore.warnThrottled(
                        "pack-oversized:local",
                        "DatabaseSync dropped oversized local batch pack"
                    );
                    chunk.clear();
                }
                continue;
            }
            this->mCore.warnThrottled(
                "pack-oversized:local",
                "DatabaseSync dropped oversized local batch pack"
            );
            chunk.clear();
        }
        flushChunk();
    }

    void SyncData::Impl::requestSnapshotManifest(std::string const& dataset, OriginId origin, std::int64_t now) {
        if (!this->mLink || origin == 0 || origin == this->mCore.config.nodeId)
            return;
        std::string key = cacheKey(dataset, origin);
        {
            std::lock_guard lock(this->mSnapshotMutex);
            auto it = this->mSnapshotIn.find(key);
            if (it != this->mSnapshotIn.end()) {
                if (!it->second.inflight.empty() || !it->second.pages.empty())
                    return;
                if (now - it->second.updatedAt < 5000)
                    return;
                it->second.updatedAt = now;
            } else {
                SnapshotInbound inbound;
                inbound.manifest.dataset = dataset;
                inbound.manifest.origin = origin;
                inbound.provider = origin;
                inbound.updatedAt = now;
                this->mSnapshotIn.emplace(key, std::move(inbound));
            }
        }
        SyncMessage request;
        request.dataset = dataset;
        request.origin = origin;
        request.nodeId = this->mCore.config.nodeId;
        if (this->mControl)
            this->mControl->stamp(request);
        this->mLink->sendRouted(origin, MessageType::SnapshotManifestRequest, request);
    }

    SyncMessage SyncData::Impl::manifestMessage(SnapshotManifestData const& manifest) {
        SyncMessage message;
        message.dataset = manifest.dataset;
        message.origin = manifest.origin;
        message.nodeId = manifest.origin;
        message.valueA = manifest.generation;
        message.valueB = manifest.pageCount;
        message.fromSeq = manifest.watermarkSeq;
        message.toSeq = manifest.totalBytes;
        message.hash = manifest.root;
        message.signature = manifest.signature;
        return message;
    }

    SnapshotManifestData SyncData::Impl::manifestFromMessage(SyncMessage const& message) {
        SnapshotManifestData manifest;
        manifest.dataset = message.dataset;
        manifest.origin = message.origin;
        manifest.generation = message.valueA;
        manifest.pageCount = static_cast<std::uint32_t>(message.valueB);
        manifest.watermarkSeq = message.fromSeq;
        manifest.totalBytes = message.toSeq;
        manifest.root = message.hash;
        manifest.signature = message.signature;
        return manifest;
    }

    void SyncData::Impl::handleSnapshotManifestRequest(
        std::shared_ptr<Connection> const& conn, SyncMessage const& message
    ) {
        if (message.dataset.empty() || message.origin != this->mCore.config.nodeId)
            return;
        if (this->blockedFor(conn, message.dataset))
            return;
        if (message.sourceNode == 0 || !this->mCore.isAllowedNode(message.sourceNode))
            return;
        auto dataset = this->mCore.runtime.dataset(message.dataset);
        if (!dataset)
            return;
        this->sendSnapshotManifest(conn, message, *dataset);
    }

    void SyncData::Impl::sendSnapshotManifest(
        std::shared_ptr<Connection> const& conn, SyncMessage const& request, DatasetState& dataset
    ) {
        auto src = this->mCore.sourceFor(dataset);
        if (!src)
            return;
        std::vector<std::string> pages;
        std::vector<std::array<std::uint8_t, 32>> hashes;
        std::uint64_t totalBytes = 0;
        std::uint64_t generation = 0;
        {
            std::lock_guard lock(this->mStateMutex);
            generation = ++this->mSnapshotGeneration[dataset.name];
        }
        Seq watermark = 0;
        auto appliedSelf = src->readApplied(dataset, this->mCore.config.nodeId);
        if (appliedSelf.has_value())
            watermark = appliedSelf.value();
        auto stageLimit = this->mCore.config.repair.snapshotStageBytes;
        auto pageTarget = std::max<std::size_t>(4096, static_cast<std::size_t>(this->mCore.config.repair.snapshotPageBytes));
        std::string afterKey;
        std::vector<RowChange> pageRows;
        std::size_t pageApprox = 0;
        bool failed = false;
        auto flushPage = [&]() -> bool {
            if (pageRows.empty())
                return true;
            ChangeSet changeSet;
            changeSet.origin = this->mCore.config.nodeId;
            changeSet.seq = 0;
            changeSet.hlc = Hlc{};
            changeSet.rows = std::move(pageRows);
            pageRows.clear();
            pageApprox = 0;
            auto encoded = encodeChangeSet(changeSet);
            if (!encoded.has_value())
                return false;
            if (pages.size() >= kMaxSnapshotPages)
                return false;
            totalBytes += encoded->size();
            if (totalBytes > stageLimit)
                return false;
            hashes.push_back(batchLeafHash(*encoded));
            pages.push_back(std::move(*encoded));
            return true;
        };
        while (true) {
            auto page = src->snapshotPage(dataset, this->mCore.config.nodeId, afterKey, 128);
            if (!page.has_value()) {
                failed = true;
                break;
            }
            if (page->rows.empty())
                break;
            for (auto& row : page->rows) {
                auto rowBytes = approximateRowBytes(row);
                if (!pageRows.empty() && pageApprox + rowBytes > pageTarget) {
                    if (!flushPage()) {
                        failed = true;
                        break;
                    }
                }
                pageRows.push_back(std::move(row));
                pageApprox += rowBytes;
            }
            if (failed)
                break;
            if (page->nextKey.empty())
                break;
            afterKey = page->nextKey;
        }
        if (!failed)
            failed = !flushPage();
        if (failed) {
            this->mCore.warnThrottled(
                "snap-manifest:" + dataset.name,
                "DatabaseSync snapshot materialization failed for " + dataset.name
            );
            return;
        }
        SnapshotManifestData manifest;
        manifest.dataset = dataset.name;
        manifest.origin = this->mCore.config.nodeId;
        manifest.generation = generation;
        manifest.watermarkSeq = watermark;
        manifest.pageCount = static_cast<std::uint32_t>(pages.size());
        manifest.totalBytes = totalBytes;
        manifest.root = batchMerkleRoot(hashes);
        signSnapshotManifest(manifest, this->mCore.identity);
        {
            std::lock_guard lock(this->mSnapshotMutex);
            SnapshotOutbound out;
            out.manifest = manifest;
            out.pages = std::move(pages);
            out.createdAt = this->mCore.nowMs();
            this->mSnapshotOut[dataset.name] = std::move(out);
        }
        if (this->mLink)
            this->mLink->sendReply(conn, MessageType::SnapshotManifest, manifestMessage(manifest), request);
    }

    void SyncData::Impl::handleSnapshotManifest(
        std::shared_ptr<Connection> const& conn, SyncMessage const& message
    ) {
        auto manifest = manifestFromMessage(message);
        if (manifest.dataset.empty() || manifest.origin == 0)
            return;
        if (this->blockedFor(conn, manifest.dataset))
            return;
        if (message.sourceNode != manifest.origin) {
            this->mCore.warnThrottled(
                "snap-manifest-src:" + std::to_string(message.sourceNode),
                "DatabaseSync rejected snapshot manifest claiming origin " + std::to_string(manifest.origin)
            );
            return;
        }
        auto dataset = this->mCore.runtime.dataset(manifest.dataset);
        if (!dataset)
            return;
        auto publicKey = this->mCore.publicKeyFor(manifest.origin);
        if (!publicKey.has_value() || !verifySnapshotManifest(manifest, *publicKey)) {
            this->mCore.runtime.recordVerifyFailure();
            this->mCore.warnThrottled(
                "snap-manifest-sig:" + std::to_string(manifest.origin),
                "DatabaseSync rejected snapshot manifest with invalid signature from node "
                + std::to_string(manifest.origin)
            );
            return;
        }
        if (manifest.pageCount > kMaxSnapshotPages
            || manifest.totalBytes > this->mCore.config.repair.snapshotStageBytes) {
            this->mCore.warnThrottled(
                "snap-manifest-size:" + manifest.dataset,
                "DatabaseSync rejected oversized snapshot manifest for " + manifest.dataset
            );
            return;
        }
        auto src = this->mCore.sourceFor(*dataset);
        if (!src)
            return;
        auto appliedValue = src->readApplied(*dataset, manifest.origin);
        if (!appliedValue.has_value())
            return;
        if (appliedValue.value() > manifest.watermarkSeq) {
            this->mCore.warnThrottled(
                "snap-manifest-stale:" + manifest.dataset + ":" + std::to_string(manifest.origin),
                "DatabaseSync ignored stale snapshot manifest for " + manifest.dataset
                + " origin " + std::to_string(manifest.origin)
            );
            return;
        }
        std::string key = cacheKey(manifest.dataset, manifest.origin);
        std::lock_guard lock(this->mSnapshotMutex);
        if (auto existing = this->mSnapshotIn.find(key);
            existing != this->mSnapshotIn.end()
            && existing->second.manifest.generation == manifest.generation
            && existing->second.manifest.root == manifest.root) {
            return;
        }
        int active = 0;
        for (auto const& [otherKey, other] : this->mSnapshotIn) {
            if (otherKey == key)
                continue;
            if (other.manifest.pageCount > 0)
                active += 1;
        }
        if (active >= std::max(1, this->mCore.config.repair.maxInboundSnapshots)) {
            this->mCore.warnThrottled(
                "snap-manifest-busy",
                "DatabaseSync deferred snapshot for " + manifest.dataset + ": too many inbound snapshots"
            );
            return;
        }
        SnapshotInbound inbound;
        inbound.manifest = manifest;
        inbound.provider = manifest.origin;
        inbound.updatedAt = this->mCore.nowMs();
        this->mSnapshotIn[key] = std::move(inbound);
    }

    void SyncData::Impl::handleSnapshotPageRequest(
        std::shared_ptr<Connection> const& conn, SyncMessage const& message
    ) {
        if (message.dataset.empty() || message.origin != this->mCore.config.nodeId)
            return;
        if (this->blockedFor(conn, message.dataset))
            return;
        if (message.sourceNode == 0 || !this->mCore.isAllowedNode(message.sourceNode))
            return;
        std::uint64_t generation = message.valueA;
        auto index = static_cast<std::uint32_t>(message.valueB);
        std::string payload;
        {
            std::lock_guard lock(this->mSnapshotMutex);
            auto it = this->mSnapshotOut.find(message.dataset);
            if (it == this->mSnapshotOut.end())
                return;
            if (it->second.manifest.generation != generation || index >= it->second.pages.size())
                return;
            payload = it->second.pages[index];
        }
        auto changeSet = decodeChangeSet(payload);
        if (!changeSet.has_value())
            return;
        SyncMessage page;
        page.dataset = message.dataset;
        page.origin = this->mCore.config.nodeId;
        page.nodeId = this->mCore.config.nodeId;
        page.valueA = generation;
        page.valueB = index;
        page.hash = batchLeafHash(payload);
        page.changeSets.push_back(std::move(*changeSet));
        if (this->mControl)
            this->mControl->stamp(page);
        this->mLink->sendReply(conn, MessageType::SnapshotPage, page, message);
        this->mCore.runtime.recordSnapshotBytesSent(payload.size());
    }

    void SyncData::Impl::handleSnapshotPage(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.dataset.empty() || message.origin == 0)
            return;
        if (this->blockedFor(conn, message.dataset))
            return;
        if (message.changeSets.size() != 1)
            return;
        auto encoded = encodeChangeSet(message.changeSets[0]);
        if (!encoded.has_value())
            return;
        auto pageHash = batchLeafHash(*encoded);
        if (!sameHash(pageHash, message.hash)) {
            this->mCore.runtime.recordVerifyFailure();
            this->mCore.warnThrottled(
                "snap-page-hash:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected snapshot page with mismatched hash from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        std::uint64_t generation = message.valueA;
        auto index = static_cast<std::uint32_t>(message.valueB);
        std::string key = cacheKey(message.dataset, message.origin);
        bool complete = false;
        SnapshotManifestData manifest;
        std::vector<std::string> orderedPages;
        {
            std::lock_guard lock(this->mSnapshotMutex);
            auto it = this->mSnapshotIn.find(key);
            if (it == this->mSnapshotIn.end())
                return;
            auto& inbound = it->second;
            if (inbound.manifest.pageCount == 0 || inbound.manifest.generation != generation
                || message.sourceNode != inbound.manifest.origin
                || message.origin != inbound.manifest.origin
                || index >= inbound.manifest.pageCount)
                return;
            if (!inbound.pages.contains(index)) {
                if (inbound.bytes + encoded->size() > this->mCore.config.repair.snapshotStageBytes) {
                    inbound.inflight.erase(index);
                    return;
                }
                inbound.pages.emplace(index, *encoded);
                inbound.bytes += encoded->size();
                this->mCore.runtime.recordSnapshotBytesReceived(encoded->size());
            }
            inbound.inflight.erase(index);
            inbound.updatedAt = this->mCore.nowMs();
            if (inbound.pages.size() == inbound.manifest.pageCount) {
                complete = true;
                manifest = inbound.manifest;
                orderedPages.reserve(inbound.pages.size());
                for (auto const& [pageIndex, payload] : inbound.pages) {
                    (void)pageIndex;
                    orderedPages.push_back(payload);
                }
            }
        }
        if (!complete)
            return;
        std::vector<std::array<std::uint8_t, 32>> hashes;
        hashes.reserve(orderedPages.size());
        for (auto const& payload : orderedPages)
            hashes.push_back(batchLeafHash(payload));
        auto root = batchMerkleRoot(hashes);
        if (!sameHash(root, manifest.root)) {
            this->mCore.runtime.recordVerifyFailure();
            this->mCore.warnThrottled(
                "snap-page-root:" + std::to_string(manifest.origin),
                "DatabaseSync rejected snapshot with mismatched root from node "
                + std::to_string(manifest.origin)
            );
            std::lock_guard lock(this->mSnapshotMutex);
            this->mSnapshotIn.erase(key);
            return;
        }
        {
            std::lock_guard lock(this->mSnapshotMutex);
            this->mSnapshotIn.erase(key);
        }
        std::vector<RowChange> rows;
        for (auto const& payload : orderedPages) {
            auto changeSet = decodeChangeSet(payload);
            if (!changeSet.has_value())
                continue;
            for (auto& row : changeSet->rows)
                rows.push_back(std::move(row));
        }
        this->installSnapshotState(manifest, std::move(rows));
    }

    void SyncData::Impl::installSnapshotState(SnapshotManifestData const& manifest, std::vector<RowChange> rows) {
        if (!this->mCore.config.repair.installSnapshot)
            return;
        auto dataset = this->mCore.runtime.dataset(manifest.dataset);
        if (!dataset)
            return;
        auto src = this->mCore.sourceFor(*dataset);
        if (!src)
            return;
        auto& stripe = this->stripeFor(dataset->name);
        std::lock_guard lock(stripe);
        auto installed = src->installSnapshot(*dataset, manifest.origin, rows, manifest.watermarkSeq);
        if (!installed.has_value()) {
            this->mCore.warnThrottled(
                "snap-install:" + dataset->name + ":" + std::to_string(manifest.origin),
                "DatabaseSync snapshot install failed for " + dataset->name + ": "
                + installed.error().message()
            );
            return;
        }
        auto pendingIt = this->mPending.find(dataset->name);
        if (pendingIt != this->mPending.end()) {
            auto originIt = pendingIt->second.find(manifest.origin);
            if (originIt != pendingIt->second.end()) {
                auto& pending = originIt->second;
                for (auto it = pending.begin(); it != pending.end();) {
                    if (it->first <= manifest.watermarkSeq)
                        it = pending.erase(it);
                    else
                        ++it;
                }
                if (pending.empty())
                    pendingIt->second.erase(originIt);
            }
        }
        this->mCore.runtime.recordSnapshotRowsReceived(rows.size());
        this->mCore.runtime.logInfo(
            "DatabaseSync installed snapshot for dataset '" + dataset->name
            + "' from origin " + std::to_string(manifest.origin)
        );
        this->markDirtyDataset(dataset->name);
    }

    void SyncData::Impl::trimJournals(std::int64_t now) {
        auto wallNow = this->mCore.clock().wallMs();
        std::unordered_map<OriginId, Seq> advice;
        if (this->mControl)
            advice = this->mControl->trimAdvice();
        if (advice.empty())
            return;
        std::int64_t timeCutoffMs = wallNow
            - static_cast<std::int64_t>(this->mCore.config.journal.retentionHours) * 3600000;
        for (auto dataset : this->mCore.runtime.datasets()) {
            if (!dataset)
                continue;
            auto src = this->mCore.sourceFor(*dataset);
            if (!src)
                continue;
            auto extents = src->journalExtents(*dataset);
            if (!extents.has_value() || extents->empty())
                continue;
            auto appliedList = src->listApplied(*dataset);
            if (!appliedList.has_value())
                continue;
            std::unordered_map<OriginId, Seq> selfApplied;
            for (auto const& [origin, seq] : appliedList.value())
                selfApplied[origin] = seq;
            for (auto const& extent : extents.value()) {
                if (extent.maxSeq == 0)
                    continue;
                auto adviceIt = advice.find(extent.origin);
                if (adviceIt == advice.end())
                    continue;
                Seq safe = selfApplied.contains(extent.origin) ? selfApplied[extent.origin] : 0;
                safe = std::min(safe, adviceIt->second);
                Seq target = 0;
                if (safe > 0) {
                    auto wallCut = src->journalWallCutoff(*dataset, extent.origin, timeCutoffMs);
                    if (wallCut.has_value() && wallCut.value() > 0)
                        target = std::max(target, std::min(safe, wallCut.value()));
                }
                auto countCut = src->journalCountCutoff(
                    *dataset, extent.origin,
                    static_cast<std::size_t>(this->mCore.config.journal.maxEntries)
                );
                if (countCut.has_value() && countCut.value() > 0)
                    target = std::max(target, countCut.value());
                if (target <= extent.floorSeq || target == 0)
                    continue;
                auto trimmed = src->trimJournal(*dataset, extent.origin, target);
                if (!trimmed.has_value())
                    this->mCore.warnThrottled(
                        "trim:" + dataset->name + ":" + std::to_string(extent.origin),
                        "DatabaseSync trim journal failed for " + dataset->name + ": "
                        + trimmed.error().message()
                    );
            }
        }
        (void)now;
    }

    SyncData::SyncData(SyncCore& core) : mImpl(makeOwned<Impl>(core)) {}
    SyncData::~SyncData() = default;

    void SyncData::bind(SyncLink& link, SyncControl& control) {
        this->mImpl->bind(link, control);
    }

    void SyncData::markDirtyDataset(std::string_view name) {
        this->mImpl->markDirtyDataset(name);
    }

    void SyncData::markDirtyConnection(NodeId id) {
        this->mImpl->markDirtyConnection(id);
    }

    void SyncData::onLocalChange(std::string_view dataset, ChangeSet const& changeSet) {
        this->mImpl->onLocalChange(dataset, changeSet);
    }

    void SyncData::sendSchemas(std::shared_ptr<Connection> const& conn) {
        this->mImpl->sendSchemas(conn);
    }

    void SyncData::sendAllVectors(std::shared_ptr<Connection> const& conn) {
        this->mImpl->sendAllVectors(conn);
    }

    void SyncData::sendVectors(std::shared_ptr<Connection> const& conn, DatasetState& dataset) {
        this->mImpl->sendVectors(conn, dataset);
    }

    void SyncData::sendAck(std::shared_ptr<Connection> const& conn, DatasetState& dataset) {
        this->mImpl->sendAck(conn, dataset);
    }

    void SyncData::handleSchemaList(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        this->mImpl->handleSchemaList(conn, message);
    }

    void SyncData::handleVectors(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        this->mImpl->handleVectors(conn, message);
    }

    void SyncData::handleAck(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        this->mImpl->handleAck(conn, message);
    }

    void SyncData::handleChangeBatch(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        this->mImpl->handleChangeBatch(conn, message);
    }

    void SyncData::handleRequestRange(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        this->mImpl->handleRequestRange(conn, message);
    }

    void SyncData::handlePack(std::shared_ptr<Connection> const& conn, std::string const& payload) {
        this->mImpl->handlePack(conn, payload);
    }

    void SyncData::handleSnapshotManifestRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        this->mImpl->handleSnapshotManifestRequest(conn, message);
    }

    void SyncData::handleSnapshotManifest(std::shared_ptr<Connection> const& arg0, SyncMessage const& message) {
        this->mImpl->handleSnapshotManifest(arg0, message);
    }

    void SyncData::handleSnapshotPageRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        this->mImpl->handleSnapshotPageRequest(conn, message);
    }

    void SyncData::handleSnapshotPage(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        this->mImpl->handleSnapshotPage(conn, message);
    }

    void SyncData::handleDigestSummary(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        this->mImpl->handleDigestSummary(conn, message);
    }

    void SyncData::tick(std::int64_t now) {
        this->mImpl->tick(now);
    }

    void SyncData::trimJournals(std::int64_t now) {
        this->mImpl->trimJournals(now);
    }

    void SyncData::pushDigests(std::int64_t now) {
        this->mImpl->pushDigests(now);
    }

}
