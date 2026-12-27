#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/include/server/Plugins/behaviorevent/BehaviorEventLog.h"
#include "LOICollectionA/include/server/Plugins/behaviorevent/BehaviorEventRollback.h"
#include "LOICollectionA/modules/server/Plugins/behaviorevent/BehaviorEventRestore.h"

namespace ll::io {
    class Logger;
}

namespace LOICollection::server::Plugins {
    struct BehaviorEventBacktrackPlan {
        std::vector<BlockId> allIds;
        std::vector<BehaviorEventRestoreInput> inputs;
        std::vector<BehaviorEventRestoreBatch> batches;
        std::int64_t databaseMs = 0;
        std::int64_t databaseUs = 0;
    };

    struct BehaviorEventBacktrackSummary {
        std::size_t events = 0;
        std::size_t batches = 0;
        BehaviorEventRestoreResult restore;
        std::int64_t databaseMs = 0;
        std::int64_t applyMs = 0;
        std::int64_t elapsedMs = 0;
        std::int64_t databaseUs = 0;
        std::int64_t applyUs = 0;
        std::int64_t elapsedUs = 0;
    };

    class BehaviorEventBacktrack {
    public:
        [[nodiscard]] static ll::Expected<BehaviorEventBacktrackPlan> prepare(
            BehaviorEventLog& log,
            std::span<const BlockId> ids,
            std::shared_ptr<ll::io::Logger> const& logger
        );

        [[nodiscard]] static BehaviorEventRestoreResult applyBatch(
            BehaviorEventBacktrackPlan const& plan,
            std::size_t index,
            std::shared_ptr<ll::io::Logger> const& logger
        );

        static void accumulate(BehaviorEventRestoreResult& total, BehaviorEventRestoreResult const& part);

        static void finish(
            BehaviorEventLog& log,
            BehaviorEventBacktrackPlan const& plan,
            BehaviorEventRestoreResult const& applied,
            std::shared_ptr<ll::io::Logger> const& logger
        );

        [[nodiscard]] static ll::Expected<BehaviorEventBacktrackSummary> run(
            BehaviorEventLog& log,
            std::span<const BlockId> ids,
            std::shared_ptr<ll::io::Logger> const& logger
        );
    };
}
