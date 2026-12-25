#include <map>
#include <tuple>
#include <ranges>
#include <compare>
#include <utility>
#include <algorithm>

#include <ll/api/service/Bedrock.h>
#include <ll/api/io/Logger.h>

#include <mc/network/MinecraftPackets.h>
#include <mc/network/packet/UpdateSubChunkBlocksPacket.h>
#include <mc/network/packet/UpdateSubChunkBlocksChangedInfo.h>
#include <mc/network/packet/UpdateSubChunkNetworkBlockInfo.h>

#include <mc/world/level/ActorBlockSyncMessage.h>
#include <mc/world/level/Level.h>
#include <mc/world/level/BlockPos.h>
#include <mc/world/level/BlockSource.h>
#include <mc/world/level/ChunkBlockPos.h>
#include <mc/world/level/ChunkLocalHeight.h>
#include <mc/world/level/block/Block.h>
#include <mc/world/level/block/BlockChangeContext.h>
#include <mc/world/level/block/actor/BlockActor.h>
#include <mc/world/level/chunk/LevelChunk.h>
#include <mc/world/level/dimension/Dimension.h>

#include "LOICollectionA/utils/mc-server/BlockUtils.h"

#include "LOICollectionA/modules/server/Plugins/behaviorevent/BehaviorEventRestore.h"

namespace LOICollection::server::Plugins::detail {
    struct RestoreBlockChange {
        BlockPos position;
        Block const* block = nullptr;
    };

    struct RestoreSubChunkKey {
        int dimension = 0;
        int chunkX = 0;
        int subY = 0;
        int chunkZ = 0;

        auto operator<=>(RestoreSubChunkKey const&) const = default;
    };

    struct RestoreActorRef {
        BlockActor* actor = nullptr;
        BlockSource* source = nullptr;
    };

    inline constexpr uchar kRestoreUpdateFlags = 3;
}

namespace LOICollection::server::Plugins {
    using namespace detail;

    BehaviorEventRestoreResult BehaviorEventRestorer::apply(
        std::span<const BehaviorEventRestoreInput> targets,
        std::shared_ptr<ll::io::Logger> const& logger
    ) {
        BehaviorEventRestoreResult result;
        result.targets = targets.size();

        std::map<RestoreSubChunkKey, std::vector<RestoreBlockChange>> changes;
        std::vector<RestoreActorRef> actors;
        std::vector<std::int64_t> retained;

        for (auto const& target : targets) {
            auto const& position = target.position;
            auto level = ll::service::getLevel();
            if (!level) {
                logger->warn("BehavorEventPlugin restore skipped: level is unavailable");
                retained.insert(retained.end(), target.ids.begin(), target.ids.end());
                ++result.skipped;
                continue;
            }

            auto dimension = level->getDimension(position.dimension).lock();
            if (!dimension) {
                logger->warn("BehavorEventPlugin restore skipped: dimension {} is not loaded", position.dimension);
                retained.insert(retained.end(), target.ids.begin(), target.ids.end());
                ++result.skipped;
                continue;
            }

            if (position.y < dimension->mHeightRange->mMin || position.y > dimension->mHeightRange->mMax) {
                logger->warn("BehavorEventPlugin restore skipped: position ({}, {}, {}) is out of height range", position.x, position.y, position.z);
                ++result.skipped;
                continue;
            }

            BlockPos blockPos(position.x, position.y, position.z);
            BlockSource& blockSource = dimension->getBlockSourceFromMainChunkSource();
            LevelChunk* chunk = blockSource.getChunkAt(blockPos);
            if (!chunk) {
                logger->warn("BehavorEventPlugin restore skipped: chunk at ({}, {}, {}) is not loaded", position.x, position.y, position.z);
                retained.insert(retained.end(), target.ids.begin(), target.ids.end());
                ++result.skipped;
                continue;
            }

            ChunkBlockPos chunkBlockPos(
                static_cast<uchar>(blockPos.x & 0xf),
                ChunkLocalHeight{ static_cast<short>(blockPos.y - dimension->mHeightRange->mMin) },
                static_cast<uchar>(blockPos.z & 0xf)
            );

            if (target.block) {
                auto block = Block::tryGetFromRegistry(*target.block);
                if (!block.has_value()) {
                    logger->error("BehavorEventPlugin restore block failed: unknown block at ({}, {}, {})", position.x, position.y, position.z);
                    ++result.skipped;
                    continue;
                }

                std::shared_ptr<BlockActor> actor;
                if (target.entity && !block->isAir()) {
                    actor = BlockActor::create(*target.entity, blockPos);
                    if (!actor)
                        logger->warn("BehavorEventPlugin restore block entity failed to create at ({}, {}, {})", position.x, position.y, position.z);
                }

                if (!actor && chunk->getBlockEntity(chunkBlockPos)) {
                    [[maybe_unused]] auto removed = chunk->removeBlockEntity(blockPos);
                }

                [[maybe_unused]] auto const& previous = chunk->setBlock(
                    chunkBlockPos, *block, nullptr, actor, BlockChangeContext(StatelessBlockChangeContext::Commands)
                );

                changes[RestoreSubChunkKey{
                    position.dimension, position.x >> 4, position.y >> 4, position.z >> 4
                }].push_back(RestoreBlockChange{ blockPos, &*block });

                ++result.blocks;

                if (actor) {
                    if (BlockActor* installed = chunk->getBlockEntity(chunkBlockPos); installed) {
                        actors.push_back(RestoreActorRef{ installed, &blockSource });
                        ++result.entities;
                    }
                }
            } else if (target.entity) {
                if (!chunk->getBlockEntity(chunkBlockPos)) {
                    logger->warn("BehavorEventPlugin restore block entity skipped: no block entity at ({}, {}, {})", position.x, position.y, position.z);
                    ++result.skipped;
                    continue;
                }

                BlockUtils::setBlockEntity(blockPos, position.dimension, *target.entity);

                if (BlockActor* actor = chunk->getBlockEntity(chunkBlockPos); actor) {
                    actors.push_back(RestoreActorRef{ actor, &blockSource });
                    ++result.entities;
                } else {
                    logger->warn("BehavorEventPlugin restore block entity failed at ({}, {}, {})", position.x, position.y, position.z);
                    ++result.skipped;
                }
            }
        }

        for (auto& [key, list] : changes) {
            BlockPos origin(key.chunkX << 4, key.subY << 4, key.chunkZ << 4);

            auto packet = MinecraftPackets::createPacket(MinecraftPacketIds::UpdateSubChunkBlocks);
            if (!packet) {
                logger->error("BehavorEventPlugin restore failed to create UpdateSubChunkBlocks packet");
                continue;
            }

            auto* update = static_cast<UpdateSubChunkBlocksPacket*>(packet.get());
            update->mSubChunkBlockPosition.get() = origin;

            auto& changed = update->mBlocksChanged.get();
            auto& standards = changed.mStandards.get();
            standards.reserve(list.size());

            std::ranges::sort(list, {}, [](RestoreBlockChange const& change) {
                return std::tuple{ change.position.x, change.position.y, change.position.z };
            });

            for (auto const& change : list) {
                standards.emplace_back(UpdateSubChunkNetworkBlockInfo{
                    change.position,
                    static_cast<uint>(change.block->mNetworkId),
                    kRestoreUpdateFlags,
                    ActorBlockSyncMessage{}
                });
            }

            update->sendTo(origin, DimensionType(key.dimension));
            ++result.packets;
        }

        result.subChunks = changes.size();

        for (auto const& reference : actors)
            reference.actor->refresh(*reference.source);

        result.retained = std::move(retained);
        return result;
    }
}
