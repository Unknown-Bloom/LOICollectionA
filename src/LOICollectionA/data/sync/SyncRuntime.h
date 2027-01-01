#pragma once

#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sqlite/block/TypedTable.h"
#include "LOICollectionA/data/sync/Hlc.h"
#include "LOICollectionA/data/sync/IdentityStore.h"
#include "LOICollectionA/data/sync/SyncConfig.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncSource.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

class BlockStore;

namespace LOICollection::data::sync {
    class SyncService;
    class ISyncClock;
    class ISyncRandom;
    class ISyncLogSink;

    namespace service_detail {
        class ISyncExecutorFactory;
        class ISyncTransportFactory;
    }

    struct SyncNodeDeps {
        std::shared_ptr<ISyncClock> clock;
        std::shared_ptr<ISyncRandom> random;
        std::shared_ptr<service_detail::ISyncExecutorFactory> executorFactory;
        std::shared_ptr<service_detail::ISyncTransportFactory> transportFactory;
        std::shared_ptr<ISyncLogSink> logSink;
    };

    LOICOLLECTION_A_NDAPI SyncNodeDeps defaultSyncNodeDeps();

    struct TableEntry {
        TableSchema schema;
        std::optional<LOICollection::data::detail::TypedTableCore> core;
        bool timeFold = false;
        bool baseline = false;
    };

    struct DatasetState {
        DatasetState() = default;
        explicit DatasetState(ISyncClock const& clock) : hlc(clock) {}

        std::string name;
        std::string kind = "sqlite";
        observer<BlockStore> store{};
        HlcClock hlc;
        Seq lastSeq = 0;
        bool baselineReady = false;
        std::atomic<std::uint64_t> staleRejected{ 0 };
        std::mutex mutex;
        std::unordered_map<std::string, TableEntry> tables;
    };

    struct DatasetMetrics {
        std::string name;
        std::uint64_t applied = 0;
        std::uint64_t floors = 0;
        std::uint64_t journalEntries = 0;
        std::uint64_t cellRows = 0;
        std::vector<std::pair<OriginId, Seq>> appliedVector;
        std::vector<std::pair<OriginId, Seq>> floorVector;
    };

    struct SyncMetrics {
        std::uint64_t applyRows = 0;
        std::uint64_t applySkipped = 0;
        std::uint64_t staleRejected = 0;
        std::uint64_t policyRejected = 0;
        std::uint64_t journalTrimmed = 0;
        std::uint64_t cellGcRows = 0;
        std::uint64_t snapshotRowsSent = 0;
        std::uint64_t snapshotRowsReceived = 0;
        std::uint64_t verifyFailures = 0;
        std::uint64_t rateLimited = 0;
        std::uint64_t digestMismatches = 0;
        std::uint64_t fenceAcquired = 0;
        std::uint64_t fenceRejected = 0;
        std::uint64_t fenceTimeouts = 0;
        std::int64_t lastApplyLagMs = 0;
        std::uint64_t lwwOverwrites = 0;
        std::uint64_t snapshotBytesSent = 0;
        std::uint64_t snapshotBytesReceived = 0;
        std::uint64_t repairThrottled = 0;
        std::vector<DatasetMetrics> datasets;
    };

    class SyncRuntime {
    public:
        SyncRuntime();
        explicit SyncRuntime(SyncNodeDeps deps);
        ~SyncRuntime();

        LOICOLLECTION_A_NDAPI static SyncRuntime& getInstance();

        LOICOLLECTION_A_NDAPI ISyncClock& clock() const noexcept;
        LOICOLLECTION_A_NDAPI ISyncRandom& random() const noexcept;
        LOICOLLECTION_A_NDAPI IdentityStore& identities() noexcept;
        LOICOLLECTION_A_NDAPI SyncSourceRegistry& sources() noexcept;
        LOICOLLECTION_A_NDAPI ISyncLogSink& logSink() const noexcept;
        LOICOLLECTION_A_NDAPI SyncNodeDeps const& deps() const noexcept;

        LOICOLLECTION_A_NDAPI ll::Expected<void> configure(
            SyncConfig const& config, std::filesystem::path const& dataDir
        );
        LOICOLLECTION_A_API void shutdown();

        LOICOLLECTION_A_NDAPI bool enabled() const noexcept;
        LOICOLLECTION_A_NDAPI SyncConfig const& config() const noexcept;
        LOICOLLECTION_A_NDAPI std::filesystem::path const& dataDir() const noexcept;

        LOICOLLECTION_A_API void mountDataset(std::string_view dataset, BlockStore& store);
        LOICOLLECTION_A_API void registerTypedTable(
            BlockStore& store, LOICollection::data::detail::TypedTableCore const& core
        );
        LOICOLLECTION_A_API void registerTimeFold(BlockStore& store, std::string_view name);
        LOICOLLECTION_A_API void claimPlayer(std::string const& xuid, std::string const& localUuid);
        LOICOLLECTION_A_NDAPI bool authorizePlayerWrite(std::string const& xuid, std::uint64_t& fence);
        LOICOLLECTION_A_NDAPI bool acceptRemoteFence(std::string const& xuid, std::uint64_t fence);

        LOICOLLECTION_A_NDAPI observer<DatasetState> dataset(std::string_view name) noexcept;
        LOICOLLECTION_A_NDAPI std::vector<observer<DatasetState>> datasets();
        LOICOLLECTION_A_NDAPI std::optional<TableSchema> findTableSchema(
            std::string_view dataset, std::string_view table
        ) const;
        LOICOLLECTION_A_NDAPI std::optional<LOICollection::data::detail::TypedTableCore> findTableCore(
            std::string_view dataset, std::string_view table
        ) const;
        LOICOLLECTION_A_NDAPI std::vector<std::pair<std::string, TableSchema>> tableList(
            std::string_view dataset
        ) const;

        LOICOLLECTION_A_NDAPI Seq peekNextSeq(std::string_view dataset);
        LOICOLLECTION_A_API void markSeqCommitted(std::string_view dataset, Seq seq);
        LOICOLLECTION_A_NDAPI Hlc nextHlc(std::string_view dataset);
        LOICOLLECTION_A_API void observeHlc(std::string_view dataset, Hlc hlc);

        LOICOLLECTION_A_API void onLocalCommitted(std::string_view dataset, ChangeSet const& changeSet);

        LOICOLLECTION_A_NDAPI SyncMetrics metrics() const;
        LOICOLLECTION_A_API std::string diagnostics() const;
        LOICOLLECTION_A_NDAPI std::string diagnosticsJson() const;
        LOICOLLECTION_A_NDAPI ll::Expected<RowExplanation> explainRow(
            std::string_view dataset, std::string_view table, std::string_view key
        ) const;
        LOICOLLECTION_A_API void setTablePolicy(
            std::string_view dataset, std::string_view table, SyncTablePolicy policy
        );
        LOICOLLECTION_A_NDAPI SyncTablePolicy tablePolicy(
            std::string_view dataset, std::string_view table
        ) const;
        LOICOLLECTION_A_NDAPI NodeId tableOwner(std::string_view dataset) const;
        LOICOLLECTION_A_NDAPI NodeId rowOwner(
            std::string_view dataset, std::string_view table, std::string_view key
        ) const;

        LOICOLLECTION_A_API void recordApplyRows(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordApplySkipped(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordStaleRejected(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordPolicyRejected(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordJournalTrimmed(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordCellGcRows(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordSnapshotRowsSent(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordSnapshotRowsReceived(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordVerifyFailure(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordRateLimited(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordDigestMismatch(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordFenceAcquired(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordFenceRejected(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordFenceTimeout(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordApplyLagMs(std::int64_t lagMs);
        LOICOLLECTION_A_API void recordLwwOverwrites(std::uint64_t count = 1);
        LOICOLLECTION_A_API void recordSnapshotBytesSent(std::uint64_t bytes);
        LOICOLLECTION_A_API void recordSnapshotBytesReceived(std::uint64_t bytes);
        LOICOLLECTION_A_API void recordRepairThrottled(std::uint64_t count = 1);

        LOICOLLECTION_A_NDAPI ll::Expected<void> start();
        LOICOLLECTION_A_API void stop();
        LOICOLLECTION_A_NDAPI bool running() const noexcept;
        LOICOLLECTION_A_NDAPI observer<SyncService> service() const noexcept;
        LOICOLLECTION_A_NDAPI std::optional<NodeIdentity> nodeIdentity() const;
        LOICOLLECTION_A_API ll::Expected<NodeIdentity> ensureNodeIdentity();

        LOICOLLECTION_A_API void logInfo(std::string_view message);
        LOICOLLECTION_A_API void logWarn(std::string_view message);
        LOICOLLECTION_A_API void logError(std::string_view message);

    private:
        SyncNodeDeps mDeps;
        IdentityStore mIdentities;
        SyncSourceRegistry mSources;
        mutable std::mutex mMutex;
        SyncConfig mConfig;
        std::filesystem::path mDataDir;
        bool mConfigured = false;
        std::unordered_map<std::string, std::unique_ptr<DatasetState>> mDatasets;
        std::shared_ptr<SyncService> mService;
        mutable std::mutex mIdentityMutex;
        std::optional<NodeIdentity> mIdentity;

        std::atomic<std::uint64_t> mApplyRows{ 0 };
        std::atomic<std::uint64_t> mApplySkipped{ 0 };
        std::atomic<std::uint64_t> mStaleRejected{ 0 };
        std::atomic<std::uint64_t> mPolicyRejected{ 0 };
        std::atomic<std::uint64_t> mJournalTrimmed{ 0 };
        std::atomic<std::uint64_t> mCellGcRows{ 0 };
        std::atomic<std::uint64_t> mSnapshotRowsSent{ 0 };
        std::atomic<std::uint64_t> mSnapshotRowsReceived{ 0 };
        std::atomic<std::uint64_t> mVerifyFailures{ 0 };
        std::atomic<std::uint64_t> mRateLimited{ 0 };
        std::atomic<std::uint64_t> mDigestMismatches{ 0 };
        std::atomic<std::uint64_t> mFenceAcquired{ 0 };
        std::atomic<std::uint64_t> mFenceRejected{ 0 };
        std::atomic<std::uint64_t> mFenceTimeouts{ 0 };
        std::atomic<std::int64_t> mLastApplyLagMs{ 0 };
        std::atomic<std::uint64_t> mLwwOverwrites{ 0 };
        std::atomic<std::uint64_t> mSnapshotBytesSent{ 0 };
        std::atomic<std::uint64_t> mSnapshotBytesReceived{ 0 };
        std::atomic<std::uint64_t> mRepairThrottled{ 0 };

        mutable std::mutex mPolicyMutex;
        std::unordered_map<std::string, SyncTablePolicy> mTablePolicies;
    };
}
