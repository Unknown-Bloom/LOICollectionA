#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <map>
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

        struct FenceState {
            bool present = false;
            std::uint64_t fence = 0;
            NodeId holder = 0;
            bool ready = false;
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
        enum class Role : std::uint8_t {
            Follower = 0,
            PreCandidate = 1,
            Candidate = 2,
            Leader = 3
        };

        struct LogKey {
            Hlc hlc;
            Seq seq = 0;

            [[nodiscard]] friend bool operator==(LogKey const&, LogKey const&) noexcept = default;

            [[nodiscard]] friend auto operator<=>(LogKey const& left, LogKey const& right) noexcept {
                if (left.hlc != right.hlc)
                    return left.hlc <=> right.hlc;
                return left.seq <=> right.seq;
            }
        };

        struct HeartbeatAgg {
            NodeId upstream = 0;
            std::uint64_t term = 0;
            std::int64_t deadline = 0;
            std::map<OriginId, Seq> merged;
            bool replied = false;
        };

        struct FenceRequest {
            NodeId holder = 0;
            std::uint64_t fence = 0;
            std::uint64_t term = 0;
            std::int64_t deadline = 0;
            std::unordered_set<NodeId> promises;
            std::map<OriginId, Seq> watermark;
        };

        struct FenceWait {
            std::uint64_t fence = 0;
            std::map<OriginId, Seq> watermark;
            std::int64_t deadline = 0;
            bool requesting = false;
        };

        std::int64_t nextElectionDeadline();
        bool persistElectionStateLocked(std::uint64_t term, NodeId votedFor);
        void loadElectionStateLocked();
        LogKey localLogKeyLocked();
        bool ensureLeaderLeaseLocked();
        void stepDownForQuorumLossLocked();
        bool startElectionLocked();
        SyncMessage preVoteRequestMessageLocked();
        SyncMessage voteRequestMessageLocked();
        void becomeLeaderLocked();
        bool stepDownLocked(std::uint64_t newTerm);
        bool validLeaderProofsLocked(SyncMessage const& message) const;
        std::unordered_set<NodeId> liveNodes();
        SyncMessage heartbeatMessageLocked() const;
        std::map<OriginId, Seq> localAppliedMinLocked();
        void loadFencesLocked();
        void saveFencesLocked();
        void persistFenceLocked(std::string const& xuid, std::uint64_t fence, NodeId holder);
        void replyFenceLocked(
            std::shared_ptr<Connection> const& conn, SyncMessage const& request,
            std::vector<Task>& tasks, bool granted, std::uint64_t fence,
            std::map<OriginId, Seq> watermark
        );

        SyncCore& mCore;
        observer<SyncLink> mLink{};

        std::mutex mControlMutex;
        Role mRole = Role::Follower;
        bool mElectionStateCorrupt = false;
        std::uint64_t mTerm = 0;
        NodeId mVotedFor = 0;
        NodeId mLeaderId = 0;
        NodeId mLastKnownLeader = 0;
        std::uint64_t mEpoch = 0;
        NodeId mTempParent = 0;
        std::unordered_set<NodeId> mTempChildren;
        std::int64_t mElectionDeadline = 0;
        std::int64_t mLastHeartbeat = 0;
        std::int64_t mLastLeaderContact = 0;
        std::int64_t mLastQuorumAt = 0;
        std::int64_t mStartedAt = 0;
        std::int64_t mLeaderSince = 0;
        std::uint64_t mHeartbeatSeq = 0;
        std::map<OriginId, Seq> mTrimAdvice;
        std::map<OriginId, Seq> mNextTrimAdvice;
        std::unordered_map<std::uint64_t, HeartbeatAgg> mHeartbeatAggs;
        std::unordered_map<std::uint64_t, std::unordered_map<NodeId, std::map<OriginId, Seq>>> mHeartbeatAcks;
        std::unordered_map<NodeId, std::int64_t> mLastOnlineAt;
        std::unordered_set<NodeId> mPreVotes;
        std::uint64_t mPreVoteTerm = 0;
        std::unordered_set<NodeId> mVotes;
        std::unordered_map<NodeId, std::array<std::uint8_t, 64>> mVoteProofs;
        std::vector<VoteProof> mLeaderProofs;

        std::uint32_t mFenceCounter = 0;
        std::unordered_map<std::string, std::pair<std::uint64_t, NodeId>> mFences;
        std::unordered_map<std::string, FenceRequest> mFenceRequests;
        std::unordered_map<std::string, FenceWait> mFenceWaits;
        std::unordered_set<std::string> mFenceReady;
        std::unordered_map<NodeId, SyncMessage> mIdentityAnnounces;
        SyncMessage mSelfAnnounce;
    };
}
