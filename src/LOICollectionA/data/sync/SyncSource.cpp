#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "LOICollectionA/data/sync/SyncSource.h"

namespace LOICollection::data::sync {
    SyncSourceRegistry& SyncSourceRegistry::getInstance() {
        static SyncSourceRegistry instance;
        return instance;
    }

    void SyncSourceRegistry::registerSource(std::string const& kind, std::shared_ptr<ISyncSource> source) {
        if (!source)
            return;

        std::lock_guard lock(this->mMutex);
        this->mSources[kind] = std::move(source);
    }

    std::shared_ptr<ISyncSource> SyncSourceRegistry::source(std::string_view kind) const {
        std::lock_guard lock(this->mMutex);
        auto it = this->mSources.find(std::string(kind));
        return it == this->mSources.end() ? nullptr : it->second;
    }
}
