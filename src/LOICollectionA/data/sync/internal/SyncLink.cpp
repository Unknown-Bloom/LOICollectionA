#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sync/SyncBatch.h"
#include "LOICollectionA/data/sync/SyncClock.h"
#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncProtocol.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/internal/SyncControl.h"
#include "LOICollectionA/data/sync/internal/SyncData.h"
#include "LOICollectionA/data/sync/internal/SyncExecutor.h"
#include "LOICollectionA/data/sync/internal/SyncFrame.h"
#include "LOICollectionA/data/sync/internal/SyncLink.h"
#include "LOICollectionA/data/sync/internal/SyncTransport.h"

namespace LOICollection::data::sync::service_detail {
    namespace link_detail {
        FramePriority priorityOf(MessageType type) {
            switch (type) {
                case MessageType::Ready:
                case MessageType::PreVoteRequest:
                case MessageType::PreVoteResponse:
                case MessageType::VoteRequest:
                case MessageType::VoteResponse:
                case MessageType::Heartbeat:
                case MessageType::HeartbeatAck:
                case MessageType::TreeUpdate:
                case MessageType::LeaseRequest:
                case MessageType::LeaseGrant:
                case MessageType::Redirect:
                case MessageType::Ping:
                case MessageType::Pong:
                case MessageType::SpineAttach:
                case MessageType::SpineAck:
                case MessageType::FencePrepare:
                case MessageType::FencePromise:
                case MessageType::FenceGrant:
                case MessageType::DigestSummary:
                case MessageType::DigestMismatch:
                case MessageType::Error:
                    return FramePriority::Control;
                case MessageType::SnapshotPage:
                case MessageType::SnapshotManifest:
                case MessageType::SnapshotPageRequest:
                case MessageType::SnapshotManifestRequest:
                    return FramePriority::Snapshot;
                default:
                    return FramePriority::Data;
            }
        }
    }

    using namespace link_detail;

    struct SyncLink::Impl {
        explicit Impl(SyncCore& core);

        void bind(SyncControl& control, SyncData& data);

        ll::Expected<void> start();
        void stop();
        void accept(std::shared_ptr<ISyncSocket> socket, std::string const& remoteIp);

        std::vector<std::shared_ptr<Connection>> connectionSnapshot();
        std::shared_ptr<Connection> connectionFor(NodeId node);

        void sendMessage(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message
        );
        void sendMessage(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage&& message
        );
        void broadcast(MessageType type, SyncMessage const& message);
        void sendRouted(NodeId target, MessageType type, SyncMessage const& message);
        void sendReply(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message,
            SyncMessage const& request
        );
        void sendPackTo(std::shared_ptr<Connection> const& conn, std::string_view pack);
        void broadcastPack(std::string const& pack);
        void forwardPack(std::string const& pack, NodeId excludeNode);
        void checkIdle(int64_t now);

    private:
        struct IpRateState {
            double tokens = 16.0;
            std::int64_t lastRefill = 0;
            int failures = 0;
            std::int64_t banUntil = 0;
        };

        bool readExactUntil(
            ISyncSocket& socket, char* data, std::size_t size, std::int64_t deadline
        );
        bool readFrameImpl(
            ISyncSocket& socket, std::int64_t deadline, int stallMs, bool refresh,
            std::size_t maxBytes, std::string& out
        );
        bool readFrameDeadline(
            ISyncSocket& socket, std::int64_t deadline,
            std::size_t maxBytes, std::string& out
        );
        bool writeAll(ISyncSocket& socket, std::string_view data);
        bool writeFrame(ISyncSocket& socket, std::string_view body);
        bool sendPlain(ISyncSocket& socket, MessageType type, std::string_view payload);
        bool readPlainDeadline(
            ISyncSocket& socket, std::int64_t deadline,
            std::size_t maxBytes, FrameData& out
        );
        int handshakeTimeoutBudgetMs() const noexcept;
        bool markNonceUsed(std::array<std::uint8_t, 32> const& nonce);
        bool checkPeerIdentityAllowed(NodeId peerId, std::array<std::uint8_t, 32> const& publicKey);
        bool confirmPeerIdentity(NodeId peerId, std::array<std::uint8_t, 32> const& publicKey);
        bool isIpBanned(std::string const& ip);
        bool checkIngressRateLimit(std::string const& ip);
        void recordAuthFailure(std::string const& ip);
        void recordAuthSuccess(std::string const& ip);
        bool responderHandshake(
            ISyncSocket& socket, NodeId& remoteNode, SecureSession& session
        );
        bool initiatorHandshake(
            ISyncSocket& socket, NodeId expectedNode, SecureSession& session
        );

        void handleAccept(std::shared_ptr<ISyncSocket> socket, std::string const& remoteIp);
        void startMaintenance();
        void maintenance();
        void pruneBackupConnections();
        void dialNode(NodeId target);
        void handshakeInitiator(std::shared_ptr<Connection> conn);
        void handshakeResponder(std::shared_ptr<Connection> conn, std::string remoteIp);
        bool tryBeginHandshake(std::string const& ip);
        void endHandshake(std::string const& ip);
        void attachConnection(std::shared_ptr<Connection> conn);
        void onConnectionReady(std::shared_ptr<Connection> const& conn);
        void onConnectionClosed(std::shared_ptr<Connection> const& conn);
        void startRead(std::shared_ptr<Connection> conn);
        void continueReadHeader(std::shared_ptr<Connection> conn);
        void continueReadBody(std::shared_ptr<Connection> conn);
        void armReadTimer(std::shared_ptr<Connection> conn, int timeoutMs);
        void handleFrame(std::shared_ptr<Connection> conn, FrameData frame);
        void dispatchMessage(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message
        );
        void dispatchOffload(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage message
        );
        void forwardMessage(
            std::shared_ptr<Connection> const& ingress, MessageType type, SyncMessage const& message
        );
        void sendEncoded(std::shared_ptr<Connection> const& conn, MessageType type, std::string_view payload);
        void startWrite(std::shared_ptr<Connection> conn);
        void pumpWrite(std::shared_ptr<Connection> conn);
        void armWriteTimer(std::shared_ptr<Connection> conn, int timeoutMs);
        bool isControlMessage(MessageType type) const noexcept;
        std::vector<std::shared_ptr<Connection>> neighborsExcept(NodeId node);

        SyncCore& mCore;
        observer<SyncControl> mControl{};
        observer<SyncData> mData{};

        std::mutex mConnMutex;
        std::unordered_map<NodeId, std::shared_ptr<Connection>> mConnections;
        std::unordered_set<NodeId> mDialing;
        std::int64_t mParentMissingSince = 0;

        std::shared_ptr<ITimer> mMaintenanceTimer;
        std::mutex mMaintenanceTimerMutex;

        std::mutex mHandshakeMutex;
        int mActiveHandshakes = 0;
        std::unordered_map<std::string, int> mHandshakeByIp;

        std::mutex mRateMutex;
        std::unordered_map<std::string, IpRateState> mIpStates;
        std::mutex mNonceMutex;
        std::unordered_map<std::string, std::int64_t> mSeenNonces;
    };

    SyncLink::Impl::Impl(SyncCore& core) : mCore(core) {}

    void SyncLink::Impl::bind(SyncControl& control, SyncData& data) {
        this->mControl = &control;
        this->mData = &data;
    }

    ll::Expected<void> SyncLink::Impl::start() {
        if (!this->mCore.executor || !this->mCore.transport)
            return ll::makeStringError("database sync transport is not available");
        this->startMaintenance();
        return {};
    }

    void SyncLink::Impl::stop() {
        if (this->mCore.stopping.exchange(true))
            return;
        this->mCore.running.store(false);
        this->mCore.notify();

        {
            std::shared_ptr<ITimer> timer;
            {
                std::lock_guard lock(this->mMaintenanceTimerMutex);
                timer = std::move(this->mMaintenanceTimer);
            }
            if (timer)
                timer->cancel();
        }

        std::vector<std::shared_ptr<Connection>> conns;
        {
            std::lock_guard lock(this->mConnMutex);
            for (auto& [id, conn] : this->mConnections) {
                (void)id;
                if (conn)
                    conns.push_back(conn);
            }
            this->mConnections.clear();
            this->mDialing.clear();
        }
        for (auto& conn : conns)
            conn->close();

        this->mCore.floodSeen.clear();
        this->mCore.nextMessageId.store(0);
    }

    std::vector<std::shared_ptr<Connection>> SyncLink::Impl::connectionSnapshot() {
        std::vector<std::shared_ptr<Connection>> out;
        std::lock_guard lock(this->mConnMutex);
        out.reserve(this->mConnections.size());
        for (auto const& [id, conn] : this->mConnections) {
            (void)id;
            if (conn && conn->alive.load() && conn->ready.load())
                out.push_back(conn);
        }
        return out;
    }

    std::shared_ptr<Connection> SyncLink::Impl::connectionFor(NodeId node) {
        std::lock_guard lock(this->mConnMutex);
        auto it = this->mConnections.find(node);
        if (it == this->mConnections.end() || !it->second || !it->second->alive.load())
            return {};
        return it->second;
    }

    std::vector<std::shared_ptr<Connection>> SyncLink::Impl::neighborsExcept(NodeId node) {
        std::vector<std::shared_ptr<Connection>> out;
        std::lock_guard lock(this->mConnMutex);
        for (auto const& [id, conn] : this->mConnections) {
            if (id == node || !conn || !conn->alive.load() || !conn->ready.load())
                continue;
            out.push_back(conn);
        }
        return out;
    }

    bool SyncLink::Impl::isControlMessage(MessageType type) const noexcept {
        return priorityOf(type) == FramePriority::Control;
    }

    void SyncLink::Impl::accept(std::shared_ptr<ISyncSocket> socket, std::string const& remoteIp) {
        if (!socket)
            return;
        if (!this->mCore.executor || this->mCore.stopping.load() || !this->mCore.running.load()) {
            socket->close();
            return;
        }
        this->mCore.executor->postIo([this, socket = std::move(socket), remoteIp]() -> void {
            this->handleAccept(socket, remoteIp);
        });
    }

    void SyncLink::Impl::handleAccept(std::shared_ptr<ISyncSocket> socket, std::string const& remoteIp) {
        if (!this->mCore.running.load() || this->mCore.stopping.load()) {
            if (socket)
                socket->close();
            return;
        }
        if (!this->checkIngressRateLimit(remoteIp) || !this->tryBeginHandshake(remoteIp)) {
            this->mCore.runtime.recordRateLimited();
            if (socket)
                socket->close();
            return;
        }
        auto conn = makeShared<Connection>(socket);
        conn->queueLimit = std::max<std::size_t>(4096, this->mCore.config.transport.queueBytes);
        this->mCore.postWorker([this, conn, remoteIp]() -> void {
            this->handshakeResponder(conn, remoteIp);
        });
    }

    bool SyncLink::Impl::tryBeginHandshake(std::string const& ip) {
        std::lock_guard lock(this->mHandshakeMutex);
        if (this->mActiveHandshakes >= this->mCore.config.maxConcurrentHandshakes)
            return false;
        auto it = this->mHandshakeByIp.find(ip);
        auto active = it == this->mHandshakeByIp.end() ? 0 : it->second;
        if (active >= kMaxHandshakesPerIp)
            return false;
        ++this->mActiveHandshakes;
        this->mHandshakeByIp[ip] = active + 1;
        return true;
    }

    void SyncLink::Impl::endHandshake(std::string const& ip) {
        std::lock_guard lock(this->mHandshakeMutex);
        if (this->mActiveHandshakes > 0)
            --this->mActiveHandshakes;
        auto it = this->mHandshakeByIp.find(ip);
        if (it != this->mHandshakeByIp.end() && --it->second <= 0)
            this->mHandshakeByIp.erase(it);
    }

    void SyncLink::Impl::handshakeResponder(std::shared_ptr<Connection> conn, std::string remoteIp) {
        conn->handshaking.store(true);
        NodeId remote = 0;
        bool ok = false;
        try {
            ok = conn->socket && this->responderHandshake(*conn->socket, remote, conn->session);
        } catch (...) {
            ok = false;
        }
        conn->handshaking.store(false);
        this->endHandshake(remoteIp);
        if (!ok || this->mCore.stopping.load() || !this->mCore.running.load()) {
            this->recordAuthFailure(remoteIp);
            conn->close();
            return;
        }
        this->recordAuthSuccess(remoteIp);
        conn->nodeId = remote;
        if (!this->mCore.executor) {
            conn->close();
            return;
        }
        this->mCore.executor->postIo([this, conn]() -> void {
            if (this->mCore.stopping.load() || !this->mCore.running.load()) {
                conn->close();
                return;
            }
            this->attachConnection(conn);
        });
    }

    void SyncLink::Impl::startMaintenance() {
        if (!this->mCore.running.load() || this->mCore.stopping.load() || !this->mCore.executor)
            return;
        auto timer = this->mCore.executor->schedule(10, [this]() -> void {
            if (this->mCore.stopping.load() || !this->mCore.running.load())
                return;
            this->maintenance();
        });
        std::lock_guard lock(this->mMaintenanceTimerMutex);
        if (this->mCore.stopping.load()) {
            timer->cancel();
            return;
        }
        this->mMaintenanceTimer = std::move(timer);
    }

    void SyncLink::Impl::maintenance() {
        auto selfId = this->mCore.config.nodeId;
        auto now = this->mCore.nowMs();
        auto parent = this->mCore.topology.parentOf(selfId);
        for (auto child : this->mCore.topology.childrenOf(selfId)) {
            if (!this->connectionFor(child))
                this->dialNode(child);
        }
        if (parent.has_value() && !this->connectionFor(*parent)) {
            if (this->mParentMissingSince == 0)
                this->mParentMissingSince = now;
            if (now - this->mParentMissingSince >= 1500) {
                auto candidates = this->mCore.topology.backupCandidates(selfId);
                bool backupConnected = false;
                for (auto candidate : candidates)
                    if (this->connectionFor(candidate)) {
                        backupConnected = true;
                        break;
                    }
                if (!backupConnected && !candidates.empty()) {
                    auto slot = static_cast<std::size_t>(now / 700) % candidates.size();
                    auto candidate = candidates[slot];
                    bool dialing = false;
                    {
                        std::lock_guard lock(this->mConnMutex);
                        dialing = this->mDialing.contains(candidate);
                    }
                    if (!dialing)
                        this->dialNode(candidate);
                }
            }
        } else {
            this->mParentMissingSince = 0;
            if (parent.has_value())
                this->pruneBackupConnections();
        }
        if (this->mControl) {
            this->mControl->recordOnlineConnections(this->connectionSnapshot(), now);
            auto tasks = this->mControl->tick(now);
            for (auto const& task : tasks) {
                if (task.target)
                    this->sendMessage(task.target, task.type, task.message);
                else if (task.targetNode != 0)
                    this->sendRouted(task.targetNode, task.type, task.message);
                else
                    this->broadcast(task.type, task.message);
            }
        }
        if (this->mData)
            this->mData->tick(now);
        if (this->mCore.running.load() && !this->mCore.stopping.load())
            this->startMaintenance();
    }

    void SyncLink::Impl::pruneBackupConnections() {
        auto selfId = this->mCore.config.nodeId;
        auto tempParent = this->mControl ? this->mControl->temporaryParent() : NodeId{ 0 };
        for (auto const& conn : this->connectionSnapshot()) {
            if (!conn || !conn->initiator)
                continue;
            if (this->mCore.topology.isTreeNeighbor(selfId, conn->nodeId))
                continue;
            if (tempParent != 0 && tempParent == conn->nodeId)
                continue;
            conn->close();
            this->onConnectionClosed(conn);
        }
    }

    void SyncLink::Impl::dialNode(NodeId target) {
        {
            std::lock_guard lock(this->mConnMutex);
            if (this->mDialing.contains(target) || this->mConnections.contains(target))
                return;
            this->mDialing.insert(target);
        }
        auto node = this->mCore.config.findNode(target);
        if (!node || !this->mCore.transport || !this->mCore.executor
            || this->mCore.stopping.load() || !this->mCore.running.load()) {
            std::lock_guard lock(this->mConnMutex);
            this->mDialing.erase(target);
            return;
        }
        this->mCore.transport->dial(
            node->address, node->port,
            [this, target](std::shared_ptr<ISyncSocket> socket, std::string const& error) -> void {
                if (!this->mCore.executor)
                    return;
                this->mCore.executor->postIo(
                    [this, target, socket = std::move(socket), error]() -> void {
                        if (!socket || !error.empty() || this->mCore.stopping.load()
                            || !this->mCore.running.load()) {
                            if (socket)
                                socket->close();
                            std::lock_guard lock(this->mConnMutex);
                            this->mDialing.erase(target);
                            return;
                        }
                        auto conn = makeShared<Connection>(socket);
                        conn->nodeId = target;
                        conn->initiator = true;
                        conn->queueLimit = std::max<std::size_t>(
                            4096, this->mCore.config.transport.queueBytes
                        );
                        this->mCore.postWorker([this, conn]() -> void {
                            this->handshakeInitiator(conn);
                        });
                    }
                );
            }
        );
    }

    void SyncLink::Impl::handshakeInitiator(std::shared_ptr<Connection> conn) {
        conn->handshaking.store(true);
        bool ok = false;
        try {
            ok = conn->socket && this->initiatorHandshake(*conn->socket, conn->nodeId, conn->session);
        } catch (...) {
            ok = false;
        }
        conn->handshaking.store(false);
        if (!ok || this->mCore.stopping.load() || !this->mCore.running.load()) {
            conn->close();
            std::lock_guard lock(this->mConnMutex);
            this->mDialing.erase(conn->nodeId);
            return;
        }
        if (!this->mCore.executor) {
            conn->close();
            std::lock_guard lock(this->mConnMutex);
            this->mDialing.erase(conn->nodeId);
            return;
        }
        this->mCore.executor->postIo([this, conn]() -> void {
            {
                std::lock_guard lock(this->mConnMutex);
                this->mDialing.erase(conn->nodeId);
            }
            if (this->mCore.stopping.load() || !this->mCore.running.load()) {
                conn->close();
                return;
            }
            this->attachConnection(conn);
        });
    }

    void SyncLink::Impl::attachConnection(std::shared_ptr<Connection> conn) {
        if (this->mCore.stopping.load() || !this->mCore.running.load()) {
            conn->close();
            return;
        }
        conn->ready.store(true);
        conn->lastSeen.store(this->mCore.nowMs());
        std::shared_ptr<Connection> old;
        bool keepNew = true;
        {
            std::lock_guard lock(this->mConnMutex);
            auto found = this->mConnections.find(conn->nodeId);
            bool selfSmaller = this->mCore.config.nodeId < conn->nodeId;
            if (found != this->mConnections.end() && found->second && found->second != conn) {
                auto existing = found->second;
                bool existingCanonical = existing->initiator == selfSmaller;
                bool newCanonical = conn->initiator == selfSmaller;
                if (existingCanonical && !newCanonical) {
                    keepNew = false;
                } else {
                    old = existing;
                    found->second = conn;
                }
            } else if (found == this->mConnections.end()) {
                this->mConnections.emplace(conn->nodeId, conn);
            } else {
                found->second = conn;
            }
        }
        if (!keepNew) {
            conn->close();
            return;
        }
        if (old)
            old->close();
        this->mCore.runtime.logInfo(
            "DatabaseSync connected to node " + std::to_string(conn->nodeId)
            + " via spine, " + (this->mControl ? this->mControl->onlineText() : std::string("?"))
        );
        this->startRead(conn);
        this->onConnectionReady(conn);
        if (this->mData)
            this->mData->markDirtyConnection(conn->nodeId);
        this->mCore.notify();
    }

    void SyncLink::Impl::onConnectionReady(std::shared_ptr<Connection> const& conn) {
        if (!this->mControl || !this->mData)
            return;
        SyncMessage ready = this->mControl->readyMessage();
        ready.nodeId = this->mCore.config.nodeId;
        this->sendMessage(conn, MessageType::Ready, ready);
        this->mData->sendSchemas(conn);
        this->mData->sendAllVectors(conn);
        auto parent = this->mCore.topology.parentOf(this->mCore.config.nodeId);
        if (parent.has_value() && !this->connectionFor(*parent)
            && !this->mCore.topology.isTreeNeighbor(this->mCore.config.nodeId, conn->nodeId)) {
            this->sendMessage(conn, MessageType::SpineAttach, this->mControl->spineAttachMessage());
        }
        auto tasks = this->mControl->connectionReadyTasks();
        for (auto const& task : tasks)
            this->sendMessage(conn, task.type, task.message);
        this->mControl->announceSelf();
    }

    void SyncLink::Impl::onConnectionClosed(std::shared_ptr<Connection> const& conn) {
        bool removed = false;
        {
            std::lock_guard lock(this->mConnMutex);
            auto it = this->mConnections.find(conn->nodeId);
            if (it != this->mConnections.end() && it->second == conn) {
                this->mConnections.erase(it);
                removed = true;
            }
        }
        if (!removed)
            return;
        if (this->mData)
            this->mData->markDirtyConnection(conn->nodeId);
        this->mCore.notify();
        if (this->mCore.running.load() && !this->mCore.stopping.load())
            this->mCore.runtime.logInfo(
                "DatabaseSync disconnected from node " + std::to_string(conn->nodeId)
            );
    }

    void SyncLink::Impl::sendEncoded(
        std::shared_ptr<Connection> const& conn, MessageType type, std::string_view payload
    ) {
        if (!conn || !conn->alive.load() || !conn->ready.load())
            return;
        if (payload.size() + 64 > this->mCore.config.transport.maxFrameBytes) {
            this->mCore.warnThrottled(
                "frame-oversized:" + std::to_string(conn->nodeId),
                "DatabaseSync dropped oversized frame to node " + std::to_string(conn->nodeId)
            );
            return;
        }
        bool start = false;
        auto priority = priorityOf(type);
        auto result = conn->enqueueFrame(type, payload, priority, start);
        if (result == Connection::QueueResult::Failed) {
            conn->close();
            this->onConnectionClosed(conn);
            return;
        }
        if (result == Connection::QueueResult::Full) {
            if (priority == FramePriority::Control) {
                conn->close();
                this->onConnectionClosed(conn);
            }
            return;
        }
        if (start)
            this->startWrite(conn);
    }

    void SyncLink::Impl::sendMessage(
        std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message
    ) {
        if (!conn || !conn->alive.load() || !conn->ready.load())
            return;
        SyncMessage out = message;
        out.sourceNode = this->mCore.config.nodeId;
        out.targetNode = conn->nodeId;
        out.msgId = 0;
        out.ttl = 1;
        if (out.nodeId == 0)
            out.nodeId = this->mCore.config.nodeId;
        auto encoded = encodeMessage(out);
        if (!encoded.has_value()) {
            this->mCore.runtime.logWarn("DatabaseSync message encode failed: " + encoded.error().message());
            return;
        }
        this->sendEncoded(conn, type, *encoded);
    }

    void SyncLink::Impl::sendMessage(
        std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage&& message
    ) {
        this->sendMessage(conn, type, static_cast<SyncMessage const&>(message));
    }

    void SyncLink::Impl::broadcast(MessageType type, SyncMessage const& message) {
        SyncMessage out = message;
        out.sourceNode = this->mCore.config.nodeId;
        out.targetNode = 0;
        out.msgId = this->mCore.nextMsgId();
        out.ttl = static_cast<std::uint32_t>(std::max(1, this->mCore.topology.maxHops()));
        if (out.nodeId == 0)
            out.nodeId = this->mCore.config.nodeId;
        (void)this->mCore.floodSeen.seen(out.sourceNode, out.msgId);
        auto encoded = encodeMessage(out);
        if (!encoded.has_value()) {
            this->mCore.runtime.logWarn("DatabaseSync broadcast encode failed: " + encoded.error().message());
            return;
        }
        for (auto const& conn : this->connectionSnapshot())
            this->sendEncoded(conn, type, *encoded);
    }

    void SyncLink::Impl::sendRouted(NodeId target, MessageType type, SyncMessage const& message) {
        if (target == 0 || target == this->mCore.config.nodeId || this->mCore.stopping.load())
            return;
        SyncMessage out = message;
        out.sourceNode = this->mCore.config.nodeId;
        out.targetNode = target;
        out.msgId = this->mCore.nextMsgId();
        out.ttl = static_cast<std::uint32_t>(std::max(1, this->mCore.topology.maxHops()));
        if (out.nodeId == 0)
            out.nodeId = this->mCore.config.nodeId;
        (void)this->mCore.floodSeen.seen(out.sourceNode, out.msgId);
        auto encoded = encodeMessage(out);
        if (!encoded.has_value())
            return;
        if (auto direct = this->connectionFor(target)) {
            this->sendEncoded(direct, type, *encoded);
            return;
        }
        auto next = this->mCore.topology.nextHop(this->mCore.config.nodeId, target);
        auto conn = next.has_value() ? this->connectionFor(*next) : std::shared_ptr<Connection>();
        if (!conn && next == this->mCore.topology.parentOf(this->mCore.config.nodeId)) {
            auto tempParent = this->mControl ? this->mControl->temporaryParent() : NodeId{ 0 };
            if (tempParent != 0 && tempParent != target)
                conn = this->connectionFor(tempParent);
            if (!conn && !this->mCore.topology.childrenOf(this->mCore.config.nodeId).empty())
                for (auto child : this->mCore.topology.childrenOf(this->mCore.config.nodeId))
                    if (auto childConn = this->connectionFor(child)) {
                        conn = childConn;
                        break;
                    }
        }
        if (!conn) {
            this->mCore.warnThrottled(
                "route:" + std::to_string(target),
                "DatabaseSync no route to node " + std::to_string(target)
            );
            return;
        }
        this->sendEncoded(conn, type, *encoded);
    }

    void SyncLink::Impl::sendReply(
        std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message,
        SyncMessage const& request
    ) {
        auto target = request.sourceNode != 0 ? request.sourceNode : (conn ? conn->nodeId : 0);
        if (target == 0 || target == this->mCore.config.nodeId)
            return;
        if (conn && conn->nodeId == target) {
            this->sendMessage(conn, type, message);
            return;
        }
        auto direct = this->connectionFor(target);
        if (direct) {
            this->sendMessage(direct, type, message);
            return;
        }
        this->sendRouted(target, type, message);
    }

    void SyncLink::Impl::sendPackTo(std::shared_ptr<Connection> const& conn, std::string_view pack) {
        if (!conn || !conn->alive.load() || !conn->ready.load())
            return;
        if (pack.size() + 64 > this->mCore.config.transport.maxFrameBytes) {
            this->mCore.warnThrottled(
                "pack-oversized:" + std::to_string(conn->nodeId),
                "DatabaseSync dropped oversized pack to node " + std::to_string(conn->nodeId)
            );
            return;
        }
        bool start = false;
        auto result = conn->enqueueFrame(MessageType::Pack, pack, FramePriority::Data, start);
        if (result == Connection::QueueResult::Failed) {
            conn->close();
            this->onConnectionClosed(conn);
            return;
        }
        if (result == Connection::QueueResult::Full)
            return;
        if (start)
            this->startWrite(conn);
    }

    void SyncLink::Impl::broadcastPack(std::string const& pack) {
        for (auto const& conn : this->connectionSnapshot())
            this->sendPackTo(conn, pack);
    }

    void SyncLink::Impl::forwardPack(std::string const& pack, NodeId excludeNode) {
        for (auto const& conn : this->connectionSnapshot()) {
            if (conn->nodeId == excludeNode)
                continue;
            this->sendPackTo(conn, pack);
        }
    }

    void SyncLink::Impl::forwardMessage(
        std::shared_ptr<Connection> const& ingress, MessageType type, SyncMessage const& message
    ) {
        auto encoded = encodeMessage(message);
        if (!encoded.has_value())
            return;
        if (message.targetNode != 0) {
            auto next = this->mCore.topology.nextHop(this->mCore.config.nodeId, message.targetNode);
            if (!next.has_value() || *next == ingress->nodeId)
                return;
            if (auto conn = this->connectionFor(*next))
                this->sendEncoded(conn, type, *encoded);
            return;
        }
        for (auto const& conn : this->neighborsExcept(ingress->nodeId))
            this->sendEncoded(conn, type, *encoded);
    }

    void SyncLink::Impl::startRead(std::shared_ptr<Connection> conn) {
        if (!conn || !conn->alive.load() || this->mCore.stopping.load() || !this->mCore.executor)
            return;
        this->mCore.executor->postIo([this, conn]() -> void {
            this->continueReadHeader(conn);
        });
    }

    void SyncLink::Impl::armReadTimer(std::shared_ptr<Connection> conn, int timeoutMs) {
        if (!conn || !this->mCore.executor)
            return;
        auto timer = this->mCore.executor->schedule(timeoutMs, [this, conn]() -> void {
            if (!conn || !conn->alive.load())
                return;
            conn->close();
            this->onConnectionClosed(conn);
        });
        std::shared_ptr<ITimer> previous;
        bool discard = false;
        {
            std::lock_guard lock(conn->timerMutex);
            if (!conn->alive.load()) {
                discard = true;
            } else {
                previous = std::move(conn->readTimer);
                conn->readTimer = timer;
            }
        }
        if (discard) {
            timer->cancel();
            return;
        }
        if (previous)
            previous->cancel();
    }

    void SyncLink::Impl::continueReadHeader(std::shared_ptr<Connection> conn) {
        if (!conn || !conn->alive.load() || this->mCore.stopping.load() || !this->mCore.running.load())
            return;
        if (!this->mCore.executor || !conn->socket)
            return;
        bool hasTimer = false;
        {
            std::lock_guard lock(conn->timerMutex);
            hasTimer = static_cast<bool>(conn->readTimer);
        }
        if (!hasTimer)
            this->armReadTimer(conn, this->mCore.config.transport.frameDeadlineMs);
        while (conn->readHeaderGot < 4) {
            auto count = conn->socket->readSome(
                conn->readHeader.data() + conn->readHeaderGot, 4 - conn->readHeaderGot
            );
            if (count > 0) {
                conn->readHeaderGot += static_cast<std::size_t>(count);
                continue;
            }
            if (count < 0) {
                conn->close();
                this->onConnectionClosed(conn);
                return;
            }
            this->mCore.executor->schedule(10, [this, conn]() -> void {
                this->continueReadHeader(conn);
            });
            return;
        }
        {
            std::shared_ptr<ITimer> timer;
            {
                std::lock_guard lock(conn->timerMutex);
                timer = std::move(conn->readTimer);
            }
            if (timer)
                timer->cancel();
        }
        auto length = readU32(conn->readHeader.data());
        if (length == 0 || length > this->mCore.config.transport.maxFrameBytes) {
            conn->close();
            this->onConnectionClosed(conn);
            return;
        }
        conn->readBodySize = length;
        conn->readBody.assign(length, '\0');
        conn->readBodyGot = 0;
        this->continueReadBody(conn);
    }

    void SyncLink::Impl::continueReadBody(std::shared_ptr<Connection> conn) {
        if (!conn || !conn->alive.load() || this->mCore.stopping.load() || !this->mCore.running.load())
            return;
        if (!this->mCore.executor || !conn->socket)
            return;
        bool hasTimer = false;
        {
            std::lock_guard lock(conn->timerMutex);
            hasTimer = static_cast<bool>(conn->readTimer);
        }
        if (!hasTimer)
            this->armReadTimer(conn, this->mCore.config.transport.frameDeadlineMs);
        while (conn->readBodyGot < conn->readBody.size()) {
            auto count = conn->socket->readSome(
                conn->readBody.data() + conn->readBodyGot, conn->readBody.size() - conn->readBodyGot
            );
            if (count > 0) {
                conn->readBodyGot += static_cast<std::size_t>(count);
                continue;
            }
            if (count < 0) {
                conn->close();
                this->onConnectionClosed(conn);
                return;
            }
            this->mCore.executor->schedule(10, [this, conn]() -> void {
                this->continueReadBody(conn);
            });
            return;
        }
        {
            std::shared_ptr<ITimer> timer;
            {
                std::lock_guard lock(conn->timerMutex);
                timer = std::move(conn->readTimer);
            }
            if (timer)
                timer->cancel();
        }
        conn->lastSeen.store(this->mCore.nowMs());
        std::string body = std::move(conn->readBody);
        conn->readBody.clear();
        conn->readBodyGot = 0;
        conn->readBodySize = 0;
        conn->readHeaderGot = 0;
        this->handleFrame(conn, FrameData{ MessageType::Error, std::move(body) });
    }

    void SyncLink::Impl::handleFrame(std::shared_ptr<Connection> conn, FrameData frame) {
        FrameData opened;
        if (!conn->openFrom(frame.payload, opened)) {
            this->mCore.runtime.recordVerifyFailure();
            this->mCore.runtime.logWarn(
                "DatabaseSync rejected frame from node " + std::to_string(conn->nodeId)
            );
            conn->close();
            this->onConnectionClosed(conn);
            return;
        }
        frame = std::move(opened);
        if (frame.type == MessageType::Pack) {
            auto payload = makeShared<std::string>(std::move(frame.payload));
            this->mCore.postWorker([this, conn, payload]() -> void {
                if (this->mData && !this->mCore.stopping.load()) {
                    try {
                        this->mData->handlePack(conn, *payload);
                    } catch (...) {
                    }
                }
                this->startRead(conn);
            });
            return;
        }
        auto decoded = decodeMessage(frame.type, frame.payload);
        if (!decoded.has_value()) {
            this->mCore.runtime.logWarn(
                "DatabaseSync invalid message from node " + std::to_string(conn->nodeId)
                + ": " + decoded.error().message()
            );
            this->startRead(conn);
            return;
        }
        SyncMessage message = std::move(*decoded);
        if (message.sourceNode == 0)
            message.sourceNode = conn->nodeId;
        if (message.nodeId == 0)
            message.nodeId = message.sourceNode;
        if (!this->mCore.isAllowedNode(message.sourceNode)) {
            this->startRead(conn);
            return;
        }
        if (message.msgId == 0 && message.sourceNode != conn->nodeId) {
            this->mCore.warnThrottled(
                "direct-source:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected direct message with mismatched source from node "
                + std::to_string(conn->nodeId)
            );
            this->startRead(conn);
            return;
        }
        if (message.msgId != 0 && this->mCore.floodSeen.seen(message.sourceNode, message.msgId)) {
            this->startRead(conn);
            return;
        }
        if (message.targetNode != 0 && message.targetNode != this->mCore.config.nodeId) {
            if (message.ttl > 1) {
                SyncMessage forwarded = message;
                forwarded.ttl = message.ttl - 1;
                this->forwardMessage(conn, frame.type, forwarded);
            }
            this->startRead(conn);
            return;
        }
        if (message.targetNode == 0 && message.ttl > 1) {
            SyncMessage forwarded = message;
            forwarded.ttl = message.ttl - 1;
            this->forwardMessage(conn, frame.type, forwarded);
        }
        if (this->isControlMessage(frame.type) && frame.type != MessageType::DigestSummary) {
            try {
                this->dispatchMessage(conn, frame.type, message);
            } catch (...) {
            }
            this->startRead(conn);
            return;
        }
        this->dispatchOffload(conn, frame.type, std::move(message));
    }

    void SyncLink::Impl::dispatchOffload(
        std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage message
    ) {
        this->mCore.postWorker([this, conn, type, message = std::move(message)]() -> void {
            if (!this->mCore.stopping.load()) {
                try {
                    this->dispatchMessage(conn, type, message);
                } catch (...) {
                }
            }
            this->startRead(conn);
        });
    }

    void SyncLink::Impl::dispatchMessage(
        std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message
    ) {
        switch (type) {
            case MessageType::Ready: {
                if (this->mControl)
                    this->mControl->handleReady(conn, message);
                break;
            }
            case MessageType::PreVoteRequest:
                if (this->mControl) this->mControl->handlePreVoteRequest(conn, message);
                break;
            case MessageType::PreVoteResponse:
                if (this->mControl) this->mControl->handlePreVoteResponse(conn, message);
                break;
            case MessageType::VoteRequest:
                if (this->mControl) this->mControl->handleVoteRequest(conn, message);
                break;
            case MessageType::VoteResponse:
                if (this->mControl) this->mControl->handleVoteResponse(conn, message);
                break;
            case MessageType::Heartbeat:
                if (this->mControl) this->mControl->handleHeartbeat(conn, message);
                break;
            case MessageType::HeartbeatAck:
                if (this->mControl) this->mControl->handleHeartbeatAck(conn, message);
                break;
            case MessageType::SpineAttach:
                if (this->mControl) this->mControl->handleSpineAttach(conn, message);
                break;
            case MessageType::SpineAck:
                if (this->mControl) this->mControl->handleSpineAck(conn, message);
                break;
            case MessageType::IdentityAnnounce:
                if (this->mControl) this->mControl->handleIdentityAnnounce(conn, message);
                break;
            case MessageType::FencePrepare:
                if (this->mControl) this->mControl->handleFencePrepare(conn, message);
                break;
            case MessageType::FencePromise:
                if (this->mControl) this->mControl->handleFencePromise(conn, message);
                break;
            case MessageType::FenceGrant:
                if (this->mControl) this->mControl->handleFenceGrant(conn, message);
                break;
            case MessageType::Vectors:
                if (this->mData) this->mData->handleVectors(conn, message);
                break;
            case MessageType::ChangeBatch:
                if (this->mData) this->mData->handleChangeBatch(conn, message);
                break;
            case MessageType::RequestRange:
                if (this->mData) this->mData->handleRequestRange(conn, message);
                break;
            case MessageType::Ack:
                if (this->mData) this->mData->handleAck(conn, message);
                break;
            case MessageType::SchemaList:
                if (this->mData) this->mData->handleSchemaList(conn, message);
                break;
            case MessageType::SnapshotManifestRequest:
                if (this->mData) this->mData->handleSnapshotManifestRequest(conn, message);
                break;
            case MessageType::SnapshotManifest:
                if (this->mData) this->mData->handleSnapshotManifest(conn, message);
                break;
            case MessageType::SnapshotPageRequest:
                if (this->mData) this->mData->handleSnapshotPageRequest(conn, message);
                break;
            case MessageType::SnapshotPage:
                if (this->mData) this->mData->handleSnapshotPage(conn, message);
                break;
            case MessageType::DigestSummary:
                if (this->mData) this->mData->handleDigestSummary(conn, message);
                break;
            case MessageType::DigestMismatch:
                break;
            case MessageType::Error:
                this->mCore.runtime.logWarn(
                    "DatabaseSync peer " + std::to_string(conn->nodeId) + " error: " + message.text
                );
                break;
            default:
                break;
        }
    }

    void SyncLink::Impl::startWrite(std::shared_ptr<Connection> conn) {
        if (!conn || !conn->alive.load() || this->mCore.stopping.load() || !this->mCore.executor)
            return;
        this->mCore.executor->postIo([this, conn]() -> void {
            this->pumpWrite(conn);
        });
    }

    void SyncLink::Impl::armWriteTimer(std::shared_ptr<Connection> conn, int timeoutMs) {
        if (!conn || !this->mCore.executor)
            return;
        auto timer = this->mCore.executor->schedule(timeoutMs, [this, conn]() -> void {
            if (!conn || !conn->alive.load())
                return;
            conn->close();
            this->onConnectionClosed(conn);
        });
        std::shared_ptr<ITimer> previous;
        bool discard = false;
        {
            std::lock_guard lock(conn->timerMutex);
            if (!conn->alive.load()) {
                discard = true;
            } else {
                previous = std::move(conn->writeTimer);
                conn->writeTimer = timer;
            }
        }
        if (discard) {
            timer->cancel();
            return;
        }
        if (previous)
            previous->cancel();
    }

    void SyncLink::Impl::pumpWrite(std::shared_ptr<Connection> conn) {
        if (!conn || !conn->alive.load() || this->mCore.stopping.load() || !this->mCore.running.load())
            return;
        if (!this->mCore.executor || !conn->socket)
            return;
        for (;;) {
            if (conn->writeBuffer.empty()) {
                std::string frame;
                if (!conn->dequeueSealed(frame))
                    return;
                conn->writeBuffer = std::move(frame);
                conn->writeOffset = 0;
                this->armWriteTimer(conn, this->mCore.config.transport.writeStallMs);
            }
            auto count = conn->socket->writeSome(
                conn->writeBuffer.data() + conn->writeOffset,
                conn->writeBuffer.size() - conn->writeOffset
            );
            if (count > 0) {
                conn->writeOffset += static_cast<std::size_t>(count);
                if (conn->writeOffset < conn->writeBuffer.size())
                    continue;
                {
                    std::shared_ptr<ITimer> timer;
                    {
                        std::lock_guard lock(conn->timerMutex);
                        timer = std::move(conn->writeTimer);
                    }
                    if (timer)
                        timer->cancel();
                }
                conn->writeBuffer.clear();
                conn->writeOffset = 0;
                continue;
            }
            if (count < 0) {
                conn->close();
                this->onConnectionClosed(conn);
                return;
            }
            this->mCore.executor->schedule(10, [this, conn]() -> void {
                this->pumpWrite(conn);
            });
            return;
        }
    }

    void SyncLink::Impl::checkIdle(std::int64_t now) {
        for (auto const& conn : this->connectionSnapshot()) {
            if (conn && conn->alive.load() && now - conn->lastSeen.load() > kIdleTimeoutMs) {
                conn->close();
                this->onConnectionClosed(conn);
            }
        }
    }

    bool SyncLink::Impl::readExactUntil(
        ISyncSocket& socket, char* data, std::size_t size, std::int64_t deadline
    ) {
        std::size_t got = 0;
        while (got < size) {
            if (this->mCore.nowMs() >= deadline || this->mCore.stopping.load() || !this->mCore.running.load())
                return false;
            auto count = socket.readSome(data + got, size - got);
            if (count > 0) {
                got += static_cast<std::size_t>(count);
                continue;
            }
            if (count < 0)
                return false;
            this->mCore.waitDelay(1);
        }
        return true;
    }

    bool SyncLink::Impl::readFrameImpl(
        ISyncSocket& socket, std::int64_t deadline, int stallMs, bool refresh,
        std::size_t maxBytes, std::string& out
    ) {
        char header[4];
        if (refresh) {
            if (!this->readExactUntil(socket, header, 1, deadline))
                return false;
            if (!this->readExactUntil(socket, header + 1, 3, this->mCore.nowMs() + stallMs))
                return false;
        } else if (!this->readExactUntil(socket, header, 4, deadline)) {
            return false;
        }
        std::uint32_t length = readU32(header);
        if (length == 0 || length > maxBytes)
            return false;

        out.clear();
        std::array<char, 16384> chunk{};
        std::size_t remaining = length;
        while (remaining > 0) {
            if (refresh)
                deadline = this->mCore.nowMs() + stallMs;
            std::size_t step = std::min<std::size_t>(remaining, chunk.size());
            if (!this->readExactUntil(socket, chunk.data(), step, deadline))
                return false;
            out.append(chunk.data(), step);
            remaining -= step;
        }
        return true;
    }

    bool SyncLink::Impl::readFrameDeadline(
        ISyncSocket& socket, std::int64_t deadline,
        std::size_t maxBytes, std::string& out
    ) {
        return this->readFrameImpl(socket, deadline, 0, false, maxBytes, out);
    }

    bool SyncLink::Impl::writeAll(ISyncSocket& socket, std::string_view data) {
        std::size_t sent = 0;
        auto deadline = this->mCore.nowMs() + kWriteStallMs;
        while (sent < data.size()) {
            if (this->mCore.nowMs() >= deadline)
                return false;
            auto count = socket.writeSome(data.data() + sent, data.size() - sent);
            if (count > 0) {
                sent += static_cast<std::size_t>(count);
                deadline = this->mCore.nowMs() + kWriteStallMs;
                continue;
            }
            if (count < 0)
                return false;
            this->mCore.waitDelay(1);
        }
        return true;
    }

    bool SyncLink::Impl::writeFrame(ISyncSocket& socket, std::string_view body) {
        std::string header;
        header.reserve(4);
        putU32(header, static_cast<std::uint32_t>(body.size()));
        return this->writeAll(socket, header) && this->writeAll(socket, body);
    }

    bool SyncLink::Impl::sendPlain(ISyncSocket& socket, MessageType type, std::string_view payload) {
        return this->writeFrame(socket, encodePlainBody(type, payload));
    }

    bool SyncLink::Impl::readPlainDeadline(
        ISyncSocket& socket, std::int64_t deadline,
        std::size_t maxBytes, FrameData& out
    ) {
        std::string body;
        if (!this->readFrameDeadline(socket, deadline, maxBytes, body))
            return false;
        auto decoded = decodePlainBody(body);
        if (!decoded.has_value())
            return false;
        out = std::move(*decoded);
        return true;
    }

    int SyncLink::Impl::handshakeTimeoutBudgetMs() const noexcept {
        int value = this->mCore.config.handshakeTimeoutMs >= 500 ? this->mCore.config.handshakeTimeoutMs : 8000;
        return std::min(value, kHandshakeStallMs);
    }

    bool SyncLink::Impl::markNonceUsed(std::array<std::uint8_t, 32> const& nonce) {
        auto now = this->mCore.nowMs();
        auto ttl = static_cast<std::int64_t>(this->mCore.handshakeClockSkewBudgetMs()) * 2;
        std::lock_guard lock(this->mNonceMutex);
        for (auto it = this->mSeenNonces.begin(); it != this->mSeenNonces.end();) {
            if (it->second <= now)
                it = this->mSeenNonces.erase(it);
            else
                ++it;
        }
        if (this->mSeenNonces.size() >= 65536)
            return false;
        auto key = arrayBytes(nonce.data(), nonce.size());
        if (this->mSeenNonces.find(key) != this->mSeenNonces.end())
            return false;
        this->mSeenNonces.emplace(std::move(key), now + ttl);
        return true;
    }

    bool SyncLink::Impl::checkPeerIdentityAllowed(NodeId peerId, std::array<std::uint8_t, 32> const& publicKey) {
        if (peerId == 0 || peerId == this->mCore.config.nodeId)
            return false;
        auto nodeCfg = this->mCore.config.findNode(peerId);
        if (!nodeCfg)
            return false;
        if (!nodeCfg->publicKey.empty()) {
            auto expected = SyncCrypto::fromHex32(nodeCfg->publicKey);
            if (!expected.has_value())
                return false;
            return SyncCrypto::constantTimeEquals(
                arrayBytes(publicKey.data(), publicKey.size()), arrayBytes(expected->data(), expected->size())
            );
        }
        return this->mCore.trustStore.verifyOrPin(peerId, publicKey, this->mCore.config.trustOnFirstUse, false);
    }

    bool SyncLink::Impl::confirmPeerIdentity(NodeId peerId, std::array<std::uint8_t, 32> const& publicKey) {
        auto nodeCfg = this->mCore.config.findNode(peerId);
        if (!nodeCfg)
            return false;
        if (!nodeCfg->publicKey.empty())
            return this->checkPeerIdentityAllowed(peerId, publicKey);

        bool firstTime = !this->mCore.trustStore.lookup(peerId).has_value();
        bool ok = this->mCore.trustStore.verifyOrPin(peerId, publicKey, this->mCore.config.trustOnFirstUse, true);
        if (ok && firstTime) {
            this->mCore.runtime.logInfo(
                "DatabaseSync pinned first-seen public key for node " + std::to_string(peerId) + ": "
                + SyncCrypto::toHex(publicKey.data(), publicKey.size())
            );
        }
        return ok;
    }

    bool SyncLink::Impl::isIpBanned(std::string const& ip) {
        if (ip.empty())
            return false;
        std::lock_guard lock(this->mRateMutex);
        auto it = this->mIpStates.find(ip);
        return it != this->mIpStates.end() && it->second.banUntil > this->mCore.nowMs();
    }

    bool SyncLink::Impl::checkIngressRateLimit(std::string const& ip) {
        if (ip.empty())
            return false;
        auto now = this->mCore.nowMs();
        std::lock_guard lock(this->mRateMutex);
        if (this->mIpStates.size() > 4096) {
            for (auto it = this->mIpStates.begin(); it != this->mIpStates.end();) {
                if (it->second.banUntil < now && it->second.failures == 0 && it->second.tokens >= 15.0)
                    it = this->mIpStates.erase(it);
                else
                    ++it;
            }
        }
        auto& entry = this->mIpStates[ip];
        if (entry.lastRefill == 0) {
            entry.lastRefill = now;
            entry.tokens = 16.0;
        }
        bool banned = entry.banUntil > now;
        double elapsed = static_cast<double>(now - entry.lastRefill) / 1000.0;
        if (elapsed > 0.0) {
            double rate = banned ? 1000.0 / static_cast<double>(kProbationIntervalMs) : 8.0;
            double cap = banned ? 1.0 : 16.0;
            entry.tokens = std::min(cap, entry.tokens + elapsed * rate);
            entry.lastRefill = now;
        }
        if (entry.tokens < 1.0)
            return false;
        entry.tokens -= 1.0;
        return true;
    }

    void SyncLink::Impl::recordAuthFailure(std::string const& ip) {
        if (ip.empty())
            return;
        auto now = this->mCore.nowMs();
        std::lock_guard lock(this->mRateMutex);
        auto& entry = this->mIpStates[ip];
        if (entry.lastRefill == 0)
            entry.lastRefill = now;
        entry.failures += 1;
        if (entry.failures >= 5) {
            entry.failures = 0;
            entry.banUntil = now + kBanDurationMs;
            entry.tokens = 1.0;
            entry.lastRefill = now;
        }
    }

    void SyncLink::Impl::recordAuthSuccess(std::string const& ip) {
        if (ip.empty())
            return;
        auto now = this->mCore.nowMs();
        std::lock_guard lock(this->mRateMutex);
        auto it = this->mIpStates.find(ip);
        if (it != this->mIpStates.end()) {
            it->second.failures = 0;
            it->second.banUntil = 0;
            it->second.tokens = 16.0;
            it->second.lastRefill = now;
        }
    }

    bool SyncLink::Impl::responderHandshake(
        ISyncSocket& socket, NodeId& remoteNode, SecureSession& session
    ) {
        auto deadline = this->mCore.nowMs() + this->handshakeTimeoutBudgetMs();
        FrameData helloFrame;
        if (!this->readPlainDeadline(socket, deadline, kHandshakeMaxFrameBytes, helloFrame)
            || helloFrame.type != MessageType::Hello)
            return false;
        auto decodedHello = decodeHello(helloFrame.payload);
        if (!decodedHello.has_value())
            return false;
        auto remoteHello = std::move(*decodedHello);
        if (remoteHello.peer.nodeId == this->mCore.config.nodeId
            || !this->mCore.config.findNode(remoteHello.peer.nodeId)
            || !this->mCore.timestampFresh(remoteHello.peer.timestampMs))
            return false;
        if (!this->markNonceUsed(remoteHello.peer.nonce))
            return false;
        if (!this->checkPeerIdentityAllowed(remoteHello.peer.nodeId, remoteHello.peer.identityKey)) {
            this->mCore.runtime.recordVerifyFailure();
            return false;
        }

        HandshakePeer localPeer;
        localPeer.nodeId = this->mCore.config.nodeId;
        localPeer.timestampMs = this->mCore.clock().wallMs();
        localPeer.nonce = SyncCrypto::randomNonce(this->mCore.random());
        localPeer.identityKey = this->mCore.identity.publicKey;
        auto eph = SyncCrypto::generateEphemeral(this->mCore.random());
        localPeer.ephemeralKey = eph.publicKey;

        auto dh = SyncCrypto::deriveShared(eph.secretKey, remoteHello.peer.ephemeralKey);
        SyncCrypto::wipe(eph.secretKey.data(), eph.secretKey.size());
        if (!dh.has_value())
            return false;

        auto master = deriveHandshakeMaster(*dh, this->mCore.pskKey, remoteHello.peer, localPeer);
        SyncCrypto::wipe(dh->data(), dh->size());

        HandshakeProof localProof;
        localProof.peer = localPeer;
        localProof.pskProof = handshakeAuthProof(remoteHello.peer, localPeer);
        auto sigPayloadR = handshakeResponderSignPayload(remoteHello.peer, localPeer);
        localProof.signature = SyncCrypto::sign(sigPayloadR, this->mCore.identity.secretKey);

        auto encodedProof = encodeHandshakeProof(localProof);
        if (!encodedProof.has_value() || !this->sendPlain(socket, MessageType::Auth, *encodedProof)) {
            SyncCrypto::wipe(master.data(), master.size());
            return false;
        }

        FrameData proofFrame;
        if (!this->readPlainDeadline(socket, deadline, kHandshakeMaxFrameBytes, proofFrame)
            || proofFrame.type != MessageType::Ready) {
            SyncCrypto::wipe(master.data(), master.size());
            return false;
        }
        auto decodedProof = decodeHandshakeProof(proofFrame.payload);
        if (!decodedProof.has_value()) {
            SyncCrypto::wipe(master.data(), master.size());
            return false;
        }
        auto const& remoteProof = *decodedProof;
        if (!sameHandshakePeer(remoteProof.peer, remoteHello.peer)
            || !this->mCore.timestampFresh(remoteProof.peer.timestampMs)) {
            SyncCrypto::wipe(master.data(), master.size());
            return false;
        }

        auto expectedPskI = handshakePskProof(master);
        bool pskOk = SyncCrypto::constantTimeEquals(
            arrayBytes(expectedPskI.data(), 32), arrayBytes(remoteProof.pskProof.data(), 32)
        );
        bool sigOk = false;
        if (pskOk) {
            auto sigPayloadI = handshakeInitiatorSignPayload(master, remoteHello.peer, localPeer);
            sigOk = SyncCrypto::verify(remoteProof.signature, sigPayloadI, remoteProof.peer.identityKey);
        }
        if (!pskOk || !sigOk
            || !this->confirmPeerIdentity(remoteHello.peer.nodeId, remoteProof.peer.identityKey)) {
            this->mCore.runtime.recordVerifyFailure();
            SyncCrypto::wipe(master.data(), master.size());
            return false;
        }

        auto secrets = deriveSessionSecrets(master);
        SyncCrypto::wipe(master.data(), master.size());
        std::array<std::uint8_t, 32> i2r{};
        std::array<std::uint8_t, 32> r2i{};
        std::memcpy(i2r.data(), secrets.data(), 32);
        std::memcpy(r2i.data(), secrets.data() + 32, 32);
        SyncCrypto::wipe(secrets.data(), secrets.size());
        session = SecureSession(r2i, i2r);
        SyncCrypto::wipe(i2r.data(), i2r.size());
        SyncCrypto::wipe(r2i.data(), r2i.size());

        auto confirmFrame = session.seal(MessageType::Ready, "ok");
        if (!confirmFrame.has_value() || !this->writeFrame(socket, *confirmFrame)) {
            session.reset();
            return false;
        }

        remoteNode = remoteHello.peer.nodeId;
        return true;
    }

    bool SyncLink::Impl::initiatorHandshake(
        ISyncSocket& socket, NodeId expectedNode, SecureSession& session
    ) {
        auto deadline = this->mCore.nowMs() + this->handshakeTimeoutBudgetMs();
        HandshakeHello localHello;
        localHello.version = 3;
        localHello.peer.nodeId = this->mCore.config.nodeId;
        localHello.peer.timestampMs = this->mCore.clock().wallMs();
        localHello.peer.nonce = SyncCrypto::randomNonce(this->mCore.random());
        localHello.peer.identityKey = this->mCore.identity.publicKey;
        auto eph = SyncCrypto::generateEphemeral(this->mCore.random());
        localHello.peer.ephemeralKey = eph.publicKey;

        auto encodedHello = encodeHello(localHello);
        if (!encodedHello.has_value() || !this->sendPlain(socket, MessageType::Hello, *encodedHello)) {
            SyncCrypto::wipe(eph.secretKey.data(), eph.secretKey.size());
            return false;
        }

        FrameData authFrame;
        if (!this->readPlainDeadline(socket, deadline, kHandshakeMaxFrameBytes, authFrame)
            || authFrame.type != MessageType::Auth) {
            SyncCrypto::wipe(eph.secretKey.data(), eph.secretKey.size());
            return false;
        }
        auto decodedProof = decodeHandshakeProof(authFrame.payload);
        if (!decodedProof.has_value()) {
            SyncCrypto::wipe(eph.secretKey.data(), eph.secretKey.size());
            return false;
        }
        auto remoteProof = std::move(*decodedProof);
        if (remoteProof.peer.nodeId != expectedNode || !this->mCore.timestampFresh(remoteProof.peer.timestampMs)) {
            SyncCrypto::wipe(eph.secretKey.data(), eph.secretKey.size());
            return false;
        }

        auto dh = SyncCrypto::deriveShared(eph.secretKey, remoteProof.peer.ephemeralKey);
        SyncCrypto::wipe(eph.secretKey.data(), eph.secretKey.size());
        if (!dh.has_value())
            return false;

        auto master = deriveHandshakeMaster(*dh, this->mCore.pskKey, localHello.peer, remoteProof.peer);
        SyncCrypto::wipe(dh->data(), dh->size());

        auto expectedAuthProof = handshakeAuthProof(localHello.peer, remoteProof.peer);
        bool authOk = SyncCrypto::constantTimeEquals(
            arrayBytes(expectedAuthProof.data(), 32), arrayBytes(remoteProof.pskProof.data(), 32)
        );
        bool sigOk = false;
        if (authOk) {
            auto sigPayloadR = handshakeResponderSignPayload(localHello.peer, remoteProof.peer);
            sigOk = SyncCrypto::verify(remoteProof.signature, sigPayloadR, remoteProof.peer.identityKey);
        }
        if (!authOk || !sigOk
            || !this->checkPeerIdentityAllowed(expectedNode, remoteProof.peer.identityKey)) {
            this->mCore.runtime.recordVerifyFailure();
            SyncCrypto::wipe(master.data(), master.size());
            return false;
        }

        HandshakeProof localProof;
        localProof.peer = localHello.peer;
        localProof.pskProof = handshakePskProof(master);
        auto sigPayloadI = handshakeInitiatorSignPayload(master, localHello.peer, remoteProof.peer);
        localProof.signature = SyncCrypto::sign(sigPayloadI, this->mCore.identity.secretKey);
        auto encodedProof = encodeHandshakeProof(localProof);
        if (!encodedProof.has_value() || !this->sendPlain(socket, MessageType::Ready, *encodedProof)) {
            SyncCrypto::wipe(master.data(), master.size());
            return false;
        }

        auto secrets = deriveSessionSecrets(master);
        SyncCrypto::wipe(master.data(), master.size());
        std::array<std::uint8_t, 32> i2r{};
        std::array<std::uint8_t, 32> r2i{};
        std::memcpy(i2r.data(), secrets.data(), 32);
        std::memcpy(r2i.data(), secrets.data() + 32, 32);
        SyncCrypto::wipe(secrets.data(), secrets.size());
        session = SecureSession(i2r, r2i);
        SyncCrypto::wipe(i2r.data(), i2r.size());
        SyncCrypto::wipe(r2i.data(), r2i.size());

        std::string body;
        if (!this->readFrameDeadline(socket, deadline, this->mCore.config.transport.maxFrameBytes, body)) {
            session.reset();
            return false;
        }
        auto confirm = session.open(body);
        if (!confirm.has_value() || confirm->type != MessageType::Ready || confirm->payload != "ok") {
            session.reset();
            return false;
        }
        if (!this->confirmPeerIdentity(expectedNode, remoteProof.peer.identityKey)) {
            this->mCore.runtime.recordVerifyFailure();
            session.reset();
            return false;
        }
        return true;
    }

    SyncLink::SyncLink(SyncCore& core) : mImpl(makeOwned<Impl>(core)) {}
    SyncLink::~SyncLink() = default;

    void SyncLink::bind(SyncControl& control, SyncData& data) {
        this->mImpl->bind(control, data);
    }

    ll::Expected<void> SyncLink::start() {
        return this->mImpl->start();
    }

    void SyncLink::stop() {
        this->mImpl->stop();
    }

    void SyncLink::accept(std::shared_ptr<ISyncSocket> socket, std::string const& remoteIp) {
        this->mImpl->accept(std::move(socket), remoteIp);
    }

    std::vector<std::shared_ptr<Connection>> SyncLink::connectionSnapshot() {
        return this->mImpl->connectionSnapshot();
    }

    std::shared_ptr<Connection> SyncLink::connectionFor(NodeId node) {
        return this->mImpl->connectionFor(node);
    }

    void SyncLink::sendMessage(std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message) {
        this->mImpl->sendMessage(conn, type, message);
    }

    void SyncLink::sendMessage(std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage&& message) {
        this->mImpl->sendMessage(conn, type, std::move(message));
    }

    void SyncLink::broadcast(MessageType type, SyncMessage const& message) {
        this->mImpl->broadcast(type, message);
    }

    void SyncLink::sendRouted(NodeId target, MessageType type, SyncMessage const& message) {
        this->mImpl->sendRouted(target, type, message);
    }

    void SyncLink::sendReply(std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message, SyncMessage const& request) {
        this->mImpl->sendReply(conn, type, message, request);
    }

    void SyncLink::sendPackTo(std::shared_ptr<Connection> const& conn, std::string_view pack) {
        this->mImpl->sendPackTo(conn, pack);
    }

    void SyncLink::broadcastPack(std::string const& pack) {
        this->mImpl->broadcastPack(pack);
    }

    void SyncLink::forwardPack(std::string const& pack, NodeId excludeNode) {
        this->mImpl->forwardPack(pack, excludeNode);
    }

    void SyncLink::checkIdle(int64_t now) {
        this->mImpl->checkIdle(now);
    }

}
