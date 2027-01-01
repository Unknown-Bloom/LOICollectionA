#pragma once

#include <cstddef>
#include <cstdint>

#include "LOICollectionA/data/sync/SyncRandom.h"

namespace loic::test {
    class SandboxScheduler;

    class SandboxRandom final : public LOICollection::data::sync::ISyncRandom {
    public:
        SandboxRandom(SandboxScheduler& scheduler, std::uint64_t seed);

        void fillBytes(std::uint8_t* out, std::size_t size) override;
        std::uint64_t nextU64() override;

    private:
        std::uint64_t nextRaw();

        SandboxScheduler* mScheduler = nullptr;
        std::uint64_t mState[4]{};
    };
}
