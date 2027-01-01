#pragma once

#include <cstdint>

#include "LOICollectionA/data/sync/SyncClock.h"

namespace loic::test {
    class SandboxScheduler;

    class SandboxClock final : public LOICollection::data::sync::ISyncClock {
    public:
        explicit SandboxClock(SandboxScheduler& scheduler);

        std::int64_t steadyMs() const override;
        std::int64_t wallMs() const override;
        void sleepUntil(std::int64_t deadlineMs) override;
        void wakeAll() override;

    private:
        SandboxScheduler& mScheduler;
    };
}
