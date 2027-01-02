#include <atomic>
#include <cstdint>
#include <mutex>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <ranges>
#include <filesystem>
#include <unordered_map>

#include <fmt/core.h>

#include <ll/api/Expected.h>
#include <ll/api/io/Logger.h>
#include <ll/api/io/LoggerRegistry.h>
#include <ll/api/ui/base/ScreenSession.h>
#include <ll/api/service/Bedrock.h>
#include <ll/api/command/Command.h>
#include <ll/api/command/CommandHandle.h>
#include <ll/api/command/CommandRegistrar.h>
#include <ll/api/command/EnumName.h>
#include <ll/api/event/EventBus.h>
#include <ll/api/event/ListenerBase.h>
#include <ll/api/event/player/PlayerChatEvent.h>

#include <mc/deps/core/string/HashedString.h>

#include <mc/world/level/Level.h>
#include <mc/world/actor/ActorDefinitionIdentifier.h>
#include <mc/world/actor/player/Player.h>

#include <mc/server/commands/CommandOrigin.h>
#include <mc/server/commands/CommandOutput.h>
#include <mc/server/commands/CommandSelector.h>
#include <mc/server/commands/CommandPermissionLevel.h>
#include <mc/server/commands/CommandOutputMessageType.h>

#include "LOICollectionA/frontend/AST.h"

#include "LOICollectionA/include/form/GUIManager.h"

#include "LOICollectionA/include/CallbackUtils.h"
#include "LOICollectionA/include/server/Plugins/LanguagePlugin.h"

#include "LOICollectionA/include/server/Events/modules/MuteEvent.h"

#include "LOICollectionA/utils/I18nUtils.h"
#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/data/sqlite/block/BlockRepository.h"
#include "LOICollectionA/include/server/Plugins/types/mute/MuteSchema.h"

#include "LOICollectionA/base/Wrapper.h"
#include "LOICollectionA/base/ServiceProvider.h"

#include "LOICollectionA/ConfigPlugin.h"

#include "LOICollectionA/include/server/Plugins/MutePlugin.h"

using I18nUtilsTools::tr;

namespace LOICollection::server::Plugins {
    using LOICollection::data::FindMode;

    enum class MuteObject;

    constexpr inline auto MuteObjectName = ll::command::enum_name_v<MuteObject>;

    struct MutePlugin::operation {
        ll::command::SoftEnum<MuteObject> Object;

        CommandSelector<Player> Target;
        
        std::string Cause;
        int Time = 0;
        int Limit = 100;
    };

    struct MutePlugin::Impl {
        struct MuteEntry {
            std::string id;
            std::unordered_map<std::string, std::string> data;
        };

        struct MuteSnapshot {
            std::uint64_t revision = 0;
            std::unordered_map<std::string, MuteEntry> byUuid;
        };

        std::atomic<bool> mRegistered{ false };
        std::atomic<bool> mLoaded{ false };

        std::mutex mSnapshotMutex;
        std::shared_ptr<MuteSnapshot const> mSnapshot;
        std::atomic<bool> ModuleEnabled{ false };

        std::shared_ptr<BlockRepository> db;
        std::optional<MuteTable> mute;
        std::shared_ptr<ll::io::Logger> logger;

        std::string mGuiPath;
        
        ll::event::ListenerPtr PlayerChatEventListener;
        ll::event::ListenerPtr MuteAddEventListener;
        ll::event::ListenerPtr MuteRemoveEventListener;

        ll::Expected<std::shared_ptr<MuteSnapshot const>> snapshot() {
            if (!this->mute.has_value())
                return ll::makeStringError("mute table is not available");

            auto revision = LOICollection::data::typedTableRevision();
            {
                std::lock_guard lock(this->mSnapshotMutex);
                if (this->mSnapshot && this->mSnapshot->revision == revision)
                    return this->mSnapshot;
            }

            for (int attempt = 0; attempt < 3; ++attempt) {
                revision = LOICollection::data::typedTableRevision();
                auto rows = this->mute->getRows();
                if (!rows.has_value())
                    return ll::Unexpected(rows.error());

                if (LOICollection::data::typedTableRevision() != revision)
                    continue;

                auto snapshot = std::make_shared<MuteSnapshot>();
                snapshot->revision = revision;
                for (auto const& [id, data] : *rows) {
                    auto it = data.find("data");
                    if (it == data.end() || it->second.empty())
                        continue;

                    snapshot->byUuid.try_emplace(it->second, MuteEntry{ id, data });
                }

                std::shared_ptr<MuteSnapshot const> result = snapshot;
                {
                    std::lock_guard lock(this->mSnapshotMutex);
                    this->mSnapshot = result;
                }
                return result;
            }

            return ll::makeStringError("mute table changed while reading");
        }
    };

    MutePlugin::MutePlugin() : mImpl(std::make_unique<Impl>()) {};
    MutePlugin::~MutePlugin() = default;

    std::shared_ptr<MutePlugin> MutePlugin::getShared() {
        static auto instance = std::shared_ptr<MutePlugin>(new MutePlugin());
        return instance;
    }

    std::error_code MutePlugin::makeErrorCode(MutePluginErrorCode e) {
        static MutePluginErrorCategory cat;
        return std::error_code{ static_cast<int>(e), cat };
    }
    
    std::shared_ptr<BlockRepository> MutePlugin::getDatabase() {
        return this->mImpl->db;
    }

    std::shared_ptr<ll::io::Logger> MutePlugin::getLogger() {
        return this->mImpl->logger;
    }

    void MutePlugin::registeryCommand() {
        this->getMutes()
            .transform([](std::vector<std::string> mutes) -> void {
                ll::command::CommandRegistrar::getInstance(false).tryRegisterSoftEnum(MuteObjectName, std::move(mutes));
            })
            .or_else(modules::defaultErrorHandler<MutePlugin>);

        ll::command::CommandHandle& command = ll::command::CommandRegistrar::getInstance(false)
            .getOrCreateCommand("mute", tr({}, "commands.mute.description"), CommandPermissionLevel::GameDirectors, CommandFlagValue::NotCheat | CommandFlagValue::Async);
        command.overload<operation>().text("add").required("Target").optional("Cause").optional("Time").execute(
            [this](CommandOrigin const& origin, CommandOutput& output, operation const& param) -> void {
                CommandSelectorResults<Player> results = param.Target.results(origin);
                if (results.empty())
                    return output.error(tr(origin.getLocaleCode(), "commands.generic.target"));

                for (Player*& pl : results) {
                    bool exists = false;

                    auto result = this->isMute(*pl);
                    if (!result.has_value()) {
                        if (!result.error().isA<ll::ErrorCodeError>() || result.error().as<ll::ErrorCodeError>().ec != makeErrorCode(MutePluginErrorCode::PermissionDenied)) {
                            modules::defaultErrorHandler<MutePlugin>(result.error());
                            return;
                        }

                        exists = true;
                    }

                    if (exists || pl->getCommandPermissionLevel() >= CommandPermissionLevel::GameDirectors || pl->isSimulatedPlayer()) {
                        output.error(fmt::runtime(tr(origin.getLocaleCode(), "commands.mute.error.add")), pl->getRealName());
                        continue;
                    }

                    this->addMute(*pl, param.Cause, param.Time).or_else(modules::defaultErrorHandler<MutePlugin>);

                    output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.mute.success.add")), pl->getRealName());
                }
            });
        command.overload<operation>().text("remove").text("target").required("Target").execute(
            [this](CommandOrigin const& origin, CommandOutput& output, operation const& param) -> void {
                CommandSelectorResults<Player> results = param.Target.results(origin);
                if (results.empty())
                    return output.error(tr(origin.getLocaleCode(), "commands.generic.target"));
                
                for (Player*& pl : results) {
                    bool exists = false;

                    auto result = this->isMute(*pl);
                    if (!result.has_value()) {
                        if (!result.error().isA<ll::ErrorCodeError>() || result.error().as<ll::ErrorCodeError>().ec != makeErrorCode(MutePluginErrorCode::PermissionDenied)) {
                            modules::defaultErrorHandler<MutePlugin>(result.error());
                            return;
                        }

                        exists = true;
                    }

                    if (!exists) {
                        output.error(fmt::runtime(tr(origin.getLocaleCode(), "commands.mute.error.remove")), pl->getRealName());
                        continue;
                    }

                    this->delMute(*pl)
                        .or_else([](ll::Error e) -> ll::Expected<void> {
                            if (e.isA<ll::ErrorCodeError>() && e.as<ll::ErrorCodeError>().ec == makeErrorCode(MutePluginErrorCode::NotFound))
                                return {};

                            return ll::Unexpected(e);
                        })
                        .or_else(modules::defaultErrorHandler<MutePlugin>);

                    output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.mute.success.remove")), pl->getRealName());
                }
            });
        command.overload<operation>().text("remove").text("id").required("Object").execute(
            [this](CommandOrigin const& origin, CommandOutput& output, operation const& param) -> void {
                this->hasMute(param.Object)
                    .and_then([this, &output, &origin, target = param.Object](bool exists) -> ll::Expected<void> {
                        if (!exists) {
                            output.error(tr(origin.getLocaleCode(), "commands.mute.error.remove"));
                            return {};
                        }

                        return this->delMute(target).transform([&output, &origin, target]() -> void { 
                            output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.mute.success.remove")), target);
                        });
                    })
                    .or_else([](ll::Error e) -> ll::Expected<void> {
                        if (e.isA<ll::ErrorCodeError>() && e.as<ll::ErrorCodeError>().ec == makeErrorCode(MutePluginErrorCode::NotFound))
                            return {};

                        return ll::Unexpected(e);
                    })
                    .or_else(modules::defaultErrorHandler<MutePlugin>);
            });
        command.overload<operation>().text("info").required("Object").execute(
            [this](CommandOrigin const& origin, CommandOutput& output, operation const& param) -> void {
                this->mImpl->mute->getRow(param.Object)
                    .transform([&output, &origin, target = param.Object](std::unordered_map<std::string, std::string> data) -> void {
                        if (data.empty()) {
                            output.error(tr(origin.getLocaleCode(), "commands.mute.error.info"));
                            return;
                        }

                        output.success(tr(origin.getLocaleCode(), "commands.mute.success.info"));
                        for (auto& pair : data) {
                            output.success("{0}: {1}", pair.first, pair.second);
                        }
                    })
                    .or_else(modules::defaultErrorHandler<MutePlugin>);
            });
        command.overload<operation>().text("list").optional("Limit").execute(
            [this](CommandOrigin const& origin, CommandOutput& output, operation const& param) -> void {
                this->getMutes(param.Limit)
                    .transform([&output, &origin, limit = param.Limit](std::vector<std::string> mutes) -> void {
                        if (mutes.empty())
                            return output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.mute.success.list")), limit, "None");

                        output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.mute.success.list")), limit, fmt::join(mutes, ", "));
                    })
                    .or_else(modules::defaultErrorHandler<MutePlugin>);
            });
        command.overload().text("gui").execute([](CommandOrigin const& origin, CommandOutput& output) -> void {
            Actor* entity = origin.getEntity();
            if (entity == nullptr || !entity->isType(ActorType::Player))
                return output.error(tr(origin.getLocaleCode(), "commands.generic.target"));
            Player& player = *static_cast<Player*>(entity);
            
            form::GUIManager::getInstance().open("mute", "mute.open", form::GUIManagerType::CustomForm, player)
                .or_else(modules::defaultErrorHandler<MutePlugin>);

            output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.generic.ui")), player.getRealName());
        });
        command.overload().text("reload").execute([this](CommandOrigin const& origin, CommandOutput& output) -> void {
            output.success(tr(origin.getLocaleCode(), "commands.generic.reload"));
            
            form::GUIManager::getInstance().load("mute", this->mImpl->mGuiPath)
                .transform([&origin, &output]() -> void {
                    output.success(tr(origin.getLocaleCode(), "commands.generic.reload.success"));
                })
                .or_else(modules::defaultErrorHandler<MutePlugin>);
        });
    }

    ll::Expected<void> MutePlugin::registeryUI() {
        return form::GUIManager::getInstance().load("mute", this->mImpl->mGuiPath)
            .transform([this]() -> void {
                form::GUIManager::getInstance().registerValue("mute.players", [](Player&) -> frontend::ArrayRef {
                    auto values = std::make_shared<frontend::ArrayValue>();

                    ll::service::getLevel()->forEachPlayer([&values](Player& target) -> bool {
                        if (!target.isSimulatedPlayer())
                            values->elements.emplace_back(target.getRealName());

                        return true;
                    });

                    return values;
                });

                form::GUIManager::getInstance().registerValue("mute.mutes", [this](Player&) -> ll::Expected<frontend::ArrayRef> {
                    return this->getMutes()
                        .transform([](const std::vector<std::string>& mutes) -> frontend::ArrayRef {
                            auto values = std::make_shared<frontend::ArrayValue>();
                            values->elements = mutes
                                | std::ranges::to<std::vector<frontend::TypedValue>>();

                            return values;
                        });
                });

                form::GUIManager::getInstance().registerRequest("mute.info", [this](frontend::ArrayRef args, Player& player) -> ll::Expected<frontend::ArrayRef> {
                    if (args->elements.size() != 1 || !std::holds_alternative<std::string>(args->elements[0]))
                        return ll::makeStringError("mute.info: must take exactly one string parameter");

                    auto id = std::get<std::string>(args->elements[0]);

                    return LanguagePlugin::getShared()->getLanguage(player)
                        .and_then([this, id](const std::string&) -> ll::Expected<frontend::ArrayRef> {
                            return this->hasMute(id)
                                .and_then([this, id](bool exists) -> ll::Expected<frontend::ArrayRef> {
                                    if (!exists) {
                                        return std::make_shared<frontend::ArrayValue>();
                                    }

                                    auto data = this->getMuteData(id);
                                    if (!data.has_value())
                                        return ll::Unexpected(data.error());

                                    auto info = std::make_shared<frontend::ArrayValue>();

                                    if (data.value().empty())
                                        return info;

                                    info->elements.emplace_back(id);
                                    info->elements.emplace_back(data.value().at("name"));
                                    info->elements.emplace_back(data.value().at("cause"));
                                    info->elements.emplace_back(SystemUtils::toFormatTime(data.value().at("subtime"), "None"));
                                    info->elements.emplace_back(SystemUtils::toFormatTime(data.value().at("time"), "None"));

                                    return info;
                                });
                        });
                });

                form::GUIManager::getInstance().registerRequest("mute.online", [](frontend::ArrayRef args, Player&) -> ll::Expected<frontend::ArrayRef> {
                    if (args->elements.size() != 1 || !std::holds_alternative<std::string>(args->elements[0]))
                        return ll::makeStringError("mute.online: must take exactly one string parameter");

                    auto values = std::make_shared<frontend::ArrayValue>();
                    values->elements.emplace_back(
                        ll::service::getLevel()->getPlayer(std::get<std::string>(args->elements[0])) != nullptr
                    );

                    return values;
                });

                form::GUIManager::getInstance().registerCallback("mute.add", [](frontend::ArrayRef args, Player& player) -> ll::Expected<void> {
                    if (args->elements.size() != 1 || !std::holds_alternative<frontend::ObjectRef>(args->elements[0]))
                        return ll::makeStringError("mute.add: must take exactly one PaginatedFormResult parameter");

                    auto result = std::get<frontend::ObjectRef>(args->elements[0]);

                    Player* target = ll::service::getLevel()->getPlayer(std::get<std::string>(result->at("selection")));
                    if (!target) {
                        return LanguagePlugin::getShared()->getLanguage(player)
                            .and_then([&player](const std::string& language) -> ll::Expected<void> {
                                player.sendMessage(tr(language, "mute.gui.error"));

                                return {};
                            });
                    }

                    return {};
                });

                form::GUIManager::getInstance().registerCallback("mute.submit", [this](frontend::ArrayRef args, Player& player) -> ll::Expected<void> {
                    if (args->elements.empty())
                        return {};

                    if (!std::ranges::all_of(args->elements, [](const auto& e) {
                        return std::holds_alternative<std::string>(e);
                    }) || args->elements.size() != 3) {
                        return ll::makeStringError("mute.submit: must take exactly three string parameters");
                    }

                    const std::string& cause = std::get<std::string>(args->elements[1]);
                    if (cause.empty()) {
                        return LanguagePlugin::getShared()->getLanguage(player)
                            .and_then([&player](const std::string& language) -> ll::Expected<void> {
                                player.sendMessage(tr(language, "generic.tips.noinput"));

                                return {};
                            });
                    }

                    Player* target = ll::service::getLevel()->getPlayer(std::get<std::string>(args->elements[0]));
                    if (!target) {
                        return LanguagePlugin::getShared()->getLanguage(player)
                            .and_then([&player](const std::string& language) -> ll::Expected<void> {
                                player.sendMessage(tr(language, "mute.gui.error"));

                                return {};
                            });
                    }

                    return this->addMute(*target, cause, SystemUtils::toInt(std::get<std::string>(args->elements[2]), 0));
                });

                form::GUIManager::getInstance().registerCallback("mute.remove", [this](frontend::ArrayRef args, Player& player) -> ll::Expected<void> {
                    if (args->elements.size() != 1 || !std::holds_alternative<frontend::ObjectRef>(args->elements[0]))
                        return ll::makeStringError("mute.remove: must take exactly one PaginatedFormResult parameter");

                    auto result = std::get<frontend::ObjectRef>(args->elements[0]);

                    if (auto closeReason = std::get_if<int>(&result->at("closeReason"));
                        closeReason && *closeReason == static_cast<int>(ll::ui::ScreenSession::Result::value_type::UserBusy))
                        return {};

                    std::string selection = std::get<std::string>(result->at("selection"));
                    if (selection.empty())
                        return {};

                    return this->hasMute(selection)
                        .and_then([&player](bool exists) -> ll::Expected<void> {
                            if (!exists) {
                                return LanguagePlugin::getShared()->getLanguage(player)
                                    .and_then([&player](const std::string& language) -> ll::Expected<void> {
                                        player.sendMessage(tr(language, "mute.gui.error"));

                                        return {};
                                    });
                            }

                            return {};
                        });
                });

                form::GUIManager::getInstance().registerCallback("mute.info.remove", [this](frontend::ArrayRef args, Player&) -> ll::Expected<void> {
                    if (args->elements.size() != 1 || !std::holds_alternative<std::string>(args->elements[0]))
                        return ll::makeStringError("mute.info.remove: must take exactly one string parameter");

                    return this->delMute(std::get<std::string>(args->elements[0]))
                        .or_else([](ll::Error e) -> ll::Expected<void> {
                            if (e.isA<ll::ErrorCodeError>() && e.as<ll::ErrorCodeError>().ec == makeErrorCode(MutePluginErrorCode::NotFound))
                                return {};

                            return ll::Unexpected(e);
                        });
                });
            });
    }

    void MutePlugin::listenEvent() {
        ll::event::EventBus& eventBus = ll::event::EventBus::getInstance();
        this->mImpl->PlayerChatEventListener = eventBus.emplaceListener<ll::event::PlayerChatEvent>([this](ll::event::PlayerChatEvent& event) -> void {
            this->mImpl->snapshot()
                .and_then([this, &event](auto const& snapshot) -> ll::Expected<void> {
                    auto it = snapshot->byUuid.find(event.self().getUuid().asString());
                    if (it == snapshot->byUuid.end())
                        return {};

                    auto const& data = it->second.data;
                    if (SystemUtils::isPastOrPresent(data.at("time")))
                        return this->delMute(event.self());

                    auto language = LanguagePlugin::getShared()->getLanguage(event.self());
                    if (!language.has_value())
                        return ll::Unexpected(language.error());

                    event.self().sendMessage(fmt::format(
                        fmt::runtime(tr(language.value(), "mute.tips")),
                        data.at("cause"),
                        SystemUtils::toFormatTime(data.at("time"), "None")
                    ));
                    event.cancel();

                    return {};
                })
                .or_else(modules::defaultErrorHandler<MutePlugin>);
        }, ll::event::EventPriority::Highest);

        this->mImpl->MuteAddEventListener = eventBus.emplaceListener<LOICollection::server::Events::MuteAddAfterEvent>([this](LOICollection::server::Events::MuteAddAfterEvent& event) -> void {
            this->getMute(event.self())
                .transform([](std::string id) -> void {
                    if (id.empty())
                        return;

                    ll::command::CommandRegistrar::getInstance(false).addSoftEnumValues(MuteObjectName, { id });
                })
                .or_else(modules::defaultErrorHandler<MutePlugin>);
        });

        this->mImpl->MuteRemoveEventListener = eventBus.emplaceListener<LOICollection::server::Events::MuteRemoveEvent>([](LOICollection::server::Events::MuteRemoveEvent& event) -> void {
            ll::command::CommandRegistrar::getInstance(false).removeSoftEnumValues(MuteObjectName, { event.getTarget() });
        });
    }

    void MutePlugin::unlistenEvent() {
        ll::event::EventBus& eventBus = ll::event::EventBus::getInstance();
        eventBus.removeListener(this->mImpl->PlayerChatEventListener);
        eventBus.removeListener(this->mImpl->MuteAddEventListener);
        eventBus.removeListener(this->mImpl->MuteRemoveEventListener);
    }

    ll::Expected<void> MutePlugin::addMute(Player& player, const std::string& cause, int time) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MutePluginErrorCode::Invalid));

        if (player.getCommandPermissionLevel() >= CommandPermissionLevel::GameDirectors)
            return ll::makeErrorCodeError(makeErrorCode(MutePluginErrorCode::PermissionDenied));

        std::string mCause = cause.empty() ? "None" : cause;
        std::string mTimestamp = SystemUtils::getCurrentTimestamp();

        long long mTime = time > 0 ? SystemUtils::toLongLong(SystemUtils::toTimeCalculate(SystemUtils::getNowTime(), time * 60, "0")) : 0;
        long long mSubtime = SystemUtils::toLongLong(SystemUtils::getNowTime("%Y%m%d%H%M%S"));

        auto named = this->mImpl->mute->set(mTimestamp, MuteCol::name, player.getRealName());
        if (!named.has_value())
            return named;

        auto caused = this->mImpl->mute->set(mTimestamp, MuteCol::cause, mCause);
        if (!caused.has_value())
            return caused;

        auto timed = this->mImpl->mute->set(mTimestamp, MuteCol::time, mTime);
        if (!timed.has_value())
            return timed;

        auto subTimed = this->mImpl->mute->set(mTimestamp, MuteCol::subtime, mSubtime);
        if (!subTimed.has_value())
            return subTimed;

        auto dataed = this->mImpl->mute->set(mTimestamp, MuteCol::data, player.getUuid().asString());
        if (!dataed.has_value())
            return dataed;

        this->getLogger()->info(fmt::runtime(LOICollectionAPI::CallbackUtils::getInstance().translate(tr({}, "mute.log1"), player)), mCause);

        return {};
    }

    ll::Expected<void> MutePlugin::delMute(Player& player) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MutePluginErrorCode::Invalid));

        return this->getMute(player)
            .and_then([this](const std::string& id) -> ll::Expected<void> {
                return this->delMute(id);
            });
    }

    ll::Expected<void> MutePlugin::delMute(const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MutePluginErrorCode::Invalid));

        return this->hasMute(id)
            .and_then([this, id](bool exists) -> ll::Expected<void> {
                if (!exists) {
                    this->getLogger()->error(fmt::runtime(tr({}, "console.log.error.object")), this->getName());

                    return ll::makeErrorCodeError(makeErrorCode(MutePluginErrorCode::NotFound));
                }

                return this->mImpl->mute->del(id);
            })
            .transform([this, id]() -> void {
                this->getLogger()->info(fmt::runtime(tr({}, "mute.log2")), id);
            });
    }

    ll::Expected<std::string> MutePlugin::getMute(Player& player) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MutePluginErrorCode::Invalid));

        auto snapshot = this->mImpl->snapshot();
        if (!snapshot.has_value())
            return ll::Unexpected(snapshot.error());

        auto it = snapshot.value()->byUuid.find(player.getUuid().asString());
        return it == snapshot.value()->byUuid.end() ? std::string{} : it->second.id;
    }

    ll::Expected<std::vector<std::string>> MutePlugin::getMutes(int limit) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MutePluginErrorCode::Invalid));
        
        return this->mImpl->mute->list()
            .transform([limit](const std::vector<std::string>& keys) -> std::vector<std::string> {
                return keys
                    | std::views::take(limit > 0 ? limit : static_cast<int>(keys.size()))
                    | std::ranges::to<std::vector<std::string>>();
            });
    }

    ll::Expected<std::unordered_map<std::string, std::string>> MutePlugin::getMuteData(const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MutePluginErrorCode::Invalid));

        return this->mImpl->mute->getRow(id);
    }

    ll::Expected<bool> MutePlugin::hasMute(const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MutePluginErrorCode::Invalid));

        return this->mImpl->mute->has(id);
    }

    ll::Expected<bool> MutePlugin::isMute(Player& player) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MutePluginErrorCode::Invalid));

        return this->getMute(player)
            .transform([](const std::string& id) -> bool {
                return !id.empty();
            });
    }

    ll::Expected<bool> MutePlugin::isMute(const std::string& uuid) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MutePluginErrorCode::Invalid));

        auto snapshot = this->mImpl->snapshot();
        if (!snapshot.has_value())
            return ll::Unexpected(snapshot.error());

        auto it = snapshot.value()->byUuid.find(uuid);
        if (it == snapshot.value()->byUuid.end())
            return false;

        auto time = it->second.data.find("time");
        if (time != it->second.data.end() && SystemUtils::isPastOrPresent(time->second))
            return false;

        return true;
    }

    bool MutePlugin::isValid() {
        return this->mImpl->mLoaded.load(std::memory_order_acquire);
    }

    std::string MutePlugin::getName() {
        return "MutePlugin";
    }

    modules::ModulePriority MutePlugin::getPriority() {
        return modules::ModulePriority::High;
    }

    ll::Expected<bool> MutePlugin::load() {
        if (!ServiceProvider::getInstance().getService<ReadOnlyWrapper<Config::C_Config>>("Config")->get().ServerConfig.Plugins.Mute)
            return false;

        auto mDataPath = std::filesystem::path(ServiceProvider::getInstance().getService<std::string>("DataPath")->data());

        auto localDb = BlockRepository::open((mDataPath / "mute.db").string(), 4);
        if (!localDb)
            return ll::makeStringError(localDb.error().message());
        this->mImpl->db = std::move(localDb.value());
        this->mImpl->logger = ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA");
        this->mImpl->ModuleEnabled = true;
        this->mImpl->mGuiPath = (std::filesystem::path(ServiceProvider::getInstance().getService<std::string>("GuiPath")->data()) / "mute.lcui").string();

        return true;
    }

    ll::Expected<bool> MutePlugin::unload() {
        if (!this->mImpl->ModuleEnabled)
            return false;

        if (this->mImpl->mRegistered.load(std::memory_order_acquire)) {
            this->unlistenEvent();
            this->mImpl->mRegistered.store(false, std::memory_order_release);
        }

        this->mImpl->mLoaded.store(false, std::memory_order_release);
        {
            std::lock_guard lock(this->mImpl->mSnapshotMutex);
            this->mImpl->mSnapshot.reset();
        }
        this->mImpl->mute.reset();
        this->mImpl->db.reset();
        this->mImpl->logger.reset();
        this->mImpl->ModuleEnabled = false;

        return true;
    }

    ll::Expected<bool> MutePlugin::registry() {
        if (!this->mImpl->ModuleEnabled)
            return false;

        return MuteTable::open(*this->mImpl->db, "Mute")
            .and_then([this](MuteTable table) -> ll::Expected<void> {
                this->mImpl->mute.emplace(std::move(table));
                this->mImpl->mLoaded.store(true, std::memory_order_release);

                return this->registeryUI();
            }).transform([this]() -> bool {
            this->registeryCommand();
            this->listenEvent();

            this->mImpl->mRegistered.store(true, std::memory_order_release);

            return true;
        });
    }
    
    ll::Expected<bool> MutePlugin::unregistry() {
        if (!this->mImpl->ModuleEnabled)
            return false;

        this->unlistenEvent();

        return this->getDatabase()->exec("VACUUM;")
            .transform([this]() -> bool {
                this->mImpl->mRegistered.store(false, std::memory_order_release);

                return true;
            });
    }
}
