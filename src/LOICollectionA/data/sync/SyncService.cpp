#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <poll.h>
#endif

#include <asio.hpp>
#include <ll/api/Expected.h>

#include "LOICollectionA/utils/core/Hmac.h"

#include "LOICollectionA/data/sqlite/block/BlockStore.h"
#include "LOICollectionA/data/sqlite/block/WriteBatch.h"

#include "LOICollectionA/data/sync/Hlc.h"
#include "LOICollectionA/data/sync/IdentityStore.h"
#include "LOICollectionA/data/sync/SqliteSyncSource.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncCapture.h"
#include "LOICollectionA/data/sync/SyncJournal.h"
#include "LOICollectionA/data/sync/SyncProtocol.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/SyncService.h"
#include "LOICollectionA/data/sync/SyncSource.h"

namespace LOICollection::data::sync {
    struct Connection;

    namespace service_detail {
        constexpr std::size_t kMaxQueueBytes = 8u << 20;
        constexpr std::size_t kSnapshotRowsPerChunk = 256;
        constexpr std::size_t kSnapshotChunkBytes = 180u << 10;
        constexpr std::size_t kChangeBatchRows = 64;
        constexpr std::size_t kHandshakeMaxFrameBytes = 64u << 10;
        constexpr int kTickIntervalMs = 20;

        int64_t steadyMs() {
            auto now = std::chrono::steady_clock::now().time_since_epoch();
            return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
        }

        void putU32(std::string& out, std::uint32_t value) {
            for (int i = 0; i < 4; ++i)
                out.push_back(static_cast<char>((value >> (i * 8)) & 0xff));
        }

        std::uint32_t readU32(char const* data) {
            std::uint32_t value = 0;
            for (int i = 0; i < 4; ++i)
                value |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(data[i])) << (i * 8);
            return value;
        }

        std::array<std::uint8_t, 32> randomNonce() {
            return SyncCrypto::randomNonce();
        }

        std::string socketRemoteAddress(asio::ip::tcp::socket const& socket) {
            asio::error_code ec;
            auto endpoint = socket.remote_endpoint(ec);
            if (ec)
                return {};
            return endpoint.address().to_string(ec);
        }

        std::string arrayBytes(std::uint8_t const* data, std::size_t size) {
            return std::string(reinterpret_cast<char const*>(data), size);
        }

        bool sameHandshakePeer(HandshakePeer const& a, HandshakePeer const& b) {
            return a.nodeId == b.nodeId && a.timestampMs == b.timestampMs
                && SyncCrypto::constantTimeEquals(arrayBytes(a.nonce.data(), 32), arrayBytes(b.nonce.data(), 32))
                && SyncCrypto::constantTimeEquals(arrayBytes(a.identityKey.data(), 32), arrayBytes(b.identityKey.data(), 32))
                && SyncCrypto::constantTimeEquals(arrayBytes(a.ephemeralKey.data(), 32), arrayBytes(b.ephemeralKey.data(), 32));
        }

        std::size_t approximateRowBytes(RowChange const& row) {
            std::size_t bytes = row.table.size() + row.key.size() + 32;
            for (auto const& cell : row.cells)
                bytes += cell.textValue.size() + 24;
            return bytes;
        }

        struct Task {
            std::shared_ptr<Connection> target;
            MessageType type = MessageType::Error;
            SyncMessage message;
        };
    }

    using namespace service_detail;

    struct Connection {
        explicit Connection(asio::io_context& io) : socket(io) {}

        NodeId nodeId = 0;
        asio::ip::tcp::socket socket;
        SecureSession session;

        std::atomic<bool> alive{ true };
        std::atomic<bool> ready{ false };
        std::atomic<int64_t> lastSeen{ 0 };

        std::thread readerThread;
        std::thread writerThread;

        std::mutex sendMutex;

        std::mutex queueMutex;
        std::condition_variable queueCv;
        std::deque<std::string> queue;
        std::size_t queuedBytes = 0;
        bool queueClosed = false;

        std::mutex dataMutex;
        std::unordered_map<std::string, std::unordered_map<OriginId, Seq>> peerApplied;
        std::unordered_map<std::string, std::vector<VectorExtent>> peerExtents;
        std::unordered_map<std::string, std::unordered_map<OriginId, Seq>> sentMax;
        std::unordered_map<std::string, int64_t> lastVectorSent;
        std::unordered_map<std::string, int64_t> lastSnapshotRequest;
        std::unordered_map<std::string, int64_t> lastSnapshotServe;
        std::unordered_set<std::string> blockedDatasets;

        void close() {
            bool expected = true;
            if (this->alive.compare_exchange_strong(expected, false)) {
                asio::error_code ec;
                this->socket.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
                this->socket.close(ec);
            }
            {
                std::lock_guard lock(this->queueMutex);
                this->queueClosed = true;
                this->queue.clear();
                this->queuedBytes = 0;
            }
            this->queueCv.notify_all();
        }

        bool queueFrame(std::string body) {
            std::unique_lock lock(this->queueMutex);
            bool ready = this->queueCv.wait_for(lock, std::chrono::seconds(10), [&]() -> bool {
                return this->queueClosed || !this->alive
                    || this->queuedBytes + body.size() <= kMaxQueueBytes;
            });
            if (!ready || this->queueClosed || !this->alive) {
                lock.unlock();
                this->close();
                return false;
            }
            this->queuedBytes += body.size();
            this->queue.push_back(std::move(body));
            lock.unlock();
            this->queueCv.notify_one();
            return true;
        }

        bool sendSecure(MessageType type, std::string_view payload) {
            std::lock_guard lock(this->sendMutex);
            auto sealed = this->session.seal(type, payload);
            if (!sealed.has_value())
                return false;
            return this->queueFrame(std::move(*sealed));
        }

        void joinThreads() {
            if (this->readerThread.joinable() && this->readerThread.get_id() != std::this_thread::get_id())
                this->readerThread.join();
            if (this->writerThread.joinable() && this->writerThread.get_id() != std::this_thread::get_id())
                this->writerThread.join();
        }
    };

    struct SyncService::Impl {
        SyncConfig config;
        SyncRuntime& runtime;
        asio::io_context io;
        std::unique_ptr<asio::ip::tcp::acceptor> acceptor;

        std::atomic<bool> running{ false };
        std::atomic<bool> stopping{ false };

        struct IpRateState {
            double tokens = 16.0;
            int64_t lastRefill = 0;
            int failures = 0;
            int64_t banUntil = 0;
        };

        std::thread acceptThread;
        std::thread tickThread;
        std::vector<std::thread> dialThreads;
        std::mutex workersMutex;
        std::condition_variable workersCv;
        int activeHandshakes = 0;

        NodeIdentity identity{};
        std::array<std::uint8_t, 32> pskKey{};
        TrustStore trustStore;
        std::mutex rateMutex;
        std::unordered_map<std::string, IpRateState> ipStates;
        std::mutex nonceMutex;
        std::unordered_map<std::string, int64_t> seenNonces;

        std::mutex connMutex;
        std::unordered_map<NodeId, std::shared_ptr<Connection>> connections;
        std::vector<std::shared_ptr<Connection>> retired;

        std::mutex controlMutex;
        std::uint64_t term = 0;
        NodeId votedFor = 0;
        NodeId leaderId = 0;
        std::uint64_t epoch = 0;
        bool isLeader = false;
        NodeId parent = 0;
        NodeId backupParent = 0;
        std::unordered_set<NodeId> children;
        std::vector<std::pair<NodeId, NodeId>> tree;
        int64_t electionDeadline = 0;
        int64_t lastHeartbeat = 0;
        int64_t lastTreeBroadcast = 0;
        int64_t lastTrim = 0;
        int64_t lastDataTick = 0;
        std::unordered_set<NodeId> votes;
        std::unordered_map<OriginId, std::uint64_t> leaseEpoch;

        std::mutex applyMutex;
        std::unordered_map<std::string, std::unordered_map<OriginId, std::map<Seq, ChangeSet>>> pending;

        Impl(SyncConfig const& cfg, SyncRuntime& rt) : config(cfg), runtime(rt) {}

        bool readFrameDeadline(
            asio::ip::tcp::socket& socket, std::chrono::steady_clock::time_point deadline,
            std::size_t maxBytes, std::string& out
        ) {
            asio::error_code ec;
            socket.non_blocking(true, ec);
            if (ec)
                return false;

            auto readExact = [&](char* data, std::size_t size) -> bool {
                std::size_t got = 0;
                while (got < size) {
                    if (std::chrono::steady_clock::now() >= deadline
                        || this->stopping.load() || !this->running.load())
                        return false;
                    ec.clear();
                    auto count = socket.read_some(asio::buffer(data + got, size - got), ec);
                    if (!ec) {
                        got += count;
                        continue;
                    }
                    if (ec == asio::error::would_block || ec == asio::error::try_again) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                        continue;
                    }
                    return false;
                }
                return true;
            };

            char header[4];
            bool ok = readExact(header, 4);
            std::uint32_t length = ok ? readU32(header) : 0;
            if (ok && (length == 0 || length > maxBytes))
                ok = false;

            out.clear();
            if (ok) {
                std::array<char, 16384> chunk{};
                std::size_t remaining = length;
                out.reserve(std::min<std::size_t>(length, sizeof(chunk)));
                while (remaining > 0 && ok) {
                    std::size_t step = std::min<std::size_t>(remaining, sizeof(chunk));
                    ok = readExact(chunk.data(), step);
                    if (ok)
                        out.append(chunk.data(), step);
                    remaining -= step;
                }
            }

            asio::error_code ignored;
            socket.non_blocking(false, ignored);
            return ok;
        }

        bool readFrameTimeout(
            asio::ip::tcp::socket& socket, int timeoutMs, std::string& out
        ) {
            return this->readFrameDeadline(
                socket, std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs),
                this->config.transport.maxFrameBytes, out
            );
        }

        bool readFrame(asio::ip::tcp::socket& socket, std::string& out) {
            char header[4];
            asio::error_code ec;
            auto got = asio::read(socket, asio::buffer(header, 4), ec);
            if (ec || got != 4)
                return false;
            std::uint32_t length = readU32(header);
            if (length == 0 || length > this->config.transport.maxFrameBytes)
                return false;

            out.resize(length);
            got = asio::read(socket, asio::buffer(out.data(), out.size()), ec);
            return !ec && got == out.size();
        }

        bool writeFrame(asio::ip::tcp::socket& socket, std::string_view body) {
            std::string header;
            header.reserve(4);
            putU32(header, static_cast<std::uint32_t>(body.size()));
            asio::error_code ec;
            asio::write(socket, asio::buffer(header.data(), header.size()), ec);
            if (ec)
                return false;
            asio::write(socket, asio::buffer(body.data(), body.size()), ec);
            return !ec;
        }

        bool connectSocket(asio::ip::tcp::socket& socket, asio::ip::tcp::endpoint const& endpoint) {
            asio::error_code ec;
            socket.open(endpoint.protocol(), ec);
            if (ec)
                return false;
            socket.non_blocking(true, ec);
            if (ec)
                return false;
            socket.connect(endpoint, ec);
            if (!ec) {
                socket.non_blocking(false, ec);
                return !ec;
            }
            if (ec != asio::error::would_block && ec != asio::error::try_again
                && ec != asio::error::in_progress)
                return false;

            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (this->running.load() && !this->stopping.load()) {
                if (std::chrono::steady_clock::now() >= deadline)
                    return false;
#if defined(_WIN32)
                WSAPOLLFD entry{ socket.native_handle(), POLLOUT, 0 };
                int ready = ::WSAPoll(&entry, 1, 50);
#else
                ::pollfd entry{ socket.native_handle(), POLLOUT, 0 };
                int ready = ::poll(&entry, 1, 50);
#endif
                if (ready < 0)
                    return false;
                if (ready == 0)
                    continue;

                int error = 0;
#if defined(_WIN32)
                int length = static_cast<int>(sizeof(error));
                if (::getsockopt(socket.native_handle(), SOL_SOCKET, SO_ERROR,
                        reinterpret_cast<char*>(&error), &length) != 0)
                    return false;
#else
                socklen_t length = sizeof(error);
                if (::getsockopt(socket.native_handle(), SOL_SOCKET, SO_ERROR, &error, &length) != 0)
                    return false;
#endif
                if (error != 0)
                    return false;
                ec.clear();
                socket.non_blocking(false, ec);
                return !ec;
            }
            return false;
        }

        bool sendPlain(asio::ip::tcp::socket& socket, MessageType type, std::string_view payload) {
            return this->writeFrame(socket, encodePlainBody(type, payload));
        }

        bool readPlainDeadline(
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

        int handshakeTimeoutBudgetMs() const noexcept {
            return this->config.handshakeTimeoutMs >= 1000 ? this->config.handshakeTimeoutMs : 8000;
        }

        int handshakeClockSkewBudgetMs() const noexcept {
            return this->config.handshakeClockSkewMs >= 1000 ? this->config.handshakeClockSkewMs : 60000;
        }

        bool timestampFresh(std::int64_t timestampMs) const noexcept {
            auto now = HlcClock::nowMilliseconds();
            auto skew = static_cast<std::int64_t>(this->handshakeClockSkewBudgetMs());
            return timestampMs >= now - skew && timestampMs <= now + skew;
        }

        bool markNonceUsed(std::array<std::uint8_t, 32> const& nonce) {
            auto now = steadyMs();
            auto ttl = static_cast<int64_t>(this->handshakeClockSkewBudgetMs()) * 2;
            std::lock_guard lock(this->nonceMutex);
            for (auto it = this->seenNonces.begin(); it != this->seenNonces.end();) {
                if (it->second <= now)
                    it = this->seenNonces.erase(it);
                else
                    ++it;
            }
            if (this->seenNonces.size() >= 65536)
                return false;
            auto key = arrayBytes(nonce.data(), nonce.size());
            if (this->seenNonces.find(key) != this->seenNonces.end())
                return false;
            this->seenNonces.emplace(std::move(key), now + ttl);
            return true;
        }

        bool checkPeerIdentityAllowed(NodeId peerId, std::array<std::uint8_t, 32> const& publicKey) {
            if (peerId == 0 || peerId == this->config.nodeId)
                return false;
            auto const* nodeCfg = this->config.findNode(peerId);
            if (nodeCfg == nullptr)
                return false;
            if (!nodeCfg->publicKey.empty()) {
                auto expected = SyncCrypto::fromHex32(nodeCfg->publicKey);
                if (!expected.has_value())
                    return false;
                return SyncCrypto::constantTimeEquals(
                    arrayBytes(publicKey.data(), publicKey.size()), arrayBytes(expected->data(), expected->size())
                );
            }
            return this->trustStore.verifyOrPin(peerId, publicKey, this->config.trustOnFirstUse, false);
        }

        bool confirmPeerIdentity(NodeId peerId, std::array<std::uint8_t, 32> const& publicKey) {
            auto const* nodeCfg = this->config.findNode(peerId);
            if (nodeCfg == nullptr)
                return false;
            if (!nodeCfg->publicKey.empty())
                return this->checkPeerIdentityAllowed(peerId, publicKey);

            bool firstTime = !this->trustStore.lookup(peerId).has_value();
            bool ok = this->trustStore.verifyOrPin(peerId, publicKey, this->config.trustOnFirstUse, true);
            if (ok && firstTime) {
                this->runtime.logInfo(
                    "DatabaseSync pinned first-seen public key for node " + std::to_string(peerId) + ": "
                    + SyncCrypto::toHex(publicKey.data(), publicKey.size())
                );
            }
            return ok;
        }

        bool checkIngressRateLimit(std::string const& ip) {
            if (ip.empty())
                return false;
            auto now = steadyMs();
            std::lock_guard lock(this->rateMutex);
            if (this->ipStates.size() > 4096) {
                for (auto it = this->ipStates.begin(); it != this->ipStates.end();) {
                    if (it->second.banUntil < now && it->second.failures == 0 && it->second.tokens >= 15.0)
                        it = this->ipStates.erase(it);
                    else
                        ++it;
                }
            }
            auto& entry = this->ipStates[ip];
            if (entry.lastRefill == 0) {
                entry.lastRefill = now;
                entry.tokens = 16.0;
            }
            if (entry.banUntil > now)
                return false;

            double elapsed = static_cast<double>(now - entry.lastRefill) / 1000.0;
            if (elapsed > 0.0) {
                entry.tokens = std::min(16.0, entry.tokens + elapsed * 8.0);
                entry.lastRefill = now;
            }
            if (entry.tokens < 1.0)
                return false;
            entry.tokens -= 1.0;
            return true;
        }

        void recordAuthFailure(std::string const& ip) {
            if (ip.empty())
                return;
            auto now = steadyMs();
            std::lock_guard lock(this->rateMutex);
            auto& entry = this->ipStates[ip];
            if (entry.lastRefill == 0)
                entry.lastRefill = now;
            entry.failures += 1;
            if (entry.failures >= 5) {
                entry.banUntil = now + 60000;
                entry.failures = 0;
            }
        }

        void recordAuthSuccess(std::string const& ip) {
            if (ip.empty())
                return;
            std::lock_guard lock(this->rateMutex);
            auto it = this->ipStates.find(ip);
            if (it != this->ipStates.end()) {
                it->second.failures = 0;
                it->second.banUntil = 0;
            }
        }

        bool responderHandshake(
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
            if (remoteHello.peer.nodeId == this->config.nodeId
                || this->config.findNode(remoteHello.peer.nodeId) == nullptr
                || !this->timestampFresh(remoteHello.peer.timestampMs))
                return false;
            if (!this->markNonceUsed(remoteHello.peer.nonce))
                return false;
            if (!this->checkPeerIdentityAllowed(remoteHello.peer.nodeId, remoteHello.peer.identityKey))
                return false;

            HandshakePeer localPeer;
            localPeer.nodeId = this->config.nodeId;
            localPeer.timestampMs = HlcClock::nowMilliseconds();
            localPeer.nonce = randomNonce();
            localPeer.identityKey = this->identity.publicKey;
            auto eph = SyncCrypto::generateEphemeral();
            localPeer.ephemeralKey = eph.publicKey;

            auto dh = SyncCrypto::deriveShared(eph.secretKey, remoteHello.peer.ephemeralKey);
            SyncCrypto::wipe(eph.secretKey.data(), eph.secretKey.size());
            if (!dh.has_value())
                return false;

            auto master = deriveHandshakeMaster(*dh, this->pskKey, remoteHello.peer, localPeer);
            SyncCrypto::wipe(dh->data(), dh->size());

            HandshakeProof localProof;
            localProof.peer = localPeer;
            localProof.pskProof = handshakePskProof(master, false);
            auto sigPayloadR = handshakeSignPayload(master, false, remoteHello.peer, localPeer);
            localProof.signature = SyncCrypto::sign(sigPayloadR, this->identity.secretKey);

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
                || !this->timestampFresh(remoteProof.peer.timestampMs)) {
                SyncCrypto::wipe(master.data(), master.size());
                return false;
            }

            auto expectedPskI = handshakePskProof(master, true);
            bool pskOk = SyncCrypto::constantTimeEquals(
                arrayBytes(expectedPskI.data(), 32), arrayBytes(remoteProof.pskProof.data(), 32)
            );
            bool sigOk = false;
            if (pskOk) {
                auto sigPayloadI = handshakeSignPayload(master, true, remoteHello.peer, localPeer);
                sigOk = SyncCrypto::verify(remoteProof.signature, sigPayloadI, remoteProof.peer.identityKey);
            }
            if (!pskOk || !sigOk
                || !this->confirmPeerIdentity(remoteHello.peer.nodeId, remoteProof.peer.identityKey)) {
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

        bool initiatorHandshake(
            asio::ip::tcp::socket& socket, NodeId expectedNode, SecureSession& session
        ) {
            auto deadline = std::chrono::steady_clock::now()
                + std::chrono::milliseconds(this->handshakeTimeoutBudgetMs());
            HandshakeHello localHello;
            localHello.version = 2;
            localHello.peer.nodeId = this->config.nodeId;
            localHello.peer.timestampMs = HlcClock::nowMilliseconds();
            localHello.peer.nonce = randomNonce();
            localHello.peer.identityKey = this->identity.publicKey;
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
            if (remoteProof.peer.nodeId != expectedNode || !this->timestampFresh(remoteProof.peer.timestampMs)) {
                SyncCrypto::wipe(eph.secretKey.data(), eph.secretKey.size());
                return false;
            }

            auto dh = SyncCrypto::deriveShared(eph.secretKey, remoteProof.peer.ephemeralKey);
            SyncCrypto::wipe(eph.secretKey.data(), eph.secretKey.size());
            if (!dh.has_value())
                return false;

            auto master = deriveHandshakeMaster(*dh, this->pskKey, localHello.peer, remoteProof.peer);
            SyncCrypto::wipe(dh->data(), dh->size());

            auto expectedPskR = handshakePskProof(master, false);
            bool pskOk = SyncCrypto::constantTimeEquals(
                arrayBytes(expectedPskR.data(), 32), arrayBytes(remoteProof.pskProof.data(), 32)
            );
            bool sigOk = false;
            if (pskOk) {
                auto sigPayloadR = handshakeSignPayload(master, false, localHello.peer, remoteProof.peer);
                sigOk = SyncCrypto::verify(remoteProof.signature, sigPayloadR, remoteProof.peer.identityKey);
            }
            if (!pskOk || !sigOk
                || !this->checkPeerIdentityAllowed(expectedNode, remoteProof.peer.identityKey)) {
                SyncCrypto::wipe(master.data(), master.size());
                return false;
            }

            HandshakeProof localProof;
            localProof.peer = localHello.peer;
            localProof.pskProof = handshakePskProof(master, true);
            auto sigPayloadI = handshakeSignPayload(master, true, localHello.peer, remoteProof.peer);
            localProof.signature = SyncCrypto::sign(sigPayloadI, this->identity.secretKey);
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
            if (!this->readFrameDeadline(socket, deadline, this->config.transport.maxFrameBytes, body)) {
                session.reset();
                return false;
            }
            auto confirm = session.open(body);
            if (!confirm.has_value() || confirm->type != MessageType::Ready || confirm->payload != "ok") {
                session.reset();
                return false;
            }
            if (!this->confirmPeerIdentity(expectedNode, remoteProof.peer.identityKey)) {
                session.reset();
                return false;
            }
            return true;
        }

        void sendMessage(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message
        ) {
            if (!conn || !conn->alive || !conn->ready)
                return;
            auto encoded = encodeMessage(message);
            if (!encoded.has_value()) {
                this->runtime.logWarn("DatabaseSync message encode failed: " + encoded.error().message());
                return;
            }
            if (!conn->sendSecure(type, *encoded))
                conn->close();
        }

        void sendMessage(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage&& message
        ) {
            this->sendMessage(conn, type, static_cast<SyncMessage const&>(message));
        }

        std::vector<std::shared_ptr<Connection>> connectionSnapshot() {
            std::vector<std::shared_ptr<Connection>> out;
            std::lock_guard lock(this->connMutex);
            out.reserve(this->connections.size() + this->retired.size());
            for (auto const& [node, conn] : this->connections)
                if (conn && conn->alive)
                    out.push_back(conn);
            return out;
        }

        std::shared_ptr<Connection> connectionFor(NodeId node) {
            std::lock_guard lock(this->connMutex);
            auto it = this->connections.find(node);
            if (it == this->connections.end() || !it->second || !it->second->alive)
                return nullptr;
            return it->second;
        }

        void broadcast(MessageType type, SyncMessage const& message) {
            auto conns = this->connectionSnapshot();
            for (auto const& conn : conns)
                this->sendMessage(conn, type, message);
        }

        void reapConnections() {
            std::vector<std::shared_ptr<Connection>> dead;
            {
                std::lock_guard lock(this->connMutex);
                for (auto it = this->connections.begin(); it != this->connections.end();) {
                    if (!it->second || !it->second->alive) {
                        if (it->second)
                            it->second->close();
                        dead.push_back(std::move(it->second));
                        it = this->connections.erase(it);
                    } else {
                        ++it;
                    }
                }
                for (auto& conn : this->retired) {
                    if (conn)
                        dead.push_back(std::move(conn));
                }
                this->retired.clear();
            }
            for (auto& conn : dead)
                if (conn)
                    conn->joinThreads();
        }

        void writerLoop(std::shared_ptr<Connection> conn) {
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
                std::string header;
                header.reserve(4);
                putU32(header, static_cast<std::uint32_t>(body.size()));
                asio::error_code ec;
                asio::write(conn->socket, asio::buffer(header.data(), header.size()), ec);
                if (!ec)
                    asio::write(conn->socket, asio::buffer(body.data(), body.size()), ec);
                if (ec) {
                    conn->close();
                    break;
                }
            }
            conn->close();
        }

        void readerLoop(std::shared_ptr<Connection> conn) {
            while (conn->alive) {
                std::string body;
                if (!this->readFrame(conn->socket, body))
                    break;
                conn->lastSeen = steadyMs();
                auto frame = conn->session.open(body);
                if (!frame.has_value()) {
                    this->runtime.logWarn(
                        "DatabaseSync rejected frame from node " + std::to_string(conn->nodeId)
                        + ": " + frame.error().message()
                    );
                    break;
                }
                this->dispatch(conn, *frame);
            }
            conn->close();
        }

        void attachConnection(std::shared_ptr<Connection> conn) {
            conn->ready = true;
            conn->lastSeen = steadyMs();
            {
                std::lock_guard lock(this->connMutex);
                if (auto existing = this->connections.find(conn->nodeId);
                    existing != this->connections.end()) {
                    if (existing->second) {
                        existing->second->close();
                        this->retired.push_back(existing->second);
                    }
                    existing->second = conn;
                } else {
                    this->connections.emplace(conn->nodeId, conn);
                }
            }
            this->runtime.logInfo("DatabaseSync connected to node " + std::to_string(conn->nodeId));

            conn->readerThread = std::thread([this, conn]() -> void { this->readerLoop(conn); });
            conn->writerThread = std::thread([this, conn]() -> void { this->writerLoop(conn); });
            this->onConnectionReady(conn);
        }

        void onConnectionReady(std::shared_ptr<Connection> const& conn) {
            SyncMessage ready;
            {
                std::lock_guard lock(this->controlMutex);
                ready.term = this->term;
                ready.epoch = this->epoch;
                ready.leaderId = this->leaderId;
            }
            ready.nodeId = this->config.nodeId;
            this->sendMessage(conn, MessageType::Ready, ready);
            this->sendSchemas(conn);
            this->sendAllVectors(conn);

            std::vector<Task> tasks;
            {
                std::lock_guard lock(this->controlMutex);
                if (this->isLeader) {
                    tasks.push_back(Task{ conn, MessageType::Heartbeat, this->heartbeatMessageLocked() });
                    if (!this->tree.empty())
                        tasks.push_back(Task{ conn, MessageType::TreeUpdate, this->treeMessageLocked() });
                }
            }
            for (auto const& task : tasks)
                this->sendMessage(task.target, task.type, task.message);
        }

        void sendSchemas(std::shared_ptr<Connection> const& conn) {
            SyncMessage message;
            message.nodeId = this->config.nodeId;
            for (auto* dataset : this->runtime.datasets()) {
                for (auto const& [name, schema] : this->runtime.tableList(dataset->name))
                    message.schemas.push_back(schema);
            }
            if (!message.schemas.empty())
                this->sendMessage(conn, MessageType::SchemaList, message);
        }

        std::shared_ptr<ISyncSource> sourceFor(DatasetState const& dataset) {
            std::string_view kind = dataset.kind.empty() ? std::string_view("sqlite") : std::string_view(dataset.kind);
            return SyncSourceRegistry::getInstance().source(kind);
        }

        void sendVectors(std::shared_ptr<Connection> const& conn, DatasetState& dataset) {
            SyncMessage message;
            message.dataset = dataset.name;
            message.nodeId = this->config.nodeId;
            {
                std::lock_guard lock(this->controlMutex);
                message.term = this->term;
                message.epoch = this->epoch;
                message.leaderId = this->leaderId;
            }

            auto src = this->sourceFor(dataset);
            if (!src)
                return;

            auto applied = src->listApplied(dataset);
            if (applied.has_value())
                message.applied = std::move(*applied);

            auto extents = src->journalExtents(dataset);
            if (extents.has_value()) {
                message.extents.reserve(extents->size());
                for (auto const& extent : extents.value()) {
                    VectorExtent item;
                    item.origin = extent.origin;
                    item.minSeq = extent.minSeq;
                    item.maxSeq = extent.maxSeq;
                    item.hasData = true;
                    message.extents.push_back(item);
                }
            }

            this->sendMessage(conn, MessageType::Vectors, std::move(message));
        }

        void sendAllVectors(std::shared_ptr<Connection> const& conn) {
            for (auto* dataset : this->runtime.datasets())
                this->sendVectors(conn, *dataset);
        }

        void sendAck(std::shared_ptr<Connection> const& conn, DatasetState& dataset) {
            SyncMessage message;
            message.dataset = dataset.name;
            message.nodeId = this->config.nodeId;
            {
                std::lock_guard lock(this->controlMutex);
                message.term = this->term;
                message.epoch = this->epoch;
                message.leaderId = this->leaderId;
            }
            auto src = this->sourceFor(dataset);
            if (!src)
                return;
            auto applied = src->listApplied(dataset);
            if (applied.has_value())
                message.applied = std::move(*applied);
            this->sendMessage(conn, MessageType::Ack, std::move(message));
        }

        SyncMessage heartbeatMessageLocked() const {
            SyncMessage message;
            message.term = this->term;
            message.epoch = this->epoch;
            message.nodeId = this->config.nodeId;
            message.leaderId = this->config.nodeId;
            return message;
        }

        SyncMessage treeMessageLocked() const {
            SyncMessage message;
            message.term = this->term;
            message.epoch = this->epoch;
            message.nodeId = this->config.nodeId;
            message.leaderId = this->config.nodeId;
            message.tree = this->tree;
            return message;
        }

        int64_t nextElectionDeadline() {
            auto minMs = this->config.election.electionTimeoutMinMs;
            auto maxMs = this->config.election.electionTimeoutMaxMs;
            if (maxMs <= minMs)
                return steadyMs() + minMs;
            static thread_local std::mt19937 rng(std::random_device{}());
            std::uniform_int_distribution<int> dist(minMs, maxMs);
            return steadyMs() + dist(rng);
        }

        NodeId computeBackup(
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

        void buildTreeLocked() {
            this->tree.clear();
            this->parent = 0;
            this->backupParent = 0;
            this->children.clear();

            std::unordered_set<NodeId> live;
            {
                std::lock_guard lock(this->connMutex);
                for (auto const& [id, conn] : this->connections)
                    if (conn && conn->alive && conn->ready)
                        live.insert(id);
            }
            live.insert(this->config.nodeId);

            std::vector<NodeId> others;
            for (auto const& node : this->config.nodes)
                if (node.id != this->config.nodeId && live.contains(node.id))
                    others.push_back(node.id);
            std::sort(others.begin(), others.end());

            struct Slot {
                NodeId node = 0;
                int depth = 0;
                int used = 0;
            };

            std::vector<Slot> slots;
            slots.push_back(Slot{ this->config.nodeId, 0, 0 });
            std::unordered_map<NodeId, NodeId> parents;

            for (NodeId id : others) {
                int pick = -1;
                for (std::size_t i = 0; i < slots.size(); ++i) {
                    if (slots[i].depth < this->config.tree.maxDepth
                        && slots[i].used < this->config.tree.maxChildren) {
                        pick = static_cast<int>(i);
                        break;
                    }
                }
                if (pick < 0) {
                    for (std::size_t i = 0; i < slots.size(); ++i) {
                        if (slots[i].used < this->config.tree.maxChildren) {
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
                this->tree.emplace_back(id, parentId);
                slots.push_back(Slot{ id, depth, 0 });
            }

            auto selfParent = parents.find(this->config.nodeId);
            this->parent = selfParent == parents.end() ? 0 : selfParent->second;
            for (auto const& [node, p] : parents)
                if (p == this->config.nodeId)
                    this->children.insert(node);
            this->backupParent = this->computeBackup(parents, this->config.nodeId, this->config.nodeId);
        }

        void becomeLeaderLocked() {
            this->isLeader = true;
            this->leaderId = this->config.nodeId;
            this->epoch = std::max<std::uint64_t>(this->epoch + 1, this->term);
            this->votedFor = this->config.nodeId;
            this->buildTreeLocked();
            this->lastHeartbeat = steadyMs();
            this->lastTreeBroadcast = this->lastHeartbeat;
            this->runtime.logInfo(
                "DatabaseSync node " + std::to_string(this->config.nodeId)
                + " became leader at term " + std::to_string(this->term)
            );
        }

        void stepDownLocked(std::uint64_t newTerm) {
            if (newTerm > this->term) {
                this->term = newTerm;
                this->votedFor = 0;
            }
            this->isLeader = false;
            this->leaderId = 0;
            this->votes.clear();
            this->electionDeadline = this->nextElectionDeadline();
        }

        std::uint64_t localMaxSeq() {
            std::uint64_t maxSeq = 0;
            for (auto* dataset : this->runtime.datasets()) {
                std::lock_guard lock(dataset->mutex);
                maxSeq = std::max(maxSeq, dataset->lastSeq);
            }
            return maxSeq;
        }

        void dispatch(std::shared_ptr<Connection> const& conn, FrameData const& frame) {
            if (frame.type == MessageType::Ping) {
                SyncMessage pong;
                pong.nodeId = this->config.nodeId;
                this->sendMessage(conn, MessageType::Pong, pong);
                return;
            }
            if (frame.type == MessageType::Pong)
                return;

            auto decoded = decodeMessage(frame.type, frame.payload);
            if (!decoded.has_value()) {
                this->runtime.logWarn(
                    "DatabaseSync invalid message from node " + std::to_string(conn->nodeId)
                    + ": " + decoded.error().message()
                );
                return;
            }

            switch (frame.type) {
                case MessageType::Ready: {
                    bool match = false;
                    {
                        std::lock_guard lock(this->connMutex);
                        auto it = this->connections.find(conn->nodeId);
                        match = it != this->connections.end() && it->second == conn;
                    }
                    if (!match)
                        conn->close();
                    break;
                }
                case MessageType::VoteRequest: this->handleVoteRequest(conn, *decoded); break;
                case MessageType::VoteResponse: this->handleVoteResponse(conn, *decoded); break;
                case MessageType::Heartbeat: this->handleHeartbeat(conn, *decoded); break;
                case MessageType::HeartbeatAck: break;
                case MessageType::TreeUpdate: this->handleTreeUpdate(conn, *decoded); break;
                case MessageType::LeaseRequest: this->handleLeaseRequest(conn, *decoded); break;
                case MessageType::LeaseGrant: this->handleLeaseGrant(*decoded); break;
                case MessageType::Redirect: break;
                case MessageType::Vectors: this->handleVectors(conn, *decoded); break;
                case MessageType::ChangeBatch: this->handleChangeBatch(conn, *decoded); break;
                case MessageType::RequestRange: this->handleRequestRange(conn, *decoded); break;
                case MessageType::Ack: this->handleAck(conn, *decoded); break;
                case MessageType::SchemaList: this->handleSchemaList(conn, *decoded); break;
                case MessageType::SnapshotRequest: this->handleSnapshotRequest(conn, *decoded); break;
                case MessageType::SnapshotBegin: break;
                case MessageType::SnapshotChunk: this->handleSnapshotChunk(conn, *decoded); break;
                case MessageType::SnapshotEnd: this->handleSnapshotEnd(conn, *decoded); break;
                case MessageType::Error:
                    this->runtime.logWarn(
                        "DatabaseSync peer " + std::to_string(conn->nodeId) + " error: " + decoded->text
                    );
                    break;
                case MessageType::Ping:
                case MessageType::Pong:
                    break;
                default: break;
            }
        }

        void handleVoteRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            std::uint64_t ourSeq = this->localMaxSeq();
            SyncMessage response;
            response.nodeId = this->config.nodeId;
            {
                std::lock_guard lock(this->controlMutex);
                if (message.term > this->term) {
                    this->term = message.term;
                    this->isLeader = false;
                    this->leaderId = 0;
                    this->votedFor = 0;
                    this->votes.clear();
                    this->electionDeadline = this->nextElectionDeadline();
                }
                response.term = this->term;
                if (message.term == this->term) {
                    bool upToDate = message.valueA >= ourSeq;
                    if ((this->votedFor == 0 || this->votedFor == message.nodeId) && upToDate) {
                        this->votedFor = message.nodeId;
                        this->electionDeadline = this->nextElectionDeadline();
                        response.flag = true;
                    }
                }
                response.leaderId = this->leaderId;
            }
            response.valueA = ourSeq;
            this->sendMessage(conn, MessageType::VoteResponse, response);
        }

        void handleVoteResponse(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            std::vector<Task> tasks;
            {
                std::lock_guard lock(this->controlMutex);
                if (message.term > this->term) {
                    this->stepDownLocked(message.term);
                } else if (!this->isLeader && message.term == this->term && message.flag
                           && this->config.findNode(conn->nodeId) != nullptr
                           && conn->nodeId != this->config.nodeId) {
                    this->votes.insert(conn->nodeId);
                    if (this->config.quorum(this->votes.size())) {
                        this->becomeLeaderLocked();
                        tasks.push_back(Task{ nullptr, MessageType::TreeUpdate, this->treeMessageLocked() });
                        tasks.push_back(Task{ nullptr, MessageType::Heartbeat, this->heartbeatMessageLocked() });
                    }
                }
            }
            for (auto const& task : tasks)
                this->broadcast(task.type, task.message);
        }

        void handleHeartbeat(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            SyncMessage ack;
            {
                std::lock_guard lock(this->controlMutex);
                if (message.term < this->term)
                    return;
                if (message.term > this->term || message.leaderId != this->config.nodeId) {
                    if (this->isLeader && message.nodeId != this->config.nodeId)
                        this->isLeader = false;
                    if (message.term > this->term) {
                        this->term = message.term;
                        this->votedFor = 0;
                    }
                    this->leaderId = message.leaderId;
                    this->epoch = message.epoch;
                    this->electionDeadline = this->nextElectionDeadline();
                } else {
                    this->electionDeadline = this->nextElectionDeadline();
                }
                ack.term = this->term;
                ack.epoch = this->epoch;
                ack.leaderId = this->leaderId;
            }
            ack.nodeId = this->config.nodeId;
            this->sendMessage(conn, MessageType::HeartbeatAck, ack);
        }

        void handleTreeUpdate(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            (void)conn;
            std::lock_guard lock(this->controlMutex);
            if (message.term < this->term)
                return;
            if (message.term > this->term) {
                this->term = message.term;
                this->votedFor = 0;
            }
            this->leaderId = message.leaderId;
            this->epoch = message.epoch;
            this->isLeader = message.leaderId == this->config.nodeId;
            this->tree = message.tree;

            std::unordered_map<NodeId, NodeId> parents;
            for (auto const& [node, parent] : message.tree)
                parents[node] = parent;

            if (this->isLeader) {
                this->parent = 0;
            } else {
                auto it = parents.find(this->config.nodeId);
                this->parent = it == parents.end() ? 0 : it->second;
            }
            this->children.clear();
            for (auto const& [node, parent] : parents)
                if (parent == this->config.nodeId)
                    this->children.insert(node);
            this->backupParent = this->computeBackup(parents, this->config.nodeId, message.leaderId);
            this->electionDeadline = this->nextElectionDeadline();
        }

        void handleLeaseRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            std::uint64_t grantedEpoch = 0;
            bool leader = false;
            {
                std::lock_guard lock(this->controlMutex);
                leader = this->isLeader;
                if (leader) {
                    auto& current = this->leaseEpoch[message.origin];
                    current = std::max(current + 1, this->term);
                    grantedEpoch = current;
                }
            }
            if (!leader) {
                SyncMessage redirect;
                {
                    std::lock_guard lock(this->controlMutex);
                    redirect.term = this->term;
                    redirect.leaderId = this->leaderId;
                }
                redirect.nodeId = this->config.nodeId;
                this->sendMessage(conn, MessageType::Redirect, redirect);
                return;
            }

            SyncMessage grant;
            grant.term = message.term;
            grant.origin = message.origin;
            grant.valueA = message.valueA;
            grant.valueB = grantedEpoch;
            grant.nodeId = this->config.nodeId;
            grant.leaderId = this->config.nodeId;
            this->sendMessage(conn, MessageType::LeaseGrant, grant);
        }

        void handleLeaseGrant(SyncMessage const& message) {
            (void)message;
        }

        void handleSchemaList(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            for (auto const& schema : message.schemas) {
                if (schema.dataset.empty() || schema.name.empty())
                    continue;
                if (!this->config.hasDataset(schema.dataset))
                    continue;

                auto local = this->runtime.findTableSchema(schema.dataset, schema.name);
                if (local.has_value()) {
                    if (local->fingerprint() != schema.fingerprint()) {
                        {
                            std::lock_guard lock(conn->dataMutex);
                            conn->blockedDatasets.insert(schema.dataset);
                        }
                        this->runtime.logError(
                            "DatabaseSync schema mismatch for " + schema.dataset + "." + schema.name
                            + " from node " + std::to_string(conn->nodeId) + ", dataset rejected"
                        );
                        return;
                    }
                    continue;
                }

                auto* dataset = this->runtime.dataset(schema.dataset);
                if (dataset == nullptr || dataset->store == nullptr || dataset->kind != "sqlite")
                    continue;
                auto written = journal::writeSchema(*dataset->store, schema);
                if (!written.has_value())
                    this->runtime.logWarn(
                        "DatabaseSync failed to store remote schema " + schema.dataset + "."
                        + schema.name + ": " + written.error().message()
                    );
            }
        }

        void handleVectors(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            if (message.dataset.empty())
                return;
            {
                std::lock_guard lock(conn->dataMutex);
                auto& applied = conn->peerApplied[message.dataset];
                applied.clear();
                for (auto const& [origin, seq] : message.applied)
                    applied[origin] = seq;
                conn->peerExtents[message.dataset] = message.extents;
                auto& sent = conn->sentMax[message.dataset];
                for (auto const& [origin, seq] : message.applied) {
                    auto it = sent.find(origin);
                    if (it != sent.end() && it->second <= seq)
                        sent.erase(it);
                }
            }
        }

        void handleAck(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            if (message.dataset.empty())
                return;
            std::lock_guard lock(conn->dataMutex);
            auto& applied = conn->peerApplied[message.dataset];
            for (auto const& [origin, seq] : message.applied)
                applied[origin] = seq;
            auto& sent = conn->sentMax[message.dataset];
            for (auto const& [origin, seq] : message.applied) {
                auto it = sent.find(origin);
                if (it != sent.end() && it->second <= seq)
                    sent.erase(it);
            }
        }

        void handleChangeBatch(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            auto* dataset = this->runtime.dataset(message.dataset);
            if (dataset == nullptr)
                return;
            {
                std::lock_guard lock(conn->dataMutex);
                if (conn->blockedDatasets.contains(message.dataset))
                    return;
            }

            for (auto const& changeSet : message.changeSets)
                this->ingestChangeSet(conn, *dataset, changeSet);
            this->sendAck(conn, *dataset);
        }

        void ingestChangeSet(
            std::shared_ptr<Connection> const& conn, DatasetState& dataset, ChangeSet const& changeSet
        ) {
            if (changeSet.origin == 0 || changeSet.seq == 0)
                return;
            if (changeSet.origin == this->config.nodeId || this->config.findNode(changeSet.origin) == nullptr) {
                this->runtime.logWarn(
                    "DatabaseSync rejected changeset from unauthorized origin "
                    + std::to_string(changeSet.origin)
                );
                return;
            }
            if (this->config.maxHlcSkewMs > 0) {
                auto nowMs = HlcClock::nowMilliseconds();
                auto skew = static_cast<std::int64_t>(this->config.maxHlcSkewMs);
                if (changeSet.hlc.wall < nowMs - skew || changeSet.hlc.wall > nowMs + skew) {
                    this->runtime.logWarn(
                        "DatabaseSync rejected changeset with out-of-window HLC from origin "
                        + std::to_string(changeSet.origin) + " wall " + std::to_string(changeSet.hlc.wall)
                    );
                    return;
                }
            }

            auto src = this->sourceFor(dataset);
            if (!src)
                return;

            std::lock_guard applyLock(this->applyMutex);
            auto applied = src->readApplied(dataset, changeSet.origin);
            if (!applied.has_value())
                return;
            Seq current = applied.value();
            if (changeSet.seq <= current)
                return;

            if (changeSet.seq == current + 1) {
                auto result = src->applyBatch(dataset, changeSet, true, true);
                if (!result.has_value()) {
                    this->runtime.logWarn(
                        "DatabaseSync apply failed for " + dataset.name + " origin "
                        + std::to_string(changeSet.origin) + " seq " + std::to_string(changeSet.seq)
                        + ": " + result.error().message()
                    );
                    return;
                }

                this->drainPendingLocked(dataset, changeSet.origin, changeSet.seq);
                return;
            }

            auto& slot = this->pending[dataset.name][changeSet.origin][changeSet.seq];
            slot = changeSet;
            if (this->pending[dataset.name][changeSet.origin].size() > 512)
                this->pending[dataset.name][changeSet.origin].erase(
                    this->pending[dataset.name][changeSet.origin].begin()
                );

            SyncMessage request;
            request.dataset = dataset.name;
            request.origin = changeSet.origin;
            request.fromSeq = current + 1;
            request.toSeq = changeSet.seq - 1;
            request.nodeId = this->config.nodeId;
            {
                std::lock_guard lock(this->controlMutex);
                request.term = this->term;
                request.epoch = this->epoch;
                request.leaderId = this->leaderId;
            }
            this->sendMessage(conn, MessageType::RequestRange, request);
        }

        void drainPendingLocked(DatasetState& dataset, OriginId origin, Seq fromSeq) {
            auto datasetIt = this->pending.find(dataset.name);
            if (datasetIt == this->pending.end())
                return;
            auto originIt = datasetIt->second.find(origin);
            if (originIt == datasetIt->second.end())
                return;

            auto src = this->sourceFor(dataset);
            if (!src)
                return;
            auto applied = src->readApplied(dataset, origin);
            if (!applied.has_value())
                return;
            Seq current = std::max(applied.value(), fromSeq);
            auto& map = originIt->second;
            while (true) {
                auto next = map.find(current + 1);
                if (next == map.end())
                    break;
                ChangeSet ready = std::move(next->second);
                map.erase(next);
                auto result = src->applyBatch(dataset, ready, true, true);
                if (!result.has_value())
                    break;
                current = ready.seq;
            }
        }

        void handleRequestRange(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            if (message.dataset.empty() || message.origin == 0)
                return;
            auto* dataset = this->runtime.dataset(message.dataset);
            if (dataset == nullptr)
                return;

            Seq from = message.fromSeq;
            Seq to = message.toSeq >= from ? message.toSeq : from;
            auto src = this->sourceFor(*dataset);
            if (!src)
                return;
            auto changes = src->readJournal(*dataset, message.origin, from, to, 128);
            if (!changes.has_value()) {
                this->runtime.logWarn("DatabaseSync read journal failed: " + changes.error().message());
                return;
            }
            if (changes->empty()) {
                this->sendVectors(conn, *dataset);
                return;
            }

            SyncMessage batch;
            batch.dataset = dataset->name;
            batch.nodeId = this->config.nodeId;
            {
                std::lock_guard lock(this->controlMutex);
                batch.term = this->term;
                batch.epoch = this->epoch;
                batch.leaderId = this->leaderId;
            }
            batch.changeSets = std::move(*changes);
            this->sendMessage(conn, MessageType::ChangeBatch, std::move(batch));
        }

        void handleSnapshotRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            {
                std::lock_guard lock(conn->dataMutex);
                auto now = steadyMs();
                auto it = conn->lastSnapshotServe.find(message.dataset);
                if (it != conn->lastSnapshotServe.end() && now - it->second < 2000) {
                    this->runtime.logWarn(
                        "DatabaseSync throttled snapshot request from node " + std::to_string(conn->nodeId)
                    );
                    return;
                }
                conn->lastSnapshotServe[message.dataset] = now;
            }

            auto* dataset = this->runtime.dataset(message.dataset);
            if (dataset == nullptr) {
                SyncMessage error;
                error.dataset = message.dataset;
                error.nodeId = this->config.nodeId;
                error.text = "dataset not mounted";
                this->sendMessage(conn, MessageType::Error, error);
                return;
            }

            auto src = this->sourceFor(*dataset);
            if (!src)
                return;

            std::vector<std::pair<OriginId, Seq>> appliedAtStart;
            auto appliedSnapshot = src->listApplied(*dataset);
            if (appliedSnapshot.has_value())
                appliedAtStart = std::move(appliedSnapshot.value());

            SyncMessage begin;
            begin.dataset = dataset->name;
            begin.nodeId = this->config.nodeId;
            begin.hlc = this->runtime.nextHlc(dataset->name);
            {
                std::lock_guard lock(this->controlMutex);
                begin.term = this->term;
                begin.epoch = this->epoch;
                begin.leaderId = this->leaderId;
            }
            this->sendMessage(conn, MessageType::SnapshotBegin, begin);
            this->runtime.logInfo(
                "DatabaseSync sending snapshot for dataset '" + dataset->name
                + "' to node " + std::to_string(conn->nodeId)
            );

            auto rows = src->snapshot(*dataset);
            if (!rows.has_value()) {
                this->runtime.logWarn(
                    "DatabaseSync snapshot for '" + dataset->name + "' failed: " + rows.error().message()
                );
                return;
            }

            std::size_t offset = 0;
            while (offset < rows->size()) {
                ChangeSet chunk;
                chunk.origin = this->config.nodeId;
                chunk.seq = 0;
                chunk.hlc = this->runtime.nextHlc(dataset->name);
                std::size_t bytes = 0;
                while (offset < rows->size()
                       && chunk.rows.size() < kSnapshotRowsPerChunk
                       && bytes < kSnapshotChunkBytes) {
                    bytes += approximateRowBytes((*rows)[offset]);
                    chunk.rows.push_back(std::move((*rows)[offset]));
                    ++offset;
                }

                SyncMessage chunkMessage;
                chunkMessage.dataset = dataset->name;
                chunkMessage.nodeId = this->config.nodeId;
                {
                    std::lock_guard lock(this->controlMutex);
                    chunkMessage.term = this->term;
                    chunkMessage.epoch = this->epoch;
                    chunkMessage.leaderId = this->leaderId;
                }
                chunkMessage.changeSets.push_back(std::move(chunk));
                this->sendMessage(conn, MessageType::SnapshotChunk, std::move(chunkMessage));
            }

            SyncMessage end;
            end.dataset = dataset->name;
            end.nodeId = this->config.nodeId;
            {
                std::lock_guard lock(this->controlMutex);
                end.term = this->term;
                end.epoch = this->epoch;
                end.leaderId = this->leaderId;
            }
            end.applied = std::move(appliedAtStart);
            this->sendMessage(conn, MessageType::SnapshotEnd, std::move(end));
        }

        void handleSnapshotChunk(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            auto* dataset = this->runtime.dataset(message.dataset);
            if (dataset == nullptr)
                return;

            auto src = this->sourceFor(*dataset);
            if (!src)
                return;
            std::lock_guard applyLock(this->applyMutex);
            for (auto const& changeSet : message.changeSets) {
                auto result = src->applyBatch(*dataset, changeSet, false, false);
                if (!result.has_value())
                    this->runtime.logWarn(
                        "DatabaseSync snapshot chunk apply failed for " + dataset->name + ": "
                        + result.error().message()
                    );
            }
        }

        void handleSnapshotEnd(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            auto* dataset = this->runtime.dataset(message.dataset);
            if (dataset == nullptr)
                return;

            auto src = this->sourceFor(*dataset);
            if (!src)
                return;

            {
                std::lock_guard applyLock(this->applyMutex);
                ApplyGuard guard;
                auto written = src->writeAppliedBatch(*dataset, message.applied);
                if (!written.has_value()) {
                    this->runtime.logWarn(
                        "DatabaseSync snapshot finalize failed: " + written.error().message()
                    );
                    return;
                }

                this->pending.erase(dataset->name);
                bumpTypedTableRevision();
            }

            this->runtime.logInfo(
                "DatabaseSync snapshot for dataset '" + dataset->name
                + "' completed from node " + std::to_string(conn->nodeId)
            );
            this->sendVectors(conn, *dataset);
        }

        void pushDelta(std::shared_ptr<Connection> const& conn, DatasetState& dataset) {
            {
                std::lock_guard lock(conn->dataMutex);
                if (conn->blockedDatasets.contains(dataset.name))
                    return;
            }

            auto src = this->sourceFor(dataset);
            if (!src)
                return;
            auto extents = src->journalExtents(dataset);
            if (!extents.has_value() || extents->empty())
                return;

            std::vector<std::tuple<OriginId, Seq, Seq>> ranges;
            {
                std::lock_guard lock(conn->dataMutex);
                auto& applied = conn->peerApplied[dataset.name];
                auto& sent = conn->sentMax[dataset.name];
                for (auto const& extent : extents.value()) {
                    Seq peer = 0;
                    if (auto it = applied.find(extent.origin); it != applied.end())
                        peer = it->second;

                    Seq from = std::max(extent.minSeq, peer + 1);
                    if (auto it = sent.find(extent.origin); it != sent.end() && it->second >= from)
                        from = it->second + 1;
                    if (from > extent.maxSeq)
                        continue;

                    Seq to = std::min<Seq>(extent.maxSeq, from + kChangeBatchRows - 1);
                    sent[extent.origin] = to;
                    ranges.emplace_back(extent.origin, from, to);
                }
            }

            for (auto const& [origin, from, to] : ranges) {
                auto changes = src->readJournal(dataset, origin, from, to, kChangeBatchRows);
                if (!changes.has_value() || changes->empty()) {
                    std::lock_guard lock(conn->dataMutex);
                    auto& sent = conn->sentMax[dataset.name];
                    if (auto it = sent.find(origin); it != sent.end() && it->second >= from)
                        it->second = from > 0 ? from - 1 : 0;
                    if (!changes.has_value())
                        this->runtime.logWarn("DatabaseSync journal read failed: " + changes.error().message());
                    continue;
                }

                SyncMessage batch;
                batch.dataset = dataset.name;
                batch.nodeId = this->config.nodeId;
                {
                    std::lock_guard lock(this->controlMutex);
                    batch.term = this->term;
                    batch.epoch = this->epoch;
                    batch.leaderId = this->leaderId;
                }
                batch.changeSets = std::move(*changes);
                this->sendMessage(conn, MessageType::ChangeBatch, std::move(batch));
            }
        }

        void checkSnapshotNeed(
            std::shared_ptr<Connection> const& conn, DatasetState& dataset, int64_t now
        ) {
            std::vector<VectorExtent> extents;
            {
                std::lock_guard lock(conn->dataMutex);
                auto it = conn->peerExtents.find(dataset.name);
                if (it == conn->peerExtents.end())
                    return;
                extents = it->second;
            }
            if (extents.empty())
                return;

            auto src = this->sourceFor(dataset);
            if (!src)
                return;
            auto appliedList = src->listApplied(dataset);
            if (!appliedList.has_value())
                return;
            std::unordered_map<OriginId, Seq> applied;
            for (auto const& [origin, seq] : appliedList.value())
                applied[origin] = seq;

            for (auto const& extent : extents) {
                if (!extent.hasData || extent.maxSeq == 0)
                    continue;
                Seq ours = 0;
                if (auto it = applied.find(extent.origin); it != applied.end())
                    ours = it->second;
                if (extent.minSeq <= ours + 1 || ours >= extent.maxSeq)
                    continue;

                {
                    std::lock_guard lock(conn->dataMutex);
                    auto& last = conn->lastSnapshotRequest[dataset.name];
                    if (now - last < 5000)
                        return;
                    last = now;
                }

                SyncMessage request;
                request.dataset = dataset.name;
                request.nodeId = this->config.nodeId;
                {
                    std::lock_guard lock(this->controlMutex);
                    request.term = this->term;
                    request.epoch = this->epoch;
                    request.leaderId = this->leaderId;
                }
                this->sendMessage(conn, MessageType::SnapshotRequest, request);
                return;
            }
        }

        void dataTick(int64_t now) {
            std::unordered_set<NodeId> neighbors;
            NodeId parentId = 0;
            NodeId backupId = 0;
            {
                std::lock_guard lock(this->controlMutex);
                parentId = this->parent;
                backupId = this->backupParent;
                if (parentId != 0)
                    neighbors.insert(parentId);
                for (NodeId child : this->children)
                    neighbors.insert(child);
            }

            auto conns = this->connectionSnapshot();
            std::unordered_map<NodeId, std::shared_ptr<Connection>> byNode;
            for (auto const& conn : conns)
                byNode[conn->nodeId] = conn;

            if (parentId != 0 && !byNode.contains(parentId) && backupId != 0)
                neighbors.insert(backupId);

            std::vector<std::shared_ptr<Connection>> targets;
            for (NodeId id : neighbors) {
                auto it = byNode.find(id);
                if (it != byNode.end() && it->second && it->second->alive && it->second->ready)
                    targets.push_back(it->second);
            }
            if (targets.empty())
                return;

            for (auto* dataset : this->runtime.datasets()) {
                if (dataset == nullptr)
                    continue;

                for (auto const& conn : targets) {
                    bool sendVector = false;
                    {
                        std::lock_guard lock(conn->dataMutex);
                        auto& last = conn->lastVectorSent[dataset->name];
                        if (now - last >= 1000) {
                            last = now;
                            sendVector = true;
                        }
                    }
                    if (sendVector)
                        this->sendVectors(conn, *dataset);

                    this->pushDelta(conn, *dataset);
                    this->checkSnapshotNeed(conn, *dataset, now);
                }
            }
        }

        void trimJournals() {
            bool leader = false;
            {
                std::lock_guard lock(this->controlMutex);
                leader = this->isLeader;
            }
            if (!leader)
                return;

            auto conns = this->connectionSnapshot();
            std::unordered_map<NodeId, std::shared_ptr<Connection>> byNode;
            for (auto const& conn : conns)
                byNode[conn->nodeId] = conn;

            for (auto* dataset : this->runtime.datasets()) {
                if (dataset == nullptr)
                    continue;

                auto src = this->sourceFor(*dataset);
                if (!src)
                    continue;
                auto extents = src->journalExtents(*dataset);
                if (!extents.has_value() || extents->empty())
                    continue;

                auto appliedList = src->listApplied(*dataset);
                if (!appliedList.has_value())
                    continue;
                std::unordered_map<OriginId, Seq> selfApplied;
                for (auto const& [origin, seq] : appliedList.value())
                    selfApplied[origin] = seq;

                for (auto const& extent : extents.value()) {
                    Seq safe = selfApplied.contains(extent.origin) ? selfApplied[extent.origin] : 0;
                    bool known = true;
                    for (auto const& node : this->config.nodes) {
                        if (node.id == this->config.nodeId)
                            continue;
                        auto it = byNode.find(node.id);
                        if (it == byNode.end() || !it->second) {
                            known = false;
                            break;
                        }
                        std::lock_guard lock(it->second->dataMutex);
                        auto datasetIt = it->second->peerApplied.find(dataset->name);
                        if (datasetIt == it->second->peerApplied.end()) {
                            known = false;
                            break;
                        }
                        auto originIt = datasetIt->second.find(extent.origin);
                        Seq seq = originIt == datasetIt->second.end() ? 0 : originIt->second;
                        safe = std::min(safe, seq);
                    }
                    if (!known || safe < extent.minSeq)
                        continue;

                    auto trimmed = src->trimJournal(*dataset, extent.origin, safe);
                    if (!trimmed.has_value())
                        continue;
                }
            }
        }

        void tick() {
            int64_t now = steadyMs();
            this->reapConnections();

            std::vector<Task> tasks;
            {
                std::lock_guard lock(this->controlMutex);
                if (this->isLeader) {
                    if (now - this->lastHeartbeat >= this->config.election.heartbeatMs) {
                        this->lastHeartbeat = now;
                        tasks.push_back(Task{
                            nullptr, MessageType::Heartbeat, this->heartbeatMessageLocked()
                        });
                    }
                    if (now - this->lastTreeBroadcast >= this->config.election.leaseTtlMs) {
                        this->lastTreeBroadcast = now;
                        this->buildTreeLocked();
                        tasks.push_back(Task{
                            nullptr, MessageType::TreeUpdate, this->treeMessageLocked()
                        });
                    }
                } else if (now >= this->electionDeadline) {
                    this->term += 1;
                    this->votedFor = this->config.nodeId;
                    this->leaderId = 0;
                    this->isLeader = false;
                    this->votes.clear();
                    this->votes.insert(this->config.nodeId);
                    this->electionDeadline = this->nextElectionDeadline();

                    if (this->config.quorum(this->votes.size())) {
                        this->becomeLeaderLocked();
                        tasks.push_back(Task{
                            nullptr, MessageType::TreeUpdate, this->treeMessageLocked()
                        });
                        tasks.push_back(Task{
                            nullptr, MessageType::Heartbeat, this->heartbeatMessageLocked()
                        });
                    } else {
                        SyncMessage request;
                        request.term = this->term;
                        request.nodeId = this->config.nodeId;
                        request.leaderId = 0;
                        request.valueA = this->localMaxSeq();
                        tasks.push_back(Task{ nullptr, MessageType::VoteRequest, request });
                    }
                }
            }

            for (auto const& task : tasks) {
                if (task.target)
                    this->sendMessage(task.target, task.type, task.message);
                else
                    this->broadcast(task.type, task.message);
            }

            if (now - this->lastDataTick >= this->config.transport.flushIntervalMs) {
                this->lastDataTick = now;
                this->dataTick(now);
            }
            if (now - this->lastTrim >= 30000) {
                this->lastTrim = now;
                this->trimJournals();
            }
        }

        void tickLoop() {
            while (this->running.load() && !this->stopping.load()) {
                this->tick();
                std::this_thread::sleep_for(std::chrono::milliseconds(kTickIntervalMs));
            }
        }

        void dialLoop(SyncNodeConfig node) {
            while (this->running.load() && !this->stopping.load()) {
                auto existing = this->connectionFor(node.id);
                if (existing) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                    continue;
                }

                asio::error_code ec;
                auto address = asio::ip::make_address(node.address, ec);
                std::vector<asio::ip::tcp::endpoint> endpoints;
                if (ec) {
                    asio::ip::tcp::resolver resolver(this->io);
                    auto resolved = resolver.resolve(node.address, std::to_string(node.port), ec);
                    if (ec) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
                        continue;
                    }
                    for (auto const& entry : resolved)
                        endpoints.push_back(entry.endpoint());
                } else {
                    endpoints.emplace_back(address, node.port);
                }

                std::shared_ptr<asio::ip::tcp::socket> socket;
                bool connected = false;
                for (auto const& endpoint : endpoints) {
                    if (!this->running.load() || this->stopping.load())
                        break;
                    auto candidate = std::make_shared<asio::ip::tcp::socket>(this->io);
                    if (!this->connectSocket(*candidate, endpoint))
                        continue;
                    socket = std::move(candidate);
                    connected = true;
                    break;
                }
                if (!connected || !socket) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                    continue;
                }

                SecureSession session;
                if (!this->initiatorHandshake(*socket, node.id, session)) {
                    asio::error_code ignored;
                    socket->close(ignored);
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                    continue;
                }

                auto conn = std::make_shared<Connection>(this->io);
                conn->nodeId = node.id;
                conn->socket = std::move(*socket);
                conn->session = std::move(session);
                this->attachConnection(conn);
            }
        }

        void handleAccepted(asio::ip::tcp::socket socket) {
            std::string remoteIp = socketRemoteAddress(socket);
            SecureSession session;
            NodeId remote = 0;
            bool ok = false;
            try {
                ok = this->responderHandshake(socket, remote, session);
            } catch (...) {
                ok = false;
            }
            if (!ok) {
                this->recordAuthFailure(remoteIp);
                asio::error_code ignored;
                socket.close(ignored);
                return;
            }

            this->recordAuthSuccess(remoteIp);
            auto conn = std::make_shared<Connection>(this->io);
            conn->nodeId = remote;
            conn->socket = std::move(socket);
            conn->session = std::move(session);
            this->attachConnection(conn);
        }

        void handleAcceptedGuarded(asio::ip::tcp::socket socket) {
            try {
                this->handleAccepted(std::move(socket));
            } catch (...) {
            }
            {
                std::lock_guard lock(this->workersMutex);
                if (this->activeHandshakes > 0)
                    this->activeHandshakes -= 1;
            }
            this->workersCv.notify_all();
        }

        bool spawnHandshakeWorker(asio::ip::tcp::socket socket) {
            {
                std::lock_guard lock(this->workersMutex);
                if (this->activeHandshakes >= this->config.maxConcurrentHandshakes)
                    return false;
                this->activeHandshakes += 1;
            }
            try {
                std::thread([this, socket = std::move(socket)]() mutable -> void {
                    this->handleAcceptedGuarded(std::move(socket));
                }).detach();
                return true;
            } catch (...) {
                {
                    std::lock_guard lock(this->workersMutex);
                    if (this->activeHandshakes > 0)
                        this->activeHandshakes -= 1;
                }
                this->workersCv.notify_all();
                return false;
            }
        }

        void acceptLoop() {
            asio::error_code ec;
            this->acceptor->non_blocking(true, ec);

            while (this->running.load() && !this->stopping.load()) {
                asio::ip::tcp::socket socket(this->io);
                this->acceptor->accept(socket, ec);
                if (ec) {
                    if (this->stopping.load() || !this->running.load())
                        break;
                    if (ec != asio::error::would_block && ec != asio::error::try_again) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                        continue;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    continue;
                }

                asio::error_code ignored;
                socket.non_blocking(false, ignored);
                std::string remoteIp = socketRemoteAddress(socket);
                if (!this->checkIngressRateLimit(remoteIp) || !this->spawnHandshakeWorker(std::move(socket))) {
                    asio::error_code closeEc;
                    socket.close(closeEc);
                    continue;
                }
            }
        }

        void connectToNode(NodeId nodeId, std::uint64_t shard) {
            auto conn = this->connectionFor(nodeId);
            SyncMessage request;
            request.nodeId = this->config.nodeId;
            request.origin = this->config.nodeId;
            request.valueA = shard;
            {
                std::lock_guard lock(this->controlMutex);
                request.term = this->term;
                request.leaderId = this->leaderId;
            }
            if (conn) {
                this->sendMessage(conn, MessageType::LeaseRequest, request);
            } else {
                this->broadcast(MessageType::LeaseRequest, request);
            }
        }
    };

    SyncService::SyncService(SyncConfig const& config, SyncRuntime& runtime)
        : mImpl(std::make_unique<Impl>(config, runtime)) {}

    SyncService::~SyncService() {
        this->stop();
    }

    ll::Expected<void> SyncService::start() {
        if (this->mImpl->running.load())
            return {};

        SyncCrypto::ensureInitialized();
        auto identityPath = this->mImpl->config.identityFile;
        if (identityPath.empty())
            identityPath = "data/sync/node_identity.key";
        auto loadedIdentity = SyncCrypto::loadOrCreateIdentity(identityPath);
        if (!loadedIdentity.has_value())
            return ll::forwardError(loadedIdentity.error());
        this->mImpl->identity = *loadedIdentity;

        auto trustPath = this->mImpl->config.trustStoreFile;
        if (trustPath.empty())
            trustPath = "data/sync/trusted_nodes.json";
        auto loadedTrust = this->mImpl->trustStore.load(trustPath);
        if (!loadedTrust.has_value())
            return ll::forwardError(loadedTrust.error());

        this->mImpl->pskKey = derivePskKey(this->mImpl->config.secret);
        this->mImpl->runtime.logInfo(
            "DatabaseSync node Ed25519 public key: "
            + SyncCrypto::toHex(this->mImpl->identity.publicKey.data(), this->mImpl->identity.publicKey.size())
        );

        asio::error_code ec;
        auto address = asio::ip::make_address(this->mImpl->config.bindAddress, ec);
        if (ec)
            return ll::makeStringError("invalid database sync bind address: " + this->mImpl->config.bindAddress);

        this->mImpl->acceptor = std::make_unique<asio::ip::tcp::acceptor>(this->mImpl->io);
        this->mImpl->acceptor->open(asio::ip::tcp::v4(), ec);
        if (!ec)
            ec = this->mImpl->acceptor->set_option(asio::socket_base::reuse_address(true), ec);
        if (!ec)
            this->mImpl->acceptor->bind(asio::ip::tcp::endpoint(address, this->mImpl->config.port), ec);
        if (!ec)
            ec = this->mImpl->acceptor->listen(asio::socket_base::max_listen_connections, ec);
        if (ec)
            return ll::makeStringError("database sync listen failed: " + ec.message());

        {
            std::lock_guard lock(this->mImpl->controlMutex);
            this->mImpl->term = 0;
            this->mImpl->votedFor = 0;
            this->mImpl->leaderId = 0;
            this->mImpl->epoch = 0;
            this->mImpl->isLeader = false;
            this->mImpl->electionDeadline = this->mImpl->nextElectionDeadline();
        }

        this->mImpl->stopping.store(false);
        this->mImpl->running.store(true);

        this->mImpl->acceptThread = std::thread([this]() -> void { this->mImpl->acceptLoop(); });
        this->mImpl->tickThread = std::thread([this]() -> void { this->mImpl->tickLoop(); });

        for (auto const& node : this->mImpl->config.nodes) {
            if (node.id == this->mImpl->config.nodeId)
                continue;
            if (this->mImpl->config.nodeId < node.id)
                this->mImpl->dialThreads.emplace_back([this, node]() -> void {
                    this->mImpl->dialLoop(node);
                });
        }

        this->mImpl->runtime.logInfo(
            "DatabaseSync listening on " + this->mImpl->config.bindAddress + ":"
            + std::to_string(this->mImpl->config.port) + " as node "
            + std::to_string(this->mImpl->config.nodeId)
        );

        return {};
    }

    void SyncService::stop() {
        if (!this->mImpl)
            return;
        if (!this->mImpl->running.exchange(false))
            return;

        this->mImpl->stopping.store(true);

        if (this->mImpl->acceptor) {
            asio::error_code ec;
            this->mImpl->acceptor->close(ec);
        }

        std::vector<std::shared_ptr<Connection>> conns;
        {
            std::lock_guard lock(this->mImpl->connMutex);
            for (auto& [node, conn] : this->mImpl->connections)
                if (conn)
                    conns.push_back(conn);
            for (auto& conn : this->mImpl->retired)
                if (conn)
                    conns.push_back(conn);
            this->mImpl->connections.clear();
            this->mImpl->retired.clear();
        }
        for (auto& conn : conns)
            conn->close();

        if (this->mImpl->acceptThread.joinable())
            this->mImpl->acceptThread.join();
        if (this->mImpl->tickThread.joinable())
            this->mImpl->tickThread.join();
        for (auto& thread : this->mImpl->dialThreads)
            if (thread.joinable())
                thread.join();
        this->mImpl->dialThreads.clear();

        {
            std::unique_lock lock(this->mImpl->workersMutex);
            this->mImpl->workersCv.wait_for(lock, std::chrono::seconds(15), [&]() -> bool {
                return this->mImpl->activeHandshakes <= 0;
            });
        }

        for (auto& conn : conns) {
            if (conn) {
                conn->joinThreads();
            }
        }

        this->mImpl->acceptor.reset();
        this->mImpl->runtime.logInfo("DatabaseSync stopped");
    }

    bool SyncService::running() const noexcept {
        return this->mImpl && this->mImpl->running.load();
    }

    void SyncService::onLocalChange(std::string_view dataset, ChangeSet const& changeSet) {
        (void)dataset;
        (void)changeSet;
    }

    void SyncService::requestLease(std::string const& xuid) {
        if (!this->mImpl || !this->mImpl->running.load() || xuid.empty())
            return;

        std::uint64_t shards = this->mImpl->config.playerShards > 0
            ? static_cast<std::uint64_t>(this->mImpl->config.playerShards)
            : 1;
        std::uint64_t shard = std::hash<std::string>{}(xuid) % shards;

        {
            std::lock_guard lock(this->mImpl->controlMutex);
            if (this->mImpl->isLeader) {
                auto& current = this->mImpl->leaseEpoch[shard];
                current = std::max(current + 1, this->mImpl->term);
                return;
            }
        }

        NodeId leader = 0;
        {
            std::lock_guard lock(this->mImpl->controlMutex);
            leader = this->mImpl->leaderId;
        }
        if (leader == 0)
            return;
        this->mImpl->connectToNode(leader, shard);
    }
}
