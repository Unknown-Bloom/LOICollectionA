#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sodium.h>

#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncProtocol.h"

namespace LOICollection::data::sync::detail {
    constexpr std::size_t kMaxFieldBytes = 16u << 20;
    constexpr std::size_t kMaxVectorItems = 1u << 16;

    class ProtocolWriter {
    public:
        void u8(std::uint8_t value) { this->mData.push_back(static_cast<char>(value)); }

        void u32(std::uint32_t value) {
            for (int i = 0; i < 4; ++i)
                this->mData.push_back(static_cast<char>((value >> (i * 8)) & 0xff));
        }

        void u64(std::uint64_t value) {
            for (int i = 0; i < 8; ++i)
                this->mData.push_back(static_cast<char>((value >> (i * 8)) & 0xff));
        }

        void i64(std::int64_t value) { this->u64(static_cast<std::uint64_t>(value)); }

        void bytes(std::string_view value) {
            this->u32(static_cast<std::uint32_t>(value.size()));
            this->mData.append(value);
        }

        std::string take() { return std::move(this->mData); }

    private:
        std::string mData;
    };

    class ProtocolReader {
    public:
        explicit ProtocolReader(std::string_view data) : mData(data) {}

        bool u8(std::uint8_t& out) {
            if (this->mData.size() < 1)
                return false;
            out = static_cast<std::uint8_t>(this->mData[0]);
            this->mData.remove_prefix(1);
            return true;
        }

        bool u32(std::uint32_t& out) {
            if (this->mData.size() < 4)
                return false;
            out = 0;
            for (int i = 0; i < 4; ++i)
                out |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(this->mData[i])) << (i * 8);
            this->mData.remove_prefix(4);
            return true;
        }

        bool u64(std::uint64_t& out) {
            if (this->mData.size() < 8)
                return false;
            out = 0;
            for (int i = 0; i < 8; ++i)
                out |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(this->mData[i])) << (i * 8);
            this->mData.remove_prefix(8);
            return true;
        }

        bool i64(std::int64_t& out) {
            std::uint64_t value = 0;
            if (!this->u64(value))
                return false;
            out = static_cast<std::int64_t>(value);
            return true;
        }

        bool bytes(std::string& out) {
            std::uint32_t size = 0;
            if (!this->u32(size) || size > kMaxFieldBytes || this->mData.size() < size)
                return false;
            out.assign(this->mData.data(), size);
            this->mData.remove_prefix(size);
            return true;
        }

        std::size_t remainingBytes() const noexcept { return this->mData.size(); }
        bool done() const noexcept { return this->mData.empty(); }

    private:
        std::string_view mData;
    };
}

namespace LOICollection::data::sync {
    namespace detail {
        void writeU64(ProtocolWriter& writer, std::uint64_t value) { writer.u64(value); }

        void writeNonce(ProtocolWriter& writer, std::array<std::uint8_t, 32> const& nonce) {
            writer.bytes(std::string_view(reinterpret_cast<char const*>(nonce.data()), nonce.size()));
        }

        ll::Expected<std::array<std::uint8_t, 32>> readNonce(ProtocolReader& reader) {
            std::string raw;
            if (!reader.bytes(raw) || raw.size() != 32)
                return ll::makeStringError("invalid handshake nonce");

            std::array<std::uint8_t, 32> nonce{};
            std::memcpy(nonce.data(), raw.data(), 32);
            return nonce;
        }

    }

    static std::string bytesView(std::uint8_t const* data, std::size_t size) {
        return std::string(reinterpret_cast<char const*>(data), size);
    }

    static bool isZeroArray(std::uint8_t const* data, std::size_t size) {
        std::uint8_t acc = 0;
        for (std::size_t i = 0; i < size; ++i)
            acc |= data[i];
        return acc == 0;
    }

    static void writePeerFields(detail::ProtocolWriter& writer, HandshakePeer const& peer) {
        writer.u64(peer.nodeId);
        writer.i64(peer.timestampMs);
        writer.bytes(bytesView(peer.nonce.data(), peer.nonce.size()));
        writer.bytes(bytesView(peer.identityKey.data(), peer.identityKey.size()));
        writer.bytes(bytesView(peer.ephemeralKey.data(), peer.ephemeralKey.size()));
    }

    static std::string encodePeerBytes(HandshakePeer const& peer) {
        detail::ProtocolWriter writer;
        writePeerFields(writer, peer);
        return writer.take();
    }

    static ll::Expected<HandshakePeer> decodePeerReader(detail::ProtocolReader& reader) {
        HandshakePeer peer;
        std::string nonce;
        std::string identityKey;
        std::string ephemeralKey;
        if (!reader.u64(peer.nodeId) || !reader.i64(peer.timestampMs)
            || !reader.bytes(nonce) || !reader.bytes(identityKey) || !reader.bytes(ephemeralKey))
            return ll::makeStringError("truncated handshake peer block");
        if (peer.nodeId == 0 || nonce.size() != 32 || identityKey.size() != 32 || ephemeralKey.size() != 32)
            return ll::makeStringError("invalid handshake peer field length");

        std::memcpy(peer.nonce.data(), nonce.data(), 32);
        std::memcpy(peer.identityKey.data(), identityKey.data(), 32);
        std::memcpy(peer.ephemeralKey.data(), ephemeralKey.data(), 32);
        if (isZeroArray(peer.nonce.data(), 32) || isZeroArray(peer.identityKey.data(), 32)
            || isZeroArray(peer.ephemeralKey.data(), 32))
            return ll::makeStringError("handshake peer key or nonce is all zero");
        return peer;
    }

    static std::string handshakeTranscriptV3(HandshakePeer const& initiator, HandshakePeer const& responder) {
        detail::ProtocolWriter writer;
        writer.bytes("LOI-SYNC-HANDSHAKE-V3");
        writer.u32(3);
        writer.bytes(encodePeerBytes(initiator));
        writer.bytes(encodePeerBytes(responder));
        return writer.take();
    }

    static void writeHeaderFields(std::string& out, std::uint32_t epoch, std::uint64_t seq) {
        out.clear();
        out.resize(12);
        for (int i = 0; i < 4; ++i)
            out[i] = static_cast<char>((epoch >> (i * 8)) & 0xff);
        for (int i = 0; i < 8; ++i)
            out[4 + i] = static_cast<char>((seq >> (i * 8)) & 0xff);
    }

    static bool readHeaderFields(std::string_view body, std::uint32_t& epoch, std::uint64_t& seq) {
        if (body.size() < 12)
            return false;
        epoch = 0;
        for (int i = 0; i < 4; ++i)
            epoch |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(body[i])) << (i * 8);
        seq = 0;
        for (int i = 0; i < 8; ++i)
            seq |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(body[4 + i])) << (i * 8);
        return true;
    }

    ll::Expected<std::string> encodeHello(HandshakeHello const& hello) {
        if (hello.version != 3)
            return ll::makeStringError("unsupported handshake version");
        detail::ProtocolWriter writer;
        writer.u32(hello.version);
        writePeerFields(writer, hello.peer);
        return writer.take();
    }

    ll::Expected<HandshakeHello> decodeHello(std::string_view data) {
        detail::ProtocolReader reader(data);
        HandshakeHello hello;
        if (!reader.u32(hello.version) || hello.version != 3)
            return ll::makeStringError("unsupported handshake version");
        auto peer = decodePeerReader(reader);
        if (!peer.has_value())
            return ll::forwardError(peer.error());
        hello.peer = *peer;
        if (!reader.done())
            return ll::makeStringError("handshake has trailing bytes");
        return hello;
    }

    ll::Expected<std::string> encodeHandshakeProof(HandshakeProof const& proof) {
        detail::ProtocolWriter writer;
        writePeerFields(writer, proof.peer);
        writer.bytes(bytesView(proof.pskProof.data(), proof.pskProof.size()));
        writer.bytes(bytesView(proof.signature.data(), proof.signature.size()));
        return writer.take();
    }

    ll::Expected<HandshakeProof> decodeHandshakeProof(std::string_view data) {
        detail::ProtocolReader reader(data);
        HandshakeProof proof;
        auto peer = decodePeerReader(reader);
        if (!peer.has_value())
            return ll::forwardError(peer.error());
        proof.peer = *peer;

        std::string pskProof;
        std::string signature;
        if (!reader.bytes(pskProof) || !reader.bytes(signature) || !reader.done())
            return ll::makeStringError("truncated or trailing handshake proof");
        if (pskProof.size() != 32 || signature.size() != 64)
            return ll::makeStringError("invalid handshake proof field length");

        std::memcpy(proof.pskProof.data(), pskProof.data(), 32);
        std::memcpy(proof.signature.data(), signature.data(), 64);
        if (isZeroArray(proof.pskProof.data(), 32) || isZeroArray(proof.signature.data(), 64))
            return ll::makeStringError("handshake proof field is all zero");
        return proof;
    }

    std::array<std::uint8_t, 32> derivePskKey(std::string_view secret) {
        std::string material = "LOI-SYNC-PSK-V2:";
        material.append(secret);
        auto key = SyncCrypto::hash(material);
        SyncCrypto::wipe(material.data(), material.size());
        return key;
    }

    std::array<std::uint8_t, 32> deriveHandshakeMaster(
        std::array<std::uint8_t, 32> const& dhShared, std::array<std::uint8_t, 32> const& pskKey,
        HandshakePeer const& initiator, HandshakePeer const& responder
    ) {
        std::string ikm = bytesView(dhShared.data(), dhShared.size()) + bytesView(pskKey.data(), pskKey.size());
        std::string salt = bytesView(initiator.nonce.data(), initiator.nonce.size())
            + bytesView(responder.nonce.data(), responder.nonce.size());
        std::string info = "LOI-SYNC-MASTER-V3:";
        info += handshakeTranscriptV3(initiator, responder);
        auto expanded = SyncCrypto::hkdfSha256(ikm, salt, info, 32);
        SyncCrypto::wipe(ikm.data(), ikm.size());

        std::array<std::uint8_t, 32> out{};
        if (expanded.size() == 32)
            std::memcpy(out.data(), expanded.data(), 32);
        SyncCrypto::wipe(expanded.data(), expanded.size());
        return out;
    }

    std::array<std::uint8_t, 32> handshakePskProof(std::array<std::uint8_t, 32> const& masterKey) {
        return SyncCrypto::keyedHash(bytesView(masterKey.data(), masterKey.size()), "LOI-SYNC-PSK-PROOF-I-V3");
    }

    std::array<std::uint8_t, 32> handshakeAuthProof(
        HandshakePeer const& initiator, HandshakePeer const& responder
    ) {
        std::string material = "LOI-SYNC-AUTH-PROOF-R-V3";
        material += handshakeTranscriptV3(initiator, responder);
        return SyncCrypto::hash(material);
    }

    std::string handshakeResponderSignPayload(
        HandshakePeer const& initiator, HandshakePeer const& responder
    ) {
        std::string out = "LOI-SYNC-SIGN-R-V3";
        out += handshakeTranscriptV3(initiator, responder);
        return out;
    }

    std::string handshakeInitiatorSignPayload(
        std::array<std::uint8_t, 32> const& masterKey,
        HandshakePeer const& initiator, HandshakePeer const& responder
    ) {
        std::string out = "LOI-SYNC-SIGN-I-V3";
        auto masterView = bytesView(masterKey.data(), masterKey.size());
        auto keyConfirm = SyncCrypto::keyedHash(masterView, "LOI-SYNC-SIGN-CONFIRM-V3");
        out.append(bytesView(keyConfirm.data(), keyConfirm.size()));
        out += handshakeTranscriptV3(initiator, responder);
        return out;
    }

    std::array<std::uint8_t, 64> deriveSessionSecrets(std::array<std::uint8_t, 32> const& masterKey) {
        std::array<std::uint8_t, 64> out{};
        auto expanded = SyncCrypto::hkdfSha256(
            bytesView(masterKey.data(), masterKey.size()), {}, "LOI-SYNC-SESSION-SECRETS-V2", 64
        );
        if (expanded.size() == 64)
            std::memcpy(out.data(), expanded.data(), 64);
        SyncCrypto::wipe(expanded.data(), expanded.size());
        return out;
    }

    std::string encodeSnapshotManifestSigningPayload(SnapshotManifestData const& manifest) {
        detail::ProtocolWriter writer;
        writer.bytes("LOI-SYNC-SNAPSHOT-V2");
        writer.bytes(manifest.dataset);
        writer.u64(manifest.origin);
        writer.u64(manifest.generation);
        writer.u64(manifest.watermarkSeq);
        writer.u32(manifest.pageCount);
        writer.u64(manifest.totalBytes);
        writer.bytes(std::string_view(
            reinterpret_cast<char const*>(manifest.root.data()), manifest.root.size()
        ));
        return writer.take();
    }

    void signSnapshotManifest(SnapshotManifestData& manifest, NodeIdentity const& identity) {
        manifest.signature = SyncCrypto::sign(encodeSnapshotManifestSigningPayload(manifest), identity.secretKey);
    }

    bool verifySnapshotManifest(
        SnapshotManifestData const& manifest, std::array<std::uint8_t, 32> const& publicKey
    ) {
        return SyncCrypto::verify(
            manifest.signature, encodeSnapshotManifestSigningPayload(manifest), publicKey
        );
    }

    ll::Expected<std::string> encodeMessage(SyncMessage const& message) {
        detail::ProtocolWriter writer;
        writer.u64(message.sourceNode);
        writer.u64(message.targetNode);
        writer.u64(message.msgId);
        writer.u32(message.ttl);
        writer.u64(message.term);
        writer.u64(message.epoch);
        writer.u64(message.nodeId);
        writer.u64(message.leaderId);
        writer.u64(message.origin);
        writer.u64(message.fromSeq);
        writer.u64(message.toSeq);
        writer.u64(message.valueA);
        writer.u64(message.valueB);
        writer.u8(message.flag ? 1 : 0);
        writer.i64(message.hlc.wall);
        writer.u32(message.hlc.logic);
        writer.bytes(message.dataset);
        writer.bytes(message.text);

        writer.u32(static_cast<std::uint32_t>(message.applied.size()));
        for (auto const& [origin, seq] : message.applied) {
            writer.u64(origin);
            writer.u64(seq);
        }

        writer.u32(static_cast<std::uint32_t>(message.extents.size()));
        for (auto const& extent : message.extents) {
            writer.u64(extent.origin);
            writer.u64(extent.minSeq);
            writer.u64(extent.maxSeq);
            writer.u64(extent.floorSeq);
            writer.u8(extent.hasData ? 1 : 0);
        }

        writer.u32(static_cast<std::uint32_t>(message.tree.size()));
        for (auto const& [node, parent] : message.tree) {
            writer.u64(node);
            writer.u64(parent);
        }

        writer.u32(static_cast<std::uint32_t>(message.changeSets.size()));
        for (auto const& changeSet : message.changeSets) {
            auto encoded = encodeChangeSet(changeSet);
            if (!encoded.has_value())
                return ll::forwardError(encoded.error());
            writer.bytes(*encoded);
        }

        writer.u32(static_cast<std::uint32_t>(message.schemas.size()));
        for (auto const& schema : message.schemas) {
            auto encoded = encodeTableSchema(schema);
            if (!encoded.has_value())
                return ll::forwardError(encoded.error());
            writer.bytes(*encoded);
        }

        writer.u32(static_cast<std::uint32_t>(message.proofs.size()));
        for (auto const& proof : message.proofs) {
            writer.u64(proof.voter);
            writer.bytes(std::string_view(
                reinterpret_cast<char const*>(proof.signature.data()), proof.signature.size()
            ));
        }

        writer.u32(static_cast<std::uint32_t>(message.digests.size()));
        for (auto const& digest : message.digests) {
            writer.u64(digest.origin);
            writer.u64(digest.seq);
            writer.u64(digest.count);
            writer.bytes(std::string_view(
                reinterpret_cast<char const*>(digest.root.data()), digest.root.size()
            ));
        }
        writer.bytes(std::string_view(reinterpret_cast<char const*>(message.hash.data()), message.hash.size()));
        writer.bytes(std::string_view(
            reinterpret_cast<char const*>(message.signature.data()), message.signature.size()
        ));

        return writer.take();
    }

    ll::Expected<SyncMessage> decodeMessage(MessageType, std::string_view payload) {
        detail::ProtocolReader reader(payload);
        SyncMessage message;
        std::uint8_t flag = 0;
        if (!reader.u64(message.sourceNode) || !reader.u64(message.targetNode)
            || !reader.u64(message.msgId) || !reader.u32(message.ttl)
            || !reader.u64(message.term) || !reader.u64(message.epoch) || !reader.u64(message.nodeId)
            || !reader.u64(message.leaderId) || !reader.u64(message.origin)
            || !reader.u64(message.fromSeq) || !reader.u64(message.toSeq)
            || !reader.u64(message.valueA) || !reader.u64(message.valueB)
            || !reader.u8(flag) || !reader.i64(message.hlc.wall) || !reader.u32(message.hlc.logic)
            || !reader.bytes(message.dataset) || !reader.bytes(message.text))
            return ll::makeStringError("truncated message header");

        message.flag = flag != 0;

        std::uint32_t count = 0;
        if (!reader.u32(count) || count > detail::kMaxVectorItems
            || count > reader.remainingBytes() / 16)
            return ll::makeStringError("invalid applied vector");
        message.applied.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            OriginId origin = 0;
            Seq seq = 0;
            if (!reader.u64(origin) || !reader.u64(seq))
                return ll::makeStringError("truncated applied vector");
            message.applied.emplace_back(origin, seq);
        }

        if (!reader.u32(count) || count > detail::kMaxVectorItems
            || count > reader.remainingBytes() / 33)
            return ll::makeStringError("invalid extents vector");
        message.extents.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            VectorExtent extent;
            std::uint8_t hasData = 0;
            if (!reader.u64(extent.origin) || !reader.u64(extent.minSeq)
                || !reader.u64(extent.maxSeq) || !reader.u64(extent.floorSeq)
                || !reader.u8(hasData))
                return ll::makeStringError("truncated extents vector");
            extent.hasData = hasData != 0;
            message.extents.push_back(extent);
        }

        if (!reader.u32(count) || count > detail::kMaxVectorItems
            || count > reader.remainingBytes() / 16)
            return ll::makeStringError("invalid tree vector");
        message.tree.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            NodeId node = 0;
            NodeId parent = 0;
            if (!reader.u64(node) || !reader.u64(parent))
                return ll::makeStringError("truncated tree vector");
            message.tree.emplace_back(node, parent);
        }

        if (!reader.u32(count) || count > detail::kMaxVectorItems
            || count > reader.remainingBytes() / 100)
            return ll::makeStringError("invalid changeset vector");
        message.changeSets.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            std::string encoded;
            if (!reader.bytes(encoded))
                return ll::makeStringError("truncated changeset vector");
            auto decoded = decodeChangeSet(encoded);
            if (!decoded.has_value())
                return ll::forwardError(decoded.error());
            message.changeSets.push_back(std::move(*decoded));
        }

        if (!reader.u32(count) || count > detail::kMaxVectorItems
            || count > reader.remainingBytes() / 25)
            return ll::makeStringError("invalid schema vector");
        message.schemas.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            std::string encoded;
            if (!reader.bytes(encoded))
                return ll::makeStringError("truncated schema vector");
            auto decoded = decodeTableSchema(encoded);
            if (!decoded.has_value())
                return ll::forwardError(decoded.error());
            message.schemas.push_back(std::move(*decoded));
        }

        if (!reader.u32(count) || count > detail::kMaxVectorItems
            || count > reader.remainingBytes() / 76)
            return ll::makeStringError("invalid proof vector");
        message.proofs.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            VoteProof proof;
            std::string signature;
            if (!reader.u64(proof.voter) || !reader.bytes(signature)
                || signature.size() != proof.signature.size())
                return ll::makeStringError("truncated proof vector");
            std::memcpy(proof.signature.data(), signature.data(), signature.size());
            message.proofs.push_back(proof);
        }

        if (!reader.u32(count) || count > detail::kMaxVectorItems
            || count > reader.remainingBytes() / 48)
            return ll::makeStringError("invalid digest vector");
        message.digests.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            OriginDigest digest;
            std::string root;
            if (!reader.u64(digest.origin) || !reader.u64(digest.seq) || !reader.u64(digest.count)
                || !reader.bytes(root) || root.size() != digest.root.size())
                return ll::makeStringError("truncated digest vector");
            std::memcpy(digest.root.data(), root.data(), root.size());
            message.digests.push_back(digest);
        }
        std::string hash;
        std::string signature;
        if (!reader.bytes(hash) || !reader.bytes(signature)
            || hash.size() != message.hash.size() || signature.size() != message.signature.size())
            return ll::makeStringError("truncated message authentication block");
        std::memcpy(message.hash.data(), hash.data(), hash.size());
        std::memcpy(message.signature.data(), signature.data(), signature.size());

        if (!reader.done())
            return ll::makeStringError("message has trailing bytes");

        return message;
    }

    std::string encodePlainBody(MessageType type, std::string_view payload) {
        detail::ProtocolWriter writer;
        writer.u32(static_cast<std::uint32_t>(type));
        writer.bytes(payload);
        return writer.take();
    }

    ll::Expected<FrameData> decodePlainBody(std::string_view body) {
        detail::ProtocolReader reader(body);
        std::uint32_t rawType = 0;
        FrameData frame;
        if (!reader.u32(rawType) || rawType == 0
            || rawType > static_cast<std::uint32_t>(MessageType::IdentityAnnounce))
            return ll::makeStringError("invalid frame type");
        frame.type = static_cast<MessageType>(rawType);
        if (!reader.bytes(frame.payload) || !reader.done())
            return ll::makeStringError("invalid frame body");

        return frame;
    }

    SecureSession::SecureSession(std::string_view sessionKey, bool initiator) {
        auto seed = SyncCrypto::keyedHash(
            "LOI-SYNC-SESSION-SEED-V2", sessionKey
        );
        auto expanded = SyncCrypto::hkdfSha256(
            bytesView(seed.data(), seed.size()), {}, "LOI-SYNC-LEGACY-WRAP-V2", 64
        );
        SyncCrypto::wipe(seed.data(), seed.size());

        std::array<std::uint8_t, 32> i2r{};
        std::array<std::uint8_t, 32> r2i{};
        if (expanded.size() == 64) {
            std::memcpy(i2r.data(), expanded.data(), 32);
            std::memcpy(r2i.data(), expanded.data() + 32, 32);
        }
        SyncCrypto::wipe(expanded.data(), expanded.size());

        if (initiator)
            this->initKeys(i2r, r2i);
        else
            this->initKeys(r2i, i2r);
        SyncCrypto::wipe(i2r.data(), i2r.size());
        SyncCrypto::wipe(r2i.data(), r2i.size());
    }

    SecureSession::SecureSession(
        std::array<std::uint8_t, 32> const& sendKey, std::array<std::uint8_t, 32> const& recvKey,
        std::uint64_t rekeyFrameLimit, std::uint64_t rekeyByteLimit
    ) {
        this->initKeys(sendKey, recvKey);
        this->mRekeyFrameLimit = rekeyFrameLimit > 0 ? rekeyFrameLimit : 65536;
        this->mRekeyByteLimit = rekeyByteLimit > 0 ? rekeyByteLimit : (256ull << 20);
    }

    void SecureSession::initKeys(
        std::array<std::uint8_t, 32> const& sendKey, std::array<std::uint8_t, 32> const& recvKey
    ) {
        SyncCrypto::ensureInitialized();
        this->mSendKey = sendKey;
        this->mRecvKey = recvKey;
        auto sendNonce = SyncCrypto::keyedHash(
            bytesView(sendKey.data(), sendKey.size()), "LOI-SYNC-NONCE-BASE-V2"
        );
        auto recvNonce = SyncCrypto::keyedHash(
            bytesView(recvKey.data(), recvKey.size()), "LOI-SYNC-NONCE-BASE-V2"
        );
        std::memcpy(this->mSendNonce.data(), sendNonce.data(), 16);
        std::memcpy(this->mRecvNonce.data(), recvNonce.data(), 16);
        SyncCrypto::wipe(sendNonce.data(), sendNonce.size());
        SyncCrypto::wipe(recvNonce.data(), recvNonce.size());
        this->mSendSeq = 0;
        this->mRecvSeq = 0;
        this->mSendEpochFrames = 0;
        this->mSendEpochBytes = 0;
        this->mSendEpoch = 0;
        this->mRecvEpoch = 0;
        this->mRekeyFrameLimit = 65536;
        this->mRekeyByteLimit = 256ull << 20;
        this->mReady = true;
    }

    void SecureSession::reset() {
        SyncCrypto::wipe(this->mSendKey.data(), this->mSendKey.size());
        SyncCrypto::wipe(this->mRecvKey.data(), this->mRecvKey.size());
        SyncCrypto::wipe(this->mSendNonce.data(), this->mSendNonce.size());
        SyncCrypto::wipe(this->mRecvNonce.data(), this->mRecvNonce.size());
        this->mSendSeq = 0;
        this->mRecvSeq = 0;
        this->mSendEpochFrames = 0;
        this->mSendEpochBytes = 0;
        this->mSendEpoch = 0;
        this->mRecvEpoch = 0;
        this->mReady = false;
    }

    void SecureSession::advanceSendKey() {
        auto keyView = bytesView(this->mSendKey.data(), this->mSendKey.size());
        auto nextKey = SyncCrypto::keyedHash(keyView, "LOI-SYNC-V2-REKEY-KEY");
        auto nextNonceHash = SyncCrypto::keyedHash(keyView, "LOI-SYNC-V2-REKEY-NONCE");
        this->mSendKey = nextKey;
        std::memcpy(this->mSendNonce.data(), nextNonceHash.data(), 16);
        SyncCrypto::wipe(nextKey.data(), nextKey.size());
        SyncCrypto::wipe(nextNonceHash.data(), nextNonceHash.size());
        this->mSendEpoch += 1;
        this->mSendEpochFrames = 0;
        this->mSendEpochBytes = 0;
    }

    void SecureSession::deriveNextRecv(
        std::array<std::uint8_t, 32>& outKey, std::array<std::uint8_t, 16>& outNonce
    ) const {
        auto keyView = bytesView(this->mRecvKey.data(), this->mRecvKey.size());
        outKey = SyncCrypto::keyedHash(keyView, "LOI-SYNC-V2-REKEY-KEY");
        auto nextNonceHash = SyncCrypto::keyedHash(keyView, "LOI-SYNC-V2-REKEY-NONCE");
        std::memcpy(outNonce.data(), nextNonceHash.data(), 16);
        SyncCrypto::wipe(nextNonceHash.data(), nextNonceHash.size());
    }

    ll::Expected<std::string> SecureSession::seal(MessageType type, std::string_view payload) {
        if (!this->mReady)
            return ll::makeStringError("secure session is not ready");
        if (payload.size() > 64u * 1024u * 1024u)
            return ll::makeStringError("payload exceeds session limit");

        if (this->mSendEpochFrames >= this->mRekeyFrameLimit || this->mSendEpochBytes >= this->mRekeyByteLimit)
            this->advanceSendKey();

        std::uint64_t seq = this->mSendSeq + 1;
        std::string header;
        writeHeaderFields(header, this->mSendEpoch, seq);

        std::array<std::uint8_t, 24> nonce{};
        std::memcpy(nonce.data(), this->mSendNonce.data(), 16);
        std::memcpy(nonce.data() + 16, header.data() + 4, 8);

        detail::ProtocolWriter writer;
        writer.u32(static_cast<std::uint32_t>(type));
        std::string plain = writer.take();
        plain.append(payload);

        std::string cipher(plain.size(), '\0');
        std::array<std::uint8_t, 16> mac{};
        unsigned long long macLen = 0;
        int rc = crypto_aead_xchacha20poly1305_ietf_encrypt_detached(
            reinterpret_cast<unsigned char*>(cipher.data()), mac.data(), &macLen,
            reinterpret_cast<unsigned char const*>(plain.data()), static_cast<unsigned long long>(plain.size()),
            reinterpret_cast<unsigned char const*>(header.data()), 12,
            {}, nonce.data(), this->mSendKey.data()
        );
        SyncCrypto::wipe(plain.data(), plain.size());
        if (rc != 0 || macLen != mac.size())
            return ll::makeStringError("AEAD encryption failed");

        std::string body = header;
        body.append(cipher);
        body.append(reinterpret_cast<char const*>(mac.data()), mac.size());

        this->mSendSeq = seq;
        this->mSendEpochFrames += 1;
        this->mSendEpochBytes += payload.size() + 32;
        return body;
    }

    ll::Expected<FrameData> SecureSession::open(std::string_view body) {
        if (!this->mReady)
            return ll::makeStringError("secure session is not ready");
        if (body.size() < 32)
            return ll::makeStringError("secure frame is too short");

        std::uint32_t epoch = 0;
        std::uint64_t seq = 0;
        if (!readHeaderFields(body, epoch, seq))
            return ll::makeStringError("truncated secure header");
        if (seq != this->mRecvSeq + 1)
            return ll::makeStringError("secure frame sequence mismatch");
        if (epoch < this->mRecvEpoch || epoch > this->mRecvEpoch + 1)
            return ll::makeStringError("secure frame epoch mismatch");

        std::array<std::uint8_t, 24> nonce{};
        std::array<std::uint8_t, 32> trialKey{};
        std::array<std::uint8_t, 16> trialNonce{};

        std::uint8_t const* useKey = this->mRecvKey.data();
        if (epoch == this->mRecvEpoch) {
            std::memcpy(nonce.data(), this->mRecvNonce.data(), 16);
        } else {
            this->deriveNextRecv(trialKey, trialNonce);
            std::memcpy(nonce.data(), trialNonce.data(), 16);
            useKey = trialKey.data();
        }
        std::memcpy(nonce.data() + 16, body.data() + 4, 8);

        std::size_t cipherLen = body.size() - 12 - 16;
        std::string plain(cipherLen, '\0');
        int rc = crypto_aead_xchacha20poly1305_ietf_decrypt_detached(
            reinterpret_cast<unsigned char*>(plain.data()), {},
            reinterpret_cast<unsigned char const*>(body.data()) + 12, static_cast<unsigned long long>(cipherLen),
            reinterpret_cast<unsigned char const*>(body.data()) + 12 + cipherLen,
            reinterpret_cast<unsigned char const*>(body.data()), 12,
            nonce.data(), useKey
        );

        if (rc == 0 && epoch != this->mRecvEpoch) {
            this->mRecvKey = trialKey;
            this->mRecvNonce = trialNonce;
            this->mRecvEpoch = epoch;
        }
        SyncCrypto::wipe(trialKey.data(), trialKey.size());
        SyncCrypto::wipe(trialNonce.data(), trialNonce.size());

        if (rc != 0) {
            SyncCrypto::wipe(plain.data(), plain.size());
            return ll::makeStringError("secure frame AEAD authentication failed");
        }

        std::uint32_t rawType = 0;
        for (int i = 0; i < 4; ++i)
            rawType |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(plain[i])) << (i * 8);
        if (rawType == 0 || rawType > static_cast<std::uint32_t>(MessageType::IdentityAnnounce)) {
            SyncCrypto::wipe(plain.data(), plain.size());
            return ll::makeStringError("invalid secure frame type");
        }

        FrameData frame;
        frame.type = static_cast<MessageType>(rawType);
        frame.payload = plain.substr(4);
        SyncCrypto::wipe(plain.data(), plain.size());
        this->mRecvSeq = seq;
        return frame;
    }
}
