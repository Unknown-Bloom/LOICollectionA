#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/internal/SyncCore.h"
#include "LOICollectionA/data/sync/internal/SyncFrame.h"

namespace LOICollection::data::sync::service_detail {
    class SyncLink;

    class SyncControl {
    public:
        struct Presence {
            int online = 1;
            std::vector<NodeId> offline;
        };

        struct FenceState {
            bool present = false;
            std::uint64_t fence = 0;
            NodeId holder = 0;
            bool ready = false;
        };

        LOICOLLECTION_A_API explicit SyncControl(SyncCore& core);
        LOICOLLECTION_A_API ~SyncControl();

        LOICOLLECTION_A_API void bind(SyncLink& link);

        LOICOLLECTION_A_API void reset();
        LOICOLLECTION_A_API std::vector<Task> tick(std::int64_t now);
        LOICOLLECTION_A_API std::int64_t nextDeadline(std::int64_t now);

        LOICOLLECTION_A_NDAPI bool leaderKnown();
        LOICOLLECTION_A_NDAPI bool isLeader();
        LOICOLLECTION_A_NDAPI NodeId leaderId();
        LOICOLLECTION_A_NDAPI std::int64_t startedAt() const noexcept;

        LOICOLLECTION_A_API void stamp(SyncMessage& message);
        LOICOLLECTION_A_API SyncMessage readyMessage();
        LOICOLLECTION_A_API SyncMessage spineAttachMessage();
        LOICOLLECTION_A_API std::vector<Task> connectionReadyTasks();

        LOICOLLECTION_A_API void handleReady(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handlePreVoteRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handlePreVoteResponse(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleVoteRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleVoteResponse(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleHeartbeat(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleHeartbeatAck(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleSpineAttach(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleSpineAck(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleIdentityAnnounce(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void announceSelf();
        LOICOLLECTION_A_API void handleFencePrepare(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleFencePromise(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        LOICOLLECTION_A_API void handleFenceGrant(std::shared_ptr<Connection> const& conn, SyncMessage const& message);

        LOICOLLECTION_A_API void requestFence(std::string const& xuid);
        LOICOLLECTION_A_API FenceState fenceState(std::string const& xuid);

        LOICOLLECTION_A_NDAPI NodeId temporaryParent();
        LOICOLLECTION_A_NDAPI std::unordered_map<OriginId, Seq> trimAdvice();
        LOICOLLECTION_A_NDAPI bool fenceEnabled() const noexcept;

        LOICOLLECTION_A_API void recordOnlineConnections(
            std::vector<std::shared_ptr<Connection>> const& conns, std::int64_t now
        );
        LOICOLLECTION_A_API std::unordered_map<NodeId, std::int64_t> lastOnlineSnapshot();

        LOICOLLECTION_A_NDAPI Presence clusterPresence();
        LOICOLLECTION_A_API std::string onlineText();
        LOICOLLECTION_A_API void logLeaderChange(NodeId previous, NodeId current, std::uint64_t term, bool self);
        LOICOLLECTION_A_API void logClusterProbe();

        LOICOLLECTION_A_API std::vector<std::pair<NodeId, NodeId>> treeSnapshot();
        LOICOLLECTION_A_API void neighborNodes(NodeId& parent, NodeId& backup, std::unordered_set<NodeId>& children);

    private:
        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
