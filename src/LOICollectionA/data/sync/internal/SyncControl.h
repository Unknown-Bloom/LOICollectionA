#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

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

        explicit SyncControl(SyncCore& core);
        ~SyncControl();

        void bind(SyncLink& link);

        void reset();
        std::vector<Task> tick(std::int64_t now);
        std::int64_t nextDeadline(std::int64_t now);

        [[nodiscard]] bool leaderKnown();
        [[nodiscard]] bool isLeader();
        [[nodiscard]] NodeId leaderId();
        [[nodiscard]] std::int64_t startedAt() const noexcept;

        void stamp(SyncMessage& message);
        SyncMessage readyMessage();
        SyncMessage spineAttachMessage();
        std::vector<Task> connectionReadyTasks();

        void handleReady(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handlePreVoteRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handlePreVoteResponse(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleVoteRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleVoteResponse(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleHeartbeat(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleHeartbeatAck(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleSpineAttach(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleSpineAck(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleIdentityAnnounce(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void announceSelf();
        void handleFencePrepare(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleFencePromise(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleFenceGrant(std::shared_ptr<Connection> const& conn, SyncMessage const& message);

        void requestFence(std::string const& xuid);
        FenceState fenceState(std::string const& xuid);

        [[nodiscard]] NodeId temporaryParent();
        [[nodiscard]] std::unordered_map<OriginId, Seq> trimAdvice();
        [[nodiscard]] bool fenceEnabled() const noexcept;

        void recordOnlineConnections(
            std::vector<std::shared_ptr<Connection>> const& conns, std::int64_t now
        );
        std::unordered_map<NodeId, std::int64_t> lastOnlineSnapshot();

        [[nodiscard]] Presence clusterPresence();
        std::string onlineText();
        void logLeaderChange(NodeId previous, NodeId current, std::uint64_t term, bool self);
        void logClusterProbe();

        std::vector<std::pair<NodeId, NodeId>> treeSnapshot();
        void neighborNodes(NodeId& parent, NodeId& backup, std::unordered_set<NodeId>& children);

    private:
        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
