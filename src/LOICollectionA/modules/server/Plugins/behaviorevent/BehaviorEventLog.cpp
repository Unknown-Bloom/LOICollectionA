#include <tuple>
#include <limits>
#include <memory>
#include <string>
#include <cstring>
#include <utility>
#include <algorithm>

#include <mc/deps/nbt/Tag.h>
#include <mc/deps/nbt/CompoundTag.h>

#include "LOICollectionA/data/sqlite/block/Payload.h"
#include "LOICollectionA/data/sqlite/block/BlockError.h"

#include "LOICollectionA/include/server/Plugins/behaviorevent/BehaviorEventLog.h"
#include "LOICollectionA/include/server/Plugins/behaviorevent/BehaviorEventRollback.h"

namespace LOICollection::server::Plugins {
    namespace {
        std::size_t slotOf(BehaviorEventCol column) noexcept {
            return static_cast<std::size_t>(column);
        }

        std::int64_t intCell(BehaviorEventLog::Table::Row const& row, BehaviorEventCol column) {
            auto const& cell = row.cells[slotOf(column)];
            return cell.type == PayloadType::Null ? 0 : cell.intValue;
        }

        bool hasCell(BehaviorEventLog::Table::Row const& row, BehaviorEventCol column) {
            return row.cells[slotOf(column)].type != PayloadType::Null;
        }

        constexpr std::string_view kBlockField = "event_operable";
        constexpr std::string_view kEntityField = "event_operable_entity";

        ll::Expected<std::vector<std::byte>> binaryNbtOf(std::string_view snbt) {
            auto tag = CompoundTag::fromSnbt(snbt);
            if (!tag.has_value())
                return ll::makeStringError(tag.error().message());

            auto binary = tag.value().toBinaryNbt();
            std::vector<std::byte> bytes(binary.size());
            if (!binary.empty())
                std::memcpy(bytes.data(), binary.data(), binary.size());
            return bytes;
        }

        std::optional<std::string> snbtOfBinary(std::string_view binary) {
            auto tag = CompoundTag::fromBinaryNbt(binary);
            if (!tag.has_value())
                return std::nullopt;
            return tag.value().toSnbt(SnbtFormat::Minimize, 0);
        }
    }

    ll::Expected<std::unique_ptr<BehaviorEventLog>> BehaviorEventLog::create(BlockStore& store, std::string_view rootName) {
        return create(std::shared_ptr<BlockStore>(&store, [](BlockStore*) -> void {}), rootName);
    }

    ll::Expected<std::unique_ptr<BehaviorEventLog>> BehaviorEventLog::create(std::shared_ptr<BlockStore> store, std::string_view rootName) {
        if (!store)
            return ll::makeStringError("block store is null");

        auto table = Table::open(*store, rootName);
        if (!table.has_value())
            return ll::makeStringError(table.error().message());

        auto log = std::unique_ptr<BehaviorEventLog>(new BehaviorEventLog(std::move(store)));
        log->mTable = std::make_unique<Table>(std::move(*table));
        log->mRoot = log->mTable->root();

        return log;
    }

    BehaviorEventLog::BehaviorEventLog(std::shared_ptr<BlockStore> store) : mStore(std::move(store)) {}
    BehaviorEventLog::~BehaviorEventLog() = default;

    ll::Expected<std::int32_t> BehaviorEventLog::intern(std::string_view name) {
        std::string key(name);

        {
            std::lock_guard<std::mutex> guard(mDictMutex);
            if (auto it = mDictIds.find(key); it != mDictIds.end())
                return it->second;
        }

        auto id = mStore->intern(name);
        if (!id.has_value())
            return ll::makeStringError(id.error().message());

        {
            std::lock_guard<std::mutex> guard(mDictMutex);
            mDictIds.emplace(key, *id);
            mDictNames.emplace(*id, key);
        }

        return *id;
    }

    ll::Expected<std::string> BehaviorEventLog::unintern(std::int32_t id) {
        {
            std::lock_guard<std::mutex> guard(mDictMutex);
            if (auto it = mDictNames.find(id); it != mDictNames.end())
                return it->second;

            if (mMissingIds.contains(id))
                return ll::makeStringError("dict id not found");
        }

        auto name = mStore->unintern(id);
        if (!name.has_value()) {
            if (name.error().isA<ll::ErrorCodeError>()
                && name.error().as<ll::ErrorCodeError>().ec
                    == BlockError::makeErrorCode(BlockError::BlockErrorCode::NotFound)) {
                std::lock_guard<std::mutex> guard(mDictMutex);
                mMissingIds.emplace(id);
            }

            return ll::makeStringError(name.error().message());
        }

        {
            std::lock_guard<std::mutex> guard(mDictMutex);
            mDictIds.emplace(*name, id);
            mDictNames.emplace(id, *name);
        }

        return *name;
    }

    ll::Expected<BehaviorEventLog::Table::Row> BehaviorEventLog::encode(PreparedEvent const& event) {
        Table::Row row;

        auto name = this->intern(event.name);
        if (!name.has_value())
            return ll::makeStringError(name.error().message());

        if (auto set = row.set(BehaviorEventCol::name, static_cast<std::int64_t>(*name)); !set.has_value())
            return ll::makeStringError(set.error().message());

        if (!event.type.empty()) {
            auto type = this->intern(event.type);
            if (!type.has_value())
                return ll::makeStringError(type.error().message());

            if (auto set = row.set(BehaviorEventCol::type, static_cast<std::int64_t>(*type)); !set.has_value())
                return ll::makeStringError(set.error().message());
        }

        if (event.timestamp.has_value()) {
            if (auto set = row.set(BehaviorEventCol::timestamp, *event.timestamp); !set.has_value())
                return ll::makeStringError(set.error().message());
        }

        if (auto set = row.set(BehaviorEventCol::order, event.order); !set.has_value())
            return ll::makeStringError(set.error().message());

        if (event.actor != 0) {
            if (auto set = row.set(BehaviorEventCol::actor, event.actor); !set.has_value())
                return ll::makeStringError(set.error().message());
        }

        if (auto set = row.set(BehaviorEventCol::dimension, event.dimension); !set.has_value())
            return ll::makeStringError(set.error().message());
        if (auto set = row.set(BehaviorEventCol::posX, event.posX); !set.has_value())
            return ll::makeStringError(set.error().message());
        if (auto set = row.set(BehaviorEventCol::posY, event.posY); !set.has_value())
            return ll::makeStringError(set.error().message());
        if (auto set = row.set(BehaviorEventCol::posZ, event.posZ); !set.has_value())
            return ll::makeStringError(set.error().message());

        // Restore payloads are stored as binary NBT in dedicated Blob columns.
        bool hasBlock = false;
        bool hasEntity = false;

        for (auto const& [key, value] : event.binaryFields) {
            if (key == kBlockField && !hasBlock) {
                if (auto set = row.set(BehaviorEventCol::block, value); !set.has_value())
                    return ll::makeStringError(set.error().message());
                hasBlock = true;
            } else if (key == kEntityField && !hasEntity) {
                if (auto set = row.set(BehaviorEventCol::entity, value); !set.has_value())
                    return ll::makeStringError(set.error().message());
                hasEntity = true;
            }
        }

        PayloadWriter writer;
        for (auto const& [key, value] : event.fields) {
            // Legacy text payloads still convert to the same binary column when possible.
            if (key == kBlockField && !hasBlock) {
                auto bytes = binaryNbtOf(value);
                if (bytes.has_value()) {
                    if (auto set = row.set(BehaviorEventCol::block, *bytes); !set.has_value())
                        return ll::makeStringError(set.error().message());
                    hasBlock = true;
                    continue;
                }
            } else if (key == kEntityField && !hasEntity) {
                auto bytes = binaryNbtOf(value);
                if (bytes.has_value()) {
                    if (auto set = row.set(BehaviorEventCol::entity, *bytes); !set.has_value())
                        return ll::makeStringError(set.error().message());
                    hasEntity = true;
                    continue;
                }
            }

            auto field = this->intern(key);
            if (!field.has_value())
                return ll::makeStringError(field.error().message());

            writer.write(*field, std::string_view(value));
        }

        auto data = writer.data();
        if (!data.empty()) {
            if (auto set = row.set(BehaviorEventCol::data, data); !set.has_value())
                return ll::makeStringError(set.error().message());
        }

        return row;
    }

    ll::Expected<BehaviorEventLog::Decoded> BehaviorEventLog::decode(Table::Row const& row) {
        Decoded decoded;
        decoded.row.reserve(10);

        if (auto nameId = intCell(row, BehaviorEventCol::name); nameId != 0) {
            if (auto name = this->unintern(static_cast<std::int32_t>(nameId)); name.has_value())
                decoded.row.emplace("event_name", *name);
        }

        if (hasCell(row, BehaviorEventCol::type)) {
            if (auto typeId = intCell(row, BehaviorEventCol::type); typeId != 0) {
                if (auto type = this->unintern(static_cast<std::int32_t>(typeId)); type.has_value())
                    decoded.row.emplace("event_type", *type);
            }
        }

        decoded.order = intCell(row, BehaviorEventCol::order);
        decoded.timestamp = intCell(row, BehaviorEventCol::timestamp);

        decoded.row.emplace("position_x", std::to_string(intCell(row, BehaviorEventCol::posX)));
        decoded.row.emplace("position_y", std::to_string(intCell(row, BehaviorEventCol::posY)));
        decoded.row.emplace("position_z", std::to_string(intCell(row, BehaviorEventCol::posZ)));
        decoded.row.emplace(
            "position_dimension", std::to_string(intCell(row, BehaviorEventCol::dimension))
        );

        auto const& dataCell = row.cells[slotOf(BehaviorEventCol::data)];
        if (dataCell.type != PayloadType::Null && !dataCell.textValue.empty()) {
            PayloadReader reader(std::string_view(dataCell.textValue));
            reader.forEach([&](PayloadField const& field) -> void {
                if (field.type != PayloadType::Text)
                    return;

                auto key = this->unintern(field.key);
                if (!key.has_value())
                    return;

                decoded.row.insert_or_assign(*key, std::string(field.textValue));
            });
        }

        auto decodeColumn = [&](BehaviorEventCol column, std::string_view fieldName) {
            auto const& cell = row.cells[slotOf(column)];
            if (cell.type == PayloadType::Null || cell.textValue.empty())
                return;

            auto snbt = snbtOfBinary(cell.textValue);
            if (snbt.has_value())
                decoded.row.insert_or_assign(std::string(fieldName), std::move(*snbt));
        };

        decodeColumn(BehaviorEventCol::block, kBlockField);
        decodeColumn(BehaviorEventCol::entity, kEntityField);

        return decoded;
    }

    ll::Expected<std::vector<BehaviorEventLog::Record>> BehaviorEventLog::readRecords(
        std::span<const BlockId> ids) {
        auto records = this->mTable->readByIds(ids);
        if (!records.has_value())
            return ll::makeStringError(records.error().message());

        std::vector<Record> out;
        out.reserve(records->size());

        std::optional<PropKey> legacyBlockKey;
        std::optional<PropKey> legacyEntityKey;
        bool legacyKeysResolved = false;

        auto resolveLegacyKeys = [&]() {
            if (legacyKeysResolved)
                return;
            legacyKeysResolved = true;

            if (auto key = this->intern(kBlockField); key.has_value())
                legacyBlockKey = static_cast<PropKey>(*key);
            if (auto key = this->intern(kEntityField); key.has_value())
                legacyEntityKey = static_cast<PropKey>(*key);
        };

        auto copyBlob = [](std::string const& text) -> std::vector<std::byte> {
            std::vector<std::byte> bytes(text.size());
            if (!text.empty())
                std::memcpy(bytes.data(), text.data(), text.size());
            return bytes;
        };

        for (auto const& entry : *records) {
            Record record;
            record.id = entry.id;
            record.order = intCell(entry.row, BehaviorEventCol::order);
            record.timestamp = intCell(entry.row, BehaviorEventCol::timestamp);
            record.posX = static_cast<int>(intCell(entry.row, BehaviorEventCol::posX));
            record.posY = static_cast<int>(intCell(entry.row, BehaviorEventCol::posY));
            record.posZ = static_cast<int>(intCell(entry.row, BehaviorEventCol::posZ));
            record.dimension = static_cast<int>(intCell(entry.row, BehaviorEventCol::dimension));

            auto const& blockCell = entry.row.cells[slotOf(BehaviorEventCol::block)];
            if (blockCell.type != PayloadType::Null && !blockCell.textValue.empty())
                record.blockNbt = copyBlob(blockCell.textValue);

            auto const& entityCell = entry.row.cells[slotOf(BehaviorEventCol::entity)];
            if (entityCell.type != PayloadType::Null && !entityCell.textValue.empty())
                record.entityNbt = copyBlob(entityCell.textValue);

            // Older rows kept both restore payloads as text in the data payload.
            if (!record.blockNbt.has_value() && !record.entityNbt.has_value()) {
                auto const& dataCell = entry.row.cells[slotOf(BehaviorEventCol::data)];
                if (dataCell.type != PayloadType::Null && !dataCell.textValue.empty()) {
                    resolveLegacyKeys();

                    PayloadReader reader(std::string_view(dataCell.textValue));
                    reader.forEachView([&](PayloadField const& field) {
                        if (field.type != PayloadType::Text)
                            return;
                        if (!record.blockNbt.has_value() && legacyBlockKey && field.key == *legacyBlockKey) {
                            record.blockSnbt = std::string(field.textValue);
                            return;
                        }
                        if (!record.entityNbt.has_value() && legacyEntityKey && field.key == *legacyEntityKey)
                            record.entitySnbt = std::string(field.textValue);
                    });
                }
            }

            out.emplace_back(std::move(record));
        }

        std::ranges::sort(out, [](Record const& left, Record const& right) {
            return std::tuple{
                BehaviorEventRollback::orderingKey(left.order, left.timestamp), left.timestamp, left.id
            } < std::tuple{
                BehaviorEventRollback::orderingKey(right.order, right.timestamp), right.timestamp, right.id
            };
        });

        return out;
    }

    ll::Expected<BlockId> BehaviorEventLog::append(PreparedEvent const& event) {
        auto row = this->encode(event);
        if (!row.has_value())
            return ll::makeStringError(row.error().message());

        return this->mTable->append(*row);
    }

    ll::Expected<std::vector<BlockId>> BehaviorEventLog::appendMany(std::span<const PreparedEvent> events) {
        std::vector<Table::Row> rows;
        rows.reserve(events.size());

        for (auto const& event : events) {
            auto row = this->encode(event);
            if (!row.has_value())
                return ll::makeStringError(row.error().message());

            rows.emplace_back(std::move(*row));
        }

        return this->mTable->appendMany(std::span<const Table::Row>(rows));
    }

    ll::Expected<BehaviorEventLog::Row> BehaviorEventLog::read(BlockId id) {
        BlockId ids[] = { id };
        auto records = this->mTable->readByIds(ids);
        if (!records.has_value())
            return ll::makeStringError(records.error().message());

        if (records->empty())
            return Row{};

        auto decoded = this->decode(records->front().row);
        if (!decoded.has_value())
            return ll::makeStringError(decoded.error().message());

        return std::move(decoded->row);
    }

    ll::Expected<BehaviorEventLog::Rows> BehaviorEventLog::read(std::span<const BlockId> ids) {
        Rows rows;
        rows.reserve(ids.size());

        auto records = this->mTable->readByIds(ids);
        if (!records.has_value())
            return ll::makeStringError(records.error().message());

        for (auto const& record : *records) {
            auto decoded = this->decode(record.row);
            if (!decoded.has_value())
                return ll::makeStringError(decoded.error().message());

            rows.emplace(std::to_string(record.id), std::move(decoded->row));
        }

        return rows;
    }

    ll::Expected<std::vector<BehaviorEventLog::OrderedRow>> BehaviorEventLog::readOrdered(std::span<const BlockId> ids) {
        auto records = this->mTable->readByIds(ids);
        if (!records.has_value())
            return ll::makeStringError(records.error().message());

        std::vector<OrderedRow> rows;
        rows.reserve(records->size());

        for (auto const& record : *records) {
            auto decoded = this->decode(record.row);
            if (!decoded.has_value())
                return ll::makeStringError(decoded.error().message());

            rows.emplace_back(OrderedRow{
                record.id, std::move(decoded->row), decoded->order, decoded->timestamp
            });
        }

        std::ranges::sort(rows, [](OrderedRow const& left, OrderedRow const& right) {
            return std::tuple{
                BehaviorEventRollback::orderingKey(left.order, left.timestamp), left.timestamp, left.id
            } < std::tuple{
                BehaviorEventRollback::orderingKey(right.order, right.timestamp), right.timestamp, right.id
            };
        });

        return rows;
    }

    ll::Expected<std::vector<BlockId>> BehaviorEventLog::all(size_t limit) {
        return this->mTable->findIds(data::FindMode::And, {}, limit);
    }

    ll::Expected<size_t> BehaviorEventLog::count() {
        return this->mTable->count();
    }

    ll::Expected<std::vector<BlockId>> BehaviorEventLog::byTimeRange(std::int64_t from, std::int64_t to, size_t limit) {
        return this->mTable->rangeIds(Table::Key{BehaviorEventCol::timestamp}, from, to, limit);
    }

    ll::Expected<std::vector<BlockId>> BehaviorEventLog::byName(std::string_view name, size_t limit) {
        auto kind = this->intern(name);
        if (!kind.has_value())
            return ll::makeStringError(kind.error().message());

        std::vector<std::pair<Table::Key, std::string>> conditions;
        conditions.emplace_back(
            Table::Key{BehaviorEventCol::name}, std::to_string(static_cast<std::int64_t>(*kind))
        );

        return this->mTable->findIds(data::FindMode::And, conditions, limit);
    }

    ll::Expected<std::vector<BlockId>> BehaviorEventLog::byType(std::string_view type, size_t limit) {
        auto value = this->intern(type);
        if (!value.has_value())
            return ll::makeStringError(value.error().message());

        std::vector<std::pair<Table::Key, std::string>> conditions;
        conditions.emplace_back(
            Table::Key{BehaviorEventCol::type}, std::to_string(static_cast<std::int64_t>(*value))
        );

        return this->mTable->findIds(data::FindMode::And, conditions, limit);
    }

    ll::Expected<std::vector<BlockId>> BehaviorEventLog::byActor(std::int64_t actor, size_t limit) {
        std::vector<std::pair<Table::Key, std::string>> conditions;
        conditions.emplace_back(
            Table::Key{BehaviorEventCol::actor}, std::to_string(actor)
        );

        return this->mTable->findIds(data::FindMode::And, conditions, limit);
    }

    ll::Expected<std::vector<BlockId>> BehaviorEventLog::byDimension(std::int64_t dimension, size_t limit) {
        std::vector<std::pair<Table::Key, std::string>> conditions;
        conditions.emplace_back(
            Table::Key{BehaviorEventCol::dimension}, std::to_string(dimension)
        );

        return this->mTable->findIds(data::FindMode::And, conditions, limit);
    }

    ll::Expected<std::vector<BlockId>> BehaviorEventLog::byPosition(
        std::int64_t x, std::int64_t y, std::int64_t z, size_t limit) {
        std::vector<std::pair<Table::Key, std::string>> conditions;
        conditions.emplace_back(Table::Key{BehaviorEventCol::posX}, std::to_string(x));
        conditions.emplace_back(Table::Key{BehaviorEventCol::posY}, std::to_string(y));
        conditions.emplace_back(Table::Key{BehaviorEventCol::posZ}, std::to_string(z));

        return this->mTable->findIds(data::FindMode::And, conditions, limit);
    }

    ll::Expected<void> BehaviorEventLog::erase(std::span<const BlockId> ids) {
        if (ids.empty())
            return {};

        return this->mTable->controlRows(ids, BlockLifecycle::Deleted);
    }

    ll::Expected<size_t> BehaviorEventLog::archiveBefore(std::int64_t timestamp) {
        auto ids = this->mTable->rangeIds(
            Table::Key{BehaviorEventCol::timestamp},
            std::numeric_limits<std::int64_t>::min(), timestamp, 0
        );
        if (!ids.has_value())
            return ll::makeStringError(ids.error().message());

        if (ids->empty())
            return size_t{0};

        auto archived = this->mTable->controlRows(*ids, BlockLifecycle::Archived);
        if (!archived.has_value())
            return ll::makeStringError(archived.error().message());

        return ids->size();
    }
}
