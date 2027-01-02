#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sync/SyncBatch.h"
#include "LOICollectionA/data/sync/SyncRateLimiter.h"
#include "LOICollectionA/data/sync/internal/SyncCore.h"
#include "LOICollectionA/data/sync/internal/SyncFrame.h"

namespace LOICollection::data::sync::service_detail {
    class SyncLink;
    class SyncControl;

    class SyncData {
    public:
        explicit SyncData(SyncCore& core);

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
}
