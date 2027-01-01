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
#include "LOICollectionA/data/sqlite/block/TypedTable.h"
#include "LOICollectionA/data/sync/Hlc.h"
#include "LOICollectionA/data/sync/SyncConfig.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

class BlockStore;

namespace LOICollection::data::sync {
    class SyncService;

    struct TableEntry {
        TableSchema schema;
        std::optional<LOICollection::data::detail::TypedTableCore> core;
        bool timeFold = false;
        bool baseline = false;
    };

    struct DatasetState {
        std::string name;
        std::string kind = "sqlite";
        BlockStore* store = nullptr;
        HlcClock hlc;
        Seq lastSeq = 0;
        bool baselineReady = false;
        std::atomic<std::uint64_t> staleRejected{ 0 };
        std::mutex mutex;
        std::unordered_map<std::string, TableEntry> tables;
    };

    class SyncRuntime {
    public:
        LOICOLLECTION_A_NDAPI static SyncRuntime& getInstance();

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

        LOICOLLECTION_A_NDAPI DatasetState* dataset(std::string_view name) noexcept;
        LOICOLLECTION_A_NDAPI std::vector<DatasetState*> datasets();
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

        LOICOLLECTION_A_NDAPI ll::Expected<void> start();
        LOICOLLECTION_A_API void stop();
        LOICOLLECTION_A_NDAPI bool running() const noexcept;
        LOICOLLECTION_A_NDAPI SyncService* service() const noexcept;
        LOICOLLECTION_A_NDAPI std::optional<NodeIdentity> nodeIdentity() const;
        LOICOLLECTION_A_API ll::Expected<NodeIdentity> ensureNodeIdentity();

        LOICOLLECTION_A_API void logInfo(std::string_view message);
        LOICOLLECTION_A_API void logWarn(std::string_view message);
        LOICOLLECTION_A_API void logError(std::string_view message);

    private:
        SyncRuntime();
        ~SyncRuntime();

        mutable std::mutex mMutex;
        SyncConfig mConfig;
        std::filesystem::path mDataDir;
        bool mConfigured = false;
        std::unordered_map<std::string, std::unique_ptr<DatasetState>> mDatasets;
        std::unique_ptr<SyncService> mService;
        mutable std::mutex mIdentityMutex;
        std::optional<NodeIdentity> mIdentity;
    };
}
