#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <span>

#include <sqlite3.h>

#include <SQLiteCpp/SQLiteCpp.h>

#include "LOICollectionA/data/sqlite/block/BlockStore.h"
#include "LOICollectionA/data/sqlite/connection/ConnectionPool.h"
#include "LOICollectionA/data/sqlite/connection/PreparedStatements.h"

#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncJournal.h"

namespace LOICollection::data::sync::journal {
    namespace detail {
        enum class ParamKind { Int, Text, Blob };

        struct Param {
            ParamKind kind = ParamKind::Int;
            std::int64_t intValue = 0;
            std::string_view text;
        };

        Param intParam(std::int64_t value) {
            Param param;
            param.kind = ParamKind::Int;
            param.intValue = value;
            return param;
        }

        Param textParam(std::string_view value) {
            Param param;
            param.kind = ParamKind::Text;
            param.text = value;
            return param;
        }

        Param blobParam(std::string_view value) {
            Param param;
            param.kind = ParamKind::Blob;
            param.text = value;
            return param;
        }

        ll::Expected<void> execPrepared(
            SQLiteConnection& conn, std::string_view key, std::string_view sql,
            std::vector<Param> const& params
        ) {
            auto stmt = conn.statements().ensure(key, sql);
            if (!stmt)
                return ll::makeStringError("prepare statement '" + std::string(key) + "' failed");

            stmt->reset();
            stmt->clearBindings();
            int index = 1;
            for (auto const& param : params) {
                if (param.kind == ParamKind::Int)
                    stmt->bind(index++, param.intValue);
                else if (param.kind == ParamKind::Blob)
                    stmt->bind(index++, param.text.data(), static_cast<int>(param.text.size()));
                else
                    stmt->bind(index++, std::string(param.text));
            }

            int rc = stmt->tryExecuteStep();
            stmt->reset();
            if (rc != SQLITE_DONE)
                return ll::makeStringError(std::string(conn.database().getErrorMsg()));

            return {};
        }

        std::string versionText(Hlc hlc) {
            return std::to_string(hlc.wall) + ":" + std::to_string(hlc.logic);
        }

        Hlc parseVersionText(std::string_view text) {
            Hlc hlc;
            auto split = text.find(':');
            if (split == std::string_view::npos)
                return hlc;

            auto wallPart = text.substr(0, split);
            auto logicPart = text.substr(split + 1);
            std::from_chars(wallPart.data(), wallPart.data() + wallPart.size(), hlc.wall);
            std::uint32_t logic = 0;
            std::from_chars(logicPart.data(), logicPart.data() + logicPart.size(), logic);
            hlc.logic = logic;
            return hlc;
        }

        ll::Expected<std::optional<CompactionFloor>> floorOnConn(SQLiteConnection& conn, OriginId origin) {
            auto stmt = conn.statements().ensure(
                "syncCompactionFloorGetConn",
                "SELECT seq,wall,logic FROM _sync_compaction WHERE origin=?"
            );
            if (!stmt)
                return ll::makeStringError("prepare statement 'syncCompactionFloorGetConn' failed");

            stmt->reset();
            stmt->bind(1, static_cast<std::int64_t>(origin));
            std::optional<CompactionFloor> out;
            int rc = stmt->tryExecuteStep();
            if (rc == SQLITE_ROW) {
                CompactionFloor floor;
                floor.origin = origin;
                floor.seq = static_cast<Seq>(stmt->getColumn(0).getInt64());
                floor.hlc.wall = stmt->getColumn(1).getInt64();
                floor.hlc.logic = static_cast<std::uint32_t>(stmt->getColumn(2).getInt64());
                out = floor;
            }
            stmt->reset();
            if (rc != SQLITE_ROW && rc != SQLITE_DONE)
                return ll::makeStringError(std::string(conn.database().getErrorMsg()));
            return out;
        }

        constexpr std::size_t kCellVersionChunk = 500;

        std::string const& cellVersionBatchSql() {
            static const std::string sql = []() {
                std::string text = "SELECT key,col,wall,logic,node,fence FROM _sync_cells WHERE tbl=? AND key IN (";
                for (std::size_t i = 0; i < kCellVersionChunk; ++i) {
                    if (i)
                        text.push_back(',');
                    text.push_back('?');
                }
                text.push_back(')');
                return text;
            }();
            return sql;
        }

        constexpr std::size_t kCellVersionUpsertBatch = 64;
        constexpr std::size_t kJournalInsertBatch = 64;

        std::string cellVersionUpsertSql(std::size_t rows) {
            std::string sql = "INSERT INTO _sync_cells(tbl,key,col,wall,logic,node,fence) VALUES";
            for (std::size_t i = 0; i < rows; ++i) {
                if (i)
                    sql.push_back(',');
                sql += "(?,?,?,?,?,?,?)";
            }
            sql += " ON CONFLICT(tbl,key,col) DO UPDATE SET"
                   " wall=excluded.wall,logic=excluded.logic,node=excluded.node,fence=excluded.fence";
            return sql;
        }

        std::string const& cellVersionUpsertBatchSql() {
            static const std::string sql = cellVersionUpsertSql(kCellVersionUpsertBatch);
            return sql;
        }

        std::string journalInsertSql(std::size_t rows) {
            std::string sql = "INSERT OR REPLACE INTO _sync_journal(origin,seq,hlc_wall,hlc_logic,payload) VALUES";
            for (std::size_t i = 0; i < rows; ++i) {
                if (i)
                    sql.push_back(',');
                sql += "(?,?,?,?,?)";
            }
            return sql;
        }

        std::string const& journalInsertBatchSql() {
            static const std::string sql = journalInsertSql(kJournalInsertBatch);
            return sql;
        }

        void bindCellVersion(
            SQLite::Statement& stmt, int& index, std::string_view table,
            std::string_view key, std::int32_t slot, CellVersion const& version
        ) {
            stmt.bind(index++, std::string(table));
            stmt.bind(index++, std::string(key));
            stmt.bind(index++, static_cast<std::int64_t>(slot));
            stmt.bind(index++, version.wall);
            stmt.bind(index++, static_cast<std::int64_t>(version.logic));
            stmt.bind(index++, static_cast<std::int64_t>(version.node));
            stmt.bind(index++, static_cast<std::int64_t>(version.fence));
        }
    }

    using namespace detail;

    ll::Expected<void> ensureTables(BlockStore& store) {
        constexpr std::string_view kDdl[] = {
            "CREATE TABLE IF NOT EXISTS _sync_journal("
            "origin INTEGER NOT NULL, seq INTEGER NOT NULL,"
            "hlc_wall INTEGER NOT NULL, hlc_logic INTEGER NOT NULL,"
            "payload BLOB NOT NULL, PRIMARY KEY(origin, seq)) WITHOUT ROWID",
            "CREATE TABLE IF NOT EXISTS _sync_cells("
            "tbl TEXT NOT NULL, key TEXT NOT NULL, col INTEGER NOT NULL,"
            "wall INTEGER NOT NULL, logic INTEGER NOT NULL, node INTEGER NOT NULL,"
            "fence INTEGER NOT NULL DEFAULT 0,"
            "PRIMARY KEY(tbl, key, col)) WITHOUT ROWID",
            "DROP INDEX IF EXISTS idx_sync_cells_tbl_key",
            "CREATE TABLE IF NOT EXISTS _sync_applied("
            "origin INTEGER PRIMARY KEY, seq INTEGER NOT NULL)",
            "CREATE TABLE IF NOT EXISTS _sync_schema("
            "tbl TEXT PRIMARY KEY, fingerprint TEXT NOT NULL, descriptor BLOB NOT NULL)",
            "CREATE TABLE IF NOT EXISTS _sync_state(key TEXT PRIMARY KEY, value TEXT)",
            "CREATE TABLE IF NOT EXISTS _sync_compaction("
            "tbl TEXT NOT NULL, origin INTEGER NOT NULL, seq INTEGER NOT NULL,"
            "wall INTEGER NOT NULL, logic INTEGER NOT NULL, PRIMARY KEY(origin))"
        };

        for (auto sql : kDdl) {
            auto result = store.exec(sql);
            if (!result.has_value())
                return ll::forwardError(result.error());
        }

        return {};
    }

    ll::Expected<void> writeJournalEntry(
        SQLiteConnection& conn, ChangeSet const& changeSet, std::string_view payload
    ) {
        return execPrepared(
            conn,
            "syncJournalInsert",
            "INSERT OR REPLACE INTO _sync_journal(origin,seq,hlc_wall,hlc_logic,payload)"
            " VALUES(?,?,?,?,?)",
            {
                intParam(static_cast<std::int64_t>(changeSet.origin)),
                intParam(static_cast<std::int64_t>(changeSet.seq)),
                intParam(changeSet.hlc.wall),
                intParam(static_cast<std::int64_t>(changeSet.hlc.logic)),
                blobParam(payload)
            }
        );
    }

    ll::Expected<void> writeCellVersion(
        SQLiteConnection& conn, std::string_view table, std::string_view key,
        std::int32_t slot, CellVersion const& version
    ) {
        return execPrepared(
            conn,
            "syncCellUpsert",
            "INSERT INTO _sync_cells(tbl,key,col,wall,logic,node,fence) VALUES(?,?,?,?,?,?,?)"
            " ON CONFLICT(tbl,key,col) DO UPDATE SET"
            " wall=excluded.wall, logic=excluded.logic, node=excluded.node, fence=excluded.fence",
            {
                textParam(table),
                textParam(key),
                intParam(slot),
                intParam(version.wall),
                intParam(static_cast<std::int64_t>(version.logic)),
                intParam(static_cast<std::int64_t>(version.node)),
                intParam(static_cast<std::int64_t>(version.fence))
            }
        );
    }

    ll::Expected<void> writeCellVersions(
        SQLiteConnection& conn, std::span<CellVersionWrite const> writes
    ) {
        if (writes.empty())
            return {};

        std::size_t offset = 0;
        if (writes.size() >= kCellVersionUpsertBatch) {
            auto stmt = conn.statements().ensure(
                "syncCellUpsertBatch64", cellVersionUpsertBatchSql()
            );
            if (!stmt)
                return ll::makeStringError("prepare statement 'syncCellUpsertBatch64' failed");
            while (writes.size() - offset >= kCellVersionUpsertBatch) {
                stmt->reset();
                stmt->clearBindings();
                int index = 1;
                for (std::size_t i = 0; i < kCellVersionUpsertBatch; ++i) {
                    auto const& write = writes[offset + i];
                    bindCellVersion(*stmt, index, write.table, write.key, write.slot, write.version);
                }
                int rc = stmt->tryExecuteStep();
                stmt->reset();
                if (rc != SQLITE_DONE)
                    return ll::makeStringError(std::string(conn.database().getErrorMsg()));
                offset += kCellVersionUpsertBatch;
            }
        }
        if (offset < writes.size()) {
            auto stmt = conn.statements().ensure(
                "syncCellUpsert",
                "INSERT INTO _sync_cells(tbl,key,col,wall,logic,node,fence) VALUES(?,?,?,?,?,?,?)"
                " ON CONFLICT(tbl,key,col) DO UPDATE SET"
                " wall=excluded.wall, logic=excluded.logic, node=excluded.node, fence=excluded.fence"
            );
            if (!stmt)
                return ll::makeStringError("prepare statement 'syncCellUpsert' failed");
            for (; offset < writes.size(); ++offset) {
                auto const& write = writes[offset];
                stmt->reset();
                stmt->clearBindings();
                int index = 1;
                bindCellVersion(*stmt, index, write.table, write.key, write.slot, write.version);
                int rc = stmt->tryExecuteStep();
                stmt->reset();
                if (rc != SQLITE_DONE)
                    return ll::makeStringError(std::string(conn.database().getErrorMsg()));
            }
        }
        return {};
    }

    ll::Expected<void> writeJournalEntries(
        SQLiteConnection& conn, std::span<JournalEntryWrite const> entries
    ) {
        if (entries.empty())
            return {};

        std::size_t offset = 0;
        if (entries.size() >= kJournalInsertBatch) {
            auto stmt = conn.statements().ensure(
                "syncJournalInsertBatch64", journalInsertBatchSql()
            );
            if (!stmt)
                return ll::makeStringError("prepare statement 'syncJournalInsertBatch64' failed");
            while (entries.size() - offset >= kJournalInsertBatch) {
                stmt->reset();
                stmt->clearBindings();
                int index = 1;
                for (std::size_t i = 0; i < kJournalInsertBatch; ++i) {
                    auto const& entry = entries[offset + i];
                    stmt->bind(index++, static_cast<std::int64_t>(entry.origin));
                    stmt->bind(index++, static_cast<std::int64_t>(entry.seq));
                    stmt->bind(index++, entry.hlc.wall);
                    stmt->bind(index++, static_cast<std::int64_t>(entry.hlc.logic));
                    stmt->bind(index++, entry.payload);
                }
                int rc = stmt->tryExecuteStep();
                stmt->reset();
                if (rc != SQLITE_DONE)
                    return ll::makeStringError(std::string(conn.database().getErrorMsg()));
                offset += kJournalInsertBatch;
            }
        }
        if (offset < entries.size()) {
            auto stmt = conn.statements().ensure(
                "syncJournalInsert",
                "INSERT OR REPLACE INTO _sync_journal(origin,seq,hlc_wall,hlc_logic,payload)"
                " VALUES(?,?,?,?,?)"
            );
            if (!stmt)
                return ll::makeStringError("prepare statement 'syncJournalInsert' failed");
            for (; offset < entries.size(); ++offset) {
                auto const& entry = entries[offset];
                stmt->reset();
                stmt->clearBindings();
                int index = 1;
                stmt->bind(index++, static_cast<std::int64_t>(entry.origin));
                stmt->bind(index++, static_cast<std::int64_t>(entry.seq));
                stmt->bind(index++, entry.hlc.wall);
                stmt->bind(index++, static_cast<std::int64_t>(entry.hlc.logic));
                stmt->bind(index++, entry.payload);
                int rc = stmt->tryExecuteStep();
                stmt->reset();
                if (rc != SQLITE_DONE)
                    return ll::makeStringError(std::string(conn.database().getErrorMsg()));
            }
        }
        return {};
    }

    ll::Expected<void> writeChangeSet(
        SQLiteConnection& conn, ChangeSet const& changeSet, std::string_view payload
    ) {
        auto journal = writeJournalEntry(conn, changeSet, payload);
        if (!journal.has_value())
            return ll::forwardError(journal.error());

        for (auto const& row : changeSet.rows) {
            CellVersion base{ changeSet.hlc.wall, changeSet.hlc.logic, changeSet.origin, row.fence };
            if (row.origin != 0)
                base.node = row.origin;
            if (row.hlc.wall != 0) {
                base.wall = row.hlc.wall;
                base.logic = row.hlc.logic;
            }

            if (row.kind == ChangeKind::Delete || row.kind == ChangeKind::Clear) {
                auto written = writeCellVersion(conn, row.table, row.key, -1, base);
                if (!written.has_value())
                    return ll::forwardError(written.error());
                continue;
            }

            for (std::size_t i = 0; i < row.cells.size(); ++i) {
                auto version = i < row.versions.size() ? row.versions[i] : base;
                auto written = writeCellVersion(conn, row.table, row.key, row.cells[i].key, version);
                if (!written.has_value())
                    return ll::forwardError(written.error());
            }
        }

        return {};
    }


    ll::Expected<CellVersionMap> listCellVersions(BlockStore& store, std::string_view table) {
        BlockProp param{ 0, PayloadType::Text, 0, 0.0, std::string(table) };
        CellVersionMap out;
        auto result = store.withQuery(
            "syncCellVersionList",
            "SELECT key,col,wall,logic,node,fence FROM _sync_cells WHERE tbl=?",
            std::span<const BlockProp>(&param, 1),
            [&](SQLite::Statement& statement) {
                CellVersion version;
                version.wall = statement.getColumn(2).getInt64();
                version.logic = static_cast<std::uint32_t>(statement.getColumn(3).getInt64());
                version.node = static_cast<NodeId>(statement.getColumn(4).getInt64());
                version.fence = static_cast<std::uint64_t>(statement.getColumn(5).getInt64());
                out[statement.getColumn(0).getString()].emplace_back(
                    static_cast<std::int32_t>(statement.getColumn(1).getInt64()), version
                );
            }
        );
        if (!result.has_value())
            return ll::forwardError(result.error());
        return out;
    }

    ll::Expected<CellVersionMap> readCellVersionsBatch(
        SQLiteConnection& conn, std::string_view table, std::span<const std::string> keys
    ) {
        CellVersionMap out;
        if (keys.empty())
            return out;
        auto stmt = conn.statements().ensure("syncCellVersionsBatchConn", cellVersionBatchSql());
        if (!stmt)
            return ll::makeStringError("prepare statement 'syncCellVersionsBatchConn' failed");
        for (std::size_t offset = 0; offset < keys.size(); offset += kCellVersionChunk) {
            std::size_t count = keys.size() - offset;
            if (count > kCellVersionChunk)
                count = kCellVersionChunk;
            stmt->reset();
            stmt->clearBindings();
            stmt->bind(1, std::string(table));
            for (std::size_t i = 0; i < kCellVersionChunk; ++i)
                stmt->bind(
                    static_cast<int>(i + 2),
                    keys[offset + (i < count ? i : count - 1)]
                );
            int rc = 0;
            while ((rc = stmt->tryExecuteStep()) == SQLITE_ROW) {
                std::string key = stmt->getColumn(0).getString();
                CellVersion version;
                version.wall = stmt->getColumn(2).getInt64();
                version.logic = static_cast<std::uint32_t>(stmt->getColumn(3).getInt64());
                version.node = static_cast<NodeId>(stmt->getColumn(4).getInt64());
                version.fence = static_cast<std::uint64_t>(stmt->getColumn(5).getInt64());
                out[key].emplace_back(
                    static_cast<std::int32_t>(stmt->getColumn(1).getInt64()), version
                );
            }
            if (rc != SQLITE_DONE) {
                stmt->reset();
                return ll::makeStringError(std::string(conn.database().getErrorMsg()));
            }
        }
        return out;
    }

    ll::Expected<CellVersionMap> readCellVersionsBatch(
        BlockStore& store, std::string_view table, std::span<const std::string> keys
    ) {
        CellVersionMap out;
        if (keys.empty())
            return out;
        auto const& sql = cellVersionBatchSql();
        for (std::size_t offset = 0; offset < keys.size(); offset += kCellVersionChunk) {
            std::size_t count = keys.size() - offset;
            if (count > kCellVersionChunk)
                count = kCellVersionChunk;
            std::vector<BlockProp> params;
            params.reserve(kCellVersionChunk + 1);
            params.push_back(BlockProp{ 0, PayloadType::Text, 0, 0.0, std::string(table) });
            for (std::size_t i = 0; i < kCellVersionChunk; ++i)
                params.push_back(BlockProp{
                    0, PayloadType::Text, 0, 0.0,
                    keys[offset + (i < count ? i : count - 1)]
                });
            auto result = store.withQuery(
                "syncCellVersionsBatchStore",
                sql,
                params,
                [&](SQLite::Statement& statement) {
                    std::string key = statement.getColumn(0).getString();
                    CellVersion version;
                    version.wall = statement.getColumn(2).getInt64();
                    version.logic = static_cast<std::uint32_t>(statement.getColumn(3).getInt64());
                    version.node = static_cast<NodeId>(statement.getColumn(4).getInt64());
                    version.fence = static_cast<std::uint64_t>(statement.getColumn(5).getInt64());
                    out[key].emplace_back(
                        static_cast<std::int32_t>(statement.getColumn(1).getInt64()), version
                    );
                }
            );
            if (!result.has_value())
                return ll::forwardError(result.error());
        }
        return out;
    }

    ll::Expected<std::vector<std::pair<std::string, CellVersion>>> listTombstones(
        BlockStore& store, std::string_view table
    ) {
        BlockProp param{ 0, PayloadType::Text, 0, 0.0, std::string(table) };
        std::vector<std::pair<std::string, CellVersion>> out;
        auto result = store.withQuery(
            "syncTombstoneList",
            "SELECT key,wall,logic,node,fence FROM _sync_cells WHERE tbl=? AND col=-1 ORDER BY key",
            std::span<const BlockProp>(&param, 1),
            [&](SQLite::Statement& statement) {
                CellVersion version;
                version.wall = statement.getColumn(1).getInt64();
                version.logic = static_cast<std::uint32_t>(statement.getColumn(2).getInt64());
                version.node = static_cast<NodeId>(statement.getColumn(3).getInt64());
                version.fence = static_cast<std::uint64_t>(statement.getColumn(4).getInt64());
                out.emplace_back(statement.getColumn(0).getString(), version);
            }
        );
        if (!result.has_value())
            return ll::forwardError(result.error());
        return out;
    }

    ll::Expected<std::optional<std::string>> readState(BlockStore& store, std::string_view key) {
        BlockProp param{ 0, PayloadType::Text, 0, 0.0, std::string(key) };
        std::optional<std::string> out;
        auto result = store.withQuery(
            "syncStateGet",
            "SELECT value FROM _sync_state WHERE key=?",
            std::span<const BlockProp>(&param, 1),
            [&](SQLite::Statement& statement) {
                if (!statement.getColumn(0).isNull())
                    out = statement.getColumn(0).getString();
            }
        );
        if (!result.has_value())
            return ll::forwardError(result.error());
        return out;
    }

    ll::Expected<void> writeState(SQLiteConnection& conn, std::string_view key, std::string_view value) {
        return execPrepared(
            conn,
            "syncStateUpsert",
            "INSERT INTO _sync_state(key,value) VALUES(?,?)"
            " ON CONFLICT(key) DO UPDATE SET value=excluded.value",
            { textParam(key), textParam(value) }
        );
    }

    ll::Expected<std::optional<Hlc>> loadHlc(BlockStore& store) {
        auto value = readState(store, "hlc");
        if (!value.has_value())
            return ll::forwardError(value.error());
        if (!value->has_value() || value->value().empty())
            return std::optional<Hlc>{};

        return std::optional<Hlc>{ parseVersionText(**value) };
    }

    ll::Expected<void> saveHlc(SQLiteConnection& conn, Hlc hlc) {
        auto text = versionText(hlc);
        return writeState(conn, "hlc", text);
    }

    ll::Expected<Seq> readApplied(BlockStore& store, OriginId origin) {
        BlockProp param{ 0, PayloadType::Int, static_cast<std::int64_t>(origin), 0.0, {} };
        Seq seq = 0;
        auto result = store.withQuery(
            "syncAppliedGet",
            "SELECT seq FROM _sync_applied WHERE origin=?",
            std::span<const BlockProp>(&param, 1),
            [&](SQLite::Statement& statement) {
                seq = static_cast<Seq>(statement.getColumn(0).getInt64());
            }
        );
        if (!result.has_value())
            return ll::forwardError(result.error());
        return seq;
    }

    ll::Expected<std::vector<std::pair<OriginId, Seq>>> listApplied(BlockStore& store) {
        std::vector<std::pair<OriginId, Seq>> out;
        auto result = store.withQuery(
            "syncAppliedList",
            "SELECT origin,seq FROM _sync_applied",
            std::span<const BlockProp>(),
            [&](SQLite::Statement& statement) {
                out.emplace_back(
                    static_cast<OriginId>(statement.getColumn(0).getInt64()),
                    static_cast<Seq>(statement.getColumn(1).getInt64())
                );
            }
        );
        if (!result.has_value())
            return ll::forwardError(result.error());
        return out;
    }

    ll::Expected<void> writeApplied(SQLiteConnection& conn, OriginId origin, Seq seq) {
        return execPrepared(
            conn,
            "syncAppliedUpsert",
            "INSERT INTO _sync_applied(origin,seq) VALUES(?,?)"
            " ON CONFLICT(origin) DO UPDATE SET seq=MAX(seq, excluded.seq)",
            {
                intParam(static_cast<std::int64_t>(origin)),
                intParam(static_cast<std::int64_t>(seq))
            }
        );
    }

    ll::Expected<std::vector<ChangeSet>> readJournal(
        BlockStore& store, OriginId origin, Seq fromSeq, Seq toSeq, std::size_t limit
    ) {
        BlockProp params[] = {
            { 0, PayloadType::Int, static_cast<std::int64_t>(origin), 0.0, {} },
            { 0, PayloadType::Int, static_cast<std::int64_t>(fromSeq), 0.0, {} },
            { 0, PayloadType::Int, static_cast<std::int64_t>(toSeq), 0.0, {} },
            { 0, PayloadType::Int, static_cast<std::int64_t>(limit), 0.0, {} }
        };

        std::vector<ChangeSet> out;
        std::string error;
        auto result = store.withQuery(
            "syncJournalRange",
            "SELECT payload FROM _sync_journal"
            " WHERE origin=? AND seq>=? AND seq<=? ORDER BY seq LIMIT ?",
            params,
            [&](SQLite::Statement& statement) {
                if (!error.empty())
                    return;
                auto const& blob = statement.getColumn(0);
                auto size = static_cast<std::size_t>(blob.getBytes());
                auto const* data = static_cast<char const*>(blob.getBlob());
                if (!data && size != 0) {
                    error = "journal payload is null";
                    return;
                }
                auto decoded = decodeChangeSet(std::string_view(data ? data : "", size));
                if (!decoded.has_value()) {
                    error = decoded.error().message();
                    return;
                }
                out.push_back(std::move(*decoded));
            }
        );
        if (!result.has_value())
            return ll::forwardError(result.error());
        if (!error.empty())
            return ll::makeStringError(std::move(error));

        return out;
    }

    ll::Expected<std::vector<JournalExtent>> journalExtents(BlockStore& store) {
        std::vector<JournalExtent> out;
        auto result = store.withQuery(
            "syncJournalExtents",
            "SELECT origin,MIN(seq),MAX(seq) FROM _sync_journal GROUP BY origin",
            std::span<const BlockProp>(),
            [&](SQLite::Statement& statement) {
                JournalExtent extent;
                extent.origin = static_cast<OriginId>(statement.getColumn(0).getInt64());
                extent.minSeq = static_cast<Seq>(statement.getColumn(1).getInt64());
                extent.maxSeq = static_cast<Seq>(statement.getColumn(2).getInt64());
                out.push_back(extent);
            }
        );
        if (!result.has_value())
            return ll::forwardError(result.error());

        auto floors = readCompactionFloors(store);
        if (!floors.has_value())
            return ll::forwardError(floors.error());
        for (auto const& floor : floors.value()) {
            bool matched = false;
            for (auto& extent : out) {
                if (extent.origin != floor.origin)
                    continue;
                extent.floorSeq = floor.seq;
                extent.floorHlc = floor.hlc;
                matched = true;
                break;
            }
            if (!matched) {
                JournalExtent extent;
                extent.origin = floor.origin;
                extent.floorSeq = floor.seq;
                extent.floorHlc = floor.hlc;
                out.push_back(extent);
            }
        }

        return out;
    }

    ll::Expected<std::optional<JournalExtent>> journalExtentFor(
        BlockStore& store, OriginId origin
    ) {
        std::optional<JournalExtent> out;
        BlockProp param{ 0, PayloadType::Int, static_cast<std::int64_t>(origin), 0.0, {} };
        auto result = store.withQuery(
            "syncJournalExtentFor",
            "SELECT MIN(seq),MAX(seq) FROM _sync_journal WHERE origin=?",
            std::span<const BlockProp>(&param, 1),
            [&](SQLite::Statement& statement) {
                if (statement.getColumn(0).isNull() || statement.getColumn(1).isNull())
                    return;
                JournalExtent extent;
                extent.origin = origin;
                extent.minSeq = static_cast<Seq>(statement.getColumn(0).getInt64());
                extent.maxSeq = static_cast<Seq>(statement.getColumn(1).getInt64());
                out = extent;
            }
        );
        if (!result.has_value())
            return ll::forwardError(result.error());

        auto floor = readCompactionFloor(store, origin);
        if (!floor.has_value())
            return ll::forwardError(floor.error());
        if (floor->has_value()) {
            if (!out.has_value()) {
                JournalExtent extent;
                extent.origin = origin;
                out = extent;
            }
            out->floorSeq = floor->value().seq;
            out->floorHlc = floor->value().hlc;
        }
        return out;
    }

    ll::Expected<Seq> journalCountCutoff(
        BlockStore& store, OriginId origin, std::size_t keep
    ) {
        BlockProp params[] = {
            { 0, PayloadType::Int, static_cast<std::int64_t>(origin), 0.0, {} },
            { 0, PayloadType::Int, static_cast<std::int64_t>(keep), 0.0, {} }
        };
        Seq out = 0;
        auto result = store.withQuery(
            "syncJournalCountCutoff",
            "SELECT seq FROM _sync_journal WHERE origin=? ORDER BY seq DESC LIMIT 1 OFFSET ?",
            params,
            [&](SQLite::Statement& statement) {
                out = static_cast<Seq>(statement.getColumn(0).getInt64());
            }
        );
        if (!result.has_value())
            return ll::forwardError(result.error());
        return out;
    }

    ll::Expected<Seq> journalWallCutoff(
        BlockStore& store, OriginId origin, std::int64_t wallCutoff
    ) {
        BlockProp params[] = {
            { 0, PayloadType::Int, static_cast<std::int64_t>(origin), 0.0, {} },
            { 0, PayloadType::Int, wallCutoff, 0.0, {} }
        };
        Seq out = 0;
        auto result = store.withQuery(
            "syncJournalWallCutoff",
            "SELECT COALESCE(MAX(seq),0) FROM _sync_journal WHERE origin=? AND hlc_wall<?",
            params,
            [&](SQLite::Statement& statement) {
                out = static_cast<Seq>(statement.getColumn(0).getInt64());
            }
        );
        if (!result.has_value())
            return ll::forwardError(result.error());
        return out;
    }

    ll::Expected<std::optional<CompactionFloor>> trimJournal(
        SQLiteConnection& conn, OriginId origin, Seq upTo
    ) {
        auto existing = floorOnConn(conn, origin);
        if (!existing.has_value())
            return ll::forwardError(existing.error());
        if (existing->has_value() && (*existing)->seq >= upTo)
            return std::optional<CompactionFloor>{};

        auto stmt = conn.statements().ensure(
            "syncJournalLastBefore",
            "SELECT seq,hlc_wall,hlc_logic FROM _sync_journal"
            " WHERE origin=? AND seq<=? ORDER BY seq DESC LIMIT 1"
        );
        if (!stmt)
            return ll::makeStringError("prepare statement 'syncJournalLastBefore' failed");

        stmt->reset();
        stmt->bind(1, static_cast<std::int64_t>(origin));
        stmt->bind(2, static_cast<std::int64_t>(upTo));
        Seq floorSeq = 0;
        Hlc floorHlc{};
        int rc = stmt->tryExecuteStep();
        if (rc == SQLITE_ROW) {
            floorSeq = static_cast<Seq>(stmt->getColumn(0).getInt64());
            floorHlc.wall = stmt->getColumn(1).getInt64();
            floorHlc.logic = static_cast<std::uint32_t>(stmt->getColumn(2).getInt64());
        }
        stmt->reset();
        if (rc != SQLITE_ROW && rc != SQLITE_DONE)
            return ll::makeStringError(std::string(conn.database().getErrorMsg()));
        if (rc != SQLITE_ROW)
            return std::optional<CompactionFloor>{};
        if (existing->has_value() && (*existing)->seq >= floorSeq)
            return std::optional<CompactionFloor>{};

        auto removed = execPrepared(
            conn,
            "syncJournalTrim",
            "DELETE FROM _sync_journal WHERE origin=? AND seq<=?",
            {
                intParam(static_cast<std::int64_t>(origin)),
                intParam(static_cast<std::int64_t>(floorSeq))
            }
        );
        if (!removed.has_value())
            return ll::forwardError(removed.error());

        auto written = writeCompactionFloor(conn, origin, floorSeq, floorHlc);
        if (!written.has_value())
            return ll::forwardError(written.error());

        CompactionFloor floor;
        floor.origin = origin;
        floor.seq = floorSeq;
        floor.hlc = floorHlc;
        return std::optional<CompactionFloor>{floor};
    }

    ll::Expected<std::vector<CompactionFloor>> readCompactionFloors(BlockStore& store) {
        std::vector<CompactionFloor> out;
        auto result = store.withQuery(
            "syncCompactionFloorList",
            "SELECT origin,seq,wall,logic FROM _sync_compaction",
            std::span<const BlockProp>(),
            [&](SQLite::Statement& statement) {
                CompactionFloor floor;
                floor.origin = static_cast<OriginId>(statement.getColumn(0).getInt64());
                floor.seq = static_cast<Seq>(statement.getColumn(1).getInt64());
                floor.hlc.wall = statement.getColumn(2).getInt64();
                floor.hlc.logic = static_cast<std::uint32_t>(statement.getColumn(3).getInt64());
                out.push_back(floor);
            }
        );
        if (!result.has_value())
            return ll::forwardError(result.error());
        return out;
    }

    ll::Expected<std::optional<CompactionFloor>> readCompactionFloor(
        BlockStore& store, OriginId origin
    ) {
        BlockProp param{ 0, PayloadType::Int, static_cast<std::int64_t>(origin), 0.0, {} };
        std::optional<CompactionFloor> out;
        auto result = store.withQuery(
            "syncCompactionFloorGet",
            "SELECT seq,wall,logic FROM _sync_compaction WHERE origin=?",
            std::span<const BlockProp>(&param, 1),
            [&](SQLite::Statement& statement) {
                CompactionFloor floor;
                floor.origin = origin;
                floor.seq = static_cast<Seq>(statement.getColumn(0).getInt64());
                floor.hlc.wall = statement.getColumn(1).getInt64();
                floor.hlc.logic = static_cast<std::uint32_t>(statement.getColumn(2).getInt64());
                out = floor;
            }
        );
        if (!result.has_value())
            return ll::forwardError(result.error());
        return out;
    }

    ll::Expected<void> writeCompactionFloor(
        SQLiteConnection& conn, OriginId origin, Seq seq, Hlc hlc
    ) {
        return execPrepared(
            conn,
            "syncCompactionFloorUpsert",
            "INSERT INTO _sync_compaction(tbl,origin,seq,wall,logic) VALUES('',?,?,?,?)"
            " ON CONFLICT(origin) DO UPDATE SET seq=excluded.seq,wall=excluded.wall,logic=excluded.logic"
            " WHERE excluded.seq > _sync_compaction.seq",
            {
                intParam(static_cast<std::int64_t>(origin)),
                intParam(static_cast<std::int64_t>(seq)),
                intParam(hlc.wall),
                intParam(static_cast<std::int64_t>(hlc.logic))
            }
        );
    }

    ll::Expected<void> writeSchema(BlockStore& store, TableSchema const& schema) {
        auto encoded = encodeTableSchema(schema);
        if (!encoded.has_value())
            return ll::forwardError(encoded.error());

        auto fingerprint = schema.fingerprint();
        BlockProp params[] = {
            { 0, PayloadType::Text, 0, 0.0, schema.name },
            { 0, PayloadType::Text, 0, 0.0, fingerprint },
            { 0, PayloadType::Blob, 0, 0.0, *encoded }
        };

        auto result = store.execCells(
            "syncSchemaUpsert",
            "INSERT OR REPLACE INTO _sync_schema(tbl,fingerprint,descriptor) VALUES(?,?,?)",
            params
        );
        if (!result.has_value())
            return ll::makeStringError(result.error().message());

        return {};
    }

    ll::Expected<std::optional<TableSchema>> readSchema(BlockStore& store, std::string_view table) {
        BlockProp param{ 0, PayloadType::Text, 0, 0.0, std::string(table) };
        std::optional<TableSchema> out;
        std::string error;
        auto result = store.withQuery(
            "syncSchemaGet",
            "SELECT descriptor FROM _sync_schema WHERE tbl=?",
            std::span<const BlockProp>(&param, 1),
            [&](SQLite::Statement& statement) {
                if (statement.getColumn(0).isNull())
                    return;
                auto const& blob = statement.getColumn(0);
                auto const* data = static_cast<char const*>(blob.getBlob());
                auto size = static_cast<std::size_t>(blob.getBytes());
                auto decoded = decodeTableSchema(
                    std::string_view(data ? data : "", size)
                );
                if (!decoded.has_value()) {
                    error = decoded.error().message();
                    return;
                }
                out = std::move(*decoded);
            }
        );
        if (!result.has_value())
            return ll::forwardError(result.error());
        if (!error.empty())
            return ll::makeStringError(std::move(error));

        return out;
    }

    ll::Expected<std::vector<TableSchema>> listSchemas(BlockStore& store) {
        std::vector<TableSchema> out;
        std::string error;
        auto result = store.withQuery(
            "syncSchemaList",
            "SELECT descriptor FROM _sync_schema",
            std::span<const BlockProp>(),
            [&](SQLite::Statement& statement) {
                if (!error.empty())
                    return;
                auto const& blob = statement.getColumn(0);
                auto const* data = static_cast<char const*>(blob.getBlob());
                auto size = static_cast<std::size_t>(blob.getBytes());
                auto decoded = decodeTableSchema(
                    std::string_view(data ? data : "", size)
                );
                if (!decoded.has_value()) {
                    error = decoded.error().message();
                    return;
                }
                out.push_back(std::move(*decoded));
            }
        );
        if (!result.has_value())
            return ll::forwardError(result.error());
        if (!error.empty())
            return ll::makeStringError(std::move(error));

        return out;
    }
}
