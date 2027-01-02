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

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sync/internal/SyncCore.h"
#include "LOICollectionA/data/sync/internal/SyncExecutor.h"
#include "LOICollectionA/data/sync/internal/SyncFrame.h"
#include "LOICollectionA/data/sync/internal/SyncTransport.h"

namespace LOICollection::data::sync::service_detail {
    class SyncControl;
    class SyncData;

    class SyncLink {
    public:
        explicit SyncLink(SyncCore& core);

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
}
