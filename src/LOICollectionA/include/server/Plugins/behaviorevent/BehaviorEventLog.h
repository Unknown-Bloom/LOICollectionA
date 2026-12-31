#pragma once

#include <span>
#include <cstddef>
#include <mutex>
#include <memory>
#include <string>
#include <vector>
#include <utility>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sqlite/block/BlockStore.h"
#include "LOICollectionA/include/server/Plugins/behaviorevent/BehaviorEventSchema.h"

namespace LOICollection::server::Plugins {
    class BehaviorEventLog {
    public:
        using Table = data::TypedTable<BehaviorEventCol, 1, data::TypedRowMode::Identity>;
        using Row = std::unordered_map<std::string, std::string>;
        using Rows = std::unordered_map<std::string, Row>;

        struct PreparedEvent {
            std::string name;
            std::string type;
            std::optional<std::int64_t> timestamp;
            std::int64_t order = 0;
            std::int64_t actor = 0;
            std::int64_t posX = 0;
            std::int64_t posY = 0;
            std::int64_t posZ = 0;
            std::int64_t dimension = 0;
            std::vector<std::pair<std::string, std::string>> fields;
            // Values already serialized as binary NBT (currently event_operable / event_operable_entity).
            std::vector<std::pair<std::string, std::vector<std::byte>>> binaryFields;
        };

        struct OrderedRow {
            BlockId id = 0;
            Row row;
            std::int64_t order = 0;
            std::int64_t timestamp = 0;
        };

        // Structured event view used by rollback/backtrack to avoid string maps and SNBT parsing.
        struct Record {
            BlockId id = 0;
            std::int64_t order = 0;
            std::int64_t timestamp = 0;
            int posX = 0;
            int posY = 0;
            int posZ = 0;
            int dimension = 0;

            std::optional<std::string> blockSnbt;
            std::optional<std::string> entitySnbt;
            std::optional<std::vector<std::byte>> blockNbt;
            std::optional<std::vector<std::byte>> entityNbt;
        };

        LOICOLLECTION_A_API ~BehaviorEventLog();

        BehaviorEventLog(BehaviorEventLog const&) = delete;
        BehaviorEventLog& operator=(BehaviorEventLog const&) = delete;

        LOICOLLECTION_A_NDAPI static ll::Expected<std::unique_ptr<BehaviorEventLog>> create(BlockStore& store, std::string_view rootName);
        LOICOLLECTION_A_NDAPI static ll::Expected<std::unique_ptr<BehaviorEventLog>> create(std::shared_ptr<BlockStore> store, std::string_view rootName);

        LOICOLLECTION_A_NDAPI ll::Expected<BlockId> append(PreparedEvent const& event);
        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<BlockId>> appendMany(std::span<const PreparedEvent> events);

        LOICOLLECTION_A_NDAPI ll::Expected<Row> read(BlockId id);
        LOICOLLECTION_A_NDAPI ll::Expected<Rows> read(std::span<const BlockId> ids);
        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<OrderedRow>> readOrdered(std::span<const BlockId> ids);
        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<Record>> readRecords(std::span<const BlockId> ids);

        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<BlockId>> all(size_t limit = 0);
        
        LOICOLLECTION_A_NDAPI ll::Expected<size_t> count();

        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<BlockId>> byTimeRange(
            std::int64_t from, std::int64_t to, size_t limit = 0
        );
        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<BlockId>> byName(std::string_view name, size_t limit = 0);
        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<BlockId>> byType(std::string_view type, size_t limit = 0);
        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<BlockId>> byActor(std::int64_t actor, size_t limit = 0);
        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<BlockId>> byDimension(std::int64_t dimension, size_t limit = 0);
        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<BlockId>> byPosition(
            std::int64_t x, std::int64_t y, std::int64_t z, size_t limit = 0
        );

        LOICOLLECTION_A_NDAPI ll::Expected<void> erase(std::span<const BlockId> ids);
        LOICOLLECTION_A_NDAPI ll::Expected<size_t> archiveBefore(std::int64_t timestamp);

        LOICOLLECTION_A_NDAPI BlockId root() const noexcept { return mRoot; }

    private:
        struct Decoded {
            Row row;
            std::int64_t order = 0;
            std::int64_t timestamp = 0;
        };

        explicit BehaviorEventLog(std::shared_ptr<BlockStore> store);

        [[nodiscard]] ll::Expected<std::int32_t> intern(std::string_view name);
        [[nodiscard]] ll::Expected<std::string> unintern(std::int32_t id);

        [[nodiscard]] ll::Expected<Table::Row> encode(PreparedEvent const& event);
        [[nodiscard]] ll::Expected<Decoded> decode(Table::Row const& row);

        std::shared_ptr<BlockStore> mStore;
        std::unique_ptr<Table> mTable;
        BlockId mRoot = 0;

        std::mutex mDictMutex;
        std::unordered_map<std::string, std::int32_t> mDictIds;
        std::unordered_map<std::int32_t, std::string> mDictNames;
        std::unordered_set<std::int32_t> mMissingIds;
    };

    inline std::string readBehaviorEventLogFieldOf(BehaviorEventLog::Row const& row, std::string_view key) {
        auto it = row.find(std::string(key));
        return it == row.end() ? std::string{} : it->second;
    }
}
