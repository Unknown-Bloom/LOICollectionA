#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include <asio.hpp>
#include <asio/thread_pool.hpp>
#include <ll/api/Expected.h>

#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sync/SyncConfig.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncTypes.h"
#include "LOICollectionA/data/sync/internal/SyncTopology.h"

namespace LOICollection::data::sync {
    class SyncRuntime;
    class ISyncClock;
    class ISyncRandom;
    class ISyncSource;
    struct DatasetState;
}

namespace LOICollection::data::sync::service_detail {
    constexpr std::size_t kMaxQueueBytes = 8u << 20;
    constexpr std::size_t kSnapshotRowsPerChunk = 256;
    constexpr std::size_t kSnapshotPageSize = 256;
    constexpr std::size_t kSnapshotChunkBytes = 180u << 10;
    constexpr std::size_t kChangeBatchRows = 64;
    constexpr std::size_t kMaxPendingPerOrigin = 512;
    constexpr std::size_t kHandshakeMaxFrameBytes = 64u << 10;
    constexpr int kHandshakeStallMs = 800;
    constexpr int kFrameStallMs = 1500;
    constexpr int kWriteStallMs = 5000;
    constexpr int kIdleTimeoutMs = 60000;
    constexpr int kSnapshotSessionMs = 30000;
    constexpr int kMaxHandshakesPerIp = 2;
    constexpr std::uint64_t kMaxTermJump = 4;
    constexpr int kConnectTimeoutMs = 3000;
    constexpr int kBanDurationMs = 60000;
    constexpr int kProbationIntervalMs = 2000;
    constexpr int kLogThrottleMs = 5000;
    constexpr std::size_t kLogThrottleEntries = 512;
    constexpr int kProbeSummaryMs = 2000;
    constexpr int kProbeLeaderWaitMs = 3000;
    constexpr int kVectorIntervalMs = 1000;
    constexpr int kTrimIntervalMs = 30000;

    struct SyncCore {
        SyncConfig config;
        SyncRuntime& runtime;
        NodeIdentity identity{};
        std::array<std::uint8_t, 32> pskKey{};
        TrustStore trustStore;
        std::shared_ptr<asio::io_context> io;
        SpineTopology topology;
        FloodDedup floodSeen;
        std::atomic<std::uint64_t> nextMessageId{ 0 };

        std::unique_ptr<asio::thread_pool> workers;
        std::vector<std::thread> ioThreads;
        std::unique_ptr<asio::executor_work_guard<asio::io_context::executor_type>> work;

        std::atomic<bool> running{ false };
        std::atomic<bool> stopping{ false };

        std::mutex logMutex;
        std::unordered_map<std::string, std::int64_t> logThrottle;

        SyncCore(SyncConfig const& cfg, SyncRuntime& rt);

        ISyncClock& clock() const noexcept;
        ISyncRandom& random() const noexcept;
        std::int64_t nowMs() const noexcept;
        void notify();
        void waitDelay(std::int64_t ms);
        template <typename Fn>
        void postWorker(Fn&& fn) {
            if (this->workers)
                asio::post(*this->workers, std::forward<Fn>(fn));
        }
        [[nodiscard]] std::uint64_t nextMsgId() noexcept {
            return this->nextMessageId.fetch_add(1) + 1;
        }

        [[nodiscard]] bool isAllowedNode(NodeId id) const noexcept;
        [[nodiscard]] std::optional<std::array<std::uint8_t, 32>> publicKeyFor(NodeId node) const;
        [[nodiscard]] bool wallAhead(std::int64_t wall, std::int64_t nowMs) const noexcept;
        [[nodiscard]] bool hlcWithinWindow(Hlc const& hlc, std::int64_t nowMs) const noexcept;
        [[nodiscard]] bool validChangeSetRows(ChangeSet const& changeSet, std::int64_t nowMs) const noexcept;
        [[nodiscard]] int handshakeClockSkewBudgetMs() const noexcept;
        [[nodiscard]] bool timestampFresh(std::int64_t timestampMs) const noexcept;
        void warnThrottled(std::string const& key, std::string const& message);
        [[nodiscard]] std::shared_ptr<ISyncSource> sourceFor(DatasetState const& dataset);
    };
}
