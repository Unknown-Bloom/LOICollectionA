#include <algorithm>
#include <chrono>
#include <cstdint>

#include "LOICollectionA/data/sync/Hlc.h"

namespace LOICollection::data::sync {
    HlcClock::HlcClock(Hlc initial) : mLast(initial) {}

    std::int64_t HlcClock::nowMilliseconds() noexcept {
        auto now = std::chrono::system_clock::now().time_since_epoch();
        return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    }

    Hlc HlcClock::next() {
        std::lock_guard lock(this->mMutex);
        auto now = HlcClock::nowMilliseconds();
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
        auto now = HlcClock::nowMilliseconds();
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
