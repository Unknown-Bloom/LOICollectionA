#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

namespace LOICollection::data::sync {
    enum class MessageType : std::uint32_t {
        Hello = 1,
        Auth = 2,
        Ready = 3,
        VoteRequest = 10,
        VoteResponse = 11,
        Heartbeat = 12,
        HeartbeatAck = 13,
        TreeUpdate = 14,
        LeaseRequest = 15,
        LeaseGrant = 16,
        Redirect = 17,
        Vectors = 20,
        ChangeBatch = 21,
        SnapshotRequest = 19,
        RequestRange = 22,
        SnapshotBegin = 23,
        SnapshotChunk = 24,
        SnapshotEnd = 25,
        Ack = 26,
        SchemaList = 27,
        Error = 28,
        Ping = 29,
        Pong = 30
    };

    struct HandshakeHello {
        std::uint32_t version = 1;
        NodeId nodeId = 0;
        std::array<std::uint8_t, 32> nonce{};
    };

    struct VectorExtent {
        OriginId origin = 0;
        Seq minSeq = 0;
        Seq maxSeq = 0;
        bool hasData = false;
    };

    struct SyncMessage {
        std::uint64_t term = 0;
        std::uint64_t epoch = 0;
        NodeId nodeId = 0;
        NodeId leaderId = 0;
        OriginId origin = 0;
        Seq fromSeq = 0;
        Seq toSeq = 0;
        std::uint64_t valueA = 0;
        std::uint64_t valueB = 0;
        bool flag = false;
        Hlc hlc;
        std::string dataset;
        std::string text;
        std::vector<std::pair<OriginId, Seq>> applied;
        std::vector<VectorExtent> extents;
        std::vector<std::pair<NodeId, NodeId>> tree;
        std::vector<ChangeSet> changeSets;
        std::vector<TableSchema> schemas;
    };

    struct FrameData {
        MessageType type = MessageType::Error;
        std::string payload;
    };

    LOICOLLECTION_A_NDAPI ll::Expected<std::string> encodeHello(HandshakeHello const& hello);
    LOICOLLECTION_A_NDAPI ll::Expected<HandshakeHello> decodeHello(std::string_view data);

    LOICOLLECTION_A_NDAPI std::string deriveSessionKey(
        std::string_view secret, HandshakeHello const& initiator, HandshakeHello const& responder
    );
    LOICOLLECTION_A_NDAPI std::string authTag(
        std::string_view sessionKey, bool isInitiator, HandshakeHello const& initiatorHello,
        HandshakeHello const& responderHello
    );

    LOICOLLECTION_A_NDAPI ll::Expected<std::string> encodeMessage(SyncMessage const& message);
    LOICOLLECTION_A_NDAPI ll::Expected<SyncMessage> decodeMessage(MessageType type, std::string_view payload);

    LOICOLLECTION_A_NDAPI std::string encodePlainBody(MessageType type, std::string_view payload);
    LOICOLLECTION_A_NDAPI ll::Expected<FrameData> decodePlainBody(std::string_view body);

    class SecureSession {
    public:
        SecureSession() = default;
        SecureSession(std::string_view sessionKey, bool initiator);

        LOICOLLECTION_A_NDAPI ll::Expected<std::string> seal(MessageType type, std::string_view payload);
        LOICOLLECTION_A_NDAPI ll::Expected<FrameData> open(std::string_view body);

        LOICOLLECTION_A_API void reset();

    private:
        bool mInitiator = false;
        std::string mSendEnc;
        std::string mSendMac;
        std::string mRecvEnc;
        std::string mRecvMac;
        std::uint64_t mSendSeq = 0;
        std::uint64_t mRecvSeq = 0;
        bool mReady = false;
    };
}
