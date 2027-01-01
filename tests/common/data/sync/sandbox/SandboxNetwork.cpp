#include <algorithm>
#include <cstring>
#include <deque>
#include <string>
#include <utility>

#include "SandboxExecutor.h"
#include "SandboxNetwork.h"
#include "SandboxRandom.h"
#include "SandboxScheduler.h"

namespace loic::test {
    namespace {
        struct SandboxChunk {
            std::vector<char> bytes;
            std::size_t offset = 0;
            std::int64_t readyAtMs = 0;
        };

        std::string endpointKey(std::string const& address, std::uint16_t port) {
            return address + ":" + std::to_string(port);
        }

        std::string directionKey(NodeId from, NodeId to) {
            return std::to_string(from) + "->" + std::to_string(to);
        }

        std::string nodeIp(NodeId nodeId) {
            if (nodeId == 0)
                return "127.0.0.1";
            if (nodeId <= 254)
                return "127.0.0." + std::to_string(nodeId);
            return "127.0." + std::to_string(((nodeId - 1) / 254) % 250 + 1) + "."
                + std::to_string((nodeId - 1) % 254 + 1);
        }

        bool containsNode(std::vector<NodeId> const& nodes, NodeId node) {
            return std::find(nodes.begin(), nodes.end(), node) != nodes.end();
        }

        void deliverTask(
            SandboxScheduler& scheduler, NodeId nodeId,
            std::shared_ptr<SandboxExecutorState> const& state, std::function<void()> fn
        ) {
            if (!state || state->stopped.load())
                return;
            scheduler.spawn(nodeId, [state, fn = std::move(fn)]() mutable -> void {
                if (state->stopped.load())
                    return;
                if (fn)
                    fn();
            });
        }
    }

    struct SandboxNetwork::Listener {
        std::uint64_t id = 0;
        NodeId nodeId = 0;
        std::string address;
        std::uint16_t port = 0;
        AcceptHandler onAccept;
        std::shared_ptr<SandboxExecutorState> state;
        bool active = true;
    };

    struct SandboxNetwork::ConnectionPair {
        std::shared_ptr<SandboxSocket> a;
        std::shared_ptr<SandboxSocket> b;
        NodeId nodeA = 0;
        NodeId nodeB = 0;
    };

    class SandboxSocket final
        : public LOICollection::data::sync::service_detail::ISyncSocket {
    public:
        SandboxSocket(
            SandboxNetwork* network, SandboxScheduler* scheduler,
            NodeId localNode, NodeId peerNode, std::string remoteAddress
        )
            : mNetwork(network), mScheduler(scheduler),
              mLocalNode(localNode), mPeerNode(peerNode),
              mRemoteAddress(std::move(remoteAddress)) {}

        void setPeer(std::shared_ptr<SandboxSocket> peer) {
            this->mPeer = peer;
        }

        std::int64_t readSome(char* data, std::size_t size) override {
            this->mScheduler->requireTask("SandboxSocket::readSome");
            if (this->mLocalClosed)
                return -1;
            if (!data || size == 0)
                return 0;
            auto now = this->mScheduler->nowMs();
            for (;;) {
                if (this->mInbox.empty())
                    return this->mRemoteClosed ? -1 : 0;
                auto& chunk = this->mInbox.front();
                if (chunk.readyAtMs > now)
                    return 0;
                auto available = chunk.bytes.size() - chunk.offset;
                if (available == 0) {
                    this->mInbox.pop_front();
                    continue;
                }
                auto take = std::min(size, available);
                std::memcpy(data, chunk.bytes.data() + chunk.offset, take);
                chunk.offset += take;
                this->mQueuedBytes = this->mQueuedBytes >= take ? this->mQueuedBytes - take : 0;
                if (chunk.offset == chunk.bytes.size())
                    this->mInbox.pop_front();
                return static_cast<std::int64_t>(take);
            }
        }

        std::int64_t writeSome(char const* data, std::size_t size) override {
            this->mScheduler->requireTask("SandboxSocket::writeSome");
            if (this->mLocalClosed || this->mRemoteClosed)
                return -1;
            if (!data || size == 0)
                return 0;
            auto peer = this->mPeer.lock();
            if (!peer)
                return -1;
            auto& network = *this->mNetwork;
            std::size_t accept = size;
            if (network.mMaxWriteChunk > 0)
                accept = std::min(accept, network.mMaxWriteChunk);
            if (network.mMaxBufferedBytes > 0) {
                if (peer->mQueuedBytes >= network.mMaxBufferedBytes)
                    return 0;
                accept = std::min(accept, network.mMaxBufferedBytes - peer->mQueuedBytes);
            }
            if (accept == 0)
                return 0;
            auto key = directionKey(this->mLocalNode, this->mPeerNode);
            bool closeAfter = false;
            auto truncate = network.mTruncateBudget.find(key);
            if (truncate != network.mTruncateBudget.end()) {
                if (truncate->second == 0) {
                    network.mTruncateBudget.erase(truncate);
                    this->closeInternal();
                    return -1;
                }
                accept = std::min(accept, truncate->second);
                truncate->second -= accept;
                if (truncate->second == 0) {
                    network.mTruncateBudget.erase(truncate);
                    closeAfter = true;
                }
            }
            std::vector<char> payload(data, data + accept);
            std::int64_t extraDelay = 0;
            auto faults = network.mWriteFaults.find(key);
            if (faults != network.mWriteFaults.end()) {
                auto& queue = faults->second;
                for (auto it = queue.begin(); it != queue.end();) {
                    if (it->skip > 0) {
                        --it->skip;
                        ++it;
                        continue;
                    }
                    if (it->kind == SandboxNetwork::WriteFault::Kind::Capture) {
                        it->captured.append(payload.data(), payload.size());
                        if (it->frameLength < 0 && it->captured.size() >= 4) {
                            auto const* header = reinterpret_cast<std::uint8_t const*>(it->captured.data());
                            it->frameLength = static_cast<std::int64_t>(
                                static_cast<std::uint32_t>(header[0])
                                | (static_cast<std::uint32_t>(header[1]) << 8)
                                | (static_cast<std::uint32_t>(header[2]) << 16)
                                | (static_cast<std::uint32_t>(header[3]) << 24)
                            );
                        }
                        if (it->frameLength >= 0
                            && it->captured.size() >= 4 + static_cast<std::size_t>(it->frameLength)) {
                            auto frame = it->captured.substr(0, 4 + static_cast<std::size_t>(it->frameLength));
                            auto callback = std::move(it->onCaptured);
                            it = queue.erase(it);
                            network.record(this->mLocalNode, "net.capture", key);
                            if (callback)
                                callback(std::move(frame));
                            continue;
                        }
                        ++it;
                        continue;
                    }
                    if (it->kind == SandboxNetwork::WriteFault::Kind::Delay) {
                        extraDelay += it->delayMs;
                        it = queue.erase(it);
                        network.record(this->mLocalNode, "net.delay", key);
                        continue;
                    }
                    if (it->kind == SandboxNetwork::WriteFault::Kind::Corrupt) {
                        if (!payload.empty()) {
                            auto index = it->offset >= 0
                                ? it->offset
                                : static_cast<std::int64_t>(payload.size()) + it->offset;
                            if (index >= 0 && static_cast<std::size_t>(index) < payload.size())
                                payload[static_cast<std::size_t>(index)] ^= it->mask;
                        }
                        it = queue.erase(it);
                        network.record(this->mLocalNode, "net.corrupt", key);
                        continue;
                    }
                    ++it;
                }
                if (queue.empty())
                    network.mWriteFaults.erase(faults);
            }
            network.routeData(
                this->mLocalNode, this->mPeerNode, payload.data(), payload.size(), extraDelay,
                [peer](std::vector<char>&& bytes, std::int64_t readyAt) -> void {
                    peer->mQueuedBytes += bytes.size();
                    peer->mInbox.push_back(SandboxChunk{ std::move(bytes), 0, readyAt });
                }
            );
            if (closeAfter)
                this->closeInternal();
            return static_cast<std::int64_t>(accept);
        }

        void close() override {
            this->mScheduler->requireTask("SandboxSocket::close");
            this->closeInternal();
        }

        bool isOpen() const override {
            this->mScheduler->requireTask("SandboxSocket::isOpen");
            return !this->mLocalClosed;
        }

        std::string remoteAddress() const override {
            this->mScheduler->requireTask("SandboxSocket::remoteAddress");
            return this->mRemoteAddress;
        }

        void forceClose() {
            this->closeInternal();
        }

        void injectBytes(std::vector<char>&& bytes, std::int64_t readyAt) {
            if (this->mLocalClosed || bytes.empty())
                return;
            this->mQueuedBytes += bytes.size();
            this->mInbox.push_back(SandboxChunk{ std::move(bytes), 0, readyAt });
        }

        NodeId localNode() const noexcept {
            return this->mLocalNode;
        }

        NodeId peerNode() const noexcept {
            return this->mPeerNode;
        }

    private:
        friend class SandboxNetwork;

        void closeInternal() {
            if (this->mLocalClosed)
                return;
            this->mLocalClosed = true;
            this->mInbox.clear();
            this->mQueuedBytes = 0;
            if (auto peer = this->mPeer.lock())
                peer->mRemoteClosed = true;
        }

        SandboxNetwork* mNetwork = nullptr;
        SandboxScheduler* mScheduler = nullptr;
        NodeId mLocalNode = 0;
        NodeId mPeerNode = 0;
        std::string mRemoteAddress;
        std::weak_ptr<SandboxSocket> mPeer;
        std::deque<SandboxChunk> mInbox;
        std::size_t mQueuedBytes = 0;
        bool mLocalClosed = false;
        bool mRemoteClosed = false;
    };

    SandboxNetwork::SandboxNetwork(SandboxScheduler& scheduler, SandboxRandom& random)
        : mScheduler(scheduler), mRandom(random) {}

    SandboxNetwork::~SandboxNetwork() {
        for (auto& pair : this->mConnections) {
            if (pair && pair->a)
                pair->a->forceClose();
            if (pair && pair->b)
                pair->b->forceClose();
        }
        this->mConnections.clear();
        this->mListeners.clear();
    }

    void SandboxNetwork::setLatency(std::int64_t latencyMs) {
        this->mLatencyMs = std::max<std::int64_t>(0, latencyMs);
    }

    std::int64_t SandboxNetwork::latencyMs() const noexcept {
        return this->mLatencyMs;
    }

    void SandboxNetwork::setDropRate(double rate) {
        this->mDropRate = std::clamp(rate, 0.0, 1.0);
    }

    void SandboxNetwork::setDuplicateRate(double rate) {
        this->mDuplicateRate = std::clamp(rate, 0.0, 1.0);
    }

    void SandboxNetwork::setReorderRate(double rate) {
        this->mReorderRate = std::clamp(rate, 0.0, 1.0);
    }

    void SandboxNetwork::setDialFailureDelayMs(std::int64_t delayMs) {
        this->mDialFailureDelayMs = std::max<std::int64_t>(0, delayMs);
    }

    void SandboxNetwork::setMaxWriteChunk(std::size_t bytes) {
        this->mMaxWriteChunk = bytes;
    }

    void SandboxNetwork::setMaxBufferedBytes(std::size_t bytes) {
        this->mMaxBufferedBytes = bytes;
    }

    void SandboxNetwork::corruptOnce(
        NodeId from, NodeId to, std::int64_t offset,
        std::uint8_t mask, std::size_t skip
    ) {
        WriteFault fault;
        fault.kind = WriteFault::Kind::Corrupt;
        fault.offset = offset;
        fault.mask = mask;
        fault.skip = skip;
        this->mWriteFaults[directionKey(from, to)].push_back(std::move(fault));
    }

    void SandboxNetwork::delayNextWrite(
        NodeId from, NodeId to, std::int64_t delayMs, std::size_t skip
    ) {
        WriteFault fault;
        fault.kind = WriteFault::Kind::Delay;
        fault.delayMs = std::max<std::int64_t>(0, delayMs);
        fault.skip = skip;
        this->mWriteFaults[directionKey(from, to)].push_back(std::move(fault));
    }

    void SandboxNetwork::captureFrameOnce(
        NodeId from, NodeId to, std::function<void(std::string)> onCaptured
    ) {
        WriteFault fault;
        fault.kind = WriteFault::Kind::Capture;
        fault.onCaptured = std::move(onCaptured);
        this->mWriteFaults[directionKey(from, to)].push_back(std::move(fault));
    }

    void SandboxNetwork::injectFrame(
        NodeId from, NodeId to, std::string bytes, std::int64_t delayMs
    ) {
        if (bytes.empty())
            return;
        std::shared_ptr<SandboxSocket> receiver;
        for (auto it = this->mConnections.rbegin(); it != this->mConnections.rend(); ++it) {
            auto const& pair = *it;
            if (!pair)
                continue;
            if (pair->nodeA == from && pair->nodeB == to) {
                receiver = pair->b;
                break;
            }
            if (pair->nodeB == from && pair->nodeA == to) {
                receiver = pair->a;
                break;
            }
        }
        auto key = directionKey(from, to);
        if (receiver) {
            receiver->injectBytes(
                std::vector<char>(bytes.begin(), bytes.end()),
                this->mScheduler.nowMs() + std::max<std::int64_t>(0, delayMs)
            );
            this->record(from, "net.inject", key);
            return;
        }
        this->mPendingInjections[key].emplace_back(
            std::vector<char>(bytes.begin(), bytes.end()), std::max<std::int64_t>(0, delayMs)
        );
    }

    void SandboxNetwork::truncateNextWrite(NodeId from, NodeId to, std::size_t bytes) {
        this->mTruncateBudget[directionKey(from, to)] = bytes;
    }

    void SandboxNetwork::swapIdentity(NodeId first, NodeId second) {
        if (this->mIdentitySwapHandler)
            this->mIdentitySwapHandler(first, second);
        this->record(first, "net.swap_identity", std::to_string(second));
    }

    void SandboxNetwork::setIdentitySwapHandler(std::function<void(NodeId, NodeId)> handler) {
        this->mIdentitySwapHandler = std::move(handler);
    }

    void SandboxNetwork::partition(std::vector<NodeId> const& a, std::vector<NodeId> const& b) {
        this->mPartitions.emplace_back(a, b);
    }

    void SandboxNetwork::partition(std::initializer_list<NodeId> a, std::initializer_list<NodeId> b) {
        this->partition(std::vector<NodeId>(a), std::vector<NodeId>(b));
    }

    void SandboxNetwork::heal() {
        this->mPartitions.clear();
    }

    void SandboxNetwork::blackhole(NodeId node, bool enabled) {
        if (enabled)
            this->mBlackholed.insert(node);
        else
            this->mBlackholed.erase(node);
    }

    void SandboxNetwork::halfOpen(NodeId node, bool enabled) {
        if (enabled)
            this->mHalfOpen.insert(node);
        else
            this->mHalfOpen.erase(node);
    }

    void SandboxNetwork::resetLink(NodeId a, NodeId b) {
        for (auto it = this->mConnections.begin(); it != this->mConnections.end();) {
            auto& pair = *it;
            bool matches = pair
                && ((pair->nodeA == a && pair->nodeB == b) || (pair->nodeA == b && pair->nodeB == a));
            if (!matches) {
                ++it;
                continue;
            }
            if (pair->a)
                pair->a->forceClose();
            if (pair->b)
                pair->b->forceClose();
            it = this->mConnections.erase(it);
        }
        this->record(a, "net.reset", std::to_string(b));
    }

    void SandboxNetwork::resetAllLinks() {
        for (auto& pair : this->mConnections) {
            if (pair && pair->a)
                pair->a->forceClose();
            if (pair && pair->b)
                pair->b->forceClose();
        }
        this->mConnections.clear();
        this->record(0, "net.reset_all", "");
    }

    std::size_t SandboxNetwork::connectionCount() const {
        return this->mConnections.size();
    }

    std::uint64_t SandboxNetwork::registerListener(
        std::string const& address, std::uint16_t port, NodeId nodeId,
        AcceptHandler onAccept, std::shared_ptr<SandboxExecutorState> state
    ) {
        auto key = endpointKey(address, port);
        if (address.empty() || port == 0 || this->mListeners.contains(key))
            return 0;
        auto listener = std::make_shared<Listener>();
        listener->id = this->mNextListenerId++;
        listener->nodeId = nodeId;
        listener->address = address;
        listener->port = port;
        listener->onAccept = std::move(onAccept);
        listener->state = std::move(state);
        this->mListeners.emplace(std::move(key), listener);
        return listener->id;
    }

    void SandboxNetwork::unregisterListener(std::uint64_t id) {
        for (auto it = this->mListeners.begin(); it != this->mListeners.end(); ++it) {
            if (it->second && it->second->id == id) {
                it->second->active = false;
                this->mListeners.erase(it);
                return;
            }
        }
    }

    void SandboxNetwork::dialNode(
        NodeId from, std::shared_ptr<SandboxExecutorState> fromState,
        std::string const& address, std::uint16_t port, DialHandler onDone
    ) {
        auto key = endpointKey(address, port);
        auto found = this->mListeners.find(key);
        auto now = this->mScheduler.nowMs();
        if (found == this->mListeners.end() || !found->second || !found->second->active
            || !found->second->state || found->second->state->stopped.load()) {
            this->record(from, "net.dial_fail", address);
            auto when = now + this->mDialFailureDelayMs;
            this->mScheduler.scheduleEvent(when, [this, from, fromState, onDone = std::move(onDone)]() mutable -> void {
                deliverTask(
                    this->mScheduler, from, fromState,
                    [onDone = std::move(onDone)]() mutable -> void {
                        if (onDone)
                            onDone({}, "connection refused");
                    }
                );
            });
            return;
        }
        auto listener = found->second;
        auto pair = std::make_shared<ConnectionPair>();
        auto dialer = std::make_shared<SandboxSocket>(
            this, &this->mScheduler, from, listener->nodeId, nodeIp(listener->nodeId)
        );
        auto accepted = std::make_shared<SandboxSocket>(
            this, &this->mScheduler, listener->nodeId, from, nodeIp(from)
        );
        dialer->setPeer(accepted);
        accepted->setPeer(dialer);
        pair->a = dialer;
        pair->b = accepted;
        pair->nodeA = from;
        pair->nodeB = listener->nodeId;
        this->mConnections.push_back(pair);
        this->applyPendingInjections(pair);
        this->record(from, "net.dial", std::to_string(listener->nodeId));
        auto deliverAt = now + this->mLatencyMs;
        this->mScheduler.scheduleEvent(
            deliverAt,
            [this, pair, from, fromState, listener, dialer, accepted, onDone = std::move(onDone)]() mutable -> void {
                if (!listener->active || !listener->state || listener->state->stopped.load()) {
                    pair->a->forceClose();
                    pair->b->forceClose();
                    deliverTask(
                        this->mScheduler, from, fromState,
                        [onDone = std::move(onDone)]() mutable -> void {
                            if (onDone)
                                onDone({}, "connection refused");
                        }
                    );
                    return;
                }
                deliverTask(
                    this->mScheduler, from, fromState,
                    [dialer, onDone = std::move(onDone)]() mutable -> void {
                        if (onDone)
                            onDone(dialer, std::string{});
                    }
                );
                auto listenerCopy = listener;
                deliverTask(
                    this->mScheduler, listener->nodeId, listener->state,
                    [listenerCopy, accepted]() -> void {
                        if (!listenerCopy->active) {
                            accepted->forceClose();
                            return;
                        }
                        if (listenerCopy->onAccept)
                            listenerCopy->onAccept(accepted, accepted->remoteAddress());
                    }
                );
            }
        );
    }

    bool SandboxNetwork::deliveryBlocked(NodeId from, NodeId to) const {
        if (this->mBlackholed.contains(from) || this->mBlackholed.contains(to))
            return true;
        if (this->mHalfOpen.contains(from) || this->mHalfOpen.contains(to))
            return true;
        for (auto const& [a, b] : this->mPartitions) {
            if ((containsNode(a, from) && containsNode(b, to))
                || (containsNode(b, from) && containsNode(a, to)))
                return true;
        }
        return false;
    }

    double SandboxNetwork::uniform() {
        auto value = this->mRandom.nextU64() >> 11;
        return static_cast<double>(value) * (1.0 / 9007199254740992.0);
    }

    void SandboxNetwork::record(NodeId nodeId, std::string_view type, std::string_view key) {
        this->mScheduler.recordEvent(nodeId, type, key);
    }

    void SandboxNetwork::applyPendingInjections(std::shared_ptr<ConnectionPair> const& pair) {
        if (!pair || !pair->a || !pair->b)
            return;
        auto flush = [&](NodeId from, NodeId to, std::shared_ptr<SandboxSocket> const& receiver) {
            auto found = this->mPendingInjections.find(directionKey(from, to));
            if (found == this->mPendingInjections.end())
                return;
            auto now = this->mScheduler.nowMs();
            for (auto& entry : found->second) {
                receiver->injectBytes(std::vector<char>(entry.first), now + entry.second);
                this->record(from, "net.inject", directionKey(from, to));
            }
            this->mPendingInjections.erase(found);
        };
        flush(pair->nodeA, pair->nodeB, pair->b);
        flush(pair->nodeB, pair->nodeA, pair->a);
    }

    void SandboxNetwork::routeData(
        NodeId from, NodeId to, char const* data, std::size_t size,
        std::int64_t extraDelayMs,
        std::function<void(std::vector<char>&&, std::int64_t)> const& enqueue
    ) {
        if (!data || size == 0)
            return;
        auto now = this->mScheduler.nowMs();
        auto key = std::to_string(from) + "->" + std::to_string(to) + ":" + std::to_string(size);
        if (this->deliveryBlocked(from, to)) {
            this->record(from, "net.drop", key);
            return;
        }
        if (this->mDropRate > 0.0 && this->uniform() < this->mDropRate) {
            this->record(from, "net.drop", key);
            return;
        }
        std::size_t copies = 1;
        if (this->mDuplicateRate > 0.0 && this->uniform() < this->mDuplicateRate) {
            copies = 2;
            this->record(from, "net.duplicate", key);
        }
        this->record(from, "net.send", key);
        for (std::size_t copyIndex = 0; copyIndex < copies; ++copyIndex) {
            auto readyAt = now + this->mLatencyMs + extraDelayMs;
            if (this->mReorderRate > 0.0 && this->uniform() < this->mReorderRate) {
                readyAt += 1 + static_cast<std::int64_t>(this->mRandom.nextU64() % 50);
                this->record(from, "net.reorder", key);
            }
            std::vector<char> bytes(data, data + size);
            enqueue(std::move(bytes), readyAt);
        }
    }

    SandboxTransport::SandboxTransport(std::shared_ptr<SandboxNodeContext> context) {
        if (!context)
            return;
        this->mScheduler = context->scheduler;
        this->mNetwork = context->network;
        this->mNodeId = context->nodeId;
        this->mState = context->state;
    }

    ll::Expected<void> SandboxTransport::start(
        std::string const& address, std::uint16_t port, AcceptHandler onAccept
    ) {
        if (this->mStarted)
            return {};
        if (!this->mNetwork || !this->mScheduler || !this->mState)
            return ll::makeStringError("sandbox transport is not initialized");
        auto id = this->mNetwork->registerListener(
            address, port, this->mNodeId, std::move(onAccept), this->mState
        );
        if (id == 0)
            return ll::makeStringError("sandbox listen failed: endpoint is occupied or invalid");
        this->mListenerId = id;
        this->mAddress = address;
        this->mPort = port;
        this->mStarted = true;
        return {};
    }

    void SandboxTransport::dial(std::string const& address, std::uint16_t port, DialHandler onDone) {
        if (!this->mNetwork) {
            if (onDone)
                onDone({}, "sandbox transport is not initialized");
            return;
        }
        this->mNetwork->dialNode(this->mNodeId, this->mState, address, port, std::move(onDone));
    }

    void SandboxTransport::stop() {
        if (!this->mStarted)
            return;
        this->mStarted = false;
        if (this->mNetwork)
            this->mNetwork->unregisterListener(this->mListenerId);
        this->mListenerId = 0;
    }

    SandboxTransportFactory::SandboxTransportFactory(std::shared_ptr<SandboxNodeContext> context)
        : mContext(std::move(context)) {}

    std::shared_ptr<LOICollection::data::sync::service_detail::ISyncTransport>
    SandboxTransportFactory::create() {
        return std::make_shared<SandboxTransport>(this->mContext);
    }
}
