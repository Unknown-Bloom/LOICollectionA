#pragma once

#include <span>
#include <memory>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <mc/deps/nbt/CompoundTag.h>

#include "LOICollectionA/include/server/Plugins/behaviorevent/BehaviorEventRollback.h"

namespace ll::io {
    class Logger;
}

namespace LOICollection::server::Plugins {
    struct BehaviorEventRestoreInput {
        BehaviorEventPosition position;
        std::optional<CompoundTag> block;
        std::optional<CompoundTag> entity;
        std::vector<std::int64_t> ids;
    };

    struct BehaviorEventRestoreResult {
        std::size_t targets = 0;
        std::size_t subChunks = 0;
        std::size_t packets = 0;
        std::size_t blocks = 0;
        std::size_t entities = 0;
        std::size_t skipped = 0;
        std::vector<std::int64_t> retained;
    };

    class BehaviorEventRestorer {
    public:
        [[nodiscard]] static BehaviorEventRestoreResult apply(
            std::span<const BehaviorEventRestoreInput> targets,
            std::shared_ptr<ll::io::Logger> const& logger
        );
    };
}
