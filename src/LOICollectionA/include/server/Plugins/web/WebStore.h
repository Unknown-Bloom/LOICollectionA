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
    };

    struct WebSession {
        std::string tokenHash;
        std::string uuid;
        std::string name;
        long long createdAt = 0;
        long long expireAt = 0;
        long long lastSeenAt = 0;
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

    struct WebDelivery {
        std::string id;
        std::string uuid;
        std::string name;
        std::string itemData;
        std::string source;
        long long createdAt = 0;
        long long nodeId = 0;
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

        LOICOLLECTION_A_NDAPI ll::Expected<void> createBindCode(const std::string& codeHash, const std::string& uuid, const std::string& name, long long expireAt, long long now);

        LOICOLLECTION_A_NDAPI ll::Expected<std::optional<WebBindCode>> getBindCode(const std::string& codeHash);

        LOICOLLECTION_A_NDAPI ll::Expected<void> deleteBindCode(const std::string& codeHash);

        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<std::string>> createSession(const WebSession& session, int maxSessions);

        LOICOLLECTION_A_NDAPI ll::Expected<std::optional<WebSession>> getSession(const std::string& tokenHash);

        LOICOLLECTION_A_NDAPI ll::Expected<void> touchSession(const std::string& tokenHash, long long lastSeenAt);

        LOICOLLECTION_A_NDAPI ll::Expected<void> deleteSession(const std::string& tokenHash);

        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<std::string>> purgeExpired(long long now);

        LOICOLLECTION_A_NDAPI ll::Expected<WebIdempotencyResult> beginIdempotency(const std::string& key, const std::string& uuid, const std::string& action, long long now, long long expireAt);

        LOICOLLECTION_A_NDAPI ll::Expected<void> completeIdempotency(const std::string& key, const std::string& response);

        LOICOLLECTION_A_NDAPI ll::Expected<void> failIdempotency(const std::string& key);

        LOICOLLECTION_A_NDAPI ll::Expected<void> enqueueDelivery(const WebDelivery& delivery);

        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<WebDelivery>> listDeliveries(const std::string& uuid, long long nodeId = 0);

        LOICOLLECTION_A_NDAPI ll::Expected<void> deleteDelivery(const std::string& id);

        LOICOLLECTION_A_NDAPI ll::Expected<void> updateNodePresence(long long nodeId, int online, const std::vector<std::string>& playerUuids, long long now);

        LOICOLLECTION_A_NDAPI ll::Expected<void> deleteNodePresence(long long nodeId);

        LOICOLLECTION_A_NDAPI ll::Expected<long long> findOnlineNode(const std::string& uuid, long long minUpdatedAt);

        LOICOLLECTION_A_NDAPI ll::Expected<int> countOnlineNodes(long long minUpdatedAt);

    private:
        bool isValid() const;

        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
