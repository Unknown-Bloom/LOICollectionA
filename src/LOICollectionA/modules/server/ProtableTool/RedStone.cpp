#include <map>
#include <tuple>
#include <vector>
#include <atomic>
#include <mutex>
#include <memory>
#include <compare>
#include <algorithm>
#include <unordered_map>

#include <ll/api/Expected.h>
#include <ll/api/io/Logger.h>
#include <ll/api/io/LoggerRegistry.h>

#include <ll/api/coro/CoroTask.h>
#include <ll/api/coro/ConditionVariable.h>
#include <ll/api/thread/ServerThreadExecutor.h>

#include <ll/api/chrono/GameChrono.h>
#include <ll/api/service/Bedrock.h>

#include <ll/api/event/EventBus.h>
#include <ll/api/event/ListenerBase.h>

#include <mc/deps/core/string/HashedString.h>
#include <mc/deps/shared_types/legacy/LevelSoundEvent.h>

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
#include <mc/world/level/block/ResourceDropsCause.h>
#include <mc/world/level/block/ResourceDropsContext.h>
#include <mc/world/level/chunk/LevelChunk.h>
#include <mc/world/level/dimension/Dimension.h>
#include <mc/world/level/dimension/DimensionType.h>
#include <mc/world/item/ItemStack.h>
#include <mc/util/Random.h>

#include "LOICollectionA/include/server/Events/world/RedStoneEvent.h"

#include "LOICollectionA/base/Wrapper.h"
#include "LOICollectionA/base/ServiceProvider.h"

#include "LOICollectionA/ConfigPlugin.h"

#include "LOICollectionA/include/server/ProtableTool/RedStone.h"

namespace LOICollection::server::ProtableTool::detail {
    struct RedStoneSubChunkKey {
        int dimension = 0;
        int chunkX = 0;
        int subY = 0;
        int chunkZ = 0;

        auto operator<=>(RedStoneSubChunkKey const&) const = default;
    };

    struct RedStoneBlockChange {
        BlockPos position;
        uint networkId = 0;
    };

    inline constexpr uchar kRedStoneUpdateFlags = 3;
}

namespace LOICollection::server::ProtableTool {
    using namespace detail;

    struct RedStone::Impl {
        std::mutex mMapMutex;
        std::unordered_map<int, std::unordered_map<BlockPos, int>> mRedStoneMap;

        std::atomic<bool> mRegistered{ false };
        std::atomic<bool> ModuleEnabled{ false };

        int mRedStoneTick = 0;

        std::shared_ptr<ll::io::Logger> logger;

        ll::event::ListenerPtr mRedStoneEventListener;

        ll::coro::ConditionVariable RedStoneTaskSleep;

        std::mutex mTaskMutex;
        std::shared_ptr<std::atomic<bool>> mTaskToken{ std::make_shared<std::atomic<bool>>(false) };
    };

    RedStone::RedStone() : mImpl(std::make_unique<Impl>()) {};
    RedStone::~RedStone() = default;

    std::shared_ptr<RedStone> RedStone::getShared() {
        static auto instance = std::shared_ptr<RedStone>(new RedStone());
        return instance;
    }

    std::shared_ptr<ll::io::Logger> RedStone::getLogger() {
        return this->mImpl->logger;
    }

    void RedStone::listenEvent() {
        std::shared_ptr<std::atomic<bool>> token;
        {
            std::lock_guard lock(this->mImpl->mTaskMutex);
            if (this->mImpl->mTaskToken)
                this->mImpl->mTaskToken->store(false, std::memory_order_release);

            token = std::make_shared<std::atomic<bool>>(true);
            this->mImpl->mTaskToken = token;
        }

        auto logger = this->mImpl->logger;
        const int tick = this->mImpl->mRedStoneTick;

        ll::coro::keepThis([this, token, logger, tick]() -> ll::coro::CoroTask<> {
            while (token->load(std::memory_order_acquire)) {
                co_await this->mImpl->RedStoneTaskSleep.waitFor(ll::chrono::ticks(20), [token]() -> bool {
                    return !token->load(std::memory_order_acquire);
                });

                if (!token->load(std::memory_order_acquire))
                    break;

                std::unordered_map<int, std::unordered_map<BlockPos, int>> snapshot;
                {
                    std::lock_guard lock(this->mImpl->mMapMutex);
                    snapshot.swap(this->mImpl->mRedStoneMap);
                }

                if (snapshot.empty())
                    continue;

                auto level = ll::service::getLevel();
                auto airBlock = Block::tryGetFromRegistry(HashedString("minecraft:air"));
                if (!level || !airBlock.has_value())
                    continue;

                std::map<RedStoneSubChunkKey, std::vector<RedStoneBlockChange>> changes;

                for (auto& it : snapshot) {
                    auto dimension = level->getOrCreateDimension(it.first).lock();
                    if (!dimension) {
                        for (auto const& [position, count] : it.second) {
                            if (count >= tick)
                                logger->info("RedStone: {}({})", position.toString(), it.first);
                        }
                        continue;
                    }

                    BlockSource& source = dimension->getBlockSourceFromMainChunkSource();
                    DimensionType dimensionType(it.first);

                    for (auto const& [position, count] : it.second) {
                        if (count < tick)
                            continue;

                        LevelChunk* chunk = source.getChunkAt(position);
                        if (chunk) {
                            ChunkBlockPos chunkBlockPos(
                                static_cast<uchar>(position.x & 0xf),
                                ChunkLocalHeight{ static_cast<short>(position.y - dimension->mHeightRange->mMin) },
                                static_cast<uchar>(position.z & 0xf)
                            );

                            Block const& block = chunk->getBlock(chunkBlockPos);
                            if (!block.isAir()) {
                                ResourceDropsContext dropsContext{
                                    ResourceDropsCause::Other,
                                    0.0f,
                                    ItemStack::EMPTY_ITEM(),
                                    position,
                                    dimensionType,
                                    source
                                };

                                block.spawnResources(source, position, level->getRandom(), dropsContext, nullptr);

                                if (chunk->getBlockEntity(chunkBlockPos)) {
                                    auto removed = chunk->removeBlockEntity(position);
                                    (void)removed;
                                }

                                chunk->setBlock(
                                    chunkBlockPos,
                                    *airBlock,
                                    nullptr,
                                    nullptr,
                                    BlockChangeContext(StatelessBlockChangeContext::Commands)
                                );

                                changes[RedStoneSubChunkKey{
                                    it.first, position.x >> 4, position.y >> 4, position.z >> 4
                                }].push_back(RedStoneBlockChange{ position, airBlock->mNetworkId });

                                level->playSound(
                                    SharedTypes::Legacy::LevelSoundEvent::BreakBlock,
                                    position.center(),
                                    1.0f,
                                    1.0f
                                );
                            }
                        }

                        logger->info("RedStone: {}({})", position.toString(), it.first);
                    }
                }

                for (auto& [key, list] : changes) {
                    if (!token->load(std::memory_order_acquire))
                        break;

                    BlockPos origin(key.chunkX << 4, key.subY << 4, key.chunkZ << 4);

                    auto packet = MinecraftPackets::createPacket(MinecraftPacketIds::UpdateSubChunkBlocks);
                    if (!packet) {
                        logger->error("RedStone: failed to create UpdateSubChunkBlocks packet");
                        continue;
                    }

                    auto* update = static_cast<UpdateSubChunkBlocksPacket*>(packet.get());
                    update->mSubChunkBlockPosition.get() = origin;

                    auto& changed = update->mBlocksChanged.get();
                    auto& standards = changed.mStandards.get();
                    standards.reserve(list.size());

                    std::ranges::sort(list, {}, [](RedStoneBlockChange const& change) {
                        return std::tuple{ change.position.x, change.position.y, change.position.z };
                    });

                    for (auto const& change : list) {
                        standards.emplace_back(UpdateSubChunkNetworkBlockInfo{
                            change.position,
                            change.networkId,
                            kRedStoneUpdateFlags,
                            ActorBlockSyncMessage{}
                        });
                    }

                    update->sendTo(origin, DimensionType(key.dimension));
                }
            }
        }).launch(ll::thread::ServerThreadExecutor::getDefault());

        ll::event::EventBus& eventBus = ll::event::EventBus::getInstance();
        this->mImpl->mRedStoneEventListener = eventBus.emplaceListener<LOICollection::server::Events::RedStoneEvent>([this](LOICollection::server::Events::RedStoneEvent& event) mutable -> void {
            std::lock_guard lock(this->mImpl->mMapMutex);
            this->mImpl->mRedStoneMap[event.getDimensionId()][event.getPosition()]++;
        });
    }

    void RedStone::unlistenEvent() {
        ll::event::EventBus& eventBus = ll::event::EventBus::getInstance();
        if (this->mImpl->mRedStoneEventListener)
            eventBus.removeListener(this->mImpl->mRedStoneEventListener);

        this->mImpl->mRedStoneEventListener = nullptr;

        {
            std::lock_guard lock(this->mImpl->mTaskMutex);
            if (this->mImpl->mTaskToken)
                this->mImpl->mTaskToken->store(false, std::memory_order_release);
        }

        {
            std::lock_guard lock(this->mImpl->mMapMutex);
            this->mImpl->mRedStoneMap.clear();
        }

        this->mImpl->RedStoneTaskSleep.notifyAll();
    }

    std::string RedStone::getName() {
        return "RedStone";
    }

    modules::ModulePriority RedStone::getPriority() {
        return modules::ModulePriority::Normal;
    }

    ll::Expected<bool> RedStone::load() {
        if (!ServiceProvider::getInstance().getService<ReadOnlyWrapper<Config::C_Config>>("Config")->get().ServerConfig.ProtableTool.RedStone)
            return false;

        this->mImpl->mRedStoneTick = ServiceProvider::getInstance().getService<ReadOnlyWrapper<Config::C_Config>>("Config")->get().ServerConfig.ProtableTool.RedStone;
        this->mImpl->logger = ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA");
        this->mImpl->ModuleEnabled.store(true, std::memory_order_release);

        return true;
    }

    ll::Expected<bool> RedStone::unload() {
        if (!this->mImpl->ModuleEnabled.load(std::memory_order_acquire))
            return false;

        if (this->mImpl->mRegistered.load(std::memory_order_acquire)) {
            this->unlistenEvent();
            this->mImpl->mRegistered.store(false, std::memory_order_release);
        }

        this->mImpl->logger.reset();
        this->mImpl->ModuleEnabled.store(false, std::memory_order_release);

        return true;
    }

    ll::Expected<bool> RedStone::registry() {
        if (!this->mImpl->ModuleEnabled.load(std::memory_order_acquire))
            return false;

        this->listenEvent();

        this->mImpl->mRegistered.store(true, std::memory_order_release);

        return true;
    }

    ll::Expected<bool> RedStone::unregistry() {
        if (!this->mImpl->ModuleEnabled.load(std::memory_order_acquire))
            return false;

        this->unlistenEvent();

        this->mImpl->mRegistered.store(false, std::memory_order_release);

        return true;
    }
}
