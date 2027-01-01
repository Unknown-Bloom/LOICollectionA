#pragma once

#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

namespace LOICollection::data::sync {
    struct DatasetState;

    struct SnapshotPage {
        std::vector<RowChange> rows;
        std::string nextKey;
    };

    class ISyncSource {
    public:
        virtual ~ISyncSource() = default;

        [[nodiscard]] virtual std::string_view kind() const noexcept = 0;
        [[nodiscard]] virtual ll::Expected<std::vector<std::string>> datasets() = 0;
        [[nodiscard]] virtual ll::Expected<void> apply(
            std::string_view dataset, ChangeSet const& changeSet
        ) = 0;

        LOICOLLECTION_A_NDAPI virtual ll::Expected<void> initialize(DatasetState& dataset);
        LOICOLLECTION_A_NDAPI virtual ll::Expected<void> claim(
            DatasetState& dataset, std::string const& xuid, std::string const& localUuid
        );
        LOICOLLECTION_A_API virtual void shutdown();

        LOICOLLECTION_A_NDAPI virtual ll::Expected<Seq> readApplied(
            DatasetState& dataset, OriginId origin
        );
        LOICOLLECTION_A_NDAPI virtual ll::Expected<std::vector<std::pair<OriginId, Seq>>> listApplied(
            DatasetState& dataset
        );
        LOICOLLECTION_A_NDAPI virtual ll::Expected<void> writeAppliedBatch(
            DatasetState& dataset, std::vector<std::pair<OriginId, Seq>> const& applied
        );
        LOICOLLECTION_A_NDAPI virtual ll::Expected<std::vector<ChangeSet>> readJournal(
            DatasetState& dataset, OriginId origin, Seq fromSeq, Seq toSeq, std::size_t limit
        );
        LOICOLLECTION_A_NDAPI virtual ll::Expected<std::vector<JournalExtent>> journalExtents(
            DatasetState& dataset
        );
        LOICOLLECTION_A_NDAPI virtual ll::Expected<std::optional<JournalExtent>> journalExtentFor(
            DatasetState& dataset, OriginId origin
        );
        LOICOLLECTION_A_NDAPI virtual ll::Expected<Seq> journalCountCutoff(
            DatasetState& dataset, OriginId origin, std::size_t keep
        );
        LOICOLLECTION_A_NDAPI virtual ll::Expected<Seq> journalWallCutoff(
            DatasetState& dataset, OriginId origin, std::int64_t wallCutoff
        );
        LOICOLLECTION_A_NDAPI virtual ll::Expected<std::optional<CompactionFloor>> trimJournal(
            DatasetState& dataset, OriginId origin, Seq upTo
        );
        LOICOLLECTION_A_NDAPI virtual ll::Expected<void> applyBatch(
            DatasetState& dataset, ChangeSet const& changeSet,
            bool writeJournal, bool updateApplied
        );
        LOICOLLECTION_A_NDAPI virtual ll::Expected<void> applyBatchMany(
            DatasetState& dataset, std::vector<ChangeSet> const& changeSets,
            bool writeJournal, bool updateApplied
        );
        LOICOLLECTION_A_NDAPI virtual ll::Expected<void> installSnapshot(
            DatasetState& dataset, OriginId origin, std::vector<RowChange> const& rows,
            Seq watermarkSeq
        );
        LOICOLLECTION_A_NDAPI virtual ll::Expected<SnapshotPage> snapshotPage(
            DatasetState& dataset, OriginId onlyOrigin,
            std::string const& afterKey, std::size_t limit
        );
        LOICOLLECTION_A_NDAPI virtual ll::Expected<std::uint64_t> cellCount(DatasetState& dataset);
        LOICOLLECTION_A_NDAPI virtual ll::Expected<OriginDigest> originDigest(
            DatasetState& dataset, OriginId origin
        );
        LOICOLLECTION_A_NDAPI virtual ll::Expected<RowExplanation> explainRow(
            DatasetState& dataset, std::string_view table, std::string_view key
        );
    };

    class SyncSourceRegistry {
    public:
        LOICOLLECTION_A_NDAPI static SyncSourceRegistry& getInstance();

        LOICOLLECTION_A_API void registerSource(std::string const& kind, std::shared_ptr<ISyncSource> source);
        LOICOLLECTION_A_NDAPI std::shared_ptr<ISyncSource> source(std::string_view kind) const;

    private:
        SyncSourceRegistry() = default;
        ~SyncSourceRegistry() = default;

        mutable std::mutex mMutex;
        std::unordered_map<std::string, std::shared_ptr<ISyncSource>> mSources;
    };
}
