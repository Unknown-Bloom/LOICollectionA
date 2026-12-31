#include <string>
#include <vector>
#include <memory>
#include <fstream>
#include <algorithm>
#include <filesystem>

#include <ll/api/Config.h>
#include <ll/api/Expected.h>
#include <ll/api/io/Logger.h>
#include <ll/api/Mod/NativeMod.h>
#include <ll/api/Mod/RegisterHelper.h>
#include <ll/api/event/EventBus.h>
#include <ll/api/event/player/PlayerDisconnectEvent.h>
#include <ll/api/event/player/PlayerJoinEvent.h>

#include <mc/world/actor/player/Player.h>
#include <mc/locale/I18n.h>
#include <mc/locale/Localization.h>

#include "LOICollectionA/utils/I18nUtils.h"

#include "LOICollectionA/data/sqlite/block/BlockRepository.h"

#include "LOICollectionA/data/sync/IdentityStore.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"

#include "LOICollectionA/include/ModuleBase.h"
#include "LOICollectionA/include/ModManager.h"
#include "LOICollectionA/include/CallbackUtils.h"
#include "LOICollectionA/include/ProcSchedulerDriver.h"
#include "LOICollectionA/include/form/GUIManager.h"

#include "LOICollectionA/base/Wrapper.h"
#include "LOICollectionA/base/ServiceProvider.h"

#include "LOICollectionA/frontend/sandbox/ScriptPermission.h"
#include "LOICollectionA/frontend/storage/ScriptStorage.h"

#include "LOICollectionA/frontend/lsp/Server.h"

#include "LOICollectionA/ConfigPlugin.h"

#include "LOICollectionA/LOICollectionA.h"


namespace LOICollection {
    namespace detail {
        data::sync::SyncConfig buildSyncConfig(Config::C_DatabaseSync const& source) {
            data::sync::SyncConfig config;
            config.enabled = source.Enabled;
            config.nodeId = source.NodeId;
            config.bindAddress = source.BindAddress;
            config.port = source.Port;
            config.secret = source.Secret;
            config.datasets = source.Datasets;
            config.playerShards = source.PlayerShards;
            config.tree.maxDepth = source.Tree.MaxDepth;
            config.tree.maxChildren = source.Tree.MaxChildren;
            config.election.heartbeatMs = source.Election.HeartbeatMs;
            config.election.electionTimeoutMinMs = source.Election.ElectionTimeoutMinMs;
            config.election.electionTimeoutMaxMs = source.Election.ElectionTimeoutMaxMs;
            config.election.leaseTtlMs = source.Election.LeaseTtlMs;
            config.journal.retentionHours = source.Journal.RetentionHours;
            config.journal.maxEntries = source.Journal.MaxEntries;
            config.transport.flushIntervalMs = source.Transport.FlushIntervalMs;
            config.transport.batchBytes = source.Transport.BatchBytes;
            config.transport.maxFrameBytes = static_cast<std::size_t>(source.Transport.MaxFrameBytes);

            config.nodes.reserve(source.Nodes.size());
            for (auto const& node : source.Nodes) {
                data::sync::SyncNodeConfig entry;
                entry.id = node.NodeId;
                entry.address = node.Address;
                entry.port = node.Port;
                config.nodes.push_back(std::move(entry));
            }

            return config;
        }
    }
}

namespace LOICollection {
    A::A() : mSelf(*ll::mod::NativeMod::current()) {}
    A::~A() = default;

    A& A::getInstance() {
        static A instance;
        return instance;
    }

    bool A::load() {
        ll::io::Logger& logger = this->mSelf.getLogger();
        const std::filesystem::path& dataFilePath = this->mSelf.getDataDir();
        const std::filesystem::path& langFilePath = this->mSelf.getLangDir();
        const std::filesystem::path& guiFilePath = this->mSelf.getModDir() / "gui";
        const std::filesystem::path& configDataPath = this->mSelf.getConfigDir();
        const std::filesystem::path& configFilePath = configDataPath / "config.json";

        Config::SynchronousPluginConfigVersion(this->config);
        logger.info("Loading LOICollection - A (Version {})", Config::GetVersion());
        logger.info("Protocol - Mojang Eula (https://account.mojang.com/documents/minecraft_eula)");
        
        if (!std::filesystem::exists(configFilePath)) {
            logger.info("Plugin - Configurations not found.");
            logger.info("Plugin - Saving default configurations.");

            if (!ll::config::saveConfig(this->config, configFilePath)) {
                logger.error("Failed to save default configurations.");
                
                return false;
            }
        }

        Config::SynchronousPluginConfigType(this->config, configFilePath.string()).or_else([&logger](const ll::Error& err) -> ll::Expected<void> { 
            err.log(logger);
            return {};
        });

        if (!ll::config::loadConfig(this->config, configFilePath)) {
            logger.info("Plugin - Update configurations.");

            if (!ll::config::saveConfig(this->config, configFilePath)) {
                logger.error("Failed to save default configurations.");

                return false;
            }
        }
        
        ServiceProvider::getInstance().registerInstance<ReadOnlyWrapper<Config::C_Config>>(
            std::make_shared<ReadOnlyWrapper<Config::C_Config>>(this->config), "Config"
        );

        logger.info("Initialization of configurations completed.");

        std::filesystem::create_directory(dataFilePath);
        ServiceProvider::getInstance().registerInstance<std::string>(std::make_shared<std::string>(dataFilePath.string()), "DataPath");
        ServiceProvider::getInstance().registerInstance<std::string>(std::make_shared<std::string>(guiFilePath.string()), "GuiPath");
        ServiceProvider::getInstance().registerInstance<std::string>(std::make_shared<std::string>(configDataPath.string()), "ConfigPath");

        if (this->config.ServerConfig.DatabaseSync.Enabled) {
            auto syncConfig = detail::buildSyncConfig(this->config.ServerConfig.DatabaseSync);
            auto configured = LOICollection::data::sync::SyncRuntime::getInstance().configure(syncConfig, dataFilePath);
            if (!configured.has_value()) {
                configured.error().log(logger);
                logger.error("DatabaseSync configuration is invalid, synchronization is disabled.");
            } else {
                logger.info("Initialization of database synchronization completed.");
            }
        }

        if (auto settingsDb = BlockRepository::open((dataFilePath / "settings.db").string(), 4); !settingsDb.has_value()) {
            settingsDb.error().log(logger);
            return false;
        } else {
            ServiceProvider::getInstance().registerInstance<BlockRepository>(std::move(settingsDb.value()), "SettingsDB");
        }

        {
            auto permission = std::make_shared<frontend::sandbox::ScriptPermissionService>();
            const std::filesystem::path permissionPath = this->mSelf.getModDir() / this->config.ScriptPermission.PermissionFilePath;

            if (std::filesystem::exists(permissionPath)) {
                std::ifstream stream(permissionPath);
                const std::string json((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());

                std::string error;
                if (auto gate = frontend::sandbox::PermissionGate::fromJson(json, error))
                    permission->setGate(std::move(*gate));
                else
                    logger.error("Failed to parse script permission: {}", error);
            }

            ServiceProvider::getInstance().registerInstance(permission);
        }

        ServiceProvider::getInstance().registerInstance(
            std::make_shared<frontend::storage::ScriptStorage>(dataFilePath / "script")
        );

        std::vector<std::string> mMods = modules::ModManager::getInstance().mods();
        std::for_each(mMods.begin(), mMods.end(), [&logger](const std::string& mod) -> void {
            std::shared_ptr<modules::ModuleBase> mModule = modules::ModManager::getInstance().getModule(mod);

            if (!mModule) {
                logger.error("Failed to get mod {}", mod);
                return;
            }

            mModule->load().or_else([&logger](const ll::Error& err) -> ll::Expected<bool> { 
                err.log(logger);
                return false;
            });
        });

        logger.info("Initialization of database completed.");
        
        std::filesystem::create_directory(langFilePath);
        I18nUtils::getInstance() = std::make_unique<I18nUtils>(langFilePath.string());
        logger.info("Initialization of language completed.");

        logger.info("Initialization of plugins completed.");

        return true;
    }

    bool A::unload() {
        ll::io::Logger& logger = this->mSelf.getLogger();

        std::vector<std::string> mMods = modules::ModManager::getInstance().mods();
        std::for_each(mMods.begin(), mMods.end(), [&logger](const std::string& mod) -> void {
            std::shared_ptr<modules::ModuleBase> mModule = modules::ModManager::getInstance().getModule(mod);

            if (!mModule) {
                logger.error("Failed to get mod mod {}", mod);
                return;
            }

            mModule->unload().or_else([&logger](const ll::Error& err) -> ll::Expected<bool> { 
                err.log(logger);
                return false;
            });
        });

        LOICollection::data::sync::SyncRuntime::getInstance().shutdown();

        return true;
    }

    bool A::enable() {
        ll::io::Logger& logger = this->mSelf.getLogger();

        this->mPlayerLeaveListener = ll::event::EventBus::getInstance()
            .emplaceListener<ll::event::PlayerDisconnectEvent>([](ll::event::PlayerDisconnectEvent& event) -> void {
                form::GUIManager::getInstance().releasePlayerUI(event.self());
            });

        this->mPlayerJoinListener = ll::event::EventBus::getInstance()
            .emplaceListener<ll::event::PlayerJoinEvent>([](ll::event::PlayerJoinEvent& event) -> void {
                auto& runtime = LOICollection::data::sync::SyncRuntime::getInstance();
                if (!runtime.enabled())
                    return;

                Player& player = event.self();
                if (player.isSimulatedPlayer())
                    return;

                std::string xuid(player.getXuid());
                if (xuid.empty())
                    return;

                std::string uuid = player.getUuid().asString();
                LOICollection::data::sync::IdentityStore::getInstance().record(
                    uuid, xuid, std::string(player.getRealName()), true
                );
                runtime.claimPlayer(xuid, uuid);
            });

        I18nUtils::getInstance()->defaultLocale = this->config.ConsoleLanguage == "system" ?
            getI18n().getCurrentLanguage()->mCode.get() : this->config.ConsoleLanguage;

        LOICollectionAPI::CallbackUtils::getInstance().compile();
        LOICollectionAPI::ProcSchedulerDriver::getInstance().start();

        if (this->config.LanguageServer.enabled) {
            this->lspServer_ = std::make_unique<frontend::lsp::LspServer>(this->lspEngine_);

            if (const auto ec = this->lspServer_->start(this->config.LanguageServer.port); ec) {
                logger.error("LSP server failed on 127.0.0.1:{}: {}", this->config.LanguageServer.port, ec.message());
                this->lspServer_.reset();
            } else {
                logger.info("LSP server listening on 127.0.0.1:{}", this->config.LanguageServer.port);
            }
        }

        std::vector<std::string> mMods = modules::ModManager::getInstance().mods();
        std::for_each(mMods.begin(), mMods.end(), [&logger](const std::string& mod) -> void {
            std::shared_ptr<modules::ModuleBase> mModule = modules::ModManager::getInstance().getModule(mod);

            if (!mModule) {
                logger.error("Failed to get mod {}", mod);
                return;
            }

            mModule->registry().or_else([&logger](ll::Error err) -> ll::Expected<bool> {
                if (err.isA<ll::StringError>())
                    logger.error("{}", err.as<ll::StringError>().str);
                else
                    err.log(logger);
                return false;
            });
        });

        if (auto started = LOICollection::data::sync::SyncRuntime::getInstance().start(); !started.has_value())
            started.error().log(logger);

        return true;
    }

    bool A::disable() {
        ll::io::Logger& logger = this->mSelf.getLogger();

        if (this->mPlayerLeaveListener) {
            ll::event::EventBus::getInstance().removeListener(this->mPlayerLeaveListener);
            this->mPlayerLeaveListener.reset();
        }

        if (this->mPlayerJoinListener) {
            ll::event::EventBus::getInstance().removeListener(this->mPlayerJoinListener);
            this->mPlayerJoinListener.reset();
        }

        LOICollection::data::sync::SyncRuntime::getInstance().stop();
        LOICollectionAPI::ProcSchedulerDriver::getInstance().stop();

        if (this->lspServer_) {
            this->lspServer_->stop();
            this->lspServer_.reset();
        }

        form::GUIManager::getInstance().releaseAllUI();

        std::vector<std::string> mMods = modules::ModManager::getInstance().mods();
        std::for_each(mMods.begin(), mMods.end(), [&logger](const std::string& mod) -> void {
            std::shared_ptr<modules::ModuleBase> mModule = modules::ModManager::getInstance().getModule(mod);

            if (!mModule) {
                logger.error("Failed to get mod {}", mod);
                return;
            }

            mModule->unregistry().or_else([&logger](const ll::Error& err) -> ll::Expected<bool> { 
                err.log(logger);
                return false;
            });
        });

        return true;
    }
}

LL_REGISTER_MOD(LOICollection::A, LOICollection::A::getInstance());
