#include <algorithm>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <sodium.h>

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

        bool boolOf(const std::unordered_map<std::string, std::string>& row, const char* key) {
            return longOf(row, key) != 0;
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

        WebBindCode toBindCode(const std::string& key, const std::unordered_map<std::string, std::string>& row) {
            WebBindCode record;
            record.codeHash = key;
            record.uuid = fieldOf(row, "uuid");
            record.name = fieldOf(row, "name");
            record.expireAt = longOf(row, "expire_at");
            record.createdAt = longOf(row, "created_at");
            record.admin = boolOf(row, "admin");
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
            record.admin = boolOf(row, "admin");
            return record;
        }

        WebAuditEntry toAudit(const std::string& key, const std::unordered_map<std::string, std::string>& row) {
            WebAuditEntry entry;
            entry.id = key;
            entry.time = longOf(row, "time");
            entry.actorUuid = fieldOf(row, "actor_uuid");
            entry.actorName = fieldOf(row, "actor_name");
            entry.action = fieldOf(row, "action");
            entry.target = fieldOf(row, "target");
            entry.detail = fieldOf(row, "detail");
            return entry;
        }

        WebBindAttempt toAttempt(const std::string& key, const std::unordered_map<std::string, std::string>& row) {
            WebBindAttempt attempt;
            attempt.key = key;
            attempt.failures = longOf(row, "failures");
            attempt.lockedUntil = longOf(row, "locked_until");
            attempt.updatedAt = longOf(row, "updated_at");
            return attempt;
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
        std::optional<WebAuditTable> audit;
        std::optional<WebBindAttemptTable> attempt;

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
            && this->mImpl->audit.has_value()
            && this->mImpl->attempt.has_value();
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
            .and_then([this](WebIdempotencyTable table) -> ll::Expected<WebAuditTable> {
                this->mImpl->idempotency.emplace(std::move(table));
                return WebAuditTable::open(*this->mImpl->db, "WebAudit");
            })
            .and_then([this](WebAuditTable table) -> ll::Expected<WebBindAttemptTable> {
                this->mImpl->audit.emplace(std::move(table));
                return WebBindAttemptTable::open(*this->mImpl->db, "WebBindAttempt");
            })
            .transform([this](WebBindAttemptTable table) -> void {
                this->mImpl->attempt.emplace(std::move(table));
            });
    }

    ll::Expected<void> WebStore::createBindCode(const std::string& codeHash, const std::string& uuid, const std::string& name, long long expireAt, long long now, bool admin) {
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
            .and_then([&batch, &codeHash, admin]() -> ll::Expected<void> { return batch.set(codeHash, WebBindCol::admin, admin ? 1LL : 0LL); })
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

    ll::Expected<WebBindAttempt> WebStore::getBindAttempt(const std::string& key) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto row = this->mImpl->attempt->getRow(key);
        if (!row.has_value())
            return ll::Unexpected(row.error());
        if (row->empty())
            return WebBindAttempt{ .key = key };

        return WebStoreDetail::toAttempt(key, row.value());
    }

    ll::Expected<void> WebStore::setBindAttempt(const WebBindAttempt& attempt) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto tx = this->mImpl->attempt->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        auto& batch = tx.value();
        return batch.set(attempt.key, WebBindAttemptCol::key, attempt.key)
            .and_then([&batch, &attempt]() -> ll::Expected<void> { return batch.set(attempt.key, WebBindAttemptCol::failures, attempt.failures); })
            .and_then([&batch, &attempt]() -> ll::Expected<void> { return batch.set(attempt.key, WebBindAttemptCol::locked_until, attempt.lockedUntil); })
            .and_then([&batch, &attempt]() -> ll::Expected<void> { return batch.set(attempt.key, WebBindAttemptCol::updated_at, attempt.updatedAt); })
            .and_then([&batch]() -> ll::Expected<void> { return WebStoreDetail::commit(batch); });
    }

    ll::Expected<void> WebStore::clearBindAttempt(const std::string& key) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        return this->mImpl->attempt->del(key);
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
            .and_then([&batch, &record]() -> ll::Expected<void> { return batch.set(record.tokenHash, WebSessionCol::admin, record.admin ? 1LL : 0LL); })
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

    ll::Expected<std::vector<WebSession>> WebStore::listSessions() {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto rows = this->mImpl->session->getRows();
        if (!rows.has_value())
            return ll::Unexpected(rows.error());

        std::vector<WebSession> result;
        result.reserve(rows->size());
        for (const auto& [key, row] : rows.value())
            result.push_back(WebStoreDetail::toSession(key, row));

        std::sort(result.begin(), result.end(), [](const WebSession& left, const WebSession& right) {
            if (left.createdAt != right.createdAt)
                return left.createdAt > right.createdAt;
            return left.tokenHash < right.tokenHash;
        });

        return result;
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

    ll::Expected<std::vector<std::string>> WebStore::deleteSessionsByUuid(const std::string& uuid) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto rows = this->mImpl->session->getRows(FindMode::And, {
            { WebSessionCol::uuid, uuid }
        });
        if (!rows.has_value())
            return ll::Unexpected(rows.error());
        if (rows->empty())
            return std::vector<std::string>{};

        auto tx = this->mImpl->session->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        auto& batch = tx.value();
        std::vector<std::string> removed;
        removed.reserve(rows->size());
        for (const auto& [key, row] : rows.value()) {
            auto result = batch.del(key);
            if (!result.has_value())
                return ll::Unexpected(result.error());
            removed.push_back(key);
        }

        auto committed = WebStoreDetail::commit(batch);
        if (!committed.has_value())
            return ll::Unexpected(committed.error());

        return removed;
    }

    ll::Expected<std::vector<std::string>> WebStore::purgeExpired(long long now) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto deleteRange = [](auto& table, auto column, long long cutoff) -> ll::Expected<std::vector<std::string>> {
            if (cutoff <= 1)
                return std::vector<std::string>{};
            auto keys = table->range(column, 1LL, cutoff);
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

        auto expiredBinds = deleteRange(this->mImpl->bind, WebBindCol::expire_at, now);
        if (!expiredBinds.has_value())
            return ll::Unexpected(expiredBinds.error());

        auto expiredSessions = deleteRange(this->mImpl->session, WebSessionCol::expire_at, now);
        if (!expiredSessions.has_value())
            return ll::Unexpected(expiredSessions.error());

        auto expiredIdempotency = deleteRange(this->mImpl->idempotency, WebIdempotencyCol::expire_at, now);
        if (!expiredIdempotency.has_value())
            return ll::Unexpected(expiredIdempotency.error());

        auto expiredAttempts = deleteRange(this->mImpl->attempt, WebBindAttemptCol::updated_at, now - 86400);
        if (!expiredAttempts.has_value())
            return ll::Unexpected(expiredAttempts.error());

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

    ll::Expected<void> WebStore::appendAudit(const WebAuditEntry& input) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        WebAuditEntry entry = input;
        if (entry.id.empty())
            entry.id = WebStoreDetail::generateId();

        auto tx = this->mImpl->audit->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        auto& batch = tx.value();
        return batch.set(entry.id, WebAuditCol::id, entry.id)
            .and_then([&batch, &entry]() -> ll::Expected<void> { return batch.set(entry.id, WebAuditCol::time, entry.time); })
            .and_then([&batch, &entry]() -> ll::Expected<void> { return batch.set(entry.id, WebAuditCol::actor_uuid, entry.actorUuid); })
            .and_then([&batch, &entry]() -> ll::Expected<void> { return batch.set(entry.id, WebAuditCol::actor_name, entry.actorName); })
            .and_then([&batch, &entry]() -> ll::Expected<void> { return batch.set(entry.id, WebAuditCol::action, entry.action); })
            .and_then([&batch, &entry]() -> ll::Expected<void> { return batch.set(entry.id, WebAuditCol::target, entry.target); })
            .and_then([&batch, &entry]() -> ll::Expected<void> { return batch.set(entry.id, WebAuditCol::detail, entry.detail); })
            .and_then([&batch]() -> ll::Expected<void> { return WebStoreDetail::commit(batch); });
    }

    ll::Expected<std::vector<WebAuditEntry>> WebStore::listAudit(const std::string& before, int limit) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto rows = this->mImpl->audit->getRows();
        if (!rows.has_value())
            return ll::Unexpected(rows.error());

        std::vector<WebAuditEntry> all;
        all.reserve(rows->size());
        for (const auto& [key, row] : rows.value())
            all.push_back(WebStoreDetail::toAudit(key, row));

        std::sort(all.begin(), all.end(), [](const WebAuditEntry& left, const WebAuditEntry& right) {
            if (left.time != right.time)
                return left.time > right.time;
            return left.id > right.id;
        });

        std::vector<WebAuditEntry> result;
        if (limit <= 0)
            return result;
        result.reserve(static_cast<std::size_t>(std::min<int>(limit, static_cast<int>(all.size()))));

        bool found = before.empty();
        for (auto& entry : all) {
            if (!found) {
                if (entry.id == before)
                    found = true;
                continue;
            }
            result.push_back(std::move(entry));
            if (static_cast<int>(result.size()) >= limit)
                break;
        }

        return result;
    }

    ll::Expected<void> WebStore::purgeAudit(long long before) {
        if (!this->isValid())
            return ll::makeStringError("web store is not available");

        std::lock_guard lock(this->mImpl->mutex);

        auto keys = this->mImpl->audit->range(WebAuditCol::time, 1LL, before);
        if (!keys.has_value())
            return ll::Unexpected(keys.error());
        if (keys->empty())
            return {};

        auto tx = this->mImpl->audit->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        auto& batch = tx.value();
        for (const auto& key : keys.value()) {
            auto removed = batch.del(key);
            if (!removed.has_value())
                return ll::Unexpected(removed.error());
        }

        return WebStoreDetail::commit(batch);
    }
}
