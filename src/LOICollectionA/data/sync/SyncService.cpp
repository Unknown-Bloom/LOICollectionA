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

#include "LOICollectionA/data/sync/IdentityStore.h"
#include "LOICollectionA/data/sync/SqliteSyncSource.h"
#include "LOICollectionA/data/sync/SyncCapture.h"
#include "LOICollectionA/data/sync/SyncJournal.h"
#include "LOICollectionA/data/sync/SyncProtocol.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/SyncService.h"

namespace LOICollection::data::sync {
    struct Connection;

    namespace service_detail {
        constexpr std::size_t kMaxQueueBytes = 8u << 20;
        constexpr std::size_t kSnapshotRowsPerChunk = 256;
        constexpr std::size_t kSnapshotChunkBytes = 180u << 10;
        constexpr std::size_t kChangeBatchRows = 64;
        constexpr int kHandshakeTimeoutMs = 5000;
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
            static thread_local std::mt19937_64 rng(std::random_device{}());
            std::array<std::uint8_t, 32> nonce{};
            for (std::size_t i = 0; i < nonce.size(); i += 8) {
                auto value = rng();
                std::memcpy(nonce.data() + i, &value, 8);
            }
            return nonce;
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

        std::thread acceptThread;
        std::thread tickThread;
        std::vector<std::thread> dialThreads;
        std::mutex workersMutex;
        std::vector<std::thread> workers;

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

        bool readFrameTimeout(
            asio::ip::tcp::socket& socket, int timeoutMs, std::string& out
        ) {
            auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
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
            if (ok && (length == 0 || length > this->config.transport.maxFrameBytes))
                ok = false;
            if (ok) {
                out.resize(length);
                ok = readExact(out.data(), length);
            }

            asio::error_code ignored;
            socket.non_blocking(false, ignored);
            return ok;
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

        bool readPlain(
            asio::ip::tcp::socket& socket, int timeoutMs, FrameData& out
        ) {
            std::string body;
            if (!this->readFrameTimeout(socket, timeoutMs, body))
                return false;
            auto decoded = decodePlainBody(body);
            if (!decoded.has_value())
                return false;
            out = std::move(*decoded);
            return true;
        }

        bool responderHandshake(
            asio::ip::tcp::socket& socket, NodeId& remoteNode, SecureSession& session
        ) {
            FrameData helloFrame;
            if (!this->readPlain(socket, kHandshakeTimeoutMs, helloFrame)
                || helloFrame.type != MessageType::Hello)
                return false;
            auto remoteHello = decodeHello(helloFrame.payload);
            if (!remoteHello.has_value() || remoteHello->version != 1
                || remoteHello->nodeId == 0 || remoteHello->nodeId == this->config.nodeId
                || this->config.findNode(remoteHello->nodeId) == nullptr)
                return false;

            HandshakeHello localHello;
            localHello.version = 1;
            localHello.nodeId = this->config.nodeId;
            localHello.nonce = randomNonce();
            auto encodedHello = encodeHello(localHello);
            if (!encodedHello.has_value() || !this->sendPlain(socket, MessageType::Hello, *encodedHello))
                return false;

            std::string key = deriveSessionKey(this->config.secret, *remoteHello, localHello);
            FrameData authFrame;
            if (!this->readPlain(socket, kHandshakeTimeoutMs, authFrame)
                || authFrame.type != MessageType::Auth)
                return false;
            std::string expectedInitiator = authTag(key, true, *remoteHello, localHello);
            if (!LOICollection::utils::Hmac::constantTimeEquals(authFrame.payload, expectedInitiator))
                return false;

            std::string responderTag = authTag(key, false, *remoteHello, localHello);
            if (!this->sendPlain(socket, MessageType::Auth, responderTag))
                return false;

            remoteNode = remoteHello->nodeId;
            session = SecureSession(key, false);
            return true;
        }

        bool initiatorHandshake(
            asio::ip::tcp::socket& socket, NodeId expectedNode, SecureSession& session
        ) {
            HandshakeHello localHello;
            localHello.version = 1;
            localHello.nodeId = this->config.nodeId;
            localHello.nonce = randomNonce();
            auto encodedHello = encodeHello(localHello);
            if (!encodedHello.has_value() || !this->sendPlain(socket, MessageType::Hello, *encodedHello))
                return false;

            FrameData helloFrame;
            if (!this->readPlain(socket, kHandshakeTimeoutMs, helloFrame)
                || helloFrame.type != MessageType::Hello)
                return false;
            auto remoteHello = decodeHello(helloFrame.payload);
            if (!remoteHello.has_value() || remoteHello->version != 1
                || remoteHello->nodeId != expectedNode
                || this->config.findNode(remoteHello->nodeId) == nullptr)
                return false;

            std::string key = deriveSessionKey(this->config.secret, localHello, *remoteHello);
            std::string tag = authTag(key, true, localHello, *remoteHello);
            if (!this->sendPlain(socket, MessageType::Auth, tag))
                return false;

            FrameData authFrame;
            if (!this->readPlain(socket, kHandshakeTimeoutMs, authFrame)
                || authFrame.type != MessageType::Auth)
                return false;
            std::string expected = authTag(key, false, localHello, *remoteHello);
            if (!LOICollection::utils::Hmac::constantTimeEquals(authFrame.payload, expected))
                return false;

            session = SecureSession(key, true);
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

            auto applied = journal::listApplied(*dataset.store);
            if (applied.has_value())
                message.applied = std::move(*applied);

            auto extents = journal::journalExtents(*dataset.store);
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
            auto applied = journal::listApplied(*dataset.store);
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
                if (dataset == nullptr || dataset->store == nullptr)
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

            std::lock_guard applyLock(this->applyMutex);
            auto applied = journal::readApplied(*dataset.store, changeSet.origin);
            if (!applied.has_value())
                return;
            Seq current = applied.value();
            if (changeSet.seq <= current)
                return;

            if (changeSet.seq == current + 1) {
                auto result = source::applyChangeSet(dataset, changeSet, true, true);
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

            auto applied = journal::readApplied(*dataset.store, origin);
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
                auto result = source::applyChangeSet(dataset, ready, true, true);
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
            auto changes = journal::readJournal(*dataset->store, message.origin, from, to, 128);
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
            auto* dataset = this->runtime.dataset(message.dataset);
            if (dataset == nullptr || dataset->store == nullptr) {
                SyncMessage error;
                error.dataset = message.dataset;
                error.nodeId = this->config.nodeId;
                error.text = "dataset not mounted";
                this->sendMessage(conn, MessageType::Error, error);
                return;
            }

            std::vector<std::pair<OriginId, Seq>> appliedAtStart;
            auto appliedSnapshot = journal::listApplied(*dataset->store);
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

            std::vector<std::string> tableNames;
            for (auto const& [tableName, schema] : this->runtime.tableList(dataset->name))
                tableNames.push_back(tableName);
            auto storedSchemas = journal::listSchemas(*dataset->store);
            if (storedSchemas.has_value()) {
                for (auto const& schema : storedSchemas.value()) {
                    if (std::find(tableNames.begin(), tableNames.end(), schema.name) == tableNames.end())
                        tableNames.push_back(schema.name);
                }
            }

            for (auto const& tableName : tableNames) {
                auto rows = source::snapshotTable(*dataset, tableName);
                if (!rows.has_value()) {
                    this->runtime.logWarn(
                        "DatabaseSync snapshot table '" + tableName + "' failed: " + rows.error().message()
                    );
                    continue;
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

            std::lock_guard applyLock(this->applyMutex);
            for (auto const& changeSet : message.changeSets) {
                auto result = source::applyChangeSet(*dataset, changeSet, false, false);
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

            {
                std::lock_guard applyLock(this->applyMutex);
                ApplyGuard guard;
                auto batch = WriteBatch::begin(*dataset->store);
                if (!batch.has_value()) {
                    this->runtime.logWarn(
                        "DatabaseSync snapshot finalize failed: " + batch.error().message()
                    );
                    return;
                }

                auto& connection = (*batch)->connection();
                for (auto const& [origin, seq] : message.applied) {
                    auto written = journal::writeApplied(connection, origin, seq);
                    if (!written.has_value()) {
                        this->runtime.logWarn(
                            "DatabaseSync snapshot applied update failed: " + written.error().message()
                        );
                        return;
                    }
                }

                auto committed = (*batch)->commit();
                if (!committed.has_value()) {
                    this->runtime.logWarn(
                        "DatabaseSync snapshot finalize commit failed: " + committed.error().message()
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

            auto extents = journal::journalExtents(*dataset.store);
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
                auto changes = journal::readJournal(*dataset.store, origin, from, to, kChangeBatchRows);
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

            auto appliedList = journal::listApplied(*dataset.store);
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
                if (dataset == nullptr || dataset->store == nullptr)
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
                if (dataset == nullptr || dataset->store == nullptr)
                    continue;

                auto extents = journal::journalExtents(*dataset->store);
                if (!extents.has_value() || extents->empty())
                    continue;

                auto appliedList = journal::listApplied(*dataset->store);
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

                    ApplyGuard guard;
                    auto batch = WriteBatch::begin(*dataset->store);
                    if (!batch.has_value())
                        continue;
                    auto trimmed = journal::trimJournal((*batch)->connection(), extent.origin, safe);
                    if (!trimmed.has_value()) {
                        (void)(*batch)->rollback();
                        continue;
                    }
                    (void)(*batch)->commit();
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
            SecureSession session;
            NodeId remote = 0;
            if (!this->responderHandshake(socket, remote, session)) {
                asio::error_code ignored;
                socket.close(ignored);
                return;
            }

            auto conn = std::make_shared<Connection>(this->io);
            conn->nodeId = remote;
            conn->socket = std::move(socket);
            conn->session = std::move(session);
            this->attachConnection(conn);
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
                std::lock_guard lock(this->workersMutex);
                this->workers.emplace_back([this, socket = std::move(socket)]() mutable -> void {
                    this->handleAccepted(std::move(socket));
                });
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
            std::lock_guard lock(this->mImpl->workersMutex);
            for (auto& thread : this->mImpl->workers)
                if (thread.joinable())
                    thread.join();
            this->mImpl->workers.clear();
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
