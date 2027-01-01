#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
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
        bool writeAll(asio::ip::tcp::socket& socket, std::string_view data);
        bool writeFrame(asio::ip::tcp::socket& socket, std::string_view body);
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

        void startAccept();
        void handleAccept(asio::error_code ec, asio::ip::tcp::socket socket);
        void startMaintenance();
        void maintenance();
        void pruneBackupConnections();
        void dialNode(NodeId target);
        void beginConnect(
            NodeId target, std::shared_ptr<asio::ip::tcp::socket> socket,
            std::shared_ptr<asio::steady_timer> timer
        );
        void handshakeInitiator(
            std::shared_ptr<Connection> conn, std::shared_ptr<asio::steady_timer> timer
        );
        void handshakeResponder(std::shared_ptr<Connection> conn, std::string remoteIp);
        bool tryBeginHandshake(std::string const& ip);
        void endHandshake(std::string const& ip);
        void attachConnection(std::shared_ptr<Connection> conn);
        void onConnectionReady(std::shared_ptr<Connection> const& conn);
        void onConnectionClosed(std::shared_ptr<Connection> const& conn);
        void startRead(std::shared_ptr<Connection> conn);
        void readHeader(std::shared_ptr<Connection> conn);
        void readBody(std::shared_ptr<Connection> conn, std::uint32_t size);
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
        bool isControlMessage(MessageType type) const noexcept;
        std::vector<std::shared_ptr<Connection>> neighborsExcept(NodeId node);

        SyncCore& mCore;
        observer<SyncControl> mControl{};
        observer<SyncData> mData{};
        std::unique_ptr<asio::ip::tcp::acceptor> mAcceptor;
        std::shared_ptr<asio::steady_timer> mMaintenanceTimer;

        std::mutex mConnMutex;
        std::unordered_map<NodeId, std::shared_ptr<Connection>> mConnections;
        std::unordered_set<NodeId> mDialing;
        std::int64_t mLastParentDial = 0;
        std::int64_t mParentMissingSince = 0;

        std::mutex mHandshakeMutex;
        int mActiveHandshakes = 0;
        std::unordered_map<std::string, int> mHandshakeByIp;

        std::mutex mRateMutex;
        std::unordered_map<std::string, IpRateState> mIpStates;
        std::mutex mNonceMutex;
        std::unordered_map<std::string, std::int64_t> mSeenNonces;
    };
}
