#include <algorithm>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/internal/SyncControl.h"
#include "LOICollectionA/data/sync/internal/SyncLink.h"

namespace LOICollection::data::sync::service_detail {
    SyncControl::SyncControl(SyncCore& core) : mCore(core) {}

    void SyncControl::bind(SyncLink& link) {
        this->mLink = &link;
    }

    void SyncControl::reset() {
        std::lock_guard lock(this->mControlMutex);
        this->mTerm = 0;
        this->mVotedFor = 0;
        this->mLeaderId = 0;
        this->mEpoch = 0;
        this->mIsLeader = false;
        this->mParent = 0;
        this->mBackupParent = 0;
        this->mChildren.clear();
        this->mTree.clear();
        this->mLastLeaderContact = 0;
        this->mLastHeartbeat = 0;
        this->mLastTreeBroadcast = 0;
        this->mVotes.clear();
        this->mVoteProofs.clear();
        this->mLeaderProofs.clear();
        this->mLastOnlineAt.clear();
        this->mLeaseEpoch.clear();
        this->mStartedAt = steadyMs();
        this->mElectionDeadline = this->nextElectionDeadline();
    }

    std::int64_t SyncControl::nextElectionDeadline() {
        auto minMs = this->mCore.config.election.electionTimeoutMinMs;
        auto maxMs = this->mCore.config.election.electionTimeoutMaxMs;
        if (maxMs <= minMs)
            return steadyMs() + minMs;
        static thread_local std::mt19937 rng(std::random_device{}());
        std::uniform_int_distribution<int> dist(minMs, maxMs);
        return steadyMs() + dist(rng);
    }

    std::uint64_t SyncControl::localMaxSeq() {
        std::uint64_t maxSeq = 0;
        for (auto* dataset : this->mCore.runtime.datasets()) {
            std::lock_guard lock(dataset->mutex);
            maxSeq = std::max(maxSeq, dataset->lastSeq);
        }
        return maxSeq;
    }

    NodeId SyncControl::computeBackup(
        std::unordered_map<NodeId, NodeId> const& parents, NodeId node, NodeId root
    ) const {
        if (node == root)
            return 0;
        auto it = parents.find(node);
        if (it == parents.end())
            return 0;
        NodeId direct = it->second;
        auto grand = parents.find(direct);
        if (grand != parents.end() && grand->second != 0)
            return grand->second;

        NodeId best = 0;
        for (auto const& [candidate, parent] : parents) {
            if (parent != direct || candidate == node || candidate == root)
                continue;
            if (best == 0 || candidate < best)
                best = candidate;
        }
        return best;
    }

    std::unordered_set<NodeId> SyncControl::liveNodes() {
        std::unordered_set<NodeId> live;
        if (this->mLink != nullptr) {
            for (auto const& conn : this->mLink->connectionSnapshot())
                if (conn && conn->alive && conn->ready)
                    live.insert(conn->nodeId);
        }
        live.insert(this->mCore.config.nodeId);
        return live;
    }

    void SyncControl::buildTreeLocked(std::unordered_set<NodeId> const& live) {
        this->mTree.clear();
        this->mParent = 0;
        this->mBackupParent = 0;
        this->mChildren.clear();

        std::vector<NodeId> others;
        for (auto const& node : this->mCore.config.nodes)
            if (node.id != this->mCore.config.nodeId && live.contains(node.id))
                others.push_back(node.id);
        std::sort(others.begin(), others.end());

        struct Slot {
            NodeId node = 0;
            int depth = 0;
            int used = 0;
        };

        std::vector<Slot> slots;
        slots.push_back(Slot{ this->mCore.config.nodeId, 0, 0 });
        std::unordered_map<NodeId, NodeId> parents;

        for (NodeId id : others) {
            int pick = -1;
            for (std::size_t i = 0; i < slots.size(); ++i) {
                if (slots[i].depth < this->mCore.config.tree.maxDepth
                    && slots[i].used < this->mCore.config.tree.maxChildren) {
                    pick = static_cast<int>(i);
                    break;
                }
            }
            if (pick < 0) {
                for (std::size_t i = 0; i < slots.size(); ++i) {
                    if (slots[i].used < this->mCore.config.tree.maxChildren) {
                        pick = static_cast<int>(i);
                        break;
                    }
                }
            }
            if (pick < 0)
                pick = 0;

            NodeId parentId = slots[static_cast<std::size_t>(pick)].node;
            int depth = slots[static_cast<std::size_t>(pick)].depth + 1;
            slots[static_cast<std::size_t>(pick)].used++;
            parents[id] = parentId;
            this->mTree.emplace_back(id, parentId);
            slots.push_back(Slot{ id, depth, 0 });
        }

        auto selfParent = parents.find(this->mCore.config.nodeId);
        this->mParent = selfParent == parents.end() ? 0 : selfParent->second;
        for (auto const& [node, p] : parents)
            if (p == this->mCore.config.nodeId)
                this->mChildren.insert(node);
        this->mBackupParent = this->computeBackup(parents, this->mCore.config.nodeId, this->mCore.config.nodeId);
    }

    void SyncControl::becomeLeaderLocked(std::unordered_set<NodeId> const& live) {
        this->mIsLeader = true;
        this->mLeaderId = this->mCore.config.nodeId;
        this->mEpoch = std::max<std::uint64_t>(this->mEpoch + 1, this->mTerm);
        this->mVotedFor = this->mCore.config.nodeId;
        this->mVoteProofs[this->mCore.config.nodeId] = signVote(
            this->mTerm, this->mCore.config.nodeId, this->mCore.identity
        );
        this->mLeaderProofs.clear();
        for (auto const& [voter, signature] : this->mVoteProofs)
            if (this->mVotes.contains(voter))
                this->mLeaderProofs.push_back(VoteProof{ voter, signature });
        this->buildTreeLocked(live);
        this->mLastHeartbeat = steadyMs();
        this->mLastTreeBroadcast = this->mLastHeartbeat;
        this->mLastLeaderContact = this->mLastHeartbeat;
        this->mCore.runtime.logInfo(
            "DatabaseSync node " + std::to_string(this->mCore.config.nodeId)
            + " became leader at term " + std::to_string(this->mTerm)
        );
    }

    void SyncControl::stepDownLocked(std::uint64_t newTerm) {
        if (newTerm > this->mTerm) {
            this->mTerm = newTerm;
            this->mVotedFor = 0;
        }
        this->mIsLeader = false;
        this->mLeaderId = 0;
        this->mVotes.clear();
        this->mVoteProofs.clear();
        this->mLeaderProofs.clear();
        this->mElectionDeadline = this->nextElectionDeadline();
    }

    std::vector<Task> SyncControl::tick(std::int64_t now) {
        auto live = this->liveNodes();
        std::vector<Task> tasks;
        std::lock_guard lock(this->mControlMutex);
        if (this->mIsLeader) {
            if (now - this->mLastHeartbeat >= this->mCore.config.election.heartbeatMs) {
                this->mLastHeartbeat = now;
                this->mLastLeaderContact = now;
                tasks.push_back(Task{ nullptr, MessageType::Heartbeat, this->heartbeatMessageLocked() });
            }
            if (now - this->mLastTreeBroadcast >= this->mCore.config.election.leaseTtlMs) {
                this->mLastTreeBroadcast = now;
                this->buildTreeLocked(live);
                tasks.push_back(Task{ nullptr, MessageType::TreeUpdate, this->treeMessageLocked() });
            }
        } else if (now >= this->mElectionDeadline) {
            this->mTerm += 1;
            this->mVotedFor = this->mCore.config.nodeId;
            this->mLeaderId = 0;
            this->mIsLeader = false;
            this->mVotes.clear();
            this->mVotes.insert(this->mCore.config.nodeId);
            this->mVoteProofs.clear();
            this->mLeaderProofs.clear();
            this->mElectionDeadline = this->nextElectionDeadline();

            if (this->mCore.config.quorum(this->mVotes.size())) {
                this->becomeLeaderLocked(live);
                tasks.push_back(Task{ nullptr, MessageType::TreeUpdate, this->treeMessageLocked() });
                tasks.push_back(Task{ nullptr, MessageType::Heartbeat, this->heartbeatMessageLocked() });
            } else {
                SyncMessage request;
                request.term = this->mTerm;
                request.nodeId = this->mCore.config.nodeId;
                request.leaderId = 0;
                request.valueA = this->localMaxSeq();
                tasks.push_back(Task{ nullptr, MessageType::VoteRequest, request });
            }
        }
        return tasks;
    }

    std::int64_t SyncControl::nextDeadline(std::int64_t) {
        std::lock_guard lock(this->mControlMutex);
        if (this->mIsLeader) {
            auto heartbeat = this->mLastHeartbeat + this->mCore.config.election.heartbeatMs;
            auto tree = this->mLastTreeBroadcast + this->mCore.config.election.leaseTtlMs;
            return std::min(heartbeat, tree);
        }
        return this->mElectionDeadline;
    }

    bool SyncControl::leaderKnown() {
        std::lock_guard lock(this->mControlMutex);
        return this->mIsLeader || this->mLeaderId != 0;
    }

    bool SyncControl::isLeader() {
        std::lock_guard lock(this->mControlMutex);
        return this->mIsLeader;
    }

    NodeId SyncControl::leaderId() {
        std::lock_guard lock(this->mControlMutex);
        return this->mLeaderId;
    }

    std::int64_t SyncControl::startedAt() const noexcept {
        return this->mStartedAt;
    }

    void SyncControl::stamp(SyncMessage& message) {
        std::lock_guard lock(this->mControlMutex);
        message.term = this->mTerm;
        message.epoch = this->mEpoch;
        message.leaderId = this->mLeaderId;
    }

    SyncMessage SyncControl::readyMessage() {
        SyncMessage ready;
        std::lock_guard lock(this->mControlMutex);
        ready.term = this->mTerm;
        ready.epoch = this->mEpoch;
        ready.leaderId = this->mLeaderId;
        return ready;
    }

    std::vector<Task> SyncControl::connectionReadyTasks() {
        std::vector<Task> tasks;
        std::lock_guard lock(this->mControlMutex);
        if (this->mIsLeader) {
            tasks.push_back(Task{ nullptr, MessageType::Heartbeat, this->heartbeatMessageLocked() });
            if (!this->mTree.empty())
                tasks.push_back(Task{ nullptr, MessageType::TreeUpdate, this->treeMessageLocked() });
        }
        return tasks;
    }

    SyncMessage SyncControl::heartbeatMessageLocked() const {
        SyncMessage message;
        message.term = this->mTerm;
        message.epoch = this->mEpoch;
        message.nodeId = this->mCore.config.nodeId;
        message.leaderId = this->mCore.config.nodeId;
        message.proofs = this->mLeaderProofs;
        return message;
    }

    SyncMessage SyncControl::treeMessageLocked() const {
        SyncMessage message;
        message.term = this->mTerm;
        message.epoch = this->mEpoch;
        message.nodeId = this->mCore.config.nodeId;
        message.leaderId = this->mCore.config.nodeId;
        message.tree = this->mTree;
        message.proofs = this->mLeaderProofs;
        return message;
    }

    bool SyncControl::validTreeEdgesLocked(
        std::vector<std::pair<NodeId, NodeId>> const& edges, NodeId leader
    ) const {
        std::unordered_map<NodeId, NodeId> parents;
        for (auto const& [node, parent] : edges) {
            if (!this->mCore.isAllowedNode(node) || !this->mCore.isAllowedNode(parent))
                return false;
            if (node == parent || node == leader)
                return false;
            if (!parents.emplace(node, parent).second)
                return false;
        }
        for (auto const& [node, parent] : edges) {
            NodeId current = parent;
            std::size_t steps = 0;
            while (current != leader) {
                auto it = parents.find(current);
                if (it == parents.end() || ++steps > parents.size())
                    return false;
                current = it->second;
            }
        }
        return true;
    }

    bool SyncControl::validLeaderProofsLocked(SyncMessage const& message) const {
        std::unordered_set<NodeId> seen;
        for (auto const& proof : message.proofs) {
            if (proof.voter == 0 || !this->mCore.isAllowedNode(proof.voter))
                continue;
            if (!seen.insert(proof.voter).second)
                continue;
            auto publicKey = proof.voter == this->mCore.config.nodeId
                ? std::optional<std::array<std::uint8_t, 32>>(this->mCore.identity.publicKey)
                : this->mCore.publicKeyFor(proof.voter);
            if (!publicKey.has_value())
                continue;
            if (!verifyVote(message.term, message.leaderId, proof.signature, *publicKey))
                continue;
            if (this->mCore.config.quorum(seen.size()))
                return true;
        }
        return false;
    }

    void SyncControl::handleVoteRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.nodeId != conn->nodeId) {
            this->mCore.warnThrottled(
                "vote-ident:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected vote request with mismatched candidate from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        std::uint64_t ourSeq = this->localMaxSeq();
        SyncMessage response;
        response.nodeId = this->mCore.config.nodeId;
        bool granted = false;
        {
            std::lock_guard lock(this->mControlMutex);
            auto now = steadyMs();
            auto protectedWindow = static_cast<std::int64_t>(this->mCore.config.election.electionTimeoutMinMs);
            if (this->mIsLeader || (this->mLastLeaderContact != 0
                    && now - this->mLastLeaderContact < protectedWindow)) {
                this->mCore.warnThrottled(
                    "vote-active-leader:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected vote request while leader is active from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            if (message.term > this->mTerm && message.term - this->mTerm > kMaxTermJump) {
                this->mCore.warnThrottled(
                    "vote-term:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected vote request with excessive term jump from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            if (message.term > this->mTerm) {
                this->mTerm = message.term;
                this->mIsLeader = false;
                this->mLeaderId = 0;
                this->mVotedFor = 0;
                this->mVotes.clear();
                this->mVoteProofs.clear();
                this->mLeaderProofs.clear();
                this->mElectionDeadline = this->nextElectionDeadline();
            }
            response.term = this->mTerm;
            if (message.term == this->mTerm) {
                bool upToDate = message.valueA >= ourSeq;
                if ((this->mVotedFor == 0 || this->mVotedFor == message.nodeId) && upToDate) {
                    this->mVotedFor = message.nodeId;
                    this->mElectionDeadline = this->nextElectionDeadline();
                    response.flag = true;
                    granted = true;
                }
            }
            response.leaderId = this->mLeaderId;
        }
        if (granted)
            response.proofs.push_back(VoteProof{
                this->mCore.config.nodeId, signVote(response.term, message.nodeId, this->mCore.identity)
            });
        response.valueA = ourSeq;
        this->mLink->sendMessage(conn, MessageType::VoteResponse, response);
    }

    void SyncControl::handleVoteResponse(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.nodeId != conn->nodeId) {
            this->mCore.warnThrottled(
                "vote-resp-ident:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected vote response with mismatched identity from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        std::array<std::uint8_t, 64> voteSignature{};
        bool hasProof = false;
        for (auto const& proof : message.proofs) {
            if (proof.voter != conn->nodeId)
                continue;
            auto publicKey = this->mCore.publicKeyFor(proof.voter);
            if (!publicKey.has_value())
                continue;
            if (!verifyVote(message.term, this->mCore.config.nodeId, proof.signature, *publicKey))
                continue;
            voteSignature = proof.signature;
            hasProof = true;
            break;
        }
        if (message.flag && !hasProof) {
            this->mCore.warnThrottled(
                "vote-resp-proof:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected vote response without valid signed proof from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        auto live = this->liveNodes();
        std::vector<Task> tasks;
        {
            std::lock_guard lock(this->mControlMutex);
            if (message.term != this->mTerm) {
                this->mCore.warnThrottled(
                    "vote-resp-term:" + std::to_string(conn->nodeId),
                    "DatabaseSync ignored vote response with mismatched term from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            if (!this->mIsLeader && message.flag
                && this->mCore.config.findNode(conn->nodeId) != nullptr
                && conn->nodeId != this->mCore.config.nodeId) {
                this->mVotes.insert(conn->nodeId);
                this->mVoteProofs[conn->nodeId] = voteSignature;
                if (this->mCore.config.quorum(this->mVotes.size())) {
                    this->becomeLeaderLocked(live);
                    tasks.push_back(Task{ nullptr, MessageType::TreeUpdate, this->treeMessageLocked() });
                    tasks.push_back(Task{ nullptr, MessageType::Heartbeat, this->heartbeatMessageLocked() });
                }
            }
        }
        for (auto const& task : tasks)
            this->mLink->broadcast(task.type, task.message);
    }

    void SyncControl::handleHeartbeat(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.leaderId != message.nodeId || message.nodeId != conn->nodeId) {
            this->mCore.warnThrottled(
                "heartbeat-leader:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected heartbeat with mismatched leader identity from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        SyncMessage ack;
        NodeId previousLeader = 0;
        std::uint64_t seenTerm = 0;
        {
            std::lock_guard lock(this->mControlMutex);
            if (message.term < this->mTerm)
                return;
            if (message.term > this->mTerm && message.term - this->mTerm > kMaxTermJump) {
                this->mCore.warnThrottled(
                    "heartbeat-term:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected heartbeat with excessive term jump from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            if (!this->validLeaderProofsLocked(message)) {
                this->mCore.warnThrottled(
                    "heartbeat-proof:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected heartbeat without valid quorum proof from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            if (this->mIsLeader && message.term <= this->mTerm)
                return;
            previousLeader = this->mLeaderId;
            if (message.term > this->mTerm) {
                this->mTerm = message.term;
                this->mVotedFor = 0;
            }
            this->mIsLeader = false;
            this->mLeaderId = message.leaderId;
            this->mEpoch = message.epoch;
            this->mLastLeaderContact = steadyMs();
            this->mElectionDeadline = this->nextElectionDeadline();
            seenTerm = this->mTerm;
            ack.term = this->mTerm;
            ack.epoch = this->mEpoch;
            ack.leaderId = this->mLeaderId;
        }
        ack.nodeId = this->mCore.config.nodeId;
        if (previousLeader != message.leaderId)
            this->logLeaderChange(previousLeader, message.leaderId, seenTerm, false);
        this->mLink->sendMessage(conn, MessageType::HeartbeatAck, ack);
    }

    void SyncControl::handleTreeUpdate(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.leaderId != message.nodeId || message.leaderId != conn->nodeId) {
            this->mCore.warnThrottled(
                "tree-leader:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected tree update with mismatched leader identity from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        std::unique_lock lock(this->mControlMutex);
        if (message.term < this->mTerm)
            return;
        if (message.term > this->mTerm && message.term - this->mTerm > kMaxTermJump) {
            this->mCore.warnThrottled(
                "tree-term:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected tree update with excessive term jump from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        if (!this->validTreeEdgesLocked(message.tree, message.leaderId)) {
            this->mCore.warnThrottled(
                "tree-edges:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected tree update with invalid edges from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        if (!this->validLeaderProofsLocked(message)) {
            this->mCore.warnThrottled(
                "tree-proof:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected tree update without valid quorum proof from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        NodeId previousLeader = this->mLeaderId;
        if (message.term > this->mTerm) {
            this->mTerm = message.term;
            this->mVotedFor = 0;
        }
        this->mLeaderId = message.leaderId;
        this->mEpoch = message.epoch;
        this->mIsLeader = message.leaderId == this->mCore.config.nodeId;
        this->mLastLeaderContact = steadyMs();
        this->mTree = message.tree;

        std::unordered_map<NodeId, NodeId> parents;
        for (auto const& [node, parent] : message.tree)
            parents[node] = parent;

        if (this->mIsLeader) {
            this->mParent = 0;
        } else {
            auto it = parents.find(this->mCore.config.nodeId);
            this->mParent = it == parents.end() ? 0 : it->second;
        }
        this->mChildren.clear();
        for (auto const& [node, parent] : parents)
            if (parent == this->mCore.config.nodeId)
                this->mChildren.insert(node);
        this->mBackupParent = this->computeBackup(parents, this->mCore.config.nodeId, message.leaderId);
        this->mElectionDeadline = this->nextElectionDeadline();
        std::uint64_t seenTerm = this->mTerm;
        bool self = this->mIsLeader;
        lock.unlock();
        if (previousLeader != message.leaderId)
            this->logLeaderChange(previousLeader, message.leaderId, seenTerm, self);
    }

    void SyncControl::handleLeaseRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.origin != conn->nodeId) {
            this->mCore.warnThrottled(
                "lease-origin:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected lease request for foreign origin from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        std::uint64_t grantedEpoch = 0;
        bool leader = false;
        {
            std::lock_guard lock(this->mControlMutex);
            leader = this->mIsLeader;
            if (leader) {
                auto& current = this->mLeaseEpoch[message.origin];
                current = std::max(current + 1, this->mTerm);
                grantedEpoch = current;
            }
        }
        if (!leader) {
            SyncMessage redirect;
            {
                std::lock_guard lock(this->mControlMutex);
                redirect.term = this->mTerm;
                redirect.leaderId = this->mLeaderId;
            }
            redirect.nodeId = this->mCore.config.nodeId;
            this->mLink->sendMessage(conn, MessageType::Redirect, redirect);
            return;
        }

        SyncMessage grant;
        grant.term = message.term;
        grant.origin = message.origin;
        grant.valueA = message.valueA;
        grant.valueB = grantedEpoch;
        grant.nodeId = this->mCore.config.nodeId;
        grant.leaderId = this->mCore.config.nodeId;
        this->mLink->sendMessage(conn, MessageType::LeaseGrant, grant);
    }

    void SyncControl::handleLeaseGrant(SyncMessage const& message) {
        (void)message;
    }

    void SyncControl::requestLease() {
        NodeId leader = 0;
        SyncMessage request;
        request.nodeId = this->mCore.config.nodeId;
        request.origin = this->mCore.config.nodeId;
        request.valueA = 0;
        bool selfLeader = false;
        {
            std::lock_guard lock(this->mControlMutex);
            selfLeader = this->mIsLeader;
            if (selfLeader) {
                auto& current = this->mLeaseEpoch[this->mCore.config.nodeId];
                current = std::max(current + 1, this->mTerm);
            }
            request.term = this->mTerm;
            request.leaderId = this->mLeaderId;
            leader = this->mLeaderId;
        }
        if (selfLeader || leader == 0)
            return;
        auto conn = this->mLink->connectionFor(leader);
        if (conn)
            this->mLink->sendMessage(conn, MessageType::LeaseRequest, request);
        else
            this->mLink->broadcast(MessageType::LeaseRequest, request);
    }

    void SyncControl::recordOnlineConnections(
        std::vector<std::shared_ptr<Connection>> const& conns, std::int64_t now
    ) {
        std::lock_guard lock(this->mControlMutex);
        for (auto const& conn : conns)
            if (conn && conn->alive && conn->ready)
                this->mLastOnlineAt[conn->nodeId] = now;
    }

    std::unordered_map<NodeId, std::int64_t> SyncControl::lastOnlineSnapshot() {
        std::lock_guard lock(this->mControlMutex);
        return this->mLastOnlineAt;
    }

    SyncControl::Presence SyncControl::clusterPresence() {
        Presence presence;
        auto conns = this->mLink ? this->mLink->connectionSnapshot()
                                 : std::vector<std::shared_ptr<Connection>>{};
        for (auto const& node : this->mCore.config.nodes) {
            if (node.id == this->mCore.config.nodeId)
                continue;
            bool online = false;
            for (auto const& conn : conns)
                if (conn && conn->nodeId == node.id && conn->alive)
                    online = true;
            if (online)
                presence.online += 1;
            else
                presence.offline.push_back(node.id);
        }
        return presence;
    }

    std::string SyncControl::onlineText() {
        auto presence = this->clusterPresence();
        auto total = this->mCore.config.nodes.empty() ? std::size_t{ 1 } : this->mCore.config.nodes.size();
        std::string text = std::to_string(presence.online) + "/" + std::to_string(total);
        if (!presence.offline.empty()) {
            text += " (offline:";
            for (auto id : presence.offline)
                text += " " + std::to_string(id);
            text += ")";
        }
        return text;
    }

    void SyncControl::logLeaderChange(NodeId previous, NodeId current, std::uint64_t term, bool self) {
        std::string message = previous == 0
            ? "DatabaseSync discovered leader node " + std::to_string(current)
            : "DatabaseSync leader changed from node " + std::to_string(previous)
                + " to node " + std::to_string(current);
        message += " at term " + std::to_string(term);
        if (self)
            message += " (self)";
        message += ", " + this->onlineText() + " nodes online";
        this->mCore.runtime.logInfo(message);
    }

    void SyncControl::logClusterProbe() {
        NodeId leader = 0;
        NodeId parent = 0;
        std::uint64_t term = 0;
        std::uint64_t epoch = 0;
        bool leaderSelf = false;
        {
            std::lock_guard lock(this->mControlMutex);
            leader = this->mLeaderId;
            parent = this->mParent;
            term = this->mTerm;
            epoch = this->mEpoch;
            leaderSelf = this->mIsLeader;
        }
        auto presence = this->clusterPresence();
        auto total = this->mCore.config.nodes.empty() ? std::size_t{ 1 } : this->mCore.config.nodes.size();
        std::string message = "DatabaseSync cluster probe: "
            + std::to_string(presence.online) + "/" + std::to_string(total)
            + " nodes online, role=" + (leaderSelf ? "leader" : (leader == 0 ? "electing" : "follower"))
            + ", leader=" + (leader == 0 ? "none" : "node " + std::to_string(leader))
            + ", term=" + std::to_string(term) + ", epoch=" + std::to_string(epoch);
        if (parent != 0)
            message += ", parent=node " + std::to_string(parent);
        if (!presence.offline.empty()) {
            message += ", offline=[";
            for (std::size_t i = 0; i < presence.offline.size(); ++i) {
                if (i > 0)
                    message += ", ";
                message += std::to_string(presence.offline[i]);
            }
            message += "]";
        }
        this->mCore.runtime.logInfo(message);
    }

    std::vector<std::pair<NodeId, NodeId>> SyncControl::treeSnapshot() {
        std::lock_guard lock(this->mControlMutex);
        return this->mTree;
    }

    void SyncControl::neighborNodes(NodeId& parent, NodeId& backup, std::unordered_set<NodeId>& children) {
        std::lock_guard lock(this->mControlMutex);
        parent = this->mParent;
        backup = this->mBackupParent;
        children = this->mChildren;
    }
}
