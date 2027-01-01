#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "LOICollectionA/data/sync/internal/SyncTransport.h"
#include "SandboxScheduler.h"

namespace loic::test {
    class SandboxRandom;
    class SandboxExecutorState;
    struct SandboxNodeContext;
    class SandboxSocket;

    class SandboxNetwork {
    public:
        SandboxNetwork(SandboxScheduler& scheduler, SandboxRandom& random);
        ~SandboxNetwork();

        SandboxNetwork(SandboxNetwork const&) = delete;
        SandboxNetwork& operator=(SandboxNetwork const&) = delete;

        void setLatency(std::int64_t latencyMs);
        [[nodiscard]] std::int64_t latencyMs() const noexcept;
        void setDropRate(double rate);
        void setDuplicateRate(double rate);
        void setReorderRate(double rate);
        void setDialFailureDelayMs(std::int64_t delayMs);
        void setMaxWriteChunk(std::size_t bytes);
        void setMaxBufferedBytes(std::size_t bytes);
        void corruptOnce(
            NodeId from, NodeId to, std::int64_t offset,
            std::uint8_t mask = 0x01, std::size_t skip = 0
        );
        void delayNextWrite(
            NodeId from, NodeId to, std::int64_t delayMs, std::size_t skip = 0
        );
        void captureFrameOnce(
            NodeId from, NodeId to, std::function<void(std::string)> onCaptured
        );
        void injectFrame(
            NodeId from, NodeId to, std::string bytes, std::int64_t delayMs = 0
        );
        void truncateNextWrite(NodeId from, NodeId to, std::size_t bytes);
        void swapIdentity(NodeId first, NodeId second);
        void setIdentitySwapHandler(std::function<void(NodeId, NodeId)> handler);
        void partition(std::vector<NodeId> const& a, std::vector<NodeId> const& b);
        void partition(std::initializer_list<NodeId> a, std::initializer_list<NodeId> b);
        void heal();
        void blackhole(NodeId node, bool enabled = true);
        void halfOpen(NodeId node, bool enabled = true);
        void resetLink(NodeId a, NodeId b);
        void resetAllLinks();
        [[nodiscard]] std::size_t connectionCount() const;

    private:
        friend class SandboxTransport;
        friend class SandboxSocket;

        struct Listener;
        struct ConnectionPair;

        struct WriteFault {
            enum class Kind {
                Corrupt,
                Delay,
                Capture
            };

            Kind kind = Kind::Corrupt;
            std::int64_t offset = 0;
            std::uint8_t mask = 0x01;
            std::int64_t delayMs = 0;
            std::size_t skip = 0;
            std::function<void(std::string)> onCaptured;
            std::string captured;
            std::int64_t frameLength = -1;
        };

        using AcceptHandler = LOICollection::data::sync::service_detail::ISyncTransport::AcceptHandler;
        using DialHandler = LOICollection::data::sync::service_detail::ISyncTransport::DialHandler;

        std::uint64_t registerListener(
            std::string const& address, std::uint16_t port, NodeId nodeId,
            AcceptHandler onAccept, std::shared_ptr<SandboxExecutorState> state
        );
        void unregisterListener(std::uint64_t id);
        void dialNode(
            NodeId from, std::shared_ptr<SandboxExecutorState> fromState,
            std::string const& address, std::uint16_t port, DialHandler onDone
        );

        bool deliveryBlocked(NodeId from, NodeId to) const;
        void routeData(
            NodeId from, NodeId to, char const* data, std::size_t size,
            std::int64_t extraDelayMs,
            std::function<void(std::vector<char>&&, std::int64_t)> const& enqueue
        );
        void applyPendingInjections(std::shared_ptr<ConnectionPair> const& pair);
        double uniform();
        void record(NodeId nodeId, std::string_view type, std::string_view key);

        SandboxScheduler& mScheduler;
        SandboxRandom& mRandom;
        std::int64_t mLatencyMs = 0;
        std::int64_t mDialFailureDelayMs = 0;
        std::size_t mMaxWriteChunk = 0;
        std::size_t mMaxBufferedBytes = 0;
        double mDropRate = 0.0;
        double mDuplicateRate = 0.0;
        double mReorderRate = 0.0;
        std::vector<std::pair<std::vector<NodeId>, std::vector<NodeId>>> mPartitions;
        std::unordered_set<NodeId> mBlackholed;
        std::unordered_set<NodeId> mHalfOpen;
        std::unordered_map<std::string, std::deque<WriteFault>> mWriteFaults;
        std::unordered_map<std::string, std::size_t> mTruncateBudget;
        std::unordered_map<std::string, std::vector<std::pair<std::vector<char>, std::int64_t>>>
            mPendingInjections;
        std::function<void(NodeId, NodeId)> mIdentitySwapHandler;
        std::unordered_map<std::string, std::shared_ptr<Listener>> mListeners;
        std::vector<std::shared_ptr<ConnectionPair>> mConnections;
        std::uint64_t mNextListenerId = 1;
    };

    class SandboxTransport final
        : public LOICollection::data::sync::service_detail::ISyncTransport {
    public:
        explicit SandboxTransport(std::shared_ptr<SandboxNodeContext> context);

        ll::Expected<void> start(
            std::string const& address, std::uint16_t port, AcceptHandler onAccept
        ) override;
        void dial(std::string const& address, std::uint16_t port, DialHandler onDone) override;
        void stop() override;

    private:
        SandboxScheduler* mScheduler = nullptr;
        SandboxNetwork* mNetwork = nullptr;
        NodeId mNodeId = 0;
        std::shared_ptr<SandboxExecutorState> mState;
        std::string mAddress;
        std::uint16_t mPort = 0;
        std::uint64_t mListenerId = 0;
        bool mStarted = false;
    };

    class SandboxTransportFactory final
        : public LOICollection::data::sync::service_detail::ISyncTransportFactory {
    public:
        explicit SandboxTransportFactory(std::shared_ptr<SandboxNodeContext> context);

        std::shared_ptr<LOICollection::data::sync::service_detail::ISyncTransport> create() override;

    private:
        std::shared_ptr<SandboxNodeContext> mContext;
    };
}
