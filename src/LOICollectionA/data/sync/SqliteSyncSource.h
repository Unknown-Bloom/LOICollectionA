#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/data/sync/SyncSource.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

class BlockStore;

namespace LOICollection::data::sync {
    struct DatasetState;
    struct TableEntry;

    class SqliteSyncSource final : public ISyncSource {
    public:
        [[nodiscard]] std::string_view kind() const noexcept override;
        [[nodiscard]] ll::Expected<std::vector<std::string>> datasets() override;
        [[nodiscard]] ll::Expected<void> apply(
            std::string_view dataset, ChangeSet const& changeSet
        ) override;
    };

    namespace source {
        LOICOLLECTION_A_NDAPI TableSchema schemaOf(BlockStore& store, std::string_view dataset, std::string_view table);
        LOICOLLECTION_A_NDAPI ll::Expected<void> registerTimeFoldSchema(
            BlockStore& store, std::string_view dataset, std::string_view name
        );

        LOICOLLECTION_A_NDAPI ll::Expected<void> applyChangeSet(
            DatasetState& dataset, ChangeSet const& changeSet, bool writeJournal, bool updateApplied
        );

        LOICOLLECTION_A_NDAPI ll::Expected<void> baselineTable(
            DatasetState& dataset, std::string const& table
        );

        LOICOLLECTION_A_NDAPI ll::Expected<void> claimTable(
            DatasetState& dataset, std::string const& table,
            std::string const& xuid, std::string const& localUuid
        );

        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<RowChange>> snapshotTable(
            DatasetState& dataset, std::string const& table
        );
    }
}
