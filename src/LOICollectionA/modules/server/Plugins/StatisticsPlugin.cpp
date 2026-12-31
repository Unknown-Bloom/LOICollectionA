#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <magic_enum/magic_enum.hpp>

#include <ll/api/io/Logger.h>
#include <ll/api/io/LoggerRegistry.h>
#include <ll/api/service/Bedrock.h>
#include <ll/api/command/Command.h>
#include <ll/api/command/CommandHandle.h>
#include <ll/api/command/CommandRegistrar.h>

#include <ll/api/thread/ThreadPoolExecutor.h>

#include <ll/api/event/EventBus.h>
#include <ll/api/event/ListenerBase.h>
#include <ll/api/event/command/ExecuteCommandEvent.h>
#include <ll/api/event/entity/ActorHurtEvent.h>
#include <ll/api/event/entity/MobDieEvent.h>
#include <ll/api/event/player/PlayerAddExperienceEvent.h>
#include <ll/api/event/player/PlayerAttackEvent.h>
#include <ll/api/event/player/PlayerChatEvent.h>
#include <ll/api/event/player/PlayerConnectEvent.h>
#include <ll/api/event/player/PlayerDestroyBlockEvent.h>
#include <ll/api/event/player/PlayerDieEvent.h>
#include <ll/api/event/player/PlayerDisconnectEvent.h>
#include <ll/api/event/player/PlayerInteractBlockEvent.h>
#include <ll/api/event/player/PlayerJumpEvent.h>
#include <ll/api/event/player/PlayerPickUpItemEvent.h>
#include <ll/api/event/player/PlayerPlaceBlockEvent.h>
#include <ll/api/event/player/PlayerRespawnEvent.h>
#include <ll/api/event/player/PlayerUseItemEvent.h>
#include <ll/api/event/world/ServerLevelTickEvent.h>

#include <mc/deps/core/math/Vec3.h>
#include <mc/legacy/ActorUniqueID.h>

#include <mc/server/commands/CommandOrigin.h>
#include <mc/server/commands/CommandOutput.h>
#include <mc/server/commands/CommandSelector.h>
#include <mc/server/commands/CommandPermissionLevel.h>
#include <mc/server/commands/CommandOutputMessageType.h>

#include <mc/world/level/Level.h>
#include <mc/world/level/block/Block.h>
#include <mc/world/actor/Actor.h>
#include <mc/world/actor/ActorDamageSource.h>
#include <mc/world/actor/item/ItemActor.h>
#include <mc/world/actor/player/Player.h>
#include <mc/world/item/ItemStack.h>

#include "LOICollectionA/include/server/Plugins/LanguagePlugin.h"

#include "LOICollectionA/coro/TimerManager.h"

#include "LOICollectionA/utils/I18nUtils.h"
#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/data/sqlite/block/BlockRepository.h"
#include "LOICollectionA/include/server/Plugins/types/language/LanguageSchema.h"
#include "LOICollectionA/include/server/Plugins/types/statistic/StatisticSchema.h"

#include "LOICollectionA/frontend/AST.h"

#include "LOICollectionA/include/form/GUIManager.h"

#include "LOICollectionA/base/Wrapper.h"
#include "LOICollectionA/base/EventListeners.h"
#include "LOICollectionA/base/ServiceProvider.h"

#include "LOICollectionA/ConfigPlugin.h"

#include "LOICollectionA/include/server/Plugins/StatisticsPlugin.h"

using I18nUtilsTools::tr;

namespace LOICollection::server::Plugins::detail {
    struct StatisticDescriptor {
        StatisticsCol column;
        bool Config::C_Statistics::C_DatabaseInfo::* toggle;
    };

    inline constexpr auto kStatistics = std::to_array<StatisticDescriptor>({
        { StatisticsCol::onlinetime, &Config::C_Statistics::C_DatabaseInfo::OnlineTime },
        { StatisticsCol::kill, &Config::C_Statistics::C_DatabaseInfo::Kill },
        { StatisticsCol::death, &Config::C_Statistics::C_DatabaseInfo::Death },
        { StatisticsCol::place, &Config::C_Statistics::C_DatabaseInfo::Place },
        { StatisticsCol::destroy, &Config::C_Statistics::C_DatabaseInfo::Destroy },
        { StatisticsCol::respawn, &Config::C_Statistics::C_DatabaseInfo::Respawn },
        { StatisticsCol::joins, &Config::C_Statistics::C_DatabaseInfo::Join },
        { StatisticsCol::walkDistance, &Config::C_Statistics::C_DatabaseInfo::Movement },
        { StatisticsCol::sprintDistance, &Config::C_Statistics::C_DatabaseInfo::Movement },
        { StatisticsCol::sneakDistance, &Config::C_Statistics::C_DatabaseInfo::Movement },
        { StatisticsCol::swimDistance, &Config::C_Statistics::C_DatabaseInfo::Movement },
        { StatisticsCol::flyDistance, &Config::C_Statistics::C_DatabaseInfo::Movement },
        { StatisticsCol::fallDistance, &Config::C_Statistics::C_DatabaseInfo::Movement },
        { StatisticsCol::jump, &Config::C_Statistics::C_DatabaseInfo::Movement },
        { StatisticsCol::sneakTime, &Config::C_Statistics::C_DatabaseInfo::Movement },
        { StatisticsCol::sprintTime, &Config::C_Statistics::C_DatabaseInfo::Movement },
        { StatisticsCol::flyTime, &Config::C_Statistics::C_DatabaseInfo::Movement },
        { StatisticsCol::playerKills, &Config::C_Statistics::C_DatabaseInfo::Combat },
        { StatisticsCol::damageDealt, &Config::C_Statistics::C_DatabaseInfo::Combat },
        { StatisticsCol::damageTaken, &Config::C_Statistics::C_DatabaseInfo::Combat },
        { StatisticsCol::attacks, &Config::C_Statistics::C_DatabaseInfo::Combat },
        { StatisticsCol::itemUsed, &Config::C_Statistics::C_DatabaseInfo::Item },
        { StatisticsCol::itemPickedUp, &Config::C_Statistics::C_DatabaseInfo::Item },
        { StatisticsCol::blockInteract, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::chestOpened, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::barrelOpened, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::enderChestOpened, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::shulkerBoxOpened, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::craftingTableUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::furnaceUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::blastFurnaceUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::smokerUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::enchantingTableUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::anvilUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::beaconUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::brewingStandUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::lecternUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::loomUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::smithingTableUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::stonecutterUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::cartographyTableUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::grindstoneUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::composterUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::campfireUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::bedUsed, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::cakeEaten, &Config::C_Statistics::C_DatabaseInfo::Interaction },
        { StatisticsCol::xpGained, &Config::C_Statistics::C_DatabaseInfo::Progress },
        { StatisticsCol::chatMessages, &Config::C_Statistics::C_DatabaseInfo::Progress },
        { StatisticsCol::commandsExecuted, &Config::C_Statistics::C_DatabaseInfo::Progress }
    });

    static_assert(kStatistics.size() == magic_enum::enum_count<StatisticType>());
    static_assert(kStatistics.size() + 1 == magic_enum::enum_count<StatisticsCol>());

    struct MovementState {
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        int dimension = 0;
        bool initialized = false;
    };

    struct CachedValue {
        int value = 0;
        bool dirty = false;
    };

    inline const StatisticDescriptor& descriptorOf(StatisticType type) noexcept {
        auto index = static_cast<std::size_t>(type);
        return index < kStatistics.size() ? kStatistics[index] : kStatistics.front();
    }

    inline StatisticsCol toStatisticsColumn(StatisticType type) noexcept {
        return descriptorOf(type).column;
    }

    inline int saturatingAdd(int left, int right) noexcept {
        auto sum = static_cast<std::int64_t>(left) + right;
        if (sum > std::numeric_limits<int>::max())
            return std::numeric_limits<int>::max();
        if (sum < std::numeric_limits<int>::min())
            return std::numeric_limits<int>::min();
        return static_cast<int>(sum);
    }

    inline Player* resolveAttackingPlayer(ActorDamageSource const& source, Actor const* victim) {
        if (!source.isEntitySource())
            return nullptr;

        auto level = ll::service::getLevel();
        if (!level)
            return nullptr;

        auto id = source.isChildEntitySource() ? source.getEntityUniqueID() : source.getDamagingEntityUniqueID();
        Actor* attacker = level->fetchEntity(id, false);
        if (!attacker || !attacker->isPlayer() || attacker == victim)
            return nullptr;

        return static_cast<Player*>(attacker);
    }

    inline std::optional<StatisticType> classifyInteraction(std::string_view name) {
        static constexpr std::array<std::pair<std::string_view, StatisticType>, 26> kBlocks{ {
            { "minecraft:chest", StatisticType::chestOpened },
            { "minecraft:trapped_chest", StatisticType::chestOpened },
            { "minecraft:barrel", StatisticType::barrelOpened },
            { "minecraft:ender_chest", StatisticType::enderChestOpened },
            { "minecraft:crafting_table", StatisticType::craftingTableUsed },
            { "minecraft:furnace", StatisticType::furnaceUsed },
            { "minecraft:lit_furnace", StatisticType::furnaceUsed },
            { "minecraft:blast_furnace", StatisticType::blastFurnaceUsed },
            { "minecraft:lit_blast_furnace", StatisticType::blastFurnaceUsed },
            { "minecraft:smoker", StatisticType::smokerUsed },
            { "minecraft:lit_smoker", StatisticType::smokerUsed },
            { "minecraft:enchanting_table", StatisticType::enchantingTableUsed },
            { "minecraft:anvil", StatisticType::anvilUsed },
            { "minecraft:chipped_anvil", StatisticType::anvilUsed },
            { "minecraft:damaged_anvil", StatisticType::anvilUsed },
            { "minecraft:beacon", StatisticType::beaconUsed },
            { "minecraft:brewing_stand", StatisticType::brewingStandUsed },
            { "minecraft:lectern", StatisticType::lecternUsed },
            { "minecraft:loom", StatisticType::loomUsed },
            { "minecraft:smithing_table", StatisticType::smithingTableUsed },
            { "minecraft:stonecutter", StatisticType::stonecutterUsed },
            { "minecraft:stonecutter_block", StatisticType::stonecutterUsed },
            { "minecraft:cartography_table", StatisticType::cartographyTableUsed },
            { "minecraft:grindstone", StatisticType::grindstoneUsed },
            { "minecraft:composter", StatisticType::composterUsed },
            { "minecraft:cake", StatisticType::cakeEaten }
        } };

        for (auto const& [block, type] : kBlocks) {
            if (name == block)
                return type;
        }

        if (name.find("shulker_box") != std::string_view::npos)
            return StatisticType::shulkerBoxOpened;

        if (name == "minecraft:campfire" || name == "minecraft:soul_campfire")
            return StatisticType::campfireUsed;

        if (name == "minecraft:bed" || name.find("_bed") != std::string_view::npos)
            return StatisticType::bedUsed;

        return std::nullopt;
    }
}

namespace LOICollection::server::Plugins {
    using namespace detail;

    struct StatisticsPlugin::operation {
        StatisticType Type;
    };

    struct StatisticsPlugin::Impl {
        std::mutex mStateMutex;
        std::unordered_map<std::string, std::int64_t> mOnlineTime;
        std::unordered_map<std::string, MovementState> mMovement;

        std::mutex mCacheMutex;
        std::mutex mFlushMutex;
        std::uint64_t mCacheRevision = 0;
        std::unordered_map<std::string, std::unordered_map<StatisticsCol, CachedValue>> mCache;

        void refreshCacheLocked() {
            auto revision = LOICollection::data::typedTableRevision();
            if (this->mCacheRevision == revision)
                return;
            this->mCacheRevision = revision;
            for (auto it = this->mCache.begin(); it != this->mCache.end();) {
                for (auto columnIt = it->second.begin(); columnIt != it->second.end();) {
                    if (!columnIt->second.dirty)
                        columnIt = it->second.erase(columnIt);
                    else
                        ++columnIt;
                }
                if (it->second.empty())
                    it = this->mCache.erase(it);
                else
                    ++it;
            }
        }

        std::atomic<bool> mRegistered{ false };
        std::atomic<bool> mLoaded{ false };

        Config::C_Statistics options;

        std::shared_ptr<BlockRepository> db;
        std::shared_ptr<BlockRepository> db2;
        std::optional<StatisticsTable> statistics;
        std::optional<LanguageTable> language;
        std::shared_ptr<ll::io::Logger> logger;

        std::string mGuiPath;

        modules::EventListeners mListeners;

        ll::thread::ThreadPoolExecutor mExecutor{ "StatisticsPlugin", std::max(static_cast<size_t>(std::thread::hardware_concurrency()) - 2, static_cast<size_t>(2)) };

        std::shared_ptr<TimerManager> mTimerManager;

        std::atomic<bool> WriteDatabaseTaskRunning{ true };

        Impl() : mTimerManager(std::make_shared<TimerManager>(this->mExecutor)) {}
    };

    StatisticsPlugin::StatisticsPlugin() : mImpl(std::make_unique<Impl>()) {}
    StatisticsPlugin::~StatisticsPlugin() = default;

    std::shared_ptr<StatisticsPlugin> StatisticsPlugin::getShared() {
        static auto instance = std::shared_ptr<StatisticsPlugin>(new StatisticsPlugin());
        return instance;
    }

    std::error_code StatisticsPlugin::makeErrorCode(StatisticsPluginErrorCode e) {
        static StatisticsPluginErrorCategory cat;
        return std::error_code{ static_cast<int>(e), cat };
    }

    std::shared_ptr<BlockRepository> StatisticsPlugin::getDatabase() {
        return this->mImpl->db;
    }

    std::shared_ptr<ll::io::Logger> StatisticsPlugin::getLogger() {
        return this->mImpl->logger;
    }

    bool StatisticsPlugin::isEnabled(StatisticType type) {
        return this->mImpl->options.DatabaseInfo.*(descriptorOf(type).toggle);
    }

    void StatisticsPlugin::recordUuid(const std::string& uuid, StatisticType type, int value) {
        if (value == 0 || !this->isEnabled(type))
            return;

        this->addStatisticUuid(uuid, type, value).or_else(modules::defaultErrorHandler<StatisticsPlugin>);
    }

    void StatisticsPlugin::record(Player& player, StatisticType type, int value) {
        if (value == 0 || player.isSimulatedPlayer())
            return;

        this->recordUuid(player.getUuid().asString(), type, value);
    }

    void StatisticsPlugin::flushDatabase() {
        if (!this->isValid())
            return;

        std::lock_guard flushLock(this->mImpl->mFlushMutex);

        std::unordered_map<std::string, std::unordered_map<StatisticsCol, int>> snapshot;
        {
            std::lock_guard lock(this->mImpl->mCacheMutex);
            this->mImpl->refreshCacheLocked();
            for (auto const& [uuid, columns] : this->mImpl->mCache) {
                for (auto const& [column, entry] : columns) {
                    if (entry.dirty)
                        snapshot[uuid].emplace(column, entry.value);
                }
            }
        }

        if (snapshot.empty())
            return;

        auto transaction = this->mImpl->statistics->tx();
        if (!transaction.has_value()) {
            modules::defaultErrorHandler<StatisticsPlugin>(transaction.error());
            return;
        }

        auto& batch = transaction.value();
        for (auto const& [uuid, columns] : snapshot) {
            for (auto const& [column, value] : columns) {
                auto result = batch.set(uuid, column, value);
                if (!result.has_value()) {
                    auto rollbacked = batch.rollback();
                    if (!rollbacked.has_value())
                        modules::defaultErrorHandler<StatisticsPlugin>(rollbacked.error());

                    modules::defaultErrorHandler<StatisticsPlugin>(result.error());
                    return;
                }
            }
        }

        auto committed = batch.commit();
        if (!committed.has_value()) {
            modules::defaultErrorHandler<StatisticsPlugin>(committed.error());
            return;
        }

        std::lock_guard lock(this->mImpl->mCacheMutex);
        for (auto const& [uuid, columns] : snapshot) {
            auto it = this->mImpl->mCache.find(uuid);
            if (it == this->mImpl->mCache.end())
                continue;

            for (auto const& [column, value] : columns) {
                auto columnIt = it->second.find(column);
                if (columnIt != it->second.end() && columnIt->second.value == value)
                    it->second.erase(columnIt);
            }

            if (it->second.empty())
                this->mImpl->mCache.erase(it);
        }
    }

    void StatisticsPlugin::updateMovement(Player& player) {
        if (!this->isEnabled(StatisticType::walkDistance))
            return;

        std::string uuid = player.getUuid().asString();

        auto const& position = player.getPosition();
        int dimension = static_cast<int>(player.getDimensionId());
        bool flying = player.isFlying();
        bool swimming = player.isInWater() || player.isSwimming();
        bool sneaking = player.isSneaking();
        bool sprinting = player.isSprinting();
        bool onGround = player.isOnGround();

        std::vector<std::pair<StatisticType, int>> recorded;
        {
            std::lock_guard lock(this->mImpl->mStateMutex);
            auto& state = this->mImpl->mMovement[uuid];
            if (!state.initialized || state.dimension != dimension) {
                state.x = position.x;
                state.y = position.y;
                state.z = position.z;
                state.dimension = dimension;
                state.initialized = true;
                return;
            }

            double dx = position.x - state.x;
            double dy = position.y - state.y;
            double dz = position.z - state.z;

            state.x = position.x;
            state.y = position.y;
            state.z = position.z;

            double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (distance <= 64.0) {
                double moved = (flying || swimming) ? distance : std::sqrt(dx * dx + dz * dz);
                if (moved > 0.0) {
                    int cm = static_cast<int>(std::lround(moved * 100.0));
                    if (cm > 0) {
                        if (flying)
                            recorded.emplace_back(StatisticType::flyDistance, cm);
                        else if (swimming)
                            recorded.emplace_back(StatisticType::swimDistance, cm);
                        else if (sneaking)
                            recorded.emplace_back(StatisticType::sneakDistance, cm);
                        else if (sprinting)
                            recorded.emplace_back(StatisticType::sprintDistance, cm);
                        else
                            recorded.emplace_back(StatisticType::walkDistance, cm);
                    }
                }

                if (!onGround && dy < 0.0) {
                    int cm = static_cast<int>(std::lround(-dy * 100.0));
                    if (cm > 0)
                        recorded.emplace_back(StatisticType::fallDistance, cm);
                }
            }

            if (flying)
                recorded.emplace_back(StatisticType::flyTime, 1);
            if (sneaking)
                recorded.emplace_back(StatisticType::sneakTime, 1);
            if (sprinting)
                recorded.emplace_back(StatisticType::sprintTime, 1);
        }

        for (auto const& [type, value] : recorded)
            this->recordUuid(uuid, type, value);
    }

    void StatisticsPlugin::startWriteDatabaseTask() {
        auto interval = std::max(1, this->mImpl->options.RefreshIntervalInMinutes);
        this->mImpl->mTimerManager->loopSchedule("WriteDatabaseTask", std::chrono::minutes(interval), [weak = weak_from_this()]() -> void {
            auto self = weak.lock();
            if (!self)
                return;

            if (!self->mImpl->WriteDatabaseTaskRunning.load(std::memory_order_acquire))
                return;

            self->flushDatabase();
        });
    }

    void StatisticsPlugin::registeryCommand() {
        ll::command::CommandHandle& command = ll::command::CommandRegistrar::getInstance(false)
            .getOrCreateCommand("statistics", tr({}, "commands.statistics.description"), CommandPermissionLevel::Any, CommandFlagValue::NotCheat | CommandFlagValue::Async);
        command.overload().text("gui").execute([](CommandOrigin const& origin, CommandOutput& output) -> void {
            Actor* entity = origin.getEntity();
            if (entity == nullptr || !entity->isType(ActorType::Player))
                return output.error(tr(origin.getLocaleCode(), "commands.generic.target"));
            Player& player = *static_cast<Player*>(entity);

            auto ctx = std::make_shared<frontend::ArrayValue>();
            ctx->elements.emplace_back("");

            form::GUIManager::getInstance().open("statistics", "statistics.open", form::GUIManagerType::PaginatedForm, player, ctx)
                .or_else(modules::defaultErrorHandler<StatisticsPlugin>);

            output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.generic.ui")), player.getRealName());
        });
        command.overload<operation>().text("gui").required("Type").execute(
            [this](CommandOrigin const& origin, CommandOutput& output, operation const& param) -> void {
                Actor* entity = origin.getEntity();
                if (entity == nullptr || !entity->isType(ActorType::Player))
                    return output.error(tr(origin.getLocaleCode(), "commands.generic.target"));
                Player& player = *static_cast<Player*>(entity);

                this->getStatisticName(param.Type)
                    .and_then([&player, &output, &origin](const std::string& name) -> ll::Expected<void> {
                        auto ctx = std::make_shared<frontend::ArrayValue>();
                        ctx->elements.emplace_back(name);

                        return form::GUIManager::getInstance().open("statistics", "statistics.specific", form::GUIManagerType::CustomForm, player, ctx)
                            .transform([&output, &origin, &player]() -> void {
                                output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.generic.ui")), player.getRealName());
                            });
                    })
                    .or_else(modules::defaultErrorHandler<StatisticsPlugin>);
            });
        command.overload().text("reload").execute([this](CommandOrigin const& origin, CommandOutput& output) -> void {
            if (origin.getPermissionsLevel() < CommandPermissionLevel::GameDirectors)
                return output.error(tr(origin.getLocaleCode(), "commands.generic.permission"));

            output.success(tr(origin.getLocaleCode(), "commands.generic.reload"));
            
            form::GUIManager::getInstance().load("statistics", this->mImpl->mGuiPath)
                .transform([&origin, &output]() -> void {
                    output.success(tr(origin.getLocaleCode(), "commands.generic.reload.success"));
                })
                .or_else(modules::defaultErrorHandler<StatisticsPlugin>);
        });
    }

    ll::Expected<void> StatisticsPlugin::registeryUI() {
        return form::GUIManager::getInstance().load("statistics", this->mImpl->mGuiPath)
            .transform([this]() -> void {
                form::GUIManager::getInstance().registerValue("statistics.names", [this](Player&) -> ll::Expected<frontend::ArrayRef> {
                    auto values = std::make_shared<frontend::ArrayValue>();

                    for (auto type : magic_enum::enum_values<StatisticType>()) {
                        auto name = this->getStatisticName(type);
                        if (!name.has_value())
                            return ll::Unexpected(name.error());

                        values->elements.emplace_back(name.value());
                    }

                    return values;
                });

                form::GUIManager::getInstance().registerRequest("statistics.ranking", [this](frontend::ArrayRef args, Player& player) -> ll::Expected<frontend::ArrayRef> {
                    if (args->elements.size() != 1 || !std::holds_alternative<std::string>(args->elements[0]))
                        return ll::makeStringError("statistics.ranking: must take exactly one string parameter");

                    auto name = std::get<std::string>(args->elements[0]);

                    const auto entries = magic_enum::enum_entries<StatisticType>();
                    auto it = std::ranges::find_if(entries, [this, &name](const auto& entry) -> bool {
                        auto result = this->getStatisticName(entry.first);
                        return result.has_value() && result.value() == name;
                    });

                    if (it == entries.end())
                        return ll::makeStringError("statistics.ranking: unknown statistic type");

                    StatisticType type = it->first;

                    return LanguagePlugin::getShared()->getLanguage(player)
                        .and_then([this, type, name](const std::string& language) -> ll::Expected<frontend::ArrayRef> {
                            auto lists = this->getRankingList(type, this->getRankingPlayerCount());
                            if (!lists.has_value())
                                return ll::Unexpected(lists.error());

                            std::string lines;
                            for (const auto& [index, pair] : std::views::enumerate(lists.value())) {
                                auto pname = this->getPlayerInfo(pair.first);
                                if (!pname.has_value())
                                    return ll::Unexpected(pname.error());

                                if (!lines.empty())
                                    lines += "\n";

                                lines += fmt::format(
                                    fmt::runtime(tr(language, "statistics.gui.specific.line")),
                                    index + 1,
                                    pname.value(),
                                    pair.second
                                );
                            }

                            auto values = std::make_shared<frontend::ArrayValue>();
                            values->elements.emplace_back(name);
                            values->elements.emplace_back(this->getRankingPlayerCount());
                            values->elements.emplace_back(lines);

                            return values;
                        });
                });
            });
    }

    void StatisticsPlugin::listenEvent() {
        this->mImpl->WriteDatabaseTaskRunning.store(true, std::memory_order_release);

        this->startWriteDatabaseTask();

        this->mImpl->mListeners.add<ll::event::PlayerConnectEvent>("PlayerConnect", [this](ll::event::PlayerConnectEvent& event) -> void {
            if (event.self().isSimulatedPlayer())
                return;

            std::string uuid = event.self().getUuid().asString();
            {
                std::lock_guard lock(this->mImpl->mStateMutex);
                this->mImpl->mOnlineTime[uuid] = SystemUtils::getEpochSeconds();
            }
            this->recordUuid(uuid, StatisticType::join, 1);
        });

        this->mImpl->mListeners.add<ll::event::PlayerDisconnectEvent>("PlayerDisconnect", [this](ll::event::PlayerDisconnectEvent& event) -> void {
            if (event.self().isSimulatedPlayer())
                return;

            std::string uuid = event.self().getUuid().asString();
            std::optional<int> onlineSeconds;
            {
                std::lock_guard lock(this->mImpl->mStateMutex);
                if (auto it = this->mImpl->mOnlineTime.find(uuid); it != this->mImpl->mOnlineTime.end()) {
                    auto elapsed = SystemUtils::getEpochSeconds() - it->second;
                    onlineSeconds = static_cast<int>(std::clamp<std::int64_t>(elapsed, 0, std::numeric_limits<int>::max()));
                    this->mImpl->mOnlineTime.erase(it);
                }

                this->mImpl->mMovement.erase(uuid);
            }

            if (onlineSeconds)
                this->recordUuid(uuid, StatisticType::onlinetime, *onlineSeconds);

            std::lock_guard lock(this->mImpl->mCacheMutex);
            if (auto it = this->mImpl->mCache.find(uuid); it != this->mImpl->mCache.end()) {
                bool dirty = std::ranges::any_of(it->second, [](auto const& entry) -> bool {
                    return entry.second.dirty;
                });
                if (!dirty)
                    this->mImpl->mCache.erase(it);
            }
        });

        this->mImpl->mListeners.add<ll::event::PlayerDieEvent>("PlayerDie", [this](ll::event::PlayerDieEvent& event) -> void {
            Player& player = event.self();
            this->record(player, StatisticType::deaths, 1);

            if (auto* attacker = resolveAttackingPlayer(event.source(), &player))
                this->record(*attacker, StatisticType::playerKills, 1);
        });

        this->mImpl->mListeners.add<ll::event::MobDieEvent>("MobDie", [this](ll::event::MobDieEvent& event) -> void {
            if (event.self().isPlayer())
                return;

            if (auto* attacker = resolveAttackingPlayer(event.source(), &event.self()))
                this->record(*attacker, StatisticType::kills, 1);
        });

        this->mImpl->mListeners.add<ll::event::PlayerPlacedBlockEvent>("PlayerPlacedBlock", [this](ll::event::PlayerPlacedBlockEvent& event) -> void {
            this->record(event.self(), StatisticType::place, 1);
        });

        this->mImpl->mListeners.add<ll::event::PlayerDestroyBlockEvent>("PlayerDestroyBlock", [this](ll::event::PlayerDestroyBlockEvent& event) -> void {
            this->record(event.self(), StatisticType::destroy, 1);
        });

        this->mImpl->mListeners.add<ll::event::PlayerRespawnEvent>("PlayerRespawn", [this](ll::event::PlayerRespawnEvent& event) -> void {
            this->record(event.self(), StatisticType::respawn, 1);
        });

        this->mImpl->mListeners.add<ll::event::PlayerJumpEvent>("PlayerJump", [this](ll::event::PlayerJumpEvent& event) -> void {
            this->record(event.self(), StatisticType::jump, 1);
        });

        this->mImpl->mListeners.add<ll::event::PlayerAttackEvent>("PlayerAttack", [this](ll::event::PlayerAttackEvent& event) -> void {
            this->record(event.self(), StatisticType::attacks, 1);
        });

        this->mImpl->mListeners.add<ll::event::ActorHurtEvent>("ActorHurt", [this](ll::event::ActorHurtEvent& event) -> void {
            int damage = static_cast<int>(std::lround(event.damage()));
            if (damage <= 0)
                return;

            Actor& victim = event.self();
            if (victim.isPlayer())
                this->record(static_cast<Player&>(victim), StatisticType::damageTaken, damage);

            if (auto* attacker = resolveAttackingPlayer(event.source(), &victim))
                this->record(*attacker, StatisticType::damageDealt, damage);
        });

        this->mImpl->mListeners.add<ll::event::PlayerChatEvent>("PlayerChat", [this](ll::event::PlayerChatEvent& event) -> void {
            this->record(event.self(), StatisticType::chatMessages, 1);
        });

        this->mImpl->mListeners.add<ll::event::PlayerAddExperienceEvent>("PlayerAddExperience", [this](ll::event::PlayerAddExperienceEvent& event) -> void {
            if (int experience = event.experience(); experience > 0)
                this->record(event.self(), StatisticType::xpGained, experience);
        });

        this->mImpl->mListeners.add<ll::event::PlayerUseItemEvent>("PlayerUseItem", [this](ll::event::PlayerUseItemEvent& event) -> void {
            if (!event.item().isNull())
                this->record(event.self(), StatisticType::itemUsed, 1);
        });

        this->mImpl->mListeners.add<ll::event::PlayerPickUpItemEvent>("PlayerPickUpItem", [this](ll::event::PlayerPickUpItemEvent& event) -> void {
            int count = event.orgCount();
            if (count <= 0)
                count = 1;

            this->record(event.self(), StatisticType::itemPickedUp, count);
        });

        this->mImpl->mListeners.add<ll::event::PlayerInteractBlockEvent>("PlayerInteractBlock", [this](ll::event::PlayerInteractBlockEvent& event) -> void {
            if (auto block = event.block(); block && !block->isAir()) {
                this->record(event.self(), StatisticType::blockInteract, 1);

                if (auto type = classifyInteraction(std::string_view(block->getTypeName())))
                    this->record(event.self(), *type, 1);
            }
        });

        this->mImpl->mListeners.add<ll::event::ExecutingCommandEvent>("ExecutingCommand", [this](ll::event::ExecutingCommandEvent& event) -> void {
            auto const& context = event.commandContext();
            if (context.mOrigin == nullptr)
                return;

            Actor* entity = context.mOrigin->getEntity();
            if (entity == nullptr || !entity->isType(ActorType::Player))
                return;

            this->record(static_cast<Player&>(*entity), StatisticType::commandsExecuted, 1);
        });

        this->mImpl->mListeners.add<ll::event::ServerLevelTickEvent>("ServerLevelTick", [this](ll::event::ServerLevelTickEvent& event) -> void {
            event.level().forEachPlayer([this](Player& player) -> bool {
                if (!player.isSimulatedPlayer())
                    this->updateMovement(player);

                return true;
            });
        });
    }

    void StatisticsPlugin::unlistenEvent() {
        this->mImpl->mListeners.clear();

        this->mImpl->WriteDatabaseTaskRunning.store(false, std::memory_order_release);

        this->mImpl->mTimerManager->cancelAndWaitAll();
        {
            std::lock_guard lock(this->mImpl->mStateMutex);
            this->mImpl->mOnlineTime.clear();
            this->mImpl->mMovement.clear();
        }
    }

    ll::Expected<void> StatisticsPlugin::setExecutor(const ll::coro::Executor& executor) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(StatisticsPluginErrorCode::Invalid));

        this->mImpl->mTimerManager->setExecutor(executor);

        return {};
    }

    ll::Expected<std::string> StatisticsPlugin::getStatisticName(StatisticType type) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(StatisticsPluginErrorCode::Invalid));

        return std::string(magic_enum::enum_name(toStatisticsColumn(type)));
    }

    ll::Expected<std::string> StatisticsPlugin::getPlayerInfo(const std::string& uuid) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(StatisticsPluginErrorCode::Invalid));

        return this->mImpl->language->get<std::string>(uuid, LanguageCol::name, std::string("Unknown"));
    }

    std::vector<std::pair<std::string, int>> StatisticsPlugin::rank(
        std::vector<std::pair<std::string, int>> data,
        int limit
    ) {
        std::ranges::sort(data, [](const auto& a, const auto& b) {
            return a.second != b.second ? a.second > b.second : a.first < b.first;
        });

        if (limit > 0 && static_cast<int>(data.size()) > limit)
            data.resize(static_cast<std::size_t>(limit));

        return data;
    }

    ll::Expected<std::vector<std::pair<std::string, int>>> StatisticsPlugin::getRankingList(StatisticType type, int limit) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(StatisticsPluginErrorCode::Invalid));

        return this->getStatistics(type, -1)
            .transform([limit](std::vector<std::pair<std::string, int>> data) -> std::vector<std::pair<std::string, int>> {
                return StatisticsPlugin::rank(std::move(data), limit);
            });
    }

    ll::Expected<std::vector<std::pair<std::string, int>>> StatisticsPlugin::getStatistics(StatisticType type, int limit) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(StatisticsPluginErrorCode::Invalid));

        StatisticsCol column = toStatisticsColumn(type);
        std::string columnName(magic_enum::enum_name(column));

        std::unordered_map<std::string, int> cached;
        {
            std::lock_guard lock(this->mImpl->mCacheMutex);
            this->mImpl->refreshCacheLocked();
            for (auto const& [uuid, columns] : this->mImpl->mCache) {
                if (auto it = columns.find(column); it != columns.end())
                    cached.emplace(uuid, it->second.value);
            }
        }

        auto rows = this->mImpl->statistics->getRows();
        if (!rows.has_value())
            return ll::Unexpected(rows.error());

        std::vector<std::string> keys;
        std::unordered_map<std::string, int> stored;
        std::unordered_set<std::string> seen;
        keys.reserve(rows->size() + cached.size());
        stored.reserve(rows->size());
        seen.reserve(rows->size() + cached.size());

        for (auto const& [uuid, row] : *rows) {
            auto it = row.find(columnName);
            stored.emplace(uuid, it == row.end() ? 0 : SystemUtils::toInt(it->second, 0));
            if (seen.emplace(uuid).second)
                keys.push_back(uuid);
        }

        for (auto const& entry : cached) {
            if (seen.emplace(entry.first).second)
                keys.push_back(entry.first);
        }

        if (limit > 0 && keys.size() > static_cast<std::size_t>(limit))
            keys.resize(static_cast<std::size_t>(limit));

        std::vector<std::pair<std::string, int>> out;
        out.reserve(keys.size());
        for (auto const& key : keys) {
            if (auto it = cached.find(key); it != cached.end()) {
                out.emplace_back(key, it->second);
                continue;
            }

            auto storedIt = stored.find(key);
            out.emplace_back(key, storedIt == stored.end() ? 0 : storedIt->second);
        }

        return out;
    }

    ll::Expected<int> StatisticsPlugin::getStatistic(const std::string& uuid, StatisticType type) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(StatisticsPluginErrorCode::Invalid));

        StatisticsCol column = toStatisticsColumn(type);
        {
            std::lock_guard lock(this->mImpl->mCacheMutex);
            this->mImpl->refreshCacheLocked();
            if (auto it = this->mImpl->mCache.find(uuid); it != this->mImpl->mCache.end()) {
                if (auto columnIt = it->second.find(column); columnIt != it->second.end())
                    return columnIt->second.value;
            }
        }

        return this->mImpl->statistics->get<int>(uuid, column, 0)
            .transform([this, &uuid, column](int result) -> int {
                std::lock_guard lock(this->mImpl->mCacheMutex);
                auto& columns = this->mImpl->mCache[uuid];
                auto it = columns.try_emplace(column, CachedValue{ result, false }).first;

                return it->second.value;
            });
    }

    ll::Expected<int> StatisticsPlugin::getStatistic(Player& player, StatisticType type) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(StatisticsPluginErrorCode::Invalid));

        return this->getStatistic(player.getUuid().asString(), type);
    }

    ll::Expected<void> StatisticsPlugin::addStatisticUuid(const std::string& uuid, StatisticType type, int value) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(StatisticsPluginErrorCode::Invalid));

        if (value == 0)
            return {};

        StatisticsCol column = toStatisticsColumn(type);
        {
            std::lock_guard lock(this->mImpl->mCacheMutex);
            this->mImpl->refreshCacheLocked();
            if (auto it = this->mImpl->mCache.find(uuid); it != this->mImpl->mCache.end()) {
                if (auto columnIt = it->second.find(column); columnIt != it->second.end()) {
                    columnIt->second.value = saturatingAdd(columnIt->second.value, value);
                    columnIt->second.dirty = true;
                    return {};
                }
            }
        }

        return this->mImpl->statistics->get<int>(uuid, column, 0)
            .transform([this, &uuid, column, value](int result) -> void {
                std::lock_guard lock(this->mImpl->mCacheMutex);
                auto& columns = this->mImpl->mCache[uuid];
                auto [it, inserted] = columns.try_emplace(column, CachedValue{ saturatingAdd(result, value), true });
                if (!inserted) {
                    it->second.value = saturatingAdd(it->second.value, value);
                    it->second.dirty = true;
                }
            });
    }

    ll::Expected<void> StatisticsPlugin::addStatistic(Player& player, StatisticType type, int value) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(StatisticsPluginErrorCode::Invalid));

        return this->addStatisticUuid(player.getUuid().asString(), type, value);
    }

    bool StatisticsPlugin::isValid() {
        return this->mImpl->mLoaded.load(std::memory_order_acquire);
    }

    int StatisticsPlugin::getRankingPlayerCount() {
        return this->mImpl->options.RankingPlayerCount;
    }

    std::string StatisticsPlugin::getName() {
        return "StatisticsPlugin";
    }

    modules::ModulePriority StatisticsPlugin::getPriority() {
        return modules::ModulePriority::High;
    }

    ll::Expected<bool> StatisticsPlugin::load() {
        if (!ServiceProvider::getInstance().getService<ReadOnlyWrapper<Config::C_Config>>("Config")->get().ServerConfig.Plugins.Statistics.ModuleEnabled)
            return false;

        auto mDataPath = std::filesystem::path(ServiceProvider::getInstance().getService<std::string>("DataPath")->data());

        auto localDb = BlockRepository::open((mDataPath / "statistics.db").string(), 4);
        if (!localDb)
            return ll::makeStringError(localDb.error().message());
        this->mImpl->db = std::move(localDb.value());
        this->mImpl->db2 = ServiceProvider::getInstance().getService<BlockRepository>("SettingsDB");
        this->mImpl->logger = ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA");
        this->mImpl->options = ServiceProvider::getInstance().getService<ReadOnlyWrapper<Config::C_Config>>("Config")->get().ServerConfig.Plugins.Statistics;
        this->mImpl->mGuiPath = (std::filesystem::path(ServiceProvider::getInstance().getService<std::string>("GuiPath")->data()) / "statistics.lcui").string();
        this->mImpl->mLoaded.store(true, std::memory_order_release);

        return true;
    }

    ll::Expected<bool> StatisticsPlugin::unload() {
        if (!this->mImpl->options.ModuleEnabled)
            return false;

        if (this->mImpl->mRegistered.load(std::memory_order_acquire)) {
            this->unlistenEvent();
            this->mImpl->mRegistered.store(false, std::memory_order_release);
        } else {
            this->mImpl->WriteDatabaseTaskRunning.store(false, std::memory_order_release);
            this->mImpl->mTimerManager->cancelAndWaitAll();
        }

        this->flushDatabase();

        this->mImpl->mLoaded.store(false, std::memory_order_release);
        this->mImpl->statistics.reset();
        this->mImpl->language.reset();
        this->mImpl->db2.reset();
        this->mImpl->db.reset();
        this->mImpl->logger.reset();
        this->mImpl->options = {};
        {
            std::lock_guard lock(this->mImpl->mCacheMutex);
            this->mImpl->mCache.clear();
            this->mImpl->mCacheRevision = 0;
        }

        return true;
    }

    ll::Expected<bool> StatisticsPlugin::registry() {
        if (!this->mImpl->options.ModuleEnabled)
            return false;

        auto language = LanguageTable::open(*this->mImpl->db2, "Language");
        if (!language.has_value())
            return ll::Unexpected(language.error());
        this->mImpl->language.emplace(std::move(language.value()));

        return StatisticsTable::open(*this->mImpl->db, "Statistics")
            .and_then([this](StatisticsTable table) -> ll::Expected<void> {
                this->mImpl->statistics.emplace(std::move(table));

                return this->registeryUI();
            }).transform([this]() -> bool {
            this->registeryCommand();
            this->listenEvent();

            this->mImpl->mRegistered.store(true, std::memory_order_release);

            return true;
        });
    }

    ll::Expected<bool> StatisticsPlugin::unregistry() {
        if (!this->mImpl->options.ModuleEnabled)
            return false;

        this->unlistenEvent();
        this->flushDatabase();
        this->mImpl->mRegistered.store(false, std::memory_order_release);

        return this->getDatabase()->exec("VACUUM;")
            .transform([]() -> bool { return true; });
    }
}
