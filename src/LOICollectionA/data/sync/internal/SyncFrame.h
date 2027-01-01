#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <asio.hpp>

#include "LOICollectionA/data/sync/SyncProtocol.h"
#include "LOICollectionA/data/sync/internal/SyncCore.h"

namespace LOICollection::data::sync::service_detail {
    std::string arrayBytes(std::uint8_t const* data, std::size_t size);
    std::string socketRemoteAddress(asio::ip::tcp::socket const& socket);
    void putU32(std::string& out, std::uint32_t value);
    std::uint32_t readU32(char const* data);
    std::array<std::uint8_t, 32> randomNonce();
    bool sameHandshakePeer(HandshakePeer const& a, HandshakePeer const& b);
    std::size_t approximateRowBytes(RowChange const& row);

    struct Connection;

    struct Task {
        std::shared_ptr<Connection> target;
        MessageType type = MessageType::Error;
        SyncMessage message;
    };

    struct Connection {
        struct SnapshotSession {
            std::uint64_t token = 0;
            OriginId origin = 0;
            bool awaitingBegin = true;
            bool receiving = false;
            std::int64_t updatedAt = 0;
        };

        explicit Connection(std::shared_ptr<asio::io_context> context);

        std::shared_ptr<asio::io_context> io;
        NodeId nodeId = 0;
        asio::ip::tcp::socket socket;
        SecureSession session;

        std::atomic<bool> alive{ true };
        std::atomic<bool> ready{ false };
        std::atomic<std::int64_t> lastSeen{ 0 };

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
        std::unordered_map<std::string, std::int64_t> lastVectorSent;
        std::unordered_map<std::string, std::int64_t> lastSnapshotRequest;
        std::unordered_map<std::string, std::int64_t> lastSnapshotServe;
        std::unordered_set<std::string> blockedDatasets;
        std::unordered_map<std::string, SnapshotSession> snapshots;

        void close();
        bool queueFrame(std::string body);
        bool sendSecure(MessageType type, std::string_view payload);
        void joinThreads();
    };
}
