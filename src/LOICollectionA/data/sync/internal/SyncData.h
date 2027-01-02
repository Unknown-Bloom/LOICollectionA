#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "LOICollectionA/data/sync/internal/SyncCore.h"
#include "LOICollectionA/data/sync/internal/SyncFrame.h"

namespace LOICollection::data::sync::service_detail {
    class SyncLink;
    class SyncControl;

    class SyncData {
    public:
        explicit SyncData(SyncCore& core);
        ~SyncData();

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
        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
