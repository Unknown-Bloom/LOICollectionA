#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "LOICollectionA/utils/core/ChaCha20.h"
#include "LOICollectionA/utils/core/Hmac.h"

#include "LOICollectionA/data/sync/SyncCodec.h"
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

        std::string handshakeTranscript(HandshakeHello const& initiator, HandshakeHello const& responder) {
            std::string out = "LOI-SYNC";
            out.append(reinterpret_cast<char const*>(initiator.nonce.data()), initiator.nonce.size());
            out.append(reinterpret_cast<char const*>(responder.nonce.data()), responder.nonce.size());
            ProtocolWriter writer;
            writer.u64(initiator.nodeId);
            writer.u64(responder.nodeId);
            out += writer.take();
            return out;
        }

        std::string nonceForSeq(std::uint64_t seq) {
            std::string nonce(12, '\0');
            for (int i = 0; i < 8; ++i)
                nonce[4 + i] = static_cast<char>((seq >> (i * 8)) & 0xff);
            return nonce;
        }

        std::string headerFor(MessageType type, std::uint64_t seq) {
            ProtocolWriter writer;
            writer.u32(static_cast<std::uint32_t>(type));
            writer.u64(seq);
            return writer.take();
        }
    }

    ll::Expected<std::string> encodeHello(HandshakeHello const& hello) {
        detail::ProtocolWriter writer;
        writer.u32(hello.version);
        writer.u64(hello.nodeId);
        detail::writeNonce(writer, hello.nonce);
        return writer.take();
    }

    ll::Expected<HandshakeHello> decodeHello(std::string_view data) {
        detail::ProtocolReader reader(data);
        HandshakeHello hello;
        if (!reader.u32(hello.version) || !reader.u64(hello.nodeId))
            return ll::makeStringError("truncated handshake");

        auto nonce = detail::readNonce(reader);
        if (!nonce.has_value())
            return ll::forwardError(nonce.error());
        hello.nonce = *nonce;
        if (!reader.done())
            return ll::makeStringError("handshake has trailing bytes");

        return hello;
    }

    std::string deriveSessionKey(
        std::string_view secret, HandshakeHello const& initiator, HandshakeHello const& responder
    ) {
        return LOICollection::utils::Hmac::sha256(secret, detail::handshakeTranscript(initiator, responder));
    }

    std::string authTag(
        std::string_view sessionKey, bool isInitiator, HandshakeHello const& initiatorHello,
        HandshakeHello const& responderHello
    ) {
        std::string data = "auth";
        data.push_back(isInitiator ? 'I' : 'R');
        data += detail::handshakeTranscript(initiatorHello, responderHello);
        return LOICollection::utils::Hmac::sha256(sessionKey, data);
    }

    ll::Expected<std::string> encodeMessage(SyncMessage const& message) {
        detail::ProtocolWriter writer;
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

        return writer.take();
    }

    ll::Expected<SyncMessage> decodeMessage(MessageType, std::string_view payload) {
        detail::ProtocolReader reader(payload);
        SyncMessage message;
        std::uint8_t flag = 0;
        if (!reader.u64(message.term) || !reader.u64(message.epoch) || !reader.u64(message.nodeId)
            || !reader.u64(message.leaderId) || !reader.u64(message.origin)
            || !reader.u64(message.fromSeq) || !reader.u64(message.toSeq)
            || !reader.u64(message.valueA) || !reader.u64(message.valueB)
            || !reader.u8(flag) || !reader.i64(message.hlc.wall) || !reader.u32(message.hlc.logic)
            || !reader.bytes(message.dataset) || !reader.bytes(message.text))
            return ll::makeStringError("truncated message header");

        message.flag = flag != 0;

        std::uint32_t count = 0;
        if (!reader.u32(count) || count > detail::kMaxVectorItems)
            return ll::makeStringError("invalid applied vector");
        message.applied.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            OriginId origin = 0;
            Seq seq = 0;
            if (!reader.u64(origin) || !reader.u64(seq))
                return ll::makeStringError("truncated applied vector");
            message.applied.emplace_back(origin, seq);
        }

        if (!reader.u32(count) || count > detail::kMaxVectorItems)
            return ll::makeStringError("invalid extents vector");
        message.extents.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            VectorExtent extent;
            std::uint8_t hasData = 0;
            if (!reader.u64(extent.origin) || !reader.u64(extent.minSeq)
                || !reader.u64(extent.maxSeq) || !reader.u8(hasData))
                return ll::makeStringError("truncated extents vector");
            extent.hasData = hasData != 0;
            message.extents.push_back(extent);
        }

        if (!reader.u32(count) || count > detail::kMaxVectorItems)
            return ll::makeStringError("invalid tree vector");
        message.tree.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            NodeId node = 0;
            NodeId parent = 0;
            if (!reader.u64(node) || !reader.u64(parent))
                return ll::makeStringError("truncated tree vector");
            message.tree.emplace_back(node, parent);
        }

        if (!reader.u32(count) || count > detail::kMaxVectorItems)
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

        if (!reader.u32(count) || count > detail::kMaxVectorItems)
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
        if (!reader.u32(rawType) || rawType > static_cast<std::uint32_t>(MessageType::Pong))
            return ll::makeStringError("invalid frame type");
        frame.type = static_cast<MessageType>(rawType);
        if (!reader.bytes(frame.payload) || !reader.done())
            return ll::makeStringError("invalid frame body");

        return frame;
    }

    SecureSession::SecureSession(std::string_view sessionKey, bool initiator) : mInitiator(initiator) {
        auto derive = [&](std::string_view label) -> std::string {
            return LOICollection::utils::Hmac::sha256(sessionKey, label);
        };

        if (initiator) {
            this->mSendEnc = derive("i2r-enc");
            this->mSendMac = derive("i2r-mac");
            this->mRecvEnc = derive("r2i-enc");
            this->mRecvMac = derive("r2i-mac");
        } else {
            this->mSendEnc = derive("r2i-enc");
            this->mSendMac = derive("r2i-mac");
            this->mRecvEnc = derive("i2r-enc");
            this->mRecvMac = derive("i2r-mac");
        }
        this->mReady = true;
    }

    void SecureSession::reset() {
        this->mSendEnc.clear();
        this->mSendMac.clear();
        this->mRecvEnc.clear();
        this->mRecvMac.clear();
        this->mSendSeq = 0;
        this->mRecvSeq = 0;
        this->mReady = false;
    }

    ll::Expected<std::string> SecureSession::seal(MessageType type, std::string_view payload) {
        if (!this->mReady)
            return ll::makeStringError("secure session is not ready");

        const auto seq = ++this->mSendSeq;
        auto header = detail::headerFor(type, seq);
        auto nonce = detail::nonceForSeq(seq);
        auto cipher = LOICollection::utils::ChaCha20::crypt(this->mSendEnc, nonce, 0, payload);
        auto mac = LOICollection::utils::Hmac::sha256(this->mSendMac, header + cipher);

        std::string body = header;
        body += cipher;
        body += mac;
        return body;
    }

    ll::Expected<FrameData> SecureSession::open(std::string_view body) {
        if (!this->mReady)
            return ll::makeStringError("secure session is not ready");
        if (body.size() < 4 + 8 + 32)
            return ll::makeStringError("secure frame is too short");

        detail::ProtocolReader reader(body);
        std::uint32_t rawType = 0;
        std::uint64_t seq = 0;
        if (!reader.u32(rawType) || !reader.u64(seq))
            return ll::makeStringError("truncated secure header");
        if (rawType == 0 || rawType > static_cast<std::uint32_t>(MessageType::Pong))
            return ll::makeStringError("invalid secure frame type");
        if (seq != this->mRecvSeq + 1)
            return ll::makeStringError("secure frame sequence mismatch");

        auto rest = body.substr(12);
        auto header = body.substr(0, 12);
        auto cipher = rest.substr(0, rest.size() - 32);
        auto mac = rest.substr(rest.size() - 32);
        auto expected = LOICollection::utils::Hmac::sha256(this->mRecvMac, body.substr(0, body.size() - 32));
        if (!LOICollection::utils::Hmac::constantTimeEquals(mac, expected))
            return ll::makeStringError("secure frame authentication failed");

        auto nonce = detail::nonceForSeq(seq);
        auto plain = LOICollection::utils::ChaCha20::crypt(this->mRecvEnc, nonce, 0, cipher);
        this->mRecvSeq = seq;

        FrameData frame;
        frame.type = static_cast<MessageType>(rawType);
        frame.payload = std::move(plain);
        return frame;
    }
}
