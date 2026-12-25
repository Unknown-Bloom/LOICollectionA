#pragma once

#include <array>
#include <atomic>
#include <tuple>
#include <mutex>
#include <ranges>
#include <string>
#include <vector>
#include <utility>
#include <concepts>
#include <algorithm>
#include <charconv>
#include <optional>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

#include <SQLiteCpp/SQLiteCpp.h>

#include <ll/api/Expected.h>
#include <magic_enum/magic_enum.hpp>

#include "LOICollectionA/data/sqlite/block/BlockError.h"
#include "LOICollectionA/data/sqlite/block/BlockRepository.h"
#include "LOICollectionA/data/sqlite/block/BlockStore.h"
#include "LOICollectionA/data/sqlite/block/ColumnText.h"
#include "LOICollectionA/data/sqlite/block/WriteBatch.h"

namespace LOICollection::data {
    enum class FindMode { And, Or };

    inline std::atomic<std::uint64_t>& typedTableRevisionStorage() noexcept {
        static std::atomic<std::uint64_t> revision{ 1 };
        return revision;
    }

    inline std::uint64_t typedTableRevision() noexcept {
        return typedTableRevisionStorage().load(std::memory_order_acquire);
    }

    inline void bumpTypedTableRevision() noexcept {
        typedTableRevisionStorage().fetch_add(1, std::memory_order_release);
    }

    enum class CellAffinity { Text, Integer, Real };

    namespace detail {
        template <class S>
        concept StringLike = requires (S s) {
            { std::string_view(s) } -> std::convertible_to<std::string_view>;
        } && !std::is_enum_v<std::remove_cvref_t<S>>;
    }

    template <class T>
    constexpr CellAffinity affinityOf() {
        if constexpr (std::is_floating_point_v<T>)
            return CellAffinity::Real;
        else if constexpr (std::is_integral_v<T>)
            return CellAffinity::Integer;
        else
            return CellAffinity::Text;
    }

    template <class E, E... Cols>
    constexpr std::array<bool, magic_enum::enum_count<E>()> makeIndexed() {
        std::array<bool, magic_enum::enum_count<E>()> a{};
        ((a[*magic_enum::enum_index(Cols)] = true), ...);
        return a;
    }

    template <class E>
    struct TypedIndexPolicy {
        static constexpr auto kIndexed = [] {
            std::array<bool, magic_enum::enum_count<E>()> a{};
            a.fill(true);
            return a;
        }();
    };

    template <class E>
    struct TypedColumn {
        using Types = void;
    };

    template <class T>
    struct CellCodec;

    template <>
    struct CellCodec<std::string> {
        static ll::Expected<std::string> encode(std::string const& v) { return v; }
        static ll::Expected<std::string> decode(std::string const& s) { return s; }
    };

    template <std::integral T>
    struct CellCodec<T> {
        static ll::Expected<std::string> encode(T v) {
            char buf[32];
            auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), v);
            if (ec != std::errc())
                return ll::makeStringError("cell encode integer failed");

            return std::string(buf, p);
        }
        static ll::Expected<T> decode(std::string const& s) {
            T v{};

            auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
            if (ec != std::errc() || p != s.data() + s.size())
                return ll::makeStringError("cell decode integer failed");

            return v;
        }
    };

    template <std::floating_point T>
    struct CellCodec<T> {
        static ll::Expected<std::string> encode(T v) {
            char buf[64];
            auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), v);
            if (ec != std::errc())
                return ll::makeStringError("cell encode float failed");

            return std::string(buf, p);
        }
        static ll::Expected<T> decode(std::string const& s) {
            double v{};
            auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
            if (ec != std::errc() || p != s.data() + s.size())
                return ll::makeStringError("cell decode float failed");

            return static_cast<T>(v);
        }
    };

    template <>
    struct CellCodec<bool> {
        static ll::Expected<std::string> encode(bool v) { return v ? std::string("1") : std::string("0"); }
        static ll::Expected<bool> decode(std::string const& s) { return s == "1" || s == "true"; }
    };

    using RowCells = std::unordered_map<PropKey, BlockProp>;

    inline std::string_view asByteView(std::vector<std::byte> const& b) noexcept {
        return std::string_view{ reinterpret_cast<char const*>(b.data()), b.size()} ;
    }

    inline RowCells decodeRow(std::string_view blob) {
        RowCells cells;
        if (blob.empty())
            return cells;
        PayloadReader reader(blob);
        reader.forEach([&](PayloadField const& f) -> void {
            BlockProp p;
            p.key = f.key;
            p.type = f.type;
            p.intValue = f.intValue;
            p.realValue = f.realValue;
            p.textValue = std::string(f.textValue);
            cells[p.key] = std::move(p);
        });
        return cells;
    }

    inline RowCells cellsOf(BlockRecord const& rec) {
        if (!rec.payload.empty())
            return decodeRow(asByteView(rec.payload));
        RowCells cells;
        for (auto const& p : rec.props)
            cells[p.key] = p;
        return cells;
    }

    inline std::string cellToString(BlockProp const& p) {
        switch (p.type) {
            case PayloadType::Int: return std::to_string(p.intValue);
            case PayloadType::Double: {
                char buf[64];
                auto [q, ec] = std::to_chars(buf, buf + sizeof(buf), p.realValue);
                return std::string{buf, q};
            }
            case PayloadType::Text: return p.textValue;
            default: return std::string{};
        }
    }

    template <class E, std::uint32_t Version = 1>
        requires std::is_enum_v<E>
    class TypedTable {
    public:
        struct Key {
            E value;

            static consteval E parse(std::string_view s) {
                return *magic_enum::enum_cast<E>(s);
            }

            constexpr Key(E c) noexcept : value(c) {}
            consteval Key(std::string_view s) : value(parse(s)) {}
            consteval Key(char const* s) : value(parse(std::string_view(s))) {}
        };

    private:
        static constexpr std::size_t N = magic_enum::enum_count<E>();
        static_assert(N > 0, "enum must have at least one enumerator");

        static constexpr PropKey colKey(E c) {
            return static_cast<PropKey>(magic_enum::enum_index(c).value());
        }

        static constexpr auto kIndexed = TypedIndexPolicy<E>::kIndexed;

        using ColumnTypes = typename TypedColumn<E>::Types;
        static constexpr bool kTypedColumns = !std::is_void_v<ColumnTypes>;

        static constexpr auto kAffinity = [] {
            std::array<CellAffinity, N> a{};
            if constexpr (!std::is_void_v<ColumnTypes>) {
                static_assert(
                    std::tuple_size_v<ColumnTypes> == N, "TypedColumn::Types must list every column");
                [&]<std::size_t... I>(std::index_sequence<I...>) {
                    ((a[I] = affinityOf<std::tuple_element_t<I, ColumnTypes>>()), ...);
                }(std::make_index_sequence<N>{});
            } else {
                a.fill(CellAffinity::Text);
            }
            return a;
        }();

        static constexpr bool indexedAt(PropKey k) {
            return static_cast<std::size_t>(k) < N && kIndexed[static_cast<std::size_t>(k)];
        }
        static constexpr bool indexed(E c) {
            return kIndexed[static_cast<std::size_t>(colKey(c))];
        }
        static std::string indexMask() {
            std::string s;
            for (std::size_t i = 0; i < N; i += 4) {
                int v = 0;
                for (std::size_t j = 0; j < 4; ++j)
                    if (i + j < N && kIndexed[i + j])
                        v |= (1 << j);
                s.push_back("0123456789abcdef"[v]);
            }

            return s;
        }

        static ll::Expected<BlockProp> makeCell(PropKey key, std::string const& v) {
            BlockProp p;
            p.key = key;
            p.type = PayloadType::Text;
            p.textValue = v;
            return p;
        }
        static ll::Expected<BlockProp> makeCell(PropKey key, bool v) {
            BlockProp p;
            p.key = key;
            p.type = PayloadType::Int;
            p.intValue = v ? 1 : 0;
            p.textValue = v ? "1" : "0";
            return p;
        }
        template <std::integral T>
        static ll::Expected<BlockProp> makeCell(PropKey key, T v) {
            BlockProp p;
            p.key = key;
            p.type = PayloadType::Int;
            p.intValue = static_cast<std::int64_t>(v);

            char buf[32];
            auto [q, ec] = std::to_chars(buf, buf + sizeof(buf), p.intValue);
            if (ec != std::errc())
                return ll::makeStringError("cell encode integer failed");

            p.textValue.assign(buf, q);
            return p;
        }
        template <std::floating_point T>
        static ll::Expected<BlockProp> makeCell(PropKey key, T v) {
            BlockProp p;
            p.key = key;
            p.type = PayloadType::Double;
            p.realValue = static_cast<double>(v);

            char buf[64];
            auto [q, ec] = std::to_chars(buf, buf + sizeof(buf), p.realValue);
            if (ec != std::errc())
                return ll::makeStringError("cell encode float failed");
            
            p.textValue.assign(buf, q);
            return p;
        }
        template <class T>
            requires(!std::is_same_v<T, std::string> && !std::is_integral_v<T> && !std::is_floating_point_v<T>)
        static ll::Expected<BlockProp> makeCell(PropKey key, T const& v) {
            auto s = CellCodec<T>::encode(v);
            if (!s.has_value())
                return ll::makeStringError(s.error().message());

            BlockProp p;
            p.key = key;
            p.type = PayloadType::Text;
            p.textValue = std::move(s.value());
            return p;
        }

        template <class T>
        static ll::Expected<T> readCell(BlockProp const& p) {
            if constexpr (std::is_same_v<T, std::string>) {
                return p.textValue;
            } else if constexpr (std::is_same_v<T, bool>) {
                if (p.type == PayloadType::Text)
                    return p.textValue == "1" || p.textValue == "true";

                return p.intValue != 0;
            } else if constexpr (std::is_integral_v<T>) {
                if (p.type == PayloadType::Text) {
                    T v{};
                    auto [ptr, ec] = std::from_chars(p.textValue.data(), p.textValue.data() + p.textValue.size(), v);
                    if (ec != std::errc() || ptr != p.textValue.data() + p.textValue.size())
                        return ll::makeStringError("cell decode integer failed");

                    return v;
                }

                return static_cast<T>(p.intValue);
            } else if constexpr (std::is_floating_point_v<T>) {
                if (p.type == PayloadType::Text) {
                    double v{};
                    auto [ptr, ec] = std::from_chars(p.textValue.data(), p.textValue.data() + p.textValue.size(), v);
                    if (ec != std::errc())
                        return ll::makeStringError("cell decode float failed");

                    return static_cast<T>(v);
                }

                return static_cast<T>(p.realValue);
            } else {
                return CellCodec<T>::decode(p.textValue);
            }
        }

        BlockRepository& mRepo;
        std::string mName;
        BlockId mRoot = 0;
        std::string mSide;
        std::array<std::string, N> mQuoted;

        mutable std::unordered_set<std::size_t> mIndexedColumns;
        static inline std::mutex sIndexMutex;

        static std::string sideNameOf(BlockId root) { return "col_" + std::to_string(root); }

        static std::string affinityName(CellAffinity a) {
            switch (a) {
                case CellAffinity::Integer: return "INTEGER";
                case CellAffinity::Real: return "REAL";
                default: return "TEXT";
            }
        }

        std::string const& quoted(std::size_t i) const {
            return mQuoted[i];
        }

        std::string sideFingerprint() const {
            auto names = magic_enum::enum_names<E>();
            std::string fp;
            for (std::size_t i = 0; i < N; ++i) {
                if (i)
                    fp.push_back(',');

                fp.append(names[i]);
                fp.push_back(':');
                fp.append(affinityName(kAffinity[i]));
            }

            return fp;
        }

        std::string sideDdl() const {
            std::string sql = "CREATE TABLE IF NOT EXISTS \"" + mSide + "\"(id INTEGER PRIMARY KEY";
            for (std::size_t i = 0; i < N; ++i) {
                sql += ",";
                sql += quoted(i);
                sql += " ";
                sql += affinityName(kAffinity[i]);
            }
            sql += ")";
            return sql;
        }

        std::string sideIndexDdl(std::size_t i) const {
            return "CREATE INDEX IF NOT EXISTS \"" + mSide + "_" + std::to_string(i) + "\" ON \"" + mSide
                 + "\"(" + quoted(i) + ")";
        }

        void ensureColumnIndex(std::size_t i) {
            if (!indexedAt(static_cast<PropKey>(i)))
                return;
            std::lock_guard<std::mutex> lk(sIndexMutex);
            if (mIndexedColumns.contains(i))
                return;
            auto r = mRepo.store().exec(sideIndexDdl(i));
            if (r.has_value())
                mIndexedColumns.insert(i);
        }

        std::string rowUpsertSql(std::span<const BlockProp> cells) const {
            std::string sql = "INSERT INTO \"" + mSide + "\"(id";
            std::string updates;

            for (auto const& cell : cells) {
                auto const& q = quoted(static_cast<std::size_t>(cell.key));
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
            std::string sql = "INSERT INTO \"" + mSide + "\"(id";
            std::string updates;

            for (auto const& cell : cells) {
                auto const& q = quoted(static_cast<std::size_t>(cell.key));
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
            key += mSide;
            key.push_back(':');
            for (auto const& cell : cells)
                key += std::to_string(cell.key) + ",";

            return key;
        }

        static BlockProp serializeCell(BlockProp const& p, CellAffinity a) {
            BlockProp out;
            out.key = p.key;
            if (a == CellAffinity::Integer) {
                out.type = PayloadType::Int;
                if (p.type == PayloadType::Int) {
                    out.intValue = p.intValue;
                } else {
                    std::int64_t v = 0;
                    auto [ptr, ec] = std::from_chars(p.textValue.data(),
                        p.textValue.data() + p.textValue.size(), v);
                    out.intValue = (ec == std::errc()) ? v : 0;
                }

                out.textValue = std::to_string(out.intValue);
            } else if (a == CellAffinity::Real) {
                out.type = PayloadType::Double;
                if (p.type == PayloadType::Double) {
                    out.realValue = p.realValue;
                } else {
                    double v = 0.0;
                    auto [ptr, ec] = std::from_chars(p.textValue.data(),
                        p.textValue.data() + p.textValue.size(), v);
                    out.realValue = (ec == std::errc()) ? v : 0.0;
                }

                char buf[64];
                auto [q, ec] = std::to_chars(buf, buf + sizeof(buf), out.realValue);
                out.textValue.assign(buf, q);
            } else {
                out.type = PayloadType::Text;
                out.textValue = cellToString(p);
            }

            return out;
        }

        static std::optional<BlockProp> readColumn(
            SQLite::Statement& stmt, int col, PropKey key, CellAffinity a) {
            if (stmt.getColumn(col).isNull())
                return std::nullopt;

            BlockProp p;
            p.key = key;
            if (a == CellAffinity::Integer) {
                p.type = PayloadType::Int;
                p.intValue = stmt.getColumn(col).getInt64();
                p.textValue = std::to_string(p.intValue);
            } else if (a == CellAffinity::Real) {
                p.type = PayloadType::Double;
                p.realValue = stmt.getColumn(col).getDouble();

                char buf[64];
                auto [q, ec] = std::to_chars(buf, buf + sizeof(buf), p.realValue);
                p.textValue.assign(buf, q);
            } else {
                p.type = PayloadType::Text;
                p.textValue = columnToString(stmt.getColumn(col));
            }

            return p;
        }

        static std::optional<BlockProp> readSideValue(
            SQLite::Statement& stmt, int cellCol, int payloadCol, int propCol, PropKey key, CellAffinity a) {
            if (auto cell = readColumn(stmt, cellCol, key, a); cell.has_value())
                return cell;

            if (auto payloadColumn = stmt.getColumn(payloadCol);
                !payloadColumn.isNull() && payloadColumn.getBytes() > 0) {
                std::string_view payload(
                    static_cast<char const*>(payloadColumn.getBlob()),
                    static_cast<std::size_t>(payloadColumn.getBytes()));

                auto field = PayloadReader(payload).find(key);
                if (!field.has_value())
                    return std::nullopt;

                BlockProp p;
                p.key = field->key;
                p.type = field->type;
                p.intValue = field->intValue;
                p.realValue = field->realValue;
                p.textValue.assign(field->textValue);
                return p;
            }

            if (stmt.getColumn(propCol).isNull())
                return std::nullopt;

            BlockProp p;
            p.key = key;
            p.type = static_cast<PayloadType>(stmt.getColumn(propCol).getInt());
            p.intValue = stmt.getColumn(propCol + 1).getInt64();
            p.realValue = stmt.getColumn(propCol + 2).getDouble();
            p.textValue = columnToString(stmt.getColumn(propCol + 3));
            return p;
        }

        ll::Expected<void> writeRow(BlockId id, std::span<const BlockProp> cells) {
            std::string sql = rowUpsertSql(cells);
            std::string key = rowUpsertKey("sideRow:", cells);

            std::vector<BlockProp> params;
            params.reserve(cells.size() + 1);

            BlockProp idParam;
            idParam.type = PayloadType::Int;
            idParam.intValue = id;
            params.push_back(std::move(idParam));
            params.insert(params.end(), cells.begin(), cells.end());

            auto r = mRepo.store().execCells(key, sql, params);
            if (!r.has_value())
                return ll::makeStringError(r.error().message());

            return {};
        }

        ll::Expected<bool> writeRowAt(
            BlockId parent, std::string_view name, std::span<const BlockProp> cells) {
            std::string sql = rowUpsertAtSql(cells);
            std::string key = rowUpsertKey("sideRowAt:", cells);

            std::vector<BlockProp> params;
            params.reserve(cells.size() + 2);
            params.insert(params.end(), cells.begin(), cells.end());

            BlockProp parentParam;
            parentParam.type = PayloadType::Int;
            parentParam.intValue = parent;
            params.push_back(std::move(parentParam));

            BlockProp nameParam;
            nameParam.type = PayloadType::Text;
            nameParam.textValue = std::string(name);
            params.push_back(std::move(nameParam));

            auto r = mRepo.store().execCells(key, sql, params);
            if (!r.has_value())
                return ll::makeStringError(r.error().message());

            return r.value() > 0;
        }

        [[nodiscard]] ll::Expected<RowCells> readSideCells(BlockId id) {
            std::string sql = "SELECT s.id";
            for (std::size_t i = 0; i < N; ++i)
                sql += ",s." + quoted(i);

            sql += ",b.payload FROM (SELECT ? AS id) q"
                   " LEFT JOIN \"" + mSide + "\" s ON s.id=q.id"
                   " LEFT JOIN block b ON b.id=q.id";

            RowCells cells;
            bool side = false;
            bool payload = false;

            BlockProp idParam;
            idParam.type = PayloadType::Int;
            idParam.intValue = id;

            auto r = mRepo.store().withQuery(
                "sideRow:" + mSide, sql, std::span<const BlockProp>(&idParam, 1),
                [&](SQLite::Statement& stmt) {
                    if (!stmt.getColumn(0).isNull()) {
                        side = true;
                        for (std::size_t i = 0; i < N; ++i) {
                            auto p = readColumn(stmt, static_cast<int>(i + 1), static_cast<PropKey>(i), kAffinity[i]);
                            if (p.has_value())
                                cells[static_cast<PropKey>(i)] = std::move(*p);
                        }
                        return;
                    }

                    auto payloadColumn = stmt.getColumn(static_cast<int>(N + 1));
                    if (!payloadColumn.isNull() && payloadColumn.getBytes() > 0) {
                        payload = true;
                        cells = decodeRow(std::string_view(
                            static_cast<char const*>(payloadColumn.getBlob()),
                            static_cast<std::size_t>(payloadColumn.getBytes())));
                    }
                });

            if (!r.has_value())
                return ll::makeStringError(r.error().message());

            if (side || payload)
                return cells;

            auto rec = mRepo.store().load(id);
            if (!rec.has_value())
                return ll::makeStringError(rec.error().message());

            return cellsOf(rec.value());
        }

        struct SideRow {
            BlockId id = 0;
            bool side = false;
            bool payload = false;
            RowCells cells;
        };

        [[nodiscard]] ll::Expected<std::optional<SideRow>> readSideAt(
            BlockId parent, std::string_view name) {
            std::string sql = "SELECT b.id,s.id";
            for (std::size_t i = 0; i < N; ++i)
                sql += ",s." + quoted(i);

            sql += ",b.payload FROM block b"
                   " LEFT JOIN \"" + mSide + "\" s ON s.id=b.id"
                   " WHERE b.parent=? AND b.name=? AND b.state<8 LIMIT 1";

            BlockProp parentParam;
            parentParam.type = PayloadType::Int;
            parentParam.intValue = parent;

            BlockProp nameParam;
            nameParam.type = PayloadType::Text;
            nameParam.textValue = std::string(name);

            BlockProp params[] = {parentParam, nameParam};

            std::optional<SideRow> out;
            auto r = mRepo.store().withQuery(
                "sideAt:" + mSide, sql, params,
                [&](SQLite::Statement& stmt) {
                    SideRow row;
                    row.id = static_cast<BlockId>(stmt.getColumn(0).getInt64());
                    if (!stmt.getColumn(1).isNull()) {
                        row.side = true;
                        for (std::size_t i = 0; i < N; ++i) {
                            auto p = readColumn(stmt, static_cast<int>(i + 2), static_cast<PropKey>(i), kAffinity[i]);
                            if (p.has_value())
                                row.cells[static_cast<PropKey>(i)] = std::move(*p);
                        }
                    } else {
                        auto payloadColumn = stmt.getColumn(static_cast<int>(N + 2));
                        if (!payloadColumn.isNull() && payloadColumn.getBytes() > 0) {
                            row.payload = true;
                            row.cells = decodeRow(std::string_view(
                                static_cast<char const*>(payloadColumn.getBlob()),
                                static_cast<std::size_t>(payloadColumn.getBytes())));
                        }
                    }
                    out = std::move(row);
                });

            if (!r.has_value())
                return ll::makeStringError(r.error().message());

            return out;
        }

        BlockProp condProp(std::size_t slot, std::string const& val) const {
            BlockProp p;
            p.key = static_cast<PropKey>(slot);
            p.textValue = val;

            if (kAffinity[slot] == CellAffinity::Integer) {
                std::int64_t v{};
                auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), v);
                if (ec == std::errc() && ptr == val.data() + val.size()) {
                    p.type = PayloadType::Int;
                    p.intValue = v;
                    return p;
                }
            } else if (kAffinity[slot] == CellAffinity::Real) {
                double v{};
                auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), v);
                if (ec == std::errc() && ptr == val.data() + val.size()) {
                    p.type = PayloadType::Double;
                    p.realValue = v;
                    return p;
                }
            }
            p.type = PayloadType::Text;

            return p;
        }

        std::string findConds(
            FindMode mode, std::vector<std::pair<Key, std::string>> const& conds,
            std::vector<BlockProp>& params) const {
            std::string where;
            for (std::size_t i = 0; i < conds.size(); ++i) {
                auto const& [col, val] = conds[i];

                auto slot = static_cast<std::size_t>(colKey(col.value));
                if (i)
                    where += (mode == FindMode::Or ? " OR " : " AND ");

                where += "s." + quoted(slot) + " = ?";
                params.push_back(condProp(slot, val));
            }

            return where;
        }

        std::string condsKey(
            FindMode mode, std::vector<std::pair<Key, std::string>> const& conds) const {
            std::string key = mode == FindMode::And ? ":A:" : ":O:";
            for (auto const& [col, val] : conds)
                key += std::to_string(colKey(col.value)) + ",";

            return key;
        }

        void ensureConditionIndexes(std::vector<std::pair<Key, std::string>> const& conds) {
            for (auto const& [col, val] : conds)
                ensureColumnIndex(static_cast<std::size_t>(colKey(col.value)));
        }

        ll::Expected<void> ensureSide() {
            std::string want = sideFingerprint();
            auto stored = mRepo.metaGet("sidecol:" + mName);
            if (!stored.has_value())
                return ll::makeStringError(stored.error().message());

            if (stored.value().has_value() && stored.value().value() == want)
                return {};

            std::unordered_map<BlockId, RowCells> oldSide;
            {
                std::size_t columns = 0;
                auto info = mRepo.store().withQuery(
                    "sideInfo:" + mSide, "PRAGMA table_info(\"" + mSide + "\")",
                    std::span<const BlockProp>(),
                    [&](SQLite::Statement&) { ++columns; }
                );

                if (!info.has_value())
                    return ll::makeStringError(info.error().message());

                if (columns > 1) {
                    auto snap = mRepo.store().withQuery(
                        "sideSnap:" + mSide, "SELECT * FROM \"" + mSide + "\"", std::span<const BlockProp>(),
                        [&](SQLite::Statement& stmt) {
                            BlockId id = stmt.getColumn(0).getInt64();
                            RowCells cells;
                            for (std::size_t j = 1; j < columns; ++j) {
                                auto k = static_cast<PropKey>(j - 1);
                                BlockProp p;
                                p.key = k;
                                p.type = PayloadType::Text;
                                p.textValue = columnToString(stmt.getColumn(static_cast<int>(j)));
                                cells[k] = std::move(p);
                            }

                            oldSide[id] = std::move(cells);
                        });
                        
                    if (!snap.has_value())
                        return ll::makeStringError(snap.error().message());
                }
            }

            auto b = WriteBatch::begin(mRepo.store());
            if (!b.has_value())
                return ll::makeStringError(b.error().message());

            auto dropped = (*b)->exec("DROP TABLE IF EXISTS \"" + mSide + "\"");
            if (!dropped.has_value())
                return ll::makeStringError(dropped.error().message());

            auto made = (*b)->exec(sideDdl());
            if (!made.has_value())
                return ll::makeStringError(made.error().message());

            std::string insert = "INSERT OR REPLACE INTO \"" + mSide + "\"(id";
            for (std::size_t i = 0; i < N; ++i)
                insert += "," + quoted(i);
            insert += ") VALUES(?";
            for (std::size_t i = 0; i < N; ++i)
                insert += ",?";
            insert += ")";

            auto rows = mRepo.store().records(mRoot, kTypedRowKind, 0);
            if (!rows.has_value())
                return ll::makeStringError(rows.error().message());

            for (auto const& rec : rows.value()) {
                if (rec.state == BlockLifecycle::Deleted)
                    continue;

                std::vector<BlockProp> params;
                params.reserve(N + 1);

                BlockProp idParam;
                idParam.type = PayloadType::Int;
                idParam.intValue = rec.id;
                params.push_back(idParam);

                RowCells cells = cellsOf(rec);
                auto it = oldSide.find(rec.id);
                if (it != oldSide.end()) {
                    for (auto const& [k, p] : it->second)
                        cells[k] = p;
                }
                
                bool any = false;
                for (std::size_t i = 0; i < N; ++i) {
                    auto cit = cells.find(static_cast<PropKey>(i));

                    BlockProp v;
                    v.key = static_cast<PropKey>(i);

                    if (cit == cells.end()) {
                        v.type = PayloadType::Null;
                        params.push_back(v);
                        continue;
                    }

                    any = true;
                    params.push_back(serializeCell(cit->second, kAffinity[i]));
                }

                if (!any)
                    continue;

                auto r = (*b)->execCells("sideBackfill:" + mSide, insert, params);
                if (!r.has_value())
                    return ll::makeStringError(r.error().message());
            }

            auto w = mRepo.metaSet("sidecol:" + mName, want);
            if (!w.has_value())
                return ll::makeStringError(w.error().message());

            auto c = (*b)->commit();
            if (!c.has_value())
                return ll::makeStringError(c.error().message());

            return {};
        }

        [[nodiscard]] ll::Expected<BlockId> root() {
            if (mRoot != 0)
                return mRoot;

            auto r = mRepo.store().load(0, mName);
            if (r.has_value()) {
                mRoot = r.value().id;
                return mRoot;
            }

            auto c = mRepo.store().createBlock(0, 0, mName);
            if (!c.has_value())
                return ll::makeStringError(c.error().message());

            mRoot = c.value();
            return mRoot;
        }

        ll::Expected<void> mirrorProps(BlockId id, RowCells const& cells) {
            for (auto const& [k, p] : cells) {
                if (!indexedAt(k))
                    continue;

                auto tv = cellToString(p);
                auto r = mRepo.store().setProp(id, k, p.type, p.intValue, p.realValue, tv);
                if (!r.has_value())
                    return ll::makeStringError(r.error().message());
            }

            return {};
        }

        ll::Expected<void> backfillIndexes() {
            auto ch = mRepo.store().children(mRoot, -1);
            if (!ch.has_value())
                return ll::makeStringError(ch.error().message());

            auto b = WriteBatch::begin(mRepo.store());
            if (!b.has_value())
                return ll::makeStringError(b.error().message());

            for (auto id : ch.value()) {
                auto rec = mRepo.store().load(id);
                if (!rec.has_value() || rec.value().state == BlockLifecycle::Deleted)
                    continue;

                auto cells = cellsOf(rec.value());
                for (auto const& [k, p] : cells) {
                    if (!indexedAt(k))
                        continue;

                    auto tv = cellToString(p);
                    auto r = (*b)->setProp(id, k, p.type, p.intValue, p.realValue, tv);
                    if (!r.has_value())
                        return ll::makeStringError(r.error().message());
                }
            }

            auto c = (*b)->commit();
            if (!c.has_value())
                return ll::makeStringError(c.error().message());

            return {};
        }

        explicit TypedTable(BlockRepository& repo, std::string name, BlockId root)
            : mRepo(repo), mName(std::move(name)), mRoot(root), mSide(sideNameOf(root)) {
            auto names = magic_enum::enum_names<E>();
            for (std::size_t i = 0; i < N; ++i)
                mQuoted[i] = "\"" + std::string(names[i]) + "\"";
        }

    public:
        [[nodiscard]] static ll::Expected<TypedTable> open(BlockRepository& repo, std::string_view name) {
            BlockId rootId = 0;

            auto r = repo.store().load(0, name);
            if (r.has_value()) {
                rootId = r.value().id;
            } else {
                auto c = repo.store().createBlock(0, 0, name);
                if (!c.has_value())
                    return ll::makeStringError(c.error().message());
                rootId = c.value();
            }

            std::string metaKey = std::string("schema:") + std::string(name);
            std::string mask = indexMask();
            std::string want = std::to_string(Version);
            want.push_back('\x1e');
            want += std::string(magic_enum::enum_type_name<E>());
            want.push_back('\x1e');
            want += std::to_string(N);
            want.push_back('\x1e');
            want += mask;

            bool schemaDirty = false;
            bool needIndexBackfill = false;
            auto stored = repo.metaGet(metaKey);
            if (!stored.has_value())
                return ll::makeStringError(stored.error().message());

            if (stored.value().has_value() && !stored.value()->empty()) {
                std::string_view s = *stored.value();
                auto a = s.find('\x1e');
                auto b = (a == std::string_view::npos) ? std::string_view::npos : s.find('\x1e', a + 1);
                auto c = (b == std::string_view::npos) ? std::string_view::npos : s.find('\x1e', b + 1);
                std::string_view storedN = (c == std::string_view::npos)
                    ? s.substr(b + 1)
                    : s.substr(b + 1, c - b - 1);
                std::string_view storedMask = (c == std::string_view::npos)
                    ? std::string_view{}
                    : s.substr(c + 1);
                if (a == std::string_view::npos || b == std::string_view::npos
                    || s.substr(0, a) != std::to_string(Version)
                    || s.substr(a + 1, b - a - 1) != magic_enum::enum_type_name<E>())
                    return ll::makeErrorCodeError(
                        BlockError::makeErrorCode(BlockError::BlockErrorCode::SchemaMismatch));
                if (storedN != std::to_string(N) || storedMask != mask)
                    schemaDirty = true;

                if (storedMask != mask)
                    needIndexBackfill = true;
            } else {
                schemaDirty = true;
            }

            TypedTable table(repo, std::string(name), rootId);
            if (needIndexBackfill) {
                auto bf = table.backfillIndexes();
                if (!bf.has_value())
                    return ll::makeStringError(bf.error().message());
            }

            auto side = table.ensureSide();
            if (!side.has_value())
                return ll::makeStringError(side.error().message());

            if (schemaDirty) {
                auto w = repo.metaSet(metaKey, want);
                if (!w.has_value())
                    return ll::makeStringError(w.error().message());
            }
            
            return table;
        }

        template <class T>
        [[nodiscard]] ll::Expected<void> set(std::string_view rowKey, Key col, T const& v) {
            auto rid = root();
            if (!rid.has_value())
                return ll::makeStringError(rid.error().message());

            auto cell = makeCell(colKey(col.value), v);
            if (!cell.has_value())
                return ll::makeStringError(cell.error().message());

            auto slot = static_cast<std::size_t>(colKey(col.value));
            BlockProp value = serializeCell(cell.value(), kAffinity[slot]);
            std::span<const BlockProp> cells(&value, 1);

            auto written = writeRowAt(rid.value(), rowKey, cells);
            if (!written.has_value())
                return ll::makeStringError(written.error().message());

            if (written.value()) {
                bumpTypedTableRevision();
                return {};
            }

            auto b = WriteBatch::begin(mRepo.store());
            if (!b.has_value())
                return ll::makeStringError(b.error().message());

            auto made = (*b)->upsertRow(rid.value(), rowKey);
            if (!made.has_value())
                return ll::makeStringError(made.error().message());

            auto r = writeRow(*made, cells);
            if (!r.has_value())
                return ll::makeStringError(r.error().message());

            auto c = (*b)->commit();
            if (!c.has_value())
                return ll::makeStringError(c.error().message());

            bumpTypedTableRevision();
            return {};
        }
        
        template <class T>
        [[nodiscard]] ll::Expected<void> set(std::string_view rowKey, E col, T const& v) {
            return set(rowKey, Key{col}, v);
        }

        template <class T>
        [[nodiscard]] ll::Expected<T> get(std::string_view rowKey, Key col, T const& def = T{}) {
            auto rid = root();
            if (!rid.has_value())
                return ll::makeStringError(rid.error().message());

            auto slot = static_cast<std::size_t>(colKey(col.value));

            BlockProp keyParam;
            keyParam.type = PayloadType::Int;
            keyParam.intValue = static_cast<std::int64_t>(slot);

            BlockProp parentParam;
            parentParam.type = PayloadType::Int;
            parentParam.intValue = rid.value();

            BlockProp nameParam;
            nameParam.type = PayloadType::Text;
            nameParam.textValue = std::string(rowKey);

            BlockProp params[] = {keyParam, parentParam, nameParam};

            std::string sql =
                "SELECT s." + quoted(slot) + ",b.payload,p.type,p.ival,p.rval,p.tval FROM block b"
                " LEFT JOIN \"" + mSide + "\" s ON s.id=b.id"
                " LEFT JOIN prop p ON p.block_id=b.id AND p.key=?"
                " WHERE b.parent=? AND b.name=? AND b.state<8 LIMIT 1";

            bool found = false;
            std::optional<BlockProp> got;

            auto queried = mRepo.store().withQuery(
                "sideGet:" + mSide + ":" + std::to_string(slot), sql, params,
                [&](SQLite::Statement& stmt) {
                    found = true;
                    got = readSideValue(stmt, 0, 1, 2, colKey(col.value), kAffinity[slot]);
                });

            if (!queried.has_value())
                return ll::makeStringError(queried.error().message());

            if (!found || !got.has_value())
                return def;

            auto v = readCell<T>(*got);
            if (!v.has_value())
                return ll::makeStringError(v.error().message());

            return std::move(v.value());
        }

        template <class T>
        [[nodiscard]] ll::Expected<T> get(std::string_view rowKey, E col, T const& def = T{}) {
            return get(rowKey, Key{col}, def);
        }

        [[nodiscard]] ll::Expected<void> del(std::string_view rowKey) {
            auto rid = root();
            if (!rid.has_value())
                return ll::makeStringError(rid.error().message());

            auto id = mRepo.store().idOf(rid.value(), rowKey);
            if (!id.has_value())
                return ll::makeStringError(id.error().message());

            if (!id.value().has_value())
                return {};

            auto removed = mRepo.store().control(*id.value(), BlockLifecycle::Deleted);
            if (!removed.has_value())
                return ll::makeStringError(removed.error().message());

            bumpTypedTableRevision();
            return {};
        }

        [[nodiscard]] ll::Expected<bool> has(std::string_view rowKey) {
            auto rid = root();
            if (!rid.has_value())
                return ll::makeStringError(rid.error().message());

            auto id = mRepo.store().idOf(rid.value(), rowKey);
            if (!id.has_value())
                return ll::makeStringError(id.error().message());
            
            return id.value().has_value();
        }

        [[nodiscard]] ll::Expected<std::vector<std::string>> list() {
            auto rid = root();
            if (!rid.has_value())
                return ll::makeStringError(rid.error().message());

            auto ch = mRepo.store().childNames(rid.value());
            if (!ch.has_value())
                return ll::makeStringError(ch.error().message());

            std::vector<std::string> keys;
            keys.reserve(ch.value().size());
            for (auto const& entry : ch.value())
                keys.emplace_back(entry.second);

            return keys;
        }

        [[nodiscard]] std::string_view name() const noexcept { return mName; }
        [[nodiscard]] static constexpr std::uint32_t version() noexcept { return Version; }

        [[nodiscard]] static ll::Expected<E> parseColumn(std::string_view s) {
            auto opt = magic_enum::enum_cast<E>(s);
            if (!opt)
                return ll::makeStringError(std::string("unknown column: ").append(s));

            return *opt;
        }

        static bool matchesAll(RowCells const& cells, std::vector<std::pair<Key, std::string>> const& conds) {
            for (auto const& [col, val] : conds) {
                auto it = cells.find(colKey(col.value));
                if (it == cells.end() || cellToString(it->second) != val)
                    return false;
            }

            return true;
        }

        static bool matchesAny(RowCells const& cells, std::vector<std::pair<Key, std::string>> const& conds) {
            for (auto const& [col, val] : conds) {
                auto it = cells.find(colKey(col.value));
                if (it != cells.end() && cellToString(it->second) == val)
                    return true;
            }

            return false;
        }

        [[nodiscard]] ll::Expected<std::vector<std::string>> find(
            FindMode mode, std::vector<std::pair<Key, std::string>> const& conds) {
            auto rid = root();
            if (!rid.has_value())
                return ll::makeStringError(rid.error().message());
            
            if (conds.empty())
                return list();

            std::vector<BlockProp> params;
            params.reserve(conds.size());
            std::string sql = "SELECT b.name FROM \"" + mSide
                            + "\" s JOIN block b ON b.id = s.id WHERE b.state < 8 AND ("
                            + findConds(mode, conds, params) + ")";

            ensureConditionIndexes(conds);

            std::vector<std::string> out;

            auto r = mRepo.store().withQuery(
                "sideFind:" + mSide + condsKey(mode, conds), sql, params,
                [&](SQLite::Statement& stmt) { out.emplace_back(columnToString(stmt.getColumn(0))); }
            );

            if (!r.has_value())
                return ll::makeStringError(r.error().message());

            return out;
        }

        [[nodiscard]] ll::Expected<std::string> findFirst(
            FindMode mode, std::vector<std::pair<Key, std::string>> const& conds) {
            auto keys = find(mode, conds);
            if (!keys.has_value())
                return ll::makeStringError(keys.error().message());

            return keys.value().empty() ? std::string{} : keys.value().front();
        }

        template <class T>
        [[nodiscard]] ll::Expected<std::vector<T>> findValues(
            Key project, FindMode mode, std::vector<std::pair<Key, std::string>> const& conds) {
            auto rid = root();
            if (!rid.has_value())
                return ll::makeStringError(rid.error().message());

            auto slot = static_cast<std::size_t>(colKey(project.value));

            BlockProp keyParam;
            keyParam.type = PayloadType::Int;
            keyParam.intValue = static_cast<std::int64_t>(slot);

            std::vector<BlockProp> params;
            params.reserve(conds.size() + 2);
            params.push_back(std::move(keyParam));

            std::string sql = "SELECT s." + quoted(slot)
                            + ",b.payload,p.type,p.ival,p.rval,p.tval FROM ";

            if (conds.empty()) {
                sql += "block b LEFT JOIN \"" + mSide + "\" s ON s.id=b.id"
                       " LEFT JOIN prop p ON p.block_id=b.id AND p.key=?"
                       " WHERE b.parent=? AND b.state<8";

                BlockProp parentParam;
                parentParam.type = PayloadType::Int;
                parentParam.intValue = rid.value();
                params.push_back(std::move(parentParam));
            } else {
                sql += "\"" + mSide + "\" s JOIN block b ON b.id=s.id"
                       " LEFT JOIN prop p ON p.block_id=b.id AND p.key=?"
                       " WHERE b.state<8 AND (" + findConds(mode, conds, params) + ")";
            }

            ensureConditionIndexes(conds);

            std::vector<T> out;
            std::string error;

            auto r = mRepo.store().withQuery(
                "sideValues:" + mSide + ":" + std::to_string(slot) + condsKey(mode, conds), sql, params,
                [&](SQLite::Statement& stmt) {
                    if (!error.empty())
                        return;

                    auto cell = readSideValue(stmt, 0, 1, 2, colKey(project.value), kAffinity[slot]);
                    if (!cell.has_value()) {
                        out.push_back(T{});
                        return;
                    }

                    auto v = readCell<T>(*cell);
                    if (!v.has_value()) {
                        error = v.error().message();
                        return;
                    }

                    out.push_back(std::move(v.value()));
                });

            if (!r.has_value())
                return ll::makeStringError(r.error().message());

            if (!error.empty())
                return ll::makeStringError(std::move(error));

            return out;
        }

        template <class T>
        [[nodiscard]] ll::Expected<std::vector<std::string>> range(
            Key col, T const& low, T const& high) {
            auto rid = root();
            if (!rid.has_value())
                return ll::makeStringError(rid.error().message());

            auto slot = static_cast<std::size_t>(colKey(col.value));

            auto lower = makeCell(static_cast<PropKey>(slot), low);
            if (!lower.has_value())
                return ll::makeStringError(lower.error().message());

            auto upper = makeCell(static_cast<PropKey>(slot), high);
            if (!upper.has_value())
                return ll::makeStringError(upper.error().message());

            BlockProp params[] = {
                serializeCell(lower.value(), kAffinity[slot]),
                serializeCell(upper.value(), kAffinity[slot])
            };

            std::string sql = "SELECT b.name FROM \"" + mSide + "\" s JOIN block b ON b.id=s.id"
                            + " WHERE b.state<8 AND s." + quoted(slot) + " BETWEEN ? AND ?"
                            + " ORDER BY s." + quoted(slot) + ", b.id";

            ensureColumnIndex(slot);

            std::vector<std::string> out;

            auto r = mRepo.store().withQuery(
                "sideRange:" + mSide + ":" + std::to_string(slot), sql, params,
                [&](SQLite::Statement& stmt) { out.emplace_back(columnToString(stmt.getColumn(0))); }
            );

            if (!r.has_value())
                return ll::makeStringError(r.error().message());

            return out;
        }

        template <class T>
        [[nodiscard]] ll::Expected<std::vector<std::string>> range(
            E col, T const& low, T const& high) {
            return range(Key{col}, low, high);
        }

        using RowAccessor = std::unordered_map<std::string, std::string>;
        using RowEntry = std::pair<std::string, RowAccessor>;

    private:
        ll::Expected<std::vector<RowEntry>> queryRows(
            std::string_view cacheKey, std::string const& sql, std::span<const BlockProp> params
        ) {
            std::vector<RowEntry> out;
            auto names = magic_enum::enum_names<E>();

            auto r = mRepo.store().withQuery(
                cacheKey, sql, params,
                [&](SQLite::Statement& stmt) {
                    RowAccessor row;
                    for (std::size_t i = 0; i < N; ++i) {
                        auto const& column = stmt.getColumn(static_cast<int>(i + 1));
                        if (column.isNull())
                            continue;

                        row[std::string(names[i])] = columnToString(column);
                    }

                    out.emplace_back(columnToString(stmt.getColumn(0)), std::move(row));
                });

            if (!r.has_value())
                return ll::makeStringError(r.error().message());

            return out;
        }

        static BlockProp parentParamOf(BlockId id) {
            BlockProp p;
            p.type = PayloadType::Int;
            p.intValue = id;
            return p;
        }

        std::string rowSelectSql(std::string_view where = {}, std::string_view order = {}) const {
            std::string sql = "SELECT b.name";
            for (std::size_t i = 0; i < N; ++i)
                sql += ",s." + quoted(i);

            sql += " FROM block b LEFT JOIN \"" + mSide + "\" s ON s.id=b.id"
                   " WHERE b.parent=? AND b.state<8";

            if (!where.empty())
                sql += " AND (" + std::string(where) + ")";

            if (!order.empty())
                sql += " ORDER BY " + std::string(order);

            return sql;
        }

        [[nodiscard]] ll::Expected<std::vector<RowEntry>> getRowsImpl(
            FindMode mode, std::vector<std::pair<Key, std::string>> const& conds
        ) {
            auto rid = root();
            if (!rid.has_value())
                return ll::makeStringError(rid.error().message());

            std::vector<BlockProp> params;
            params.reserve(conds.size() + 1);
            params.push_back(parentParamOf(rid.value()));

            std::string where;
            if (!conds.empty()) {
                ensureConditionIndexes(conds);
                where = findConds(mode, conds, params);
            }

            return this->queryRows(
                "sideRows:" + mSide + ":"
                    + (conds.empty() ? std::string("all") : condsKey(mode, conds)),
                this->rowSelectSql(where, "b.id"),
                params
            );
        }

    public:
        [[nodiscard]] ll::Expected<std::vector<RowEntry>> getRows() {
            return this->getRowsImpl(FindMode::And, {});
        }

        [[nodiscard]] ll::Expected<std::vector<RowEntry>> getRows(
            FindMode mode, std::vector<std::pair<Key, std::string>> const& conds
        ) {
            return this->getRowsImpl(mode, conds);
        }

        template <class T>
        [[nodiscard]] ll::Expected<std::vector<RowEntry>> rangeRows(Key col, T const& low, T const& high) {
            auto rid = root();
            if (!rid.has_value())
                return ll::makeStringError(rid.error().message());

            auto slot = static_cast<std::size_t>(colKey(col.value));

            auto lower = makeCell(static_cast<PropKey>(slot), low);
            if (!lower.has_value())
                return ll::makeStringError(lower.error().message());

            auto upper = makeCell(static_cast<PropKey>(slot), high);
            if (!upper.has_value())
                return ll::makeStringError(upper.error().message());

            std::vector<BlockProp> params;
            params.reserve(3);
            params.push_back(parentParamOf(rid.value()));
            params.push_back(serializeCell(lower.value(), kAffinity[slot]));
            params.push_back(serializeCell(upper.value(), kAffinity[slot]));

            ensureColumnIndex(slot);

            std::string where = "s." + quoted(slot) + " BETWEEN ? AND ?";
            std::string order = "s." + quoted(slot) + ", b.id";

            return this->queryRows(
                "sideRowsRange:" + mSide + ":" + std::to_string(slot),
                this->rowSelectSql(where, order),
                params
            );
        }

        template <class T>
        [[nodiscard]] ll::Expected<std::vector<RowEntry>> rangeRows(E col, T const& low, T const& high) {
            return this->rangeRows(Key{col}, low, high);
        }

        [[nodiscard]] ll::Expected<std::unordered_map<std::string, std::string>> getRow(std::string_view rowKey) {
            auto rid = root();
            if (!rid.has_value())
                return ll::makeStringError(rid.error().message());

            auto found = readSideAt(rid.value(), rowKey);
            if (!found.has_value())
                return ll::makeStringError(found.error().message());

            std::unordered_map<std::string, std::string> out;
            if (!found.value().has_value())
                return out;

            SideRow& row = **found;
            RowCells cells = std::move(row.cells);

            if (!row.side && !row.payload) {
                auto rec = mRepo.store().load(row.id);
                if (!rec.has_value())
                    return ll::makeStringError(rec.error().message());

                cells = cellsOf(rec.value());
            }

            auto names = magic_enum::enum_names<E>();
            for (auto const& [k, p] : cells) {
                if (static_cast<std::size_t>(k) >= names.size())
                    continue;

                std::string v;
                switch (p.type) {
                    case PayloadType::Int: v = std::to_string(p.intValue); break;
                    case PayloadType::Double: {
                        char buf[64];
                        auto [q, ec] = std::to_chars(buf, buf + sizeof(buf), p.realValue);
                        v = std::string(buf, q);
                        break;
                    }
                    case PayloadType::Text: v = p.textValue; break;
                    default: break;
                }

                out[std::string(names[k])] = std::move(v);
            }

            return out;
        }

        [[nodiscard]] ll::Expected<void> setRow(
            std::string_view rowKey, std::unordered_map<std::string, std::string> const& cells) {
            if (cells.empty())
                return {};

            std::vector<BlockProp> values;
            values.reserve(cells.size());

            for (auto const& [cn, cv] : cells) {
                auto col = parseColumn(cn);
                if (!col.has_value())
                    return ll::makeStringError(col.error().message());

                auto slot = static_cast<std::size_t>(colKey(*col));
                auto cell = makeCell(static_cast<PropKey>(slot), cv);
                if (!cell.has_value())
                    return ll::makeStringError(cell.error().message());

                values.push_back(serializeCell(cell.value(), kAffinity[slot]));
            }

            std::sort(values.begin(), values.end(),
                [](BlockProp const& a, BlockProp const& b) { return a.key < b.key; });
            values.erase(std::unique(values.begin(), values.end(),
                [](BlockProp const& a, BlockProp const& b) { return a.key == b.key; }), values.end());

            auto rid = root();
            if (!rid.has_value())
                return ll::makeStringError(rid.error().message());

            auto written = writeRowAt(rid.value(), rowKey, values);
            if (!written.has_value())
                return ll::makeStringError(written.error().message());

            if (written.value()) {
                bumpTypedTableRevision();
                return {};
            }

            auto b = WriteBatch::begin(mRepo.store());
            if (!b.has_value())
                return ll::makeStringError(b.error().message());

            auto made = (*b)->upsertRow(rid.value(), rowKey);
            if (!made.has_value())
                return ll::makeStringError(made.error().message());

            auto r = writeRow(*made, values);
            if (!r.has_value())
                return ll::makeStringError(r.error().message());

            auto c = (*b)->commit();
            if (!c.has_value())
                return ll::makeStringError(c.error().message());

            bumpTypedTableRevision();
            return {};
        }

        class Batch {
            TypedTable& mOwner;
            BlockRepository& mRepo;
            std::unique_ptr<WriteBatch> mTx;
            BlockId mRoot;
            std::unordered_map<std::string, RowCells> mPending;
            std::unordered_set<std::string> mDeleted;

        public:
            Batch(TypedTable& owner, BlockRepository& repo, std::unique_ptr<WriteBatch> tx, BlockId root)
                : mOwner(owner), mRepo(repo), mTx(std::move(tx)), mRoot(root) {}

            template <class T>
            [[nodiscard]] ll::Expected<void> set(std::string_view rowKey, Key col, T const& v) {
                auto cell = makeCell(colKey(col.value), v);
                if (!cell.has_value())
                    return ll::makeStringError(cell.error().message());
                mPending[std::string(rowKey)][colKey(col.value)] = std::move(cell.value());
                return {};
            }

            template <class T>
            [[nodiscard]] ll::Expected<void> set(std::string_view rowKey, E col, T const& v) {
                return set(rowKey, Key{col}, v);
            }

            template <class T, detail::StringLike S>
            [[nodiscard]] ll::Expected<void> set(std::string_view rowKey, S col, T const& v) {
                auto parsed = parseColumn(std::string_view(col));
                if (!parsed.has_value())
                    return ll::makeStringError(parsed.error().message());

                return set(rowKey, Key{*parsed}, v);
            }

            template <class T>
            [[nodiscard]] ll::Expected<T> get(std::string_view rowKey, Key col, T const& def = T{}) {
                std::string key(rowKey);
                if (mDeleted.contains(key))
                    return def;

                auto pit = mPending.find(key);
                if (pit != mPending.end()) {
                    auto it = pit->second.find(colKey(col.value));
                    if (it != pit->second.end()) {
                        auto v = readCell<T>(it->second);
                        if (!v.has_value())
                            return ll::makeStringError(v.error().message());
                        return std::move(v.value());
                    }
                }

                auto id = mRepo.store().idOf(mRoot, rowKey);
                if (!id.has_value())
                    return ll::makeStringError(id.error().message());
                
                if (!id.value().has_value())
                    return def;

                auto cells = mOwner.readSideCells(*id.value());
                if (!cells.has_value())
                    return ll::makeStringError(cells.error().message());

                auto it = cells.value().find(colKey(col.value));
                if (it == cells.value().end())
                    return def;

                auto v = readCell<T>(it->second);
                if (!v.has_value())
                    return ll::makeStringError(v.error().message());

                return std::move(v.value());
            }

            template <class T>
            [[nodiscard]] ll::Expected<T> get(std::string_view rowKey, E col, T const& def = T{}) {
                return get(rowKey, Key{col}, def);
            }

            template <class T, detail::StringLike S>
            [[nodiscard]] ll::Expected<T> get(std::string_view rowKey, S col, T const& def = T{}) {
                auto parsed = parseColumn(std::string_view(col));
                if (!parsed.has_value())
                    return ll::makeStringError(parsed.error().message());

                return get(rowKey, Key{*parsed}, def);
            }

            [[nodiscard]] ll::Expected<bool> has(std::string_view rowKey) {
                std::string key(rowKey);
                if (mDeleted.contains(key))
                    return false;
                if (mPending.contains(key))
                    return true;

                auto r = mRepo.store().idOf(mRoot, rowKey);
                return r.has_value() && r.value().has_value();
            }

            [[nodiscard]] ll::Expected<void> del(std::string_view rowKey) {
                std::string key(rowKey);
                mDeleted.insert(std::move(key));
                mPending.erase(key);
                return {};
            }

            [[nodiscard]] WriteBatch& writeBatch() noexcept { return *mTx; }

            [[nodiscard]] ll::Expected<bool> commit() {
                for (auto& [rowKey, cells] : mPending) {
                    if (mDeleted.contains(rowKey))
                        continue;

                    auto rid = mTx->upsertRow(mRoot, rowKey);
                    if (!rid.has_value())
                        return ll::makeStringError(rid.error().message());

                    std::vector<BlockProp> values;
                    values.reserve(cells.size());
                    for (auto const& [k, p] : cells)
                        values.push_back(serializeCell(p, kAffinity[static_cast<std::size_t>(k)]));

                    std::sort(values.begin(), values.end(),
                        [](BlockProp const& a, BlockProp const& b) { return a.key < b.key; });

                    auto r = mOwner.writeRow(*rid, values);
                    if (!r.has_value())
                        return ll::makeStringError(r.error().message());
                }

                for (auto& rowKey : mDeleted) {
                    auto id = mRepo.store().idOf(mRoot, rowKey);
                    if (!id.has_value())
                        return ll::makeStringError(id.error().message());

                    if (!id.value().has_value())
                        continue;

                    auto r = mTx->control(*id.value(), BlockLifecycle::Deleted);
                    if (!r.has_value())
                        return ll::makeStringError(r.error().message());
                }

                auto committed = mTx->commit();
                if (!committed.has_value())
                    return ll::makeStringError(committed.error().message());

                bumpTypedTableRevision();
                return committed;
            }

            [[nodiscard]] ll::Expected<bool> rollback() { return mTx->rollback(); }
        };

        [[nodiscard]] ll::Expected<Batch> tx() {
            auto b = WriteBatch::begin(mRepo.store());
            if (!b.has_value())
                return ll::makeStringError(b.error().message());

            auto rid = root();
            if (!rid.has_value())
                return ll::makeStringError(rid.error().message());

            return Batch(*this, mRepo, std::move(*b), rid.value());
        }
    };

    [[nodiscard]] inline ll::Expected<void> clearTypedTable(BlockRepository& repo, std::string_view name) {
        auto root = repo.store().load(0, name);
        if (!root.has_value())
            return ll::makeStringError(root.error().message());

        auto removed = repo.store().controlChildren(root.value().id, BlockLifecycle::Deleted);
        if (!removed.has_value())
            return ll::makeStringError(removed.error().message());

        bumpTypedTableRevision();
        return {};
    }
}
