#pragma once

#include <filesystem>

#include <ll/api/event/ListenerBase.h>

#include "LOICollectionA/base/Macro.h"

namespace Config {
    struct C_DatabaseSync;
}

namespace LOICollection {
    class DatabaseSyncDriver {
    public:
        LOICOLLECTION_A_NDAPI static DatabaseSyncDriver& getInstance();

        LOICOLLECTION_A_API void configure(::Config::C_DatabaseSync const& config, std::filesystem::path const& dataDir);
        LOICOLLECTION_A_API void start();
        LOICOLLECTION_A_API void stop();
        LOICOLLECTION_A_API void shutdown();

    private:
        DatabaseSyncDriver() = default;

        ll::event::ListenerPtr mPlayerJoinListener;
    };
}
