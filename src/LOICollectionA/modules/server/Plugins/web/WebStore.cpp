#include <algorithm>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>
#include <ll/api/io/Logger.h>

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/data/sqlite/block/BlockRepository.h"
#include "LOICollectionA/include/server/Plugins/types/web/WebSchema.h"

#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

namespace LOICollection::server::Plugins {
    using LOICollection::data::FindMode;

    namespace WebStoreDetail {
        std::string fieldOf(const std::unordered_map<std::string, std::string>& row, const char* key) {
            auto it = row.find(key);
            return it == row.end() ? std::string{} : it->second;
        }

        long long longOf(const std::unordered_map<std::string, std::string>& row, const char* key) {
            return SystemUtils::toLongLong(fieldOf(row, key), 0);
        }

        WebBindCode toBindCode(const std::string& key, const std::unordered_map<std::string, std::string>& row) {
            WebBindCode record;
            record.codeHash = key;
            record.uuid = fieldOf(row, "uuid");
            record.name = fieldOf(row, "name");
            record.expireAt = longOf(row, "expire_at");
            record.createdAt = longOf(row, "created_at");
            return record;
        }

        WebSession toSession(const std::string& key, const std::unordered_map<std::string, std::string>& row) {
            WebSession record;
            record.tokenHash = key;
            record.uuid = fieldOf(row, "uuid");
            record.name = fieldOf(row, "name");
            record.createdAt = longOf(row, "created_at");
            record.expireAt = longOf(row, "expire_at");
            record.lastSeenAt = longOf(row, "last_seen_at");
            return record;
        }

        WebDelivery toDelivery(const std::string& key, const std::unordered_map<std::string, std::string>& row) {
            WebDelivery record;
            record.id = key;
            record.uuid = fieldOf(row, "uuid");
            record.name = fieldOf(row, "name");
            record.itemData = fieldOf(row, "item_data");
            record.source = fieldOf(row, "source");
            record.createdAt = longOf(row, "created_at");
            record.nodeId = longOf(row, "node_id");
            return record;
        }

        bool containsLine(std::string_view text, std::string_view needle) {
            if (text.empty() || needle.empty())
                return false;

            std::size_t start = 0;
            while (start <= text.size()) {
                std::size_t end = text.find('\n', start);
                if (end == std::string_view::npos)
                    end = text.size();
                if (text.substr(start, end - start) == needle)
                    return true;
                if (end == text.size())
                    break;
                start = end + 1;
            }
            return false;
        }

        template <class Batch>
        ll::Expected<void> commit(Batch& batch) {
            return batch.commit().transform([](bool) -> void {});
        }
    }

    struct WebStore::Impl {
        std::shared_ptr<BlockRepository> db;
        std::shared_ptr<ll::io::Logger> logger;
        std::mutex mutex;

        std::optional<WebBindTable> bind;
        std::optional<WebSessionTable> session;
        std::optional<WebIdempotencyTable> idempotency;
        std::optional<WebDeliveryTable> delivery;
        std::optional<WebNodePresenceTable> presence;

        Impl(std::shared_ptr<BlockRepository> db_, std::shared_ptr<ll::io::Logger> logger_)
            : db(std::move(db_)), logger(std::move(logger_)) {}
    };

    WebStore::WebStore(std::shared_ptr<BlockRepository> db, std::shared_ptr<ll::io::Logger> logger)
        : mImpl(std::make_unique<Impl>(std::move(db), std::move(logger))) {}

    WebStore::~WebStore() = default;

    bool WebStore::isValid() const {
        return this->mImpl->db != nullptr
            && this->mImpl->bind.has_value()
            && this->mImpl->session.has_value()
            && this->mImpl->idempotency.has_value()
            && this->mImpl->delivery.has_value()
            && this->mImpl->presence.has_value();
    }

    ll::Expected<void> WebStore::createTables() {
        if (!this->mImpl->db)
            return ll::makeStringError("web database is not available");

        return WebBindTable::open(*this->mImpl->db, "WebBind")
            .and_then([this](WebBindTable table) -> ll::Expected<WebSessionTable> {
                this->mImpl->bind.emplace(std::move(table));
                return WebSessionTable::open(*this->mImpl->db, "WebSession");
            })
            .and_then([this](WebSessionTable table) -> ll::Expected<WebIdempotencyTable> {
                this->mImpl->session.emplace(std::move(table));
                return WebIdempotencyTable::open(*this->mImpl->db, "WebIdempotency");
            })
            .and_then([this](WebIdempotencyTable table) -> ll::Expected<WebDeliveryTable> {
                this->mImpl->idempotency.emplace(std::move(table));
                return WebDeliveryTable::open(*this->mImpl->db, "WebDelivery");
            })
            .and_then([this](WebDeliveryTable table) -> ll::Expected<WebNodePresenceTable> {
                this->mImpl->delivery.emplace(std::move(table));
                return WebNodePresenceTable::open(*this->mImpl->db, "WebNodePresence");
            })
            .transform([this](WebNodePresenceTable table) -> void {
                this->mImpl->presence.emplace(std::move(table));
            });
    }

    ll::Expected<void> WebStore::createBindCode(const std::string& codeHash, const std::string& uuid, const std::string& name, long long expireAt, long long now) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto existing = this->mImpl->bind->find(FindMode::And, {
            { WebBindCol::uuid, uuid }
        });
        if (!existing.has_value())
            return ll::Unexpected(existing.error());

        auto tx = this->mImpl->bind->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        auto& batch = tx.value();
        for (const auto& key : existing.value()) {
            if (key == codeHash)
                continue;
            auto removed = batch.del(key);
            if (!removed.has_value())
                return ll::Unexpected(removed.error());
        }

        return batch.set(codeHash, WebBindCol::code_hash, codeHash)
            .and_then([&batch, &codeHash, &uuid]() -> ll::Expected<void> { return batch.set(codeHash, WebBindCol::uuid, uuid); })
            .and_then([&batch, &codeHash, &name]() -> ll::Expected<void> { return batch.set(codeHash, WebBindCol::name, name); })
            .and_then([&batch, &codeHash, expireAt]() -> ll::Expected<void> { return batch.set(codeHash, WebBindCol::expire_at, expireAt); })
            .and_then([&batch, &codeHash]() -> ll::Expected<void> { return batch.set(codeHash, WebBindCol::attempts, 0LL); })
            .and_then([&batch, &codeHash, now]() -> ll::Expected<void> { return batch.set(codeHash, WebBindCol::created_at, now); })
            .and_then([&batch]() -> ll::Expected<void> { return WebStoreDetail::commit(batch); });
    }

    ll::Expected<std::optional<WebBindCode>> WebStore::getBindCode(const std::string& codeHash) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto row = this->mImpl->bind->getRow(codeHash);
        if (!row.has_value())
            return ll::Unexpected(row.error());
        if (row->empty())
            return std::optional<WebBindCode>{};

        return std::optional<WebBindCode>{ WebStoreDetail::toBindCode(codeHash, row.value()) };
    }

    ll::Expected<void> WebStore::deleteBindCode(const std::string& codeHash) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        return this->mImpl->bind->del(codeHash);
    }

    ll::Expected<std::vector<std::string>> WebStore::createSession(const WebSession& record, int maxSessions) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto rows = this->mImpl->session->getRows(FindMode::And, {
            { WebSessionCol::uuid, record.uuid }
        });
        if (!rows.has_value())
            return ll::Unexpected(rows.error());

        std::vector<std::pair<long long, std::string>> existing;
        existing.reserve(rows->size());
        bool replacing = false;
        for (const auto& [key, row] : rows.value()) {
            if (key == record.tokenHash)
                replacing = true;
            existing.emplace_back(WebStoreDetail::longOf(row, "created_at"), key);
        }

        std::sort(existing.begin(), existing.end(), [](const auto& left, const auto& right) {
            if (left.first != right.first)
                return left.first < right.first;
            return left.second < right.second;
        });

        int limit = maxSessions > 0 ? maxSessions : 1;
        int remaining = std::max(0, static_cast<int>(existing.size()) + (replacing ? 0 : 1) - limit);

        auto tx = this->mImpl->session->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        auto& batch = tx.value();
        std::vector<std::string> evicted;
        for (const auto& entry : existing) {
            if (remaining <= 0)
                break;
            const auto& key = entry.second;
            if (key == record.tokenHash)
                continue;
            auto removed = batch.del(key);
            if (!removed.has_value())
                return ll::Unexpected(removed.error());
            evicted.push_back(key);
            --remaining;
        }

        auto written = batch.set(record.tokenHash, WebSessionCol::token_hash, record.tokenHash)
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.tokenHash, WebSessionCol::uuid, record.uuid); })
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.tokenHash, WebSessionCol::name, record.name); })
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.tokenHash, WebSessionCol::created_at, record.createdAt); })
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.tokenHash, WebSessionCol::expire_at, record.expireAt); })
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.tokenHash, WebSessionCol::last_seen_at, record.lastSeenAt); })
            .and_then([&batch]() -> ll::Expected<void> { return WebStoreDetail::commit(batch); });
        if (!written.has_value())
            return ll::Unexpected(written.error());

        return evicted;
    }

    ll::Expected<std::optional<WebSession>> WebStore::getSession(const std::string& tokenHash) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto row = this->mImpl->session->getRow(tokenHash);
        if (!row.has_value())
            return ll::Unexpected(row.error());
        if (row->empty())
            return std::optional<WebSession>{};

        return std::optional<WebSession>{ WebStoreDetail::toSession(tokenHash, row.value()) };
    }

    ll::Expected<void> WebStore::touchSession(const std::string& tokenHash, long long lastSeenAt) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        return this->mImpl->session->set(tokenHash, WebSessionCol::last_seen_at, lastSeenAt);
    }

    ll::Expected<void> WebStore::deleteSession(const std::string& tokenHash) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        return this->mImpl->session->del(tokenHash);
    }

    ll::Expected<std::vector<std::string>> WebStore::purgeExpired(long long now) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto deleteRange = [now](auto& table, auto column) -> ll::Expected<std::vector<std::string>> {
            auto keys = table->range(column, 1LL, now);
            if (!keys.has_value())
                return ll::Unexpected(keys.error());
            if (keys->empty())
                return std::vector<std::string>{};

            auto tx = table->tx();
            if (!tx.has_value())
                return ll::Unexpected(tx.error());

            auto& batch = tx.value();
            for (const auto& key : keys.value()) {
                auto removed = batch.del(key);
                if (!removed.has_value())
                    return ll::Unexpected(removed.error());
            }

            auto committed = batch.commit();
            if (!committed.has_value())
                return ll::Unexpected(committed.error());

            return keys.value();
        };

        auto expiredBinds = deleteRange(this->mImpl->bind, WebBindCol::expire_at);
        if (!expiredBinds.has_value())
            return ll::Unexpected(expiredBinds.error());

        auto expiredSessions = deleteRange(this->mImpl->session, WebSessionCol::expire_at);
        if (!expiredSessions.has_value())
            return ll::Unexpected(expiredSessions.error());

        auto expiredIdempotency = deleteRange(this->mImpl->idempotency, WebIdempotencyCol::expire_at);
        if (!expiredIdempotency.has_value())
            return ll::Unexpected(expiredIdempotency.error());

        return std::move(expiredSessions.value());
    }

    ll::Expected<WebIdempotencyResult> WebStore::beginIdempotency(const std::string& key, const std::string& uuid, const std::string& action, long long now, long long expireAt) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto row = this->mImpl->idempotency->getRow(key);
        if (!row.has_value())
            return ll::Unexpected(row.error());

        if (!row->empty()) {
            long long existingExpireAt = WebStoreDetail::longOf(row.value(), "expire_at");
            if (existingExpireAt > now) {
                if (WebStoreDetail::fieldOf(row.value(), "state") == "completed")
                    return WebIdempotencyResult{ WebIdempotencyState::Completed, WebStoreDetail::fieldOf(row.value(), "response") };
                return WebIdempotencyResult{ WebIdempotencyState::Pending, {} };
            }
        }

        auto tx = this->mImpl->idempotency->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        auto& batch = tx.value();
        auto written = batch.set(key, WebIdempotencyCol::key, key)
            .and_then([&batch, &key, &uuid]() -> ll::Expected<void> { return batch.set(key, WebIdempotencyCol::uuid, uuid); })
            .and_then([&batch, &key, &action]() -> ll::Expected<void> { return batch.set(key, WebIdempotencyCol::action, action); })
            .and_then([&batch, &key]() -> ll::Expected<void> { return batch.set(key, WebIdempotencyCol::state, std::string("pending")); })
            .and_then([&batch, &key]() -> ll::Expected<void> { return batch.set(key, WebIdempotencyCol::response, std::string{}); })
            .and_then([&batch, &key, now]() -> ll::Expected<void> { return batch.set(key, WebIdempotencyCol::created_at, now); })
            .and_then([&batch, &key, expireAt]() -> ll::Expected<void> { return batch.set(key, WebIdempotencyCol::expire_at, expireAt); })
            .and_then([&batch]() -> ll::Expected<void> { return WebStoreDetail::commit(batch); });
        if (!written.has_value())
            return ll::Unexpected(written.error());

        return WebIdempotencyResult{ WebIdempotencyState::Acquired, {} };
    }

    ll::Expected<void> WebStore::completeIdempotency(const std::string& key, const std::string& response) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto tx = this->mImpl->idempotency->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        auto& batch = tx.value();
        return batch.set(key, WebIdempotencyCol::state, std::string("completed"))
            .and_then([&batch, &key, &response]() -> ll::Expected<void> { return batch.set(key, WebIdempotencyCol::response, response); })
            .and_then([&batch]() -> ll::Expected<void> { return WebStoreDetail::commit(batch); });
    }

    ll::Expected<void> WebStore::failIdempotency(const std::string& key) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        return this->mImpl->idempotency->del(key);
    }

    ll::Expected<void> WebStore::enqueueDelivery(const WebDelivery& record) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto tx = this->mImpl->delivery->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        auto& batch = tx.value();
        return batch.set(record.id, WebDeliveryCol::id, record.id)
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.id, WebDeliveryCol::uuid, record.uuid); })
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.id, WebDeliveryCol::name, record.name); })
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.id, WebDeliveryCol::item_data, record.itemData); })
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.id, WebDeliveryCol::source, record.source); })
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.id, WebDeliveryCol::created_at, record.createdAt); })
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.id, WebDeliveryCol::node_id, record.nodeId); })
            .and_then([&batch]() -> ll::Expected<void> { return WebStoreDetail::commit(batch); });
    }

    ll::Expected<std::vector<WebDelivery>> WebStore::listDeliveries(const std::string& uuid, long long nodeId) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto rows = this->mImpl->delivery->getRows(FindMode::And, {
            { WebDeliveryCol::uuid, uuid }
        });
        if (!rows.has_value())
            return ll::Unexpected(rows.error());

        std::vector<WebDelivery> result;
        result.reserve(rows->size());
        for (const auto& [key, row] : rows.value()) {
            WebDelivery record = WebStoreDetail::toDelivery(key, row);
            if (nodeId > 0 && record.nodeId != 0 && record.nodeId != nodeId)
                continue;
            result.push_back(std::move(record));
        }

        std::sort(result.begin(), result.end(), [](const WebDelivery& left, const WebDelivery& right) {
            if (left.createdAt != right.createdAt)
                return left.createdAt < right.createdAt;
            return left.id < right.id;
        });

        return result;
    }

    ll::Expected<void> WebStore::deleteDelivery(const std::string& id) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        return this->mImpl->delivery->del(id);
    }

    ll::Expected<void> WebStore::updateNodePresence(long long nodeId, int online, const std::vector<std::string>& playerUuids, long long now) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        std::string players;
        players.reserve(playerUuids.size() * 37);
        for (const auto& uuid : playerUuids) {
            if (uuid.empty())
                continue;
            if (!players.empty())
                players.push_back('\n');
            players += uuid;
        }

        std::string key = std::to_string(nodeId);
        auto tx = this->mImpl->presence->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        auto& batch = tx.value();
        return batch.set(key, WebNodePresenceCol::node_id, nodeId)
            .and_then([&batch, &key, online]() -> ll::Expected<void> { return batch.set(key, WebNodePresenceCol::online, static_cast<long long>(online)); })
            .and_then([&batch, &key, &players]() -> ll::Expected<void> { return batch.set(key, WebNodePresenceCol::players, players); })
            .and_then([&batch, &key, now]() -> ll::Expected<void> { return batch.set(key, WebNodePresenceCol::updated_at, now); })
            .and_then([&batch]() -> ll::Expected<void> { return WebStoreDetail::commit(batch); });
    }

    ll::Expected<void> WebStore::deleteNodePresence(long long nodeId) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        return this->mImpl->presence->del(std::to_string(nodeId));
    }

    ll::Expected<long long> WebStore::findOnlineNode(const std::string& uuid, long long minUpdatedAt) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto rows = this->mImpl->presence->getRows();
        if (!rows.has_value())
            return ll::Unexpected(rows.error());

        long long bestNode = 0;
        long long bestUpdated = -1;
        for (const auto& [key, row] : rows.value()) {
            long long updatedAt = WebStoreDetail::longOf(row, "updated_at");
            if (updatedAt < minUpdatedAt)
                continue;

            long long nodeId = WebStoreDetail::longOf(row, "node_id");
            if (nodeId <= 0)
                continue;

            if (!WebStoreDetail::containsLine(WebStoreDetail::fieldOf(row, "players"), uuid))
                continue;

            if (updatedAt > bestUpdated) {
                bestUpdated = updatedAt;
                bestNode = nodeId;
            }
        }

        return bestNode;
    }

    ll::Expected<int> WebStore::countOnlineNodes(long long minUpdatedAt) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto rows = this->mImpl->presence->getRows();
        if (!rows.has_value())
            return ll::Unexpected(rows.error());

        int count = 0;
        for (const auto& [key, row] : rows.value()) {
            if (WebStoreDetail::longOf(row, "updated_at") < minUpdatedAt)
                continue;
            if (WebStoreDetail::longOf(row, "node_id") <= 0)
                continue;
            ++count;
        }
        return count;
    }
}
