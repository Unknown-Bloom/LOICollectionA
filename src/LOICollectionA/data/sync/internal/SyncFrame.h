#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "LOICollectionA/data/sync/SyncProtocol.h"
#include "LOICollectionA/data/sync/internal/SyncCore.h"

namespace LOICollection::data::sync::service_detail {
    class ISyncSocket;
    class ITimer;

    std::string arrayBytes(std::uint8_t const* data, std::size_t size);
    void putU32(std::string& out, std::uint32_t value);
    std::uint32_t readU32(char const* data);
    bool sameHandshakePeer(HandshakePeer const& a, HandshakePeer const& b);
    std::size_t approximateRowBytes(RowChange const& row);

    struct Connection;

    enum class FramePriority : std::uint8_t {
        Control = 0,
        Data = 1,
        Snapshot = 2
    };

    struct Task {
        std::shared_ptr<Connection> target;
        NodeId targetNode = 0;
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

        explicit Connection(std::shared_ptr<ISyncSocket> socket);

        std::shared_ptr<ISyncSocket> socket;
        NodeId nodeId = 0;
        bool initiator = false;
        SecureSession session;

        std::atomic<bool> alive{ true };
        std::atomic<bool> ready{ false };
        std::atomic<std::int64_t> lastSeen{ 0 };
        std::atomic<bool> handshaking{ false };

        std::mutex sendMutex;
        std::mutex recvMutex;

        struct QueuedFrame {
            MessageType type = MessageType::Error;
            std::string payload;
        };

        std::mutex queueMutex;
        std::deque<QueuedFrame> controlQueue;
        std::deque<QueuedFrame> dataQueue;
        std::deque<QueuedFrame> snapshotQueue;
        std::size_t controlBytes = 0;
        std::size_t dataBytes = 0;
        std::size_t snapshotBytes = 0;
        bool writing = false;
        bool queueClosed = false;
        bool blockedData = false;
        std::size_t queueLimit = 4u << 20;

        std::mutex dataMutex;
        std::unordered_map<std::string, std::unordered_map<OriginId, Seq>> peerApplied;
        std::unordered_map<std::string, std::vector<VectorExtent>> peerExtents;
        std::unordered_map<std::string, std::unordered_map<OriginId, Seq>> sentMax;
        std::unordered_map<std::string, std::int64_t> lastVectorSent;
        std::unordered_map<std::string, std::int64_t> lastSnapshotRequest;
        std::unordered_map<std::string, std::int64_t> lastSnapshotServe;
        std::unordered_set<std::string> blockedDatasets;
        std::unordered_map<std::string, SnapshotSession> snapshots;

        std::array<char, 4> readHeader{};
        std::size_t readHeaderGot = 0;
        std::uint32_t readBodySize = 0;
        std::string readBody;
        std::size_t readBodyGot = 0;

        std::mutex timerMutex;
        std::shared_ptr<ITimer> readTimer;
        std::shared_ptr<ITimer> writeTimer;
        std::string writeBuffer;
        std::size_t writeOffset = 0;

        enum class QueueResult {
            Ok,
            Full,
            Failed
        };

        QueueResult enqueueFrame(
            MessageType type, std::string_view payload, FramePriority priority, bool& startWrite
        );
        bool openFrom(std::string_view body, FrameData& out);
        bool dequeueSealed(std::string& out);
        void markWriteDone();
        std::size_t queuedBytes() const noexcept;
        bool close();
    };
}
