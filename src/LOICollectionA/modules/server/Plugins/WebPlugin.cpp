#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include <fmt/core.h>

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

    void WebPlugin::refreshSnapshots() {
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

        std::string presenceKey;
        {
            std::unique_lock lock(this->mImpl->mSnapshotMutex);
            this->mImpl->mOnlineNames = std::move(names);
            this->mImpl->mOnlineUuids = std::move(uuids);
            this->mImpl->mWealthRanking = std::move(wealth);
            this->mImpl->mStoreRanking = std::move(stores);

            presenceKey = std::to_string(this->mImpl->mOnlineNames.size());
            for (const auto& name : this->mImpl->mOnlineNames)
                presenceKey += "|" + name;
        }

        if (presenceKey != this->mImpl->mLastPresence) {
            this->mImpl->mLastPresence = presenceKey;
            this->broadcastPresence();
        }
    }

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

            this->mImpl->mStore->createBindCode(WebAuth::hashSecret(code), uuid, name, now + ttl, now)
                .transform([&origin, &output, code, ttl]() -> void {
                    output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.web.bind.code")), code, ttl);
                })
                .or_else([this, &origin, &output](ll::Error e) -> ll::Expected<void> {
                    if (this->mImpl->logger)
                        e.log(*this->mImpl->logger);
                    output.error(tr(origin.getLocaleCode(), "commands.web.bind.failed"));
                    return {};
                });
        });
    }

    namespace WebPluginDetail {
        std::string jsonEscape(const std::string& text) {
            std::string out;
            out.reserve(text.size() + 8);
            for (unsigned char c : text) {
                switch (c) {
                    case '"': out += "\\\""; break;
                    case '\\': out += "\\\\"; break;
                    case '\b': out += "\\b"; break;
                    case '\f': out += "\\f"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default:
                        if (c < 0x20) {
                            static const char* digits = "0123456789abcdef";
                            out += "\\u00";
                            out.push_back(digits[(c >> 4) & 0x0F]);
                            out.push_back(digits[c & 0x0F]);
                        } else {
                            out.push_back(static_cast<char>(c));
                        }
                }
            }
            return out;
        }

        bool hasEmptySlot(Player& player) {
            auto& inventory = player.mInventory->mInventory;
            for (int slot = 0; slot < inventory->getContainerSize(); ++slot) {
                ItemStack item = inventory->getItem(slot);
                if (!item || item.isNull())
                    return true;
            }
            return false;
        }

        void processDeliveries(WebStore& store, Player& player, observer<ll::io::Logger> logger) {
            std::string uuid = player.getUuid().asString();
            auto deliveries = store.listDeliveries(uuid);
            if (!deliveries.has_value()) {
                if (logger)
                    deliveries.error().log(*logger);
                return;
            }

            for (const auto& delivery : deliveries.value()) {
                auto tag = CompoundTag::fromSnbt(delivery.itemData);
                if (!tag) {
                    if (logger)
                        logger->error("Web delivery {} has invalid item data", delivery.id);
                    static_cast<void>(store.deleteDelivery(delivery.id));
                    continue;
                }

                ItemStack itemStack = ItemStack::fromTag(tag->mTags);
                if (!itemStack || itemStack.isNull()) {
                    if (logger)
                        logger->error("Web delivery {} could not build item", delivery.id);
                    static_cast<void>(store.deleteDelivery(delivery.id));
                    continue;
                }

                if (!hasEmptySlot(player)) {
                    player.sendMessage(tr({}, "web.delivery.full"));
                    break;
                }

                InventoryUtils::giveItem(player, itemStack, static_cast<int>(itemStack.mCount));
                player.refreshInventory();
                static_cast<void>(store.deleteDelivery(delivery.id));
                player.sendMessage(fmt::format(fmt::runtime(tr({}, "web.delivery.received")), delivery.name));

                if (logger)
                    logger->info("Web delivery {} delivered to {}", delivery.id, delivery.name);
            }
        }
    }

    std::string WebPlugin::buildPresenceJson() const {
        std::string namesJson;
        int count = 0;
        {
            std::shared_lock lock(this->mImpl->mSnapshotMutex);
            count = static_cast<int>(this->mImpl->mOnlineNames.size());
            for (const auto& name : this->mImpl->mOnlineNames) {
                if (!namesJson.empty())
                    namesJson += ",";
                namesJson += "\"" + WebPluginDetail::jsonEscape(name) + "\"";
            }
        }
        return "{\"online\":" + std::to_string(count) + ",\"players\":[" + namesJson + "]}";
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
            this->refreshSnapshots();
            if (this->mImpl->mStore)
                WebPluginDetail::processDeliveries(*this->mImpl->mStore, event.self(), this->mImpl->logger.get());
        });
        this->mImpl->PlayerDisconnectEventListener = eventBus.emplaceListener<ll::event::PlayerDisconnectEvent>([this](ll::event::PlayerDisconnectEvent& event) mutable -> void {
            if (event.self().isSimulatedPlayer())
                return;
            this->refreshSnapshots();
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
            this->mImpl->mHub->appendChat(message);

            std::string data = "{\"id\":\"" + WebPluginDetail::jsonEscape(message.id)
                + "\",\"uuid\":\"" + WebPluginDetail::jsonEscape(message.uuid)
                + "\",\"name\":\"" + WebPluginDetail::jsonEscape(message.name)
                + "\",\"content\":\"" + WebPluginDetail::jsonEscape(message.content)
                + "\",\"formatted\":\"" + WebPluginDetail::jsonEscape(message.formatted)
                + "\",\"time\":" + std::to_string(message.time)
                + "}";
            this->mImpl->mHub->broadcast("chat.message", data);
        });
        this->mImpl->WalletTransferEventListener = eventBus.emplaceListener<LOICollection::server::Events::WalletTransferEvent>([this](LOICollection::server::Events::WalletTransferEvent& event) mutable -> void {
            if (!this->mImpl->mHub)
                return;

            long long time = event.getTime() / 1000000000LL;
            std::string data = "{\"fromUuid\":\"" + WebPluginDetail::jsonEscape(event.getFromUuid())
                + "\",\"fromName\":\"" + WebPluginDetail::jsonEscape(event.getFromName())
                + "\",\"toUuid\":\"" + WebPluginDetail::jsonEscape(event.getToUuid())
                + "\",\"toName\":\"" + WebPluginDetail::jsonEscape(event.getToName())
                + "\",\"amount\":" + std::to_string(event.getAmount())
                + ",\"fee\":" + std::to_string(event.getFee())
                + ",\"type\":\"" + WebPluginDetail::jsonEscape(event.getType())
                + "\",\"time\":" + std::to_string(time)
                + "}";
            this->mImpl->mHub->sendToUuid(event.getFromUuid(), "wallet.transfer", data);
            if (event.getToUuid() != event.getFromUuid())
                this->mImpl->mHub->sendToUuid(event.getToUuid(), "wallet.transfer", data);
        });
        this->mImpl->MarketItemSoldEventListener = eventBus.emplaceListener<LOICollection::server::Events::MarketItemSoldEvent>([this](LOICollection::server::Events::MarketItemSoldEvent& event) mutable -> void {
            if (!this->mImpl->mHub)
                return;

            long long time = event.getTime() / 1000000000LL;
            std::string data = "{\"itemName\":\"" + WebPluginDetail::jsonEscape(event.getItemName())
                + "\",\"price\":" + std::to_string(event.getPrice())
                + ",\"tax\":" + std::to_string(event.getTax())
                + ",\"buyerUuid\":\"" + WebPluginDetail::jsonEscape(event.getBuyerUuid())
                + "\",\"sellerUuid\":\"" + WebPluginDetail::jsonEscape(event.getSellerUuid())
                + "\",\"time\":" + std::to_string(time)
                + "}";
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
        if (!ServiceProvider::getInstance().getService<ReadOnlyWrapper<Config::C_Config>>("Config")->get().ServerConfig.Plugins.Web.ModuleEnabled)
            return false;

        auto dataPath = std::filesystem::path(ServiceProvider::getInstance().getService<std::string>("DataPath")->data());

        auto localDb = BlockRepository::open((dataPath / "web.db").string(), 4);
        if (!localDb)
            return ll::makeStringError(localDb.error().message());
        this->mImpl->db = std::move(localDb.value());
        this->mImpl->logger = ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA");
        this->mImpl->options = ServiceProvider::getInstance().getService<ReadOnlyWrapper<Config::C_Config>>("Config")->get().ServerConfig.Plugins.Web;

        this->mImpl->mStore = std::make_shared<WebStore>(this->mImpl->db, this->mImpl->logger);
        this->mImpl->mAuth = std::make_shared<WebAuth>(this->mImpl->mStore.get(), this->mImpl->options, this->mImpl->logger);
        this->mImpl->mHub = std::make_shared<WebHub>(static_cast<std::size_t>(std::max(1, this->mImpl->options.ChatHistorySize)));
        this->mImpl->mDispatch = std::make_shared<WebDispatch>(this->mImpl->options.DispatchTimeoutMs);
        this->mImpl->mLimiter = std::make_shared<WebRateLimiter>(1024);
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

        this->mImpl->mTimerManager->loopSchedule("web_snapshot_refresh", std::chrono::seconds(2), [this]() -> void {
            this->refreshSnapshots();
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
        this->mImpl->mStore.reset();
        this->mImpl->db.reset();
        this->mImpl->logger.reset();
        this->mImpl->options = {};

        return true;
    }
}
