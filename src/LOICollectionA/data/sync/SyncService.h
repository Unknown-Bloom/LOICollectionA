#pragma once

#include <memory>
#include <string>
#include <string_view>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/SyncConfig.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

namespace LOICollection::data::sync {
    class SyncRuntime;

    struct PlayerFenceView {
        bool present = false;
        std::uint64_t fence = 0;
        NodeId holder = 0;
        bool ready = false;
    };

    class SyncService {
    public:
        LOICOLLECTION_A_API SyncService(SyncConfig const& config, SyncRuntime& runtime);
        LOICOLLECTION_A_API ~SyncService();

        SyncService(SyncService const&) = delete;
        SyncService& operator=(SyncService const&) = delete;

        LOICOLLECTION_A_NDAPI ll::Expected<void> start();
        LOICOLLECTION_A_API void stop();
        LOICOLLECTION_A_NDAPI bool running() const noexcept;

        LOICOLLECTION_A_API void onLocalChange(std::string_view dataset, ChangeSet const& changeSet);
        LOICOLLECTION_A_API void requestLease();
        LOICOLLECTION_A_API void requestFence(std::string const& xuid);
        LOICOLLECTION_A_NDAPI PlayerFenceView playerFence(std::string const& xuid) const;

    private:
        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
