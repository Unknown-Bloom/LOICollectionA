#include <algorithm>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <sodium.h>

#include <ll/api/Expected.h>
#include <ll/api/io/Logger.h>

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/data/sqlite/block/BlockRepository.h"
#include "LOICollectionA/include/server/Plugins/types/PlayerDeliverySchema.h"

#include "LOICollectionA/include/server/Plugins/PlayerDelivery.h"

namespace LOICollection::server::Plugins {
    using LOICollection::data::FindMode;

    namespace PlayerDeliveryDetail {
        std::string fieldOf(const std::unordered_map<std::string, std::string>& row, const char* key) {
            auto it = row.find(key);
            return it == row.end() ? std::string{} : it->second;
        }

        long long longOf(const std::unordered_map<std::string, std::string>& row, const char* key) {
            return SystemUtils::toLongLong(fieldOf(row, key), 0);
        }

        std::string generateId() {
            static const bool ready = sodium_init() >= 0;
            static_cast<void>(ready);

            unsigned char bytes[8];
            randombytes_buf(bytes, sizeof(bytes));

            static const char* digits = "0123456789abcdef";
            std::string id;
            id.reserve(16);
            for (unsigned char byte : bytes) {
                id.push_back(digits[(byte >> 4) & 0x0F]);
                id.push_back(digits[byte & 0x0F]);
            }
            return id;
        }

        PlayerDelivery toDelivery(const std::string& key, const std::unordered_map<std::string, std::string>& row) {
            PlayerDelivery record;
            record.id = key;
            record.uuid = fieldOf(row, "uuid");
            record.name = fieldOf(row, "name");
            record.type = fieldOf(row, "type");
            record.data = fieldOf(row, "data");
            record.source = fieldOf(row, "source");
            record.createdAt = longOf(row, "created_at");
            record.claimedBy = longOf(row, "claimed_by");
            record.claimedAt = longOf(row, "claimed_at");
            return record;
        }

        bool claimable(const PlayerDelivery& record, long long now, long long claimTimeoutSeconds) {
            if (record.claimedBy == 0 || record.claimedAt <= 0)
                return true;
            return claimTimeoutSeconds > 0 && now - record.claimedAt >= claimTimeoutSeconds;
        }

        template <class Batch>
        ll::Expected<void> commit(Batch& batch) {
            return batch.commit().transform([](bool) -> void {});
        }
    }

    struct PlayerDeliveryStore::Impl {
        std::shared_ptr<BlockRepository> db;
        std::shared_ptr<ll::io::Logger> logger;
        std::mutex mutex;
        std::optional<PlayerDeliveryTable> table;

        Impl(std::shared_ptr<BlockRepository> db_, std::shared_ptr<ll::io::Logger> logger_)
            : db(std::move(db_)), logger(std::move(logger_)) {}
    };

    PlayerDeliveryStore::PlayerDeliveryStore(std::shared_ptr<BlockRepository> db, std::shared_ptr<ll::io::Logger> logger)
        : mImpl(std::make_unique<Impl>(std::move(db), std::move(logger))) {}

    PlayerDeliveryStore::~PlayerDeliveryStore() = default;

    bool PlayerDeliveryStore::isValid() const {
        return this->mImpl->db != nullptr && this->mImpl->table.has_value();
    }

    ll::Expected<void> PlayerDeliveryStore::createTables() {
        if (!this->mImpl->db)
            return ll::makeStringError("market database is not available");

        return PlayerDeliveryTable::open(*this->mImpl->db, "PlayerDelivery")
            .transform([this](PlayerDeliveryTable table) -> void {
                this->mImpl->table.emplace(std::move(table));
            });
    }

    ll::Expected<std::string> PlayerDeliveryStore::enqueue(PlayerDelivery delivery) {
        if (!this->isValid())
            return ll::makeStringError("player delivery store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        if (delivery.id.empty())
            delivery.id = PlayerDeliveryDetail::generateId();

        auto tx = this->mImpl->table->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        auto& batch = tx.value();
        auto written = batch.set(delivery.id, PlayerDeliveryCol::id, delivery.id)
            .and_then([&batch, &delivery]() -> ll::Expected<void> { return batch.set(delivery.id, PlayerDeliveryCol::uuid, delivery.uuid); })
            .and_then([&batch, &delivery]() -> ll::Expected<void> { return batch.set(delivery.id, PlayerDeliveryCol::name, delivery.name); })
            .and_then([&batch, &delivery]() -> ll::Expected<void> { return batch.set(delivery.id, PlayerDeliveryCol::type, delivery.type); })
            .and_then([&batch, &delivery]() -> ll::Expected<void> { return batch.set(delivery.id, PlayerDeliveryCol::data, delivery.data); })
            .and_then([&batch, &delivery]() -> ll::Expected<void> { return batch.set(delivery.id, PlayerDeliveryCol::source, delivery.source); })
            .and_then([&batch, &delivery]() -> ll::Expected<void> { return batch.set(delivery.id, PlayerDeliveryCol::created_at, delivery.createdAt); })
            .and_then([&batch, &delivery]() -> ll::Expected<void> { return batch.set(delivery.id, PlayerDeliveryCol::claimed_by, delivery.claimedBy); })
            .and_then([&batch, &delivery]() -> ll::Expected<void> { return batch.set(delivery.id, PlayerDeliveryCol::claimed_at, delivery.claimedAt); })
            .and_then([&batch]() -> ll::Expected<void> { return PlayerDeliveryDetail::commit(batch); });
        if (!written.has_value())
            return ll::Unexpected(written.error());

        return delivery.id;
    }

    ll::Expected<std::vector<PlayerDelivery>> PlayerDeliveryStore::list(const std::string& uuid, long long now, long long claimTimeoutSeconds) {
        if (!this->isValid())
            return ll::makeStringError("player delivery store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto rows = this->mImpl->table->getRows(FindMode::And, {
            { PlayerDeliveryCol::uuid, uuid }
        });
        if (!rows.has_value())
            return ll::Unexpected(rows.error());

        std::vector<PlayerDelivery> result;
        result.reserve(rows->size());
        for (const auto& [key, row] : rows.value()) {
            PlayerDelivery record = PlayerDeliveryDetail::toDelivery(key, row);
            if (!PlayerDeliveryDetail::claimable(record, now, claimTimeoutSeconds))
                continue;
            result.push_back(std::move(record));
        }

        std::sort(result.begin(), result.end(), [](const PlayerDelivery& left, const PlayerDelivery& right) {
            if (left.createdAt != right.createdAt)
                return left.createdAt < right.createdAt;
            return left.id < right.id;
        });

        return result;
    }

    ll::Expected<bool> PlayerDeliveryStore::claim(const std::string& id, long long nodeId, long long now, long long claimTimeoutSeconds) {
        if (!this->isValid())
            return ll::makeStringError("player delivery store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto row = this->mImpl->table->getRow(id);
        if (!row.has_value())
            return ll::Unexpected(row.error());
        if (row->empty())
            return false;

        PlayerDelivery record = PlayerDeliveryDetail::toDelivery(id, row.value());
        if (!PlayerDeliveryDetail::claimable(record, now, claimTimeoutSeconds))
            return false;

        auto tx = this->mImpl->table->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        auto& batch = tx.value();
        auto written = batch.set(id, PlayerDeliveryCol::claimed_by, nodeId)
            .and_then([&batch, &id, now]() -> ll::Expected<void> { return batch.set(id, PlayerDeliveryCol::claimed_at, now); })
            .and_then([&batch]() -> ll::Expected<void> { return PlayerDeliveryDetail::commit(batch); });
        if (!written.has_value())
            return ll::Unexpected(written.error());

        return true;
    }

    ll::Expected<void> PlayerDeliveryStore::remove(const std::string& id) {
        if (!this->isValid())
            return ll::makeStringError("player delivery store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        return this->mImpl->table->del(id);
    }
}
