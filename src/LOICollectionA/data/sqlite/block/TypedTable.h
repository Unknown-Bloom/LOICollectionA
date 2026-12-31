#pragma once

#include <array>
#include <charconv>
#include <concepts>
#include <cstring>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>
#include <magic_enum/magic_enum.hpp>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sqlite/block/BlockError.h"
#include "LOICollectionA/data/sqlite/block/BlockRepository.h"
#include "LOICollectionA/data/sqlite/block/BlockStore.h"
#include "LOICollectionA/data/sqlite/block/Payload.h"
#include "LOICollectionA/data/sqlite/block/WriteBatch.h"

namespace LOICollection::data {
    enum class FindMode { And, Or };
    enum class CellAffinity { Text, Integer, Real, Blob };
    enum class TypedRowMode { Named, Identity };

    using Blob = std::vector<std::byte>;
    using RowCells = std::unordered_map<PropKey, BlockProp>;
    using RowAccessor = std::unordered_map<std::string, std::string>;
    using RowEntry = std::pair<std::string, RowAccessor>;

    LOICOLLECTION_A_NDAPI std::uint64_t typedTableRevision() noexcept;
    LOICOLLECTION_A_API void bumpTypedTableRevision() noexcept;

    LOICOLLECTION_A_NDAPI std::string_view asByteView(std::vector<std::byte> const& bytes) noexcept;
    LOICOLLECTION_A_NDAPI RowCells decodeRow(std::string_view blob);
    LOICOLLECTION_A_NDAPI RowCells cellsOf(BlockRecord const& record);
    LOICOLLECTION_A_NDAPI std::string cellToString(BlockProp const& prop);

    namespace detail {
        template <class S>
        concept StringLike = requires (S s) {
            { std::string_view(s) } -> std::convertible_to<std::string_view>;
        } && !std::is_enum_v<std::remove_cvref_t<S>>;

        class TypedTableCore;
    }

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

    template <class T>
    constexpr CellAffinity affinityOf() {
        if constexpr (std::is_same_v<std::remove_cvref_t<T>, Blob>)
            return CellAffinity::Blob;
        else if constexpr (std::is_floating_point_v<T>)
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

    namespace detail {
        class TypedTableBatch {
        public:
            TypedTableBatch(TypedTableBatch const&) = delete;
            TypedTableBatch& operator=(TypedTableBatch const&) = delete;
            TypedTableBatch(TypedTableBatch&&) noexcept;
            TypedTableBatch& operator=(TypedTableBatch&&) noexcept;
            ~TypedTableBatch();

            [[nodiscard]] ll::Expected<void> setCell(std::string_view rowKey, PropKey key, BlockProp value);
            [[nodiscard]] ll::Expected<std::optional<BlockProp>> getCell(std::string_view rowKey, PropKey key);
            [[nodiscard]] ll::Expected<bool> hasRow(std::string_view rowKey);
            [[nodiscard]] ll::Expected<void> delRow(std::string_view rowKey);

            [[nodiscard]] WriteBatch& writeBatch() noexcept;
            [[nodiscard]] ll::Expected<bool> commit();
            [[nodiscard]] ll::Expected<bool> rollback();

        private:
            friend class TypedTableCore;

            TypedTableBatch(
                TypedTableCore& owner, std::unique_ptr<WriteBatch> transaction, BlockId root
            );

            TypedTableCore* mOwner = nullptr;
            std::unique_ptr<WriteBatch> mTransaction;
            BlockId mRoot = 0;
            std::unordered_map<std::string, RowCells> mPending;
            std::unordered_set<std::string> mDeleted;
        };

        class TypedTableCore {
        public:
            struct Column {
                std::string name;
                CellAffinity affinity = CellAffinity::Text;
                bool indexed = false;
            };

            struct Spec {
                std::string name;
                std::uint32_t version = 1;
                std::string typeName;
                TypedRowMode mode = TypedRowMode::Named;
                std::vector<Column> columns;
            };

            using RowView = std::span<const BlockProp>;
            using RecordVisitor = std::function<void(BlockId, std::vector<BlockProp>&&)>;

            TypedTableCore(TypedTableCore const&) = default;
            TypedTableCore& operator=(TypedTableCore const&) = default;
            TypedTableCore(TypedTableCore&&) noexcept = default;
            TypedTableCore& operator=(TypedTableCore&&) noexcept = default;
            ~TypedTableCore();

            [[nodiscard]] static ll::Expected<TypedTableCore> open(BlockStore& store, Spec spec);

            [[nodiscard]] BlockId root();
            [[nodiscard]] std::string_view name() const noexcept;
            [[nodiscard]] std::size_t columnCount() const noexcept;
            [[nodiscard]] CellAffinity columnAffinity(std::size_t slot) const noexcept;
            [[nodiscard]] std::optional<std::size_t> columnIndex(std::string_view column) const noexcept;
            [[nodiscard]] TypedRowMode mode() const noexcept;
            [[nodiscard]] std::uint32_t version() const noexcept;
            [[nodiscard]] std::string_view typeName() const noexcept;
            [[nodiscard]] std::vector<Column> const& columns() const noexcept;

            [[nodiscard]] ll::Expected<void> setCell(std::string_view rowKey, PropKey key, BlockProp value);
            [[nodiscard]] ll::Expected<std::optional<BlockProp>> getCell(std::string_view rowKey, PropKey key);
            [[nodiscard]] ll::Expected<void> delRow(std::string_view rowKey);
            [[nodiscard]] ll::Expected<bool> hasRow(std::string_view rowKey);
            [[nodiscard]] ll::Expected<std::vector<std::string>> listRows();

            [[nodiscard]] ll::Expected<std::vector<std::string>> findRows(
                FindMode mode, std::vector<std::pair<PropKey, std::string>> const& conditions
            );
            [[nodiscard]] ll::Expected<std::vector<BlockProp>> findValues(
                PropKey project, FindMode mode,
                std::vector<std::pair<PropKey, std::string>> const& conditions
            );
            [[nodiscard]] ll::Expected<std::vector<std::string>> rangeNames(
                PropKey column, BlockProp const& low, BlockProp const& high
            );
            [[nodiscard]] ll::Expected<std::vector<RowEntry>> getRowEntries(
                FindMode mode, std::vector<std::pair<PropKey, std::string>> const& conditions
            );
            [[nodiscard]] ll::Expected<std::vector<RowEntry>> rangeRowEntries(
                PropKey column, BlockProp const& low, BlockProp const& high
            );
            [[nodiscard]] ll::Expected<RowAccessor> getRowMap(std::string_view rowKey);
            [[nodiscard]] ll::Expected<void> setRowMap(std::string_view rowKey, RowAccessor const& cells);

            [[nodiscard]] ll::Expected<TypedTableBatch> beginBatch();

            [[nodiscard]] ll::Expected<std::vector<BlockId>> appendRows(std::span<const RowView> rows);
            [[nodiscard]] ll::Expected<BlockId> appendRow(RowView row);
            [[nodiscard]] ll::Expected<void> forEachRecordByIds(
                std::span<const BlockId> ids, RecordVisitor const& visitor
            );
            [[nodiscard]] ll::Expected<std::vector<BlockId>> findIds(
                FindMode mode, std::vector<std::pair<PropKey, std::string>> const& conditions, size_t limit
            );
            [[nodiscard]] ll::Expected<std::vector<BlockId>> rangeIds(
                PropKey column, BlockProp const& low, BlockProp const& high, size_t limit
            );
            [[nodiscard]] ll::Expected<void> controlRows(std::span<const BlockId> ids, BlockLifecycle to);
            [[nodiscard]] ll::Expected<void> adoptRecords(
                std::span<const BlockId> ids, std::span<const RowView> rows
            );
            [[nodiscard]] ll::Expected<size_t> countRows();

        private:
            friend class TypedTableBatch;

            struct Impl;

            explicit TypedTableCore(std::shared_ptr<Impl> impl) : mImpl(std::move(impl)) {}

            std::shared_ptr<Impl> mImpl;
        };
    }

    template <class E, std::uint32_t Version = 1, TypedRowMode Mode = TypedRowMode::Named>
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

        static constexpr PropKey colKey(E c) noexcept {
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

        static ll::Expected<BlockProp> makeCell(PropKey key, std::string const& v) {
            BlockProp p;
            p.key = key;
            p.type = PayloadType::Text;
            p.textValue = v;
            return p;
        }
        static ll::Expected<BlockProp> makeCell(PropKey key, Blob const& v) {
            BlockProp p;
            p.key = key;
            p.type = PayloadType::Blob;
            if (!v.empty())
                p.textValue.assign(reinterpret_cast<char const*>(v.data()), v.size());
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
            requires(!std::is_same_v<T, std::string> && !std::is_same_v<T, Blob>
                     && !std::is_integral_v<T> && !std::is_floating_point_v<T>)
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
                if (p.type == PayloadType::Text || p.type == PayloadType::Blob)
                    return p.textValue;
                return cellToString(p);
            } else if constexpr (std::is_same_v<T, Blob>) {
                Blob out(p.textValue.size());
                if (!out.empty())
                    std::memcpy(out.data(), p.textValue.data(), p.textValue.size());
                return out;
            } else if constexpr (std::is_same_v<T, bool>) {
                if (p.type == PayloadType::Text)
                    return p.textValue == "1" || p.textValue == "true";

                return p.intValue != 0;
            } else if constexpr (std::is_integral_v<T>) {
                if (p.type == PayloadType::Text) {
                    T v{};
                    auto [ptr, ec] = std::from_chars(
                        p.textValue.data(), p.textValue.data() + p.textValue.size(), v
                    );
                    if (ec != std::errc() || ptr != p.textValue.data() + p.textValue.size())
                        return ll::makeStringError("cell decode integer failed");

                    return v;
                }

                return static_cast<T>(p.intValue);
            } else if constexpr (std::is_floating_point_v<T>) {
                if (p.type == PayloadType::Text) {
                    double v{};
                    auto [ptr, ec] = std::from_chars(
                        p.textValue.data(), p.textValue.data() + p.textValue.size(), v
                    );
                    if (ec != std::errc())
                        return ll::makeStringError("cell decode float failed");

                    return static_cast<T>(v);
                }

                return static_cast<T>(p.realValue);
            } else {
                return CellCodec<T>::decode(p.textValue);
            }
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
                    auto [ptr, ec] = std::from_chars(
                        p.textValue.data(), p.textValue.data() + p.textValue.size(), v
                    );
                    out.intValue = (ec == std::errc()) ? v : 0;
                }
            } else if (a == CellAffinity::Real) {
                out.type = PayloadType::Double;
                if (p.type == PayloadType::Double) {
                    out.realValue = p.realValue;
                } else {
                    double v = 0.0;
                    auto [ptr, ec] = std::from_chars(
                        p.textValue.data(), p.textValue.data() + p.textValue.size(), v
                    );
                    out.realValue = (ec == std::errc()) ? v : 0.0;
                }
            } else if (a == CellAffinity::Blob) {
                out.type = PayloadType::Blob;
                out.textValue = p.type == PayloadType::Blob ? p.textValue : cellToString(p);
            } else {
                out.type = PayloadType::Text;
                out.textValue = cellToString(p);
            }

            return out;
        }

    public:
        struct Row {
            std::array<BlockProp, N> cells;

            Row() {
                for (std::size_t i = 0; i < N; ++i)
                    cells[i].key = static_cast<PropKey>(i);
            }

            [[nodiscard]] std::span<const BlockProp> span() const noexcept { return std::span<const BlockProp>{cells}; }

            [[nodiscard]] bool has(E col) const noexcept {
                return cells[static_cast<std::size_t>(colKey(col))].type != PayloadType::Null;
            }

            template <class T>
            [[nodiscard]] ll::Expected<void> set(E col, T const& value) {
                auto slot = static_cast<std::size_t>(colKey(col));
                auto cell = TypedTable::makeCell(static_cast<PropKey>(slot), value);
                if (!cell.has_value())
                    return ll::makeStringError(cell.error().message());

                cells[slot] = TypedTable::serializeCell(*cell, kAffinity[slot]);
                return {};
            }

            template <class T>
            [[nodiscard]] ll::Expected<T> get(E col, T const& def = T{}) const {
                auto slot = static_cast<std::size_t>(colKey(col));
                auto const& cell = cells[slot];
                if (cell.type == PayloadType::Null)
                    return def;

                return TypedTable::readCell<T>(cell);
            }
        };

        struct Record {
            BlockId id = 0;
            Row row;
        };

        using RowAccessor = std::unordered_map<std::string, std::string>;
        using RowEntry = std::pair<std::string, RowAccessor>;

        class Batch {
        public:
            explicit Batch(detail::TypedTableBatch batch) : mBatch(std::move(batch)) {}
            Batch(Batch const&) = delete;
            Batch& operator=(Batch const&) = delete;
            Batch(Batch&&) noexcept = default;
            Batch& operator=(Batch&&) noexcept = default;

            template <class T>
            [[nodiscard]] ll::Expected<void> set(std::string_view rowKey, Key col, T const& v) {
                auto cell = makeCell(colKey(col.value), v);
                if (!cell.has_value())
                    return ll::makeStringError(cell.error().message());

                auto slot = static_cast<std::size_t>(colKey(col.value));
                return this->mBatch.setCell(
                    rowKey, static_cast<PropKey>(slot),
                    serializeCell(cell.value(), kAffinity[slot])
                );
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
                auto cell = this->mBatch.getCell(rowKey, colKey(col.value));
                if (!cell.has_value())
                    return ll::makeStringError(cell.error().message());

                if (!cell->has_value())
                    return def;

                return readCell<T>(**cell);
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
                return this->mBatch.hasRow(rowKey);
            }

            [[nodiscard]] ll::Expected<void> del(std::string_view rowKey) {
                return this->mBatch.delRow(rowKey);
            }

            [[nodiscard]] WriteBatch& writeBatch() noexcept { return this->mBatch.writeBatch(); }

            [[nodiscard]] ll::Expected<bool> commit() { return this->mBatch.commit(); }
            [[nodiscard]] ll::Expected<bool> rollback() { return this->mBatch.rollback(); }

        private:
            detail::TypedTableBatch mBatch;
        };

    private:
        detail::TypedTableCore mCore;

        explicit TypedTable(detail::TypedTableCore core) : mCore(std::move(core)) {}

    public:
        [[nodiscard]] static ll::Expected<TypedTable> open(BlockStore& store, std::string_view name) {
            detail::TypedTableCore::Spec spec;
            spec.name = std::string(name);
            spec.version = Version;
            spec.typeName = std::string(magic_enum::enum_type_name<E>());
            spec.mode = Mode;

            auto names = magic_enum::enum_names<E>();
            spec.columns.reserve(N);
            for (std::size_t i = 0; i < N; ++i)
                spec.columns.push_back(
                    detail::TypedTableCore::Column{std::string(names[i]), kAffinity[i], kIndexed[i]}
                );

            auto core = detail::TypedTableCore::open(store, std::move(spec));
            if (!core.has_value())
                return ll::forwardError(core.error());

            return TypedTable(std::move(*core));
        }

        [[nodiscard]] static ll::Expected<TypedTable> open(
            BlockRepository& repo, std::string_view name
        ) {
            return open(repo.store(), name);
        }

        template <class T>
        [[nodiscard]] ll::Expected<void> set(std::string_view rowKey, Key col, T const& v) {
            auto cell = makeCell(colKey(col.value), v);
            if (!cell.has_value())
                return ll::makeStringError(cell.error().message());

            auto slot = static_cast<std::size_t>(colKey(col.value));
            return this->mCore.setCell(
                rowKey, static_cast<PropKey>(slot), serializeCell(cell.value(), kAffinity[slot])
            );
        }

        template <class T>
        [[nodiscard]] ll::Expected<void> set(std::string_view rowKey, E col, T const& v) {
            return set(rowKey, Key{col}, v);
        }

        template <class T>
        [[nodiscard]] ll::Expected<T> get(std::string_view rowKey, Key col, T const& def = T{}) {
            auto cell = this->mCore.getCell(rowKey, colKey(col.value));
            if (!cell.has_value())
                return ll::makeStringError(cell.error().message());

            if (!cell->has_value())
                return def;

            return readCell<T>(**cell);
        }

        template <class T>
        [[nodiscard]] ll::Expected<T> get(std::string_view rowKey, E col, T const& def = T{}) {
            return get(rowKey, Key{col}, def);
        }

        [[nodiscard]] ll::Expected<void> del(std::string_view rowKey) {
            return this->mCore.delRow(rowKey);
        }

        [[nodiscard]] ll::Expected<bool> has(std::string_view rowKey) {
            return this->mCore.hasRow(rowKey);
        }

        [[nodiscard]] ll::Expected<std::vector<std::string>> list() {
            return this->mCore.listRows();
        }

        [[nodiscard]] BlockId root() { return this->mCore.root(); }
        [[nodiscard]] std::string_view name() const noexcept { return this->mCore.name(); }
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
            std::vector<std::pair<PropKey, std::string>> conditions;
            conditions.reserve(conds.size());
            for (auto const& [col, value] : conds)
                conditions.emplace_back(colKey(col.value), value);

            return this->mCore.findRows(mode, conditions);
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
            std::vector<std::pair<PropKey, std::string>> conditions;
            conditions.reserve(conds.size());
            for (auto const& [col, value] : conds)
                conditions.emplace_back(colKey(col.value), value);

            auto cells = this->mCore.findValues(colKey(project.value), mode, conditions);
            if (!cells.has_value())
                return ll::makeStringError(cells.error().message());

            std::vector<T> out;
            out.reserve(cells->size());
            for (auto const& cell : cells.value()) {
                if (cell.type == PayloadType::Null) {
                    out.push_back(T{});
                    continue;
                }

                auto value = readCell<T>(cell);
                if (!value.has_value())
                    return ll::makeStringError(value.error().message());

                out.emplace_back(std::move(*value));
            }

            return out;
        }

        template <class T>
        [[nodiscard]] ll::Expected<std::vector<std::string>> range(
            Key col, T const& low, T const& high) {
            auto slot = static_cast<std::size_t>(colKey(col.value));
            auto lower = makeCell(static_cast<PropKey>(slot), low);
            if (!lower.has_value())
                return ll::makeStringError(lower.error().message());

            auto upper = makeCell(static_cast<PropKey>(slot), high);
            if (!upper.has_value())
                return ll::makeStringError(upper.error().message());

            return this->mCore.rangeNames(
                static_cast<PropKey>(slot),
                serializeCell(lower.value(), kAffinity[slot]),
                serializeCell(upper.value(), kAffinity[slot])
            );
        }

        template <class T>
        [[nodiscard]] ll::Expected<std::vector<std::string>> range(
            E col, T const& low, T const& high) {
            return range(Key{col}, low, high);
        }

        [[nodiscard]] ll::Expected<std::vector<RowEntry>> getRows() {
            return getRows(FindMode::And, {});
        }

        [[nodiscard]] ll::Expected<std::vector<RowEntry>> getRows(
            FindMode mode, std::vector<std::pair<Key, std::string>> const& conds) {
            std::vector<std::pair<PropKey, std::string>> conditions;
            conditions.reserve(conds.size());
            for (auto const& [col, value] : conds)
                conditions.emplace_back(colKey(col.value), value);

            return this->mCore.getRowEntries(mode, conditions);
        }

        template <class T>
        [[nodiscard]] ll::Expected<std::vector<RowEntry>> rangeRows(
            Key col, T const& low, T const& high) {
            auto slot = static_cast<std::size_t>(colKey(col.value));
            auto lower = makeCell(static_cast<PropKey>(slot), low);
            if (!lower.has_value())
                return ll::makeStringError(lower.error().message());

            auto upper = makeCell(static_cast<PropKey>(slot), high);
            if (!upper.has_value())
                return ll::makeStringError(upper.error().message());

            return this->mCore.rangeRowEntries(
                static_cast<PropKey>(slot),
                serializeCell(lower.value(), kAffinity[slot]),
                serializeCell(upper.value(), kAffinity[slot])
            );
        }

        template <class T>
        [[nodiscard]] ll::Expected<std::vector<RowEntry>> rangeRows(
            E col, T const& low, T const& high) {
            return rangeRows(Key{col}, low, high);
        }

        [[nodiscard]] ll::Expected<RowAccessor> getRow(std::string_view rowKey) {
            return this->mCore.getRowMap(rowKey);
        }

        [[nodiscard]] ll::Expected<void> setRow(
            std::string_view rowKey, RowAccessor const& cells) {
            return this->mCore.setRowMap(rowKey, cells);
        }

        [[nodiscard]] ll::Expected<Batch> tx() {
            auto batch = this->mCore.beginBatch();
            if (!batch.has_value())
                return ll::makeStringError(batch.error().message());

            return Batch(std::move(*batch));
        }

        [[nodiscard]] ll::Expected<BlockId> append(Row const& row)
            requires (Mode == TypedRowMode::Identity) {
            return this->mCore.appendRow(row.span());
        }

        [[nodiscard]] ll::Expected<std::vector<BlockId>> appendMany(
            std::span<const Row> rows
        ) requires (Mode == TypedRowMode::Identity) {
            if (rows.empty())
                return std::vector<BlockId>{};

            std::vector<detail::TypedTableCore::RowView> views;
            views.reserve(rows.size());
            for (auto const& row : rows)
                views.emplace_back(row.span());

            return this->mCore.appendRows(views);
        }

        [[nodiscard]] ll::Expected<std::vector<Record>> readByIds(
            std::span<const BlockId> ids
        ) requires (Mode == TypedRowMode::Identity) {
            std::vector<Record> out;
            if (ids.empty())
                return out;

            auto result = this->mCore.forEachRecordByIds(
                ids, [&out](BlockId id, std::vector<BlockProp>&& cells) -> void {
                    Record record;
                    record.id = id;
                    for (auto& cell : cells) {
                        auto slot = static_cast<std::size_t>(cell.key);
                        if (slot < N)
                            record.row.cells[slot] = std::move(cell);
                    }

                    out.emplace_back(std::move(record));
                }
            );

            if (!result.has_value())
                return ll::makeStringError(result.error().message());

            return out;
        }

        [[nodiscard]] ll::Expected<std::vector<BlockId>> findIds(
            FindMode mode, std::vector<std::pair<Key, std::string>> const& conds, size_t limit = 0
        ) requires (Mode == TypedRowMode::Identity) {
            std::vector<std::pair<PropKey, std::string>> conditions;
            conditions.reserve(conds.size());
            for (auto const& [col, value] : conds)
                conditions.emplace_back(colKey(col.value), value);

            return this->mCore.findIds(mode, conditions, limit);
        }

        template <class T>
        [[nodiscard]] ll::Expected<std::vector<BlockId>> rangeIds(
            Key col, T const& low, T const& high, size_t limit = 0
        ) requires (Mode == TypedRowMode::Identity) {
            auto slot = static_cast<std::size_t>(colKey(col.value));
            auto lower = makeCell(static_cast<PropKey>(slot), low);
            if (!lower.has_value())
                return ll::makeStringError(lower.error().message());

            auto upper = makeCell(static_cast<PropKey>(slot), high);
            if (!upper.has_value())
                return ll::makeStringError(upper.error().message());

            return this->mCore.rangeIds(
                static_cast<PropKey>(slot),
                serializeCell(lower.value(), kAffinity[slot]),
                serializeCell(upper.value(), kAffinity[slot]),
                limit
            );
        }

        template <class T>
        [[nodiscard]] ll::Expected<std::vector<BlockId>> rangeIds(
            E col, T const& low, T const& high, size_t limit = 0
        ) requires (Mode == TypedRowMode::Identity) {
            return rangeIds(Key{col}, low, high, limit);
        }

        [[nodiscard]] ll::Expected<void> controlRows(
            std::span<const BlockId> ids, BlockLifecycle to
        ) requires (Mode == TypedRowMode::Identity) {
            return this->mCore.controlRows(ids, to);
        }

        [[nodiscard]] ll::Expected<void> adoptRecords(
            std::span<const BlockId> ids, std::span<const Row> rows
        ) requires (Mode == TypedRowMode::Identity) {
            if (ids.size() != rows.size())
                return ll::makeStringError("adoptRecords id and row counts differ");

            std::vector<detail::TypedTableCore::RowView> views;
            views.reserve(rows.size());
            for (auto const& row : rows)
                views.emplace_back(row.span());

            return this->mCore.adoptRecords(ids, views);
        }

        [[nodiscard]] ll::Expected<size_t> count() requires (Mode == TypedRowMode::Identity) {
            return this->mCore.countRows();
        }
    };

    [[nodiscard]] LOICOLLECTION_A_NDAPI ll::Expected<void> clearTypedTable(
        BlockRepository& repo, std::string_view name
    );

    [[nodiscard]] LOICOLLECTION_A_NDAPI ll::Expected<void> clearTypedTable(
        BlockStore& store, std::string_view name
    );
}
