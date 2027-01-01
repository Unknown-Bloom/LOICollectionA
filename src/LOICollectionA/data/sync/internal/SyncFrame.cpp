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
        : io(std::move(context)), socket(*this->io) {}

    void Connection::close() {
        bool expected = true;
        if (this->alive.compare_exchange_strong(expected, false)) {
            asio::error_code ec;
            this->socket.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
            this->socket.close(ec);
        }
        {
            std::lock_guard lock(this->queueMutex);
            this->queueClosed = true;
            this->queue.clear();
            this->queuedBytes = 0;
        }
        this->queueCv.notify_all();
    }

    bool Connection::queueFrame(std::string body) {
        std::unique_lock lock(this->queueMutex);
        bool ready = this->queueCv.wait_for(lock, std::chrono::seconds(10), [&]() -> bool {
            return this->queueClosed || !this->alive
                || this->queuedBytes + body.size() <= kMaxQueueBytes;
        });
        if (!ready || this->queueClosed || !this->alive) {
            lock.unlock();
            this->close();
            return false;
        }
        this->queuedBytes += body.size();
        this->queue.push_back(std::move(body));
        lock.unlock();
        this->queueCv.notify_one();
        return true;
    }

    bool Connection::sendSecure(MessageType type, std::string_view payload) {
        std::lock_guard lock(this->sendMutex);
        auto sealed = this->session.seal(type, payload);
        if (!sealed.has_value())
            return false;
        return this->queueFrame(std::move(*sealed));
    }

    void Connection::joinThreads() {
        if (this->readerThread.joinable() && this->readerThread.get_id() != std::this_thread::get_id())
            this->readerThread.join();
        if (this->writerThread.joinable() && this->writerThread.get_id() != std::this_thread::get_id())
            this->writerThread.join();
    }
}
