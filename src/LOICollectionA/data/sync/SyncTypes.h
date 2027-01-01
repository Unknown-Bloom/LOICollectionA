#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sqlite/block/BlockStore.h"

namespace LOICollection::data::sync {
    using NodeId = std::uint64_t;
    using OriginId = NodeId;
    using Seq = std::uint64_t;

    struct Hlc {
        std::int64_t wall = 0;
        std::uint32_t logic = 0;

        [[nodiscard]] friend bool operator==(Hlc const&, Hlc const&) noexcept = default;

        [[nodiscard]] friend auto operator<=>(Hlc const& left, Hlc const& right) noexcept {
            if (left.wall != right.wall)
                return left.wall <=> right.wall;
            return left.logic <=> right.logic;
        }
    };

    enum class ChangeKind : std::uint8_t {
        Upsert = 0,
        Delete = 1,
        Clear = 2
    };

    struct CellVersion {
        std::int64_t wall = 0;
        std::uint32_t logic = 0;
        NodeId node = 0;
        std::uint64_t fence = 0;

        [[nodiscard]] friend bool operator==(CellVersion const&, CellVersion const&) noexcept = default;

        [[nodiscard]] friend auto operator<=>(CellVersion const& left, CellVersion const& right) noexcept {
            if (left.fence != right.fence)
                return left.fence <=> right.fence;
            if (left.wall != right.wall)
                return left.wall <=> right.wall;
            if (left.logic != right.logic)
                return left.logic <=> right.logic;
            return left.node <=> right.node;
        }
    };

    struct RowChange {
        std::string table;
        std::string key;
        ChangeKind kind = ChangeKind::Upsert;
        std::vector<BlockProp> cells;
        OriginId origin = 0;
        Hlc hlc{};
        std::vector<CellVersion> versions;
        std::uint64_t fence = 0;
    };

    struct ChangeSet {
        OriginId origin = 0;
        Seq seq = 0;
        Hlc hlc;
        std::vector<RowChange> rows;
        std::array<std::uint8_t, 64> signature{};

        [[nodiscard]] bool empty() const noexcept { return this->rows.empty(); }
    };

    enum class ColumnAffinity : std::uint8_t {
        Text = 0,
        Integer = 1,
        Real = 2,
        Blob = 3
    };

    struct ColumnSchema {
        std::string name;
        ColumnAffinity affinity = ColumnAffinity::Text;
        bool indexed = false;
    };

    struct TableSchema {
        std::string dataset;
        std::string name;
        std::uint32_t version = 1;
        std::string typeName;
        std::uint8_t mode = 0;
        std::vector<ColumnSchema> columns;

        [[nodiscard]] std::string fingerprint() const;
        [[nodiscard]] std::optional<std::size_t> columnIndex(std::string_view column) const noexcept;
        [[nodiscard]] std::optional<std::size_t> rowXuidSlot() const noexcept;
        [[nodiscard]] std::vector<std::pair<std::size_t, std::size_t>> refXuidSlots() const;
        [[nodiscard]] bool timeFold() const noexcept;
    };

    enum class SyncTablePolicy : std::uint8_t {
        Lww = 0,
        SingleWriter = 1,
        LocalOnly = 2,
        KeyOwner = 3
    };

    [[nodiscard]] LOICOLLECTION_A_NDAPI std::uint64_t ownershipScore(
        std::string_view dataset, std::string_view table, std::string_view key, NodeId node
    ) noexcept;

    [[nodiscard]] LOICOLLECTION_A_NDAPI NodeId selectRowOwner(
        std::string_view dataset, std::string_view table, std::string_view key,
        std::span<NodeId const> nodes, NodeId fallback
    ) noexcept;

    struct ColumnExplanation {
        std::string column;
        std::string value;
        CellVersion version;
        bool hasVersion = false;
    };

    struct RowExplanation {
        std::string dataset;
        std::string table;
        std::string key;
        bool tombstone = false;
        std::optional<CellVersion> tombstoneVersion;
        std::vector<ColumnExplanation> columns;
    };

    struct CompactionFloor {
        OriginId origin = 0;
        Seq seq = 0;
        Hlc hlc{};
    };

    struct OriginDigest {
        OriginId origin = 0;
        Seq seq = 0;
        std::uint64_t count = 0;
        std::array<std::uint8_t, 32> root{};
    };

    struct SnapshotManifestData {
        std::string dataset;
        OriginId origin = 0;
        std::uint64_t generation = 0;
        Seq watermarkSeq = 0;
        std::uint32_t pageCount = 0;
        std::uint64_t totalBytes = 0;
        std::array<std::uint8_t, 32> root{};
        std::array<std::uint8_t, 64> signature{};
    };

    struct JournalExtent {
        OriginId origin = 0;
        Seq minSeq = 0;
        Seq maxSeq = 0;
        Seq floorSeq = 0;
        Hlc floorHlc{};
    };

    inline constexpr std::string_view kTimeFoldPrefix = "@timefold:";

    LOICOLLECTION_A_NDAPI bool isTimeFoldTable(std::string_view table) noexcept;
    LOICOLLECTION_A_NDAPI std::string timeFoldTable(std::string_view name);
    LOICOLLECTION_A_NDAPI std::string_view timeFoldName(std::string_view table) noexcept;
}
