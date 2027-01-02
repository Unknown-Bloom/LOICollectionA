#include <algorithm>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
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
            record.attempts = longOf(row, "attempts");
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
            return record;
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
            && this->mImpl->delivery.has_value();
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
            .transform([this](WebDeliveryTable table) -> void {
                this->mImpl->delivery.emplace(std::move(table));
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

        for (const auto& key : existing.value()) {
            auto removed = this->mImpl->bind->del(key);
            if (!removed.has_value())
                return ll::Unexpected(removed.error());
        }

        auto tx = this->mImpl->bind->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        auto& batch = tx.value();
        return batch.set(codeHash, WebBindCol::code_hash, codeHash)
            .and_then([&batch, &codeHash, &uuid]() -> ll::Expected<void> { return batch.set(codeHash, WebBindCol::uuid, uuid); })
            .and_then([&batch, &codeHash, &name]() -> ll::Expected<void> { return batch.set(codeHash, WebBindCol::name, name); })
            .and_then([&batch, &codeHash, expireAt]() -> ll::Expected<void> { return batch.set(codeHash, WebBindCol::expire_at, expireAt); })
            .and_then([&batch, &codeHash]() -> ll::Expected<void> { return batch.set(codeHash, WebBindCol::attempts, 0LL); })
            .and_then([&batch, &codeHash, now]() -> ll::Expected<void> { return batch.set(codeHash, WebBindCol::created_at, now); })
            .and_then([&batch]() -> ll::Expected<void> { return batch.commit().transform([](bool) -> void {}); });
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

    ll::Expected<bool> WebStore::incrementBindAttempt(const std::string& codeHash, long long maxAttempts) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto row = this->mImpl->bind->getRow(codeHash);
        if (!row.has_value())
            return ll::Unexpected(row.error());
        if (row->empty())
            return false;

        long long attempts = WebStoreDetail::longOf(row.value(), "attempts") + 1;
        if (maxAttempts > 0 && attempts >= maxAttempts) {
            auto removed = this->mImpl->bind->del(codeHash);
            if (!removed.has_value())
                return ll::Unexpected(removed.error());
            return false;
        }

        auto updated = this->mImpl->bind->set(codeHash, WebBindCol::attempts, attempts);
        if (!updated.has_value())
            return ll::Unexpected(updated.error());
        return true;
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
        for (const auto& [key, row] : rows.value())
            existing.emplace_back(WebStoreDetail::longOf(row, "created_at"), key);

        std::sort(existing.begin(), existing.end(), [](const auto& left, const auto& right) {
            if (left.first != right.first)
                return left.first < right.first;
            return left.second < right.second;
        });

        int limit = maxSessions > 0 ? maxSessions : 1;
        int excess = static_cast<int>(existing.size()) + 1 - limit;

        std::vector<std::string> evicted;
        for (int i = 0; i < excess && i < static_cast<int>(existing.size()); ++i) {
            auto removed = this->mImpl->session->del(existing[static_cast<size_t>(i)].second);
            if (!removed.has_value())
                return ll::Unexpected(removed.error());
            evicted.push_back(existing[static_cast<size_t>(i)].second);
        }

        auto tx = this->mImpl->session->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        auto& batch = tx.value();
        auto written = batch.set(record.tokenHash, WebSessionCol::token_hash, record.tokenHash)
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.tokenHash, WebSessionCol::uuid, record.uuid); })
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.tokenHash, WebSessionCol::name, record.name); })
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.tokenHash, WebSessionCol::created_at, record.createdAt); })
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.tokenHash, WebSessionCol::expire_at, record.expireAt); })
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.tokenHash, WebSessionCol::last_seen_at, record.createdAt); })
            .and_then([&batch]() -> ll::Expected<void> { return batch.commit().transform([](bool) -> void {}); });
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

        std::vector<std::string> expiredSessions;

        auto binds = this->mImpl->bind->getRows();
        if (!binds.has_value())
            return ll::Unexpected(binds.error());
        for (const auto& [key, row] : binds.value()) {
            long long expireAt = WebStoreDetail::longOf(row, "expire_at");
            if (expireAt > 0 && expireAt <= now) {
                auto removed = this->mImpl->bind->del(key);
                if (!removed.has_value())
                    return ll::Unexpected(removed.error());
            }
        }

        auto sessions = this->mImpl->session->getRows();
        if (!sessions.has_value())
            return ll::Unexpected(sessions.error());
        for (const auto& [key, row] : sessions.value()) {
            long long expireAt = WebStoreDetail::longOf(row, "expire_at");
            if (expireAt > 0 && expireAt <= now) {
                auto removed = this->mImpl->session->del(key);
                if (!removed.has_value())
                    return ll::Unexpected(removed.error());
                expiredSessions.push_back(key);
            }
        }

        auto idempotencies = this->mImpl->idempotency->getRows();
        if (!idempotencies.has_value())
            return ll::Unexpected(idempotencies.error());
        for (const auto& [key, row] : idempotencies.value()) {
            long long expireAt = WebStoreDetail::longOf(row, "expire_at");
            if (expireAt > 0 && expireAt <= now) {
                auto removed = this->mImpl->idempotency->del(key);
                if (!removed.has_value())
                    return ll::Unexpected(removed.error());
            }
        }

        return expiredSessions;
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

            auto removed = this->mImpl->idempotency->del(key);
            if (!removed.has_value())
                return ll::Unexpected(removed.error());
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
            .and_then([&batch]() -> ll::Expected<void> { return batch.commit().transform([](bool) -> void {}); });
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
            .and_then([&batch]() -> ll::Expected<void> { return batch.commit().transform([](bool) -> void {}); });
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
            .and_then([&batch]() -> ll::Expected<void> { return batch.commit().transform([](bool) -> void {}); });
    }

    ll::Expected<std::vector<WebDelivery>> WebStore::listDeliveries(const std::string& uuid) {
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
        for (const auto& [key, row] : rows.value())
            result.push_back(WebStoreDetail::toDelivery(key, row));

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
}
