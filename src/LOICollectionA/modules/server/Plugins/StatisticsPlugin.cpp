#include <algorithm>
#include <atomic>
#include <mutex>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <filesystem>
#include <unordered_map>

#include <fmt/format.h>
#include <magic_enum/magic_enum.hpp>

#include <ll/api/io/Logger.h>
#include <ll/api/io/LoggerRegistry.h>
#include <ll/api/service/Bedrock.h>
#include <ll/api/command/Command.h>
#include <ll/api/command/CommandHandle.h>
#include <ll/api/command/CommandRegistrar.h>
#include <ll/api/base/Containers.h>

#include <ll/api/thread/ThreadPoolExecutor.h>

#include <ll/api/event/EventBus.h>
#include <ll/api/event/ListenerBase.h>
#include <ll/api/event/entity/MobDieEvent.h>
#include <ll/api/event/player/PlayerConnectEvent.h>
#include <ll/api/event/player/PlayerRespawnEvent.h>
#include <ll/api/event/player/PlayerPlaceBlockEvent.h>
#include <ll/api/event/player/PlayerDisconnectEvent.h>
#include <ll/api/event/player/PlayerDestroyBlockEvent.h>

#include <mc/server/commands/CommandOrigin.h>
#include <mc/server/commands/CommandOutput.h>
#include <mc/server/commands/CommandSelector.h>
#include <mc/server/commands/CommandPermissionLevel.h>
#include <mc/server/commands/CommandOutputMessageType.h>

#include <mc/world/level/Level.h>
#include <mc/world/actor/player/Player.h>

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
#include "LOICollectionA/base/ServiceProvider.h"

#include "LOICollectionA/ConfigPlugin.h"

#include "LOICollectionA/include/server/Plugins/StatisticsPlugin.h"

using I18nUtilsTools::tr;

namespace LOICollection::server::Plugins::detail {
    StatisticsCol toStatisticsColumn(StatisticType type) {
        switch (type) {
            case StatisticType::onlinetime: return StatisticsCol::onlinetime;
            case StatisticType::kills: return StatisticsCol::kill;
            case StatisticType::deaths: return StatisticsCol::death;
            case StatisticType::place: return StatisticsCol::place;
            case StatisticType::destroy: return StatisticsCol::destroy;
            case StatisticType::respawn: return StatisticsCol::respawn;
            case StatisticType::join: return StatisticsCol::joins;
        }

        return StatisticsCol::onlinetime;
    }
}

namespace LOICollection::server::Plugins {
    using namespace detail;

    struct StatisticsPlugin::operation {
        StatisticType Type;
    };

    struct StatisticsPlugin::Impl {
        std::unordered_map<std::string, std::string> mOnilneTime;

        std::mutex mCacheMutex;
        std::unordered_map<std::string, std::unordered_map<std::string, int>> mCache;

        std::atomic<bool> mRegistered{ false };

        Config::C_Statistics options;

        std::shared_ptr<BlockRepository> db;
        std::shared_ptr<BlockRepository> db2;
        std::optional<StatisticsTable> statistics;
        std::optional<LanguageTable> language;
        std::shared_ptr<ll::io::Logger> logger;

        std::string mGuiPath;

        std::unordered_map<std::string, ll::event::ListenerPtr> mListeners;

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

    void StatisticsPlugin::startWirteDatabaseTask() {
        this->mImpl->mTimerManager->loopSchedule("WirteDatabaseTask", std::chrono::minutes(this->mImpl->options.RefreshIntervalInMinutes), [this]() -> void {
            if (!this->mImpl->WriteDatabaseTaskRunning.load(std::memory_order_acquire))
                return;
            
            std::unordered_map<std::string, std::unordered_map<std::string, int>> snapshot;
            {
                std::lock_guard lock(this->mImpl->mCacheMutex);
                if (this->mImpl->mCache.empty())
                    return;

                snapshot = this->mImpl->mCache;
            }

            auto transaction = this->mImpl->statistics->tx();
            if (!transaction.has_value()) {
                modules::defaultErrorHandler<StatisticsPlugin>(transaction.error());

                return;
            }

            auto& batch = transaction.value();

            for (const auto& it : snapshot) {
                for (const auto& it2 : it.second) {
                    auto column = magic_enum::enum_cast<StatisticsCol>(it2.first);
                    if (!column.has_value())
                        continue;

                    auto result = batch.set(it.first, *column, it2.second);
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
            for (const auto& [uuid, columns] : snapshot) {
                auto it = this->mImpl->mCache.find(uuid);
                if (it == this->mImpl->mCache.end())
                    continue;

                for (const auto& [table, value] : columns) {
                    auto column = it->second.find(table);
                    if (column != it->second.end() && column->second == value)
                        it->second.erase(column);
                }

                if (it->second.empty())
                    this->mImpl->mCache.erase(it);
            }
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

                    for (auto type : magic_enum::enum_entries<StatisticType>()) {
                        auto name = this->getStatisticName(type.first);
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

        this->startWirteDatabaseTask();

        ll::event::EventBus& eventBus = ll::event::EventBus::getInstance();
        this->mImpl->mListeners.emplace("PlayerConnect", eventBus.emplaceListener<ll::event::PlayerConnectEvent>([this, option = this->mImpl->options.DatabaseInfo](ll::event::PlayerConnectEvent& event) mutable -> void {
            if (event.self().isSimulatedPlayer())
                return;
            
            if (option.OnlineTime)
                this->mImpl->mOnilneTime.emplace(event.self().getUuid().asString(), SystemUtils::getNowTime());
            
            if (option.Join)
                this->addStatistic(event.self(), StatisticType::join, 1).or_else(modules::defaultErrorHandler<StatisticsPlugin>);
        }));

        this->mImpl->mListeners.emplace("PlayerDisconnect", eventBus.emplaceListener<ll::event::PlayerDisconnectEvent>([this, option = this->mImpl->options.DatabaseInfo](ll::event::PlayerDisconnectEvent& event) mutable -> void {
            if (event.self().isSimulatedPlayer())
                return;
            
            std::string mUuid = event.self().getUuid().asString();
            
            if (option.OnlineTime) {
                int mOnlineTime = SystemUtils::toInt(
                    SystemUtils::getTimeSpan(SystemUtils::getNowTime(), this->mImpl->mOnilneTime[mUuid], "0")
                );

                this->addStatistic(event.self(), StatisticType::onlinetime, mOnlineTime).or_else(modules::defaultErrorHandler<StatisticsPlugin>);

                this->mImpl->mOnilneTime.erase(mUuid);
            }
        }));

        this->mImpl->mListeners.emplace("MobDie", eventBus.emplaceListener<ll::event::MobDieEvent>([this, option = this->mImpl->options.DatabaseInfo](ll::event::MobDieEvent& event) mutable -> void {
            if (option.Kill) {
                Actor* mSource = ll::service::getLevel()->fetchEntity(
                    event.source().isChildEntitySource() ? event.source().getEntityUniqueID() : event.source().getDamagingEntityUniqueID(), false
                );

                if (mSource && mSource->isPlayer() && event.self().isPlayer())
                    this->addStatistic(*static_cast<Player*>(mSource), StatisticType::kills, 1).or_else(modules::defaultErrorHandler<StatisticsPlugin>);
            }

            if (event.self().isPlayer() && option.Death)
                this->addStatistic(static_cast<Player&>(event.self()), StatisticType::deaths, 1).or_else(modules::defaultErrorHandler<StatisticsPlugin>);
        }));

        this->mImpl->mListeners.emplace("PlayerPlaceBlock", eventBus.emplaceListener<ll::event::PlayerPlacedBlockEvent>([this, option = this->mImpl->options.DatabaseInfo](ll::event::PlayerPlacedBlockEvent& event) mutable -> void {
            if (event.self().isSimulatedPlayer())
                return;
            
            if (option.Place)
                this->addStatistic(event.self(), StatisticType::place, 1).or_else(modules::defaultErrorHandler<StatisticsPlugin>);
        }));

        this->mImpl->mListeners.emplace("PlayerDestroyBlock", eventBus.emplaceListener<ll::event::PlayerDestroyBlockEvent>([this, option = this->mImpl->options.DatabaseInfo](ll::event::PlayerDestroyBlockEvent& event) mutable -> void {
            if (event.self().isSimulatedPlayer())
                return;
            
            if (option.Destroy)
                this->addStatistic(event.self(), StatisticType::destroy, 1).or_else(modules::defaultErrorHandler<StatisticsPlugin>);
        }));

        this->mImpl->mListeners.emplace("PlayerRespawn", eventBus.emplaceListener<ll::event::PlayerRespawnEvent>([this, option = this->mImpl->options.DatabaseInfo](ll::event::PlayerRespawnEvent& event) mutable -> void {
            if (event.self().isSimulatedPlayer())
                return;
            
            if (option.Respawn)
                this->addStatistic(event.self(), StatisticType::respawn, 1).or_else(modules::defaultErrorHandler<StatisticsPlugin>);
        }));
    }

    void StatisticsPlugin::unlistenEvent() {
        ll::event::EventBus& eventBus = ll::event::EventBus::getInstance();
        for (auto& listener : this->mImpl->mListeners)
            eventBus.removeListener(listener.second);

        this->mImpl->mListeners.clear();

        this->mImpl->WriteDatabaseTaskRunning.store(false, std::memory_order_release);

        this->mImpl->mTimerManager->cancelAll();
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

        switch (type) {
            case StatisticType::onlinetime: return "onlinetime";
            case StatisticType::kills: return "kill";
            case StatisticType::deaths: return "death";
            case StatisticType::place: return "place";
            case StatisticType::destroy: return "destroy";
            case StatisticType::respawn: return "respawn";
            case StatisticType::join: return "joins";
        }

        return "Unknown";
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
            return a.second > b.second;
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

        return this->getStatisticName(type)
            .and_then([this, type, limit](const std::string& table) -> ll::Expected<std::vector<std::pair<std::string, int>>> {
                if (table.empty())
                    return std::vector<std::pair<std::string, int>>{};

                std::unordered_map<std::string, int> cached;
                {
                    std::lock_guard lock(this->mImpl->mCacheMutex);
                    for (const auto& [uuid, columns] : this->mImpl->mCache) {
                        auto it = columns.find(table);
                        if (it != columns.end())
                            cached.emplace(uuid, it->second);
                    }
                }

                auto rows = this->mImpl->statistics->getRows();
                if (!rows.has_value())
                    return ll::Unexpected(rows.error());

                std::vector<std::string> keys;
                std::unordered_map<std::string, int> stored;
                keys.reserve(rows->size() + cached.size());
                stored.reserve(rows->size());

                for (const auto& [uuid, row] : *rows) {
                    auto it = row.find(table);
                    stored.emplace(uuid, it == row.end() ? 0 : SystemUtils::toInt(it->second, 0));
                    keys.push_back(uuid);
                }

                for (const auto& entry : cached) {
                    if (std::find(keys.begin(), keys.end(), entry.first) == keys.end())
                        keys.push_back(entry.first);
                }

                if (limit > 0 && keys.size() > static_cast<std::size_t>(limit))
                    keys.resize(static_cast<std::size_t>(limit));

                std::vector<std::pair<std::string, int>> out;
                out.reserve(keys.size());
                for (const auto& key : keys) {
                    auto it = cached.find(key);
                    if (it != cached.end()) {
                        out.emplace_back(key, it->second);
                        continue;
                    }

                    auto storedIt = stored.find(key);
                    out.emplace_back(key, storedIt == stored.end() ? 0 : storedIt->second);
                }

                return out;
            });
    }

    ll::Expected<int> StatisticsPlugin::getStatistic(const std::string& uuid, StatisticType type) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(StatisticsPluginErrorCode::Invalid));

        return this->getStatisticName(type)
            .and_then([this, type, uuid](const std::string& table) -> ll::Expected<int> {
                if (table.empty())
                    return 0;

                {
                    std::lock_guard lock(this->mImpl->mCacheMutex);
                    auto it = this->mImpl->mCache.find(uuid);
                    if (it != this->mImpl->mCache.end()) {
                        auto column = it->second.find(table);
                        if (column != it->second.end())
                            return column->second;
                    }
                }

                return this->mImpl->statistics->get<int>(uuid, toStatisticsColumn(type), 0)
                    .transform([this, uuid, table](int result) -> int {
                        std::lock_guard lock(this->mImpl->mCacheMutex);
                        auto& columns = this->mImpl->mCache[uuid];
                        auto it = columns.try_emplace(table, result).first;

                        return it->second;
                    });
            });
    }

    ll::Expected<int> StatisticsPlugin::getStatistic(Player& player, StatisticType type) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(StatisticsPluginErrorCode::Invalid));

        return this->getStatistic(player.getUuid().asString(), type);
    }

    ll::Expected<void> StatisticsPlugin::addStatistic(Player& player, StatisticType type, int value) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(StatisticsPluginErrorCode::Invalid));

        std::string uuid = player.getUuid().asString();
        
        return this->getStatisticName(type)
            .and_then([this, type, value, uuid](const std::string& table) -> ll::Expected<void> {
                if (table.empty())
                    return {};

                {
                    std::lock_guard lock(this->mImpl->mCacheMutex);
                    auto& columns = this->mImpl->mCache[uuid];
                    if (auto it = columns.find(table); it != columns.end()) {
                        it->second += value;
                        return {};
                    }
                }

                return this->mImpl->statistics->get<int>(uuid, toStatisticsColumn(type), 0)
                    .transform([this, value, uuid, table](int result) -> void {
                        std::lock_guard lock(this->mImpl->mCacheMutex);
                        auto& columns = this->mImpl->mCache[uuid];
                        auto [it, inserted] = columns.try_emplace(table, result + value);
                        if (!inserted)
                            it->second += value;
                    });
            });
    }

    bool StatisticsPlugin::isValid() {
        return this->getLogger() != nullptr && this->mImpl->statistics.has_value() && this->mImpl->language.has_value();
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

        return true;
    }

    ll::Expected<bool> StatisticsPlugin::unload() {
        if (!this->mImpl->options.ModuleEnabled)
            return false;

        this->mImpl->db.reset();
        this->mImpl->db2.reset();
        this->mImpl->statistics.reset();
        this->mImpl->language.reset();
        this->mImpl->logger.reset();
        this->mImpl->options = {};

        if (this->mImpl->mRegistered.load(std::memory_order_acquire))
            this->unlistenEvent();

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

        return this->getDatabase()->exec("VACUUM;")
            .transform([this]() -> bool {
                this->mImpl->mRegistered.store(false, std::memory_order_release);

                return true;
            });
    }
}
