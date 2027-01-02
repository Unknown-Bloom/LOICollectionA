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
#include "LOICollectionA/data/sync/SyncCrypto.h"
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
        Pong = 30,
        Pack = 31,
        SpineAttach = 32,
        SpineAck = 33,
        FencePrepare = 34,
        FencePromise = 35,
        FenceGrant = 36,
        DigestSummary = 37,
        DigestMismatch = 38,
        SnapshotManifest = 39,
        SnapshotPageRequest = 40,
        SnapshotPage = 41,
        SnapshotManifestRequest = 42,
        IdentityAnnounce = 43,
        PreVoteRequest = 44,
        PreVoteResponse = 45
    };

    struct HandshakePeer {
        NodeId nodeId = 0;
        std::int64_t timestampMs = 0;
        std::array<std::uint8_t, 32> nonce{};
        std::array<std::uint8_t, 32> identityKey{};
        std::array<std::uint8_t, 32> ephemeralKey{};
    };

    struct HandshakeHello {
        std::uint32_t version = 3;
        HandshakePeer peer;
    };

    struct HandshakeProof {
        HandshakePeer peer;
        std::array<std::uint8_t, 32> pskProof{};
        std::array<std::uint8_t, 64> signature{};
    };

    struct VectorExtent {
        OriginId origin = 0;
        Seq minSeq = 0;
        Seq maxSeq = 0;
        Seq floorSeq = 0;
        bool hasData = false;
    };

    struct VoteProof {
        NodeId voter = 0;
        std::array<std::uint8_t, 64> signature{};
    };

    struct SyncMessage {
        NodeId sourceNode = 0;
        NodeId targetNode = 0;
        std::uint64_t msgId = 0;
        std::uint32_t ttl = 0;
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
        std::vector<VoteProof> proofs;
        std::vector<OriginDigest> digests;
        std::array<std::uint8_t, 32> hash{};
        std::array<std::uint8_t, 64> signature{};
    };

    struct FrameData {
        MessageType type = MessageType::Error;
        std::string payload;
    };

    LOICOLLECTION_A_NDAPI ll::Expected<std::string> encodeHello(HandshakeHello const& hello);
    LOICOLLECTION_A_NDAPI ll::Expected<HandshakeHello> decodeHello(std::string_view data);
    LOICOLLECTION_A_NDAPI ll::Expected<std::string> encodeHandshakeProof(HandshakeProof const& proof);
    LOICOLLECTION_A_NDAPI ll::Expected<HandshakeProof> decodeHandshakeProof(std::string_view data);

    LOICOLLECTION_A_NDAPI std::array<std::uint8_t, 32> derivePskKey(std::string_view secret);
    LOICOLLECTION_A_NDAPI std::array<std::uint8_t, 32> deriveHandshakeMaster(
        std::array<std::uint8_t, 32> const& dhShared, std::array<std::uint8_t, 32> const& pskKey,
        HandshakePeer const& initiator, HandshakePeer const& responder
    );
    LOICOLLECTION_A_NDAPI std::array<std::uint8_t, 32> handshakePskProof(
        std::array<std::uint8_t, 32> const& masterKey
    );
    LOICOLLECTION_A_NDAPI std::array<std::uint8_t, 32> handshakeAuthProof(
        HandshakePeer const& initiator, HandshakePeer const& responder
    );
    LOICOLLECTION_A_NDAPI std::string handshakeResponderSignPayload(
        HandshakePeer const& initiator, HandshakePeer const& responder
    );
    LOICOLLECTION_A_NDAPI std::string handshakeInitiatorSignPayload(
        std::array<std::uint8_t, 32> const& masterKey,
        HandshakePeer const& initiator, HandshakePeer const& responder
    );
    LOICOLLECTION_A_NDAPI std::array<std::uint8_t, 64> deriveSessionSecrets(
        std::array<std::uint8_t, 32> const& masterKey
    );

    LOICOLLECTION_A_NDAPI std::string encodeSnapshotManifestSigningPayload(
        SnapshotManifestData const& manifest
    );
    LOICOLLECTION_A_API void signSnapshotManifest(
        SnapshotManifestData& manifest, NodeIdentity const& identity
    );
    LOICOLLECTION_A_NDAPI bool verifySnapshotManifest(
        SnapshotManifestData const& manifest, std::array<std::uint8_t, 32> const& publicKey
    );

    LOICOLLECTION_A_NDAPI ll::Expected<std::string> encodeMessage(SyncMessage const& message);
    LOICOLLECTION_A_NDAPI ll::Expected<SyncMessage> decodeMessage(MessageType type, std::string_view payload);

    LOICOLLECTION_A_NDAPI std::string encodePlainBody(MessageType type, std::string_view payload);
    LOICOLLECTION_A_NDAPI ll::Expected<FrameData> decodePlainBody(std::string_view body);

    class SecureSession {
    public:
        SecureSession() = default;
        SecureSession(std::string_view sessionKey, bool initiator);
        SecureSession(
            std::array<std::uint8_t, 32> const& sendKey, std::array<std::uint8_t, 32> const& recvKey,
            std::uint64_t rekeyFrameLimit = 0, std::uint64_t rekeyByteLimit = 0
        );

        LOICOLLECTION_A_NDAPI ll::Expected<std::string> seal(MessageType type, std::string_view payload);
        LOICOLLECTION_A_NDAPI ll::Expected<FrameData> open(std::string_view body);

        LOICOLLECTION_A_API void reset();

    private:
        void initKeys(std::array<std::uint8_t, 32> const& sendKey, std::array<std::uint8_t, 32> const& recvKey);
        void advanceSendKey();
        void deriveNextRecv(
            std::array<std::uint8_t, 32>& outKey, std::array<std::uint8_t, 16>& outNonce
        ) const;

        std::array<std::uint8_t, 32> mSendKey{};
        std::array<std::uint8_t, 32> mRecvKey{};
        std::array<std::uint8_t, 16> mSendNonce{};
        std::array<std::uint8_t, 16> mRecvNonce{};
        std::uint64_t mSendSeq = 0;
        std::uint64_t mRecvSeq = 0;
        std::uint64_t mSendEpochFrames = 0;
        std::uint64_t mSendEpochBytes = 0;
        std::uint32_t mSendEpoch = 0;
        std::uint32_t mRecvEpoch = 0;
        std::uint64_t mRekeyFrameLimit = 65536;
        std::uint64_t mRekeyByteLimit = 256ull << 20;
        bool mReady = false;
    };
}
