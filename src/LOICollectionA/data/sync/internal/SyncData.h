#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "LOICollectionA/base/Ownership.h"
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
        void handleSnapshotRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleSnapshotBegin(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleSnapshotChunk(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleSnapshotEnd(std::shared_ptr<Connection> const& conn, SyncMessage const& message);

        void dataTick(std::int64_t now, bool periodic);
        void trimJournals(std::int64_t now);

    private:
        void ingestChangeSet(
            std::shared_ptr<Connection> const& conn, DatasetState& dataset, ChangeSet const& changeSet
        );
        bool drainPending(DatasetState& dataset, OriginId origin, Seq fromSeq);
        std::uint64_t newSnapshotToken() const;
        bool validSnapshotChunk(
            std::shared_ptr<Connection> const& conn, SyncMessage const& message, std::int64_t nowMs
        ) const;
        void requestSnapshotFor(std::string const& datasetName, OriginId origin, std::int64_t now);
        void pushDelta(
            std::shared_ptr<Connection> const& conn, DatasetState& dataset,
            std::vector<JournalExtent> const& extents
        );
        void checkSnapshotNeed(DatasetState& dataset, std::int64_t now);

        SyncCore& mCore;
        observer<SyncLink> mLink{};
        observer<SyncControl> mControl{};

        std::mutex mApplyMutex;
        std::unordered_map<std::string, std::unordered_map<OriginId, std::map<Seq, ChangeSet>>> mPending;

        std::mutex mDirtyMutex;
        std::unordered_set<std::string> mDirtyDatasets;
        std::unordered_set<NodeId> mDirtyConnections;
    };
}
