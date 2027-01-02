#pragma once

#include <cstdint>
#include <mutex>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

namespace LOICollection::data::sync {
    class ISyncClock;

    class HlcClock {
    public:
        LOICOLLECTION_A_NDAPI explicit HlcClock(Hlc initial = {});
        LOICOLLECTION_A_NDAPI explicit HlcClock(ISyncClock const& clock, Hlc initial = {});

        LOICOLLECTION_A_NDAPI Hlc next();
        LOICOLLECTION_A_NDAPI Hlc observe(Hlc remote);
        LOICOLLECTION_A_API void reset(Hlc value);

        LOICOLLECTION_A_NDAPI Hlc last() const;

        LOICOLLECTION_A_NDAPI static std::int64_t nowMilliseconds() noexcept;

    private:
        mutable std::mutex mMutex;
        Hlc mLast;
        observer<ISyncClock const> mClock{};
    };
}
