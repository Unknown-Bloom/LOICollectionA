#pragma once

#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

namespace LOICollection::data::sync {
    class ISyncSource {
    public:
        virtual ~ISyncSource() = default;

        [[nodiscard]] virtual std::string_view kind() const noexcept = 0;
        [[nodiscard]] virtual ll::Expected<std::vector<std::string>> datasets() = 0;
        [[nodiscard]] virtual ll::Expected<void> apply(
            std::string_view dataset, ChangeSet const& changeSet
        ) = 0;
    };

    class SyncSourceRegistry {
    public:
        LOICOLLECTION_A_NDAPI static SyncSourceRegistry& getInstance();

        LOICOLLECTION_A_API void registerSource(std::string const& kind, std::shared_ptr<ISyncSource> source);
        LOICOLLECTION_A_NDAPI std::shared_ptr<ISyncSource> source(std::string_view kind) const;

    private:
        SyncSourceRegistry() = default;
        ~SyncSourceRegistry() = default;

        mutable std::mutex mMutex;
        std::unordered_map<std::string, std::shared_ptr<ISyncSource>> mSources;
    };
}
