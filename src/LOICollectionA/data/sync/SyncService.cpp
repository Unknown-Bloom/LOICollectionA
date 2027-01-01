#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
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

#include <asio.hpp>
#include <ll/api/Expected.h>

#include "LOICollectionA/utils/core/Hmac.h"

#include "LOICollectionA/data/sqlite/block/BlockStore.h"
#include "LOICollectionA/data/sqlite/block/WriteBatch.h"

#include "LOICollectionA/data/sync/Hlc.h"
#include "LOICollectionA/data/sync/IdentityStore.h"
#include "LOICollectionA/data/sync/SqliteSyncSource.h"
#include "LOICollectionA/data/sync/SyncCodec.h"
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
        constexpr std::size_t kSnapshotPageSize = 256;
        constexpr std::size_t kSnapshotChunkBytes = 180u << 10;
        constexpr std::size_t kChangeBatchRows = 64;
        constexpr std::size_t kHandshakeMaxFrameBytes = 64u << 10;
        constexpr int kTickIntervalMs = 20;
        constexpr int kHandshakeStallMs = 800;
        constexpr int kFrameStallMs = 1500;
        constexpr int kWriteStallMs = 5000;
        constexpr int kIdleTimeoutMs = 60000;
        constexpr int kSnapshotSessionMs = 30000;
        constexpr int kMaxHandshakesPerIp = 2;
        constexpr std::uint64_t kMaxTermJump = 4;
        constexpr int kConnectTimeoutMs = 3000;
        constexpr int kBanDurationMs = 60000;
        constexpr int kProbationIntervalMs = 2000;
        constexpr int kLogThrottleMs = 5000;
        constexpr std::size_t kLogThrottleEntries = 512;
        constexpr int kProbeSummaryMs = 2000;
        constexpr int kProbeLeaderWaitMs = 3000;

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
            return endpoint.address().to_string();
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
        struct SnapshotSession {
            std::uint64_t token = 0;
            OriginId origin = 0;
            bool awaitingBegin = true;
            bool receiving = false;
            int64_t updatedAt = 0;
        };

        explicit Connection(std::shared_ptr<asio::io_context> context)
            : io(std::move(context)), socket(*this->io) {}

        std::shared_ptr<asio::io_context> io;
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
        std::unordered_map<std::string, SnapshotSession> snapshots;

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
        std::shared_ptr<asio::io_context> io;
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
        std::unordered_map<std::string, int> handshakeByIp;

        NodeIdentity identity{};
        std::array<std::uint8_t, 32> pskKey{};
        TrustStore trustStore;
        std::mutex rateMutex;
        std::unordered_map<std::string, IpRateState> ipStates;
        std::mutex nonceMutex;
        std::unordered_map<std::string, int64_t> seenNonces;
        std::mutex logMutex;
        std::unordered_map<std::string, int64_t> logThrottle;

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
        int64_t lastLeaderContact = 0;
        int64_t lastTrim = 0;
        int64_t lastDataTick = 0;
        int64_t probeAt = 0;
        bool probeLogged = false;
        int64_t startedAt = 0;
        std::unordered_map<NodeId, int64_t> lastOnlineAt;
        std::unordered_set<NodeId> votes;
        std::unordered_map<NodeId, std::array<std::uint8_t, 64>> voteProofs;
        std::vector<VoteProof> leaderProofs;
        std::unordered_map<OriginId, std::uint64_t> leaseEpoch;

        std::mutex applyMutex;
        std::unordered_map<std::string, std::unordered_map<OriginId, std::map<Seq, ChangeSet>>> pending;

        Impl(SyncConfig const& cfg, SyncRuntime& rt)
            : config(cfg), runtime(rt), io(std::make_shared<asio::io_context>()) {}

        bool transientError(asio::error_code const& ec) const noexcept {
            return ec == asio::error::would_block || ec == asio::error::try_again
                || ec == asio::error::in_progress;
        }

        bool readExactUntil(
            asio::ip::tcp::socket& socket, char* data, std::size_t size, int64_t deadline
        ) {
            std::size_t got = 0;
            while (got < size) {
                if (steadyMs() >= deadline || this->stopping.load() || !this->running.load())
                    return false;
                asio::error_code ec;
                auto count = socket.read_some(asio::buffer(data + got, size - got), ec);
                if (!ec) {
                    got += count;
                    continue;
                }
                if (!this->transientError(ec))
                    return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return true;
        }

        bool readFrameImpl(
            asio::ip::tcp::socket& socket, int64_t deadline, int stallMs, bool refresh,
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

        bool readFrameDeadline(
            asio::ip::tcp::socket& socket, std::chrono::steady_clock::time_point deadline,
            std::size_t maxBytes, std::string& out
        ) {
            auto limit = steadyMs()
                + std::chrono::duration_cast<std::chrono::milliseconds>(
                      deadline - std::chrono::steady_clock::now()
                ).count();
            return this->readFrameImpl(socket, limit, 0, false, maxBytes, out);
        }

        bool readFrameStall(asio::ip::tcp::socket& socket, std::string& out) {
            return this->readFrameImpl(
                socket, steadyMs() + kIdleTimeoutMs, kFrameStallMs, true,
                this->config.transport.maxFrameBytes, out
            );
        }

        bool writeAll(asio::ip::tcp::socket& socket, std::string_view data) {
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
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return true;
        }

        bool writeFrame(asio::ip::tcp::socket& socket, std::string_view body) {
            std::string header;
            header.reserve(4);
            putU32(header, static_cast<std::uint32_t>(body.size()));
            return this->writeAll(socket, header) && this->writeAll(socket, body);
        }

        std::shared_ptr<Connection> connectPeer(asio::ip::tcp::endpoint const& endpoint) {
            auto context = std::make_shared<asio::io_context>();
            auto conn = std::make_shared<Connection>(context);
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
                return nullptr;
            conn->socket.async_connect(endpoint, [&](asio::error_code ec) {
                result = ec;
                timer.cancel();
            });
            context->run();
            if (result)
                return nullptr;
            conn->socket.non_blocking(true, result);
            if (result)
                return nullptr;
            return conn;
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
            int value = this->config.handshakeTimeoutMs >= 500 ? this->config.handshakeTimeoutMs : 8000;
            return std::min(value, kHandshakeStallMs);
        }

        void warnThrottled(std::string const& key, std::string const& message) {
            auto now = steadyMs();
            bool emit = false;
            {
                std::lock_guard lock(this->logMutex);
                if (this->logThrottle.size() > kLogThrottleEntries)
                    this->logThrottle.clear();
                auto it = this->logThrottle.find(key);
                if (it == this->logThrottle.end() || now - it->second >= kLogThrottleMs) {
                    this->logThrottle[key] = now;
                    emit = true;
                }
            }
            if (emit)
                this->runtime.logWarn(message);
        }

        bool isAllowedNode(NodeId id) const noexcept {
            return id != 0 && (id == this->config.nodeId || this->config.findNode(id) != nullptr);
        }

        std::optional<std::array<std::uint8_t, 32>> publicKeyFor(NodeId node) const {
            auto const* nodeCfg = this->config.findNode(node);
            if (nodeCfg == nullptr)
                return std::nullopt;
            if (!nodeCfg->publicKey.empty()) {
                auto expected = SyncCrypto::fromHex32(nodeCfg->publicKey);
                if (expected.has_value())
                    return expected;
                return std::nullopt;
            }
            return this->trustStore.lookup(node);
        }

        bool wallAhead(std::int64_t wall, std::int64_t nowMs) const noexcept {
            if (this->config.maxHlcSkewMs <= 0)
                return false;
            return wall > nowMs + static_cast<std::int64_t>(this->config.maxHlcSkewMs);
        }

        bool hlcWithinWindow(Hlc const& hlc, std::int64_t nowMs) const noexcept {
            if (this->config.maxHlcSkewMs <= 0)
                return true;
            auto skew = static_cast<std::int64_t>(this->config.maxHlcSkewMs);
            return hlc.wall >= nowMs - skew && !this->wallAhead(hlc.wall, nowMs);
        }

        bool validChangeSetRows(ChangeSet const& changeSet, std::int64_t nowMs) const noexcept {
            for (auto const& row : changeSet.rows) {
                if (row.origin != 0 && row.origin != changeSet.origin)
                    return false;
                if (this->wallAhead(row.hlc.wall, nowMs))
                    return false;
                if (row.kind == ChangeKind::Upsert) {
                    if (!row.versions.empty() && row.versions.size() != row.cells.size())
                        return false;
                } else if (!row.cells.empty() || !row.versions.empty()) {
                    return false;
                }
                for (auto const& version : row.versions) {
                    if (version.node != changeSet.origin)
                        return false;
                    if (this->wallAhead(version.wall, nowMs))
                        return false;
                }
            }
            return true;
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

        bool isIpBanned(std::string const& ip) {
            if (ip.empty())
                return false;
            std::lock_guard lock(this->rateMutex);
            auto it = this->ipStates.find(ip);
            return it != this->ipStates.end() && it->second.banUntil > steadyMs();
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
                entry.failures = 0;
                entry.banUntil = now + kBanDurationMs;
                entry.tokens = 1.0;
                entry.lastRefill = now;
            }
        }

        void recordAuthSuccess(std::string const& ip) {
            if (ip.empty())
                return;
            auto now = steadyMs();
            std::lock_guard lock(this->rateMutex);
            auto it = this->ipStates.find(ip);
            if (it != this->ipStates.end()) {
                it->second.failures = 0;
                it->second.banUntil = 0;
                it->second.tokens = 16.0;
                it->second.lastRefill = now;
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
            localProof.pskProof = handshakeAuthProof(remoteHello.peer, localPeer);
            auto sigPayloadR = handshakeResponderSignPayload(remoteHello.peer, localPeer);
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
            localHello.version = 3;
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
                SyncCrypto::wipe(master.data(), master.size());
                return false;
            }

            HandshakeProof localProof;
            localProof.peer = localHello.peer;
            localProof.pskProof = handshakePskProof(master);
            auto sigPayloadI = handshakeInitiatorSignPayload(master, localHello.peer, remoteProof.peer);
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

        struct ClusterPresence {
            int online = 1;
            std::vector<NodeId> offline;
        };

        std::size_t nodeTotal() const noexcept {
            return this->config.nodes.empty() ? 1 : this->config.nodes.size();
        }

        ClusterPresence clusterPresence() {
            ClusterPresence presence;
            std::lock_guard lock(this->connMutex);
            for (auto const& node : this->config.nodes) {
                if (node.id == this->config.nodeId)
                    continue;
                auto it = this->connections.find(node.id);
                if (it != this->connections.end() && it->second && it->second->alive)
                    presence.online += 1;
                else
                    presence.offline.push_back(node.id);
            }
            return presence;
        }

        std::string onlineText() {
            auto presence = this->clusterPresence();
            std::string text = std::to_string(presence.online) + "/" + std::to_string(this->nodeTotal());
            if (!presence.offline.empty()) {
                text += " (offline:";
                for (auto id : presence.offline)
                    text += " " + std::to_string(id);
                text += ")";
            }
            return text;
        }

        void logLeaderChange(NodeId previous, NodeId current, std::uint64_t term, bool self) {
            std::string message = previous == 0
                ? "DatabaseSync discovered leader node " + std::to_string(current)
                : "DatabaseSync leader changed from node " + std::to_string(previous)
                    + " to node " + std::to_string(current);
            message += " at term " + std::to_string(term);
            if (self)
                message += " (self)";
            message += ", " + this->onlineText() + " nodes online";
            this->runtime.logInfo(message);
        }

        bool leaderKnown() {
            std::lock_guard lock(this->controlMutex);
            return this->isLeader || this->leaderId != 0;
        }

        void logClusterProbe() {
            NodeId leader = 0;
            NodeId parent = 0;
            std::uint64_t term = 0;
            std::uint64_t epoch = 0;
            bool isLeader = false;
            {
                std::lock_guard lock(this->controlMutex);
                leader = this->leaderId;
                parent = this->parent;
                term = this->term;
                epoch = this->epoch;
                isLeader = this->isLeader;
            }
            auto presence = this->clusterPresence();
            std::string message = "DatabaseSync cluster probe: "
                + std::to_string(presence.online) + "/" + std::to_string(this->nodeTotal())
                + " nodes online, role=" + (isLeader ? "leader" : (leader == 0 ? "electing" : "follower"))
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
            this->runtime.logInfo(message);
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
            std::vector<NodeId> lost;
            {
                std::lock_guard lock(this->connMutex);
                for (auto it = this->connections.begin(); it != this->connections.end();) {
                    if (!it->second || !it->second->alive) {
                        if (it->second) {
                            it->second->close();
                            lost.push_back(it->first);
                        }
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
            for (auto id : lost)
                this->runtime.logInfo(
                    "DatabaseSync disconnected from node " + std::to_string(id)
                    + ", " + this->onlineText() + " nodes online"
                );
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
        }

        void readerLoop(std::shared_ptr<Connection> conn) {
            while (conn->alive) {
                std::string body;
                if (!this->readFrameStall(conn->socket, body))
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
            this->runtime.logInfo(
                "DatabaseSync connected to node " + std::to_string(conn->nodeId)
                + ", " + this->onlineText() + " nodes online"
            );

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
                    item.floorSeq = extent.floorSeq;
                    item.hasData = extent.maxSeq != 0 || extent.floorSeq != 0;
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
            message.proofs = this->leaderProofs;
            return message;
        }

        SyncMessage treeMessageLocked() const {
            SyncMessage message;
            message.term = this->term;
            message.epoch = this->epoch;
            message.nodeId = this->config.nodeId;
            message.leaderId = this->config.nodeId;
            message.tree = this->tree;
            message.proofs = this->leaderProofs;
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
            this->voteProofs[this->config.nodeId] = signVote(this->term, this->config.nodeId, this->identity);
            this->leaderProofs.clear();
            for (auto const& [voter, signature] : this->voteProofs)
                if (this->votes.contains(voter))
                    this->leaderProofs.push_back(VoteProof{ voter, signature });
            this->buildTreeLocked();
            this->lastHeartbeat = steadyMs();
            this->lastTreeBroadcast = this->lastHeartbeat;
            this->lastLeaderContact = this->lastHeartbeat;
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
            this->voteProofs.clear();
            this->leaderProofs.clear();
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

            if (decoded->nodeId != conn->nodeId) {
                this->warnThrottled(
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
                case MessageType::SnapshotBegin: this->handleSnapshotBegin(conn, *decoded); break;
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
            if (message.nodeId != conn->nodeId) {
                this->warnThrottled(
                    "vote-ident:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected vote request with mismatched candidate from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            std::uint64_t ourSeq = this->localMaxSeq();
            SyncMessage response;
            response.nodeId = this->config.nodeId;
            bool granted = false;
            {
                std::lock_guard lock(this->controlMutex);
                auto now = steadyMs();
                auto protectedWindow = static_cast<int64_t>(this->config.election.electionTimeoutMinMs);
                if (this->isLeader || (this->lastLeaderContact != 0
                        && now - this->lastLeaderContact < protectedWindow)) {
                    this->warnThrottled(
                        "vote-active-leader:" + std::to_string(conn->nodeId),
                        "DatabaseSync rejected vote request while leader is active from node "
                        + std::to_string(conn->nodeId)
                    );
                    return;
                }
                if (message.term > this->term && message.term - this->term > kMaxTermJump) {
                    this->warnThrottled(
                        "vote-term:" + std::to_string(conn->nodeId),
                        "DatabaseSync rejected vote request with excessive term jump from node "
                        + std::to_string(conn->nodeId)
                    );
                    return;
                }
                if (message.term > this->term) {
                    this->term = message.term;
                    this->isLeader = false;
                    this->leaderId = 0;
                    this->votedFor = 0;
                    this->votes.clear();
                    this->voteProofs.clear();
                    this->leaderProofs.clear();
                    this->electionDeadline = this->nextElectionDeadline();
                }
                response.term = this->term;
                if (message.term == this->term) {
                    bool upToDate = message.valueA >= ourSeq;
                    if ((this->votedFor == 0 || this->votedFor == message.nodeId) && upToDate) {
                        this->votedFor = message.nodeId;
                        this->electionDeadline = this->nextElectionDeadline();
                        response.flag = true;
                        granted = true;
                    }
                }
                response.leaderId = this->leaderId;
            }
            if (granted)
                response.proofs.push_back(VoteProof{
                    this->config.nodeId, signVote(response.term, message.nodeId, this->identity)
                });
            response.valueA = ourSeq;
            this->sendMessage(conn, MessageType::VoteResponse, response);
        }

        void handleVoteResponse(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            if (message.nodeId != conn->nodeId) {
                this->warnThrottled(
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
                auto publicKey = this->publicKeyFor(proof.voter);
                if (!publicKey.has_value())
                    continue;
                if (!verifyVote(message.term, this->config.nodeId, proof.signature, *publicKey))
                    continue;
                voteSignature = proof.signature;
                hasProof = true;
                break;
            }
            if (message.flag && !hasProof) {
                this->warnThrottled(
                    "vote-resp-proof:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected vote response without valid signed proof from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            std::vector<Task> tasks;
            {
                std::lock_guard lock(this->controlMutex);
                if (message.term != this->term) {
                    this->warnThrottled(
                        "vote-resp-term:" + std::to_string(conn->nodeId),
                        "DatabaseSync ignored vote response with mismatched term from node "
                        + std::to_string(conn->nodeId)
                    );
                    return;
                }
                if (!this->isLeader && message.flag
                    && this->config.findNode(conn->nodeId) != nullptr
                    && conn->nodeId != this->config.nodeId) {
                    this->votes.insert(conn->nodeId);
                    this->voteProofs[conn->nodeId] = voteSignature;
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
            if (message.leaderId != message.nodeId || message.nodeId != conn->nodeId) {
                this->warnThrottled(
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
                std::lock_guard lock(this->controlMutex);
                if (message.term < this->term)
                    return;
                if (message.term > this->term && message.term - this->term > kMaxTermJump) {
                    this->warnThrottled(
                        "heartbeat-term:" + std::to_string(conn->nodeId),
                        "DatabaseSync rejected heartbeat with excessive term jump from node "
                        + std::to_string(conn->nodeId)
                    );
                    return;
                }
                if (!this->validLeaderProofsLocked(message)) {
                    this->warnThrottled(
                        "heartbeat-proof:" + std::to_string(conn->nodeId),
                        "DatabaseSync rejected heartbeat without valid quorum proof from node "
                        + std::to_string(conn->nodeId)
                    );
                    return;
                }
                if (this->isLeader && message.term <= this->term)
                    return;
                previousLeader = this->leaderId;
                if (message.term > this->term) {
                    this->term = message.term;
                    this->votedFor = 0;
                }
                this->isLeader = false;
                this->leaderId = message.leaderId;
                this->epoch = message.epoch;
                this->lastLeaderContact = steadyMs();
                this->electionDeadline = this->nextElectionDeadline();
                seenTerm = this->term;
                ack.term = this->term;
                ack.epoch = this->epoch;
                ack.leaderId = this->leaderId;
            }
            ack.nodeId = this->config.nodeId;
            if (previousLeader != message.leaderId)
                this->logLeaderChange(previousLeader, message.leaderId, seenTerm, false);
            this->sendMessage(conn, MessageType::HeartbeatAck, ack);
        }

        bool validTreeEdgesLocked(
            std::vector<std::pair<NodeId, NodeId>> const& edges, NodeId leader
        ) const {
            std::unordered_map<NodeId, NodeId> parents;
            for (auto const& [node, parent] : edges) {
                if (!this->isAllowedNode(node) || !this->isAllowedNode(parent))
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

        bool validLeaderProofsLocked(SyncMessage const& message) const {
            std::unordered_set<NodeId> seen;
            for (auto const& proof : message.proofs) {
                if (proof.voter == 0 || !this->isAllowedNode(proof.voter))
                    continue;
                if (!seen.insert(proof.voter).second)
                    continue;
                auto publicKey = proof.voter == this->config.nodeId
                    ? std::optional<std::array<std::uint8_t, 32>>(this->identity.publicKey)
                    : this->publicKeyFor(proof.voter);
                if (!publicKey.has_value())
                    continue;
                if (!verifyVote(message.term, message.leaderId, proof.signature, *publicKey))
                    continue;
                if (this->config.quorum(seen.size()))
                    return true;
            }
            return false;
        }

        void handleTreeUpdate(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            if (message.leaderId != message.nodeId || message.leaderId != conn->nodeId) {
                this->warnThrottled(
                    "tree-leader:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected tree update with mismatched leader identity from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            std::unique_lock lock(this->controlMutex);
            if (message.term < this->term)
                return;
            if (message.term > this->term && message.term - this->term > kMaxTermJump) {
                this->warnThrottled(
                    "tree-term:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected tree update with excessive term jump from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            if (!this->validTreeEdgesLocked(message.tree, message.leaderId)) {
                this->warnThrottled(
                    "tree-edges:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected tree update with invalid edges from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            if (!this->validLeaderProofsLocked(message)) {
                this->warnThrottled(
                    "tree-proof:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected tree update without valid quorum proof from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            NodeId previousLeader = this->leaderId;
            if (message.term > this->term) {
                this->term = message.term;
                this->votedFor = 0;
            }
            this->leaderId = message.leaderId;
            this->epoch = message.epoch;
            this->isLeader = message.leaderId == this->config.nodeId;
            this->lastLeaderContact = steadyMs();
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
            std::uint64_t seenTerm = this->term;
            bool self = this->isLeader;
            lock.unlock();
            if (previousLeader != message.leaderId)
                this->logLeaderChange(previousLeader, message.leaderId, seenTerm, self);
        }

        void handleLeaseRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            if (message.origin != conn->nodeId) {
                this->warnThrottled(
                    "lease-origin:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected lease request for foreign origin from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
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
            if (message.dataset.empty() || !this->config.hasDataset(message.dataset))
                return;
            {
                std::lock_guard lock(conn->dataMutex);
                auto& applied = conn->peerApplied[message.dataset];
                applied.clear();
                for (auto const& [origin, seq] : message.applied)
                    if (this->isAllowedNode(origin))
                        applied[origin] = seq;
                auto& extents = conn->peerExtents[message.dataset];
                extents.clear();
                for (auto const& extent : message.extents)
                    if (this->isAllowedNode(extent.origin))
                        extents.push_back(extent);
                auto& sent = conn->sentMax[message.dataset];
                for (auto const& [origin, seq] : applied) {
                    auto it = sent.find(origin);
                    if (it != sent.end() && it->second <= seq)
                        sent.erase(it);
                }
            }
        }

        void handleAck(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            if (message.dataset.empty() || !this->config.hasDataset(message.dataset))
                return;
            std::lock_guard lock(conn->dataMutex);
            auto& applied = conn->peerApplied[message.dataset];
            for (auto const& [origin, seq] : message.applied)
                if (this->isAllowedNode(origin))
                    applied[origin] = seq;
            auto& sent = conn->sentMax[message.dataset];
            for (auto const& [origin, seq] : applied) {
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
            if (changeSet.origin == this->config.nodeId)
                return;
            if (this->config.findNode(changeSet.origin) == nullptr) {
                this->warnThrottled(
                    "origin:" + std::to_string(changeSet.origin),
                    "DatabaseSync rejected changeset from unauthorized origin "
                    + std::to_string(changeSet.origin)
                );
                return;
            }
            auto publicKey = this->publicKeyFor(changeSet.origin);
            if (!publicKey.has_value()) {
                this->warnThrottled(
                    "origin-key:" + std::to_string(changeSet.origin),
                    "DatabaseSync dropped changeset without pinned key for origin "
                    + std::to_string(changeSet.origin)
                );
                return;
            }
            if (!verifyChangeSetSignature(dataset.name, changeSet, *publicKey)) {
                this->warnThrottled(
                    "origin-sig:" + std::to_string(conn->nodeId) + ":" + std::to_string(changeSet.origin),
                    "DatabaseSync rejected changeset with invalid signature from node "
                    + std::to_string(conn->nodeId) + " claiming origin "
                    + std::to_string(changeSet.origin)
                );
                return;
            }
            auto nowMs = HlcClock::nowMilliseconds();
            if (this->wallAhead(changeSet.hlc.wall, nowMs)
                || !this->validChangeSetRows(changeSet, nowMs)) {
                this->warnThrottled(
                    "origin-hlc:" + std::to_string(changeSet.origin),
                    "DatabaseSync rejected changeset with invalid ownership or future HLC from origin "
                    + std::to_string(changeSet.origin)
                );
                return;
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
            Seq floorSeq = 0;
            auto extents = src->journalExtents(*dataset);
            if (extents.has_value()) {
                for (auto const& extent : extents.value())
                    if (extent.origin == message.origin) {
                        floorSeq = extent.floorSeq;
                        break;
                    }
            }
            if (floorSeq > 0 && from <= floorSeq) {
                SyncMessage gap;
                gap.dataset = dataset->name;
                gap.nodeId = this->config.nodeId;
                gap.origin = message.origin;
                gap.text = "requested range is below compaction floor";
                {
                    std::lock_guard lock(this->controlMutex);
                    gap.term = this->term;
                    gap.epoch = this->epoch;
                    gap.leaderId = this->leaderId;
                }
                this->sendMessage(conn, MessageType::Error, gap);
                this->sendVectors(conn, *dataset);
                return;
            }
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

        std::uint64_t newSnapshotToken() const {
            auto nonce = SyncCrypto::randomNonce();
            std::uint64_t token = 0;
            std::memcpy(&token, nonce.data(), sizeof(token));
            return token == 0 ? 1 : token;
        }

        void handleSnapshotRequest(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            auto* dataset = this->runtime.dataset(message.dataset);
            if (dataset == nullptr) {
                SyncMessage error;
                error.dataset = message.dataset;
                error.nodeId = this->config.nodeId;
                error.text = "dataset not mounted";
                this->sendMessage(conn, MessageType::Error, error);
                return;
            }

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

            if (message.origin != this->config.nodeId) {
                SyncMessage error;
                error.dataset = message.dataset;
                error.nodeId = this->config.nodeId;
                error.text = "snapshot origin mismatch";
                this->sendMessage(conn, MessageType::Error, error);
                return;
            }

            auto src = this->sourceFor(*dataset);
            if (!src)
                return;

            std::vector<std::pair<OriginId, Seq>> appliedAtStart;
            std::vector<ChangeSet> proofs;
            Seq appliedSelf = 0;
            auto appliedSnapshot = src->listApplied(*dataset);
            if (appliedSnapshot.has_value()) {
                for (auto const& [origin, seq] : appliedSnapshot.value())
                    if (origin == this->config.nodeId && seq > appliedSelf)
                        appliedSelf = seq;
            }

            std::optional<CompactionFloor> ownFloor;
            auto extents = src->journalExtents(*dataset);
            if (extents.has_value()) {
                for (auto const& extent : extents.value()) {
                    if (extent.origin != this->config.nodeId || extent.floorSeq == 0)
                        continue;
                    ownFloor = CompactionFloor{ extent.origin, extent.floorSeq, extent.floorHlc };
                    break;
                }
            }
            if (ownFloor.has_value()) {
                Seq watermark = std::max(appliedSelf, ownFloor->seq);
                appliedAtStart.emplace_back(this->config.nodeId, watermark);
                ChangeSet proof;
                proof.origin = this->config.nodeId;
                proof.seq = ownFloor->seq;
                proof.hlc = ownFloor->hlc;
                signChangeSet(dataset->name, proof, this->identity);
                proofs.push_back(std::move(proof));
            }

            auto token = this->newSnapshotToken();
            SyncMessage begin;
            begin.dataset = dataset->name;
            begin.nodeId = this->config.nodeId;
            begin.origin = this->config.nodeId;
            begin.valueA = token;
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

            std::string afterKey;
            for (;;) {
                auto page = src->snapshotPage(
                    *dataset, this->config.nodeId, afterKey, kSnapshotPageSize
                );
                if (!page.has_value()) {
                    this->runtime.logWarn(
                        "DatabaseSync snapshot for '" + dataset->name + "' failed: "
                        + page.error().message()
                    );
                    return;
                }
                auto& rows = page.value().rows;
                if (rows.empty())
                    break;
                std::size_t offset = 0;
                while (offset < rows.size()) {
                    ChangeSet chunk;
                    chunk.origin = this->config.nodeId;
                    chunk.seq = 0;
                    chunk.hlc = this->runtime.nextHlc(dataset->name);
                    std::size_t bytes = 0;
                    while (offset < rows.size()
                           && chunk.rows.size() < kSnapshotRowsPerChunk
                           && bytes < kSnapshotChunkBytes) {
                        bytes += approximateRowBytes(rows[offset]);
                        chunk.rows.push_back(std::move(rows[offset]));
                        ++offset;
                    }
                    signChangeSet(dataset->name, chunk, this->identity);

                    SyncMessage chunkMessage;
                    chunkMessage.dataset = dataset->name;
                    chunkMessage.nodeId = this->config.nodeId;
                    chunkMessage.origin = this->config.nodeId;
                    chunkMessage.valueA = token;
                    {
                        std::lock_guard lock(this->controlMutex);
                        chunkMessage.term = this->term;
                        chunkMessage.epoch = this->epoch;
                        chunkMessage.leaderId = this->leaderId;
                    }
                    chunkMessage.changeSets.push_back(std::move(chunk));
                    this->sendMessage(conn, MessageType::SnapshotChunk, std::move(chunkMessage));
                }
                if (rows.size() < kSnapshotPageSize)
                    break;
                if (page.value().nextKey.empty())
                    break;
                afterKey = page.value().nextKey;
            }

            SyncMessage end;
            end.dataset = dataset->name;
            end.nodeId = this->config.nodeId;
            end.origin = this->config.nodeId;
            end.valueA = token;
            {
                std::lock_guard lock(this->controlMutex);
                end.term = this->term;
                end.epoch = this->epoch;
                end.leaderId = this->leaderId;
            }
            end.applied = std::move(appliedAtStart);
            end.changeSets = std::move(proofs);
            this->sendMessage(conn, MessageType::SnapshotEnd, std::move(end));
        }

        void handleSnapshotBegin(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            if (message.dataset.empty() || message.valueA == 0 || message.origin != conn->nodeId)
                return;
            bool rejected = false;
            {
                std::lock_guard lock(conn->dataMutex);
                auto it = conn->snapshots.find(message.dataset);
                if (it == conn->snapshots.end() || !it->second.awaitingBegin
                    || it->second.origin != message.origin) {
                    rejected = true;
                } else {
                    it->second.token = message.valueA;
                    it->second.awaitingBegin = false;
                    it->second.receiving = true;
                    it->second.updatedAt = steadyMs();
                }
            }
            if (rejected)
                this->warnThrottled(
                    "snap-begin:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected unsolicited snapshot begin from node "
                    + std::to_string(conn->nodeId)
                );
        }

        bool validSnapshotChunk(
            std::shared_ptr<Connection> const& conn, SyncMessage const& message, std::int64_t nowMs
        ) const {
            if (message.changeSets.empty())
                return false;
            for (auto const& changeSet : message.changeSets) {
                if (changeSet.origin != conn->nodeId || changeSet.seq != 0)
                    return false;
                if (!this->hlcWithinWindow(changeSet.hlc, nowMs))
                    return false;
                if (!this->validChangeSetRows(changeSet, nowMs))
                    return false;
                for (auto const& row : changeSet.rows) {
                    if (row.origin != conn->nodeId)
                        return false;
                    if (row.kind == ChangeKind::Upsert
                        && (row.cells.empty() || row.versions.size() != row.cells.size()))
                        return false;
                }
            }
            return true;
        }

        void handleSnapshotChunk(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            if (message.dataset.empty())
                return;
            auto* dataset = this->runtime.dataset(message.dataset);
            if (dataset == nullptr)
                return;

            bool rejected = false;
            {
                std::lock_guard lock(conn->dataMutex);
                auto it = conn->snapshots.find(message.dataset);
                if (it == conn->snapshots.end() || !it->second.receiving
                    || it->second.token == 0 || it->second.token != message.valueA
                    || it->second.origin != conn->nodeId || message.origin != conn->nodeId) {
                    rejected = true;
                } else {
                    it->second.updatedAt = steadyMs();
                }
            }
            if (rejected) {
                this->warnThrottled(
                    "snap-chunk:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected snapshot chunk without active session from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            if (!this->validSnapshotChunk(conn, message, HlcClock::nowMilliseconds())) {
                this->warnThrottled(
                    "snap-chunk-data:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected snapshot chunk with invalid origin or version from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            auto publicKey = this->publicKeyFor(conn->nodeId);
            if (!publicKey.has_value()) {
                this->warnThrottled(
                    "snap-chunk-key:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected snapshot chunk without pinned key for node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }
            for (auto const& changeSet : message.changeSets) {
                if (!verifyChangeSetSignature(dataset->name, changeSet, *publicKey)) {
                    this->warnThrottled(
                        "snap-chunk-sign:" + std::to_string(conn->nodeId),
                        "DatabaseSync rejected snapshot chunk with invalid signature from node "
                        + std::to_string(conn->nodeId)
                    );
                    return;
                }
            }

            auto src = this->sourceFor(*dataset);
            if (!src)
                return;
            std::lock_guard applyLock(this->applyMutex);
            for (auto const& changeSet : message.changeSets) {
                auto result = src->applyBatch(*dataset, changeSet, false, false);
                if (!result.has_value())
                    this->warnThrottled(
                        "snap-apply:" + std::to_string(conn->nodeId),
                        "DatabaseSync snapshot chunk apply failed for " + dataset->name + ": "
                        + result.error().message()
                    );
            }
        }

        void handleSnapshotEnd(std::shared_ptr<Connection> const& conn, SyncMessage const& message) {
            if (message.dataset.empty())
                return;
            auto* dataset = this->runtime.dataset(message.dataset);
            if (dataset == nullptr)
                return;

            bool rejected = false;
            {
                std::lock_guard lock(conn->dataMutex);
                auto it = conn->snapshots.find(message.dataset);
                if (it == conn->snapshots.end() || !it->second.receiving
                    || it->second.token == 0 || it->second.token != message.valueA
                    || it->second.origin != conn->nodeId || message.origin != conn->nodeId) {
                    rejected = true;
                } else {
                    it->second.receiving = false;
                    it->second.updatedAt = steadyMs();
                }
            }
            if (rejected) {
                this->warnThrottled(
                    "snap-end:" + std::to_string(conn->nodeId),
                    "DatabaseSync rejected snapshot end without active session from node "
                    + std::to_string(conn->nodeId)
                );
                return;
            }

            std::map<OriginId, Seq> wanted;
            for (auto const& [origin, seq] : message.applied) {
                if (origin == 0 || origin != conn->nodeId || seq == 0)
                    continue;
                if (!this->isAllowedNode(origin))
                    continue;
                auto it = wanted.find(origin);
                if (it == wanted.end() || it->second < seq)
                    wanted[origin] = seq;
            }
            std::map<OriginId, ChangeSet> proofs;
            auto nowMs = HlcClock::nowMilliseconds();
            for (auto const& candidate : message.changeSets) {
                if (candidate.origin != conn->nodeId)
                    continue;
                auto wantedIt = wanted.find(candidate.origin);
                if (wantedIt == wanted.end() || candidate.seq == 0 || candidate.seq > wantedIt->second)
                    continue;
                if (this->wallAhead(candidate.hlc.wall, nowMs)
                    || !this->validChangeSetRows(candidate, nowMs))
                    continue;
                auto publicKey = this->publicKeyFor(candidate.origin);
                if (!publicKey.has_value() || !verifyChangeSetSignature(dataset->name, candidate, *publicKey))
                    continue;
                auto existing = proofs.find(candidate.origin);
                if (existing == proofs.end() || existing->second.seq < candidate.seq)
                    proofs[candidate.origin] = candidate;
            }
            if (proofs.size() < wanted.size()) {
                this->warnThrottled(
                    "snap-end-proof:" + std::to_string(conn->nodeId),
                    "DatabaseSync ignored snapshot end watermark without origin proof from node "
                    + std::to_string(conn->nodeId)
                );
            }
            std::vector<std::pair<std::pair<OriginId, Seq>, ChangeSet>> verified;
            verified.reserve(proofs.size());
            for (auto& [origin, proof] : proofs)
                verified.emplace_back(std::pair{ origin, proof.seq }, std::move(proof));

            auto src = this->sourceFor(*dataset);
            if (!src)
                return;

            {
                std::lock_guard applyLock(this->applyMutex);
                std::vector<std::pair<OriginId, Seq>> accepted;
                for (auto const& [entry, proof] : verified) {
                    auto stored = src->applyBatch(*dataset, proof, true, false);
                    if (!stored.has_value()) {
                        this->warnThrottled(
                            "snap-proof:" + std::to_string(conn->nodeId),
                            "DatabaseSync snapshot proof store failed: " + stored.error().message()
                        );
                        continue;
                    }
                    accepted.push_back(entry);
                }
                ApplyGuard guard;
                auto written = src->writeAppliedBatch(*dataset, accepted);
                if (!written.has_value()) {
                    this->warnThrottled(
                        "snap-finalize:" + std::to_string(conn->nodeId),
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

        void requestSnapshotFor(std::string const& datasetName, OriginId origin, int64_t now) {
            auto target = this->connectionFor(origin);
            if (!target || !target->alive || !target->ready)
                return;
            {
                std::lock_guard lock(target->dataMutex);
                auto& session = target->snapshots[datasetName];
                if ((session.awaitingBegin || session.receiving)
                    && session.origin == origin && now - session.updatedAt < kSnapshotSessionMs)
                    return;
                auto& last = target->lastSnapshotRequest[datasetName];
                if (last != 0 && now - last < 5000)
                    return;
                last = now;
                session = Connection::SnapshotSession{};
                session.origin = origin;
                session.awaitingBegin = true;
                session.updatedAt = now;
            }

            SyncMessage request;
            request.dataset = datasetName;
            request.nodeId = this->config.nodeId;
            request.origin = origin;
            {
                std::lock_guard lock(this->controlMutex);
                request.term = this->term;
                request.epoch = this->epoch;
                request.leaderId = this->leaderId;
            }
            this->sendMessage(target, MessageType::SnapshotRequest, request);
        }

        void pushDelta(
            std::shared_ptr<Connection> const& conn, DatasetState& dataset,
            std::vector<JournalExtent> const& extents
        ) {
            {
                std::lock_guard lock(conn->dataMutex);
                if (conn->blockedDatasets.contains(dataset.name))
                    return;
            }

            auto src = this->sourceFor(dataset);
            if (!src)
                return;

            std::vector<std::tuple<OriginId, Seq, Seq>> ranges;
            std::vector<OriginId> snapshotOrigins;
            {
                std::lock_guard lock(conn->dataMutex);
                auto& applied = conn->peerApplied[dataset.name];
                auto& sent = conn->sentMax[dataset.name];
                for (auto const& extent : extents) {
                    if (extent.origin == conn->nodeId)
                        continue;
                    Seq peer = 0;
                    if (auto it = applied.find(extent.origin); it != applied.end())
                        peer = it->second;

                    if (extent.floorSeq > 0 && peer < extent.floorSeq) {
                        if (std::find(snapshotOrigins.begin(), snapshotOrigins.end(), extent.origin)
                            == snapshotOrigins.end())
                            snapshotOrigins.push_back(extent.origin);
                        continue;
                    }
                    if (extent.maxSeq == 0)
                        continue;
                    Seq from = std::max(extent.minSeq == 0 ? Seq{ 1 } : extent.minSeq, peer + 1);
                    if (auto it = sent.find(extent.origin); it != sent.end() && it->second >= from)
                        from = it->second + 1;
                    if (from > extent.maxSeq)
                        continue;

                    Seq to = std::min<Seq>(extent.maxSeq, from + kChangeBatchRows - 1);
                    sent[extent.origin] = to;
                    ranges.emplace_back(extent.origin, from, to);
                }
            }
            auto now = steadyMs();
            for (OriginId origin : snapshotOrigins)
                this->requestSnapshotFor(dataset.name, origin, now);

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

        void checkSnapshotNeed(DatasetState& dataset, int64_t now) {
            auto src = this->sourceFor(dataset);
            if (!src)
                return;

            std::vector<std::tuple<OriginId, Seq, Seq, Seq>> peers;
            for (auto const& conn : this->connectionSnapshot()) {
                if (!conn || !conn->alive || !conn->ready)
                    continue;
                std::lock_guard lock(conn->dataMutex);
                auto it = conn->peerExtents.find(dataset.name);
                if (it == conn->peerExtents.end())
                    continue;
                for (auto const& extent : it->second) {
                    if (!extent.hasData || (extent.maxSeq == 0 && extent.floorSeq == 0))
                        continue;
                    if (extent.origin == 0 || extent.origin == this->config.nodeId)
                        continue;
                    if (!this->isAllowedNode(extent.origin))
                        continue;
                    peers.emplace_back(extent.origin, extent.minSeq, extent.maxSeq, extent.floorSeq);
                }
            }
            if (peers.empty())
                return;

            auto appliedList = src->listApplied(dataset);
            if (!appliedList.has_value())
                return;
            std::unordered_map<OriginId, Seq> applied;
            for (auto const& [origin, seq] : appliedList.value())
                applied[origin] = seq;

            std::vector<OriginId> missing;
            for (auto const& [origin, minSeq, maxSeq, floorSeq] : peers) {
                Seq ours = 0;
                if (auto it = applied.find(origin); it != applied.end())
                    ours = it->second;
                bool gap = false;
                if (floorSeq > 0 && ours < floorSeq)
                    gap = true;
                else if (maxSeq > ours && minSeq > ours + 1)
                    gap = true;
                if (!gap)
                    continue;
                if (std::find(missing.begin(), missing.end(), origin) == missing.end())
                    missing.push_back(origin);
            }

            for (OriginId origin : missing)
                this->requestSnapshotFor(dataset.name, origin, now);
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
            for (auto* dataset : this->runtime.datasets()) {
                if (dataset == nullptr)
                    continue;

                std::vector<JournalExtent> extents;
                if (auto src = this->sourceFor(*dataset)) {
                    auto loaded = src->journalExtents(*dataset);
                    if (loaded.has_value())
                        extents = std::move(*loaded);
                }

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

                    if (!extents.empty())
                        this->pushDelta(conn, *dataset, extents);
                }
                this->checkSnapshotNeed(*dataset, now);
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

            auto now = steadyMs();
            auto wallNow = HlcClock::nowMilliseconds();
            auto conns = this->connectionSnapshot();
            std::unordered_map<NodeId, std::shared_ptr<Connection>> byNode;
            std::unordered_map<NodeId, int64_t> lastOnline;
            {
                std::lock_guard lock(this->controlMutex);
                for (auto const& conn : conns) {
                    if (conn && conn->alive && conn->ready)
                        this->lastOnlineAt[conn->nodeId] = now;
                }
                lastOnline = this->lastOnlineAt;
            }
            for (auto const& conn : conns)
                byNode[conn->nodeId] = conn;

            int64_t graceMs = this->config.journal.offlineGraceMinutes > 0
                ? static_cast<int64_t>(this->config.journal.offlineGraceMinutes) * 60000
                : std::numeric_limits<int64_t>::max();
            int64_t timeCutoffMs = wallNow
                - static_cast<int64_t>(this->config.journal.retentionHours) * 3600000;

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
                    if (extent.maxSeq == 0)
                        continue;
                    Seq safe = selfApplied.contains(extent.origin) ? selfApplied[extent.origin] : 0;
                    for (auto const& node : this->config.nodes) {
                        if (node.id == this->config.nodeId)
                            continue;
                        Seq peerSeq = 0;
                        bool connected = false;
                        if (auto it = byNode.find(node.id); it != byNode.end()) {
                            auto const& conn = it->second;
                            connected = conn && conn->alive && conn->ready;
                            if (connected) {
                                std::lock_guard lock(conn->dataMutex);
                                auto datasetIt = conn->peerApplied.find(dataset->name);
                                if (datasetIt != conn->peerApplied.end()) {
                                    auto originIt = datasetIt->second.find(extent.origin);
                                    if (originIt != datasetIt->second.end())
                                        peerSeq = originIt->second;
                                }
                            }
                        }
                        if (!connected) {
                            auto seen = lastOnline.find(node.id);
                            int64_t last = seen == lastOnline.end() ? this->startedAt : seen->second;
                            if (now - last > graceMs) {
                                this->warnThrottled(
                                    "trim-lag:" + std::to_string(node.id),
                                    "DatabaseSync trimming past offline node "
                                    + std::to_string(node.id) + " for dataset '" + dataset->name + "'"
                                );
                                continue;
                            }
                            peerSeq = 0;
                        }
                        safe = std::min(safe, peerSeq);
                    }

                    Seq target = 0;
                    if (safe > 0) {
                        auto wallCut = src->journalWallCutoff(*dataset, extent.origin, timeCutoffMs);
                        if (wallCut.has_value() && wallCut.value() > 0)
                            target = std::max(target, std::min(safe, wallCut.value()));
                    }
                    auto countCut = src->journalCountCutoff(
                        *dataset, extent.origin,
                        static_cast<std::size_t>(this->config.journal.maxEntries)
                    );
                    if (countCut.has_value() && countCut.value() > 0)
                        target = std::max(target, countCut.value());
                    if (target <= extent.floorSeq || target == 0)
                        continue;

                    auto trimmed = src->trimJournal(*dataset, extent.origin, target);
                    if (!trimmed.has_value())
                        this->warnThrottled(
                            "trim:" + dataset->name + ":" + std::to_string(extent.origin),
                            "DatabaseSync trim journal failed for " + dataset->name + ": "
                            + trimmed.error().message()
                        );
                }
            }
        }

        void tick() {
            int64_t now = steadyMs();
            auto conns = this->connectionSnapshot();
            for (auto const& conn : conns) {
                if (conn && conn->alive && now - conn->lastSeen > kIdleTimeoutMs)
                    conn->close();
            }
            this->reapConnections();
            if (!this->probeLogged && now >= this->probeAt
                && (now >= this->probeAt + kProbeLeaderWaitMs || this->leaderKnown())) {
                this->probeLogged = true;
                this->logClusterProbe();
            }

            std::vector<Task> tasks;
            {
                std::lock_guard lock(this->controlMutex);
                if (this->isLeader) {
                    if (now - this->lastHeartbeat >= this->config.election.heartbeatMs) {
                        this->lastHeartbeat = now;
                        this->lastLeaderContact = now;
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
                    this->voteProofs.clear();
                    this->leaderProofs.clear();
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
                    asio::ip::tcp::resolver resolver(*this->io);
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

                std::shared_ptr<Connection> conn;
                for (auto const& endpoint : endpoints) {
                    if (!this->running.load() || this->stopping.load())
                        break;
                    auto candidate = this->connectPeer(endpoint);
                    if (!candidate)
                        continue;
                    conn = std::move(candidate);
                    break;
                }
                if (!conn) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                    continue;
                }

                if (!this->initiatorHandshake(conn->socket, node.id, conn->session)) {
                    asio::error_code ignored;
                    conn->socket.close(ignored);
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                    continue;
                }

                conn->nodeId = node.id;
                this->attachConnection(conn);
            }
        }

        void handleAccepted(std::string const& remoteIp, asio::ip::tcp::socket socket) {
            auto conn = std::make_shared<Connection>(this->io);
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

        void handleAcceptedGuarded(std::string remoteIp, asio::ip::tcp::socket socket) {
            try {
                this->handleAccepted(remoteIp, std::move(socket));
            } catch (...) {
            }
            {
                std::lock_guard lock(this->workersMutex);
                if (this->activeHandshakes > 0)
                    this->activeHandshakes -= 1;
                auto it = this->handshakeByIp.find(remoteIp);
                if (it != this->handshakeByIp.end() && --it->second <= 0)
                    this->handshakeByIp.erase(it);
            }
            this->workersCv.notify_all();
        }

        bool spawnHandshakeWorker(std::string const& ip, asio::ip::tcp::socket socket) {
            {
                std::lock_guard lock(this->workersMutex);
                int limit = this->isIpBanned(ip) ? 1 : kMaxHandshakesPerIp;
                auto it = this->handshakeByIp.find(ip);
                int activeIp = it == this->handshakeByIp.end() ? 0 : it->second;
                if (this->activeHandshakes >= this->config.maxConcurrentHandshakes
                    || activeIp >= limit)
                    return false;
                this->activeHandshakes += 1;
                this->handshakeByIp[ip] = activeIp + 1;
            }
            try {
                std::thread([this, ip, socket = std::move(socket)]() mutable -> void {
                    this->handleAcceptedGuarded(ip, std::move(socket));
                }).detach();
                return true;
            } catch (...) {
                {
                    std::lock_guard lock(this->workersMutex);
                    if (this->activeHandshakes > 0)
                        this->activeHandshakes -= 1;
                    auto it = this->handshakeByIp.find(ip);
                    if (it != this->handshakeByIp.end() && --it->second <= 0)
                        this->handshakeByIp.erase(it);
                }
                this->workersCv.notify_all();
                return false;
            }
        }

        void acceptLoop() {
            asio::error_code ec;
            this->acceptor->non_blocking(true, ec);

            while (this->running.load() && !this->stopping.load()) {
                asio::ip::tcp::socket socket(*this->io);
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
                socket.non_blocking(true, ignored);
                std::string remoteIp = socketRemoteAddress(socket);
                if (!this->checkIngressRateLimit(remoteIp)
                    || !this->spawnHandshakeWorker(remoteIp, std::move(socket)))
                    continue;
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

        this->mImpl->acceptor = std::make_unique<asio::ip::tcp::acceptor>(*this->mImpl->io);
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
            this->mImpl->lastLeaderContact = 0;
            this->mImpl->votes.clear();
            this->mImpl->voteProofs.clear();
            this->mImpl->leaderProofs.clear();
            this->mImpl->electionDeadline = this->mImpl->nextElectionDeadline();
        }

        this->mImpl->stopping.store(false);
        this->mImpl->startedAt = steadyMs();
        this->mImpl->running.store(true);
        this->mImpl->probeLogged = false;
        this->mImpl->probeAt = steadyMs() + kProbeSummaryMs;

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

        auto const& nodes = this->mImpl->config.nodes;
        std::string peers;
        for (auto const& node : nodes) {
            if (node.id == this->mImpl->config.nodeId)
                continue;
            if (!peers.empty())
                peers += ", ";
            peers += "node " + std::to_string(node.id) + "@" + node.address + ":"
                + std::to_string(node.port);
        }
        this->mImpl->runtime.logInfo(
            "DatabaseSync cluster: node " + std::to_string(this->mImpl->config.nodeId) + " of "
            + std::to_string(nodes.empty() ? 1 : nodes.size()) + ", quorum "
            + std::to_string(nodes.size() / 2 + 1) + ", peers=[" + (peers.empty() ? "none" : peers) + "]"
        );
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
