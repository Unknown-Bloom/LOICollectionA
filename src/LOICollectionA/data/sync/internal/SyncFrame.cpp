#include <algorithm>
#include <chrono>
#include <string>
#include <utility>

#include "LOICollectionA/data/sync/internal/SyncFrame.h"

#include "LOICollectionA/data/sync/SyncCrypto.h"

namespace LOICollection::data::sync::service_detail {
    std::string arrayBytes(std::uint8_t const* data, std::size_t size) {
        return std::string(reinterpret_cast<char const*>(data), size);
    }

    std::string socketRemoteAddress(asio::ip::tcp::socket const& socket) {
        asio::error_code ec;
        auto endpoint = socket.remote_endpoint(ec);
        if (ec)
            return {};
        return endpoint.address().to_string();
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
        return SyncCrypto::randomNonce();
    }

    bool sameHandshakePeer(HandshakePeer const& a, HandshakePeer const& b) {
        return a.nodeId == b.nodeId && a.timestampMs == b.timestampMs
            && SyncCrypto::constantTimeEquals(arrayBytes(a.nonce.data(), 32), arrayBytes(b.nonce.data(), 32))
            && SyncCrypto::constantTimeEquals(arrayBytes(a.identityKey.data(), 32), arrayBytes(b.identityKey.data(), 32))
            && SyncCrypto::constantTimeEquals(arrayBytes(a.ephemeralKey.data(), 32), arrayBytes(b.ephemeralKey.data(), 32));
    }

    std::size_t approximateRowBytes(RowChange const& row) {
        std::size_t bytes = row.table.size() + row.key.size() + 32;
        for (auto const& cell : row.cells)
            bytes += cell.textValue.size() + 24;
        return bytes;
    }

    Connection::Connection(std::shared_ptr<asio::io_context> context)
        : strand(asio::make_strand(*context)), socket(*context) {}

    Connection::Connection(std::shared_ptr<asio::io_context> context, asio::ip::tcp::socket socket)
        : strand(asio::make_strand(*context)), socket(std::move(socket)) {}

    bool Connection::openFrom(std::string_view body, FrameData& out) {
        std::lock_guard lock(this->recvMutex);
        auto frame = this->session.open(body);
        if (!frame.has_value())
            return false;
        out = std::move(*frame);
        return true;
    }

    Connection::QueueResult Connection::enqueueFrame(
        MessageType type, std::string_view payload, FramePriority priority, bool& startWrite
    ) {
        constexpr std::size_t kControlReserve = 256u << 10;
        constexpr std::size_t kFrameOverhead = 64;
        std::lock_guard lock(this->queueMutex);
        startWrite = false;
        if (this->queueClosed || !this->alive.load())
            return QueueResult::Failed;
        auto total = this->controlBytes + this->dataBytes + this->snapshotBytes;
        auto size = payload.size() + kFrameOverhead;
        if (priority == FramePriority::Control) {
            if (this->controlBytes + size > kControlReserve)
                return QueueResult::Full;
        } else if (total + size > this->queueLimit) {
            return QueueResult::Full;
        }
        QueuedFrame frame{ type, std::string(payload) };
        if (priority == FramePriority::Control) {
            this->controlQueue.push_back(std::move(frame));
            this->controlBytes += size;
        } else if (priority == FramePriority::Data) {
            this->dataQueue.push_back(std::move(frame));
            this->dataBytes += size;
        } else {
            this->snapshotQueue.push_back(std::move(frame));
            this->snapshotBytes += size;
        }
        if (!this->writing) {
            this->writing = true;
            startWrite = true;
        }
        return QueueResult::Ok;
    }

    bool Connection::dequeueSealed(std::string& out) {
        constexpr std::size_t kFrameOverhead = 64;
        QueuedFrame frame;
        {
            std::lock_guard lock(this->queueMutex);
            if (!this->controlQueue.empty()) {
                frame = std::move(this->controlQueue.front());
                this->controlQueue.pop_front();
                this->controlBytes = this->controlBytes >= frame.payload.size() + kFrameOverhead
                    ? this->controlBytes - (frame.payload.size() + kFrameOverhead) : 0;
            } else if (!this->dataQueue.empty()) {
                frame = std::move(this->dataQueue.front());
                this->dataQueue.pop_front();
                this->dataBytes = this->dataBytes >= frame.payload.size() + kFrameOverhead
                    ? this->dataBytes - (frame.payload.size() + kFrameOverhead) : 0;
            } else if (!this->snapshotQueue.empty()) {
                frame = std::move(this->snapshotQueue.front());
                this->snapshotQueue.pop_front();
                this->snapshotBytes = this->snapshotBytes >= frame.payload.size() + kFrameOverhead
                    ? this->snapshotBytes - (frame.payload.size() + kFrameOverhead) : 0;
            } else {
                this->writing = false;
                return false;
            }
        }
        std::string sealed;
        {
            std::lock_guard lock(this->sendMutex);
            auto result = this->session.seal(frame.type, frame.payload);
            if (!result.has_value()) {
                std::lock_guard queueLock(this->queueMutex);
                this->writing = false;
                return false;
            }
            sealed = std::move(*result);
        }
        out.clear();
        out.reserve(sealed.size() + 4);
        putU32(out, static_cast<std::uint32_t>(sealed.size()));
        out.append(sealed);
        return true;
    }

    void Connection::markWriteDone() {
        std::lock_guard lock(this->queueMutex);
        this->writing = false;
    }

    std::size_t Connection::queuedBytes() const noexcept {
        return this->controlBytes + this->dataBytes + this->snapshotBytes;
    }

    bool Connection::close() {
        bool expected = true;
        if (!this->alive.compare_exchange_strong(expected, false))
            return false;
        {
            std::lock_guard lock(this->queueMutex);
            this->queueClosed = true;
            this->controlQueue.clear();
            this->dataQueue.clear();
            this->snapshotQueue.clear();
            this->controlBytes = 0;
            this->dataBytes = 0;
            this->snapshotBytes = 0;
            this->writing = false;
        }
        auto self = this->shared_from_this();
        asio::post(this->strand, [self]() -> void {
            asio::error_code ec;
            if (self->readTimer)
                self->readTimer->cancel(ec);
            if (self->writeTimer)
                self->writeTimer->cancel(ec);
            self->socket.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
            self->socket.close(ec);
        });
        return true;
    }
}
