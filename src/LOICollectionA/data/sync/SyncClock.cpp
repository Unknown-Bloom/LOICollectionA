#include <chrono>

#include "LOICollectionA/data/sync/SyncClock.h"

namespace LOICollection::data::sync {
    std::int64_t RealSyncClock::steadyMs() const {
        auto now = std::chrono::steady_clock::now().time_since_epoch();
        return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    }

    std::int64_t RealSyncClock::wallMs() const {
        auto now = std::chrono::system_clock::now().time_since_epoch();
        return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    }

    void RealSyncClock::sleepUntil(std::int64_t deadlineMs) {
        std::unique_lock lock(this->mMutex);
        auto epoch = this->mWakeEpoch;
        for (;;) {
            auto now = this->steadyMs();
            if (now >= deadlineMs || this->mWakeEpoch != epoch)
                return;
            this->mCv.wait_for(lock, std::chrono::milliseconds(deadlineMs - now), [&]() -> bool {
                return this->mWakeEpoch != epoch;
            });
        }
    }

    void RealSyncClock::wakeAll() {
        {
            std::lock_guard lock(this->mMutex);
            ++this->mWakeEpoch;
        }
        this->mCv.notify_all();
    }
}
