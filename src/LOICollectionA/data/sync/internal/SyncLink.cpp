#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <asio.hpp>

#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncProtocol.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/internal/SyncControl.h"
#include "LOICollectionA/data/sync/internal/SyncData.h"
#include "LOICollectionA/data/sync/internal/SyncFrame.h"
#include "LOICollectionA/data/sync/internal/SyncLink.h"

namespace LOICollection::data::sync::service_detail {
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

        this->mAcceptThread = std::thread([this]() -> void { this->acceptLoop(); });
        for (auto const& node : this->mCore.config.nodes) {
            if (node.id == this->mCore.config.nodeId)
                continue;
            if (this->mCore.config.nodeId < node.id)
                this->mDialThreads.emplace_back([this, node]() -> void { this->dialLoop(node); });
        }
        return {};
    }

    void SyncLink::stop() {
        if (this->mAcceptor) {
            asio::error_code ec;
            this->mAcceptor->close(ec);
        }
        this->mCore.notify();

        std::vector<std::shared_ptr<Connection>> conns;
        {
            std::lock_guard lock(this->mConnMutex);
            for (auto& [node, conn] : this->mConnections)
                if (conn)
                    conns.push_back(conn);
            for (auto& conn : this->mRetired)
                if (conn)
                    conns.push_back(conn);
            this->mConnections.clear();
            this->mRetired.clear();
        }
        for (auto& conn : conns)
            conn->close();

        if (this->mAcceptThread.joinable())
            this->mAcceptThread.join();
        for (auto& thread : this->mDialThreads)
            if (thread.joinable())
                thread.join();
        this->mDialThreads.clear();

        {
            std::unique_lock lock(this->mWorkersMutex);
            this->mWorkersCv.wait_for(lock, std::chrono::seconds(15), [&]() -> bool {
                return this->mActiveHandshakes <= 0;
            });
        }
        this->reapHandshakeWorkers();
        std::vector<HandshakeWorker> workers;
        {
            std::lock_guard lock(this->mWorkersMutex);
            workers.swap(this->mHandshakeWorkers);
        }
        for (auto& worker : workers)
            if (worker.thread.joinable())
                worker.thread.join();

        for (auto& conn : conns)
            if (conn)
                conn->joinThreads();
        this->mAcceptor.reset();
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

    bool SyncLink::readFrameStall(asio::ip::tcp::socket& socket, std::string& out) {
        return this->readFrameImpl(
            socket, steadyMs() + kIdleTimeoutMs, kFrameStallMs, true,
            this->mCore.config.transport.maxFrameBytes, out
        );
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

    std::shared_ptr<Connection> SyncLink::connectPeer(asio::ip::tcp::endpoint const& endpoint) {
        auto context = makeShared<asio::io_context>();
        auto conn = makeShared<Connection>(context);
        asio::error_code result = asio::error::operation_aborted;
        asio::steady_timer timer(*context);
        timer.expires_after(std::chrono::milliseconds(kConnectTimeoutMs));
        timer.async_wait([&](asio::error_code ec) {
            if (ec)
                return;
            asio::error_code ignored;
            conn->socket.close(ignored);
        });
        conn->socket.open(endpoint.protocol(), result);
        if (result)
            return {};
        conn->socket.async_connect(endpoint, [&](asio::error_code ec) {
            result = ec;
            timer.cancel();
        });
        context->run();
        if (result)
            return {};
        conn->socket.non_blocking(true, result);
        if (result)
            return {};
        return conn;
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

    void SyncLink::sendMessage(
        std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message
    ) {
        if (!conn || !conn->alive || !conn->ready)
            return;
        auto encoded = encodeMessage(message);
        if (!encoded.has_value()) {
            this->mCore.runtime.logWarn("DatabaseSync message encode failed: " + encoded.error().message());
            return;
        }
        if (!conn->sendSecure(type, *encoded)) {
            conn->close();
            this->mCore.notify();
        }
    }

    void SyncLink::sendMessage(
        std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage&& message
    ) {
        this->sendMessage(conn, type, static_cast<SyncMessage const&>(message));
    }

    std::vector<std::shared_ptr<Connection>> SyncLink::connectionSnapshot() {
        std::vector<std::shared_ptr<Connection>> out;
        std::lock_guard lock(this->mConnMutex);
        out.reserve(this->mConnections.size());
        for (auto const& [node, conn] : this->mConnections)
            if (conn && conn->alive)
                out.push_back(conn);
        return out;
    }

    std::shared_ptr<Connection> SyncLink::connectionFor(NodeId node) {
        std::lock_guard lock(this->mConnMutex);
        auto it = this->mConnections.find(node);
        if (it == this->mConnections.end() || !it->second || !it->second->alive)
            return {};
        return it->second;
    }

    void SyncLink::broadcast(MessageType type, SyncMessage const& message) {
        auto conns = this->connectionSnapshot();
        for (auto const& conn : conns)
            this->sendMessage(conn, type, message);
    }

    void SyncLink::checkIdle(std::int64_t now) {
        auto conns = this->connectionSnapshot();
        for (auto const& conn : conns) {
            if (conn && conn->alive && now - conn->lastSeen > kIdleTimeoutMs)
                conn->close();
        }
        this->reapConnections();
    }

    void SyncLink::reapConnections() {
        std::vector<std::shared_ptr<Connection>> dead;
        std::vector<NodeId> lost;
        {
            std::lock_guard lock(this->mConnMutex);
            for (auto it = this->mConnections.begin(); it != this->mConnections.end();) {
                if (!it->second || !it->second->alive) {
                    if (it->second) {
                        it->second->close();
                        lost.push_back(it->first);
                    }
                    dead.push_back(std::move(it->second));
                    it = this->mConnections.erase(it);
                } else {
                    ++it;
                }
            }
            for (auto& conn : this->mRetired)
                if (conn)
                    dead.push_back(std::move(conn));
            this->mRetired.clear();
        }
        for (auto& conn : dead)
            if (conn)
                conn->joinThreads();
        for (auto id : lost) {
            if (this->mData)
                this->mData->markDirtyConnection(id);
            this->mCore.runtime.logInfo(
                "DatabaseSync disconnected from node " + std::to_string(id)
                + ", " + this->mControl->onlineText() + " nodes online"
            );
        }
    }

    void SyncLink::writerLoop(std::shared_ptr<Connection> conn) {
        while (conn->alive) {
            std::string body;
            {
                std::unique_lock lock(conn->queueMutex);
                conn->queueCv.wait(lock, [&]() -> bool {
                    return !conn->queue.empty() || conn->queueClosed || !conn->alive;
                });
                if (!conn->alive || conn->queueClosed)
                    break;
                body = std::move(conn->queue.front());
                conn->queue.pop_front();
                conn->queuedBytes = conn->queuedBytes >= body.size()
                    ? conn->queuedBytes - body.size()
                    : 0;
                conn->queueCv.notify_all();
            }
            std::string frame;
            frame.reserve(body.size() + 4);
            putU32(frame, static_cast<std::uint32_t>(body.size()));
            frame.append(body);
            if (!this->writeAll(conn->socket, frame)) {
                conn->close();
                break;
            }
        }
        conn->close();
        this->mCore.notify();
    }

    void SyncLink::readerLoop(std::shared_ptr<Connection> conn) {
        while (conn->alive) {
            std::string body;
            if (!this->readFrameStall(conn->socket, body))
                break;
            conn->lastSeen = steadyMs();
            auto frame = conn->session.open(body);
            if (!frame.has_value()) {
                this->mCore.runtime.logWarn(
                    "DatabaseSync rejected frame from node " + std::to_string(conn->nodeId)
                    + ": " + frame.error().message()
                );
                break;
            }
            try {
                this->dispatch(conn, *frame);
            } catch (...) {
                break;
            }
            this->mCore.notify();
        }
        conn->close();
        this->mCore.notify();
    }

    void SyncLink::attachConnection(std::shared_ptr<Connection> conn) {
        if (this->mCore.stopping.load() || !this->mCore.running.load()) {
            conn->close();
            return;
        }
        conn->ready = true;
        conn->lastSeen = steadyMs();
        {
            std::lock_guard lock(this->mConnMutex);
            if (auto existing = this->mConnections.find(conn->nodeId);
                existing != this->mConnections.end()) {
                if (existing->second) {
                    existing->second->close();
                    this->mRetired.push_back(existing->second);
                }
                existing->second = conn;
            } else {
                this->mConnections.emplace(conn->nodeId, conn);
            }
        }
        this->mCore.runtime.logInfo(
            "DatabaseSync connected to node " + std::to_string(conn->nodeId)
            + ", " + this->mControl->onlineText() + " nodes online"
        );

        conn->readerThread = std::thread([this, conn]() -> void { this->readerLoop(conn); });
        conn->writerThread = std::thread([this, conn]() -> void { this->writerLoop(conn); });
        this->onConnectionReady(conn);
        if (this->mData)
            this->mData->markDirtyConnection(conn->nodeId);
        this->mCore.notify();
    }

    void SyncLink::onConnectionReady(std::shared_ptr<Connection> const& conn) {
        SyncMessage ready = this->mControl->readyMessage();
        ready.nodeId = this->mCore.config.nodeId;
        this->sendMessage(conn, MessageType::Ready, ready);
        this->mData->sendSchemas(conn);
        this->mData->sendAllVectors(conn);
        auto tasks = this->mControl->connectionReadyTasks();
        for (auto const& task : tasks)
            this->sendMessage(conn, task.type, task.message);
    }

    void SyncLink::dialLoop(SyncNodeConfig node) {
        while (this->mCore.running.load() && !this->mCore.stopping.load()) {
            auto existing = this->connectionFor(node.id);
            if (existing) {
                this->mCore.waitDelay(200);
                continue;
            }

            asio::error_code ec;
            auto address = asio::ip::make_address(node.address, ec);
            std::vector<asio::ip::tcp::endpoint> endpoints;
            if (ec) {
                asio::ip::tcp::resolver resolver(*this->mCore.io);
                auto resolved = resolver.resolve(node.address, std::to_string(node.port), ec);
                if (ec) {
                    this->mCore.waitDelay(1000);
                    continue;
                }
                for (auto const& entry : resolved)
                    endpoints.push_back(entry.endpoint());
            } else {
                endpoints.emplace_back(address, node.port);
            }

            std::shared_ptr<Connection> conn;
            for (auto const& endpoint : endpoints) {
                if (!this->mCore.running.load() || this->mCore.stopping.load())
                    break;
                auto candidate = this->connectPeer(endpoint);
                if (!candidate)
                    continue;
                conn = std::move(candidate);
                break;
            }
            if (!conn) {
                this->mCore.waitDelay(500);
                continue;
            }

            if (!this->initiatorHandshake(conn->socket, node.id, conn->session)) {
                asio::error_code ignored;
                conn->socket.close(ignored);
                this->mCore.waitDelay(500);
                continue;
            }

            conn->nodeId = node.id;
            this->attachConnection(conn);
        }
    }

    void SyncLink::handleAccepted(std::string const& remoteIp, asio::ip::tcp::socket socket) {
        auto conn = makeShared<Connection>(this->mCore.io);
        conn->socket = std::move(socket);
        NodeId remote = 0;
        bool ok = false;
        try {
            ok = this->responderHandshake(conn->socket, remote, conn->session);
        } catch (...) {
            ok = false;
        }
        if (!ok) {
            this->recordAuthFailure(remoteIp);
            asio::error_code ignored;
            conn->socket.close(ignored);
            return;
        }

        this->recordAuthSuccess(remoteIp);
        conn->nodeId = remote;
        this->attachConnection(conn);
    }

    void SyncLink::handleAcceptedGuarded(std::string remoteIp, asio::ip::tcp::socket socket) {
        try {
            this->handleAccepted(remoteIp, std::move(socket));
        } catch (...) {
        }
        {
            std::lock_guard lock(this->mWorkersMutex);
            if (this->mActiveHandshakes > 0)
                this->mActiveHandshakes -= 1;
            auto it = this->mHandshakeByIp.find(remoteIp);
            if (it != this->mHandshakeByIp.end() && --it->second <= 0)
                this->mHandshakeByIp.erase(it);
        }
        this->mWorkersCv.notify_all();
    }

    bool SyncLink::spawnHandshakeWorker(std::string const& ip, asio::ip::tcp::socket socket) {
        std::lock_guard lock(this->mWorkersMutex);
        int limit = this->isIpBanned(ip) ? 1 : kMaxHandshakesPerIp;
        auto it = this->mHandshakeByIp.find(ip);
        int activeIp = it == this->mHandshakeByIp.end() ? 0 : it->second;
        if (this->mActiveHandshakes >= this->mCore.config.maxConcurrentHandshakes
            || activeIp >= limit)
            return false;

        auto done = makeShared<std::atomic<bool>>(false);
        this->mHandshakeWorkers.push_back(HandshakeWorker{ std::thread{}, done });
        try {
            this->mHandshakeWorkers.back().thread = std::thread(
                [this, ip, socket = std::move(socket), done]() mutable -> void {
                    this->handleAcceptedGuarded(ip, std::move(socket));
                    done->store(true);
                }
            );
        } catch (...) {
            this->mHandshakeWorkers.pop_back();
            this->mWorkersCv.notify_all();
            return false;
        }
        this->mActiveHandshakes += 1;
        this->mHandshakeByIp[ip] = activeIp + 1;
        return true;
    }

    void SyncLink::reapHandshakeWorkers() {
        std::vector<HandshakeWorker> finished;
        {
            std::lock_guard lock(this->mWorkersMutex);
            for (auto it = this->mHandshakeWorkers.begin(); it != this->mHandshakeWorkers.end();) {
                if (it->done && it->done->load()) {
                    finished.push_back(std::move(*it));
                    it = this->mHandshakeWorkers.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto& worker : finished)
            if (worker.thread.joinable())
                worker.thread.join();
    }

    void SyncLink::acceptLoop() {
        asio::error_code ec;
        this->mAcceptor->non_blocking(true, ec);

        while (this->mCore.running.load() && !this->mCore.stopping.load()) {
            this->reapHandshakeWorkers();
            asio::ip::tcp::socket socket(*this->mCore.io);
            this->mAcceptor->accept(socket, ec);
            if (ec) {
                if (this->mCore.stopping.load() || !this->mCore.running.load())
                    break;
                if (ec != asio::error::would_block && ec != asio::error::try_again) {
                    this->mCore.waitDelay(100);
                    continue;
                }
                this->mCore.waitDelay(10);
                continue;
            }

            asio::error_code ignored;
            socket.non_blocking(true, ignored);
            std::string remoteIp = socketRemoteAddress(socket);
            if (!this->checkIngressRateLimit(remoteIp)) {
                this->mCore.runtime.recordRateLimited();
                continue;
            }
            if (!this->spawnHandshakeWorker(remoteIp, std::move(socket))) {
                this->mCore.runtime.recordRateLimited();
                continue;
            }
        }
    }

    void SyncLink::dispatch(std::shared_ptr<Connection> const& conn, FrameData const& frame) {
        if (frame.type == MessageType::Ping) {
            SyncMessage pong;
            pong.nodeId = this->mCore.config.nodeId;
            this->sendMessage(conn, MessageType::Pong, pong);
            return;
        }
        if (frame.type == MessageType::Pong)
            return;

        auto decoded = decodeMessage(frame.type, frame.payload);
        if (!decoded.has_value()) {
            this->mCore.runtime.logWarn(
                "DatabaseSync invalid message from node " + std::to_string(conn->nodeId)
                + ": " + decoded.error().message()
            );
            return;
        }

        if (decoded->nodeId != conn->nodeId) {
            this->mCore.warnThrottled(
                "sender:" + std::to_string(conn->nodeId),
                "DatabaseSync rejected message with mismatched sender identity from node "
                + std::to_string(decoded->nodeId)
            );
            return;
        }

        switch (frame.type) {
            case MessageType::Ready: {
                bool match = false;
                {
                    std::lock_guard lock(this->mConnMutex);
                    auto it = this->mConnections.find(conn->nodeId);
                    match = it != this->mConnections.end() && it->second == conn;
                }
                if (!match)
                    conn->close();
                break;
            }
            case MessageType::VoteRequest: this->mControl->handleVoteRequest(conn, *decoded); break;
            case MessageType::VoteResponse: this->mControl->handleVoteResponse(conn, *decoded); break;
            case MessageType::Heartbeat: this->mControl->handleHeartbeat(conn, *decoded); break;
            case MessageType::HeartbeatAck: break;
            case MessageType::TreeUpdate: this->mControl->handleTreeUpdate(conn, *decoded); break;
            case MessageType::LeaseRequest: this->mControl->handleLeaseRequest(conn, *decoded); break;
            case MessageType::LeaseGrant: this->mControl->handleLeaseGrant(*decoded); break;
            case MessageType::Redirect: break;
            case MessageType::Vectors: this->mData->handleVectors(conn, *decoded); break;
            case MessageType::ChangeBatch: this->mData->handleChangeBatch(conn, *decoded); break;
            case MessageType::RequestRange: this->mData->handleRequestRange(conn, *decoded); break;
            case MessageType::Ack: this->mData->handleAck(conn, *decoded); break;
            case MessageType::SchemaList: this->mData->handleSchemaList(conn, *decoded); break;
            case MessageType::SnapshotRequest: this->mData->handleSnapshotRequest(conn, *decoded); break;
            case MessageType::SnapshotBegin: this->mData->handleSnapshotBegin(conn, *decoded); break;
            case MessageType::SnapshotChunk: this->mData->handleSnapshotChunk(conn, *decoded); break;
            case MessageType::SnapshotEnd: this->mData->handleSnapshotEnd(conn, *decoded); break;
            case MessageType::Error:
                this->mCore.runtime.logWarn(
                    "DatabaseSync peer " + std::to_string(conn->nodeId) + " error: " + decoded->text
                );
                break;
            case MessageType::Ping:
            case MessageType::Pong:
                break;
            default: break;
        }
    }
}
