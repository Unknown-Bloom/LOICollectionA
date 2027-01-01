#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <SQLiteCpp/SQLiteCpp.h>

#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/data/sync/IdentityStore.h"

namespace LOICollection::data::sync {
    IdentityStore::IdentityStore() = default;
    IdentityStore::~IdentityStore() = default;

    IdentityStore& IdentityStore::getInstance() {
        static IdentityStore instance;
        return instance;
    }

    ll::Expected<void> IdentityStore::open(std::filesystem::path const& path) {
        std::lock_guard lock(this->mDbMutex);

        std::error_code ec;
        if (path.has_parent_path())
            std::filesystem::create_directories(path.parent_path(), ec);

        try {
            this->mDatabase = makeOwned<SQLite::Database>(
                path.string().c_str(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE
            );
            this->mDatabase->setBusyTimeout(5000);
            this->mDatabase->tryExec("PRAGMA journal_mode = WAL;");
            this->mDatabase->tryExec("PRAGMA synchronous = NORMAL;");
            this->mDatabase->tryExec(
                "CREATE TABLE IF NOT EXISTS identity("
                "local_uuid TEXT PRIMARY KEY, xuid TEXT NOT NULL, name TEXT,"
                "verified INTEGER NOT NULL DEFAULT 0, updated_at INTEGER NOT NULL)"
            );
            this->mDatabase->tryExec(
                "CREATE INDEX IF NOT EXISTS identity_xuid ON identity(xuid)"
            );

            std::unordered_map<std::string, std::string> byUuid;
            std::unordered_map<std::string, std::string> byXuid;
            SQLite::Statement query(
                *this->mDatabase,
                "SELECT local_uuid, xuid FROM identity ORDER BY updated_at DESC"
            );

            while (query.executeStep()) {
                auto localUuid = query.getColumn(0).getString();
                auto xuid = query.getColumn(1).getString();
                if (localUuid.empty() || xuid.empty())
                    continue;

                byUuid.emplace(localUuid, xuid);
                byXuid.emplace(xuid, localUuid);
            }

            {
                std::unique_lock mapLock(this->mMapMutex);
                this->mByUuid = std::move(byUuid);
                this->mByXuid = std::move(byXuid);
            }
        } catch (SQLite::Exception const& e) {
            this->mDatabase.reset();
            return ll::makeStringError(std::string("open identity store failed: ") + e.what());
        }

        return {};
    }

    void IdentityStore::close() {
        std::lock_guard lock(this->mDbMutex);
        this->mDatabase.reset();

        std::unique_lock mapLock(this->mMapMutex);
        this->mByUuid.clear();
        this->mByXuid.clear();
    }

    bool IdentityStore::opened() const noexcept {
        std::lock_guard lock(this->mDbMutex);
        return static_cast<bool>(this->mDatabase);
    }

    void IdentityStore::record(
        std::string const& localUuid, std::string const& xuid,
        std::string const& name, bool verified
    ) {
        if (localUuid.empty() || xuid.empty())
            return;

        {
            std::unique_lock lock(this->mMapMutex);
            if (auto it = this->mByUuid.find(localUuid); it != this->mByUuid.end() && it->second != xuid) {
                if (auto reverse = this->mByXuid.find(it->second);
                    reverse != this->mByXuid.end() && reverse->second == localUuid)
                    this->mByXuid.erase(reverse);
            }
            if (auto it = this->mByXuid.find(xuid); it != this->mByXuid.end() && it->second != localUuid) {
                if (auto reverse = this->mByUuid.find(it->second);
                    reverse != this->mByUuid.end() && reverse->second == xuid)
                    this->mByUuid.erase(reverse);
            }
            this->mByUuid[localUuid] = xuid;
            this->mByXuid[xuid] = localUuid;
        }

        std::lock_guard lock(this->mDbMutex);
        if (!this->mDatabase)
            return;

        try {
            SQLite::Transaction transaction(*this->mDatabase);
            SQLite::Statement remove(
                *this->mDatabase,
                "DELETE FROM identity WHERE xuid=? AND local_uuid<>?"
            );
            remove.bind(1, xuid);
            remove.bind(2, localUuid);
            remove.exec();

            SQLite::Statement upsert(
                *this->mDatabase,
                "INSERT INTO identity(local_uuid, xuid, name, verified, updated_at)"
                " VALUES(?,?,?,?,?)"
                " ON CONFLICT(local_uuid) DO UPDATE SET"
                " xuid=excluded.xuid, name=excluded.name,"
                " verified=excluded.verified, updated_at=excluded.updated_at"
            );
            upsert.bind(1, localUuid);
            upsert.bind(2, xuid);
            upsert.bind(3, name);
            upsert.bind(4, verified ? 1 : 0);
            upsert.bind(5, SystemUtils::getEpochMilliseconds());
            upsert.exec();
            transaction.commit();
        } catch (SQLite::Exception const&) {
        }
    }

    std::optional<std::string> IdentityStore::xuidOf(std::string_view localUuid) const {
        std::shared_lock lock(this->mMapMutex);
        auto it = this->mByUuid.find(std::string(localUuid));
        if (it == this->mByUuid.end())
            return std::nullopt;

        return it->second;
    }

    std::optional<std::string> IdentityStore::localUuidOf(std::string_view xuid) const {
        std::shared_lock lock(this->mMapMutex);
        auto it = this->mByXuid.find(std::string(xuid));
        if (it == this->mByXuid.end())
            return std::nullopt;

        return it->second;
    }

    bool IdentityStore::isCanonicalKey(std::string_view key) noexcept {
        return key.starts_with("x:") || key.starts_with("l:");
    }

    std::string IdentityStore::canonicalKey(std::string_view xuid) {
        std::string key;
        key.reserve(xuid.size() + 2);
        key += "x:";
        key.append(xuid);
        return key;
    }

    std::string IdentityStore::localKey(std::uint64_t nodeId, std::string_view rowKey) {
        std::string key;
        key.reserve(rowKey.size() + 24);
        key += "l:";
        key += std::to_string(nodeId);
        key.push_back(':');
        key.append(rowKey);
        return key;
    }

    std::optional<std::string> IdentityStore::xuidFromCanonical(std::string_view key) {
        if (!key.starts_with("x:") || key.size() <= 2)
            return std::nullopt;

        return std::string(key.substr(2));
    }
}
