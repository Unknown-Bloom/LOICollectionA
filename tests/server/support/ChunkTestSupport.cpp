#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
#include <thread>
#include <vector>

#include <ll/api/Expected.h>
#include <ll/api/service/Bedrock.h>

#include <mc/deps/core/string/HashedString.h>
#include <mc/deps/nbt/CompoundTag.h>
#include <mc/deps/nbt/Tag.h>

#include <mc/platform/UUID.h>
#include <mc/util/Bounds.h>
#include <mc/world/level/BlockPos.h>
#include <mc/world/level/BlockSource.h>
#include <mc/world/level/ChunkBlockPos.h>
#include <mc/world/level/ChunkLocalHeight.h>
#include <mc/world/level/Level.h>
#include <mc/world/level/block/Block.h>
#include <mc/world/level/block/BlockChangeContext.h>
#include <mc/world/actor/player/AbilitiesIndex.h>
#include <mc/world/actor/player/LayeredAbilities.h>
#include <mc/world/actor/player/Player.h>
#include <mc/world/level/chunk/ChunkSource.h>
#include <mc/world/level/chunk/ChunkState.h>
#include <mc/world/level/chunk/LevelChunk.h>
#include <mc/world/level/dimension/Dimension.h>
#include <mc/world/level/ticking/TickingAreasManager.h>
#include <mc/world/level/dimension/DimensionHeightRange.h>
#include <mc/world/level/dimension/DimensionType.h>

#include "server/support/ChunkTestSupport.h"

namespace LOICollection::test {
    namespace {
        ChunkBlockPos localPosition(TestChunk const& chunk, int x, int y, int z) {
            return ChunkBlockPos(
                static_cast<uchar>(x & 0xf),
                ChunkLocalHeight{ static_cast<short>(y - chunk.minHeight) },
                static_cast<uchar>(z & 0xf)
            );
        }
    }

    ll::Expected<TestChunk> ChunkTestSupport::loadChunk(int dimensionId, int chunkX, int chunkZ) {
        auto level = ll::service::getLevel();
        if (!level)
            return ll::makeStringError("level is unavailable");

        auto dimension = level->getOrCreateDimension(DimensionType(dimensionId)).lock();
        if (!dimension)
            return ll::makeStringError(std::format("dimension {} is unavailable", dimensionId));

        BlockSource& source = dimension->getBlockSourceFromMainChunkSource();
        ChunkSource& chunkSource = source.getChunkSource();
        ChunkPos position(chunkX, chunkZ);

        auto chunk = chunkSource.getAvailableChunk(position);
        if (!chunk) {
            constexpr int           kNeighbourRadius = 2;
            constexpr int           kMaxAttempts     = 1200;
            constexpr std::uint64_t kAreaScope       = 0x4C4F4943ULL;

            Bounds bounds{};
            bounds.mMin->x = chunkX - kNeighbourRadius;
            bounds.mMin->y = 0;
            bounds.mMin->z = chunkZ - kNeighbourRadius;
            bounds.mMax->x = chunkX + kNeighbourRadius;
            bounds.mMax->y = 0;
            bounds.mMax->z = chunkZ + kNeighbourRadius;
            bounds.mDim->x = kNeighbourRadius * 2 + 1;
            bounds.mDim->y = 1;
            bounds.mDim->z = kNeighbourRadius * 2 + 1;
            bounds.mArea   = bounds.mDim->x * bounds.mDim->z;
            bounds.mVolume = bounds.mArea;
            bounds.mSide   = 16;

            auto areaId = mce::UUID::random();
            auto area   = level->getTickingAreasMgr().addTransientScopedArea(
                DimensionType(dimensionId),
                "LOICollectionA rollback test",
                kAreaScope,
                areaId,
                bounds
            );
            (void)area;

            auto requestChunk = [&chunkSource](ChunkPos const& pos) {
                if (chunkSource.getExistingChunk(pos))
                    return;

                if (!chunkSource.getOrLoadChunk(pos, ChunkSource::LoadMode::Deferred, false))
                    (void)chunkSource.createNewChunk(pos, ChunkSource::LoadMode::Deferred, false);
            };

            auto settleLoaded = [](std::shared_ptr<LevelChunk> const& target) -> bool {
                if (!target)
                    return false;

                auto state = target->mLoadState->load();
                if (state == ChunkState::Loaded)
                    return true;
                if (state < ChunkState::Generated)
                    return false;

                if (!target->tryChangeState(state, ChunkState::Loaded))
                    target->mLoadState->store(ChunkState::Loaded);
                return true;
            };

            auto* player = level->getPlayer("test_player");
            bool  wasInvulnerable = false;
            if (player) {
                wasInvulnerable = player->getAbilities().getBool(AbilitiesIndex::Invulnerable);
                player->getAbilities().setAbility(AbilitiesIndex::Invulnerable, true);
            }

            for (int attempt = 0; attempt < kMaxAttempts && !chunk; ++attempt) {
                chunkSource.checkAndLaunchChunkGenerationTasks(false);
                level->tick();

                for (int dx = -kNeighbourRadius; dx <= kNeighbourRadius; ++dx) {
                    for (int dz = -kNeighbourRadius; dz <= kNeighbourRadius; ++dz) {
                        auto pos = ChunkPos(chunkX + dx, chunkZ + dz);
                        auto existing = chunkSource.getExistingChunk(pos);
                        if (!existing) {
                            requestChunk(pos);
                            continue;
                        }

                        if (!settleLoaded(existing))
                            continue;

                        if (dx == 0 && dz == 0)
                            chunk = std::move(existing);
                    }
                }

                if (!chunk)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }

            if (player)
                player->getAbilities().setAbility(AbilitiesIndex::Invulnerable, wasInvulnerable);

            level->getTickingAreasMgr().removeScopedAreas({areaId});

            if (!chunk) {
                auto existing = chunkSource.getExistingChunk(position);
                auto state = existing ? static_cast<int>(existing->mLoadState->load()) : -1;
                return ll::makeStringError(std::format(
                    "chunk ({}, {}) in dimension {} did not finish loading (state {})", chunkX, chunkZ, dimensionId, state
                ));
            }
        }

        return TestChunk{
            std::move(chunk),
            static_cast<short>(dimension->mHeightRange->mMin),
            static_cast<short>(dimension->mHeightRange->mMax),
            chunkX,
            chunkZ
        };
    }

    Block const& ChunkTestSupport::getBlock(TestChunk const& chunk, int x, int y, int z) {
        return chunk.chunk->getBlock(localPosition(chunk, x, y, z));
    }

    void ChunkTestSupport::setBlock(TestChunk const& chunk, int x, int y, int z, Block const& block) {
        auto local = localPosition(chunk, x, y, z);
        if (chunk.chunk->getBlockEntity(local))
            (void)chunk.chunk->removeBlockEntity(BlockPos(chunk.worldX(x), y, chunk.worldZ(z)));

        (void)chunk.chunk->setBlock(
            local,
            block,
            nullptr,
            nullptr,
            BlockChangeContext(StatelessBlockChangeContext::Commands)
        );
    }

    bool ChunkTestSupport::setBlockFromSnbt(TestChunk const& chunk, int x, int y, int z, std::string_view snbt) {
        auto tag = CompoundTag::fromSnbt(snbt);
        if (!tag.has_value())
            return false;

        auto block = Block::tryGetFromRegistry(*tag);
        if (!block.has_value())
            return false;

        setBlock(chunk, x, y, z, *block);
        return true;
    }

    bool ChunkTestSupport::hasBlockEntity(TestChunk const& chunk, int x, int y, int z) {
        return chunk.chunk->getBlockEntity(localPosition(chunk, x, y, z)) != nullptr;
    }

    std::uint64_t ChunkTestSupport::blockHash(Block const& block) {
        return static_cast<std::uint64_t>(block.mSerializationIdHash);
    }

    std::string ChunkTestSupport::blockSnbt(Block const& block) {
        return block.mSerializationId->toSnbt(SnbtFormat::Minimize, 0);
    }

    Block const* ChunkTestSupport::findBlock(std::string_view name) {
        auto block = Block::tryGetFromRegistry(HashedString(name));
        if (!block.has_value())
            return nullptr;

        return &*block;
    }
}
