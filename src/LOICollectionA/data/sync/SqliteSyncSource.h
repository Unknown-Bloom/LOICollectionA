#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/data/sync/SyncSource.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

class BlockStore;

namespace LOICollection::data::sync {
    class SyncRuntime;
    struct DatasetState;
    struct TableEntry;

    class SqliteSyncSource final : public ISyncSource {
    public:
        SqliteSyncSource();
        explicit SqliteSyncSource(SyncRuntime& runtime);

        [[nodiscard]] std::string_view kind() const noexcept override;
        [[nodiscard]] ll::Expected<std::vector<std::string>> datasets() override;
        [[nodiscard]] ll::Expected<void> apply(
            std::string_view dataset, ChangeSet const& changeSet
        ) override;

        LOICOLLECTION_A_NDAPI ll::Expected<Seq> readApplied(
            DatasetState& dataset, OriginId origin
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<std::pair<OriginId, Seq>>> listApplied(
            DatasetState& dataset
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<void> writeAppliedBatch(
            DatasetState& dataset, std::vector<std::pair<OriginId, Seq>> const& applied
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<ChangeSet>> readJournal(
            DatasetState& dataset, OriginId origin, Seq fromSeq, Seq toSeq, std::size_t limit
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<JournalExtent>> journalExtents(
            DatasetState& dataset
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<std::optional<JournalExtent>> journalExtentFor(
            DatasetState& dataset, OriginId origin
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<Seq> journalCountCutoff(
            DatasetState& dataset, OriginId origin, std::size_t keep
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<Seq> journalWallCutoff(
            DatasetState& dataset, OriginId origin, std::int64_t wallCutoff
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<std::optional<CompactionFloor>> trimJournal(
            DatasetState& dataset, OriginId origin, Seq upTo
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<void> applyBatch(
            DatasetState& dataset, ChangeSet const& changeSet,
            bool writeJournal, bool updateApplied
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<void> applyBatchMany(
            DatasetState& dataset, std::vector<ChangeSet> const& changeSets,
            bool writeJournal, bool updateApplied
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<void> installSnapshot(
            DatasetState& dataset, OriginId origin, std::vector<RowChange> const& rows,
            Seq watermarkSeq
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<OriginDigest> originDigest(
            DatasetState& dataset, OriginId origin
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<SnapshotPage> snapshotPage(
            DatasetState& dataset, OriginId onlyOrigin,
            std::string const& afterKey, std::size_t limit
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<std::uint64_t> cellCount(
            DatasetState& dataset
        ) override;
        LOICOLLECTION_A_NDAPI ll::Expected<RowExplanation> explainRow(
            DatasetState& dataset, std::string_view table, std::string_view key
        ) override;

    private:
        SyncRuntime& mRuntime;
    };

    namespace source {
        LOICOLLECTION_A_NDAPI TableSchema schemaOf(BlockStore& store, std::string_view dataset, std::string_view table);
        LOICOLLECTION_A_NDAPI ll::Expected<void> registerTimeFoldSchema(
            BlockStore& store, std::string_view dataset, std::string_view name
        );

        LOICOLLECTION_A_NDAPI ll::Expected<void> applyChangeSet(
            DatasetState& dataset, ChangeSet const& changeSet, bool writeJournal, bool updateApplied
        );
        LOICOLLECTION_A_NDAPI ll::Expected<void> applyChangeSets(
            DatasetState& dataset, std::vector<ChangeSet> const& changeSets,
            bool writeJournal, bool updateApplied
        );

        LOICOLLECTION_A_NDAPI ll::Expected<void> baselineTable(
            DatasetState& dataset, std::string const& table
        );

        LOICOLLECTION_A_NDAPI ll::Expected<void> claimTable(
            DatasetState& dataset, std::string const& table,
            std::string const& xuid, std::string const& localUuid
        );

        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<RowChange>> snapshotTable(
            DatasetState& dataset, std::string const& table, OriginId onlyOrigin = 0
        );
        LOICOLLECTION_A_NDAPI ll::Expected<SnapshotPage> snapshotPage(
            DatasetState& dataset, OriginId onlyOrigin,
            std::string const& afterKey, std::size_t limit
        );
    }
}
