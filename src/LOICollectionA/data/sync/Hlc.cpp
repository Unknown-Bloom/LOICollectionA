#include <algorithm>
#include <cstdint>

#include "LOICollectionA/data/sync/Hlc.h"
#include "LOICollectionA/data/sync/SyncClock.h"

namespace LOICollection::data::sync {
    namespace hlc_detail {
        RealSyncClock const& defaultClock() {
            static RealSyncClock clock;
            return clock;
        }
    }

    HlcClock::HlcClock(Hlc initial) : mLast(initial), mClock(&hlc_detail::defaultClock()) {}

    HlcClock::HlcClock(ISyncClock const& clock, Hlc initial) : mLast(initial), mClock(&clock) {}

    std::int64_t HlcClock::nowMilliseconds() noexcept {
        return hlc_detail::defaultClock().wallMs();
    }

    Hlc HlcClock::next() {
        std::lock_guard lock(this->mMutex);
        auto now = this->mClock->wallMs();
        if (now > this->mLast.wall) {
            this->mLast.wall = now;
            this->mLast.logic = 0;
        } else {
            ++this->mLast.logic;
        }

        return this->mLast;
    }

    Hlc HlcClock::observe(Hlc remote) {
        std::lock_guard lock(this->mMutex);
        auto now = this->mClock->wallMs();
        auto wall = std::max({ now, this->mLast.wall, remote.wall });
        if (wall == this->mLast.wall && wall == remote.wall)
            this->mLast.logic = std::max(this->mLast.logic, remote.logic) + 1;
        else if (wall == this->mLast.wall)
            ++this->mLast.logic;
        else if (wall == remote.wall)
            this->mLast.logic = remote.logic + 1;
        else
            this->mLast.logic = 0;
        this->mLast.wall = wall;

        return this->mLast;
    }

    void HlcClock::reset(Hlc value) {
        std::lock_guard lock(this->mMutex);
        this->mLast = value;
    }

    Hlc HlcClock::last() const {
        std::lock_guard lock(this->mMutex);
        return this->mLast;
    }
}
