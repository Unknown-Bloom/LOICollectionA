#include <chrono>
#include <format>
#include <memory>
#include <thread>
#include <vector>

#include <ll/api/Expected.h>
#include <ll/api/service/Bedrock.h>

#include <mc/deps/core/string/HashedString.h>
#include <mc/deps/nbt/CompoundTag.h>
#include <mc/deps/nbt/Tag.h>

#include <mc/world/level/BlockPos.h>
#include <mc/world/level/BlockSource.h>
#include <mc/world/level/ChunkBlockPos.h>
#include <mc/world/level/ChunkLocalHeight.h>
#include <mc/world/level/Level.h>
#include <mc/world/level/block/Block.h>
#include <mc/world/level/block/BlockChangeContext.h>
#include <mc/server/ServerLevel.h>
#include <mc/world/actor/player/AbilitiesIndex.h>
#include <mc/world/actor/player/LayeredAbilities.h>
#include <mc/world/actor/player/Player.h>
#include <mc/world/level/chunk/ChunkSource.h>
#include <mc/world/level/chunk/ChunkState.h>
#include <mc/world/level/chunk/LevelChunk.h>
#include <mc/world/level/dimension/Dimension.h>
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
            auto pending = chunkSource.getOrLoadChunk(position, ChunkSource::LoadMode::Deferred, false);
            if (!pending)
                pending = chunkSource.createNewChunk(position, ChunkSource::LoadMode::Deferred, false);
            if (!pending)
                return ll::makeStringError(std::format(
                    "chunk ({}, {}) in dimension {} could not be created", chunkX, chunkZ, dimensionId
                ));

            std::vector<std::shared_ptr<LevelChunk>> neighbours;
            neighbours.reserve(8);
            for (int dx = -1; dx <= 1; ++dx) {
                for (int dz = -1; dz <= 1; ++dz) {
                    if (dx == 0 && dz == 0)
                        continue;
                    auto pos = ChunkPos(chunkX + dx, chunkZ + dz);
                    if (chunkSource.getAvailableChunk(pos))
                        continue;
                    auto requested = chunkSource.getOrLoadChunk(pos, ChunkSource::LoadMode::Deferred, false);
                    if (!requested)
                        requested = chunkSource.createNewChunk(pos, ChunkSource::LoadMode::Deferred, false);
                    if (requested)
                        neighbours.emplace_back(std::move(requested));
                }
            }

            auto* player = level->getPlayer("test_player");
            bool  wasInvulnerable = false;
            if (player) {
                wasInvulnerable = player->getAbilities().getBool(AbilitiesIndex::Invulnerable);
                player->getAbilities().setAbility(AbilitiesIndex::Invulnerable, true);
            }

            auto& serverLevel = static_cast<ServerLevel&>(*level);
            constexpr int kMaxAttempts = 1200;
            for (int attempt = 0; attempt < kMaxAttempts && !chunk; ++attempt) {
                chunkSource.checkAndLaunchChunkGenerationTasks(false);
                serverLevel.$_subTick();

                if (auto existing = chunkSource.getExistingChunk(position)) {
                    auto state = existing->mLoadState->load();
                    while (state >= ChunkState::DecorationPostProcessed && state < ChunkState::Loaded) {
                        auto next = static_cast<ChunkState>(static_cast<uchar>(state) + 1);
                        if (!existing->tryChangeState(state, next)) {
                            if (existing->tryChangeState(state, ChunkState::Loaded))
                                state = ChunkState::Loaded;
                            break;
                        }
                        state = existing->mLoadState->load();
                    }
                    if (state == ChunkState::Loaded) {
                        chunk = std::move(existing);
                        break;
                    }
                }

                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }

            if (player)
                player->getAbilities().setAbility(AbilitiesIndex::Invulnerable, wasInvulnerable);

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
