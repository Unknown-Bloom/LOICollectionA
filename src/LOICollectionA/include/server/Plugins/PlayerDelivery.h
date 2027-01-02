#pragma once

#include <memory>
#include <string>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"

class BlockRepository;

namespace ll::io {
    class Logger;
}

namespace LOICollection::server::Plugins {
    struct PlayerDelivery {
        std::string id;
        std::string uuid;
        std::string name;
        std::string type;
        std::string data;
        std::string source;
        long long createdAt = 0;
        long long claimedBy = 0;
        long long claimedAt = 0;
    };

    class PlayerDeliveryStore {
    public:
        PlayerDeliveryStore(std::shared_ptr<BlockRepository> db, std::shared_ptr<ll::io::Logger> logger);

        ~PlayerDeliveryStore();

        PlayerDeliveryStore(PlayerDeliveryStore const&) = delete;
        PlayerDeliveryStore(PlayerDeliveryStore&&) = delete;
        PlayerDeliveryStore& operator=(PlayerDeliveryStore const&) = delete;
        PlayerDeliveryStore& operator=(PlayerDeliveryStore&&) = delete;

    public:
        LOICOLLECTION_A_NDAPI ll::Expected<void> createTables();

        LOICOLLECTION_A_NDAPI ll::Expected<std::string> enqueue(PlayerDelivery delivery);

        LOICOLLECTION_A_NDAPI ll::Expected<std::vector<PlayerDelivery>> list(const std::string& uuid, long long now, long long claimTimeoutSeconds = 300);

        LOICOLLECTION_A_NDAPI ll::Expected<bool> claim(const std::string& id, long long nodeId, long long now, long long claimTimeoutSeconds = 300);

        LOICOLLECTION_A_NDAPI ll::Expected<void> remove(const std::string& id);

    private:
        bool isValid() const;

        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
