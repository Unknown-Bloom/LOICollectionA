#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/internal/SyncCore.h"
#include "LOICollectionA/data/sync/internal/SyncFrame.h"

namespace LOICollection::data::sync::service_detail {
    class SyncLink;
    class SyncControl;

    class SyncData {
    public:
        LOICOLLECTION_A_API explicit SyncData(SyncCore& core);
        LOICOLLECTION_A_API ~SyncData();

        LOICOLLECTION_A_API void bind(SyncLink& link, SyncControl& control);

        LOICOLLECTION_A_API void markDirtyDataset(std::string_view name);
        LOICOLLECTION_A_API void markDirtyConnection(NodeId id);
        LOICOLLECTION_A_API void onLocalChange(std::string_view dataset, ChangeSet const& changeSet);

        LOICOLLECTION_A_API void sendSchemas(std::shared_ptr<Connection> const& conn);
        LOICOLLECTION_A_API void sendAllVectors(std::shared_ptr<Connection> const& conn);
        LOICOLLECTION_A_API void sendVectors(std::shared_ptr<Connection> const& conn, DatasetState& dataset);
        LOICOLLECTION_A_API void sendAck(std::shared_ptr<Connection> const& conn, DatasetState& dataset);

        LOICOLLECTION_A_API void handleSchemaList(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleVectors(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleAck(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleChangeBatch(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleRequestRange(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handlePack(std::shared_ptr<Connection> const& conn, std::string const& payload);
        LOICOLLECTION_A_API void handleSnapshotManifestRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleSnapshotManifest(std::shared_ptr<Connection> const&, SyncMessage const& message);
        LOICOLLECTION_A_API void handleSnapshotPageRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleSnapshotPage(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleDigestSummary(std::shared_ptr<Connection> const& conn, SyncMessage const& message);

        LOICOLLECTION_A_API void tick(std::int64_t now);
        LOICOLLECTION_A_API void trimJournals(std::int64_t now);
        LOICOLLECTION_A_API void pushDigests(std::int64_t now);

    private:
        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
