#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "LOICollectionA/base/Ownership.h"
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

        explicit SyncControl(SyncCore& core);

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
        std::vector<Task> connectionReadyTasks();

        void handleVoteRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleVoteResponse(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleHeartbeat(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleTreeUpdate(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleLeaseRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message);
        void handleLeaseGrant(SyncMessage const& message);
        void requestLease();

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
        std::int64_t nextElectionDeadline();
        std::uint64_t localMaxSeq();
        NodeId computeBackup(
            std::unordered_map<NodeId, NodeId> const& parents, NodeId node, NodeId root
        ) const;
        void buildTreeLocked(std::unordered_set<NodeId> const& live);
        void becomeLeaderLocked(std::unordered_set<NodeId> const& live);
        void stepDownLocked(std::uint64_t newTerm);
        bool validTreeEdgesLocked(
            std::vector<std::pair<NodeId, NodeId>> const& edges, NodeId leader
        ) const;
        bool validLeaderProofsLocked(SyncMessage const& message) const;
        std::unordered_set<NodeId> liveNodes();
        SyncMessage heartbeatMessageLocked() const;
        SyncMessage treeMessageLocked() const;

        SyncCore& mCore;
        observer<SyncLink> mLink{};

        std::mutex mControlMutex;
        std::uint64_t mTerm = 0;
        NodeId mVotedFor = 0;
        NodeId mLeaderId = 0;
        std::uint64_t mEpoch = 0;
        bool mIsLeader = false;
        NodeId mParent = 0;
        NodeId mBackupParent = 0;
        std::unordered_set<NodeId> mChildren;
        std::vector<std::pair<NodeId, NodeId>> mTree;
        std::int64_t mElectionDeadline = 0;
        std::int64_t mLastHeartbeat = 0;
        std::int64_t mLastTreeBroadcast = 0;
        std::int64_t mLastLeaderContact = 0;
        std::int64_t mStartedAt = 0;
        std::unordered_map<NodeId, std::int64_t> mLastOnlineAt;
        std::unordered_set<NodeId> mVotes;
        std::unordered_map<NodeId, std::array<std::uint8_t, 64>> mVoteProofs;
        std::vector<VoteProof> mLeaderProofs;
        std::unordered_map<OriginId, std::uint64_t> mLeaseEpoch;
    };
}
