#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncRandom.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/SyncSource.h"
#include "LOICollectionA/data/sync/internal/SyncControl.h"
#include "LOICollectionA/data/sync/internal/SyncLink.h"

namespace LOICollection::data::sync::service_detail {
    namespace {
        std::map<OriginId, Seq> minApplied(std::map<OriginId, Seq> const& base, std::map<OriginId, Seq> const& other) {
            std::map<OriginId, Seq> out = base;
            for (auto const& [origin, seq] : other) {
                auto it = out.find(origin);
                if (it == out.end())
                    out.emplace(origin, 0);
                else
                    it->second = std::min(it->second, seq);
            }
            for (auto const& [origin, seq] : base) {
                if (other.find(origin) == other.end()) {
                    (void)seq;
                    out[origin] = 0;
                }
            }
            return out;
        }

        std::map<OriginId, Seq> pairsToMap(std::vector<std::pair<OriginId, Seq>> const& pairs) {
            std::map<OriginId, Seq> out;
            for (auto const& [origin, seq] : pairs)
                if (origin != 0)
                    out[origin] = seq;
            return out;
        }

        std::vector<std::pair<OriginId, Seq>> mapToPairs(std::map<OriginId, Seq> const& map) {
            std::vector<std::pair<OriginId, Seq>> out;
            out.reserve(map.size());
            for (auto const& [origin, seq] : map)
                out.emplace_back(origin, seq);
            return out;
        }

        std::string identityPayload(NodeId node, std::array<std::uint8_t, 32> const& publicKey) {
            std::string out = "LOI-SYNC-IDENTITY-V2";
            for (int shift = 56; shift >= 0; shift -= 8)
                out.push_back(static_cast<char>((node >> shift) & 0xff));
            out.append(reinterpret_cast<char const*>(publicKey.data()), publicKey.size());
            return out;
        }

        bool isZeroKey(std::array<std::uint8_t, 32> const& key) {
            for (auto byte : key)
                if (byte != 0)
                    return false;
            return true;
        }
    }

    SyncControl::SyncControl(SyncCore& core) : mCore(core) {}

    void SyncControl::bind(SyncLink& link) {
        this->mLink = &link;
    }

    bool SyncControl::fenceEnabled() const noexcept {
        auto const& mode = this->mCore.config.playerFence.mode;
        return mode == "Quorum" || mode == "BestEffort";
    }

    void SyncControl::reset() {
        std::lock_guard lock(this->mControlMutex);
        this->mTerm = 0;
        this->mVotedFor = 0;
        this->mLeaderId = 0;
        this->mEpoch = 0;
        this->mIsLeader = false;
        this->mTempParent = 0;
        this->mTempChildren.clear();
        this->mLastLeaderContact = 0;
        this->mLastHeartbeat = 0;
        this->mHeartbeatSeq = 0;
        this->mTrimAdvice.clear();
        this->mNextTrimAdvice.clear();
        this->mHeartbeatAggs.clear();
        this->mHeartbeatAcks.clear();
        this->mVotes.clear();
        this->mVoteProofs.clear();
        this->mLeaderProofs.clear();
        this->mLastOnlineAt.clear();
        this->mFenceCounter = 0;
        this->mFenceRequests.clear();
        this->mFenceWaits.clear();
        this->mFenceReady.clear();
        this->mFences.clear();
        this->loadFencesLocked();
        this->mIdentityAnnounces.clear();
        this->mSelfAnnounce = SyncMessage{};
        if (!isZeroKey(this->mCore.identity.publicKey)) {
            this->mSelfAnnounce.nodeId = this->mCore.config.nodeId;
            this->mSelfAnnounce.sourceNode = this->mCore.config.nodeId;
            this->mSelfAnnounce.hash = this->mCore.identity.publicKey;
            this->mSelfAnnounce.signature = SyncCrypto::sign(
                identityPayload(this->mSelfAnnounce.nodeId, this->mSelfAnnounce.hash),
                this->mCore.identity.secretKey
            );
            this->mIdentityAnnounces.emplace(this->mCore.config.nodeId, this->mSelfAnnounce);
        }
        this->mStartedAt = this->mCore.nowMs();
        this->mLeaderSince = 0;
        this->mElectionDeadline = this->nextElectionDeadline();
    }

    std::int64_t SyncControl::nextElectionDeadline() {
        auto minMs = this->mCore.config.election.electionTimeoutMinMs;
        auto maxMs = this->mCore.config.election.electionTimeoutMaxMs;
        auto now = this->mCore.nowMs();
        if (maxMs <= minMs)
            return now + minMs;
        auto span = static_cast<std::uint64_t>(maxMs - minMs) + 1;
        auto offset = static_cast<int>(this->mCore.random().nextU64() % span);
        return now + minMs + offset;
    }

    std::uint64_t SyncControl::localMaxSeq() {
        std::uint64_t maxSeq = 0;
        for (auto* dataset : this->mCore.runtime.datasets()) {
            if (!dataset)
                continue;
            std::lock_guard lock(dataset->mutex);
            maxSeq = std::max(maxSeq, dataset->lastSeq);
        }
        return maxSeq;
    }

    std::unordered_set<NodeId> SyncControl::liveNodes() {
        std::unordered_set<NodeId> live;
        if (this->mLink) {
            for (auto const& conn : this->mLink->connectionSnapshot())
                if (conn && conn->alive.load() && conn->ready.load())
                    live.insert(conn->nodeId);
        }
        live.insert(this->mCore.config.nodeId);
        return live;
    }

    std::map<OriginId, Seq> SyncControl::localAppliedMinLocked() {
        std::map<OriginId, Seq> out;
        for (auto dataset : this->mCore.runtime.datasets()) {
            if (!dataset)
                continue;
            auto source = this->mCore.sourceFor(*dataset);
            if (!source)
                continue;
            auto applied = source->listApplied(*dataset);
            if (!applied.has_value())
                continue;
            for (auto const& [origin, seq] : *applied) {
                if (origin == 0)
                    continue;
                auto it = out.find(origin);
                if (it == out.end())
                    out.emplace(origin, seq);
                else
                    it->second = std::min(it->second, seq);
            }
        }
        return out;
    }

    void SyncControl::becomeLeaderLocked() {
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
        this->mLastHeartbeat = this->mCore.nowMs();
        this->mLastLeaderContact = this->mLastHeartbeat;
        this->mLeaderSince = this->mLastHeartbeat;
        this->mLastOnlineAt.clear();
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

    SyncMessage SyncControl::heartbeatMessageLocked() const {
        SyncMessage message;
        message.term = this->mTerm;
        message.epoch = this->mEpoch;
        message.nodeId = this->mCore.config.nodeId;
        message.leaderId = this->mCore.config.nodeId;
        message.valueA = this->mHeartbeatSeq;
        message.proofs = this->mLeaderProofs;
        message.applied = mapToPairs(this->mTrimAdvice);
        return message;
    }

    std::vector<Task> SyncControl::tick(std::int64_t now) {
        std::vector<Task> tasks;
        std::lock_guard lock(this->mControlMutex);

        if (this->mLink) {
            auto parent = this->mCore.topology.parentOf(this->mCore.config.nodeId);
            if (parent.has_value() && this->mLink->connectionFor(*parent))
                this->mTempParent = 0;
        }

        for (auto it = this->mHeartbeatAggs.begin(); it != this->mHeartbeatAggs.end();) {
            auto& agg = it->second;
            if (!agg.replied && now >= agg.deadline) {
                agg.replied = true;
                if (agg.upstream != 0 && agg.upstream != this->mCore.config.nodeId) {
                    SyncMessage ack;
                    ack.term = this->mTerm;
                    ack.epoch = this->mEpoch;
                    ack.leaderId = this->mLeaderId;
                    ack.nodeId = this->mCore.config.nodeId;
                    ack.valueA = it->first;
                    ack.applied = mapToPairs(agg.merged);
                    tasks.push_back(Task{ {}, agg.upstream, MessageType::HeartbeatAck, std::move(ack) });
                }
            }
            if (now >= agg.deadline + 5000)
                it = this->mHeartbeatAggs.erase(it);
            else
                ++it;
        }

        for (auto it = this->mFenceRequests.begin(); it != this->mFenceRequests.end();) {
            if (now >= it->second.deadline)
                it = this->mFenceRequests.erase(it);
            else
                ++it;
        }

        for (auto it = this->mFenceWaits.begin(); it != this->mFenceWaits.end();) {
            auto& wait = it->second;
            if (wait.fence == 0) {
                if (now >= wait.deadline) {
                    if (this->mLeaderId != 0 && this->mLeaderId != this->mCore.config.nodeId && this->mLink) {
                        SyncMessage request;
                        request.term = this->mTerm;
                        request.nodeId = this->mCore.config.nodeId;
                        request.text = it->first;
                        request.flag = true;
                        this->mLink->sendRouted(this->mLeaderId, MessageType::FencePrepare, request);
                        wait.deadline = now + 300;
                    }
                }
                ++it;
                continue;
            }
            if (now >= wait.deadline) {
                this->mCore.runtime.recordFenceTimeout();
                it = this->mFenceWaits.erase(it);
                continue;
            }
            auto applied = this->localAppliedMinLocked();
            bool ready = true;
            for (auto const& [origin, seq] : wait.watermark) {
                auto found = applied.find(origin);
                if (found == applied.end() || found->second < seq) {
                    ready = false;
                    break;
                }
            }
            if (ready) {
                this->mFenceReady.insert(it->first);
                this->mCore.runtime.recordFenceAcquired();
                it = this->mFenceWaits.erase(it);
                continue;
            }
            ++it;
        }

        for (auto it = this->mHeartbeatAcks.begin(); it != this->mHeartbeatAcks.end();) {
            if (it->first + 4 < this->mHeartbeatSeq)
                it = this->mHeartbeatAcks.erase(it);
            else
                ++it;
        }

        if (this->mIsLeader) {
            if (now - this->mLastHeartbeat >= this->mCore.config.election.heartbeatMs) {
                auto previous = this->mHeartbeatAcks.find(this->mHeartbeatSeq);
                auto merged = this->localAppliedMinLocked();
                if (previous != this->mHeartbeatAcks.end()) {
                    for (auto const& [node, applied] : previous->second) {
                        (void)node;
                        merged = minApplied(merged, applied);
                    }
                }
                auto graceMinutes = this->mCore.config.journal.offlineGraceMinutes;
                auto graceMs = static_cast<std::int64_t>(graceMinutes) * 60000;
                for (auto const& node : this->mCore.config.nodes) {
                    if (node.id == this->mCore.config.nodeId)
                        continue;
                    if (previous != this->mHeartbeatAcks.end()
                        && previous->second.contains(node.id))
                        continue;
                    bool participating = true;
                    if (graceMs > 0) {
                        auto online = this->mLastOnlineAt.find(node.id);
                        auto defaultSeen = std::max(this->mStartedAt, this->mLeaderSince);
                        auto lastSeen = online != this->mLastOnlineAt.end()
                            ? online->second : defaultSeen;
                        participating = now - lastSeen <= graceMs;
                    }
                    if (participating)
                        for (auto& [origin, seq] : merged) {
                            (void)origin;
                            seq = 0;
                        }
                }
                this->mTrimAdvice = std::move(merged);
                this->mHeartbeatSeq += 1;
                this->mLastHeartbeat = now;
                this->mLastLeaderContact = now;
                tasks.push_back(Task{ {}, 0, MessageType::Heartbeat, this->heartbeatMessageLocked() });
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
                this->becomeLeaderLocked();
                tasks.push_back(Task{ {}, 0, MessageType::Heartbeat, this->heartbeatMessageLocked() });
            } else {
                SyncMessage request;
                request.term = this->mTerm;
                request.nodeId = this->mCore.config.nodeId;
                request.leaderId = 0;
                request.valueA = this->localMaxSeq();
                tasks.push_back(Task{ {}, 0, MessageType::VoteRequest, request });
            }
        }
        return tasks;
    }

    std::int64_t SyncControl::nextDeadline(std::int64_t) {
        std::lock_guard lock(this->mControlMutex);
        if (this->mIsLeader)
            return this->mLastHeartbeat + this->mCore.config.election.heartbeatMs;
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

    NodeId SyncControl::temporaryParent() {
        std::lock_guard lock(this->mControlMutex);
        return this->mTempParent;
    }

    std::unordered_map<OriginId, Seq> SyncControl::trimAdvice() {
        std::lock_guard lock(this->mControlMutex);
        return {this->mTrimAdvice.begin(), this->mTrimAdvice.end()};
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

    SyncMessage SyncControl::spineAttachMessage() {
        SyncMessage attach;
        std::lock_guard lock(this->mControlMutex);
        attach.term = this->mTerm;
        attach.nodeId = this->mCore.config.nodeId;
        attach.leaderId = this->mLeaderId;
        return attach;
    }

    std::vector<Task> SyncControl::connectionReadyTasks() {
        std::lock_guard lock(this->mControlMutex);
        std::vector<Task> tasks;
        for (auto const& [node, announce] : this->mIdentityAnnounces) {
            (void)node;
            tasks.push_back(Task{ {}, 0, MessageType::IdentityAnnounce, announce });
        }
        if (this->mIsLeader)
            tasks.push_back(Task{ {}, 0, MessageType::Heartbeat, this->heartbeatMessageLocked() });
        return tasks;
    }

    void SyncControl::announceSelf() {
        if (!this->mLink)
            return;
        SyncMessage announce;
        {
            std::lock_guard lock(this->mControlMutex);
            if (this->mSelfAnnounce.nodeId == 0)
                return;
            announce = this->mSelfAnnounce;
        }
        this->mLink->broadcast(MessageType::IdentityAnnounce, announce);
    }

    void SyncControl::handleIdentityAnnounce(
        std::shared_ptr<Connection> const& conn, SyncMessage const& message
    ) {
        (void)conn;
        auto node = message.nodeId;
        if (node == 0 || !this->mCore.isAllowedNode(node) || isZeroKey(message.hash))
            return;
        auto const publicKey = message.hash;
        bool configured = false;
        if (auto nodeCfg = this->mCore.config.findNode(node); nodeCfg && !nodeCfg->publicKey.empty()) {
            auto expected = SyncCrypto::fromHex32(nodeCfg->publicKey);
            if (!expected.has_value() || *expected != publicKey) {
                this->mCore.runtime.recordVerifyFailure();
                this->mCore.warnThrottled(
                    "identity-mismatch:" + std::to_string(node),
                    "DatabaseSync rejected identity announcement for node " + std::to_string(node)
                );
                return;
            }
            configured = true;
        }
        if (!SyncCrypto::verify(message.signature, identityPayload(node, publicKey), publicKey)) {
            this->mCore.runtime.recordVerifyFailure();
            this->mCore.warnThrottled(
                "identity-sig:" + std::to_string(node),
                "DatabaseSync rejected identity announcement with invalid signature for node "
                + std::to_string(node)
            );
            return;
        }
        {
            std::lock_guard lock(this->mControlMutex);
            auto it = this->mIdentityAnnounces.find(node);
            if (it != this->mIdentityAnnounces.end()) {
                if (it->second.hash == publicKey)
                    return;
                this->mCore.runtime.recordVerifyFailure();
                this->mCore.warnThrottled(
                    "identity-conflict:" + std::to_string(node),
                    "DatabaseSync rejected conflicting identity announcement for node "
                    + std::to_string(node)
                );
                return;
            }
        }
        if (!configured
            && !this->mCore.trustStore.verifyOrPin(
                node, publicKey, this->mCore.config.trustOnFirstUse, true
            )) {
            this->mCore.runtime.recordVerifyFailure();
            this->mCore.warnThrottled(
                "identity-pin:" + std::to_string(node),
                "DatabaseSync rejected identity announcement conflicting with pinned key for node "
                + std::to_string(node)
            );
            return;
        }
        bool learned = false;
        {
            std::lock_guard lock(this->mControlMutex);
            if (!this->mIdentityAnnounces.contains(node)) {
                this->mIdentityAnnounces.emplace(node, message);
                learned = true;
            }
        }
        if (!learned)
            return;
        this->mCore.runtime.logInfo(
            "DatabaseSync learned public key for node " + std::to_string(node)
        );
        if (message.ttl <= 1 && message.targetNode != 0 && this->mLink)
            this->mLink->broadcast(MessageType::IdentityAnnounce, message);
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

    void SyncControl::handleReady(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.sourceNode == 0 || message.sourceNode != message.nodeId || !this->mCore.isAllowedNode(message.nodeId)) {
            this->mCore.warnThrottled(
                "ready-ident:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected ready without matching identity from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        NodeId previousLeader = 0;
        std::uint64_t seenTerm = 0;
        {
            std::lock_guard lock(this->mControlMutex);
            if (message.term > this->mTerm) {
                this->mTerm = message.term;
                this->mVotedFor = 0;
                this->mIsLeader = false;
                this->mVotes.clear();
                this->mVoteProofs.clear();
                this->mLeaderProofs.clear();
                this->mElectionDeadline = this->nextElectionDeadline();
            }
            if (!this->mIsLeader && message.leaderId != 0 && message.leaderId != this->mCore.config.nodeId
                && message.term >= this->mTerm && message.leaderId != this->mLeaderId) {
                previousLeader = this->mLeaderId;
                this->mLeaderId = message.leaderId;
                this->mEpoch = message.epoch;
                this->mLastLeaderContact = this->mCore.nowMs();
                seenTerm = this->mTerm;
            }
        }
        if (previousLeader != message.leaderId && message.leaderId != 0)
            this->logLeaderChange(previousLeader, message.leaderId, seenTerm, false);
    }

    void SyncControl::handleVoteRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.sourceNode == 0 || message.sourceNode != message.nodeId
            || !this->mCore.isAllowedNode(message.nodeId)) {
            this->mCore.warnThrottled(
                "vote-ident:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected vote request with mismatched candidate from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        SyncMessage response;
        response.nodeId = this->mCore.config.nodeId;
        bool granted = false;
        {
            std::lock_guard lock(this->mControlMutex);
            std::uint64_t ourSeq = this->localMaxSeq();
            auto now = this->mCore.nowMs();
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
                this->stepDownLocked(message.term);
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
            response.valueA = ourSeq;
        }
        if (granted)
            response.proofs.push_back(VoteProof{
                this->mCore.config.nodeId, signVote(response.term, message.nodeId, this->mCore.identity)
            });
        if (this->mLink)
            this->mLink->sendRouted(message.nodeId, MessageType::VoteResponse, response);
    }

    void SyncControl::handleVoteResponse(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.sourceNode == 0 || message.sourceNode != message.nodeId
            || !this->mCore.isAllowedNode(message.nodeId)) {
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
            if (proof.voter != message.sourceNode)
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
                "vote-resp-proof:" + std::to_string(message.sourceNode),
                "DatabaseSync rejected vote response without valid signed proof from node "
                + std::to_string(message.sourceNode)
            );
            return;
        }
        std::vector<Task> tasks;
        {
            std::lock_guard lock(this->mControlMutex);
            if (message.term > this->mTerm) {
                if (this->mIsLeader)
                    return;
                if (message.term - this->mTerm > kMaxTermJump) {
                    this->mCore.warnThrottled(
                        "vote-resp-term:" + std::to_string(message.sourceNode),
                        "DatabaseSync ignored vote response with excessive term jump from node "
                        + std::to_string(message.sourceNode)
                    );
                    return;
                }
                this->stepDownLocked(message.term);
                return;
            }
            if (message.term != this->mTerm) {
                this->mCore.warnThrottled(
                    "vote-resp-term:" + std::to_string(message.sourceNode),
                    "DatabaseSync ignored vote response with mismatched term from node "
                    + std::to_string(message.sourceNode)
                );
                return;
            }
            if (!this->mIsLeader && message.flag && this->mCore.isAllowedNode(message.sourceNode)) {
                this->mVotes.insert(message.sourceNode);
                this->mVoteProofs[message.sourceNode] = voteSignature;
                if (this->mCore.config.quorum(this->mVotes.size())) {
                    this->becomeLeaderLocked();
                    tasks.push_back(Task{ {}, 0, MessageType::Heartbeat, this->heartbeatMessageLocked() });
                }
            }
        }
        for (auto const& task : tasks)
            if (this->mLink)
                this->mLink->broadcast(task.type, task.message);
    }

    void SyncControl::handleHeartbeat(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.sourceNode == 0 || message.nodeId != message.sourceNode
            || message.leaderId != message.sourceNode || !this->mCore.isAllowedNode(message.sourceNode)) {
            this->mCore.warnThrottled(
                "heartbeat-leader:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected heartbeat with mismatched leader identity from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        NodeId previousLeader = 0;
        std::uint64_t seenTerm = 0;
        bool self = false;
        {
            std::lock_guard lock(this->mControlMutex);
            if (message.term < this->mTerm)
                return;
            if (!this->validLeaderProofsLocked(message)) {
                this->mCore.warnThrottled(
                    "heartbeat-proof:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected heartbeat without valid quorum proof from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            if (this->mIsLeader && message.term == this->mTerm)
                return;
            previousLeader = this->mLeaderId;
            if (message.term > this->mTerm) {
                this->mTerm = message.term;
                this->mVotedFor = 0;
            }
            this->mIsLeader = false;
            this->mLeaderId = message.leaderId;
            this->mEpoch = message.epoch;
            this->mLastLeaderContact = this->mCore.nowMs();
            this->mElectionDeadline = this->nextElectionDeadline();
            this->mTrimAdvice.clear();
            for (auto const& [origin, seq] : message.applied)
                if (this->mCore.isAllowedNode(origin))
                    this->mTrimAdvice[origin] = seq;
            seenTerm = this->mTerm;
            self = false;
            auto seq = message.valueA;
            if (auto existing = this->mHeartbeatAggs.find(seq);
                existing != this->mHeartbeatAggs.end() && existing->second.term != message.term) {
                this->mHeartbeatAggs.erase(existing);
            }
            if (!this->mHeartbeatAggs.contains(seq)) {
                HeartbeatAgg agg;
                agg.upstream = conn->nodeId;
                agg.term = message.term;
                agg.deadline = this->mCore.nowMs() + std::max(1, std::min(100, this->mCore.config.election.heartbeatMs / 4));
                agg.merged = this->localAppliedMinLocked();
                this->mHeartbeatAggs.emplace(seq, std::move(agg));
            }
        }
        if (previousLeader != message.leaderId)
            this->logLeaderChange(previousLeader, message.leaderId, seenTerm, self);
    }

    void SyncControl::handleHeartbeatAck(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.sourceNode == 0 || message.nodeId == 0
            || !this->mCore.isAllowedNode(message.sourceNode)
            || !this->mCore.isAllowedNode(message.nodeId)) {
            this->mCore.warnThrottled(
                "heartbeat-ack-ident:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected heartbeat ack with invalid identity from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        std::map<OriginId, Seq> applied;
        for (auto const& [origin, value] : message.applied)
            if (this->mCore.isAllowedNode(origin))
                applied[origin] = value;
        SyncMessage forwarded;
        NodeId upstream = 0;
        {
            std::lock_guard lock(this->mControlMutex);
            if (message.term != this->mTerm)
                return;
            auto seq = message.valueA;
            if (this->mIsLeader) {
                if (seq == 0 || seq > this->mHeartbeatSeq)
                    return;
                this->mLastOnlineAt[message.nodeId] = this->mCore.nowMs();
                this->mHeartbeatAcks[seq][message.nodeId] = std::move(applied);
                return;
            }
            auto agg = this->mHeartbeatAggs.find(seq);
            if (agg == this->mHeartbeatAggs.end())
                return;
            upstream = agg->second.upstream;
            if (upstream == 0 || upstream == message.sourceNode
                || upstream == this->mCore.config.nodeId)
                return;
            forwarded = message;
            forwarded.applied = mapToPairs(applied);
        }
        if (this->mLink)
            this->mLink->sendRouted(upstream, MessageType::HeartbeatAck, forwarded);
    }

    void SyncControl::handleSpineAttach(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.sourceNode == 0 || message.sourceNode != message.nodeId
            || !this->mCore.isAllowedNode(message.nodeId)) {
            this->mCore.warnThrottled(
                "spine-attach:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected spine attach with invalid identity from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        bool accepted = false;
        {
            std::lock_guard lock(this->mControlMutex);
            if (message.term < this->mTerm)
                return;
            this->mTempChildren.insert(message.nodeId);
            accepted = true;
        }
        if (!accepted || !this->mLink)
            return;
        SyncMessage ack;
        ack.term = message.term;
        ack.nodeId = this->mCore.config.nodeId;
        ack.leaderId = this->mLeaderId;
        ack.valueA = message.valueA;
        ack.flag = true;
        this->mLink->sendReply(conn, MessageType::SpineAck, ack, message);
    }

    void SyncControl::handleSpineAck(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (message.sourceNode == 0 || message.nodeId != message.sourceNode
            || !this->mCore.isAllowedNode(message.nodeId)) {
            this->mCore.warnThrottled(
                "spine-ack:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected spine ack with invalid identity from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        if (!message.flag)
            return;
        std::lock_guard lock(this->mControlMutex);
        if (message.term < this->mTerm)
            return;
        this->mTempParent = message.nodeId;
    }

    void SyncControl::requestFence(std::string const& xuid) {
        if (!this->fenceEnabled() || xuid.empty() || !this->mLink)
            return;
        auto now = this->mCore.nowMs();
        std::lock_guard lock(this->mControlMutex);
        if (this->mFences.contains(xuid)) {
            auto const& [fence, holder] = this->mFences[xuid];
            if (holder == this->mCore.config.nodeId && fence != 0) {
                this->mFenceReady.insert(xuid);
                return;
            }
        }
        if (this->mFenceWaits.contains(xuid))
            return;
        if (!this->mIsLeader) {
            FenceWait wait;
            wait.deadline = now;
            this->mFenceWaits.emplace(xuid, wait);
            if (this->mLeaderId != 0 && this->mLeaderId != this->mCore.config.nodeId) {
                SyncMessage request;
                request.term = this->mTerm;
                request.nodeId = this->mCore.config.nodeId;
                request.text = xuid;
                request.flag = true;
                this->mLink->sendRouted(this->mLeaderId, MessageType::FencePrepare, request);
            }
            return;
        }
        std::uint32_t counter = this->mFenceCounter + 1;
        if (counter == 0) {
            this->mCore.runtime.logWarn("DatabaseSync fence counter exhausted in current term");
            this->mCore.runtime.recordFenceRejected();
            return;
        }
        this->mFenceCounter = counter;
        std::uint64_t fence = (this->mTerm << 32) | static_cast<std::uint64_t>(counter);
        NodeId holder = this->mCore.config.nodeId;
        this->persistFenceLocked(xuid, fence, holder);
        if (this->mCore.config.playerFence.mode == "BestEffort") {
            SyncMessage grant;
            grant.term = this->mTerm;
            grant.leaderId = this->mCore.config.nodeId;
            grant.nodeId = this->mCore.config.nodeId;
            grant.origin = holder;
            grant.text = xuid;
            grant.valueA = fence;
            grant.valueB = this->mTerm;
            grant.flag = false;
            grant.applied = mapToPairs(this->localAppliedMinLocked());
            this->mLink->broadcast(MessageType::FenceGrant, grant);
            FenceWait wait;
            wait.fence = fence;
            wait.watermark = pairsToMap(grant.applied);
            wait.deadline = now + std::max(1, this->mCore.config.playerFence.timeoutMs);
            this->mFenceWaits.emplace(xuid, std::move(wait));
            return;
        }
        FenceRequest request;
        request.holder = holder;
        request.fence = fence;
        request.term = this->mTerm;
        request.deadline = now + std::max(1, this->mCore.config.playerFence.timeoutMs);
        request.promises.insert(this->mCore.config.nodeId);
        request.watermark = this->localAppliedMinLocked();
        this->mFenceRequests.emplace(xuid, std::move(request));
        SyncMessage prepare;
        prepare.term = this->mTerm;
        prepare.nodeId = this->mCore.config.nodeId;
        prepare.origin = holder;
        prepare.text = xuid;
        prepare.valueA = fence;
        prepare.valueB = this->mTerm;
        prepare.flag = false;
        this->mLink->broadcast(MessageType::FencePrepare, prepare);
    }

    void SyncControl::replyFenceLocked(
        std::shared_ptr<Connection> const& conn, SyncMessage const& request,
        std::vector<Task>& tasks, bool granted, std::uint64_t fence,
        std::map<OriginId, Seq> watermark
    ) {
        (void)conn;
        SyncMessage response;
        response.term = this->mTerm;
        response.leaderId = this->mLeaderId;
        response.nodeId = this->mCore.config.nodeId;
        response.origin = request.origin;
        response.text = request.text;
        response.valueA = fence;
        response.valueB = request.valueB;
        response.flag = granted;
        response.applied = mapToPairs(watermark);
        tasks.push_back(Task{ {}, request.sourceNode, MessageType::FencePromise, std::move(response) });
    }

    void SyncControl::handleFencePrepare(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (!this->fenceEnabled())
            return;
        if (message.sourceNode == 0 || message.sourceNode != message.nodeId
            || !this->mCore.isAllowedNode(message.nodeId)) {
            this->mCore.warnThrottled(
                "fence-prepare:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected fence prepare with invalid identity from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        if (message.text.empty() || message.text.size() > 128)
            return;
        if (message.flag) {
            if (!this->mLink)
                return;
            std::uint64_t fence = 0;
            NodeId holder = message.nodeId;
            bool start = false;
            {
                std::lock_guard lock(this->mControlMutex);
                if (!this->mIsLeader) {
                    SyncMessage reject;
                    reject.term = this->mTerm;
                    reject.leaderId = this->mLeaderId;
                    reject.nodeId = this->mCore.config.nodeId;
                    reject.text = message.text;
                    reject.flag = false;
                    this->mLink->sendRouted(message.nodeId, MessageType::FenceGrant, reject);
                    return;
                }
                auto now = this->mCore.nowMs();
                std::uint32_t counter = this->mFenceCounter + 1;
                if (counter == 0)
                    return;
                this->mFenceCounter = counter;
                fence = (this->mTerm << 32) | static_cast<std::uint64_t>(counter);
                FenceRequest request;
                request.holder = holder;
                request.fence = fence;
                request.term = this->mTerm;
                request.deadline = now + std::max(1, this->mCore.config.playerFence.timeoutMs);
                request.promises.insert(this->mCore.config.nodeId);
                request.watermark = this->localAppliedMinLocked();
                this->mFenceRequests[message.text] = std::move(request);
                this->persistFenceLocked(message.text, fence, holder);
                start = true;
                if (this->mCore.config.playerFence.mode == "BestEffort") {
                    SyncMessage grant;
                    grant.term = this->mTerm;
                    grant.leaderId = this->mCore.config.nodeId;
                    grant.nodeId = this->mCore.config.nodeId;
                    grant.origin = holder;
                    grant.text = message.text;
                    grant.valueA = fence;
                    grant.valueB = this->mTerm;
                    grant.flag = false;
                    grant.applied = mapToPairs(this->localAppliedMinLocked());
                    this->mFenceRequests.erase(message.text);
                    this->mLink->broadcast(MessageType::FenceGrant, grant);
                    start = false;
                }
            }
            if (start) {
                SyncMessage prepare;
                prepare.term = this->mTerm;
                prepare.nodeId = this->mCore.config.nodeId;
                prepare.origin = holder;
                prepare.text = message.text;
                prepare.valueA = fence;
                prepare.valueB = this->mTerm;
                prepare.flag = false;
                this->mLink->broadcast(MessageType::FencePrepare, prepare);
            }
            return;
        }
        if (message.valueA == 0 || !this->mCore.isAllowedNode(message.origin))
            return;
        SyncMessage promise;
        promise.term = this->mTerm;
        promise.nodeId = this->mCore.config.nodeId;
        promise.origin = message.origin;
        promise.text = message.text;
        promise.valueA = message.valueA;
        promise.valueB = message.valueB;
        promise.flag = true;
        {
            std::lock_guard lock(this->mControlMutex);
            if (message.term != this->mTerm || message.nodeId != this->mLeaderId)
                return;
            auto it = this->mFences.find(message.text);
            if (it != this->mFences.end() && it->second.first > message.valueA)
                return;
            this->persistFenceLocked(message.text, message.valueA, message.origin);
            promise.applied = mapToPairs(this->localAppliedMinLocked());
        }
        if (this->mLink)
            this->mLink->sendRouted(message.nodeId, MessageType::FencePromise, promise);
    }

    void SyncControl::handleFencePromise(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (!this->fenceEnabled())
            return;
        if (message.sourceNode == 0 || message.sourceNode != message.nodeId
            || !this->mCore.isAllowedNode(message.nodeId)) {
            this->mCore.warnThrottled(
                "fence-promise:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected fence promise with invalid identity from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        if (!message.flag)
            return;
        SyncMessage grant;
        SyncMessage commit;
        bool sendGrant = false;
        {
            std::lock_guard lock(this->mControlMutex);
            if (!this->mIsLeader || message.term != this->mTerm)
                return;
            auto it = this->mFenceRequests.find(message.text);
            if (it == this->mFenceRequests.end() || it->second.fence != message.valueA
                || it->second.term != message.term)
                return;
            auto& request = it->second;
            if (!request.promises.insert(message.nodeId).second)
                return;
            std::map<OriginId, Seq> reported;
            for (auto const& [origin, seq] : message.applied)
                if (origin != 0)
                    reported[origin] = seq;
            request.watermark = minApplied(request.watermark, reported);
            if (!this->mCore.config.quorum(request.promises.size()))
                return;
            this->persistFenceLocked(message.text, request.fence, request.holder);
            grant.term = this->mTerm;
            grant.leaderId = this->mCore.config.nodeId;
            grant.nodeId = this->mCore.config.nodeId;
            grant.origin = request.holder;
            grant.text = message.text;
            grant.valueA = request.fence;
            grant.valueB = request.term;
            grant.flag = true;
            grant.applied = mapToPairs(request.watermark);
            commit = grant;
            commit.flag = false;
            if (request.holder == this->mCore.config.nodeId) {
                FenceWait wait;
                wait.fence = request.fence;
                wait.watermark = request.watermark;
                wait.deadline = this->mCore.nowMs() + std::max(1, this->mCore.config.playerFence.timeoutMs);
                this->mFenceWaits[message.text] = std::move(wait);
            } else {
                sendGrant = true;
            }
            this->mFenceRequests.erase(it);
        }
        if (!this->mLink)
            return;
        if (sendGrant)
            this->mLink->sendRouted(grant.origin, MessageType::FenceGrant, grant);
        this->mLink->broadcast(MessageType::FenceGrant, commit);
    }

    void SyncControl::handleFenceGrant(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
        if (!this->fenceEnabled())
            return;
        if (message.sourceNode == 0 || message.sourceNode != message.nodeId
            || !this->mCore.isAllowedNode(message.nodeId)) {
            this->mCore.warnThrottled(
                "fence-grant:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected fence grant with invalid identity from node "
                + std::to_string(conn->nodeId)
            );
            return;
        }
        if (message.text.empty() || message.valueA == 0)
            return;
        std::lock_guard lock(this->mControlMutex);
        if (message.term < this->mTerm)
            return;
        if (message.flag) {
            if (message.origin != this->mCore.config.nodeId)
                return;
            if (message.nodeId != this->mLeaderId && !this->mIsLeader)
                return;
            this->persistFenceLocked(message.text, message.valueA, message.origin);
            FenceWait wait;
            wait.fence = message.valueA;
            for (auto const& [origin, seq] : message.applied)
                if (origin != 0)
                    wait.watermark[origin] = seq;
            wait.deadline = this->mCore.nowMs() + std::max(1, this->mCore.config.playerFence.timeoutMs);
            this->mFenceWaits[message.text] = std::move(wait);
            return;
        }
        this->persistFenceLocked(message.text, message.valueA, message.origin);
        if (this->mCore.config.playerFence.mode == "BestEffort"
            && message.origin == this->mCore.config.nodeId) {
            FenceWait wait;
            wait.fence = message.valueA;
            wait.deadline = this->mCore.nowMs() + std::max(1, this->mCore.config.playerFence.timeoutMs);
            this->mFenceWaits[message.text] = std::move(wait);
        }
    }

    SyncControl::FenceState SyncControl::fenceState(std::string const& xuid) {
        std::lock_guard lock(this->mControlMutex);
        FenceState state;
        auto it = this->mFences.find(xuid);
        if (it == this->mFences.end())
            return state;
        state.present = true;
        state.fence = it->second.first;
        state.holder = it->second.second;
        state.ready = this->mFenceReady.contains(xuid);
        return state;
    }

    void SyncControl::loadFencesLocked() {
        auto path = this->mCore.runtime.dataDir() / "fences.txt";
        std::ifstream input(path);
        if (!input)
            return;
        std::string xuid;
        std::uint64_t fence = 0;
        NodeId holder = 0;
        while (input >> xuid >> fence >> holder)
            if (!xuid.empty() && fence != 0 && this->mCore.isAllowedNode(holder))
                this->mFences[xuid] = { fence, holder };
    }

    void SyncControl::saveFencesLocked() {
        auto path = this->mCore.runtime.dataDir() / "fences.txt";
        std::ofstream output(path, std::ios::trunc);
        if (!output)
            return;
        for (auto const& [xuid, entry] : this->mFences)
            output << xuid << ' ' << entry.first << ' ' << entry.second << '\n';
    }

    void SyncControl::persistFenceLocked(std::string const& xuid, std::uint64_t fence, NodeId holder) {
        auto it = this->mFences.find(xuid);
        if (it != this->mFences.end()) {
            if (it->second.first > fence)
                return;
            if (it->second.first == fence && it->second.second == holder)
                return;
            it->second = { fence, holder };
        } else {
            this->mFences.emplace(xuid, std::make_pair(fence, holder));
        }
        if (holder == this->mCore.config.nodeId)
            this->mFenceReady.erase(xuid);
        this->saveFencesLocked();
    }

    void SyncControl::recordOnlineConnections(
        std::vector<std::shared_ptr<Connection>> const& conns, std::int64_t now
    ) {
        std::lock_guard lock(this->mControlMutex);
        for (auto const& conn : conns)
            if (conn && conn->alive.load() && conn->ready.load())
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
                if (conn && conn->nodeId == node.id && conn->alive.load())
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
        NodeId tempParent = 0;
        std::uint64_t term = 0;
        std::uint64_t epoch = 0;
        bool leaderSelf = false;
        {
            std::lock_guard lock(this->mControlMutex);
            leader = this->mLeaderId;
            tempParent = this->mTempParent;
            term = this->mTerm;
            epoch = this->mEpoch;
            leaderSelf = this->mIsLeader;
        }
        parent = this->mCore.topology.parentOf(this->mCore.config.nodeId).value_or(0);
        auto presence = this->clusterPresence();
        auto total = this->mCore.config.nodes.empty() ? std::size_t{ 1 } : this->mCore.config.nodes.size();
        std::string message = "DatabaseSync cluster probe: "
            + std::to_string(presence.online) + "/" + std::to_string(total)
            + " nodes online, role=" + (leaderSelf ? "leader" : (leader == 0 ? "electing" : "follower"))
            + ", leader=" + (leader == 0 ? "none" : "node " + std::to_string(leader))
            + ", term=" + std::to_string(term) + ", epoch=" + std::to_string(epoch);
        if (parent != 0)
            message += ", parent=node " + std::to_string(parent);
        if (tempParent != 0)
            message += ", tempParent=node " + std::to_string(tempParent);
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
        std::vector<std::pair<NodeId, NodeId>> edges;
        for (auto const& node : this->mCore.config.nodes) {
            auto parent = this->mCore.topology.parentOf(node.id);
            if (parent.has_value())
                edges.emplace_back(node.id, *parent);
        }
        return edges;
    }

    void SyncControl::neighborNodes(NodeId& parent, NodeId& backup, std::unordered_set<NodeId>& children) {
        std::lock_guard lock(this->mControlMutex);
        auto parentId = this->mCore.topology.parentOf(this->mCore.config.nodeId);
        parent = this->mTempParent != 0 ? this->mTempParent : parentId.value_or(0);
        auto candidates = this->mCore.topology.backupCandidates(this->mCore.config.nodeId);
        backup = candidates.empty() ? 0 : candidates.front();
        children.clear();
        for (auto child : this->mCore.topology.childrenOf(this->mCore.config.nodeId))
            children.insert(child);
    }
}
