#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include <fmt/core.h>

#include <nlohmann/json.hpp>

#include <ll/api/Expected.h>
#include <ll/api/io/Logger.h>
#include <ll/api/io/LoggerRegistry.h>
#include <ll/api/service/Bedrock.h>
#include <ll/api/thread/ServerThreadExecutor.h>
#include <ll/api/command/Command.h>
#include <ll/api/command/CommandHandle.h>
#include <ll/api/command/CommandRegistrar.h>
#include <ll/api/event/EventBus.h>
#include <ll/api/event/ListenerBase.h>
#include <ll/api/event/player/PlayerJoinEvent.h>
#include <ll/api/event/player/PlayerDisconnectEvent.h>

#include <mc/deps/nbt/CompoundTag.h>

#include <mc/world/level/Level.h>
#include <mc/world/actor/player/Player.h>
#include <mc/world/actor/player/PlayerInventory.h>
#include <mc/world/actor/player/Inventory.h>
#include <mc/world/item/ItemStack.h>

#include <mc/server/commands/CommandOrigin.h>
#include <mc/server/commands/CommandOutput.h>
#include <mc/server/commands/CommandPermissionLevel.h>

#include "LOICollectionA/LOICollectionA.h"
#include "LOICollectionA/ConfigPlugin.h"

#include "LOICollectionA/base/ServiceProvider.h"
#include "LOICollectionA/base/Wrapper.h"

#include "LOICollectionA/coro/TimerManager.h"

#include "LOICollectionA/utils/I18nUtils.h"
#include "LOICollectionA/utils/core/SystemUtils.h"
#include "LOICollectionA/utils/mc-server/InventoryUtils.h"

#include "LOICollectionA/data/sqlite/block/BlockRepository.h"

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"
#include "LOICollectionA/include/server/Plugins/PlayerDelivery.h"
#include "LOICollectionA/include/server/Plugins/wallet/WalletPlugin.h"
#include "LOICollectionA/include/server/Plugins/market/MarketPlugin.h"
#include "LOICollectionA/include/server/Events/modules/ChatBroadcastEvent.h"
#include "LOICollectionA/include/server/Events/modules/WalletTransferEvent.h"
#include "LOICollectionA/include/server/Events/modules/MarketItemSoldEvent.h"

#include "LOICollectionA/include/server/Plugins/web/WebAuth.h"
#include "LOICollectionA/include/server/Plugins/web/WebDispatch.h"
#include "LOICollectionA/include/server/Plugins/web/WebHub.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"
#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

using I18nUtilsTools::tr;

namespace LOICollection::server::Plugins {
    struct WebPlugin::Impl {
        std::shared_ptr<TimerManager> mTimerManager;

        std::atomic<bool> mRegistered{ false };
        std::atomic<bool> mLoaded{ false };

        Config::C_Web options;

        std::shared_ptr<BlockRepository> db;
        std::shared_ptr<ll::io::Logger> logger;

        std::shared_ptr<WebStore> mStore;
        std::shared_ptr<WebAuth> mAuth;
        std::shared_ptr<WebHub> mHub;
        std::shared_ptr<WebDispatch> mDispatch;
        std::shared_ptr<WebRateLimiter> mLimiter;
        std::shared_ptr<WebServer> mServer;
        std::shared_ptr<PlayerDeliveryStore> mDelivery;

        ll::event::ListenerPtr PlayerJoinEventListener;
        ll::event::ListenerPtr PlayerDisconnectEventListener;
        ll::event::ListenerPtr ChatBroadcastEventListener;
        ll::event::ListenerPtr WalletTransferEventListener;
        ll::event::ListenerPtr MarketItemSoldEventListener;

        mutable std::shared_mutex mSnapshotMutex;
        std::vector<std::string> mOnlineNames;
        std::unordered_set<std::string> mOnlineUuids;
        std::vector<std::pair<std::string, long long>> mWealthRanking;
        std::vector<WebStoreSnapshot> mStoreRanking;
        std::string mLastPresence;
        std::atomic<bool> mRankingsDirty{ true };
        std::atomic<long long> mLastRankingRefresh{ 0 };
        std::atomic<long long> mNodeId{ 1 };
        std::chrono::steady_clock::time_point mStartedAt{};

        Impl() : mTimerManager(std::make_shared<TimerManager>(ll::thread::ServerThreadExecutor::getDefault())) {}
    };

    WebPlugin::WebPlugin() : mImpl(std::make_unique<Impl>()) {}

    WebPlugin::~WebPlugin() = default;

    std::shared_ptr<WebPlugin> WebPlugin::getShared() {
        static auto instance = std::shared_ptr<WebPlugin>(new WebPlugin());
        return instance;
    }

    std::error_code WebPlugin::makeErrorCode(WebPluginErrorCode e) {
        static WebPluginErrorCategory cat;
        return std::error_code{ static_cast<int>(e), cat };
    }

    std::shared_ptr<ll::io::Logger> WebPlugin::getLogger() {
        return this->mImpl->logger;
    }

    const Config::C_Web& WebPlugin::getOptions() const {
        return this->mImpl->options;
    }

    bool WebPlugin::isValid() {
        return this->mImpl->mLoaded.load(std::memory_order_acquire)
            && this->mImpl->mServer
            && this->mImpl->mServer->isRunning();
    }

    long long WebPlugin::getNodeId() const {
        return this->mImpl->mNodeId.load(std::memory_order_relaxed);
    }

    long long WebPlugin::getUptimeSeconds() const {
        if (this->mImpl->mStartedAt.time_since_epoch().count() == 0)
            return 0;
        return std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - this->mImpl->mStartedAt
        ).count();
    }

    bool WebPlugin::isPlayerOnline(const std::string& uuid) const {
        std::shared_lock lock(this->mImpl->mSnapshotMutex);
        return this->mImpl->mOnlineUuids.contains(uuid);
    }

    int WebPlugin::getOnlineCount() const {
        std::shared_lock lock(this->mImpl->mSnapshotMutex);
        return static_cast<int>(this->mImpl->mOnlineNames.size());
    }

    std::vector<std::string> WebPlugin::getOnlineNames() const {
        std::shared_lock lock(this->mImpl->mSnapshotMutex);
        return this->mImpl->mOnlineNames;
    }

    std::vector<std::pair<std::string, long long>> WebPlugin::getWealthRankingSnapshot() const {
        std::shared_lock lock(this->mImpl->mSnapshotMutex);
        return this->mImpl->mWealthRanking;
    }

    std::vector<WebStoreSnapshot> WebPlugin::getStoreRankingSnapshot() const {
        std::shared_lock lock(this->mImpl->mSnapshotMutex);
        return this->mImpl->mStoreRanking;
    }

    void WebPlugin::refreshPresence() {
        if (!this->mImpl->mLoaded.load(std::memory_order_acquire))
            return;

        std::vector<std::string> names;
        std::unordered_set<std::string> uuids;

        if (auto level = ll::service::getLevel()) {
            level->forEachPlayer([&names, &uuids](Player& player) -> bool {
                if (player.isSimulatedPlayer())
                    return true;
                names.push_back(player.getRealName());
                uuids.insert(player.getUuid().asString());
                return true;
            });
        }

        std::string presenceKey;
        {
            std::unique_lock lock(this->mImpl->mSnapshotMutex);
            this->mImpl->mOnlineNames = std::move(names);
            this->mImpl->mOnlineUuids = std::move(uuids);

            presenceKey = std::to_string(this->mImpl->mOnlineNames.size());
            for (const auto& name : this->mImpl->mOnlineNames)
                presenceKey += "|" + name;
        }

        if (presenceKey != this->mImpl->mLastPresence) {
            this->mImpl->mLastPresence = presenceKey;
            this->broadcastPresence();
        }
    }

    void WebPlugin::refreshRankings() {
        if (!this->mImpl->mLoaded.load(std::memory_order_acquire))
            return;

        std::vector<std::pair<std::string, long long>> wealth;
        if (auto wallet = WalletPlugin::getShared(); wallet->isValid()) {
            if (auto ranking = wallet->getWealthRanking(50); ranking.has_value())
                wealth = std::move(ranking.value());
        }

        std::vector<WebStoreSnapshot> stores;
        if (auto market = MarketPlugin::getShared(); market->isValid() && this->mImpl->options.AllowMarket) {
            if (auto ranking = market->getStoreRanking(); ranking.has_value()) {
                int count = 0;
                for (const auto& id : ranking.value()) {
                    if (count >= 20)
                        break;

                    auto row = market->getStore(id);
                    if (!row.has_value() || row.value().empty())
                        continue;

                    const auto& fields = row.value();
                    WebStoreSnapshot snapshot;
                    snapshot.id = id;
                    snapshot.name = fields.contains("name") ? fields.at("name") : "";
                    snapshot.icon = fields.contains("icon") ? fields.at("icon") : "";
                    snapshot.owner = fields.contains("owner_name") ? fields.at("owner_name") : "";
                    snapshot.introduce = fields.contains("introduce") ? fields.at("introduce") : "";
                    stores.push_back(std::move(snapshot));
                    ++count;
                }
            }
        }

        {
            std::unique_lock lock(this->mImpl->mSnapshotMutex);
            this->mImpl->mWealthRanking = std::move(wealth);
            this->mImpl->mStoreRanking = std::move(stores);
        }
        this->mImpl->mLastRankingRefresh.store(SystemUtils::getEpochSeconds(), std::memory_order_relaxed);
    }

    void WebPlugin::refreshSnapshots() {
        this->refreshPresence();
        this->refreshRankings();
    }

    namespace WebPluginDetail {
        std::string resolvePlayerUuid(const std::string& name);
    }

    struct WebPlugin::RevokeOperation {
        std::string PlayerName;
    };

    void WebPlugin::registeryCommand() {
        ll::command::CommandHandle& command = ll::command::CommandRegistrar::getInstance(false)
            .getOrCreateCommand("web", tr({}, "commands.web.description"), CommandPermissionLevel::Any, CommandFlagValue::NotCheat | CommandFlagValue::Async);
        command.overload().text("bind").execute([this](CommandOrigin const& origin, CommandOutput& output) -> void {
            Actor* entity = origin.getEntity();
            if (entity == nullptr || !entity->isType(ActorType::Player))
                return output.error(tr(origin.getLocaleCode(), "commands.generic.target"));
            Player& player = *static_cast<Player*>(entity);

            std::string uuid = player.getUuid().asString();
            std::string name = player.getRealName();
            std::string code = WebAuth::generateBindCode();
            long long now = SystemUtils::getEpochSeconds();
            long long ttl = std::max(1, this->mImpl->options.BindCodeTtlSeconds);
            bool admin = player.getCommandPermissionLevel() >= CommandPermissionLevel::GameDirectors;

            this->mImpl->mStore->createBindCode(WebAuth::hashSecret(code), uuid, name, now + ttl, now, admin)
                .transform([this, &origin, &output, &uuid, &name, code, ttl, now, admin]() -> void {
                    if (this->mImpl->mStore) {
                        static_cast<void>(this->mImpl->mStore->appendAudit(WebAuditEntry{
                            .time = now,
                            .actorUuid = uuid,
                            .actorName = name,
                            .action = "bind.create",
                            .target = uuid,
                            .detail = admin ? std::string("admin") : std::string("player"),
                        }));
                    }
                    output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.web.bind.code")), code, ttl);
                })
                .or_else([this, &origin, &output](ll::Error e) -> ll::Expected<void> {
                    if (this->mImpl->logger)
                        e.log(*this->mImpl->logger);
                    output.error(tr(origin.getLocaleCode(), "commands.web.bind.failed"));
                    return {};
                });
        });
        command.overload<RevokeOperation>().text("revoke").required("PlayerName").execute([this](CommandOrigin const& origin, CommandOutput& output, RevokeOperation const& param) -> void {
            if (origin.getPermissionsLevel() < CommandPermissionLevel::GameDirectors)
                return output.error(tr(origin.getLocaleCode(), "commands.generic.permission"));

            std::string name = param.PlayerName;
            std::string uuid = WebPluginDetail::resolvePlayerUuid(name);
            if (uuid.empty() && this->mImpl->mStore) {
                if (auto sessions = this->mImpl->mStore->listSessions(); sessions.has_value()) {
                    for (const auto& session : sessions.value()) {
                        if (session.name == name) {
                            uuid = session.uuid;
                            break;
                        }
                    }
                }
            }
            if (uuid.empty())
                return output.error(fmt::runtime(tr(origin.getLocaleCode(), "commands.web.revoke.notfound")), name);

            auto removed = this->mImpl->mStore->deleteSessionsByUuid(uuid);
            if (!removed.has_value()) {
                if (this->mImpl->logger)
                    removed.error().log(*this->mImpl->logger);
                return output.error(tr(origin.getLocaleCode(), "commands.web.revoke.failed"));
            }

            if (this->mImpl->mHub) {
                for (const auto& tokenHash : removed.value())
                    this->mImpl->mHub->disconnectSession(tokenHash);
            }

            long long now = SystemUtils::getEpochSeconds();
            std::string actorUuid;
            std::string actorName = "console";
            if (Actor* entity = origin.getEntity(); entity != nullptr && entity->isType(ActorType::Player)) {
                Player& actor = *static_cast<Player*>(entity);
                actorUuid = actor.getUuid().asString();
                actorName = actor.getRealName();
            }
            static_cast<void>(this->mImpl->mStore->appendAudit(WebAuditEntry{
                .time = now,
                .actorUuid = actorUuid,
                .actorName = actorName,
                .action = "admin.revoke_player",
                .target = uuid,
                .detail = "sessions=" + std::to_string(removed.value().size()),
            }));

            output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.web.revoke.done")), name, removed.value().size());
        });
    }

    namespace WebPluginDetail {
        bool hasEmptySlot(Player& player) {
            auto& inventory = player.mInventory->mInventory;
            for (int slot = 0; slot < inventory->getContainerSize(); ++slot) {
                ItemStack item = inventory->getItem(slot);
                if (!item || item.isNull())
                    return true;
            }
            return false;
        }

        std::string resolvePlayerUuid(const std::string& name) {
            if (name.empty())
                return {};

            if (auto level = ll::service::getLevel()) {
                if (auto player = level->getPlayer(name))
                    return player->getUuid().asString();
            }

            auto wallet = WalletPlugin::getShared();
            if (!wallet->isValid())
                return {};

            auto info = wallet->getPlayerInfo();
            if (!info.has_value())
                return {};

            for (const auto& [uuid, playerName] : info.value()) {
                if (playerName == name)
                    return uuid;
            }
            return {};
        }

        bool isLoopbackAddress(std::string_view address) {
            return address.empty()
                || address == "127.0.0.1"
                || address == "localhost"
                || address == "::1"
                || address == "[::1]";
        }

        void warnExposure(const Config::C_Web& options, observer<ll::io::Logger> logger) {
            if (!logger)
                return;

            if (!isLoopbackAddress(options.ListenAddress)) {
                if (options.PublicUrl.empty())
                    logger->warn("Web console listens on non-loopback {} without PublicUrl; terminate TLS in a reverse proxy and configure PublicUrl", options.ListenAddress);
                if (!options.CookieSecure)
                    logger->warn("Web console listens on non-loopback {} with CookieSecure=false", options.ListenAddress);
            }
            if (options.CookieSecure && options.PublicUrl.starts_with("http://"))
                logger->warn("Web console PublicUrl uses http:// while CookieSecure=true");
            if (!options.PublicUrl.empty() && options.TrustedProxies.empty())
                logger->warn("Web console TrustedProxies is empty; behind a reverse proxy all clients share the proxy address for rate limiting");
        }

        void restrictDatabaseFile(const std::filesystem::path& path) {
#if defined(__unix__) || defined(__APPLE__)
            auto ownerOnly = std::filesystem::perms::owner_read | std::filesystem::perms::owner_write;
            std::error_code ec;
            std::filesystem::permissions(path, ownerOnly, std::filesystem::perm_options::replace, ec);
            for (const char* suffix : { "-wal", "-shm" }) {
                auto extra = std::filesystem::path(path.string() + suffix);
                if (std::filesystem::exists(extra, ec))
                    std::filesystem::permissions(extra, ownerOnly, std::filesystem::perm_options::replace, ec);
            }
#endif
        }

        void processDeliveries(PlayerDeliveryStore& store, Player& player, observer<ll::io::Logger> logger, long long nodeId) {
            constexpr long long claimTimeoutSeconds = 300;

            std::string uuid = player.getUuid().asString();
            auto deliveries = store.list(uuid, SystemUtils::getEpochSeconds(), claimTimeoutSeconds);
            if (!deliveries.has_value()) {
                if (logger)
                    deliveries.error().log(*logger);
                return;
            }

            bool delivered = false;
            for (const auto& delivery : deliveries.value()) {
                if (delivery.type != "market_item")
                    continue;

                auto tag = CompoundTag::fromSnbt(delivery.data);
                if (!tag) {
                    if (logger)
                        logger->error("Player delivery {} has invalid item data", delivery.id);
                    static_cast<void>(store.remove(delivery.id));
                    continue;
                }

                ItemStack itemStack = ItemStack::fromTag(tag->mTags);
                if (!itemStack || itemStack.isNull()) {
                    if (logger)
                        logger->error("Player delivery {} could not build item", delivery.id);
                    static_cast<void>(store.remove(delivery.id));
                    continue;
                }

                if (!hasEmptySlot(player)) {
                    player.sendMessage(tr({}, "web.delivery.full"));
                    break;
                }

                auto claimed = store.claim(delivery.id, nodeId, SystemUtils::getEpochSeconds(), claimTimeoutSeconds);
                if (!claimed.has_value()) {
                    if (logger)
                        claimed.error().log(*logger);
                    continue;
                }
                if (!claimed.value())
                    continue;

                InventoryUtils::giveItem(player, itemStack, static_cast<int>(itemStack.mCount));
                delivered = true;
                auto removed = store.remove(delivery.id);
                if (!removed.has_value() && logger)
                    removed.error().log(*logger);
                player.sendMessage(fmt::format(fmt::runtime(tr({}, "web.delivery.received")), itemStack.getName()));

                if (logger)
                    logger->info("Player delivery {} delivered to {}", delivery.id, player.getRealName());
            }

            if (delivered)
                player.refreshInventory();
        }
    }

    std::string WebPlugin::buildPresenceJson() const {
        std::vector<std::string> names;
        {
            std::shared_lock lock(this->mImpl->mSnapshotMutex);
            names = this->mImpl->mOnlineNames;
        }
        return nlohmann::json{ { "online", static_cast<int>(names.size()) }, { "players", names } }.dump();
    }

    void WebPlugin::broadcastPresence() {
        if (!this->mImpl->mHub)
            return;
        this->mImpl->mHub->broadcast("presence", this->buildPresenceJson());
    }

    void WebPlugin::listenEvent() {
        ll::event::EventBus& eventBus = ll::event::EventBus::getInstance();
        this->mImpl->PlayerJoinEventListener = eventBus.emplaceListener<ll::event::PlayerJoinEvent>([this](ll::event::PlayerJoinEvent& event) mutable -> void {
            if (event.self().isSimulatedPlayer())
                return;
            this->mImpl->mRankingsDirty.store(true, std::memory_order_relaxed);
            this->refreshPresence();
            if (this->mImpl->mDelivery)
                WebPluginDetail::processDeliveries(
                    *this->mImpl->mDelivery,
                    event.self(),
                    this->mImpl->logger.get(),
                    this->mImpl->mNodeId.load(std::memory_order_relaxed)
                );
        });
        this->mImpl->PlayerDisconnectEventListener = eventBus.emplaceListener<ll::event::PlayerDisconnectEvent>([this](ll::event::PlayerDisconnectEvent& event) mutable -> void {
            if (event.self().isSimulatedPlayer())
                return;
            this->mImpl->mRankingsDirty.store(true, std::memory_order_relaxed);
            this->refreshPresence();
        });
        this->mImpl->ChatBroadcastEventListener = eventBus.emplaceListener<LOICollection::server::Events::ChatBroadcastEvent>([this](LOICollection::server::Events::ChatBroadcastEvent& event) mutable -> void {
            if (!this->mImpl->mHub)
                return;

            WebChatMessage message;
            message.id = std::to_string(event.getTime()) + "_" + event.getUuid();
            message.uuid = event.getUuid();
            message.name = event.getName();
            message.content = event.getContent();
            message.formatted = event.getName() + ": " + event.getContent();
            message.time = event.getTime();
            this->mImpl->mHub->publishChat(std::move(message));
        });
        this->mImpl->WalletTransferEventListener = eventBus.emplaceListener<LOICollection::server::Events::WalletTransferEvent>([this](LOICollection::server::Events::WalletTransferEvent& event) mutable -> void {
            this->mImpl->mRankingsDirty.store(true, std::memory_order_relaxed);
            if (!this->mImpl->mHub)
                return;

            nlohmann::json payload{
                { "fromUuid", event.getFromUuid() },
                { "fromName", event.getFromName() },
                { "toUuid", event.getToUuid() },
                { "toName", event.getToName() },
                { "amount", event.getAmount() },
                { "fee", event.getFee() },
                { "type", event.getType() },
                { "time", event.getTime() / 1000000000LL },
            };
            std::string data = payload.dump();
            this->mImpl->mHub->sendToUuid(event.getFromUuid(), "wallet.transfer", data);
            if (event.getToUuid() != event.getFromUuid())
                this->mImpl->mHub->sendToUuid(event.getToUuid(), "wallet.transfer", data);
        });
        this->mImpl->MarketItemSoldEventListener = eventBus.emplaceListener<LOICollection::server::Events::MarketItemSoldEvent>([this](LOICollection::server::Events::MarketItemSoldEvent& event) mutable -> void {
            this->mImpl->mRankingsDirty.store(true, std::memory_order_relaxed);
            if (!this->mImpl->mHub)
                return;

            nlohmann::json payload{
                { "itemName", event.getItemName() },
                { "price", event.getPrice() },
                { "tax", event.getTax() },
                { "buyerUuid", event.getBuyerUuid() },
                { "sellerUuid", event.getSellerUuid() },
                { "time", event.getTime() / 1000000000LL },
            };
            std::string data = payload.dump();
            this->mImpl->mHub->sendToUuid(event.getBuyerUuid(), "market.sold", data);
            if (event.getSellerUuid() != event.getBuyerUuid())
                this->mImpl->mHub->sendToUuid(event.getSellerUuid(), "market.sold", data);
        });
    }

    void WebPlugin::unlistenEvent() {
        ll::event::EventBus& eventBus = ll::event::EventBus::getInstance();
        if (this->mImpl->PlayerJoinEventListener)
            eventBus.removeListener(this->mImpl->PlayerJoinEventListener);
        if (this->mImpl->PlayerDisconnectEventListener)
            eventBus.removeListener(this->mImpl->PlayerDisconnectEventListener);
        if (this->mImpl->ChatBroadcastEventListener)
            eventBus.removeListener(this->mImpl->ChatBroadcastEventListener);
        if (this->mImpl->WalletTransferEventListener)
            eventBus.removeListener(this->mImpl->WalletTransferEventListener);
        if (this->mImpl->MarketItemSoldEventListener)
            eventBus.removeListener(this->mImpl->MarketItemSoldEventListener);
        this->mImpl->PlayerJoinEventListener = nullptr;
        this->mImpl->PlayerDisconnectEventListener = nullptr;
        this->mImpl->ChatBroadcastEventListener = nullptr;
        this->mImpl->WalletTransferEventListener = nullptr;
        this->mImpl->MarketItemSoldEventListener = nullptr;
    }

    std::string WebPlugin::getName() {
        return "WebPlugin";
    }

    modules::ModulePriority WebPlugin::getPriority() {
        return modules::ModulePriority::Low;
    }

    ll::Expected<bool> WebPlugin::load() {
        auto config = ServiceProvider::getInstance().getService<ReadOnlyWrapper<Config::C_Config>>("Config")->get();
        if (!config.ServerConfig.Plugins.Web.ModuleEnabled)
            return false;

        auto dataPath = std::filesystem::path(ServiceProvider::getInstance().getService<std::string>("DataPath")->data());

        auto localDb = BlockRepository::open((dataPath / "web.db").string(), 4);
        if (!localDb)
            return ll::makeStringError(localDb.error().message());
        this->mImpl->db = std::move(localDb.value());
        this->mImpl->logger = ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA");
        this->mImpl->options = config.ServerConfig.Plugins.Web;
        WebPluginDetail::restrictDatabaseFile(dataPath / "web.db");
        WebPluginDetail::warnExposure(this->mImpl->options, this->mImpl->logger.get());

        this->mImpl->mStore = std::make_shared<WebStore>(this->mImpl->db, this->mImpl->logger);
        this->mImpl->mAuth = std::make_shared<WebAuth>(this->mImpl->mStore.get(), this->mImpl->options, this->mImpl->logger);
        this->mImpl->mHub = std::make_shared<WebHub>(static_cast<std::size_t>(std::max(1, this->mImpl->options.ChatHistorySize)));
        this->mImpl->mDispatch = std::make_shared<WebDispatch>(this->mImpl->options.DispatchTimeoutMs);
        this->mImpl->mLimiter = std::make_shared<WebRateLimiter>(1024);
        if (auto market = MarketPlugin::getShared(); market->isValid() && market->getDatabase()) {
            this->mImpl->mDelivery = std::make_shared<PlayerDeliveryStore>(market->getDatabase(), this->mImpl->logger);
            auto created = this->mImpl->mDelivery->createTables();
            if (!created.has_value() && this->mImpl->logger)
                created.error().log(*this->mImpl->logger);
            WebPluginDetail::restrictDatabaseFile(dataPath / "market.db");
        }
        this->mImpl->mRankingsDirty.store(true, std::memory_order_relaxed);
        this->mImpl->mLastRankingRefresh.store(0, std::memory_order_relaxed);
        this->mImpl->mNodeId.store(static_cast<long long>(config.ServerConfig.DatabaseSync.NodeId), std::memory_order_relaxed);
        this->mImpl->mStartedAt = std::chrono::steady_clock::now();
        this->mImpl->mLastPresence.clear();
        this->mImpl->mLoaded.store(true, std::memory_order_release);

        return true;
    }

    ll::Expected<bool> WebPlugin::registry() {
        if (!this->mImpl->options.ModuleEnabled)
            return false;

        auto created = this->mImpl->mStore->createTables();
        if (!created.has_value())
            return ll::Unexpected(created.error());

        auto config = ServiceProvider::getInstance().getService<ReadOnlyWrapper<Config::C_Config>>("Config")->get();

        if (this->mImpl->mDispatch)
            this->mImpl->mDispatch->stop();
        this->mImpl->mDispatch = std::make_shared<WebDispatch>(this->mImpl->options.DispatchTimeoutMs);

        WebRuntime runtime;
        runtime.store = this->mImpl->mStore;
        runtime.auth = this->mImpl->mAuth;
        runtime.hub = this->mImpl->mHub;
        runtime.dispatch = this->mImpl->mDispatch;
        runtime.limiter = this->mImpl->mLimiter;
        runtime.delivery = this->mImpl->mDelivery;
        runtime.plugin = this;
        runtime.config = config;
        runtime.webRoot = std::filesystem::path(LOICollection::A::getInstance().getSelf().getModDir()) / "web";

        this->mImpl->mServer = std::make_shared<WebServer>(std::move(runtime));
        if (this->mImpl->mHub) {
            this->mImpl->mHub->setPresenceProvider([weak = this->weak_from_this()]() -> std::string {
                if (auto self = weak.lock())
                    return self->buildPresenceJson();
                return {};
            });
        }
        if (!this->mImpl->mServer->start())
            return ll::makeStringError("failed to start web server");

        this->registeryCommand();
        this->listenEvent();
        this->refreshSnapshots();
        this->mImpl->mRankingsDirty.store(false, std::memory_order_relaxed);

        this->mImpl->mTimerManager->loopSchedule("web_snapshot_refresh", std::chrono::seconds(2), [this]() -> void {
            this->refreshPresence();
            long long now = SystemUtils::getEpochSeconds();
            long long last = this->mImpl->mLastRankingRefresh.load(std::memory_order_relaxed);
            bool dirty = this->mImpl->mRankingsDirty.exchange(false, std::memory_order_acq_rel);
            if (dirty || now - last >= 15)
                this->refreshRankings();
        });
        this->mImpl->mTimerManager->loopSchedule("web_cleanup", std::chrono::minutes(5), [this]() -> void {
            if (!this->mImpl->mStore)
                return;
            auto expired = this->mImpl->mStore->purgeExpired(SystemUtils::getEpochSeconds());
            if (!expired.has_value()) {
                if (this->mImpl->logger)
                    expired.error().log(*this->mImpl->logger);
                return;
            }
            if (this->mImpl->mHub) {
                for (const auto& token : expired.value())
                    this->mImpl->mHub->disconnectSession(token);
            }
            static_cast<void>(this->mImpl->mStore->purgeAudit(SystemUtils::getEpochSeconds() - 30 * 86400));
        });

        this->mImpl->mRegistered.store(true, std::memory_order_release);
        return true;
    }

    ll::Expected<bool> WebPlugin::unregistry() {
        if (!this->mImpl->options.ModuleEnabled)
            return false;

        this->unlistenEvent();
        this->mImpl->mTimerManager->cancelAndWaitAll();
        if (this->mImpl->mDispatch)
            this->mImpl->mDispatch->stop();
        if (this->mImpl->mServer)
            this->mImpl->mServer->stop();

        this->mImpl->mRegistered.store(false, std::memory_order_release);
        return true;
    }

    ll::Expected<bool> WebPlugin::unload() {
        if (!this->mImpl->options.ModuleEnabled)
            return false;

        if (this->mImpl->mRegistered.load(std::memory_order_acquire))
            this->unlistenEvent();

        this->mImpl->mTimerManager->cancelAndWaitAll();
        if (this->mImpl->mDispatch)
            this->mImpl->mDispatch->stop();
        if (this->mImpl->mServer) {
            this->mImpl->mServer->stop();
            this->mImpl->mServer.reset();
        }

        this->mImpl->mRegistered.store(false, std::memory_order_release);
        this->mImpl->mLoaded.store(false, std::memory_order_release);

        this->mImpl->mDispatch.reset();
        this->mImpl->mHub.reset();
        this->mImpl->mAuth.reset();
        this->mImpl->mDelivery.reset();
        this->mImpl->mStore.reset();
        this->mImpl->db.reset();
        this->mImpl->logger.reset();
        this->mImpl->options = {};
        this->mImpl->mRankingsDirty.store(true, std::memory_order_relaxed);
        this->mImpl->mLastRankingRefresh.store(0, std::memory_order_relaxed);
        this->mImpl->mStartedAt = {};
        this->mImpl->mLastPresence.clear();

        return true;
    }
}
