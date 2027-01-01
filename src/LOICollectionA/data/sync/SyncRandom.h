#pragma once

#include <cstddef>
#include <cstdint>

#include "LOICollectionA/base/Macro.h"

namespace LOICollection::data::sync {
    class ISyncRandom {
    public:
        virtual ~ISyncRandom() = default;

        virtual void fillBytes(std::uint8_t* out, std::size_t size) = 0;
        virtual std::uint64_t nextU64() = 0;
    };

    class RealSyncRandom final : public ISyncRandom {
    public:
        RealSyncRandom() = default;

        LOICOLLECTION_A_API void fillBytes(std::uint8_t* out, std::size_t size) override;
        LOICOLLECTION_A_NDAPI std::uint64_t nextU64() override;
    };
}
