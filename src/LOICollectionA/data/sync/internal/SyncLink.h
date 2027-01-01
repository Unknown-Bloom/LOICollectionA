#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include <asio.hpp>
#include <ll/api/Expected.h>

#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sync/internal/SyncCore.h"
#include "LOICollectionA/data/sync/internal/SyncFrame.h"

namespace LOICollection::data::sync::service_detail {
    class SyncControl;
    class SyncData;

    class SyncLink {
    public:
        explicit SyncLink(SyncCore& core);

        void bind(SyncControl& control, SyncData& data);

        ll::Expected<void> start();
        void stop();

        std::vector<std::shared_ptr<Connection>> connectionSnapshot();
        std::shared_ptr<Connection> connectionFor(NodeId node);

        void sendMessage(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message
        );
        void sendMessage(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage&& message
        );
        void broadcast(MessageType type, SyncMessage const& message);
        void checkIdle(int64_t now);

    private:
        bool transientError(asio::error_code const& ec) const noexcept;
        bool readExactUntil(
            asio::ip::tcp::socket& socket, char* data, std::size_t size, std::int64_t deadline
        );
        bool readFrameImpl(
            asio::ip::tcp::socket& socket, std::int64_t deadline, int stallMs, bool refresh,
            std::size_t maxBytes, std::string& out
        );
        bool readFrameDeadline(
            asio::ip::tcp::socket& socket, std::chrono::steady_clock::time_point deadline,
            std::size_t maxBytes, std::string& out
        );
        bool readFrameStall(asio::ip::tcp::socket& socket, std::string& out);
        bool writeAll(asio::ip::tcp::socket& socket, std::string_view data);
        bool writeFrame(asio::ip::tcp::socket& socket, std::string_view body);
        std::shared_ptr<Connection> connectPeer(asio::ip::tcp::endpoint const& endpoint);
        bool sendPlain(asio::ip::tcp::socket& socket, MessageType type, std::string_view payload);
        bool readPlainDeadline(
            asio::ip::tcp::socket& socket, std::chrono::steady_clock::time_point deadline,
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
            asio::ip::tcp::socket& socket, NodeId& remoteNode, SecureSession& session
        );
        bool initiatorHandshake(
            asio::ip::tcp::socket& socket, NodeId expectedNode, SecureSession& session
        );
        void writerLoop(std::shared_ptr<Connection> conn);
        void readerLoop(std::shared_ptr<Connection> conn);
        void attachConnection(std::shared_ptr<Connection> conn);
        void onConnectionReady(std::shared_ptr<Connection> const& conn);
        void reapConnections();
        void dialLoop(SyncNodeConfig node);
        void handleAccepted(std::string const& remoteIp, asio::ip::tcp::socket socket);
        void handleAcceptedGuarded(std::string remoteIp, asio::ip::tcp::socket socket);
        bool spawnHandshakeWorker(std::string const& ip, asio::ip::tcp::socket socket);
        void reapHandshakeWorkers();
        void acceptLoop();
        void dispatch(std::shared_ptr<Connection> const& conn, FrameData const& frame);

        struct IpRateState {
            double tokens = 16.0;
            std::int64_t lastRefill = 0;
            int failures = 0;
            std::int64_t banUntil = 0;
        };

        struct HandshakeWorker {
            std::thread thread;
            std::shared_ptr<std::atomic<bool>> done;
        };

        SyncCore& mCore;
        observer<SyncControl> mControl{};
        observer<SyncData> mData{};
        std::unique_ptr<asio::ip::tcp::acceptor> mAcceptor;
        std::thread mAcceptThread;
        std::vector<std::thread> mDialThreads;
        std::mutex mWorkersMutex;
        std::condition_variable mWorkersCv;
        int mActiveHandshakes = 0;
        std::unordered_map<std::string, int> mHandshakeByIp;
        std::vector<HandshakeWorker> mHandshakeWorkers;
        std::mutex mRateMutex;
        std::unordered_map<std::string, IpRateState> mIpStates;
        std::mutex mNonceMutex;
        std::unordered_map<std::string, std::int64_t> mSeenNonces;
        std::mutex mConnMutex;
        std::unordered_map<NodeId, std::shared_ptr<Connection>> mConnections;
        std::vector<std::shared_ptr<Connection>> mRetired;
    };
}
