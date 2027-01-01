#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

class BlockStore;
class SQLiteConnection;

namespace LOICollection::data::sync::journal {
    using LOICollection::data::sync::JournalExtent;

    LOICOLLECTION_A_NDAPI ll::Expected<void> ensureTables(BlockStore& store);

    LOICOLLECTION_A_NDAPI ll::Expected<void> writeChangeSet(
        SQLiteConnection& conn, ChangeSet const& changeSet, std::string_view payload
    );
    LOICOLLECTION_A_NDAPI ll::Expected<void> writeJournalEntry(
        SQLiteConnection& conn, ChangeSet const& changeSet, std::string_view payload
    );
    LOICOLLECTION_A_NDAPI ll::Expected<void> writeCellVersion(
        SQLiteConnection& conn, std::string_view table, std::string_view key,
        std::int32_t slot, CellVersion const& version
    );

    struct CellVersionWrite {
        std::string_view table;
        std::string_view key;
        std::int32_t slot = 0;
        CellVersion version;
    };

    struct JournalEntryWrite {
        OriginId origin = 0;
        Seq seq = 0;
        Hlc hlc;
        std::string payload;
    };

    LOICOLLECTION_A_NDAPI ll::Expected<void> writeCellVersions(
        SQLiteConnection& conn, std::span<CellVersionWrite const> writes
    );
    LOICOLLECTION_A_NDAPI ll::Expected<void> writeJournalEntries(
        SQLiteConnection& conn, std::span<JournalEntryWrite const> entries
    );
    using CellVersionMap = std::unordered_map<std::string, std::vector<std::pair<std::int32_t, CellVersion>>>;

    LOICOLLECTION_A_NDAPI ll::Expected<std::vector<std::pair<std::string, CellVersion>>> listTombstones(
        BlockStore& store, std::string_view table
    );
    LOICOLLECTION_A_NDAPI ll::Expected<CellVersionMap> listCellVersions(
        BlockStore& store, std::string_view table
    );
    LOICOLLECTION_A_NDAPI ll::Expected<CellVersionMap> readCellVersionsBatch(
        SQLiteConnection& conn, std::string_view table, std::span<const std::string> keys
    );
    LOICOLLECTION_A_NDAPI ll::Expected<CellVersionMap> readCellVersionsBatch(
        BlockStore& store, std::string_view table, std::span<const std::string> keys
    );

    LOICOLLECTION_A_NDAPI ll::Expected<std::optional<std::string>> readState(
        BlockStore& store, std::string_view key
    );
    LOICOLLECTION_A_NDAPI ll::Expected<void> writeState(
        SQLiteConnection& conn, std::string_view key, std::string_view value
    );

    LOICOLLECTION_A_NDAPI ll::Expected<std::optional<Hlc>> loadHlc(BlockStore& store);
    LOICOLLECTION_A_NDAPI ll::Expected<void> saveHlc(SQLiteConnection& conn, Hlc hlc);

    LOICOLLECTION_A_NDAPI ll::Expected<Seq> readApplied(BlockStore& store, OriginId origin);
    LOICOLLECTION_A_NDAPI ll::Expected<std::vector<std::pair<OriginId, Seq>>> listApplied(BlockStore& store);
    LOICOLLECTION_A_NDAPI ll::Expected<void> writeApplied(
        SQLiteConnection& conn, OriginId origin, Seq seq
    );

    LOICOLLECTION_A_NDAPI ll::Expected<std::vector<ChangeSet>> readJournal(
        BlockStore& store, OriginId origin, Seq fromSeq, Seq toSeq, std::size_t limit
    );
    LOICOLLECTION_A_NDAPI ll::Expected<std::vector<JournalExtent>> journalExtents(BlockStore& store);
    LOICOLLECTION_A_NDAPI ll::Expected<std::optional<JournalExtent>> journalExtentFor(
        BlockStore& store, OriginId origin
    );
    LOICOLLECTION_A_NDAPI ll::Expected<Seq> journalCountCutoff(
        BlockStore& store, OriginId origin, std::size_t keep
    );
    LOICOLLECTION_A_NDAPI ll::Expected<Seq> journalWallCutoff(
        BlockStore& store, OriginId origin, std::int64_t wallCutoff
    );
    LOICOLLECTION_A_NDAPI ll::Expected<std::optional<CompactionFloor>> trimJournal(
        SQLiteConnection& conn, OriginId origin, Seq upTo
    );

    LOICOLLECTION_A_NDAPI ll::Expected<std::vector<CompactionFloor>> readCompactionFloors(BlockStore& store);
    LOICOLLECTION_A_NDAPI ll::Expected<std::optional<CompactionFloor>> readCompactionFloor(
        BlockStore& store, OriginId origin
    );
    LOICOLLECTION_A_NDAPI ll::Expected<void> writeCompactionFloor(
        SQLiteConnection& conn, OriginId origin, Seq seq, Hlc hlc
    );

    LOICOLLECTION_A_NDAPI ll::Expected<void> writeSchema(BlockStore& store, TableSchema const& schema);
    LOICOLLECTION_A_NDAPI ll::Expected<std::optional<TableSchema>> readSchema(
        BlockStore& store, std::string_view table
    );
    LOICOLLECTION_A_NDAPI ll::Expected<std::vector<TableSchema>> listSchemas(BlockStore& store);
}
