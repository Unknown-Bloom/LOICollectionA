#include <chrono>
#include <unordered_set>

#include <ll/api/io/Logger.h>

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/modules/server/Plugins/behaviorevent/BehaviorEventBacktrack.h"

namespace LOICollection::server::Plugins {
    ll::Expected<BehaviorEventBacktrackPlan> BehaviorEventBacktrack::prepare(
        BehaviorEventLog& log,
        std::span<const BlockId> ids,
        std::shared_ptr<ll::io::Logger> const& logger
    ) {
        auto databaseStarted = std::chrono::steady_clock::now();
        auto rows = log.readOrdered(ids);
        auto databaseMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - databaseStarted
        ).count();

        if (!rows.has_value())
            return ll::makeStringError(rows.error().message());

        std::vector<BehaviorEventRecord> records;
        records.reserve(rows->size());

        for (auto const& ordered : *rows) {
            BehaviorEventRecord record;
            record.id = ordered.id;
            record.order = ordered.order;
            record.timestamp = ordered.timestamp;
            record.posX = SystemUtils::toInt(readBehaviorEventLogFieldOf(ordered.row, "position_x"), 0);
            record.posY = SystemUtils::toInt(readBehaviorEventLogFieldOf(ordered.row, "position_y"), 0);
            record.posZ = SystemUtils::toInt(readBehaviorEventLogFieldOf(ordered.row, "position_z"), 0);
            record.dimension = SystemUtils::toInt(readBehaviorEventLogFieldOf(ordered.row, "position_dimension"), 0);

            if (auto block = ordered.row.find("event_operable"); block != ordered.row.end())
                record.block = block->second;
            if (auto entity = ordered.row.find("event_operable_entity"); entity != ordered.row.end())
                record.entity = entity->second;

            records.emplace_back(std::move(record));
        }

        auto merged = BehaviorEventRollback::merge(records);
        auto batches = BehaviorEventRollback::arrangeBySubChunk(merged);

        BehaviorEventBacktrackPlan plan;
        plan.allIds.assign(ids.begin(), ids.end());
        plan.batches = std::move(batches);
        plan.databaseMs = databaseMs;
        plan.inputs.reserve(merged.size());

        for (auto& target : merged) {
            BehaviorEventRestoreInput input;
            input.position = target.position;
            input.ids = std::move(target.ids);

            if (target.block) {
                auto block = CompoundTag::fromSnbt(*target.block);
                if (block.has_value())
                    input.block = std::move(*block);
                else
                    logger->error(
                        "BehavorEventPlugin restore block parse failed at ({}, {}, {}): {}",
                        target.position.x, target.position.y, target.position.z, block.error().message()
                    );
            }

            if (target.entity) {
                auto entity = CompoundTag::fromSnbt(*target.entity);
                if (entity.has_value())
                    input.entity = std::move(*entity);
                else
                    logger->error(
                        "BehavorEventPlugin restore block entity parse failed at ({}, {}, {}): {}",
                        target.position.x, target.position.y, target.position.z, entity.error().message()
                    );
            }

            plan.inputs.emplace_back(std::move(input));
        }

        return plan;
    }

    BehaviorEventRestoreResult BehaviorEventBacktrack::applyBatch(
        BehaviorEventBacktrackPlan const& plan,
        std::size_t index,
        std::shared_ptr<ll::io::Logger> const& logger
    ) {
        if (index >= plan.batches.size())
            return {};

        auto const& batch = plan.batches[index];
        return BehaviorEventRestorer::apply(
            std::span<const BehaviorEventRestoreInput>(plan.inputs).subspan(batch.begin, batch.size()),
            logger
        );
    }

    void BehaviorEventBacktrack::accumulate(
        BehaviorEventRestoreResult& total,
        BehaviorEventRestoreResult const& part
    ) {
        total.targets += part.targets;
        total.subChunks += part.subChunks;
        total.packets += part.packets;
        total.blocks += part.blocks;
        total.entities += part.entities;
        total.skipped += part.skipped;
        total.retained.insert(total.retained.end(), part.retained.begin(), part.retained.end());
    }

    void BehaviorEventBacktrack::finish(
        BehaviorEventLog& log,
        BehaviorEventBacktrackPlan const& plan,
        BehaviorEventRestoreResult const& applied,
        std::shared_ptr<ll::io::Logger> const& logger
    ) {
        std::unordered_set<std::int64_t> retainedIds(applied.retained.begin(), applied.retained.end());
        std::vector<BlockId> eraseIds;
        eraseIds.reserve(plan.allIds.size());

        for (auto id : plan.allIds) {
            if (!retainedIds.contains(id))
                eraseIds.emplace_back(id);
        }

        if (eraseIds.empty())
            return;

        if (auto erased = log.erase(eraseIds); !erased)
            logger->error("BehavorEventPlugin erase restored events failed: {}", erased.error().message());
    }

    ll::Expected<BehaviorEventBacktrackSummary> BehaviorEventBacktrack::run(
        BehaviorEventLog& log,
        std::span<const BlockId> ids,
        std::shared_ptr<ll::io::Logger> const& logger
    ) {
        auto started = std::chrono::steady_clock::now();
        auto prepared = prepare(log, ids, logger);
        if (!prepared.has_value())
            return ll::makeStringError(prepared.error().message());

        auto plan = std::move(*prepared);

        BehaviorEventBacktrackSummary summary;
        summary.events = plan.allIds.size();
        summary.batches = plan.batches.size();
        summary.databaseMs = plan.databaseMs;

        for (std::size_t index = 0; index < plan.batches.size(); ++index) {
            auto batchStarted = std::chrono::steady_clock::now();
            auto current = applyBatch(plan, index, logger);
            summary.applyMs += std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - batchStarted
            ).count();

            accumulate(summary.restore, current);
        }

        summary.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started
        ).count();

        finish(log, plan, summary.restore, logger);
        return summary;
    }
}
