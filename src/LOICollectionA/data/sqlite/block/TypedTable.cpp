#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <SQLiteCpp/SQLiteCpp.h>

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/data/sqlite/block/BlockError.h"
#include "LOICollectionA/data/sqlite/block/TypedTable.h"

#include "LOICollectionA/data/sync/IdentityStore.h"
#include "LOICollectionA/data/sync/SyncCapture.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"

namespace LOICollection::data {
    namespace {
        std::atomic<std::uint64_t>& revisionStorage() noexcept {
            static std::atomic<std::uint64_t> revision{ 1 };
            return revision;
        }

        std::mutex& indexMutex() noexcept {
            static std::mutex mutex;
            return mutex;
        }

        std::string affinityName(CellAffinity affinity) {
            switch (affinity) {
                case CellAffinity::Integer: return "INTEGER";
                case CellAffinity::Real: return "REAL";
                case CellAffinity::Blob: return "BLOB";
                default: return "TEXT";
            }
        }

        std::string sideNameOf(BlockId root) {
            return "col_" + std::to_string(root);
        }

        BlockProp intParam(std::int64_t value) {
            BlockProp prop;
            prop.type = PayloadType::Int;
            prop.intValue = value;
            return prop;
        }

        BlockProp parentParamOf(BlockId id) {
            return intParam(id);
        }

        std::string columnString(SQLite::Column const& column) {
            auto const* text = column.getText();
            auto size = static_cast<std::size_t>(column.getBytes());
            return text != nullptr && size != 0 ? std::string(text, size) : std::string{};
        }

        // One fixed shape for every IN batch: short tails repeat the last id.
        // This keeps a single prepared statement per query instead of one per batch size.
        constexpr std::size_t kInChunk = 500;

        std::string fixedInClause() {
            std::string sql = "(";
            sql.reserve(kInChunk * 2 + 1);
            for (std::size_t i = 0; i < kInChunk; ++i) {
                if (i)
                    sql.push_back(',');
                sql.push_back('?');
            }
            sql.push_back(')');
            return sql;
        }

        void appendFixedIds(std::vector<BlockProp>& params, std::span<const BlockId> ids, std::size_t offset) {
            std::size_t count = std::min(kInChunk, ids.size() - offset);
            for (std::size_t i = 0; i < kInChunk; ++i)
                params.push_back(intParam(ids[offset + std::min(i, count - 1)]));
        }
    }

    std::uint64_t typedTableRevision() noexcept {
        return revisionStorage().load(std::memory_order_acquire);
    }

    void bumpTypedTableRevision() noexcept {
        revisionStorage().fetch_add(1, std::memory_order_release);
    }

    std::string_view asByteView(std::vector<std::byte> const& bytes) noexcept {
        return std::string_view{ reinterpret_cast<char const*>(bytes.data()), bytes.size() };
    }

    RowCells decodeRow(std::string_view blob) {
        RowCells cells;
        if (blob.empty())
            return cells;

        PayloadReader reader(blob);
        reader.forEach([&](PayloadField const& field) -> void {
            BlockProp prop;
            prop.key = field.key;
            prop.type = field.type;
            prop.intValue = field.intValue;
            prop.realValue = field.realValue;
            prop.textValue = std::string(field.textValue);
            cells[prop.key] = std::move(prop);
        });
        return cells;
    }

    RowCells cellsOf(BlockRecord const& record) {
        if (!record.payload.empty())
            return decodeRow(asByteView(record.payload));

        RowCells cells;
        for (auto const& prop : record.props)
            cells[prop.key] = prop;
        return cells;
    }

    std::string cellToString(BlockProp const& prop) {
        switch (prop.type) {
            case PayloadType::Int: return std::to_string(prop.intValue);
            case PayloadType::Double: {
                char buf[64];
                auto [end, ec] = std::to_chars(buf, buf + sizeof(buf), prop.realValue);
                return std::string{buf, end};
            }
            case PayloadType::Text:
            case PayloadType::Blob:
                return prop.textValue;
            default:
                return std::string{};
        }
    }

    namespace detail {
        struct TypedTableCore::Impl {
            BlockStore* store = nullptr;
            std::string name;
            BlockId root = 0;
            std::string side;
            TypedRowMode mode = TypedRowMode::Named;
            std::uint32_t version = 1;
            std::string typeName;
            std::string metaKey;
            std::vector<Column> columns;
            std::vector<std::string> quoted;
            mutable std::unordered_set<std::size_t> indexedColumns;
            int rowXuidSlot = -1;
            std::vector<std::pair<std::size_t, std::size_t>> refXuidSlots;

            bool indexedAt(PropKey key) const {
                auto slot = static_cast<std::size_t>(key);
                return slot < columns.size() && columns[slot].indexed;
            }

            std::string const& quotedAt(std::size_t slot) const { return quoted[slot]; }

            std::string sideFingerprint() const {
                std::string fingerprint;
                for (std::size_t i = 0; i < columns.size(); ++i) {
                    if (i)
                        fingerprint.push_back(',');
                    fingerprint.append(columns[i].name);
                    fingerprint.push_back(':');
                    fingerprint.append(affinityName(columns[i].affinity));
                }
                return fingerprint;
            }

            std::string sideDdl() const {
                std::string sql = "CREATE TABLE IF NOT EXISTS \"" + side + "\"(id INTEGER PRIMARY KEY";
                for (std::size_t i = 0; i < columns.size(); ++i) {
                    sql += ",";
                    sql += quoted[i];
                    sql += " ";
                    sql += affinityName(columns[i].affinity);
                }
                sql += ")";
                return sql;
            }

            std::string sideIndexDdl(std::size_t slot) const {
                return "CREATE INDEX IF NOT EXISTS \"" + side + "_" + std::to_string(slot)
                     + "\" ON \"" + side + "\"(" + quoted[slot] + ")";
            }

            void ensureColumnIndex(std::size_t slot) {
                if (slot >= columns.size() || !columns[slot].indexed)
                    return;

                std::lock_guard<std::mutex> lock(indexMutex());
                if (indexedColumns.contains(slot))
                    return;

                auto result = store->exec(sideIndexDdl(slot));
                if (result.has_value())
                    indexedColumns.insert(slot);
            }

            void ensureAllColumnIndexes() {
                for (std::size_t i = 0; i < columns.size(); ++i)
                    ensureColumnIndex(i);
            }

            static BlockProp serializeCell(BlockProp const& prop, CellAffinity affinity) {
                BlockProp out;
                out.key = prop.key;
                if (affinity == CellAffinity::Integer) {
                    out.type = PayloadType::Int;
                    if (prop.type == PayloadType::Int) {
                        out.intValue = prop.intValue;
                    } else {
                        std::int64_t value = 0;
                        auto [ptr, ec] = std::from_chars(
                            prop.textValue.data(), prop.textValue.data() + prop.textValue.size(), value
                        );
                        out.intValue = (ec == std::errc()) ? value : 0;
                    }

                } else if (affinity == CellAffinity::Real) {
                    out.type = PayloadType::Double;
                    if (prop.type == PayloadType::Double) {
                        out.realValue = prop.realValue;
                    } else {
                        double value = 0.0;
                        auto [ptr, ec] = std::from_chars(
                            prop.textValue.data(), prop.textValue.data() + prop.textValue.size(), value
                        );
                        out.realValue = (ec == std::errc()) ? value : 0.0;
                    }

                } else if (affinity == CellAffinity::Blob) {
                    out.type = PayloadType::Blob;
                    out.textValue = prop.type == PayloadType::Blob
                        ? prop.textValue
                        : cellToString(prop);
                } else {
                    out.type = PayloadType::Text;
                    out.textValue = cellToString(prop);
                }

                return out;
            }

            static std::optional<BlockProp> readColumn(
                SQLite::Statement& statement, int column, PropKey key, CellAffinity affinity) {
                auto const& sqlColumn = statement.getColumn(column);
                if (sqlColumn.isNull())
                    return std::nullopt;

                BlockProp prop;
                prop.key = key;
                if (affinity == CellAffinity::Integer) {
                    prop.type = PayloadType::Int;
                    prop.intValue = sqlColumn.getInt64();
                } else if (affinity == CellAffinity::Real) {
                    prop.type = PayloadType::Double;
                    prop.realValue = sqlColumn.getDouble();
                } else if (affinity == CellAffinity::Blob) {
                    prop.type = PayloadType::Blob;
                    auto const* data = static_cast<char const*>(sqlColumn.getBlob());
                    auto size = static_cast<std::size_t>(sqlColumn.getBytes());
                    if (data != nullptr && size != 0)
                        prop.textValue.assign(data, size);
                } else {
                    prop.type = PayloadType::Text;
                    auto const* text = sqlColumn.getText();
                    auto size = static_cast<std::size_t>(sqlColumn.getBytes());
                    if (text != nullptr && size != 0)
                        prop.textValue.assign(text, size);
                }

                return prop;
            }

            static std::optional<BlockProp> readSideValue(
                SQLite::Statement& statement, int cellColumn, int payloadColumn, int propColumn,
                PropKey key, CellAffinity affinity
            ) {
                if (auto cell = readColumn(statement, cellColumn, key, affinity); cell.has_value())
                    return cell;

                if (auto payload = statement.getColumn(payloadColumn);
                    !payload.isNull() && payload.getBytes() > 0) {
                    std::string_view bytes(
                        static_cast<char const*>(payload.getBlob()),
                        static_cast<std::size_t>(payload.getBytes())
                    );

                    auto field = PayloadReader(bytes).find(key);
                    if (!field.has_value())
                        return std::nullopt;

                    BlockProp prop;
                    prop.key = field->key;
                    prop.type = field->type;
                    prop.intValue = field->intValue;
                    prop.realValue = field->realValue;
                    prop.textValue.assign(field->textValue);
                    return prop;
                }

                if (statement.getColumn(propColumn).isNull())
                    return std::nullopt;

                BlockProp prop;
                prop.key = key;
                prop.type = static_cast<PayloadType>(statement.getColumn(propColumn).getInt());
                prop.intValue = statement.getColumn(propColumn + 1).getInt64();
                prop.realValue = statement.getColumn(propColumn + 2).getDouble();
                prop.textValue = columnString(statement.getColumn(propColumn + 3));
                return prop;
            }

            std::string rowUpsertSql(std::span<const BlockProp> cells) const {
                std::string sql = "INSERT INTO \"" + side + "\"(id";
                std::string updates;
                for (auto const& cell : cells) {
                    auto const& q = quotedAt(static_cast<std::size_t>(cell.key));
                    sql += "," + q;
                    if (!updates.empty())
                        updates.push_back(',');
                    updates += q + "=excluded." + q;
                }

                sql += ") VALUES(?";
                for (std::size_t i = 0; i < cells.size(); ++i)
                    sql += ",?";
                sql += ") ON CONFLICT(id) DO UPDATE SET ";
                sql += updates;
                return sql;
            }

            std::string rowUpsertAtSql(std::span<const BlockProp> cells) const {
                std::string sql = "INSERT INTO \"" + side + "\"(id";
                std::string updates;
                for (auto const& cell : cells) {
                    auto const& q = quotedAt(static_cast<std::size_t>(cell.key));
                    sql += "," + q;
                    if (!updates.empty())
                        updates.push_back(',');
                    updates += q + "=excluded." + q;
                }

                sql += ") SELECT id";
                for (std::size_t i = 0; i < cells.size(); ++i)
                    sql += ",?";
                sql += " FROM block WHERE parent=? AND name=? AND state<8 LIMIT 1"
                       " ON CONFLICT(id) DO UPDATE SET ";
                sql += updates;
                return sql;
            }

            std::string rowUpsertKey(std::string_view prefix, std::span<const BlockProp> cells) const {
                std::string key(prefix);
                key += side;
                key.push_back(':');
                for (auto const& cell : cells)
                    key += std::to_string(cell.key) + ",";
                return key;
            }

            void enrichCells(std::string_view rowKey, std::vector<BlockProp>& cells) const {
                auto appendText = [&](std::size_t slot, std::string const& text) {
                    BlockProp cell;
                    cell.key = static_cast<PropKey>(slot);
                    cell.type = PayloadType::Text;
                    cell.textValue = text;
                    cells.push_back(std::move(cell));
                };

                auto findCell = [&](std::size_t slot) -> BlockProp const* {
                    for (auto const& cell : cells)
                        if (cell.key == static_cast<PropKey>(slot))
                            return &cell;
                    return nullptr;
                };

                if (this->rowXuidSlot >= 0
                    && findCell(static_cast<std::size_t>(this->rowXuidSlot)) == nullptr) {
                    if (auto xuid = store->syncRuntime()->identities().xuidOf(rowKey);
                        xuid.has_value() && !xuid->empty())
                        appendText(static_cast<std::size_t>(this->rowXuidSlot), *xuid);
                }

                for (auto const& [sourceSlot, xuidSlot] : this->refXuidSlots) {
                    if (findCell(xuidSlot) != nullptr)
                        continue;

                    auto const* source = findCell(sourceSlot);
                    if (source == nullptr)
                        continue;

                    std::string sourceUuid = (source->type == PayloadType::Text || source->type == PayloadType::Blob)
                        ? source->textValue
                        : cellToString(*source);
                    if (sourceUuid.empty())
                        continue;

                    if (auto xuid = store->syncRuntime()->identities().xuidOf(sourceUuid);
                        xuid.has_value() && !xuid->empty())
                        appendText(xuidSlot, *xuid);
                }
            }

            ll::Expected<void> writeRow(BlockId id, std::span<const BlockProp> cells) {
                std::string sql = rowUpsertSql(cells);
                std::string key = rowUpsertKey("sideRow:", cells);

                std::vector<BlockProp> params;
                params.reserve(cells.size() + 1);
                params.push_back(intParam(id));
                params.insert(params.end(), cells.begin(), cells.end());

                auto result = store->execCells(key, sql, params);
                if (!result.has_value())
                    return ll::makeStringError(result.error().message());

                return {};
            }

            ll::Expected<bool> writeRowAt(
                BlockId parent, std::string_view rowName, std::span<const BlockProp> cells) {
                std::string sql = rowUpsertAtSql(cells);
                std::string key = rowUpsertKey("sideRowAt:", cells);

                std::vector<BlockProp> params;
                params.reserve(cells.size() + 2);
                params.insert(params.end(), cells.begin(), cells.end());
                params.push_back(parentParamOf(parent));
                BlockProp name;
                name.type = PayloadType::Text;
                name.textValue = std::string(rowName);
                params.push_back(std::move(name));

                auto result = store->execCells(key, sql, params);
                if (!result.has_value())
                    return ll::makeStringError(result.error().message());

                return result.value() > 0;
            }

            ll::Expected<RowCells> readSideCells(BlockId id) {
                std::string sql = "SELECT s.id";
                for (std::size_t i = 0; i < columns.size(); ++i)
                    sql += ",s." + quoted[i];
                sql += ",b.payload FROM (SELECT ? AS id) q"
                       " LEFT JOIN \"" + side + "\" s ON s.id=q.id"
                       " LEFT JOIN block b ON b.id=q.id";

                BlockProp idParam = intParam(id);
                RowCells cells;
                bool hasSide = false;
                bool hasPayload = false;

                auto result = store->withQuery(
                    "sideRow:" + side, sql, std::span<const BlockProp>(&idParam, 1),
                    [&](SQLite::Statement& statement) {
                        if (!statement.getColumn(0).isNull()) {
                            hasSide = true;
                            for (std::size_t i = 0; i < columns.size(); ++i) {
                                auto prop = readColumn(
                                    statement, static_cast<int>(i + 1), static_cast<PropKey>(i),
                                    columns[i].affinity
                                );
                                if (prop.has_value())
                                    cells[static_cast<PropKey>(i)] = std::move(*prop);
                            }
                            return;
                        }

                        auto const& payloadColumn = statement.getColumn(static_cast<int>(columns.size() + 1));
                        if (!payloadColumn.isNull() && payloadColumn.getBytes() > 0) {
                            hasPayload = true;
                            std::string_view bytes(
                                static_cast<char const*>(payloadColumn.getBlob()),
                                static_cast<std::size_t>(payloadColumn.getBytes())
                            );
                            cells = decodeRow(bytes);
                        }
                    }
                );

                if (!result.has_value())
                    return ll::makeStringError(result.error().message());

                if (hasSide || hasPayload)
                    return cells;

                auto record = store->load(id);
                if (!record.has_value())
                    return ll::makeStringError(record.error().message());

                return cellsOf(record.value());
            }

            struct SideRow {
                BlockId id = 0;
                bool side = false;
                bool payload = false;
                RowCells cells;
            };

            ll::Expected<std::optional<SideRow>> readSideAt(BlockId parent, std::string_view rowName) {
                std::string sql = "SELECT b.id,s.id";
                for (std::size_t i = 0; i < columns.size(); ++i)
                    sql += ",s." + quoted[i];
                sql += ",b.payload FROM block b"
                       " LEFT JOIN \"" + side + "\" s ON s.id=b.id"
                       " WHERE b.parent=? AND b.name=? AND b.state<8 LIMIT 1";

                BlockProp parentParam = parentParamOf(parent);
                BlockProp nameParam;
                nameParam.type = PayloadType::Text;
                nameParam.textValue = std::string(rowName);
                BlockProp params[] = { parentParam, nameParam };

                std::optional<SideRow> out;
                auto result = store->withQuery(
                    "sideAt:" + side, sql, params,
                    [&](SQLite::Statement& statement) {
                        SideRow row;
                        row.id = statement.getColumn(0).getInt64();
                        if (!statement.getColumn(1).isNull()) {
                            row.side = true;
                            for (std::size_t i = 0; i < columns.size(); ++i) {
                                auto prop = readColumn(
                                    statement, static_cast<int>(i + 2), static_cast<PropKey>(i),
                                    columns[i].affinity
                                );
                                if (prop.has_value())
                                    row.cells[static_cast<PropKey>(i)] = std::move(*prop);
                            }
                        } else {
                            auto const& payloadColumn = statement.getColumn(static_cast<int>(columns.size() + 2));
                            if (!payloadColumn.isNull() && payloadColumn.getBytes() > 0) {
                                row.payload = true;
                                std::string_view bytes(
                                    static_cast<char const*>(payloadColumn.getBlob()),
                                    static_cast<std::size_t>(payloadColumn.getBytes())
                                );
                                row.cells = decodeRow(bytes);
                            }
                        }
                        out = std::move(row);
                    }
                );

                if (!result.has_value())
                    return ll::makeStringError(result.error().message());

                return out;
            }

            BlockProp conditionProp(std::size_t slot, std::string const& value) const {
                BlockProp prop;
                prop.key = static_cast<PropKey>(slot);
                prop.textValue = value;

                if (columns[slot].affinity == CellAffinity::Integer) {
                    std::int64_t parsed{};
                    auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), parsed);
                    if (ec == std::errc() && ptr == value.data() + value.size()) {
                        prop.type = PayloadType::Int;
                        prop.intValue = parsed;
                        return prop;
                    }
                } else if (columns[slot].affinity == CellAffinity::Real) {
                    double parsed{};
                    auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), parsed);
                    if (ec == std::errc() && ptr == value.data() + value.size()) {
                        prop.type = PayloadType::Double;
                        prop.realValue = parsed;
                        return prop;
                    }
                }

                prop.type = PayloadType::Text;
                return prop;
            }

            std::string findConditions(
                FindMode mode, std::vector<std::pair<PropKey, std::string>> const& conditions,
                std::vector<BlockProp>& params
            ) const {
                std::string where;
                for (std::size_t i = 0; i < conditions.size(); ++i) {
                    auto const& [column, value] = conditions[i];
                    auto slot = static_cast<std::size_t>(column);
                    if (i)
                        where += (mode == FindMode::Or ? " OR " : " AND ");
                    where += "s." + quotedAt(slot) + " = ?";
                    params.push_back(conditionProp(slot, value));
                }
                return where;
            }

            std::string conditionsKey(
                FindMode mode, std::vector<std::pair<PropKey, std::string>> const& conditions
            ) const {
                std::string key = mode == FindMode::And ? ":A:" : ":O:";
                for (auto const& [column, value] : conditions)
                    key += std::to_string(column) + ",";
                return key;
            }

            void ensureConditionIndexes(
                std::vector<std::pair<PropKey, std::string>> const& conditions
            ) {
                for (auto const& [column, value] : conditions)
                    ensureColumnIndex(static_cast<std::size_t>(column));
            }

            ll::Expected<BlockId> ensureRoot() {
                if (root != 0)
                    return root;

                auto loaded = store->load(0, name);
                if (loaded.has_value()) {
                    root = loaded.value().id;
                    return root;
                }

                auto created = store->createBlock(0, 0, name);
                if (!created.has_value())
                    return ll::makeStringError(created.error().message());

                root = created.value();
                return root;
            }

            ll::Expected<void> ensureSide() {
                auto stored = store->metaGet("sidecol:" + name);
                if (!stored.has_value())
                    return ll::makeStringError(stored.error().message());

                std::string want = sideFingerprint();
                if (stored.value().has_value() && stored.value().value() == want)
                    return {};

                std::unordered_map<BlockId, RowCells> oldSide;
                {
                    std::size_t count = 0;
                    auto info = store->withQuery(
                        "sideInfo:" + side, "PRAGMA table_info(\"" + side + "\")",
                        std::span<const BlockProp>(),
                        [&](SQLite::Statement&) { ++count; }
                    );
                    if (!info.has_value())
                        return ll::makeStringError(info.error().message());

                    if (count > 1) {
                        auto snapshot = store->withQuery(
                            "sideSnap:" + side, "SELECT * FROM \"" + side + "\"",
                            std::span<const BlockProp>(),
                            [&](SQLite::Statement& statement) {
                                BlockId id = statement.getColumn(0).getInt64();
                                RowCells cells;
                                for (std::size_t j = 1; j < count; ++j) {
                                    auto column = static_cast<PropKey>(j - 1);
                                    BlockProp prop;
                                    prop.key = column;
                                    prop.type = PayloadType::Text;
                                    auto const& sqlColumn = statement.getColumn(static_cast<int>(j));
                                    if (sqlColumn.isNull())
                                        continue;
                                    auto const* text = sqlColumn.getText();
                                    auto size = static_cast<std::size_t>(sqlColumn.getBytes());
                                    if (text != nullptr && size != 0)
                                        prop.textValue.assign(text, size);
                                    cells[column] = std::move(prop);
                                }
                                oldSide[id] = std::move(cells);
                            }
                        );
                        if (!snapshot.has_value())
                            return ll::makeStringError(snapshot.error().message());
                    }
                }

                auto batch = WriteBatch::begin(*store);
                if (!batch.has_value())
                    return ll::makeStringError(batch.error().message());

                auto dropped = (*batch)->exec("DROP TABLE IF EXISTS \"" + side + "\"");
                if (!dropped.has_value())
                    return ll::makeStringError(dropped.error().message());

                auto made = (*batch)->exec(sideDdl());
                if (!made.has_value())
                    return ll::makeStringError(made.error().message());

                std::string insert = "INSERT OR REPLACE INTO \"" + side + "\"(id";
                for (std::size_t i = 0; i < columns.size(); ++i)
                    insert += "," + quoted[i];
                insert += ") VALUES(?";
                for (std::size_t i = 0; i < columns.size(); ++i)
                    insert += ",?";
                insert += ")";

                auto rows = store->records(root, mode == TypedRowMode::Identity ? kTypedRecordKind : kTypedRowKind, 0);
                if (!rows.has_value())
                    return ll::makeStringError(rows.error().message());

                for (auto const& record : rows.value()) {
                    if (record.state == BlockLifecycle::Deleted)
                        continue;

                    RowCells cells = cellsOf(record);
                    if (auto it = oldSide.find(record.id); it != oldSide.end()) {
                        for (auto const& [key, prop] : it->second)
                            cells[key] = prop;
                    }

                    bool any = false;
                    std::vector<BlockProp> params;
                    params.reserve(columns.size() + 1);
                    params.push_back(intParam(record.id));
                    for (std::size_t i = 0; i < columns.size(); ++i) {
                        auto it = cells.find(static_cast<PropKey>(i));
                        BlockProp value;
                        value.key = static_cast<PropKey>(i);
                        if (it == cells.end()) {
                            value.type = PayloadType::Null;
                            params.push_back(std::move(value));
                            continue;
                        }
                        any = true;
                        params.push_back(serializeCell(it->second, columns[i].affinity));
                    }

                    if (!any)
                        continue;

                    auto inserted = (*batch)->execCellsUntracked("sideBackfill:" + side, insert, params);
                    if (!inserted.has_value())
                        return ll::makeStringError(inserted.error().message());
                }

                auto wroteMeta = store->metaSet("sidecol:" + name, want);
                if (!wroteMeta.has_value())
                    return ll::makeStringError(wroteMeta.error().message());

                auto committed = (*batch)->commit();
                if (!committed.has_value())
                    return ll::makeStringError(committed.error().message());

                return {};
            }

            ll::Expected<void> backfillIndexes() {
                auto children = store->children(root, -1);
                if (!children.has_value())
                    return ll::makeStringError(children.error().message());

                auto batch = WriteBatch::begin(*store);
                if (!batch.has_value())
                    return ll::makeStringError(batch.error().message());

                for (auto id : children.value()) {
                    auto record = store->load(id);
                    if (!record.has_value() || record.value().state == BlockLifecycle::Deleted)
                        continue;

                    auto cells = cellsOf(record.value());
                    for (auto const& [key, prop] : cells) {
                        if (!indexedAt(key))
                            continue;

                        auto text = cellToString(prop);
                        auto result = (*batch)->setProp(
                            id, key, prop.type, prop.intValue, prop.realValue, text
                        );
                        if (!result.has_value())
                            return ll::makeStringError(result.error().message());
                    }
                }

                auto committed = (*batch)->commit();
                if (!committed.has_value())
                    return ll::makeStringError(committed.error().message());

                return {};
            }

            std::string rowSelectSql(std::string_view where, std::string_view order) const {
                std::string sql = "SELECT b.name";
                for (std::size_t i = 0; i < columns.size(); ++i)
                    sql += ",s." + quoted[i];
                sql += " FROM block b LEFT JOIN \"" + side + "\" s ON s.id=b.id"
                       " WHERE b.parent=? AND b.state<8";
                if (!where.empty())
                    sql += " AND (" + std::string(where) + ")";
                if (!order.empty())
                    sql += " ORDER BY " + std::string(order);
                return sql;
            }

            ll::Expected<std::vector<RowEntry>> queryRowEntries(
                std::string_view cacheKey, std::string const& sql, std::span<const BlockProp> params) {
                std::vector<RowEntry> out;
                auto result = store->withQuery(
                    cacheKey, sql, params,
                    [&](SQLite::Statement& statement) {
                        RowAccessor row;
                        for (std::size_t i = 0; i < columns.size(); ++i) {
                            auto const& column = statement.getColumn(static_cast<int>(i + 1));
                            if (column.isNull())
                                continue;

                            auto prop = readColumn(
                                statement, static_cast<int>(i + 1),
                                static_cast<PropKey>(i), columns[i].affinity
                            );
                            if (!prop.has_value())
                                continue;

                            row[columns[i].name] = cellToString(*prop);
                        }

                        out.emplace_back(columnString(statement.getColumn(0)), std::move(row));
                    }
                );
                if (!result.has_value())
                    return ll::makeStringError(result.error().message());
                return out;
            }

            ll::Expected<void> insertRecords(
                WriteBatch& batch, std::span<const BlockId> ids,
                std::span<const TypedTableCore::RowView> rows, bool replace
            ) {
                if (ids.empty())
                    return {};

                const std::size_t columnsCount = columns.size();
                const std::size_t perRow = columnsCount + 1;
                // Keep every statement comfortably below SQLite's 999-variable legacy limit.
                const std::size_t chunkSize = std::max<std::size_t>(1, std::min<std::size_t>(400, 900 / perRow));
                const std::size_t total = ids.size();
                const std::string prefix = replace
                    ? "typedInsert:" + side + ":r"
                    : "typedInsert:" + side;

                auto runRows = [&](std::size_t offset, std::size_t count, std::string_view shape) -> ll::Expected<void> {
                    std::string sql = replace
                        ? "INSERT OR REPLACE INTO \"" + side + "\"(id"
                        : "INSERT INTO \"" + side + "\"(id";
                    for (std::size_t i = 0; i < columnsCount; ++i)
                        sql += "," + quoted[i];
                    sql += ") VALUES";
                    for (std::size_t row = 0; row < count; ++row) {
                        if (row)
                            sql.push_back(',');
                        sql += "(?";
                        for (std::size_t i = 0; i < columnsCount; ++i)
                            sql += ",?";
                        sql.push_back(')');
                    }

                    std::vector<BlockProp> params;
                    params.reserve(count * perRow);
                    for (std::size_t row = 0; row < count; ++row) {
                        auto const& view = rows[offset + row];
                        if (view.size() != columnsCount)
                            return ll::makeStringError("typed row column count mismatch");

                        params.push_back(intParam(ids[offset + row]));
                        for (std::size_t column = 0; column < columnsCount; ++column) {
                            auto cell = view[column];
                            cell.key = static_cast<PropKey>(column);
                            params.push_back(std::move(cell));
                        }
                    }

                    auto inserted = batch.execCellsUntracked(
                        prefix + std::string(shape), sql, params
                    );
                    if (!inserted.has_value())
                        return ll::makeStringError(inserted.error().message());
                    return {};
                };

                // Fixed-shape statements only: full chunks, then single-row tail.
                std::size_t offset = 0;
                while (offset + chunkSize <= total) {
                    if (auto done = runRows(offset, chunkSize, ":full"); !done.has_value())
                        return ll::makeStringError(done.error().message());
                    offset += chunkSize;
                }
                while (offset < total) {
                    if (auto done = runRows(offset, 1, ":one"); !done.has_value())
                        return ll::makeStringError(done.error().message());
                    ++offset;
                }

                return {};
            }
        };

        TypedTableCore::~TypedTableCore() = default;

        ll::Expected<TypedTableCore> TypedTableCore::open(BlockStore& store, Spec spec) {
            BlockId rootId = 0;
            auto loaded = store.load(0, spec.name);
            if (loaded.has_value()) {
                rootId = loaded.value().id;
            } else {
                auto created = store.createBlock(0, 0, spec.name);
                if (!created.has_value())
                    return ll::makeStringError(created.error().message());
                rootId = created.value();
            }

            auto impl = std::make_shared<Impl>();
            impl->store = &store;
            impl->name = spec.name;
            impl->root = rootId;
            impl->mode = spec.mode;
            impl->version = spec.version;
            impl->side = sideNameOf(rootId);
            impl->columns = std::move(spec.columns);
            impl->quoted.resize(impl->columns.size());
            for (std::size_t i = 0; i < impl->columns.size(); ++i)
                impl->quoted[i] = "\"" + impl->columns[i].name + "\"";

            constexpr std::string_view xuidSuffix = "_xuid";
            for (std::size_t i = 0; i < impl->columns.size(); ++i) {
                auto const& columnName = impl->columns[i].name;
                if (columnName == "xuid") {
                    impl->rowXuidSlot = static_cast<int>(i);
                    continue;
                }
                if (!columnName.ends_with(xuidSuffix))
                    continue;

                std::string base = columnName.substr(0, columnName.size() - xuidSuffix.size());
                std::optional<std::size_t> source;
                for (std::size_t j = 0; j < impl->columns.size(); ++j) {
                    if (impl->columns[j].name == base + "_uuid" || impl->columns[j].name == base) {
                        source = j;
                        break;
                    }
                }
                if (source.has_value() && *source != i)
                    impl->refXuidSlots.emplace_back(*source, i);
            }

            impl->typeName = spec.typeName;
            if (impl->mode == TypedRowMode::Identity)
                impl->typeName += "#id";
            impl->metaKey = "schema:" + impl->name;

            std::string mask;
            for (std::size_t i = 0; i < impl->columns.size(); i += 4) {
                int value = 0;
                for (std::size_t j = 0; j < 4; ++j) {
                    if (i + j < impl->columns.size() && impl->columns[i + j].indexed)
                        value |= (1 << j);
                }
                mask.push_back("0123456789abcdef"[value]);
            }

            std::string want = std::to_string(impl->version);
            want.push_back('\x1e');
            want += impl->typeName;
            want.push_back('\x1e');
            want += std::to_string(impl->columns.size());
            want.push_back('\x1e');
            want += mask;

            bool schemaDirty = false;
            bool needIndexBackfill = false;
            auto stored = store.metaGet(impl->metaKey);
            if (!stored.has_value())
                return ll::makeStringError(stored.error().message());

            if (stored.value().has_value() && !stored.value()->empty()) {
                std::string_view value = *stored.value();
                auto a = value.find('\x1e');
                auto b = (a == std::string_view::npos) ? std::string_view::npos : value.find('\x1e', a + 1);
                auto c = (b == std::string_view::npos) ? std::string_view::npos : value.find('\x1e', b + 1);
                std::string_view storedN = (c == std::string_view::npos)
                    ? value.substr(b + 1)
                    : value.substr(b + 1, c - b - 1);
                std::string_view storedMask = (c == std::string_view::npos)
                    ? std::string_view{}
                    : value.substr(c + 1);
                if (a == std::string_view::npos || b == std::string_view::npos
                    || value.substr(0, a) != std::to_string(impl->version)
                    || value.substr(a + 1, b - a - 1) != impl->typeName)
                    return ll::makeErrorCodeError(
                        BlockError::makeErrorCode(BlockError::BlockErrorCode::SchemaMismatch)
                    );
                if (storedN != std::to_string(impl->columns.size()) || storedMask != mask)
                    schemaDirty = true;
                if (storedMask != mask)
                    needIndexBackfill = true;
            } else {
                schemaDirty = true;
            }

            TypedTableCore table(impl);
            if (needIndexBackfill && impl->mode == TypedRowMode::Named) {
                auto backfilled = impl->backfillIndexes();
                if (!backfilled.has_value())
                    return ll::makeStringError(backfilled.error().message());
            }

            auto side = impl->ensureSide();
            if (!side.has_value())
                return ll::makeStringError(side.error().message());

            impl->ensureAllColumnIndexes();

            if (schemaDirty) {
                auto wrote = store.metaSet(impl->metaKey, want);
                if (!wrote.has_value())
                    return ll::makeStringError(wrote.error().message());
            }

            if (store.syncEnabled())
                store.syncRuntime()->registerTypedTable(store, table);

            return table;
        }

        BlockId TypedTableCore::root() {
            auto result = this->mImpl->ensureRoot();
            return result.has_value() ? result.value() : 0;
        }

        std::string_view TypedTableCore::name() const noexcept {
            return this->mImpl->name;
        }

        std::size_t TypedTableCore::columnCount() const noexcept {
            return this->mImpl->columns.size();
        }

        CellAffinity TypedTableCore::columnAffinity(std::size_t slot) const noexcept {
            return slot < this->mImpl->columns.size()
                ? this->mImpl->columns[slot].affinity
                : CellAffinity::Text;
        }

        std::optional<std::size_t> TypedTableCore::columnIndex(std::string_view column) const noexcept {
            for (std::size_t i = 0; i < this->mImpl->columns.size(); ++i)
                if (this->mImpl->columns[i].name == column)
                    return i;
            return std::nullopt;
        }

        TypedRowMode TypedTableCore::mode() const noexcept {
            return this->mImpl->mode;
        }

        std::uint32_t TypedTableCore::version() const noexcept {
            return this->mImpl->version;
        }

        std::string_view TypedTableCore::typeName() const noexcept {
            return this->mImpl->typeName;
        }

        std::vector<TypedTableCore::Column> const& TypedTableCore::columns() const noexcept {
            return this->mImpl->columns;
        }

        ll::Expected<void> TypedTableCore::setCell(
            std::string_view rowKey, PropKey key, BlockProp value) {
            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            value.key = key;
            std::vector<BlockProp> values{ value };
            this->mImpl->enrichCells(rowKey, values);
            std::sort(values.begin(), values.end(), [](BlockProp const& a, BlockProp const& b) {
                return a.key < b.key;
            });
            values.erase(
                std::unique(values.begin(), values.end(), [](BlockProp const& a, BlockProp const& b) {
                    return a.key == b.key;
                }),
                values.end()
            );

            auto& store = *this->mImpl->store;
            if (!store.syncEnabled()) {
                auto written = this->mImpl->writeRowAt(root.value(), rowKey, values);
                if (!written.has_value())
                    return ll::makeStringError(written.error().message());

                if (written.value()) {
                    bumpTypedTableRevision();
                    return {};
                }
            }

            auto batch = WriteBatch::begin(store);
            if (!batch.has_value())
                return ll::makeStringError(batch.error().message());

            auto id = (*batch)->upsertRow(root.value(), rowKey);
            if (!id.has_value())
                return ll::makeStringError(id.error().message());

            auto result = this->mImpl->writeRow(*id, values);
            if (!result.has_value())
                return ll::makeStringError(result.error().message());

            LOICollection::data::sync::recordRow(
                store, this->mImpl->name, rowKey,
                LOICollection::data::sync::ChangeKind::Upsert, values
            );

            auto committed = (*batch)->commit();
            if (!committed.has_value())
                return ll::makeStringError(committed.error().message());

            bumpTypedTableRevision();
            return {};
        }

        ll::Expected<std::optional<BlockProp>> TypedTableCore::getCell(
            std::string_view rowKey, PropKey key) {
            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            auto slot = static_cast<std::size_t>(key);
            if (slot >= this->mImpl->columns.size())
                return std::optional<BlockProp>{};

            BlockProp keyParam = intParam(key);
            BlockProp parentParam = parentParamOf(root.value());
            BlockProp nameParam;
            nameParam.type = PayloadType::Text;
            nameParam.textValue = std::string(rowKey);
            BlockProp params[] = { keyParam, parentParam, nameParam };

            std::string sql =
                "SELECT s." + this->mImpl->quotedAt(slot)
                + ",b.payload,p.type,p.ival,p.rval,p.tval FROM block b"
                  " LEFT JOIN \"" + this->mImpl->side + "\" s ON s.id=b.id"
                  " LEFT JOIN prop p ON p.block_id=b.id AND p.key=?"
                  " WHERE b.parent=? AND b.name=? AND b.state<8 LIMIT 1";

            bool found = false;
            std::optional<BlockProp> got;
            auto result = this->mImpl->store->withQuery(
                "sideGet:" + this->mImpl->side + ":" + std::to_string(slot), sql, params,
                [&](SQLite::Statement& statement) {
                    found = true;
                    got = Impl::readSideValue(
                        statement, 0, 1, 2, key, this->mImpl->columns[slot].affinity
                    );
                }
            );

            if (!result.has_value())
                return ll::makeStringError(result.error().message());

            if (!found || !got.has_value())
                return std::optional<BlockProp>{};

            return got;
        }

        ll::Expected<void> TypedTableCore::delRow(std::string_view rowKey) {
            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            auto id = this->mImpl->store->idOf(root.value(), rowKey);
            if (!id.has_value())
                return ll::makeStringError(id.error().message());

            if (!id.value().has_value())
                return {};

            auto& store = *this->mImpl->store;
            if (store.syncEnabled()) {
                auto batch = WriteBatch::begin(store);
                if (!batch.has_value())
                    return ll::makeStringError(batch.error().message());

                auto removed = (*batch)->control(*id.value(), BlockLifecycle::Deleted);
                if (!removed.has_value())
                    return ll::makeStringError(removed.error().message());

                LOICollection::data::sync::recordRow(
                    store, this->mImpl->name, rowKey,
                    LOICollection::data::sync::ChangeKind::Delete, {}
                );

                auto committed = (*batch)->commit();
                if (!committed.has_value())
                    return ll::makeStringError(committed.error().message());

                bumpTypedTableRevision();
                return {};
            }

            auto removed = store.control(*id.value(), BlockLifecycle::Deleted);
            if (!removed.has_value())
                return ll::makeStringError(removed.error().message());

            bumpTypedTableRevision();
            return {};
        }

        ll::Expected<bool> TypedTableCore::hasRow(std::string_view rowKey) {
            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            auto id = this->mImpl->store->idOf(root.value(), rowKey);
            if (!id.has_value())
                return ll::makeStringError(id.error().message());

            return id.value().has_value();
        }

        ll::Expected<std::vector<std::string>> TypedTableCore::listRows() {
            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            auto children = this->mImpl->store->childNames(root.value());
            if (!children.has_value())
                return ll::makeStringError(children.error().message());

            std::vector<std::string> keys;
            keys.reserve(children.value().size());
            for (auto const& entry : children.value())
                keys.emplace_back(entry.second);
            return keys;
        }

        ll::Expected<std::vector<std::string>> TypedTableCore::findRows(
            FindMode mode, std::vector<std::pair<PropKey, std::string>> const& conditions) {
            if (conditions.empty())
                return listRows();

            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            std::vector<BlockProp> params;
            params.reserve(conditions.size() + 1);
            params.push_back(parentParamOf(root.value()));
            std::string sql = "SELECT b.name FROM \"" + this->mImpl->side
                            + "\" s JOIN block b ON b.id = s.id WHERE b.parent=? AND b.state < 8 AND ("
                            + this->mImpl->findConditions(mode, conditions, params) + ")";

            this->mImpl->ensureConditionIndexes(conditions);

            std::vector<std::string> out;
            auto result = this->mImpl->store->withQuery(
                "sideFind:" + this->mImpl->side + this->mImpl->conditionsKey(mode, conditions),
                sql, params,
                [&](SQLite::Statement& statement) {
                    out.emplace_back(columnString(statement.getColumn(0)));
                }
            );
            if (!result.has_value())
                return ll::makeStringError(result.error().message());
            return out;
        }

        ll::Expected<std::vector<BlockProp>> TypedTableCore::findValues(
            PropKey project, FindMode mode,
            std::vector<std::pair<PropKey, std::string>> const& conditions
        ) {
            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            auto slot = static_cast<std::size_t>(project);
            if (slot >= this->mImpl->columns.size())
                return ll::makeStringError("unknown project column");

            BlockProp keyParam = intParam(project);
            std::vector<BlockProp> params;
            params.reserve(conditions.size() + 2);
            params.push_back(std::move(keyParam));

            std::string sql = "SELECT s." + this->mImpl->quotedAt(slot)
                            + ",b.payload,p.type,p.ival,p.rval,p.tval FROM ";
            if (conditions.empty()) {
                sql += "block b LEFT JOIN \"" + this->mImpl->side + "\" s ON s.id=b.id"
                       " LEFT JOIN prop p ON p.block_id=b.id AND p.key=?"
                       " WHERE b.parent=? AND b.state<8";
                params.push_back(parentParamOf(root.value()));
            } else {
                params.push_back(parentParamOf(root.value()));
                sql += "\"" + this->mImpl->side + "\" s JOIN block b ON b.id=s.id"
                       " LEFT JOIN prop p ON p.block_id=b.id AND p.key=?"
                       " WHERE b.parent=? AND b.state<8 AND ("
                       + this->mImpl->findConditions(mode, conditions, params) + ")";
            }

            this->mImpl->ensureConditionIndexes(conditions);

            std::vector<BlockProp> out;
            std::string error;
            auto result = this->mImpl->store->withQuery(
                "sideValues:" + this->mImpl->side + ":" + std::to_string(slot)
                    + this->mImpl->conditionsKey(mode, conditions),
                sql, params,
                [&](SQLite::Statement& statement) {
                    if (!error.empty())
                        return;

                    auto cell = Impl::readSideValue(
                        statement, 0, 1, 2, project, this->mImpl->columns[slot].affinity
                    );
                    if (!cell.has_value()) {
                        BlockProp missing;
                        missing.key = project;
                        missing.type = PayloadType::Null;
                        out.push_back(std::move(missing));
                        return;
                    }

                    out.push_back(std::move(*cell));
                }
            );
            if (!result.has_value())
                return ll::makeStringError(result.error().message());
            if (!error.empty())
                return ll::makeStringError(std::move(error));
            return out;
        }

        ll::Expected<std::vector<std::string>> TypedTableCore::rangeNames(
            PropKey column, BlockProp const& low, BlockProp const& high) {
            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            auto slot = static_cast<std::size_t>(column);
            if (slot >= this->mImpl->columns.size())
                return ll::makeStringError("unknown range column");

            BlockProp params[] = { low, high };
            std::string sql = "SELECT b.name FROM \"" + this->mImpl->side
                            + "\" s JOIN block b ON b.id=s.id"
                              " WHERE b.state<8 AND s." + this->mImpl->quotedAt(slot)
                            + " BETWEEN ? AND ? ORDER BY s." + this->mImpl->quotedAt(slot) + ", b.id";

            this->mImpl->ensureColumnIndex(slot);

            std::vector<std::string> out;
            auto result = this->mImpl->store->withQuery(
                "sideRange:" + this->mImpl->side + ":" + std::to_string(slot), sql, params,
                [&](SQLite::Statement& statement) {
                    out.emplace_back(columnString(statement.getColumn(0)));
                }
            );
            if (!result.has_value())
                return ll::makeStringError(result.error().message());
            return out;
        }

        ll::Expected<std::vector<RowEntry>> TypedTableCore::getRowEntries(
            FindMode mode, std::vector<std::pair<PropKey, std::string>> const& conditions) {
            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            std::vector<BlockProp> params;
            params.reserve(conditions.size() + 1);
            params.push_back(parentParamOf(root.value()));

            std::string where;
            if (!conditions.empty()) {
                this->mImpl->ensureConditionIndexes(conditions);
                where = this->mImpl->findConditions(mode, conditions, params);
            }

            return this->mImpl->queryRowEntries(
                "sideRows:" + this->mImpl->side + ":"
                    + (conditions.empty() ? std::string("all") : this->mImpl->conditionsKey(mode, conditions)),
                this->mImpl->rowSelectSql(where, "b.id"),
                params
            );
        }

        ll::Expected<std::vector<RowEntry>> TypedTableCore::rangeRowEntries(
            PropKey column, BlockProp const& low, BlockProp const& high) {
            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            auto slot = static_cast<std::size_t>(column);
            if (slot >= this->mImpl->columns.size())
                return ll::makeStringError("unknown range column");

            std::vector<BlockProp> params;
            params.reserve(3);
            params.push_back(parentParamOf(root.value()));
            params.push_back(low);
            params.push_back(high);

            this->mImpl->ensureColumnIndex(slot);

            std::string where = "s." + this->mImpl->quotedAt(slot) + " BETWEEN ? AND ?";
            std::string order = "s." + this->mImpl->quotedAt(slot) + ", b.id";

            return this->mImpl->queryRowEntries(
                "sideRowsRange:" + this->mImpl->side + ":" + std::to_string(slot),
                this->mImpl->rowSelectSql(where, order),
                params
            );
        }

        ll::Expected<RowAccessor> TypedTableCore::getRowMap(std::string_view rowKey) {
            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            auto found = this->mImpl->readSideAt(root.value(), rowKey);
            if (!found.has_value())
                return ll::makeStringError(found.error().message());

            RowAccessor out;
            if (!found.value().has_value())
                return out;

            auto& sideRow = **found;
            RowCells cells = std::move(sideRow.cells);
            if (!sideRow.side && !sideRow.payload) {
                auto record = this->mImpl->store->load(sideRow.id);
                if (!record.has_value())
                    return ll::makeStringError(record.error().message());
                cells = cellsOf(record.value());
            }

            for (auto const& [key, prop] : cells) {
                auto slot = static_cast<std::size_t>(key);
                if (slot >= this->mImpl->columns.size())
                    continue;
                out[this->mImpl->columns[slot].name] = cellToString(prop);
            }
            return out;
        }

        ll::Expected<void> TypedTableCore::setRowMap(
            std::string_view rowKey, RowAccessor const& cells) {
            if (cells.empty())
                return {};

            std::vector<BlockProp> values;
            values.reserve(cells.size());
            for (auto const& [columnName, value] : cells) {
                auto slot = this->columnIndex(columnName);
                if (!slot.has_value())
                    return ll::makeStringError("unknown column: " + columnName);

                BlockProp cell;
                cell.key = static_cast<PropKey>(*slot);
                cell.type = PayloadType::Text;
                cell.textValue = value;
                values.push_back(Impl::serializeCell(cell, this->mImpl->columns[*slot].affinity));
            }

            std::sort(values.begin(), values.end(), [](BlockProp const& a, BlockProp const& b) {
                return a.key < b.key;
            });
            values.erase(
                std::unique(values.begin(), values.end(), [](BlockProp const& a, BlockProp const& b) {
                    return a.key == b.key;
                }),
                values.end()
            );

            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            this->mImpl->enrichCells(rowKey, values);
            std::sort(values.begin(), values.end(), [](BlockProp const& a, BlockProp const& b) {
                return a.key < b.key;
            });
            values.erase(
                std::unique(values.begin(), values.end(), [](BlockProp const& a, BlockProp const& b) {
                    return a.key == b.key;
                }),
                values.end()
            );

            auto& store = *this->mImpl->store;
            if (!store.syncEnabled()) {
                auto written = this->mImpl->writeRowAt(root.value(), rowKey, values);
                if (!written.has_value())
                    return ll::makeStringError(written.error().message());
                if (written.value()) {
                    bumpTypedTableRevision();
                    return {};
                }
            }

            auto batch = WriteBatch::begin(store);
            if (!batch.has_value())
                return ll::makeStringError(batch.error().message());

            auto id = (*batch)->upsertRow(root.value(), rowKey);
            if (!id.has_value())
                return ll::makeStringError(id.error().message());

            auto result = this->mImpl->writeRow(*id, values);
            if (!result.has_value())
                return ll::makeStringError(result.error().message());

            LOICollection::data::sync::recordRow(
                store, this->mImpl->name, rowKey,
                LOICollection::data::sync::ChangeKind::Upsert, values
            );

            auto committed = (*batch)->commit();
            if (!committed.has_value())
                return ll::makeStringError(committed.error().message());

            bumpTypedTableRevision();
            return {};
        }

        ll::Expected<TypedTableBatch> TypedTableCore::beginBatch() {
            auto batch = WriteBatch::begin(*this->mImpl->store);
            if (!batch.has_value())
                return ll::makeStringError(batch.error().message());

            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            return TypedTableBatch(*this, std::move(*batch), root.value());
        }

        ll::Expected<std::vector<BlockId>> TypedTableCore::appendRows(
            std::span<const RowView> rows) {
            if (rows.empty())
                return std::vector<BlockId>{};

            if (this->mImpl->store->syncEnabled())
                return ll::makeStringError(
                    "appendRows is not supported for synchronized typed tables"
                );

            for (auto const& row : rows)
                if (row.size() != this->mImpl->columns.size())
                    return ll::makeStringError("typed row column count mismatch");

            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            auto batch = WriteBatch::begin(*this->mImpl->store);
            if (!batch.has_value())
                return ll::makeStringError(batch.error().message());

            auto ids = (*batch)->appendRecordRows(root.value(), rows.size());
            if (!ids.has_value())
                return ll::makeStringError(ids.error().message());

            auto inserted = this->mImpl->insertRecords(**batch, *ids, rows, false);
            if (!inserted.has_value())
                return ll::makeStringError(inserted.error().message());

            auto committed = (*batch)->commit();
            if (!committed.has_value())
                return ll::makeStringError(committed.error().message());

            bumpTypedTableRevision();
            return std::move(ids.value());
        }

        ll::Expected<BlockId> TypedTableCore::appendRow(RowView row) {
            RowView rows[] = { row };
            auto ids = appendRows(rows);
            if (!ids.has_value())
                return ll::makeStringError(ids.error().message());
            if (ids->empty())
                return ll::makeStringError("typed append produced no row");
            return ids->front();
        }

        ll::Expected<void> TypedTableCore::forEachRecordByIds(
            std::span<const BlockId> ids, RecordVisitor const& visitor) {
            if (ids.empty())
                return {};

            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            const std::size_t columnsCount = this->mImpl->columns.size();

            for (std::size_t offset = 0; offset < ids.size(); offset += kInChunk) {
                const bool identity = this->mImpl->mode == TypedRowMode::Identity;
                std::string sql = "SELECT s.id";
                for (std::size_t i = 0; i < columnsCount; ++i)
                    sql += ",s." + this->mImpl->quoted[i];
                sql += " FROM \"" + this->mImpl->side + "\" s JOIN block b ON b.id=s.id"
                       " WHERE b.parent=? AND b.state<8";
                if (identity)
                    sql += " AND b.kind=?";
                sql += " AND s.id IN " + fixedInClause() + " ORDER BY b.id";

                std::vector<BlockProp> params;
                params.reserve(kInChunk + 2);
                params.push_back(parentParamOf(root.value()));
                if (identity)
                    params.push_back(intParam(kTypedRecordKind));
                appendFixedIds(params, ids, offset);

                std::string error;
                auto result = this->mImpl->store->withQuery(
                    "typedRecords:" + this->mImpl->side,
                    sql, params,
                    [&](SQLite::Statement& statement) {
                        if (!error.empty())
                            return;

                        BlockId id = statement.getColumn(0).getInt64();
                        std::vector<BlockProp> cells;
                        cells.reserve(columnsCount);
                        for (std::size_t i = 0; i < columnsCount; ++i) {
                            auto prop = Impl::readColumn(
                                statement, static_cast<int>(i + 1),
                                static_cast<PropKey>(i), this->mImpl->columns[i].affinity
                            );
                            if (prop.has_value())
                                cells.push_back(std::move(*prop));
                        }

                        visitor(id, std::move(cells));
                    }
                );
                if (!result.has_value())
                    return ll::makeStringError(result.error().message());
                if (!error.empty())
                    return ll::makeStringError(std::move(error));
            }

            return {};
        }

        ll::Expected<std::vector<BlockId>> TypedTableCore::findIds(
            FindMode mode, std::vector<std::pair<PropKey, std::string>> const& conditions,
            size_t limit) {
            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            const bool identity = this->mImpl->mode == TypedRowMode::Identity;
            if (conditions.empty())
                return this->mImpl->store->children(
                    root.value(), identity ? kTypedRecordKind : -1, limit
                );

            std::vector<BlockProp> params;
            params.reserve(conditions.size() + 3);
            params.push_back(parentParamOf(root.value()));
            if (identity)
                params.push_back(intParam(kTypedRecordKind));

            std::string where = this->mImpl->findConditions(mode, conditions, params);
            this->mImpl->ensureConditionIndexes(conditions);
            params.push_back(intParam(
                limit == 0 ? std::numeric_limits<std::int64_t>::max() : static_cast<std::int64_t>(limit)
            ));

            std::string sql = "SELECT b.id FROM \"" + this->mImpl->side
                            + "\" s JOIN block b ON b.id=s.id"
                              " WHERE b.parent=? AND b.state<8";
            if (identity)
                sql += " AND b.kind=?";
            sql += " AND (" + where + ") ORDER BY b.id LIMIT ?";

            std::vector<BlockId> out;
            auto result = this->mImpl->store->withQuery(
                "typedFindIds:" + this->mImpl->side + ":"
                    + (mode == FindMode::And ? "A:" : "O:")
                    + this->mImpl->conditionsKey(mode, conditions),
                sql, params,
                [&](SQLite::Statement& statement) {
                    out.emplace_back(statement.getColumn(0).getInt64());
                }
            );
            if (!result.has_value())
                return ll::makeStringError(result.error().message());
            return out;
        }

        ll::Expected<std::vector<BlockId>> TypedTableCore::rangeIds(
            PropKey column, BlockProp const& low, BlockProp const& high, size_t limit) {
            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            auto slot = static_cast<std::size_t>(column);
            if (slot >= this->mImpl->columns.size())
                return ll::makeStringError("unknown range column");

            this->mImpl->ensureColumnIndex(slot);

            const bool identity = this->mImpl->mode == TypedRowMode::Identity;
            std::vector<BlockProp> params;
            params.reserve(5);
            params.push_back(parentParamOf(root.value()));
            if (identity)
                params.push_back(intParam(kTypedRecordKind));
            params.push_back(low);
            params.push_back(high);
            params.push_back(intParam(
                limit == 0 ? std::numeric_limits<std::int64_t>::max() : static_cast<std::int64_t>(limit)
            ));

            std::string sql = "SELECT b.id FROM \"" + this->mImpl->side
                            + "\" s JOIN block b ON b.id=s.id"
                              " WHERE b.parent=? AND b.state<8";
            if (identity)
                sql += " AND b.kind=?";
            sql += " AND s." + this->mImpl->quotedAt(slot)
                 + " BETWEEN ? AND ? ORDER BY b.id LIMIT ?";

            std::vector<BlockId> out;
            auto result = this->mImpl->store->withQuery(
                "typedRangeIds:" + this->mImpl->side + ":" + std::to_string(slot),
                sql, params,
                [&](SQLite::Statement& statement) {
                    out.emplace_back(statement.getColumn(0).getInt64());
                }
            );
            if (!result.has_value())
                return ll::makeStringError(result.error().message());
            return out;
        }

        ll::Expected<void> TypedTableCore::controlRows(
            std::span<const BlockId> ids, BlockLifecycle to) {
            if (ids.empty())
                return {};

            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            auto batch = WriteBatch::begin(*this->mImpl->store);
            if (!batch.has_value())
                return ll::makeStringError(batch.error().message());

            const std::int64_t timestamp = SystemUtils::getEpochMilliseconds();

            for (std::size_t offset = 0; offset < ids.size(); offset += kInChunk) {
                std::string sql = "UPDATE block SET state=?, updated=? WHERE parent=? AND id IN "
                                + fixedInClause();

                std::vector<BlockProp> params;
                params.reserve(kInChunk + 3);
                params.push_back(intParam(static_cast<std::int64_t>(to)));
                params.push_back(intParam(timestamp));
                params.push_back(parentParamOf(root.value()));
                appendFixedIds(params, ids, offset);

                auto result = (*batch)->execCells(
                    "typedControl:" + this->mImpl->side,
                    sql, params
                );
                if (!result.has_value())
                    return ll::makeStringError(result.error().message());
            }

            auto committed = (*batch)->commit();
            if (!committed.has_value())
                return ll::makeStringError(committed.error().message());

            bumpTypedTableRevision();
            return {};
        }

        ll::Expected<void> TypedTableCore::adoptRecords(
            std::span<const BlockId> ids, std::span<const RowView> rows) {
            if (ids.size() != rows.size())
                return ll::makeStringError("adoptRecords id and row counts differ");
            if (this->mImpl->store->syncEnabled())
                return ll::makeStringError(
                    "adoptRecords is not supported for synchronized typed tables"
                );
            if (ids.empty())
                return {};

            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            for (auto const& row : rows)
                if (row.size() != this->mImpl->columns.size())
                    return ll::makeStringError("typed row column count mismatch");

            auto batch = WriteBatch::begin(*this->mImpl->store);
            if (!batch.has_value())
                return ll::makeStringError(batch.error().message());

            for (std::size_t offset = 0; offset < ids.size(); offset += kInChunk) {
                std::string sql = "UPDATE block SET kind=? WHERE parent=? AND id IN "
                                + fixedInClause();

                std::vector<BlockProp> params;
                params.reserve(kInChunk + 2);
                params.push_back(intParam(kTypedRecordKind));
                params.push_back(parentParamOf(root.value()));
                appendFixedIds(params, ids, offset);

                auto result = (*batch)->execCells(
                    "typedAdoptKind:" + this->mImpl->side,
                    sql, params
                );
                if (!result.has_value())
                    return ll::makeStringError(result.error().message());
            }

            auto inserted = this->mImpl->insertRecords(**batch, ids, rows, true);
            if (!inserted.has_value())
                return ll::makeStringError(inserted.error().message());

            auto committed = (*batch)->commit();
            if (!committed.has_value())
                return ll::makeStringError(committed.error().message());

            bumpTypedTableRevision();
            return {};
        }

        ll::Expected<size_t> TypedTableCore::countRows() {
            auto root = this->mImpl->ensureRoot();
            if (!root.has_value())
                return ll::makeStringError(root.error().message());

            return this->mImpl->store->countChildren(
                root.value(),
                this->mImpl->mode == TypedRowMode::Identity ? kTypedRecordKind : -1
            );
        }

        TypedTableBatch::TypedTableBatch(
            TypedTableCore& owner, std::unique_ptr<WriteBatch> transaction, BlockId root)
            : mOwner(&owner), mTransaction(std::move(transaction)), mRoot(root) {}

        TypedTableBatch::TypedTableBatch(TypedTableBatch&&) noexcept = default;
        TypedTableBatch& TypedTableBatch::operator=(TypedTableBatch&&) noexcept = default;
        TypedTableBatch::~TypedTableBatch() = default;

        ll::Expected<void> TypedTableBatch::setCell(
            std::string_view rowKey, PropKey key, BlockProp value) {
            mPending[std::string(rowKey)][key] = std::move(value);
            return {};
        }

        ll::Expected<std::optional<BlockProp>> TypedTableBatch::getCell(
            std::string_view rowKey, PropKey key) {
            std::string keyString(rowKey);
            if (mDeleted.contains(keyString))
                return std::optional<BlockProp>{};

            auto pending = mPending.find(keyString);
            if (pending != mPending.end()) {
                auto cell = pending->second.find(key);
                if (cell != pending->second.end())
                    return std::optional<BlockProp>(cell->second);
            }

            auto id = mOwner->mImpl->store->idOf(mRoot, keyString);
            if (!id.has_value())
                return ll::makeStringError(id.error().message());
            if (!id.value().has_value())
                return std::optional<BlockProp>{};

            auto cells = mOwner->mImpl->readSideCells(*id.value());
            if (!cells.has_value())
                return ll::makeStringError(cells.error().message());

            auto cell = cells->find(key);
            if (cell == cells->end())
                return std::optional<BlockProp>{};

            return std::optional<BlockProp>(cell->second);
        }

        ll::Expected<bool> TypedTableBatch::hasRow(std::string_view rowKey) {
            std::string keyString(rowKey);
            if (mDeleted.contains(keyString))
                return false;
            if (mPending.contains(keyString))
                return true;

            auto id = mOwner->mImpl->store->idOf(mRoot, keyString);
            if (!id.has_value())
                return ll::makeStringError(id.error().message());
            return id.value().has_value();
        }

        ll::Expected<void> TypedTableBatch::delRow(std::string_view rowKey) {
            std::string keyString(rowKey);
            mDeleted.insert(keyString);
            mPending.erase(keyString);
            return {};
        }

        WriteBatch& TypedTableBatch::writeBatch() noexcept {
            return *mTransaction;
        }

        ll::Expected<bool> TypedTableBatch::commit() {
            auto& store = *mOwner->mImpl->store;
            for (auto& [rowKey, cells] : mPending) {
                if (mDeleted.contains(rowKey))
                    continue;

                auto id = mTransaction->upsertRow(mRoot, rowKey);
                if (!id.has_value())
                    return ll::makeStringError(id.error().message());

                std::vector<BlockProp> values;
                values.reserve(cells.size());
                for (auto const& [key, prop] : cells)
                    values.push_back(prop);

                mOwner->mImpl->enrichCells(rowKey, values);
                std::sort(values.begin(), values.end(), [](BlockProp const& a, BlockProp const& b) {
                    return a.key < b.key;
                });
                values.erase(
                    std::unique(values.begin(), values.end(), [](BlockProp const& a, BlockProp const& b) {
                        return a.key == b.key;
                    }),
                    values.end()
                );

                auto result = mOwner->mImpl->writeRow(*id, values);
                if (!result.has_value())
                    return ll::makeStringError(result.error().message());

                LOICollection::data::sync::recordRow(
                    store, mOwner->mImpl->name, rowKey,
                    LOICollection::data::sync::ChangeKind::Upsert, values
                );
            }

            for (auto const& rowKey : mDeleted) {
                auto id = mOwner->mImpl->store->idOf(mRoot, rowKey);
                if (!id.has_value())
                    return ll::makeStringError(id.error().message());
                if (!id.value().has_value())
                    continue;

                auto result = mTransaction->control(*id.value(), BlockLifecycle::Deleted);
                if (!result.has_value())
                    return ll::makeStringError(result.error().message());

                LOICollection::data::sync::recordRow(
                    store, mOwner->mImpl->name, rowKey,
                    LOICollection::data::sync::ChangeKind::Delete, {}
                );
            }

            auto committed = mTransaction->commit();
            if (!committed.has_value())
                return ll::makeStringError(committed.error().message());

            bumpTypedTableRevision();
            return committed;
        }

        ll::Expected<bool> TypedTableBatch::rollback() {
            return mTransaction->rollback();
        }
    }

    ll::Expected<void> clearTypedTable(BlockRepository& repo, std::string_view name) {
        return clearTypedTable(repo.store(), name);
    }

    ll::Expected<void> clearTypedTable(BlockStore& store, std::string_view name) {
        auto root = store.load(0, name);
        if (!root.has_value())
            return ll::makeStringError(root.error().message());

        if (store.syncEnabled()) {
            auto ids = store.children(root.value().id, kTypedRowKind);
            if (!ids.has_value())
                return ll::makeStringError(ids.error().message());

            auto batch = WriteBatch::begin(store);
            if (!batch.has_value())
                return ll::makeStringError(batch.error().message());

            for (auto id : ids.value()) {
                auto record = store.load(id);
                if (!record.has_value() || record.value().state == BlockLifecycle::Deleted)
                    continue;

                auto removed = (*batch)->control(id, BlockLifecycle::Deleted);
                if (!removed.has_value())
                    return ll::makeStringError(removed.error().message());

                LOICollection::data::sync::recordRow(
                    store, name, record.value().name,
                    LOICollection::data::sync::ChangeKind::Delete, {}
                );
            }

            auto committed = (*batch)->commit();
            if (!committed.has_value())
                return ll::makeStringError(committed.error().message());

            bumpTypedTableRevision();
            return {};
        }

        auto removed = store.controlChildren(root.value().id, BlockLifecycle::Deleted);
        if (!removed.has_value())
            return ll::makeStringError(removed.error().message());

        bumpTypedTableRevision();
        return {};
    }
}
