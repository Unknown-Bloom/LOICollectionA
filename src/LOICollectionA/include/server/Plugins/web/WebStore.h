#pragma once

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"

class BlockRepository;

namespace ll::io {
    class Logger;
}

namespace LOICollection::server::Plugins {
    struct WebBindCode {
        std::string codeHash;
        std::string uuid;
        std::string name;
        long long expireAt = 0;
        long long createdAt = 0;
        bool admin = false;
    };

    struct WebSession {
        std::string tokenHash;
        std::string uuid;
        std::string name;
        long long createdAt = 0;
        long long expireAt = 0;
        long long lastSeenAt = 0;
        bool admin = false;
    };

    enum class WebIdempotencyState {
        Acquired,
        Completed,
        Pending
    };

    struct WebIdempotencyResult {
        WebIdempotencyState state = WebIdempotencyState::Acquired;
        std::string response;
    };

    struct WebAuditEntry {
        std::string id;
        long long time = 0;
        std::string actorUuid;
        std::string actorName;
        std::string action;
        std::string target;
        std::string detail;
    };

    struct WebBindAttempt {
        std::string key;
        long long failures = 0;
        long long lockedUntil = 0;
        long long updatedAt = 0;
    };

    class WebStore {
    public:
        WebStore(std::shared_ptr<BlockRepository> db, std::shared_ptr<ll::io::Logger> logger);

        ~WebStore();

        WebStore(WebStore const&) = delete;
        WebStore(WebStore&&) = delete;
        WebStore& operator=(WebStore const&) = delete;
        WebStore& operator=(WebStore&&) = delete;

    public:
        LOICOLLECTION_A_NDAPI ll::Expected<void> createTables();

        LOICOLLECTION_A_NDAPI ll::Expected<void> createBindCode(const std::string& codeHash, const std::string& uuid, const std::string& name, long long expireAt, long long now, bool admin = false);

        LOICOLLECTION_A_NDAPI ll::Expected<std::optional<WebBindCode>> getBindCode(const std::string& codeHash);

        LOICOLLECTION_A_NDAPI ll::Expected<void> deleteBindCode(const std::string& codeHash);

        LOICOLLECTION_A_NDAPI ll::Expected<WebBindAttempt> getBindAttempt(const std::string& key);

        LOICOLLECTION_A_NDAPI ll::Expected<void> setBindAttempt(const WebBindAttempt& attempt);

        LOICOLLECTION_A_NDAPI ll::Expected<void> clearBindAttempt(const std::string& key);

        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<std::string>> createSession(const WebSession& session, int maxSessions);

        LOICOLLECTION_A_NDAPI ll::Expected<std::optional<WebSession>> getSession(const std::string& tokenHash);

        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<WebSession>> listSessions();

        LOICOLLECTION_A_NDAPI ll::Expected<void> touchSession(const std::string& tokenHash, long long lastSeenAt);

        LOICOLLECTION_A_NDAPI ll::Expected<void> deleteSession(const std::string& tokenHash);

        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<std::string>> deleteSessionsByUuid(const std::string& uuid);

        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<std::string>> purgeExpired(long long now);

        LOICOLLECTION_A_NDAPI ll::Expected<WebIdempotencyResult> beginIdempotency(const std::string& key, const std::string& uuid, const std::string& action, long long now, long long expireAt);

        LOICOLLECTION_A_NDAPI ll::Expected<void> completeIdempotency(const std::string& key, const std::string& response);

        LOICOLLECTION_A_NDAPI ll::Expected<void> failIdempotency(const std::string& key);

        LOICOLLECTION_A_NDAPI ll::Expected<void> appendAudit(const WebAuditEntry& entry);

        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<WebAuditEntry>> listAudit(const std::string& before, int limit);

        LOICOLLECTION_A_NDAPI ll::Expected<void> purgeAudit(long long before);

    private:
        bool isValid() const;

        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
