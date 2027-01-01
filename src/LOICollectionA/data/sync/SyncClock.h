#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>

#include "LOICollectionA/base/Macro.h"

namespace LOICollection::data::sync {
    class ISyncClock {
    public:
        virtual ~ISyncClock() = default;

        virtual std::int64_t steadyMs() const = 0;
        virtual std::int64_t wallMs() const = 0;
        virtual void sleepUntil(std::int64_t deadlineMs) = 0;
        virtual void wakeAll() = 0;
    };

    class RealSyncClock final : public ISyncClock {
    public:
        RealSyncClock() = default;

        LOICOLLECTION_A_NDAPI std::int64_t steadyMs() const override;
        LOICOLLECTION_A_NDAPI std::int64_t wallMs() const override;
        LOICOLLECTION_A_API void sleepUntil(std::int64_t deadlineMs) override;
        LOICOLLECTION_A_API void wakeAll() override;

    private:
        mutable std::mutex mMutex;
        std::condition_variable mCv;
        std::uint64_t mWakeEpoch = 0;
    };
}
