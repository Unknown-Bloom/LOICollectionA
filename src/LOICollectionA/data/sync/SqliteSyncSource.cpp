#include <algorithm>
#include <charconv>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <sqlite3.h>

#include <SQLiteCpp/SQLiteCpp.h>

#include "LOICollectionA/data/sqlite/block/BlockStore.h"
#include "LOICollectionA/data/sqlite/block/TypedTable.h"
#include "LOICollectionA/data/sqlite/block/WriteBatch.h"
#include "LOICollectionA/data/sqlite/connection/ConnectionPool.h"
#include "LOICollectionA/data/sqlite/connection/PreparedStatements.h"

#include "LOICollectionA/data/sync/IdentityStore.h"
#include "LOICollectionA/data/sync/SqliteSyncSource.h"
#include "LOICollectionA/data/sync/SyncBatch.h"
#include "LOICollectionA/data/sync/SyncCapture.h"
#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncJournal.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"

namespace LOICollection::data::sync::source {
    namespace detail {
        CellAffinity cellAffinity(ColumnAffinity affinity) {
            switch (affinity) {
                case ColumnAffinity::Integer: return CellAffinity::Integer;
                case ColumnAffinity::Real: return CellAffinity::Real;
                case ColumnAffinity::Blob: return CellAffinity::Blob;
                default: return CellAffinity::Text;
            }
        }

        ColumnAffinity columnAffinity(std::size_t slot, TableSchema const& schema) {
            return slot < schema.columns.size() ? schema.columns[slot].affinity : ColumnAffinity::Text;
        }

        BlockProp intCell(PropKey key, std::int64_t value) {
            BlockProp cell;
            cell.key = key;
            cell.type = PayloadType::Int;
            cell.intValue = value;
            return cell;
        }

        BlockProp normalizeCell(BlockProp const& cell, ColumnAffinity affinity) {
            BlockProp out;
            out.key = cell.key;
            switch (affinity) {
                case ColumnAffinity::Integer: {
                    out.type = PayloadType::Int;
                    if (cell.type == PayloadType::Int) {
                        out.intValue = cell.intValue;
                        return out;
                    }
                    if (cell.type == PayloadType::Double) {
                        out.intValue = static_cast<std::int64_t>(cell.realValue);
                        return out;
                    }
                    auto const& text = cell.textValue;
                    std::int64_t value = 0;
                    auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
                    out.intValue = (ec == std::errc() && ptr == text.data() + text.size()) ? value : 0;
                    return out;
                }
                case ColumnAffinity::Real: {
                    out.type = PayloadType::Double;
                    if (cell.type == PayloadType::Double) {
                        out.realValue = cell.realValue;
                        return out;
                    }
                    if (cell.type == PayloadType::Int) {
                        out.realValue = static_cast<double>(cell.intValue);
                        return out;
                    }
                    auto const& text = cell.textValue;
                    double value = 0.0;
                    auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
                    out.realValue = (ec == std::errc() && ptr == text.data() + text.size()) ? value : 0.0;
                    return out;
                }
                case ColumnAffinity::Blob:
                    out.type = PayloadType::Blob;
                    out.textValue = cell.type == PayloadType::Blob ? cell.textValue : cellToString(cell);
                    return out;
                default:
                    out.type = PayloadType::Text;
                    out.textValue = cell.type == PayloadType::Text ? cell.textValue : cellToString(cell);
                    return out;
            }
        }

        BlockProp textCell(PropKey key, std::string value) {
            BlockProp cell;
            cell.key = key;
            cell.type = PayloadType::Text;
            cell.textValue = std::move(value);
            return cell;
        }

        std::string quoteIdent(std::string_view name) {
            std::string out;
            out.reserve(name.size() + 2);
            out.push_back('"');
            for (char c : name) {
                if (c == '"')
                    out.push_back('"');
                out.push_back(c);
            }
            out.push_back('"');
            return out;
        }

        std::string sideTableOf(BlockId root) {
            return "col_" + std::to_string(root);
        }

        bool wins(CellVersion incoming, std::optional<CellVersion> const& existing) noexcept {
            return !existing.has_value() || *existing < incoming;
        }

        std::optional<CellVersion> findVersion(
            std::vector<std::pair<std::int32_t, CellVersion>> const& versions, std::int32_t slot
        ) {
            for (auto const& [col, version] : versions)
                if (col == slot)
                    return version;
            return {};
        }

        void rememberVersion(
            std::vector<std::pair<std::int32_t, CellVersion>>& versions,
            std::int32_t slot, CellVersion const& version
        ) {
            for (auto& [col, existing] : versions) {
                if (col == slot) {
                    existing = version;
                    return;
                }
            }
            versions.emplace_back(slot, version);
        }

        std::optional<Hlc> retentionHlcOf(DatasetState& dataset) {
            if (!dataset.store)
                return std::nullopt;
            auto floors = journal::readCompactionFloors(*dataset.store);
            if (!floors.has_value() || floors->empty())
                return std::nullopt;
            auto applied = journal::listApplied(*dataset.store);
            if (!applied.has_value())
                return std::nullopt;
            auto extents = journal::journalExtents(*dataset.store);
            if (!extents.has_value())
                return std::nullopt;

            std::vector<OriginId> origins;
            auto collect = [&](OriginId origin) {
                if (origin == 0)
                    return;
                if (std::find(origins.begin(), origins.end(), origin) == origins.end())
                    origins.push_back(origin);
            };
            for (auto const& [origin, seq] : applied.value()) {
                (void)seq;
                collect(origin);
            }
            for (auto const& extent : extents.value())
                collect(extent.origin);
            for (auto const& floor : floors.value())
                collect(floor.origin);
            if (origins.empty())
                return std::nullopt;

            std::optional<Hlc> retention;
            for (OriginId origin : origins) {
                bool found = false;
                for (auto const& floor : floors.value()) {
                    if (floor.origin != origin)
                        continue;
                    found = true;
                    if (!retention.has_value()
                        || Hlc{ floor.hlc.wall, floor.hlc.logic }
                            < Hlc{ retention->wall, retention->logic }) {
                        retention = Hlc{ floor.hlc.wall, floor.hlc.logic };
                    }
                    break;
                }
                if (!found)
                    return std::nullopt;
            }
            return retention;
        }

        ll::Expected<std::optional<BlockId>> findRowId(
            SQLiteConnection& conn, BlockId parent, std::string_view name
        ) {
            auto stmt = conn.statements().get("getIdByName");
            if (!stmt)
                return ll::makeStringError("prepare statement 'getIdByName' failed");

            stmt->reset();
            stmt->bind(1, static_cast<std::int64_t>(parent));
            stmt->bind(2, std::string(name));

            std::optional<BlockId> out;
            int rc = stmt->tryExecuteStep();
            if (rc == SQLITE_ROW)
                out = static_cast<BlockId>(stmt->getColumn(0).getInt64());
            stmt->reset();
            if (rc != SQLITE_ROW && rc != SQLITE_DONE)
                return ll::makeStringError(std::string(conn.database().getErrorMsg()));

            return out;
        }

        std::string timeFoldRootName(std::string_view table) {
            return std::string(timeFoldName(table));
        }

        struct TimeFoldColumns {
            PropKey bucket = 0;
            PropKey count = 0;
            PropKey sum = 0;
            PropKey min = 0;
            PropKey max = 0;
        };

        ll::Expected<TimeFoldColumns> timeFoldColumns(BlockStore& store) {
            TimeFoldColumns keys;
            auto bucket = store.intern("tf.bucket");
            if (!bucket.has_value())
                return ll::forwardError(bucket.error());
            auto count = store.intern("tf.count");
            if (!count.has_value())
                return ll::forwardError(count.error());
            auto sum = store.intern("tf.sum");
            if (!sum.has_value())
                return ll::forwardError(sum.error());
            auto min = store.intern("tf.min");
            if (!min.has_value())
                return ll::forwardError(min.error());
            auto max = store.intern("tf.max");
            if (!max.has_value())
                return ll::forwardError(max.error());
            keys.bucket = bucket.value();
            keys.count = count.value();
            keys.sum = sum.value();
            keys.min = min.value();
            keys.max = max.value();
            return keys;
        }

        TableSchema timeFoldSchema(std::string_view dataset, std::string_view table) {
            TableSchema schema;
            schema.dataset = std::string(dataset);
            schema.name = std::string(table);
            schema.version = 1;
            schema.typeName = "TimeFold";
            schema.mode = 0;
            schema.columns = {
                ColumnSchema{ "bucket", ColumnAffinity::Integer, false },
                ColumnSchema{ "count", ColumnAffinity::Integer, false },
                ColumnSchema{ "sum", ColumnAffinity::Integer, false },
                ColumnSchema{ "min", ColumnAffinity::Integer, false },
                ColumnSchema{ "max", ColumnAffinity::Integer, false }
            };
            return schema;
        }

        LOICollection::data::detail::TypedTableCore::Spec specOf(TableSchema const& schema) {
            LOICollection::data::detail::TypedTableCore::Spec spec;
            spec.name = schema.name;
            spec.version = schema.version;
            spec.typeName = schema.typeName;
            if (schema.mode == 1 && spec.typeName.ends_with("#id"))
                spec.typeName.resize(spec.typeName.size() - 3);
            spec.mode = schema.mode == 1 ? TypedRowMode::Identity : TypedRowMode::Named;
            spec.columns.reserve(schema.columns.size());
            for (auto const& column : schema.columns)
                spec.columns.push_back(LOICollection::data::detail::TypedTableCore::Column{
                    column.name, cellAffinity(column.affinity), column.indexed
                });
            return spec;
        }

        ll::Expected<TableSchema> schemaFor(DatasetState& dataset, std::string_view table) {
            if (isTimeFoldTable(table))
                return timeFoldSchema(dataset.name, table);

            auto& runtime = *dataset.store->syncRuntime();
            if (auto schema = runtime.findTableSchema(dataset.name, table); schema.has_value())
                return *schema;

            auto stored = journal::readSchema(*dataset.store, table);
            if (!stored.has_value())
                return ll::forwardError(stored.error());
            if (!stored->has_value())
                return ll::makeStringError("unknown sync table: " + std::string(table));
            return **stored;
        }

        ll::Expected<TableEntry> ensureTable(DatasetState& dataset, std::string const& table) {
            {
                std::lock_guard lock(dataset.mutex);
                auto it = dataset.tables.find(table);
                if (it != dataset.tables.end())
                    return it->second;
            }

            auto schema = schemaFor(dataset, table);
            if (!schema.has_value())
                return ll::forwardError(schema.error());

            if (schema->timeFold()) {
                TableEntry entry;
                entry.schema = *schema;
                entry.timeFold = true;
                auto stored = journal::writeSchema(*dataset.store, *schema);
                if (!stored.has_value())
                    return ll::forwardError(stored.error());
                std::lock_guard lock(dataset.mutex);
                auto& slot = dataset.tables[table];
                slot = entry;
                return slot;
            }

            auto core = LOICollection::data::detail::TypedTableCore::open(*dataset.store, specOf(*schema));
            if (!core.has_value())
                return ll::forwardError(core.error());

            TableEntry entry;
            entry.schema = *schema;
            entry.core = std::move(*core);
            entry.timeFold = false;
            {
                std::lock_guard lock(dataset.mutex);
                auto& slot = dataset.tables[table];
                if (slot.schema.name.empty())
                    slot = entry;
                return slot;
            }
        }

        std::string resolvePhysicalKey(BlockStore& store, TableSchema const& schema, std::string_view key) {
            if (!schema.rowXuidSlot().has_value())
                return std::string(key);

            auto& runtime = *store.syncRuntime();
            if (key.starts_with("x:")) {
                if (auto xuid = IdentityStore::xuidFromCanonical(key); xuid.has_value()) {
                    if (auto local = runtime.identities().localUuidOf(*xuid); local.has_value())
                        return *local;
                }
                return std::string(key);
            }

            if (key.starts_with("l:")) {
                auto separator = key.find(':', 2);
                if (separator != std::string_view::npos) {
                    NodeId node = 0;
                    auto digits = key.substr(2, separator - 2);
                    auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), node);
                    if (ec == std::errc() && ptr == digits.data() + digits.size()
                        && node == runtime.config().nodeId)
                        return std::string(key.substr(separator + 1));
                }
                return std::string(key);
            }

            return std::string(key);
        }

        ll::Expected<BlockId> ensureFoldRoot(BlockStore& store, std::string_view foldName) {
            auto existing = store.idOf(0, foldName);
            if (!existing.has_value())
                return ll::forwardError(existing.error());
            if (existing->has_value())
                return **existing;

            auto created = store.createBlock(0, 0, foldName);
            if (!created.has_value())
                return ll::forwardError(created.error());
            return created.value();
        }

        ll::Expected<void> clearSideRow(WriteBatch& batch, std::string const& side, BlockId id) {
            BlockProp param = intCell(0, id);
            auto removed = batch.execCellsUntracked(
                "syncSideDelete:" + side,
                "DELETE FROM " + quoteIdent(side) + " WHERE id=?",
                std::span<const BlockProp>(&param, 1)
            );
            if (!removed.has_value())
                return ll::forwardError(removed.error());
            return {};
        }

        ll::Expected<std::size_t> gcCells(DatasetState& dataset) {
            if (!dataset.store)
                return std::size_t{ 0 };
            auto retention = retentionHlcOf(dataset);
            if (!retention.has_value())
                return std::size_t{ 0 };

            struct StoredCell {
                std::string table;
                std::string key;
                std::int32_t col = 0;
                Hlc hlc{};
            };
            std::vector<StoredCell> cells;
            auto queried = dataset.store->withQuery(
                "syncCellGcScan",
                "SELECT tbl,key,col,wall,logic FROM _sync_cells",
                std::span<const BlockProp>(),
                [&](SQLite::Statement& statement) {
                    StoredCell cell;
                    cell.table = statement.getColumn(0).getString();
                    cell.key = statement.getColumn(1).getString();
                    cell.col = static_cast<std::int32_t>(statement.getColumn(2).getInt64());
                    cell.hlc.wall = statement.getColumn(3).getInt64();
                    cell.hlc.logic = static_cast<std::uint32_t>(statement.getColumn(4).getInt64());
                    cells.push_back(std::move(cell));
                }
            );
            if (!queried.has_value())
                return ll::forwardError(queried.error());

            std::vector<StoredCell> doomed;
            std::unordered_map<std::string, std::optional<TableEntry>> tableCache;
            for (auto const& cell : cells) {
                if (Hlc{ retention->wall, retention->logic }
                    < Hlc{ cell.hlc.wall, cell.hlc.logic }) {
                    continue;
                }

                auto& cached = tableCache[cell.table];
                if (!cached.has_value()) {
                    auto entry = ensureTable(dataset, cell.table);
                    if (entry.has_value())
                        cached = *entry;
                    else
                        cached = TableEntry{};
                }
                auto const& entry = *cached;
                bool knownTable = !entry.schema.name.empty();
                bool columnValid = true;
                bool rowExists = false;
                if (knownTable) {
                    if (cell.col >= 0) {
                        auto slot = static_cast<std::size_t>(cell.col);
                        columnValid = slot < entry.schema.columns.size();
                    }
                    if (entry.timeFold) {
                        auto root = dataset.store->idOf(0, timeFoldRootName(cell.table));
                        if (root.has_value() && root->has_value()) {
                            auto id = dataset.store->idOf(**root, cell.key);
                            if (id.has_value() && id->has_value()) {
                                auto state = dataset.store->stateOf(**id);
                                if (state.has_value() && *state != BlockLifecycle::Deleted)
                                    rowExists = true;
                            }
                        }
                    } else if (entry.core.has_value()) {
                        auto core = *entry.core;
                        std::string physical = resolvePhysicalKey(*dataset.store, entry.schema, cell.key);
                        auto id = dataset.store->idOf(core.root(), physical);
                        if (id.has_value() && id->has_value()) {
                            auto state = dataset.store->stateOf(**id);
                            if (state.has_value() && *state != BlockLifecycle::Deleted)
                                rowExists = true;
                        }
                    }
                } else {
                    columnValid = false;
                }

                bool reclaimable = rowExists ? !columnValid : true;
                if (reclaimable)
                    doomed.push_back(cell);
            }
            if (doomed.empty())
                return std::size_t{ 0 };

            auto batch = WriteBatch::begin(*dataset.store);
            if (!batch.has_value())
                return ll::forwardError(batch.error());
            auto& conn = (*batch)->connection();
            auto stmt = conn.statements().ensure(
                "syncCellDelete",
                "DELETE FROM _sync_cells WHERE tbl=? AND key=? AND col=?"
            );
            if (!stmt) {
                (void)(*batch)->rollback();
                return ll::makeStringError("prepare statement 'syncCellDelete' failed");
            }
            for (auto const& cell : doomed) {
                stmt->reset();
                stmt->bind(1, cell.table);
                stmt->bind(2, cell.key);
                stmt->bind(3, static_cast<std::int64_t>(cell.col));
                int rc = stmt->tryExecuteStep();
                stmt->reset();
                if (rc != SQLITE_DONE) {
                    (void)(*batch)->rollback();
                    return ll::makeStringError(std::string(conn.database().getErrorMsg()));
                }
            }
            auto committed = (*batch)->commit();
            if (!committed.has_value())
                return ll::forwardError(committed.error());
            return doomed.size();
        }

        struct SideGroupKey {
            BlockId root = 0;
            std::size_t slot = 0;

            [[nodiscard]] friend bool operator==(SideGroupKey const&, SideGroupKey const&) noexcept = default;
        };

        struct SideGroupKeyHash {
            std::size_t operator()(SideGroupKey const& key) const noexcept {
                auto rootHash = std::hash<BlockId>{}(key.root);
                auto slotHash = std::hash<std::size_t>{}(key.slot);
                return rootHash ^ (slotHash + 0x9e3779b97f4a7c15ULL + (rootHash << 6) + (rootHash >> 2));
            }
        };

        struct SideCellWrite {
            BlockId root = 0;
            std::size_t slot = 0;
            std::string column;
            std::vector<std::pair<BlockId, BlockProp>> rows;
        };

        struct BatchApplyState {
            std::unordered_map<std::string, journal::CellVersionMap> versionsByTable;
            std::vector<journal::JournalEntryWrite> journals;
            std::vector<journal::CellVersionWrite> cellVersions;
            std::unordered_map<OriginId, Seq> applied;
            std::unordered_map<SideGroupKey, std::size_t, SideGroupKeyHash> sideIndex;
            std::vector<SideCellWrite> sideGroups;
            std::uint64_t lwwOverwrites = 0;
        };

        void bindCellValue(SQLite::Statement& stmt, int index, BlockProp const& cell) {
            switch (cell.type) {
                case PayloadType::Int:
                    stmt.bind(index, static_cast<std::int64_t>(cell.intValue));
                    break;
                case PayloadType::Double:
                    stmt.bind(index, static_cast<double>(cell.realValue));
                    break;
                case PayloadType::Blob:
                    stmt.bind(index, cell.textValue.data(), static_cast<int>(cell.textValue.size()));
                    break;
                case PayloadType::Text:
                    stmt.bind(index, cell.textValue);
                    break;
                default:
                    stmt.bind(index);
                    break;
            }
        }

        void queueSideCell(
            BatchApplyState& state, BlockId root, std::size_t slot,
            std::string_view column, BlockId id, BlockProp&& cell
        ) {
            SideGroupKey key{ root, slot };
            auto located = state.sideIndex.find(key);
            if (located == state.sideIndex.end()) {
                SideCellWrite group;
                group.root = root;
                group.slot = slot;
                group.column = std::string(column);
                group.rows.emplace_back(id, std::move(cell));
                auto index = state.sideGroups.size();
                state.sideGroups.push_back(std::move(group));
                state.sideIndex.emplace(key, index);
                return;
            }
            state.sideGroups[located->second].rows.emplace_back(id, std::move(cell));
        }

        ll::Expected<void> flushSideCells(SQLiteConnection& conn, BatchApplyState& state) {
            if (state.sideGroups.empty())
                return {};
            constexpr std::size_t kSideWriteBatch = 64;
            for (auto& group : state.sideGroups) {
                if (group.rows.empty())
                    continue;
                std::string side = "col_" + std::to_string(group.root);
                std::string quotedSide = quoteIdent(side);
                std::string quotedColumn = quoteIdent(group.column);
                std::size_t offset = 0;
                if (group.rows.size() >= kSideWriteBatch) {
                    std::string sql = "INSERT INTO " + quotedSide + "(id," + quotedColumn + ") VALUES";
                    for (std::size_t i = 0; i < kSideWriteBatch; ++i) {
                        if (i)
                            sql.push_back(',');
                        sql += "(?,?)";
                    }
                    sql += " ON CONFLICT(id) DO UPDATE SET " + quotedColumn + "=excluded." + quotedColumn;
                    std::string key = "syncSideBatch:" + side + ":" + std::to_string(group.slot)
                        + ":" + std::to_string(kSideWriteBatch);
                    auto stmt = conn.statements().ensure(key, sql);
                    if (!stmt)
                        return ll::makeStringError("prepare statement '" + key + "' failed");
                    while (group.rows.size() - offset >= kSideWriteBatch) {
                        stmt->reset();
                        stmt->clearBindings();
                        int index = 1;
                        for (std::size_t i = 0; i < kSideWriteBatch; ++i) {
                            auto const& row = group.rows[offset + i];
                            stmt->bind(index++, static_cast<std::int64_t>(row.first));
                            bindCellValue(*stmt, index++, row.second);
                        }
                        int rc = stmt->tryExecuteStep();
                        stmt->reset();
                        if (rc != SQLITE_DONE)
                            return ll::makeStringError(std::string(conn.database().getErrorMsg()));
                        offset += kSideWriteBatch;
                    }
                }
                if (offset < group.rows.size()) {
                    std::string sql = "INSERT INTO " + quotedSide + "(id," + quotedColumn + ") VALUES(?,?)"
                        " ON CONFLICT(id) DO UPDATE SET " + quotedColumn + "=excluded." + quotedColumn;
                    std::string key = "syncSide:" + side + ":" + std::to_string(group.slot);
                    auto stmt = conn.statements().ensure(key, sql);
                    if (!stmt)
                        return ll::makeStringError("prepare statement '" + key + "' failed");
                    for (; offset < group.rows.size(); ++offset) {
                        auto const& row = group.rows[offset];
                        stmt->reset();
                        stmt->clearBindings();
                        int index = 1;
                        stmt->bind(index++, static_cast<std::int64_t>(row.first));
                        bindCellValue(*stmt, index++, row.second);
                        int rc = stmt->tryExecuteStep();
                        stmt->reset();
                        if (rc != SQLITE_DONE)
                            return ll::makeStringError(std::string(conn.database().getErrorMsg()));
                    }
                }
            }
            state.sideGroups.clear();
            state.sideIndex.clear();
            return {};
        }

        ll::Expected<bool> applyNormalRow(
            WriteBatch& batch, SQLiteConnection& conn, DatasetState& dataset, TableEntry const& entry,
            RowChange const& row, CellVersion incoming, std::optional<Hlc> const& retention,
            journal::CellVersionMap& versionsByKey, BatchApplyState& state
        ) {
            auto const& schema = entry.schema;
            auto core = *entry.core;
            std::string physicalStorage;
            std::string_view physical = row.key;
            if (schema.rowXuidSlot().has_value()) {
                physicalStorage = resolvePhysicalKey(*dataset.store, schema, row.key);
                physical = physicalStorage;
            }
            CellVersion incomingVersion = incoming;

            auto& versions = versionsByKey[row.key];
            auto tombstone = findVersion(versions, -1);

            if (row.kind == ChangeKind::Delete || row.kind == ChangeKind::Clear) {
                if (!wins(incomingVersion, tombstone))
                    return false;
                if (!tombstone.has_value() && retention.has_value()
                    && Hlc{ incomingVersion.wall, incomingVersion.logic } < *retention) {
                    dataset.staleRejected.fetch_add(1);
                    dataset.store->syncRuntime()->recordStaleRejected();
                    return false;
                }

                state.cellVersions.push_back(journal::CellVersionWrite{
                    row.table, row.key, -1, incomingVersion
                });
                rememberVersion(versions, -1, incomingVersion);

                for (auto const& [col, version] : versions) {
                    if (col >= 0 && incomingVersion < version)
                        return true;
                }

                BlockId root = core.root();
                auto id = findRowId(conn, root, physical);
                if (!id.has_value())
                    return ll::forwardError(id.error());
                if (!id->has_value())
                    return true;

                auto removed = batch.control(**id, BlockLifecycle::Deleted);
                if (!removed.has_value())
                    return ll::forwardError(removed.error());

                auto flushed = flushSideCells(conn, state);
                if (!flushed.has_value())
                    return ll::forwardError(flushed.error());

                auto cleared = clearSideRow(batch, sideTableOf(root), **id);
                if (!cleared.has_value())
                    return ll::forwardError(cleared.error());
                return true;
            }

            if (!wins(incomingVersion, tombstone))
                return false;

            std::vector<std::tuple<std::size_t, BlockProp, CellVersion>> winning;
            for (std::size_t ci = 0; ci < row.cells.size(); ++ci) {
                auto const& raw = row.cells[ci];
                CellVersion cellVersion = incomingVersion;
                if (ci < row.versions.size())
                    cellVersion = row.versions[ci];
                auto slot = static_cast<std::size_t>(raw.key);
                if (slot >= schema.columns.size())
                    continue;

                auto existing = findVersion(versions, static_cast<std::int32_t>(slot));
                if (existing.has_value() && !wins(cellVersion, existing))
                    continue;
                if (existing.has_value() && existing->node != 0 && cellVersion.node != 0
                    && existing->node != cellVersion.node)
                    ++state.lwwOverwrites;
                if (!existing.has_value() && retention.has_value()
                    && Hlc{ cellVersion.wall, cellVersion.logic } < *retention) {
                    dataset.staleRejected.fetch_add(1);
                    dataset.store->syncRuntime()->recordStaleRejected();
                    continue;
                }

                winning.emplace_back(slot, normalizeCell(raw, schema.columns[slot].affinity), cellVersion);
            }

            if (winning.empty())
                return false;

            BlockId root = core.root();
            auto id = batch.upsertRow(root, physical);
            if (!id.has_value())
                return ll::forwardError(id.error());

            for (auto& [slot, cell, version] : winning) {
                state.cellVersions.push_back(journal::CellVersionWrite{
                    row.table, row.key, static_cast<std::int32_t>(slot), version
                });
                rememberVersion(versions, static_cast<std::int32_t>(slot), version);
                queueSideCell(state, root, slot, schema.columns[slot].name, *id, std::move(cell));
            }

            return true;
        }

        ll::Expected<bool> applyTimeFoldRow(
            WriteBatch& batch, SQLiteConnection& conn, DatasetState& dataset, TableEntry const& entry,
            RowChange const& row, CellVersion incoming, std::optional<Hlc> const& retention,
            journal::CellVersionMap& versionsByKey, BatchApplyState& state
        ) {
            auto const& schema = entry.schema;
            auto& store = *dataset.store;
            auto foldName = timeFoldRootName(row.table);
            auto root = ensureFoldRoot(store, foldName);
            if (!root.has_value())
                return ll::forwardError(root.error());

            auto columns = timeFoldColumns(store);
            if (!columns.has_value())
                return ll::forwardError(columns.error());

            auto& versions = versionsByKey[row.key];
            auto tombstone = findVersion(versions, -1);

            if (row.kind == ChangeKind::Delete || row.kind == ChangeKind::Clear) {
                if (!wins(incoming, tombstone))
                    return false;
                if (!tombstone.has_value() && retention.has_value()
                    && Hlc{ incoming.wall, incoming.logic } < *retention) {
                    dataset.staleRejected.fetch_add(1);
                    dataset.store->syncRuntime()->recordStaleRejected();
                    return false;
                }

                state.cellVersions.push_back(journal::CellVersionWrite{
                    row.table, row.key, -1, incoming
                });
                rememberVersion(versions, -1, incoming);

                for (auto const& [col, version] : versions) {
                    if (col >= 0 && incoming < version)
                        return true;
                }

                auto id = findRowId(conn, root.value(), row.key);
                if (!id.has_value())
                    return ll::forwardError(id.error());
                if (!id->has_value())
                    return true;

                BlockProp param = intCell(0, **id);
                std::span<const BlockProp> params(&param, 1);
                auto props = batch.execCells("syncTimeFoldDeleteProps", "DELETE FROM prop WHERE block_id=?", params);
                if (!props.has_value())
                    return ll::forwardError(props.error());
                auto block = batch.execCells("syncTimeFoldDeleteBlock", "DELETE FROM block WHERE id=?", params);
                if (!block.has_value())
                    return ll::forwardError(block.error());
                return true;
            }

            if (!wins(incoming, tombstone))
                return false;

            std::vector<std::tuple<std::size_t, BlockProp, CellVersion>> winning;
            for (std::size_t ci = 0; ci < row.cells.size(); ++ci) {
                auto const& raw = row.cells[ci];
                auto slot = static_cast<std::size_t>(raw.key);
                if (slot >= schema.columns.size())
                    continue;

                CellVersion cellVersion = incoming;
                if (ci < row.versions.size())
                    cellVersion = row.versions[ci];
                auto existing = findVersion(versions, static_cast<std::int32_t>(slot));
                if (existing.has_value() && !wins(cellVersion, existing))
                    continue;
                if (existing.has_value() && existing->node != 0 && cellVersion.node != 0
                    && existing->node != cellVersion.node)
                    ++state.lwwOverwrites;
                if (!existing.has_value() && retention.has_value()
                    && Hlc{ cellVersion.wall, cellVersion.logic } < *retention) {
                    dataset.staleRejected.fetch_add(1);
                    dataset.store->syncRuntime()->recordStaleRejected();
                    continue;
                }

                winning.emplace_back(slot, normalizeCell(raw, schema.columns[slot].affinity), cellVersion);
            }

            if (winning.empty())
                return false;

            auto id = batch.upsertRow(root.value(), row.key);
            if (!id.has_value())
                return ll::forwardError(id.error());

            PropKey keys[] = { columns->bucket, columns->count, columns->sum, columns->min, columns->max };
            for (auto const& [slot, cell, version] : winning) {
                auto set = batch.setProp(*id, keys[slot], cell.intValue);
                if (!set.has_value())
                    return ll::forwardError(set.error());

                state.cellVersions.push_back(journal::CellVersionWrite{
                    row.table, row.key, static_cast<std::int32_t>(slot), version
                });
                rememberVersion(versions, static_cast<std::int32_t>(slot), version);
            }

            return true;
        }

        ll::Expected<void> markBaseline(DatasetState& dataset, std::string const& table) {
            auto batch = WriteBatch::begin(*dataset.store);
            if (!batch.has_value())
                return ll::forwardError(batch.error());

            auto written = journal::writeState((*batch)->connection(), "baseline:" + table, "1");
            if (!written.has_value())
                return ll::forwardError(written.error());

            auto committed = (*batch)->commit();
            if (!committed.has_value())
                return ll::forwardError(committed.error());

            std::lock_guard lock(dataset.mutex);
            auto it = dataset.tables.find(table);
            if (it != dataset.tables.end())
                it->second.baseline = true;
            return {};
        }
    }
}

namespace LOICollection::data::sync {
    using namespace source::detail;

    SqliteSyncSource::SqliteSyncSource() : mRuntime(SyncRuntime::getInstance()) {}

    SqliteSyncSource::SqliteSyncSource(SyncRuntime& runtime) : mRuntime(runtime) {}

    std::string_view SqliteSyncSource::kind() const noexcept {
        return "sqlite";
    }

    ll::Expected<std::vector<std::string>> SqliteSyncSource::datasets() {
        std::vector<std::string> out;
        for (auto* dataset : this->mRuntime.datasets())
            if (dataset && dataset->store)
                out.push_back(dataset->name);
        return out;
    }

    ll::Expected<void> SqliteSyncSource::apply(std::string_view datasetName, ChangeSet const& changeSet) {
        auto* dataset = this->mRuntime.dataset(datasetName);
        if (!dataset)
            return ll::makeStringError("sync dataset is not mounted: " + std::string(datasetName));
        return source::applyChangeSet(*dataset, changeSet, true, true);
    }

    ll::Expected<Seq> SqliteSyncSource::readApplied(DatasetState& dataset, OriginId origin) {
        if (!dataset.store)
            return ll::makeStringError("sync dataset store is missing");
        return journal::readApplied(*dataset.store, origin);
    }

    ll::Expected<std::vector<std::pair<OriginId, Seq>>> SqliteSyncSource::listApplied(
        DatasetState& dataset
    ) {
        if (!dataset.store)
            return ll::makeStringError("sync dataset store is missing");
        return journal::listApplied(*dataset.store);
    }

    ll::Expected<void> SqliteSyncSource::writeAppliedBatch(
        DatasetState& dataset, std::vector<std::pair<OriginId, Seq>> const& applied
    ) {
        if (!dataset.store)
            return ll::makeStringError("sync dataset store is missing");
        auto batch = WriteBatch::begin(*dataset.store);
        if (!batch.has_value())
            return ll::forwardError(batch.error());
        auto& conn = (*batch)->connection();
        for (auto const& [origin, seq] : applied) {
            auto written = journal::writeApplied(conn, origin, seq);
            if (!written.has_value()) {
                (void)(*batch)->rollback();
                return ll::forwardError(written.error());
            }
        }
        auto committed = (*batch)->commit();
        if (!committed.has_value())
            return ll::forwardError(committed.error());
        return {};
    }

    ll::Expected<std::vector<ChangeSet>> SqliteSyncSource::readJournal(
        DatasetState& dataset, OriginId origin, Seq fromSeq, Seq toSeq, std::size_t limit
    ) {
        if (!dataset.store)
            return ll::makeStringError("sync dataset store is missing");
        return journal::readJournal(*dataset.store, origin, fromSeq, toSeq, limit);
    }

    ll::Expected<std::vector<JournalExtent>> SqliteSyncSource::journalExtents(
        DatasetState& dataset
    ) {
        if (!dataset.store)
            return ll::makeStringError("sync dataset store is missing");
        return journal::journalExtents(*dataset.store);
    }

    ll::Expected<std::optional<JournalExtent>> SqliteSyncSource::journalExtentFor(
        DatasetState& dataset, OriginId origin
    ) {
        if (!dataset.store)
            return ll::makeStringError("sync dataset store is missing");
        return journal::journalExtentFor(*dataset.store, origin);
    }

    ll::Expected<Seq> SqliteSyncSource::journalCountCutoff(
        DatasetState& dataset, OriginId origin, std::size_t keep
    ) {
        if (!dataset.store)
            return ll::makeStringError("sync dataset store is missing");
        return journal::journalCountCutoff(*dataset.store, origin, keep);
    }

    ll::Expected<Seq> SqliteSyncSource::journalWallCutoff(
        DatasetState& dataset, OriginId origin, std::int64_t wallCutoff
    ) {
        if (!dataset.store)
            return ll::makeStringError("sync dataset store is missing");
        return journal::journalWallCutoff(*dataset.store, origin, wallCutoff);
    }

    ll::Expected<std::optional<CompactionFloor>> SqliteSyncSource::trimJournal(
        DatasetState& dataset, OriginId origin, Seq upTo
    ) {
        if (!dataset.store)
            return ll::makeStringError("sync dataset store is missing");
        std::uint64_t removed = 0;
        {
            BlockProp params[] = {
                intCell(0, static_cast<std::int64_t>(origin)),
                intCell(0, static_cast<std::int64_t>(upTo))
            };
            auto counted = dataset.store->withQuery(
                "syncJournalTrimCount",
                "SELECT COUNT(*) FROM _sync_journal WHERE origin=? AND seq<=?",
                params,
                [&](SQLite::Statement& statement) {
                    removed = static_cast<std::uint64_t>(statement.getColumn(0).getInt64());
                }
            );
            if (!counted.has_value())
                return ll::forwardError(counted.error());
        }
        auto batch = WriteBatch::begin(*dataset.store);
        if (!batch.has_value())
            return ll::forwardError(batch.error());
        auto trimmed = journal::trimJournal((*batch)->connection(), origin, upTo);
        if (!trimmed.has_value()) {
            (void)(*batch)->rollback();
            return ll::forwardError(trimmed.error());
        }
        auto committed = (*batch)->commit();
        if (!committed.has_value())
            return ll::forwardError(committed.error());
        if (trimmed->has_value()) {
            if (removed > 0)
                this->mRuntime.recordJournalTrimmed(removed);
            auto gc = source::detail::gcCells(dataset);
            if (!gc.has_value())
                this->mRuntime.logWarn(
                    "DatabaseSync cell gc failed: " + gc.error().message()
                );
            else if (*gc > 0)
                this->mRuntime.recordCellGcRows(*gc);
        }
        return trimmed;
    }

    ll::Expected<void> SqliteSyncSource::applyBatch(
        DatasetState& dataset, ChangeSet const& changeSet,
        bool writeJournal, bool updateApplied
    ) {
        return source::applyChangeSet(dataset, changeSet, writeJournal, updateApplied);
    }

    ll::Expected<void> SqliteSyncSource::applyBatchMany(
        DatasetState& dataset, std::vector<ChangeSet> const& changeSets,
        bool writeJournal, bool updateApplied
    ) {
        return source::applyChangeSets(dataset, changeSets, writeJournal, updateApplied);
    }

    ll::Expected<OriginDigest> SqliteSyncSource::originDigest(DatasetState& dataset, OriginId origin) {
        if (!dataset.store)
            return ll::makeStringError("sync dataset store is missing");
        auto applied = journal::readApplied(*dataset.store, origin);
        if (!applied.has_value())
            return ll::forwardError(applied.error());
        OriginDigest digest;
        digest.origin = origin;
        digest.seq = applied.value();
        std::vector<std::array<std::uint8_t, 32>> leaves;
        BlockProp param = source::detail::intCell(0, static_cast<std::int64_t>(origin));
        auto queried = dataset.store->withQuery(
            "syncOriginDigest",
            "SELECT tbl,key,col,wall,logic,node,fence FROM _sync_cells"
            " WHERE node=? ORDER BY tbl,key,col",
            std::span<const BlockProp>(&param, 1),
            [&](SQLite::Statement& statement) {
                CellVersion version;
                version.wall = statement.getColumn(3).getInt64();
                version.logic = static_cast<std::uint32_t>(statement.getColumn(4).getInt64());
                version.node = static_cast<NodeId>(statement.getColumn(5).getInt64());
                version.fence = static_cast<std::uint64_t>(statement.getColumn(6).getInt64());
                leaves.push_back(cellDigestLeaf(
                    statement.getColumn(0).getString(),
                    statement.getColumn(1).getString(),
                    static_cast<std::int32_t>(statement.getColumn(2).getInt64()),
                    version
                ));
            }
        );
        if (!queried.has_value())
            return ll::forwardError(queried.error());
        digest.count = leaves.size();
        digest.root = batchMerkleRoot(leaves);
        return digest;
    }

    ll::Expected<void> SqliteSyncSource::installSnapshot(
        DatasetState& dataset, OriginId origin, std::vector<RowChange> const& rows, Seq watermarkSeq
    ) {
        if (!dataset.store)
            return ll::makeStringError("sync dataset store is missing");
        if (origin == 0)
            return ll::makeStringError("snapshot origin is missing");
        auto applied = journal::readApplied(*dataset.store, origin);
        if (!applied.has_value())
            return ll::forwardError(applied.error());
        if (applied.value() > watermarkSeq)
            return ll::makeStringError("snapshot watermark is behind local applied state");

        struct AffectedKey {
            std::string table;
            std::string key;
        };
        std::vector<AffectedKey> affected;
        std::unordered_set<std::string> affectedIndex;
        auto indexOf = [](std::string_view table, std::string_view key) {
            std::string out(table);
            out.push_back('\0');
            out.append(key);
            return out;
        };
        {
            BlockProp param = source::detail::intCell(0, static_cast<std::int64_t>(origin));
            auto queried = dataset.store->withQuery(
                "syncSnapshotAffected",
                "SELECT DISTINCT tbl,key FROM _sync_cells WHERE node=?",
                std::span<const BlockProp>(&param, 1),
                [&](SQLite::Statement& statement) {
                    std::string table = statement.getColumn(0).getString();
                    std::string key = statement.getColumn(1).getString();
                    if (affectedIndex.insert(indexOf(table, key)).second)
                        affected.push_back(AffectedKey{ std::move(table), std::move(key) });
                }
            );
            if (!queried.has_value())
                return ll::forwardError(queried.error());
        }
        std::unordered_set<std::string> snapshotKeys;
        for (auto const& row : rows)
            snapshotKeys.insert(indexOf(row.table, row.key));

        ApplyGuard guard;
        auto batch = WriteBatch::begin(*dataset.store);
        if (!batch.has_value())
            return ll::forwardError(batch.error());
        auto& conn = (*batch)->connection();
        auto deleteStmt = conn.statements().ensure(
            "syncSnapshotOriginDelete", "DELETE FROM _sync_cells WHERE node=?"
        );
        if (!deleteStmt) {
            (void)(*batch)->rollback();
            return ll::makeStringError("prepare statement 'syncSnapshotOriginDelete' failed");
        }
        deleteStmt->reset();
        deleteStmt->bind(1, static_cast<std::int64_t>(origin));
        int rc = deleteStmt->tryExecuteStep();
        deleteStmt->reset();
        if (rc != SQLITE_DONE) {
            (void)(*batch)->rollback();
            return ll::makeStringError(std::string(conn.database().getErrorMsg()));
        }

        ChangeSet snapshot;
        snapshot.origin = origin;
        snapshot.seq = watermarkSeq;
        snapshot.rows = rows;
        auto appliedRows = source::applyChangeSet(dataset, snapshot, false, false);
        if (!appliedRows.has_value()) {
            (void)(*batch)->rollback();
            return ll::forwardError(appliedRows.error());
        }

        auto cellLeftStmt = conn.statements().ensure(
            "syncSnapshotCellLeft",
            "SELECT 1 FROM _sync_cells WHERE tbl=? AND key=? LIMIT 1"
        );
        if (!cellLeftStmt) {
            (void)(*batch)->rollback();
            return ll::makeStringError("prepare statement 'syncSnapshotCellLeft' failed");
        }
        for (auto const& key : affected) {
            if (snapshotKeys.contains(indexOf(key.table, key.key)))
                continue;
            cellLeftStmt->reset();
            cellLeftStmt->bind(1, key.table);
            cellLeftStmt->bind(2, key.key);
            int left = cellLeftStmt->tryExecuteStep();
            cellLeftStmt->reset();
            if (left == SQLITE_ROW)
                continue;
            if (left != SQLITE_DONE) {
                (void)(*batch)->rollback();
                return ll::makeStringError(std::string(conn.database().getErrorMsg()));
            }
            auto entry = source::detail::ensureTable(dataset, key.table);
            if (!entry.has_value())
                continue;
            if (entry->timeFold) {
                auto root = dataset.store->idOf(0, source::detail::timeFoldRootName(key.table));
                if (!root.has_value() || !root->has_value())
                    continue;
                auto id = source::detail::findRowId(conn, **root, key.key);
                if (!id.has_value())
                    continue;
                if (!id->has_value())
                    continue;
                BlockProp param = source::detail::intCell(0, **id);
                std::span<const BlockProp> params(&param, 1);
                auto props = (*batch)->execCells(
                    "syncTimeFoldDeleteProps", "DELETE FROM prop WHERE block_id=?", params
                );
                if (!props.has_value()) {
                    (void)(*batch)->rollback();
                    return ll::forwardError(props.error());
                }
                auto block = (*batch)->execCells(
                    "syncTimeFoldDeleteBlock", "DELETE FROM block WHERE id=?", params
                );
                if (!block.has_value()) {
                    (void)(*batch)->rollback();
                    return ll::forwardError(block.error());
                }
                continue;
            }
            if (!entry->core.has_value())
                continue;
            auto physical = source::detail::resolvePhysicalKey(*dataset.store, entry->schema, key.key);
            auto id = source::detail::findRowId(conn, entry->core->root(), physical);
            if (!id.has_value())
                continue;
            if (!id->has_value())
                continue;
            auto removed = (*batch)->control(**id, BlockLifecycle::Deleted);
            if (!removed.has_value()) {
                (void)(*batch)->rollback();
                return ll::forwardError(removed.error());
            }
            auto cleared = source::detail::clearSideRow(
                **batch, source::detail::sideTableOf(entry->core->root()), **id
            );
            if (!cleared.has_value()) {
                (void)(*batch)->rollback();
                return ll::forwardError(cleared.error());
            }
        }

        auto advanced = journal::writeApplied(conn, origin, watermarkSeq);
        if (!advanced.has_value()) {
            (void)(*batch)->rollback();
            return ll::forwardError(advanced.error());
        }
        auto committed = (*batch)->commit();
        if (!committed.has_value())
            return ll::forwardError(committed.error());
        return {};
    }

    ll::Expected<SnapshotPage> SqliteSyncSource::snapshotPage(
        DatasetState& dataset, OriginId onlyOrigin,
        std::string const& afterKey, std::size_t limit
    ) {
        return source::snapshotPage(dataset, onlyOrigin, afterKey, limit);
    }

    ll::Expected<std::uint64_t> SqliteSyncSource::cellCount(DatasetState& dataset) {
        if (!dataset.store)
            return ll::makeStringError("sync dataset store is missing");
        std::uint64_t count = 0;
        auto queried = dataset.store->withQuery(
            "syncCellCount",
            "SELECT COUNT(*) FROM _sync_cells",
            std::span<const BlockProp>(),
            [&](SQLite::Statement& statement) {
                count = static_cast<std::uint64_t>(statement.getColumn(0).getInt64());
            }
        );
        if (!queried.has_value())
            return ll::forwardError(queried.error());
        return count;
    }

    ll::Expected<RowExplanation> SqliteSyncSource::explainRow(
        DatasetState& dataset, std::string_view tableName, std::string_view key
    ) {
        if (!dataset.store)
            return ll::makeStringError("sync dataset store is missing");
        std::string table(tableName);
        auto entry = ensureTable(dataset, table);
        if (!entry.has_value())
            return ll::forwardError(entry.error());

        std::string keyStr(key);
        std::vector<std::string> keys{ keyStr };
        auto versions = journal::readCellVersionsBatch(
            *dataset.store, table, std::span<const std::string>(keys)
        );
        if (!versions.has_value())
            return ll::forwardError(versions.error());

        std::vector<std::pair<std::int32_t, CellVersion>> none;
        auto found = versions->find(keyStr);
        auto const& versionsForKey = found == versions->end() ? none : found->second;

        RowExplanation out;
        RowAccessor rowMap;
        std::string physical = resolvePhysicalKey(*dataset.store, entry->schema, keyStr);
        if (entry->timeFold) {
            auto root = dataset.store->idOf(0, timeFoldRootName(table));
            if (!root.has_value())
                return ll::forwardError(root.error());
            if (root->has_value()) {
                auto id = dataset.store->idOf(**root, keyStr);
                if (!id.has_value())
                    return ll::forwardError(id.error());
                if (id->has_value()) {
                    auto state = dataset.store->stateOf(**id);
                    if (!state.has_value())
                        return ll::forwardError(state.error());
                    if (*state != BlockLifecycle::Deleted) {
                        auto record = dataset.store->load(**id);
                        if (!record.has_value())
                            return ll::forwardError(record.error());
                        auto columns = timeFoldColumns(*dataset.store);
                        if (!columns.has_value())
                            return ll::forwardError(columns.error());
                        for (auto const& prop : record->props) {
                            std::string name;
                            if (prop.key == columns->bucket) name = "bucket";
                            else if (prop.key == columns->count) name = "count";
                            else if (prop.key == columns->sum) name = "sum";
                            else if (prop.key == columns->min) name = "min";
                            else if (prop.key == columns->max) name = "max";
                            if (!name.empty())
                                rowMap[name] = std::to_string(prop.intValue);
                        }
                    }
                }
            }
        } else if (entry->core.has_value()) {
            auto core = *entry->core;
            auto id = dataset.store->idOf(core.root(), physical);
            if (!id.has_value())
                return ll::forwardError(id.error());
            if (id->has_value()) {
                auto state = dataset.store->stateOf(**id);
                if (!state.has_value())
                    return ll::forwardError(state.error());
                if (*state != BlockLifecycle::Deleted) {
                    auto data = core.getRowMap(physical);
                    if (!data.has_value())
                        return ll::forwardError(data.error());
                    rowMap = std::move(*data);
                }
            }
        }

        auto const& schema = entry->schema;
        for (std::size_t slot = 0; slot < schema.columns.size(); ++slot) {
            auto version = findVersion(versionsForKey, static_cast<std::int32_t>(slot));
            auto valueIt = rowMap.find(schema.columns[slot].name);
            bool hasValue = valueIt != rowMap.end();
            if (!hasValue && !version.has_value())
                continue;
            ColumnExplanation column;
            column.column = schema.columns[slot].name;
            if (hasValue)
                column.value = valueIt->second;
            column.hasVersion = version.has_value();
            if (version.has_value())
                column.version = *version;
            out.columns.push_back(std::move(column));
        }

        auto tombstone = findVersion(versionsForKey, -1);
        if (tombstone.has_value()) {
            out.tombstoneVersion = *tombstone;
            bool active = true;
            for (auto const& [slot, version] : versionsForKey) {
                if (slot < 0)
                    continue;
                if (*tombstone < version) {
                    active = false;
                    break;
                }
            }
            out.tombstone = active;
        }
        out.dataset = dataset.name;
        out.table = table;
        out.key = keyStr;
        return out;
    }

    namespace source {
        using namespace detail;

        TableSchema schemaOf(BlockStore& store, std::string_view dataset, std::string_view table) {
            if (isTimeFoldTable(table))
                return timeFoldSchema(dataset, table);

            if (auto schema = store.syncRuntime()->findTableSchema(dataset, table); schema.has_value())
                return *schema;

            auto stored = journal::readSchema(store, table);
            if (stored.has_value() && stored->has_value())
                return **stored;

            return TableSchema{};
        }

        ll::Expected<void> registerTimeFoldSchema(
            BlockStore& store, std::string_view dataset, std::string_view name
        ) {
            std::string table = timeFoldTable(name);
            auto schema = timeFoldSchema(dataset, table);
            auto written = journal::writeSchema(store, schema);
            if (!written.has_value())
                return ll::forwardError(written.error());

            if (auto* state = store.syncRuntime()->dataset(dataset); state) {
                std::lock_guard lock(state->mutex);
                auto& entry = state->tables[table];
                if (entry.schema.name.empty()) {
                    entry.schema = std::move(schema);
                    entry.timeFold = true;
                }
            }
            return {};
        }

        struct PreparedTable {
            TableEntry entry;
            SyncTablePolicy policy = SyncTablePolicy::Lww;
            NodeId owner = 0;
        };

        struct PreparedTables {
            std::vector<std::pair<std::string, PreparedTable>> tables;
            std::unordered_map<std::string_view, PreparedTable const*> index;
        };

        ll::Expected<PreparedTables> prepareTables(
            DatasetState& dataset, std::vector<ChangeSet const*> const& changeSets
        ) {
            PreparedTables prepared;
            std::vector<std::string> names;
            for (auto const* changeSet : changeSets) {
                for (auto const& row : changeSet->rows) {
                    if (std::find(names.begin(), names.end(), row.table) == names.end())
                        names.push_back(row.table);
                }
            }
            auto& runtime = *dataset.store->syncRuntime();
            bool needOwner = false;
            prepared.tables.reserve(names.size());
            for (auto const& table : names) {
                auto entry = ensureTable(dataset, table);
                if (!entry.has_value())
                    return ll::forwardError(entry.error());
                PreparedTable preparedTable;
                preparedTable.entry = std::move(*entry);
                preparedTable.policy = runtime.tablePolicy(dataset.name, table);
                needOwner = needOwner || preparedTable.policy == SyncTablePolicy::SingleWriter;
                prepared.tables.emplace_back(table, std::move(preparedTable));
            }
            if (needOwner) {
                NodeId owner = runtime.tableOwner(dataset.name);
                for (auto& [name, table] : prepared.tables) {
                    (void)name;
                    if (table.policy == SyncTablePolicy::SingleWriter)
                        table.owner = owner;
                }
            }
            prepared.index.reserve(prepared.tables.size());
            for (auto const& [name, table] : prepared.tables)
                prepared.index.emplace(name, &table);
            return prepared;
        }

        ll::Expected<void> preloadVersions(
            SQLiteConnection& conn, std::vector<ChangeSet const*> const& changeSets,
            std::unordered_map<std::string, journal::CellVersionMap>& versionsByTable
        ) {
            std::unordered_map<std::string, std::vector<std::string>> keysByTable;
            std::unordered_map<std::string, std::unordered_set<std::string>> seenByTable;
            for (auto const* changeSet : changeSets) {
                for (auto const& row : changeSet->rows) {
                    auto& seen = seenByTable[row.table];
                    if (seen.insert(row.key).second)
                        keysByTable[row.table].push_back(row.key);
                }
            }
            for (auto const& [table, keys] : keysByTable) {
                auto loaded = journal::readCellVersionsBatch(conn, table, keys);
                if (!loaded.has_value())
                    return ll::forwardError(loaded.error());
                auto& target = versionsByTable[table];
                for (auto& [key, versions] : *loaded)
                    target.emplace(std::move(key), std::move(versions));
            }
            return {};
        }

        ll::Expected<void> flushBatchState(
            SQLiteConnection& conn, BatchApplyState& state
        ) {
            auto sides = flushSideCells(conn, state);
            if (!sides.has_value())
                return ll::forwardError(sides.error());
            if (!state.journals.empty()) {
                auto written = journal::writeJournalEntries(conn, state.journals);
                if (!written.has_value())
                    return ll::forwardError(written.error());
            }
            if (!state.cellVersions.empty()) {
                auto written = journal::writeCellVersions(conn, state.cellVersions);
                if (!written.has_value())
                    return ll::forwardError(written.error());
            }
            for (auto const& [origin, seq] : state.applied) {
                auto written = journal::writeApplied(conn, origin, seq);
                if (!written.has_value())
                    return ll::forwardError(written.error());
            }
            return {};
        }

        ll::Expected<bool> applyChangeSetInBatch(
            DatasetState& dataset, WriteBatch& batch, SQLiteConnection& conn,
            ChangeSet const& changeSet, bool writeJournal, bool updateApplied,
            PreparedTables const& tables, BatchApplyState& state,
            std::optional<Hlc> const& retention
        ) {
            if (changeSet.rows.empty() && !writeJournal && !updateApplied)
                return false;

            if (writeJournal) {
                auto encoded = encodeChangeSet(changeSet);
                if (!encoded.has_value())
                    return ll::forwardError(encoded.error());
                state.journals.push_back(journal::JournalEntryWrite{
                    changeSet.origin, changeSet.seq, changeSet.hlc, std::move(*encoded)
                });
            }

            auto& runtime = *dataset.store->syncRuntime();
            CellVersion baseIncoming{ changeSet.hlc.wall, changeSet.hlc.logic, changeSet.origin, 0 };
            bool changed = false;
            for (auto const& row : changeSet.rows) {
                auto located = tables.index.find(row.table);
                if (located == tables.index.end())
                    continue;
                PreparedTable const& table = *located->second;
                TableEntry const* entry = &table.entry;

                CellVersion incoming = baseIncoming;
                if (row.hlc.wall != 0) {
                    incoming.wall = row.hlc.wall;
                    incoming.logic = row.hlc.logic;
                }
                if (row.origin != 0)
                    incoming.node = row.origin;
                incoming.fence = row.fence;
                if (row.fence != 0) {
                    auto xuid = IdentityStore::xuidFromCanonical(row.key);
                    if (xuid.has_value()
                        && !runtime.acceptRemoteFence(*xuid, row.fence)) {
                        runtime.recordFenceRejected();
                        continue;
                    }
                }

                if (table.policy == SyncTablePolicy::LocalOnly
                    || (table.policy == SyncTablePolicy::SingleWriter
                        && incoming.node != table.owner)
                    || (table.policy == SyncTablePolicy::KeyOwner
                        && incoming.node != runtime.rowOwner(
                            dataset.name, row.table, row.key
                        ))) {
                    runtime.recordPolicyRejected();
                    continue;
                }

                auto& versions = state.versionsByTable[row.table];
                ll::Expected<bool> applied = entry->timeFold
                    ? applyTimeFoldRow(
                        batch, conn, dataset, *entry, row, incoming, retention, versions, state
                    )
                    : applyNormalRow(
                        batch, conn, dataset, *entry, row, incoming, retention, versions, state
                    );
                if (!applied.has_value())
                    return ll::forwardError(applied.error());
                if (applied.value()) {
                    changed = true;
                    runtime.recordApplyRows();
                } else {
                    runtime.recordApplySkipped();
                }
            }

            if (updateApplied) {
                auto& seq = state.applied[changeSet.origin];
                if (changeSet.seq > seq)
                    seq = changeSet.seq;
            }
            return changed;
        }

        ll::Expected<void> applyChangeSet(
            DatasetState& dataset, ChangeSet const& changeSet, bool writeJournal, bool updateApplied
        ) {
            if (!dataset.store)
                return ll::makeStringError("sync dataset store is missing");
            if (changeSet.rows.empty() && !writeJournal && !updateApplied)
                return {};

            std::vector<ChangeSet const*> list{ &changeSet };
            auto prepared = prepareTables(dataset, list);
            if (!prepared.has_value())
                return ll::forwardError(prepared.error());

            ApplyGuard guard;
            auto retention = detail::retentionHlcOf(dataset);
            auto batch = WriteBatch::begin(*dataset.store);
            if (!batch.has_value())
                return ll::forwardError(batch.error());
            auto& conn = (*batch)->connection();

            BatchApplyState state;
            auto preloaded = preloadVersions(conn, list, state.versionsByTable);
            if (!preloaded.has_value())
                return ll::forwardError(preloaded.error());

            auto applied = applyChangeSetInBatch(
                dataset, **batch, conn, changeSet, writeJournal, updateApplied,
                *prepared, state, retention
            );
            if (!applied.has_value())
                return ll::forwardError(applied.error());

            auto flushed = flushBatchState(conn, state);
            if (!flushed.has_value())
                return ll::forwardError(flushed.error());

            auto committed = (*batch)->commit();
            if (!committed.has_value())
                return ll::forwardError(committed.error());
            if (state.lwwOverwrites > 0)
                dataset.store->syncRuntime()->recordLwwOverwrites(state.lwwOverwrites);

            if (!changeSet.rows.empty()) {
                dataset.store->syncRuntime()->observeHlc(dataset.name, changeSet.hlc);
                if (applied.value())
                    bumpTypedTableRevision();
            }
            return {};
        }

        ll::Expected<void> applyChangeSets(
            DatasetState& dataset, std::vector<ChangeSet> const& changeSets,
            bool writeJournal, bool updateApplied
        ) {
            if (!dataset.store)
                return ll::makeStringError("sync dataset store is missing");

            std::vector<ChangeSet const*> list;
            list.reserve(changeSets.size());
            for (auto const& changeSet : changeSets)
                if (!changeSet.rows.empty() || writeJournal || updateApplied)
                    list.push_back(&changeSet);
            if (list.empty())
                return {};
            if (list.size() == 1)
                return applyChangeSet(dataset, *list.front(), writeJournal, updateApplied);

            auto prepared = prepareTables(dataset, list);
            if (!prepared.has_value())
                return ll::forwardError(prepared.error());

            ApplyGuard guard;
            auto retention = detail::retentionHlcOf(dataset);
            auto batch = WriteBatch::begin(*dataset.store);
            if (!batch.has_value())
                return ll::forwardError(batch.error());
            auto& conn = (*batch)->connection();

            BatchApplyState state;
            auto preloaded = preloadVersions(conn, list, state.versionsByTable);
            if (!preloaded.has_value())
                return ll::forwardError(preloaded.error());

            bool changed = false;
            for (auto const* changeSet : list) {
                auto applied = applyChangeSetInBatch(
                    dataset, **batch, conn, *changeSet, writeJournal, updateApplied,
                    *prepared, state, retention
                );
                if (!applied.has_value())
                    return ll::forwardError(applied.error());
                changed = changed || applied.value();
            }

            auto flushed = flushBatchState(conn, state);
            if (!flushed.has_value())
                return ll::forwardError(flushed.error());

            auto committed = (*batch)->commit();
            if (!committed.has_value())
                return ll::forwardError(committed.error());
            if (state.lwwOverwrites > 0)
                dataset.store->syncRuntime()->recordLwwOverwrites(state.lwwOverwrites);

            for (auto const* changeSet : list)
                if (!changeSet->rows.empty())
                    dataset.store->syncRuntime()->observeHlc(dataset.name, changeSet->hlc);
            if (changed)
                bumpTypedTableRevision();
            return {};
        }

        ll::Expected<void> baselineTable(DatasetState& dataset, std::string const& table) {
            auto entry = ensureTable(dataset, table);
            if (!entry.has_value())
                return ll::forwardError(entry.error());
            if (entry->baseline)
                return {};

            auto state = journal::readState(*dataset.store, "baseline:" + table);
            if (state.has_value() && state->has_value() && **state == "1") {
                std::lock_guard lock(dataset.mutex);
                if (auto it = dataset.tables.find(table); it != dataset.tables.end())
                    it->second.baseline = true;
                return {};
            }

            if (entry->timeFold) {
                auto rows = snapshotTable(dataset, table);
                if (!rows.has_value())
                    return ll::forwardError(rows.error());

                std::size_t offset = 0;
                while (offset < rows->size()) {
                    auto batch = WriteBatch::begin(*dataset.store);
                    if (!batch.has_value())
                        return ll::forwardError(batch.error());

                    std::size_t end = std::min(rows->size(), offset + 512);
                    for (; offset < end; ++offset) {
                        auto const& row = (*rows)[offset];
                        recordRow(*dataset.store, table, row.key, ChangeKind::Upsert, row.cells);
                    }

                    auto committed = (*batch)->commit();
                    if (!committed.has_value())
                        return ll::forwardError(committed.error());
                }

                return markBaseline(dataset, table);
            }

            if (!entry->core.has_value())
                return ll::makeStringError("sync table has no typed core: " + table);

            auto& core = *entry->core;
            auto rows = core.getRowEntries(FindMode::And, {});
            if (!rows.has_value())
                return ll::forwardError(rows.error());

            auto const& schema = entry->schema;
            auto rowXuidSlot = schema.rowXuidSlot();
            auto refSlots = schema.refXuidSlots();

            for (auto const& [rowKey, stored] : rows.value()) {
                auto cells = stored;
                if (rowXuidSlot.has_value()) {
                    auto name = schema.columns[*rowXuidSlot].name;
                    if (!cells.contains(name))
                        if (auto xuid = dataset.store->syncRuntime()->identities().xuidOf(rowKey); xuid.has_value())
                            cells[name] = *xuid;
                }
                for (auto const& [sourceSlot, xuidSlot] : refSlots) {
                    auto const& xuidName = schema.columns[xuidSlot].name;
                    if (cells.contains(xuidName))
                        continue;
                    auto sourceIt = cells.find(schema.columns[sourceSlot].name);
                    if (sourceIt == cells.end() || sourceIt->second.empty())
                        continue;
                    if (auto xuid = dataset.store->syncRuntime()->identities().xuidOf(sourceIt->second); xuid.has_value())
                        cells[xuidName] = *xuid;
                }

                auto applied = core.setRowMap(rowKey, cells);
                if (!applied.has_value())
                    return ll::forwardError(applied.error());
            }

            return markBaseline(dataset, table);
        }

        ll::Expected<void> claimTable(
            DatasetState& dataset, std::string const& table,
            std::string const& xuid, std::string const& localUuid
        ) {
            auto entry = ensureTable(dataset, table);
            if (!entry.has_value())
                return ll::forwardError(entry.error());
            if (entry->timeFold || !entry->core.has_value())
                return {};
            if (!entry->schema.rowXuidSlot().has_value())
                return {};

            auto core = *entry->core;
            std::string canonical = IdentityStore::canonicalKey(xuid);

            auto hasCanonical = core.hasRow(canonical);
            if (!hasCanonical.has_value())
                return ll::forwardError(hasCanonical.error());
            if (!hasCanonical.value())
                return {};

            ApplyGuard guard;
            auto canonicalMap = core.getRowMap(canonical);
            if (!canonicalMap.has_value())
                return ll::forwardError(canonicalMap.error());

            auto hasLocal = core.hasRow(localUuid);
            if (!hasLocal.has_value())
                return ll::forwardError(hasLocal.error());

            if (hasLocal.value()) {
                auto localMap = core.getRowMap(localUuid);
                if (!localMap.has_value())
                    return ll::forwardError(localMap.error());

                bool merged = false;
                for (auto const& [column, value] : canonicalMap.value()) {
                    if (!localMap->contains(column)) {
                        (*localMap)[column] = value;
                        merged = true;
                    }
                }
                if (merged) {
                    auto written = core.setRowMap(localUuid, localMap.value());
                    if (!written.has_value())
                        return ll::forwardError(written.error());
                }
            } else {
                auto written = core.setRowMap(localUuid, canonicalMap.value());
                if (!written.has_value())
                    return ll::forwardError(written.error());
            }

            auto removed = core.delRow(canonical);
            if (!removed.has_value())
                return ll::forwardError(removed.error());

            return {};
        }

        ll::Expected<std::vector<RowChange>> snapshotTable(
            DatasetState& dataset, std::string const& table, OriginId onlyOrigin
        ) {
            std::vector<RowChange> out;
            auto entry = ensureTable(dataset, table);
            if (!entry.has_value())
                return ll::forwardError(entry.error());

            auto allVersions = journal::listCellVersions(*dataset.store, table);
            if (!allVersions.has_value())
                return ll::forwardError(allVersions.error());
            auto versionOf = [&](std::string const& key, std::int32_t slot) -> CellVersion {
                auto found = allVersions->find(key);
                if (found == allVersions->end())
                    return {};
                auto version = findVersion(found->second, slot);
                return version.has_value() ? *version : CellVersion{};
            };

            auto appendTombstones = [&]() -> ll::Expected<void> {
                if (onlyOrigin == 0)
                    return {};
                auto tombstones = journal::listTombstones(*dataset.store, table);
                if (!tombstones.has_value())
                    return ll::forwardError(tombstones.error());
                for (auto const& [key, version] : tombstones.value()) {
                    if (version.node != onlyOrigin)
                        continue;
                    RowChange change;
                    change.table = table;
                    change.key = key;
                    change.kind = ChangeKind::Delete;
                    change.origin = onlyOrigin;
                    change.fence = version.fence;
                    change.hlc = Hlc{ version.wall, version.logic };
                    out.push_back(std::move(change));
                }
                return {};
            };

            if (entry->timeFold) {
                auto root = dataset.store->idOf(0, timeFoldRootName(table));
                if (!root.has_value())
                    return ll::forwardError(root.error());
                if (root->has_value()) {
                    auto columns = timeFoldColumns(*dataset.store);
                    if (!columns.has_value())
                        return ll::forwardError(columns.error());

                    auto rows = dataset.store->records(**root, kTypedRowKind, 0);
                    if (!rows.has_value())
                        return ll::forwardError(rows.error());

                    PropKey keys[] = { columns->bucket, columns->count, columns->sum, columns->min, columns->max };
                    for (auto const& record : rows.value()) {
                        if (record.state == BlockLifecycle::Deleted)
                            continue;

                        RowChange change;
                        change.table = table;
                        change.key = record.name;
                        change.kind = ChangeKind::Upsert;
                        change.origin = 0;
                        for (auto const& prop : record.props) {
                            for (std::size_t slot = 0; slot < 5; ++slot) {
                                if (prop.key != keys[slot])
                                    continue;

                                auto cv = versionOf(change.key, static_cast<std::int32_t>(slot));
                                if (onlyOrigin != 0 && cv.node != onlyOrigin)
                                    break;

                                change.cells.push_back(intCell(static_cast<PropKey>(slot), prop.intValue));
                                change.versions.push_back(cv);
                                if (cv.wall > change.hlc.wall
                                    || (cv.wall == change.hlc.wall && cv.logic > change.hlc.logic)) {
                                    change.hlc.wall = cv.wall;
                                    change.hlc.logic = cv.logic;
                                    change.origin = cv.node;
                                }
                                break;
                            }
                        }
                        if (onlyOrigin != 0 && change.cells.empty())
                            continue;
                        std::vector<std::size_t> order(change.cells.size());
                        for (std::size_t i = 0; i < order.size(); ++i)
                            order[i] = i;
                        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
                            return change.cells[a].key < change.cells[b].key;
                        });
                        std::vector<BlockProp> cells;
                        std::vector<CellVersion> versions;
                        cells.reserve(order.size());
                        versions.reserve(order.size());
                        for (std::size_t index : order) {
                            cells.push_back(std::move(change.cells[index]));
                            versions.push_back(change.versions[index]);
                        }
                        change.cells = std::move(cells);
                        change.versions = std::move(versions);
                        if (onlyOrigin != 0)
                            change.origin = onlyOrigin;
                        out.push_back(std::move(change));
                    }
                }
                auto appended = appendTombstones();
                if (!appended.has_value())
                    return ll::forwardError(appended.error());
                return out;
            }

            if (!entry->core.has_value())
                return ll::makeStringError("sync table has no typed core: " + table);

            auto core = *entry->core;
            auto const& schema = entry->schema;
            auto rowKeys = core.listRows();
            if (!rowKeys.has_value())
                return ll::forwardError(rowKeys.error());

            for (auto const& rowKey : rowKeys.value()) {
                auto data = core.getRowMap(rowKey);
                if (!data.has_value())
                    return ll::forwardError(data.error());

                RowChange change;
                change.table = table;
                change.kind = ChangeKind::Upsert;

                std::string xuid;
                if (auto slot = schema.rowXuidSlot(); slot.has_value()) {
                    auto name = schema.columns[*slot].name;
                    auto it = data->find(name);
                    if (it != data->end() && !it->second.empty())
                        xuid = it->second;
                    else if (auto known = dataset.store->syncRuntime()->identities().xuidOf(rowKey); known.has_value())
                        xuid = *known;
                }

                if (schema.rowXuidSlot().has_value()) {
                    if (!xuid.empty())
                        change.key = IdentityStore::canonicalKey(xuid);
                    else if (IdentityStore::isCanonicalKey(rowKey))
                        change.key = rowKey;
                    else
                        change.key = IdentityStore::localKey(
                            dataset.store->syncRuntime()->config().nodeId, rowKey
                        );
                } else {
                    change.key = rowKey;
                }

                change.origin = 0;
                for (std::size_t slot = 0; slot < schema.columns.size(); ++slot) {
                    auto it = data->find(schema.columns[slot].name);
                    if (it == data->end())
                        continue;
                    auto cell = normalizeCell(
                        textCell(static_cast<PropKey>(slot), it->second), schema.columns[slot].affinity
                    );
                    auto cv = versionOf(change.key, static_cast<std::int32_t>(cell.key));
                    if (onlyOrigin != 0 && cv.node != onlyOrigin)
                        continue;
                    if (cv.wall > change.hlc.wall
                        || (cv.wall == change.hlc.wall && cv.logic > change.hlc.logic)) {
                        change.hlc.wall = cv.wall;
                        change.hlc.logic = cv.logic;
                        change.origin = cv.node;
                    }
                    change.cells.push_back(std::move(cell));
                    change.versions.push_back(cv);
                }
                if (onlyOrigin != 0 && change.cells.empty())
                    continue;
                if (onlyOrigin != 0)
                    change.origin = onlyOrigin;

                out.push_back(std::move(change));
            }

            auto appended = appendTombstones();
            if (!appended.has_value())
                return ll::forwardError(appended.error());
            return out;
        }
        namespace detail {
            std::string encodeSnapshotCursor(std::string_view table, std::string_view key) {
                std::string out = std::to_string(table.size());
                out.push_back(':');
                out.append(table);
                out.append(key);
                return out;
            }

            bool decodeSnapshotCursor(
                std::string const& cursor, std::string& table, std::string& key
            ) {
                auto colon = cursor.find(':');
                if (colon == std::string::npos || colon == 0 || colon > 10)
                    return false;
                std::size_t len = 0;
                auto [ptr, ec] = std::from_chars(
                    cursor.data(), cursor.data() + colon, len
                );
                if (ec != std::errc() || ptr != cursor.data() + colon)
                    return false;
                if (cursor.size() < colon + 1 + len)
                    return false;
                table = cursor.substr(colon + 1, len);
                key = cursor.substr(colon + 1 + len);
                return true;
            }

            ll::Expected<std::vector<std::string>> snapshotTableNames(DatasetState& dataset) {
                std::vector<std::string> tables;
                for (auto const& entry : dataset.store->syncRuntime()->tableList(dataset.name)) {
                    if (std::find(tables.begin(), tables.end(), entry.first) == tables.end())
                        tables.push_back(entry.first);
                }
                auto stored = journal::listSchemas(*dataset.store);
                if (!stored.has_value())
                    return ll::forwardError(stored.error());
                for (auto const& schema : stored.value()) {
                    if (std::find(tables.begin(), tables.end(), schema.name) == tables.end())
                        tables.push_back(schema.name);
                }
                std::sort(tables.begin(), tables.end());
                return tables;
            }

            struct SnapshotLiveKey {
                std::string physical;
                std::string logical;
            };

            struct SnapshotTombstone {
                std::string key;
                CellVersion version;
            };

            ll::Expected<std::vector<SnapshotLiveKey>> snapshotLiveKeys(
                DatasetState& dataset, TableEntry const& entry, std::string const& table,
                OriginId onlyOrigin, std::string const& afterKey, std::size_t limit
            ) {
                std::vector<SnapshotLiveKey> out;
                BlockId rootId = 0;
                std::string keyExpr = "b.name";
                std::string sideName;
                if (entry.timeFold) {
                    auto root = dataset.store->idOf(0, timeFoldRootName(table));
                    if (!root.has_value())
                        return ll::forwardError(root.error());
                    if (!root->has_value())
                        return out;
                    rootId = **root;
                } else {
                    if (!entry.core.has_value())
                        return ll::makeStringError("sync table has no typed core: " + table);
                    auto core = *entry.core;
                    rootId = core.root();
                    if (rootId == 0)
                        return ll::makeStringError("sync table root is missing: " + table);
                    if (auto slot = entry.schema.rowXuidSlot(); slot.has_value()) {
                        sideName = sideTableOf(rootId);
                        std::string column = quoteIdent(entry.schema.columns[*slot].name);
                        keyExpr = "CASE WHEN COALESCE(s." + column + ",'')<>''"
                                  " THEN 'x:'||s." + column
                                  + " ELSE 'l:"
                                  + std::to_string(dataset.store->syncRuntime()->config().nodeId)
                                  + ":'||b.name END";
                    }
                }
                std::string sql = "SELECT b.name, " + keyExpr + " AS k FROM block b";
                if (!sideName.empty())
                    sql += " LEFT JOIN " + quoteIdent(sideName) + " s ON s.id=b.id";
                sql += " WHERE b.parent=? AND b.kind=? AND b.state<8 AND (" + keyExpr + ")>?";
                std::vector<BlockProp> params;
                params.push_back(intCell(0, static_cast<std::int64_t>(rootId)));
                params.push_back(intCell(0, static_cast<std::int64_t>(kTypedRowKind)));
                params.push_back(textCell(0, afterKey));
                if (onlyOrigin != 0) {
                    sql += " AND EXISTS (SELECT 1 FROM _sync_cells c WHERE c.tbl=? AND c.key=("
                        + keyExpr + ") AND c.col>=0 AND c.node=?)";
                    params.push_back(textCell(0, table));
                    params.push_back(intCell(0, static_cast<std::int64_t>(onlyOrigin)));
                }
                sql += " ORDER BY k LIMIT ?";
                params.push_back(intCell(0, static_cast<std::int64_t>(limit)));
                auto result = dataset.store->withQuery(
                    "syncSnapLive:" + table, sql, params,
                    [&](SQLite::Statement& statement) {
                        SnapshotLiveKey key;
                        key.physical = statement.getColumn(0).getString();
                        key.logical = statement.getColumn(1).getString();
                        out.push_back(std::move(key));
                    }
                );
                if (!result.has_value())
                    return ll::forwardError(result.error());
                return out;
            }

            ll::Expected<std::vector<SnapshotTombstone>> snapshotTombstones(
                BlockStore& store, std::string const& table, OriginId onlyOrigin,
                std::string const& afterKey, std::size_t limit
            ) {
                std::vector<SnapshotTombstone> out;
                if (onlyOrigin == 0 || limit == 0)
                    return out;
                std::vector<BlockProp> params;
                params.push_back(textCell(0, table));
                params.push_back(intCell(0, static_cast<std::int64_t>(onlyOrigin)));
                params.push_back(textCell(0, afterKey));
                params.push_back(intCell(0, static_cast<std::int64_t>(limit)));
                auto result = store.withQuery(
                    "syncSnapTombs:" + table,
                    "SELECT key,wall,logic,node,fence FROM _sync_cells"
                    " WHERE tbl=? AND col=-1 AND node=? AND key>? ORDER BY key LIMIT ?",
                    params,
                    [&](SQLite::Statement& statement) {
                        SnapshotTombstone tomb;
                        tomb.key = statement.getColumn(0).getString();
                        tomb.version.wall = statement.getColumn(1).getInt64();
                        tomb.version.logic = static_cast<std::uint32_t>(statement.getColumn(2).getInt64());
                        tomb.version.node = static_cast<NodeId>(statement.getColumn(3).getInt64());
                        tomb.version.fence = static_cast<std::uint64_t>(statement.getColumn(4).getInt64());
                        out.push_back(std::move(tomb));
                    }
                );
                if (!result.has_value())
                    return ll::forwardError(result.error());
                return out;
            }

            ll::Expected<std::vector<RowChange>> snapshotTablePage(
                DatasetState& dataset, TableEntry const& entry, std::string const& table,
                OriginId onlyOrigin, std::string const& afterKey, std::size_t limit
            ) {
                std::vector<RowChange> out;
                if (limit == 0)
                    return out;
                auto lives = snapshotLiveKeys(dataset, entry, table, onlyOrigin, afterKey, limit);
                if (!lives.has_value())
                    return ll::forwardError(lives.error());
                auto tombs = snapshotTombstones(*dataset.store, table, onlyOrigin, afterKey, limit);
                if (!tombs.has_value())
                    return ll::forwardError(tombs.error());
                if (lives->empty() && tombs->empty())
                    return out;

                std::vector<std::string> liveKeys;
                liveKeys.reserve(lives->size());
                for (auto const& live : *lives)
                    liveKeys.push_back(live.logical);
                auto versions = journal::readCellVersionsBatch(*dataset.store, table, liveKeys);
                if (!versions.has_value())
                    return ll::forwardError(versions.error());
                auto versionOf = [&](std::string const& key, std::int32_t slot) -> CellVersion {
                    auto found = versions->find(key);
                    if (found == versions->end())
                        return {};
                    auto version = findVersion(found->second, slot);
                    return version.has_value() ? *version : CellVersion{};
                };

                std::optional<LOICollection::data::detail::TypedTableCore> core;
                if (!entry.timeFold) {
                    if (!entry.core.has_value())
                        return ll::makeStringError("sync table has no typed core: " + table);
                    core = *entry.core;
                }
                TimeFoldColumns timeColumns{};
                BlockId timeRoot = 0;
                if (entry.timeFold) {
                    auto root = dataset.store->idOf(0, timeFoldRootName(table));
                    if (!root.has_value())
                        return ll::forwardError(root.error());
                    if (!root->has_value())
                        return out;
                    timeRoot = **root;
                    auto columns = timeFoldColumns(*dataset.store);
                    if (!columns.has_value())
                        return ll::forwardError(columns.error());
                    timeColumns = *columns;
                }

                auto buildLive = [&](SnapshotLiveKey const& live) -> ll::Expected<std::optional<RowChange>> {
                    RowChange change;
                    change.table = table;
                    change.key = live.logical;
                    change.kind = ChangeKind::Upsert;
                    change.origin = 0;
                    if (entry.timeFold) {
                        auto record = dataset.store->load(timeRoot, live.physical);
                        if (!record.has_value())
                            return std::optional<RowChange>{};
                        if (record->state == BlockLifecycle::Deleted)
                            return std::optional<RowChange>{};
                        PropKey keys[] = {
                            timeColumns.bucket, timeColumns.count, timeColumns.sum,
                            timeColumns.min, timeColumns.max
                        };
                        for (std::size_t slot = 0; slot < 5; ++slot) {
                            bool found = false;
                            std::int64_t value = 0;
                            for (auto const& prop : record->props) {
                                if (prop.key != keys[slot])
                                    continue;
                                found = true;
                                value = prop.intValue;
                                break;
                            }
                            if (!found)
                                continue;
                            auto cv = versionOf(change.key, static_cast<std::int32_t>(slot));
                            if (onlyOrigin != 0 && cv.node != onlyOrigin)
                                continue;
                            change.cells.push_back(intCell(static_cast<PropKey>(slot), value));
                            change.versions.push_back(cv);
                            if (cv.wall > change.hlc.wall
                                || (cv.wall == change.hlc.wall && cv.logic > change.hlc.logic)) {
                                change.hlc.wall = cv.wall;
                                change.hlc.logic = cv.logic;
                                change.origin = cv.node;
                            }
                            if (cv.fence > change.fence)
                                change.fence = cv.fence;
                        }
                        if (onlyOrigin != 0 && change.cells.empty())
                            return std::optional<RowChange>{};
                        if (onlyOrigin != 0)
                            change.origin = onlyOrigin;
                        return std::optional<RowChange>{ std::move(change) };
                    }

                    auto data = core->getRowMap(live.physical);
                    if (!data.has_value())
                        return ll::forwardError(data.error());
                    auto const& schema = entry.schema;
                    for (std::size_t slot = 0; slot < schema.columns.size(); ++slot) {
                        auto it = data->find(schema.columns[slot].name);
                        if (it == data->end())
                            continue;
                        auto cell = normalizeCell(
                            textCell(static_cast<PropKey>(slot), it->second),
                            schema.columns[slot].affinity
                        );
                        auto cv = versionOf(change.key, static_cast<std::int32_t>(cell.key));
                        if (onlyOrigin != 0 && cv.node != onlyOrigin)
                            continue;
                        if (cv.wall > change.hlc.wall
                            || (cv.wall == change.hlc.wall && cv.logic > change.hlc.logic)) {
                            change.hlc.wall = cv.wall;
                            change.hlc.logic = cv.logic;
                            change.origin = cv.node;
                        }
                        if (cv.fence > change.fence)
                            change.fence = cv.fence;
                        change.cells.push_back(std::move(cell));
                        change.versions.push_back(cv);
                    }
                    if (onlyOrigin != 0 && change.cells.empty())
                        return std::optional<RowChange>{};
                    if (onlyOrigin != 0)
                        change.origin = onlyOrigin;
                    return std::optional<RowChange>{ std::move(change) };
                };

                std::size_t li = 0;
                std::size_t ti = 0;
                std::string lastLiveKey;
                while (out.size() < limit && (li < lives->size() || ti < tombs->size())) {
                    bool takeLive = li < lives->size()
                        && (ti >= tombs->size() || (*lives)[li].logical <= (*tombs)[ti].key);
                    if (takeLive) {
                        auto const& live = (*lives)[li++];
                        if (!lastLiveKey.empty() && live.logical == lastLiveKey)
                            continue;
                        lastLiveKey = live.logical;
                        auto built = buildLive(live);
                        if (!built.has_value())
                            return ll::forwardError(built.error());
                        if (!built->has_value())
                            continue;
                        out.push_back(std::move(**built));
                        if (ti < tombs->size() && (*tombs)[ti].key == live.logical)
                            ++ti;
                        continue;
                    }
                    auto const& tomb = (*tombs)[ti++];
                    RowChange change;
                    change.table = table;
                    change.key = tomb.key;
                    change.kind = ChangeKind::Delete;
                    change.origin = onlyOrigin;
                    change.fence = tomb.version.fence;
                    change.hlc = Hlc{ tomb.version.wall, tomb.version.logic };
                    out.push_back(std::move(change));
                }
                return out;
            }
        }

        ll::Expected<SnapshotPage> snapshotPage(
            DatasetState& dataset, OriginId onlyOrigin,
            std::string const& afterKey, std::size_t limit
        ) {
            SnapshotPage page;
            if (!dataset.store)
                return ll::makeStringError("sync dataset store is missing");
            if (limit == 0)
                return page;
            std::string afterTable;
            std::string afterRowKey;
            bool hasCursor = !afterKey.empty();
            if (hasCursor
                && !detail::decodeSnapshotCursor(afterKey, afterTable, afterRowKey))
                return ll::makeStringError("invalid snapshot cursor");
            auto tables = detail::snapshotTableNames(dataset);
            if (!tables.has_value())
                return ll::forwardError(tables.error());
            for (auto const& table : tables.value()) {
                if (hasCursor && table < afterTable)
                    continue;
                auto entry = ensureTable(dataset, table);
                if (!entry.has_value()) {
                    dataset.store->syncRuntime()->logWarn(
                        "DatabaseSync snapshot table '" + table + "' failed: "
                        + entry.error().message()
                    );
                    continue;
                }
                std::string startKey;
                if (hasCursor && table == afterTable)
                    startKey = afterRowKey;
                auto rows = detail::snapshotTablePage(
                    dataset, *entry, table, onlyOrigin, startKey, limit - page.rows.size()
                );
                if (!rows.has_value()) {
                    dataset.store->syncRuntime()->logWarn(
                        "DatabaseSync snapshot table '" + table + "' failed: "
                        + rows.error().message()
                    );
                    continue;
                }
                for (auto& row : rows.value())
                    page.rows.push_back(std::move(row));
                if (page.rows.size() >= limit)
                    break;
            }
            if (!page.rows.empty()) {
                auto const& last = page.rows.back();
                page.nextKey = detail::encodeSnapshotCursor(last.table, last.key);
            }
            return page;
        }

    }
}
