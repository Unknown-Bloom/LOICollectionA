#pragma once

#include <filesystem>
#include <memory>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/SyncSource.h"

class JsonStorage;

namespace LOICollection::data::sync {
    class SyncRuntime;

    namespace json_sync_detail {
        class JsonSyncEngine;
    }

    class JsonSyncSource final : public ISyncSource {
    public:
        JsonSyncSource();
        explicit JsonSyncSource(SyncRuntime& runtime);
        ~JsonSyncSource() override;

        LOICOLLECTION_A_NDAPI static bool isSupportedDataset(std::string_view name) noexcept;

        [[nodiscard]] std::string_view kind() const noexcept override;
        [[nodiscard]] ll::Expected<std::vector<std::string>> datasets() override;
        [[nodiscard]] ll::Expected<void> apply(
            std::string_view dataset, ChangeSet const& changeSet
        ) override;

        LOICOLLECTION_A_NDAPI ll::Expected<void> open(std::filesystem::path const& dbPath);
        LOICOLLECTION_A_API void prepareDataset(DatasetState& dataset);
        LOICOLLECTION_A_API void closeEngine();

        [[nodiscard]] std::shared_ptr<json_sync_detail::JsonSyncEngine> engine() const noexcept {
            return this->mEngine;
        }

        LOICOLLECTION_A_NDAPI ll::Expected<void> initialize(DatasetState& dataset) override;
        LOICOLLECTION_A_NDAPI ll::Expected<void> claim(
            DatasetState& dataset, std::string const& xuid, std::string const& localUuid
        ) override;
        LOICOLLECTION_A_API void shutdown() override;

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
        std::shared_ptr<json_sync_detail::JsonSyncEngine> mEngine;
    };

    namespace jsonhook {
        LOICOLLECTION_A_API void trackFile(
            JsonStorage* storage, std::string_view dataset, std::string_view logicalFile
        );
        LOICOLLECTION_A_API void trackScript(
            JsonStorage* storage, std::string_view relative
        );
        LOICOLLECTION_A_API void onLoad(JsonStorage* storage);
        LOICOLLECTION_A_API void onDestroy(JsonStorage* storage);
        LOICOLLECTION_A_NDAPI ll::Expected<void> onSave(JsonStorage& storage);
    }
}
