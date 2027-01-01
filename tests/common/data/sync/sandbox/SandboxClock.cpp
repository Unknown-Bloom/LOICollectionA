#include "SandboxClock.h"
#include "SandboxScheduler.h"

namespace loic::test {
    SandboxClock::SandboxClock(SandboxScheduler& scheduler) : mScheduler(scheduler) {}

    std::int64_t SandboxClock::steadyMs() const {
        this->mScheduler.requireTask("SandboxClock::steadyMs");
        return this->mScheduler.nowMs();
    }

    std::int64_t SandboxClock::wallMs() const {
        this->mScheduler.requireTask("SandboxClock::wallMs");
        return this->mScheduler.wallMs();
    }

    void SandboxClock::sleepUntil(std::int64_t deadlineMs) {
        this->mScheduler.requireTask("SandboxClock::sleepUntil");
        if (deadlineMs <= this->mScheduler.nowMs())
            return;
        this->mScheduler.blockUntil(deadlineMs);
    }

    void SandboxClock::wakeAll() {
        this->mScheduler.requireTask("SandboxClock::wakeAll");
        this->mScheduler.wakeAllSleepers();
    }
}
