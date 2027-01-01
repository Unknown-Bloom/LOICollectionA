#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <asio.hpp>

#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sync/SyncBatch.h"
#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncProtocol.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/internal/SyncControl.h"
#include "LOICollectionA/data/sync/internal/SyncData.h"
#include "LOICollectionA/data/sync/internal/SyncFrame.h"
#include "LOICollectionA/data/sync/internal/SyncLink.h"

namespace LOICollection::data::sync::service_detail {
    namespace {
        FramePriority priorityOf(MessageType type) {
            switch (type) {
                case MessageType::Ready:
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

    SyncLink::SyncLink(SyncCore& core) : mCore(core) {}

    void SyncLink::bind(SyncControl& control, SyncData& data) {
        this->mControl = &control;
        this->mData = &data;
    }

    ll::Expected<void> SyncLink::start() {
        asio::error_code ec;
        auto address = asio::ip::make_address(this->mCore.config.bindAddress, ec);
        if (ec)
            return ll::makeStringError("invalid database sync bind address: " + this->mCore.config.bindAddress);

        this->mAcceptor = makeOwned<asio::ip::tcp::acceptor>(*this->mCore.io);
        auto protocol = address.is_v6() ? asio::ip::tcp::v6() : asio::ip::tcp::v4();
        this->mAcceptor->open(protocol, ec);
        if (!ec)
            ec = this->mAcceptor->set_option(asio::socket_base::reuse_address(true), ec);
        if (!ec)
            this->mAcceptor->bind(asio::ip::tcp::endpoint(address, this->mCore.config.port), ec);
        if (!ec)
            ec = this->mAcceptor->listen(asio::socket_base::max_listen_connections, ec);
        if (ec)
            return ll::makeStringError("database sync listen failed: " + ec.message());

        this->mCore.workers = makeOwned<asio::thread_pool>(
            static_cast<std::size_t>(this->mCore.config.transport.workerThreads)
        );
        this->mCore.work = makeOwned<asio::executor_work_guard<asio::io_context::executor_type>>(
            asio::make_work_guard(*this->mCore.io)
        );
        auto threadCount = std::max(1, this->mCore.config.transport.ioThreads);
        for (int i = 0; i < threadCount; ++i)
            this->mCore.ioThreads.emplace_back([this]() -> void { this->mCore.io->run(); });

        this->startAccept();
        this->startMaintenance();
        return {};
    }

    void SyncLink::stop() {
        if (this->mCore.stopping.exchange(true))
            return;
        this->mCore.running.store(false);
        this->mCore.notify();

        if (this->mCore.work)
            this->mCore.work->reset();
        this->mCore.io->stop();
        for (auto& thread : this->mCore.ioThreads)
            if (thread.joinable())
                thread.join();
        this->mCore.ioThreads.clear();
        if (this->mCore.workers) {
            this->mCore.workers->join();
            this->mCore.workers.reset();
        }
        this->mCore.work.reset();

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
        for (auto& conn : conns) {
            bool expected = true;
            if (conn->alive.compare_exchange_strong(expected, false)) {
                asio::error_code ec;
                conn->socket.close(ec);
            }
        }
        if (this->mAcceptor) {
            asio::error_code ec;
            this->mAcceptor->close(ec);
            this->mAcceptor.reset();
        }
        this->mMaintenanceTimer.reset();

        this->mCore.io = makeShared<asio::io_context>();
        this->mCore.floodSeen.clear();
        this->mCore.nextMessageId.store(0);
    }

    std::vector<std::shared_ptr<Connection>> SyncLink::connectionSnapshot() {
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

    std::shared_ptr<Connection> SyncLink::connectionFor(NodeId node) {
        std::lock_guard lock(this->mConnMutex);
        auto it = this->mConnections.find(node);
        if (it == this->mConnections.end() || !it->second || !it->second->alive.load())
            return {};
        return it->second;
    }

    std::vector<std::shared_ptr<Connection>> SyncLink::neighborsExcept(NodeId node) {
        std::vector<std::shared_ptr<Connection>> out;
        std::lock_guard lock(this->mConnMutex);
        for (auto const& [id, conn] : this->mConnections) {
            if (id == node || !conn || !conn->alive.load() || !conn->ready.load())
                continue;
            out.push_back(conn);
        }
        return out;
    }

    bool SyncLink::isControlMessage(MessageType type) const noexcept {
        return priorityOf(type) == FramePriority::Control;
    }

    void SyncLink::startAccept() {
        if (!this->mCore.running.load() || this->mCore.stopping.load() || !this->mAcceptor)
            return;
        this->mAcceptor->async_accept(
            [this](asio::error_code ec, asio::ip::tcp::socket socket) -> void {
                this->handleAccept(ec, std::move(socket));
            }
        );
    }

    void SyncLink::handleAccept(asio::error_code ec, asio::ip::tcp::socket socket) {
        if (ec) {
            if (!this->mCore.stopping.load() && this->mCore.running.load()) {
                auto timer = makeShared<asio::steady_timer>(*this->mCore.io);
                timer->expires_after(std::chrono::milliseconds(100));
                timer->async_wait([this, timer](asio::error_code) -> void {
                    this->startAccept();
                });
            }
            return;
        }
        asio::error_code ignored;
        socket.non_blocking(true, ignored);
        auto remoteIp = socketRemoteAddress(socket);
        if (!this->checkIngressRateLimit(remoteIp) || !this->tryBeginHandshake(remoteIp)) {
            this->mCore.runtime.recordRateLimited();
            asio::error_code closeEc;
            socket.close(closeEc);
            this->startAccept();
            return;
        }
        auto conn = makeShared<Connection>(this->mCore.io, std::move(socket));
        this->mCore.postWorker([this, conn, remoteIp]() -> void {
            this->handshakeResponder(conn, remoteIp);
        });
        this->startAccept();
    }

    bool SyncLink::tryBeginHandshake(std::string const& ip) {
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

    void SyncLink::endHandshake(std::string const& ip) {
        std::lock_guard lock(this->mHandshakeMutex);
        if (this->mActiveHandshakes > 0)
            --this->mActiveHandshakes;
        auto it = this->mHandshakeByIp.find(ip);
        if (it != this->mHandshakeByIp.end() && --it->second <= 0)
            this->mHandshakeByIp.erase(it);
    }

    void SyncLink::handshakeResponder(std::shared_ptr<Connection> conn, std::string remoteIp) {
        conn->handshaking.store(true);
        NodeId remote = 0;
        bool ok = false;
        try {
            ok = this->responderHandshake(conn->socket, remote, conn->session);
        } catch (...) {
            ok = false;
        }
        conn->handshaking.store(false);
        this->endHandshake(remoteIp);
        if (!ok || this->mCore.stopping.load() || !this->mCore.running.load()) {
            this->recordAuthFailure(remoteIp);
            asio::error_code ec;
            conn->socket.close(ec);
            return;
        }
        this->recordAuthSuccess(remoteIp);
        conn->nodeId = remote;
        asio::error_code ec;
        conn->socket.non_blocking(true, ec);
        asio::post(*this->mCore.io, [this, conn]() -> void {
            if (this->mCore.stopping.load() || !this->mCore.running.load()) {
                asio::error_code closeEc;
                conn->socket.close(closeEc);
                return;
            }
            this->attachConnection(conn);
        });
    }

    void SyncLink::startMaintenance() {
        if (!this->mCore.running.load() || this->mCore.stopping.load())
            return;
        if (!this->mMaintenanceTimer)
            this->mMaintenanceTimer = makeShared<asio::steady_timer>(*this->mCore.io);
        this->mMaintenanceTimer->expires_after(std::chrono::milliseconds(10));
        this->mMaintenanceTimer->async_wait([this](asio::error_code ec) -> void {
            if (ec || this->mCore.stopping.load() || !this->mCore.running.load())
                return;
            this->maintenance();
        });
    }

    void SyncLink::maintenance() {
        auto selfId = this->mCore.config.nodeId;
        auto now = steadyMs();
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

    void SyncLink::pruneBackupConnections() {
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

    void SyncLink::dialNode(NodeId target) {
        {
            std::lock_guard lock(this->mConnMutex);
            if (this->mDialing.contains(target) || this->mConnections.contains(target))
                return;
            this->mDialing.insert(target);
        }
        auto node = this->mCore.config.findNode(target);
        if (!node) {
            std::lock_guard lock(this->mConnMutex);
            this->mDialing.erase(target);
            return;
        }
        auto socket = makeShared<asio::ip::tcp::socket>(*this->mCore.io);
        auto timer = makeShared<asio::steady_timer>(*this->mCore.io);
        asio::error_code ec;
        [[maybe_unused]] auto address = asio::ip::make_address(node->address, ec);
        if (!ec) {
            this->beginConnect(target, socket, timer);
            return;
        }
        auto resolver = makeShared<asio::ip::tcp::resolver>(*this->mCore.io);
        auto addressText = node->address;
        auto portText = std::to_string(node->port);
        resolver->async_resolve(
            addressText, portText,
            [this, target, socket, timer, resolver, addressText, portText](
                asio::error_code resolveEc, asio::ip::tcp::resolver::results_type results
            ) -> void {
                (void)resolver;
                (void)addressText;
                (void)portText;
                if (resolveEc || results.empty() || this->mCore.stopping.load()) {
                    std::lock_guard lock(this->mConnMutex);
                    this->mDialing.erase(target);
                    return;
                }
                asio::error_code openEc;
                auto endpoint = results.begin()->endpoint();
                socket->open(endpoint.protocol(), openEc);
                if (openEc) {
                    std::lock_guard lock(this->mConnMutex);
                    this->mDialing.erase(target);
                    return;
                }
                this->beginConnect(target, socket, timer);
            }
        );
    }

    void SyncLink::beginConnect(
        NodeId target, std::shared_ptr<asio::ip::tcp::socket> socket,
        std::shared_ptr<asio::steady_timer> timer
    ) {
        auto node = this->mCore.config.findNode(target);
        if (!node) {
            std::lock_guard lock(this->mConnMutex);
            this->mDialing.erase(target);
            return;
        }
        auto endpoint = asio::ip::tcp::endpoint(asio::ip::make_address(node->address), node->port);
        asio::error_code openEc;
        if (!socket->is_open()) {
            socket->open(endpoint.protocol(), openEc);
            if (openEc) {
                std::lock_guard lock(this->mConnMutex);
                this->mDialing.erase(target);
                return;
            }
        }
        timer->expires_after(std::chrono::milliseconds(kConnectTimeoutMs));
        timer->async_wait([socket, target](asio::error_code waitEc) -> void {
            (void)target;
            if (!waitEc) {
                asio::error_code closeEc;
                socket->close(closeEc);
            }
        });
        socket->async_connect(endpoint, [this, target, socket, timer](
            asio::error_code connectEc
        ) -> void {
            timer->cancel();
            if (connectEc || this->mCore.stopping.load() || !this->mCore.running.load()) {
                asio::error_code closeEc;
                socket->close(closeEc);
                std::lock_guard lock(this->mConnMutex);
                this->mDialing.erase(target);
                return;
            }
            asio::error_code ec;
            socket->non_blocking(true, ec);
            auto conn = makeShared<Connection>(this->mCore.io, std::move(*socket));
            conn->nodeId = target;
            conn->initiator = true;
            this->mCore.postWorker([this, conn, timer]() -> void {
                this->handshakeInitiator(conn, timer);
            });
        });
    }

    void SyncLink::handshakeInitiator(
        std::shared_ptr<Connection> conn, std::shared_ptr<asio::steady_timer> timer
    ) {
        (void)timer;
        conn->handshaking.store(true);
        bool ok = false;
        try {
            ok = this->initiatorHandshake(conn->socket, conn->nodeId, conn->session);
        } catch (...) {
            ok = false;
        }
        conn->handshaking.store(false);
        if (!ok || this->mCore.stopping.load() || !this->mCore.running.load()) {
            asio::error_code ec;
            conn->socket.close(ec);
            std::lock_guard lock(this->mConnMutex);
            this->mDialing.erase(conn->nodeId);
            return;
        }
        asio::post(*this->mCore.io, [this, conn]() -> void {
            {
                std::lock_guard lock(this->mConnMutex);
                this->mDialing.erase(conn->nodeId);
            }
            if (this->mCore.stopping.load() || !this->mCore.running.load()) {
                asio::error_code ec;
                conn->socket.close(ec);
                return;
            }
            this->attachConnection(conn);
        });
    }

    void SyncLink::attachConnection(std::shared_ptr<Connection> conn) {
        if (this->mCore.stopping.load() || !this->mCore.running.load()) {
            asio::error_code ec;
            conn->socket.close(ec);
            return;
        }
        conn->ready.store(true);
        conn->lastSeen.store(steadyMs());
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

    void SyncLink::onConnectionReady(std::shared_ptr<Connection> const& conn) {
        if (!this->mControl || !this->mData)
            return;
        SyncMessage ready = this->mControl->readyMessage();
        ready.nodeId = this->mCore.config.nodeId;
        this->sendMessage(conn, MessageType::Ready, ready);
        this->mData->sendSchemas(conn);
        this->mData->sendAllVectors(conn);
        auto tasks = this->mControl->connectionReadyTasks();
        for (auto const& task : tasks)
            this->sendMessage(conn, task.type, task.message);
        this->mControl->announceSelf();
    }

    void SyncLink::onConnectionClosed(std::shared_ptr<Connection> const& conn) {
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

    void SyncLink::sendEncoded(
        std::shared_ptr<Connection> const& conn, MessageType type, std::string_view payload
    ) {
        if (!conn || !conn->alive.load() || !conn->ready.load())
            return;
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

    void SyncLink::sendMessage(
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

    void SyncLink::sendMessage(
        std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage&& message
    ) {
        this->sendMessage(conn, type, static_cast<SyncMessage const&>(message));
    }

    void SyncLink::broadcast(MessageType type, SyncMessage const& message) {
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

    void SyncLink::sendRouted(NodeId target, MessageType type, SyncMessage const& message) {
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

    void SyncLink::sendReply(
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

    void SyncLink::sendPackTo(std::shared_ptr<Connection> const& conn, std::string_view pack) {
        if (!conn || !conn->alive.load() || !conn->ready.load())
            return;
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

    void SyncLink::broadcastPack(std::string const& pack) {
        for (auto const& conn : this->connectionSnapshot())
            this->sendPackTo(conn, pack);
    }

    void SyncLink::forwardPack(std::string const& pack, NodeId excludeNode) {
        for (auto const& conn : this->connectionSnapshot()) {
            if (conn->nodeId == excludeNode)
                continue;
            this->sendPackTo(conn, pack);
        }
    }

    void SyncLink::forwardMessage(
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

    void SyncLink::startRead(std::shared_ptr<Connection> conn) {
        asio::post(conn->strand, [this, conn]() -> void {
            if (!conn->alive.load() || this->mCore.stopping.load())
                return;
            this->readHeader(conn);
        });
    }

    void SyncLink::readHeader(std::shared_ptr<Connection> conn) {
        if (!conn->readTimer)
            conn->readTimer = makeShared<asio::steady_timer>(*this->mCore.io);
        conn->readTimer->expires_after(
            std::chrono::milliseconds(this->mCore.config.transport.frameDeadlineMs)
        );
        conn->readTimer->async_wait(asio::bind_executor(
            conn->strand, [this, conn](asio::error_code ec) -> void {
                if (!ec) {
                    conn->close();
                    this->onConnectionClosed(conn);
                }
            }
        ));
        auto header = makeShared<std::array<char, 4>>();
        asio::async_read(
            conn->socket, asio::buffer(header->data(), 4), asio::bind_executor(
                conn->strand,
                [this, conn, header](asio::error_code ec, std::size_t) -> void {
                    if (conn->readTimer)
                        conn->readTimer->cancel();
                    if (ec || !conn->alive.load()) {
                        conn->close();
                        this->onConnectionClosed(conn);
                        return;
                    }
                    auto length = readU32(header->data());
                    if (length == 0 || length > this->mCore.config.transport.maxFrameBytes) {
                        conn->close();
                        this->onConnectionClosed(conn);
                        return;
                    }
                    this->readBody(conn, length);
                }
            )
        );
    }

    void SyncLink::readBody(std::shared_ptr<Connection> conn, std::uint32_t size) {
        auto body = makeShared<std::string>(size, '\0');
        conn->readTimer->expires_after(
            std::chrono::milliseconds(this->mCore.config.transport.frameDeadlineMs)
        );
        conn->readTimer->async_wait(asio::bind_executor(
            conn->strand, [this, conn](asio::error_code ec) -> void {
                if (!ec) {
                    conn->close();
                    this->onConnectionClosed(conn);
                }
            }
        ));
        asio::async_read(
            conn->socket, asio::buffer(*body), asio::bind_executor(
                conn->strand,
                [this, conn, body](asio::error_code ec, std::size_t) -> void {
                    if (conn->readTimer)
                        conn->readTimer->cancel();
                    if (ec || !conn->alive.load()) {
                        conn->close();
                        this->onConnectionClosed(conn);
                        return;
                    }
                    conn->lastSeen.store(steadyMs());
                    this->handleFrame(conn, FrameData{ MessageType::Error, std::move(*body) });
                }
            )
        );
    }

    void SyncLink::handleFrame(std::shared_ptr<Connection> conn, FrameData frame) {
        FrameData opened;
        if (!conn->openFrom(frame.payload, opened)) {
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

    void SyncLink::dispatchOffload(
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

    void SyncLink::dispatchMessage(
        std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message
    ) {
        switch (type) {
            case MessageType::Ready: {
                if (this->mControl)
                    this->mControl->handleReady(conn, message);
                break;
            }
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

    void SyncLink::startWrite(std::shared_ptr<Connection> conn) {
        asio::post(conn->strand, [this, conn]() -> void {
            if (!conn->alive.load() || this->mCore.stopping.load())
                return;
            std::string frame;
            if (!conn->dequeueSealed(frame))
                return;
            auto buffer = makeShared<std::string>(std::move(frame));
            if (!conn->writeTimer)
                conn->writeTimer = makeShared<asio::steady_timer>(*this->mCore.io);
            conn->writeTimer->expires_after(
                std::chrono::milliseconds(this->mCore.config.transport.writeStallMs)
            );
            conn->writeTimer->async_wait(asio::bind_executor(
                conn->strand, [this, conn](asio::error_code ec) -> void {
                    if (!ec) {
                        conn->close();
                        this->onConnectionClosed(conn);
                    }
                }
            ));
            asio::async_write(
                conn->socket, asio::buffer(*buffer), asio::bind_executor(
                    conn->strand,
                    [this, conn, buffer](asio::error_code ec, std::size_t) -> void {
                        if (conn->writeTimer)
                            conn->writeTimer->cancel();
                        if (ec || !conn->alive.load()) {
                            conn->close();
                            this->onConnectionClosed(conn);
                            return;
                        }
                        this->startWrite(conn);
                    }
                )
            );
        });
    }

    void SyncLink::checkIdle(std::int64_t now) {
        for (auto const& conn : this->connectionSnapshot()) {
            if (conn && conn->alive.load() && now - conn->lastSeen.load() > kIdleTimeoutMs) {
                conn->close();
                this->onConnectionClosed(conn);
            }
        }
    }

    bool SyncLink::transientError(asio::error_code const& ec) const noexcept {
        return ec == asio::error::would_block || ec == asio::error::try_again
            || ec == asio::error::in_progress;
    }

    bool SyncLink::readExactUntil(
        asio::ip::tcp::socket& socket, char* data, std::size_t size, std::int64_t deadline
    ) {
        std::size_t got = 0;
        while (got < size) {
            if (steadyMs() >= deadline || this->mCore.stopping.load() || !this->mCore.running.load())
                return false;
            asio::error_code ec;
            auto count = socket.read_some(asio::buffer(data + got, size - got), ec);
            if (!ec) {
                got += count;
                continue;
            }
            if (!this->transientError(ec))
                return false;
            this->mCore.waitDelay(1);
        }
        return true;
    }

    bool SyncLink::readFrameImpl(
        asio::ip::tcp::socket& socket, std::int64_t deadline, int stallMs, bool refresh,
        std::size_t maxBytes, std::string& out
    ) {
        char header[4];
        if (refresh) {
            if (!this->readExactUntil(socket, header, 1, deadline))
                return false;
            if (!this->readExactUntil(socket, header + 1, 3, steadyMs() + stallMs))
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
                deadline = steadyMs() + stallMs;
            std::size_t step = std::min<std::size_t>(remaining, chunk.size());
            if (!this->readExactUntil(socket, chunk.data(), step, deadline))
                return false;
            out.append(chunk.data(), step);
            remaining -= step;
        }
        return true;
    }

    bool SyncLink::readFrameDeadline(
        asio::ip::tcp::socket& socket, std::chrono::steady_clock::time_point deadline,
        std::size_t maxBytes, std::string& out
    ) {
        auto limit = steadyMs()
            + std::chrono::duration_cast<std::chrono::milliseconds>(
                  deadline - std::chrono::steady_clock::now()
              ).count();
        return this->readFrameImpl(socket, limit, 0, false, maxBytes, out);
    }

    bool SyncLink::writeAll(asio::ip::tcp::socket& socket, std::string_view data) {
        std::size_t sent = 0;
        auto deadline = steadyMs() + kWriteStallMs;
        while (sent < data.size()) {
            if (steadyMs() >= deadline)
                return false;
            asio::error_code ec;
            auto count = socket.write_some(asio::buffer(data.data() + sent, data.size() - sent), ec);
            if (!ec) {
                sent += count;
                deadline = steadyMs() + kWriteStallMs;
                continue;
            }
            if (!this->transientError(ec))
                return false;
            this->mCore.waitDelay(1);
        }
        return true;
    }

    bool SyncLink::writeFrame(asio::ip::tcp::socket& socket, std::string_view body) {
        std::string header;
        header.reserve(4);
        putU32(header, static_cast<std::uint32_t>(body.size()));
        return this->writeAll(socket, header) && this->writeAll(socket, body);
    }

    bool SyncLink::sendPlain(asio::ip::tcp::socket& socket, MessageType type, std::string_view payload) {
        return this->writeFrame(socket, encodePlainBody(type, payload));
    }

    bool SyncLink::readPlainDeadline(
        asio::ip::tcp::socket& socket, std::chrono::steady_clock::time_point deadline,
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

    int SyncLink::handshakeTimeoutBudgetMs() const noexcept {
        int value = this->mCore.config.handshakeTimeoutMs >= 500 ? this->mCore.config.handshakeTimeoutMs : 8000;
        return std::min(value, kHandshakeStallMs);
    }

    bool SyncLink::markNonceUsed(std::array<std::uint8_t, 32> const& nonce) {
        auto now = steadyMs();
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

    bool SyncLink::checkPeerIdentityAllowed(NodeId peerId, std::array<std::uint8_t, 32> const& publicKey) {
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

    bool SyncLink::confirmPeerIdentity(NodeId peerId, std::array<std::uint8_t, 32> const& publicKey) {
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

    bool SyncLink::isIpBanned(std::string const& ip) {
        if (ip.empty())
            return false;
        std::lock_guard lock(this->mRateMutex);
        auto it = this->mIpStates.find(ip);
        return it != this->mIpStates.end() && it->second.banUntil > steadyMs();
    }

    bool SyncLink::checkIngressRateLimit(std::string const& ip) {
        if (ip.empty())
            return false;
        auto now = steadyMs();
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

    void SyncLink::recordAuthFailure(std::string const& ip) {
        if (ip.empty())
            return;
        auto now = steadyMs();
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

    void SyncLink::recordAuthSuccess(std::string const& ip) {
        if (ip.empty())
            return;
        auto now = steadyMs();
        std::lock_guard lock(this->mRateMutex);
        auto it = this->mIpStates.find(ip);
        if (it != this->mIpStates.end()) {
            it->second.failures = 0;
            it->second.banUntil = 0;
            it->second.tokens = 16.0;
            it->second.lastRefill = now;
        }
    }

    bool SyncLink::responderHandshake(
        asio::ip::tcp::socket& socket, NodeId& remoteNode, SecureSession& session
    ) {
        auto deadline = std::chrono::steady_clock::now()
            + std::chrono::milliseconds(this->handshakeTimeoutBudgetMs());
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
        localPeer.timestampMs = HlcClock::nowMilliseconds();
        localPeer.nonce = randomNonce();
        localPeer.identityKey = this->mCore.identity.publicKey;
        auto eph = SyncCrypto::generateEphemeral();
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

    bool SyncLink::initiatorHandshake(
        asio::ip::tcp::socket& socket, NodeId expectedNode, SecureSession& session
    ) {
        auto deadline = std::chrono::steady_clock::now()
            + std::chrono::milliseconds(this->handshakeTimeoutBudgetMs());
        HandshakeHello localHello;
        localHello.version = 3;
        localHello.peer.nodeId = this->mCore.config.nodeId;
        localHello.peer.timestampMs = HlcClock::nowMilliseconds();
        localHello.peer.nonce = randomNonce();
        localHello.peer.identityKey = this->mCore.identity.publicKey;
        auto eph = SyncCrypto::generateEphemeral();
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
}
