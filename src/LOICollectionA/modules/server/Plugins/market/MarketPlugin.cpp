#include <cmath>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <chrono>
#include <limits>
#include <memory>
#include <string>
#include <vector>
#include <utility>
#include <algorithm>
#include <filesystem>
#include <unordered_map>

#include <fmt/core.h>

#include <ll/api/Expected.h>
#include <ll/api/io/Logger.h>
#include <ll/api/io/LoggerRegistry.h>

#include <ll/api/thread/ServerThreadExecutor.h>
#include <ll/api/base/Containers.h>

#include <ll/api/service/Bedrock.h>
#include <ll/api/command/Command.h>
#include <ll/api/command/CommandHandle.h>
#include <ll/api/command/CommandRegistrar.h>
#include <ll/api/event/EventBus.h>
#include <ll/api/event/ListenerBase.h>
#include <ll/api/event/player/PlayerJoinEvent.h>

#include <mc/deps/nbt/Tag.h>
#include <mc/deps/nbt/CompoundTag.h>

#include <mc/network/packet/TextPacket.h>

#include <mc/world/level/Level.h>
#include <mc/world/actor/player/Player.h>
#include <mc/world/actor/player/PlayerInventory.h>
#include <mc/world/actor/player/Inventory.h>

#include <mc/world/item/ItemStack.h>
#include <mc/world/item/SaveContext.h>
#include <mc/world/item/SaveContextFactory.h>

#include <mc/server/commands/CommandOrigin.h>
#include <mc/server/commands/CommandOutput.h>
#include <mc/server/commands/CommandPermissionLevel.h>

#include "LOICollectionA/include/CallbackUtils.h"
#include "LOICollectionA/include/server/Plugins/LanguagePlugin.h"

#include "LOICollectionA/coro/TimerManager.h"

#include "LOICollectionA/utils/I18nUtils.h"
#include "LOICollectionA/utils/mc-server/InventoryUtils.h"
#include "LOICollectionA/utils/mc-server/ScoreboardUtils.h"
#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/data/sqlite/block/BlockRepository.h"
#include "LOICollectionA/include/server/Plugins/types/market/MarketSchema.h"

#include "LOICollectionA/base/Cache.h"
#include "LOICollectionA/base/ScopeGuard.h"
#include "LOICollectionA/base/Wrapper.h"
#include "LOICollectionA/base/ServiceProvider.h"

#include "LOICollectionA/ConfigPlugin.h"

#include "LOICollectionA/include/form/GUIManager.h"

#include "LOICollectionA/include/server/Plugins/market/MarketPlugin.h"
#include "LOICollectionA/include/server/Plugins/wallet/WalletPlugin.h"
#include "LOICollectionA/include/server/Plugins/market/MarketGui.h"
#include "LOICollectionA/include/server/Plugins/market/MarketStore.h"
#include "LOICollectionA/include/server/Plugins/market/MarketQuote.h"
#include "LOICollectionA/include/server/Plugins/market/MarketWanted.h"
#include "LOICollectionA/include/server/Plugins/market/MarketAuction.h"
#include "LOICollectionA/include/server/Events/modules/MarketItemSoldEvent.h"

using I18nUtilsTools::tr;

namespace LOICollection::server::Plugins {
    using LOICollection::data::FindMode;

    namespace MarketPluginDetail {
        std::string fieldOf(const std::unordered_map<std::string, std::string>& row, const char* key, const char* fallback = "") {
            auto it = row.find(key);
            return it == row.end() ? std::string(fallback) : it->second;
        }

        std::string toLowerAscii(std::string text) {
            for (char& c : text) {
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
            }
            return text;
        }

        bool containsIgnoreCase(const std::string& text, const std::string& query) {
            if (query.empty())
                return true;
            return toLowerAscii(text).find(toLowerAscii(query)) != std::string::npos;
        }

        int parseQuantity(const std::string& snbt) {
            size_t position = snbt.find("Count");
            if (position == std::string::npos)
                return 1;

            size_t colon = snbt.find(':', position + 5);
            if (colon == std::string::npos)
                return 1;

            size_t index = colon + 1;
            while (index < snbt.size() && (snbt[index] == ' ' || snbt[index] == '\t'))
                ++index;

            long long value = 0;
            bool digits = false;
            while (index < snbt.size() && snbt[index] >= '0' && snbt[index] <= '9') {
                value = value * 10 + (snbt[index] - '0');
                digits = true;
                ++index;
            }

            if (!digits || value <= 0)
                return 1;
            return static_cast<int>(std::min<long long>(value, 64));
        }

        std::string encodeCursor(long long timeNs, const std::string& id) {
            return std::to_string(timeNs) + ":" + id;
        }
    }

    struct MarketPlugin::TradeEntry {
        std::string source;
        std::string target;

        MarketTradeType type = MarketTradeType::sell;
    };

    struct MarketPlugin::operation {
        int Days = 0;
        std::string Rate;
    };

    struct MarketPlugin::Impl {
        std::shared_ptr<TimerManager> mTimerManager;

        mutable std::mutex mTradeMutex;
        ll::ConcurrentDenseMap<std::string, TradeEntry> mTrades;
        ll::ConcurrentDenseMap<std::string, TradeEntry> mTradeRequests;
        ll::ConcurrentDenseMap<std::string, bool> mSettling;

        LRUKCache<std::string, std::vector<std::string>> BlacklistCache;
        std::mutex CacheMutex;
        std::uint64_t CacheRevision = 0;

        std::atomic<double> mTaxRate{ 0.0 };
        std::atomic<bool> mTaxRateLoaded{ false };
        std::atomic<std::uint64_t> TaxRevision{ 0 };

        std::atomic<bool> mRegistered{ false };
        std::atomic<bool> mLoaded{ false };

        Config::C_Market options;

        std::shared_ptr<BlockRepository> db;
        std::shared_ptr<BlockRepository> db2;
        std::optional<MarketTable> market;
        std::optional<MarketTaxTable> tax;
        std::optional<ItemTable> item;
        std::optional<MarketBlacklistTable> blacklist;
        std::shared_ptr<ll::io::Logger> logger;

        std::string mGuiPath;
        std::string mGuiTradePath;
        std::string mGuiStorePath;
        std::string mGuiQuotePath;
        std::string mGuiWantedPath;
        std::string mGuiAuctionPath;

        ll::event::ListenerPtr PlayerJoinEventListener;
        ll::event::ListenerPtr MarketItemSoldEventListener;

        std::unique_ptr<MarketStore> mStore;
        std::unique_ptr<MarketQuote> mQuote;
        std::unique_ptr<MarketWanted> mWanted;
        std::unique_ptr<MarketAuction> mAuction;
        std::unique_ptr<MarketGui> mGui;

        Impl() : mTimerManager(std::make_shared<TimerManager>(ll::thread::ServerThreadExecutor::getDefault())),
            BlacklistCache(100, 100) {}

        void refreshCache() {
            auto revision = LOICollection::data::typedTableRevision();
            std::lock_guard lock(this->CacheMutex);
            if (this->CacheRevision == revision)
                return;
            this->BlacklistCache.clear();
            this->CacheRevision = revision;
        }

        bool takeTradeRequest(const std::string& key, TradeEntry& entry) {
            std::lock_guard lock(this->mTradeMutex);
            auto it = this->mTradeRequests.find(key);
            if (it == this->mTradeRequests.end())
                return false;

            entry = it->second;
            this->mTradeRequests.erase(entry.source);
            this->mTradeRequests.erase(entry.target);
            return true;
        }

        bool takeTrade(const std::string& key, TradeEntry& entry) {
            std::lock_guard lock(this->mTradeMutex);
            auto it = this->mTrades.find(key);
            if (it == this->mTrades.end())
                return false;

            entry = it->second;
            this->mTrades.erase(entry.source);
            this->mTrades.erase(entry.target);
            return true;
        }
    };

    MarketPlugin::MarketPlugin() : mImpl(std::make_unique<Impl>()) {};
    MarketPlugin::~MarketPlugin() = default;

    std::shared_ptr<MarketPlugin> MarketPlugin::getShared() {
        static auto instance = std::shared_ptr<MarketPlugin>(new MarketPlugin());
        return instance;
    }

    std::error_code MarketPlugin::makeErrorCode(MarketPluginErrorCode e) {
        static MarketPluginErrorCategory cat;
        return std::error_code{ static_cast<int>(e), cat };
    }

    std::shared_ptr<BlockRepository> MarketPlugin::getDatabase() {
        return this->mImpl->db;
    }

    std::shared_ptr<ll::io::Logger> MarketPlugin::getLogger() {
        return this->mImpl->logger;
    }

    void MarketPlugin::registeryCommand() {
        ll::command::CommandHandle& command = ll::command::CommandRegistrar::getInstance(false)
            .getOrCreateCommand("market", tr({}, "commands.market.description"), CommandPermissionLevel::Any, CommandFlagValue::NotCheat | CommandFlagValue::Async);
        command.overload().text("gui").execute([](CommandOrigin const& origin, CommandOutput& output) -> void {
            Actor* entity = origin.getEntity();
            if (entity == nullptr || !entity->isType(ActorType::Player))
                return output.error(tr(origin.getLocaleCode(), "commands.generic.target"));
            Player& player = *static_cast<Player*>(entity);

            form::GUIManager::getInstance().open("market", "market.open", form::GUIManagerType::CustomForm, player)
                .or_else(modules::defaultErrorHandler<MarketPlugin>);

            output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.generic.ui")), player.getRealName());
        });
        command.overload().text("reload").execute([this](CommandOrigin const& origin, CommandOutput& output) -> void {
            if (origin.getPermissionsLevel() < CommandPermissionLevel::GameDirectors)
                return output.error(tr(origin.getLocaleCode(), "commands.generic.permission"));

            output.success(tr(origin.getLocaleCode(), "commands.generic.reload"));
            
            form::GUIManager::getInstance().load("market", this->mImpl->mGuiPath)
                .and_then([this]() -> ll::Expected<void> {
                    return form::GUIManager::getInstance().load("market.trade", this->mImpl->mGuiTradePath);
                })
                .and_then([this]() -> ll::Expected<void> {
                    return form::GUIManager::getInstance().load("market.store", this->mImpl->mGuiStorePath);
                })
                .and_then([this]() -> ll::Expected<void> {
                    return form::GUIManager::getInstance().load("market.quote", this->mImpl->mGuiQuotePath);
                })
                .and_then([this]() -> ll::Expected<void> {
                    return form::GUIManager::getInstance().load("market.wanted", this->mImpl->mGuiWantedPath);
                })
                .and_then([this]() -> ll::Expected<void> {
                    return form::GUIManager::getInstance().load("market.auction", this->mImpl->mGuiAuctionPath);
                })
                .transform([&origin, &output]() -> void {
                    output.success(tr(origin.getLocaleCode(), "commands.generic.reload.success"));
                })
                .or_else(modules::defaultErrorHandler<MarketPlugin>);
        });
        command.overload<operation>().text("report").optional("Days").execute(
            [this](CommandOrigin const& origin, CommandOutput& output, operation const& param) -> void {
                if (origin.getPermissionsLevel() < CommandPermissionLevel::GameDirectors)
                    return output.error(tr(origin.getLocaleCode(), "commands.generic.permission"));

                int days = param.Days > 0 ? param.Days : 7;

                this->getReport(days)
                    .transform([&origin, &output, days](QuoteReport report) -> void {
                        output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.market.report.header")), days);
                        output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.market.report.count")), report.count);
                        output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.market.report.turnover")), report.turnover);
                        output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.market.report.tax")), report.tax);
                        output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.market.report.sellers")), report.activeSellers);
                    })
                    .or_else(modules::defaultErrorHandler<MarketPlugin>);
            });
        command.overload().text("tax").execute([this](CommandOrigin const& origin, CommandOutput& output) -> void {
            if (origin.getPermissionsLevel() < CommandPermissionLevel::GameDirectors)
                return output.error(tr(origin.getLocaleCode(), "commands.generic.permission"));

            this->getTaxRate()
                .transform([&origin, &output](double rate) -> void {
                    output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.market.tax.show")), rate);
                })
                .or_else(modules::defaultErrorHandler<MarketPlugin>);
        });
        command.overload<operation>().text("tax").required("Rate").execute(
            [this](CommandOrigin const& origin, CommandOutput& output, operation const& param) -> void {
                if (origin.getPermissionsLevel() < CommandPermissionLevel::GameDirectors)
                    return output.error(tr(origin.getLocaleCode(), "commands.generic.permission"));

                double rate = SystemUtils::toDouble(param.Rate, -1.0);

                this->setTaxRate(rate)
                    .transform([&origin, &output, rate]() -> void {
                        output.success(fmt::runtime(tr(origin.getLocaleCode(), "commands.market.tax.set")), rate);
                    })
                    .or_else([&origin, &output](ll::Error) -> ll::Expected<void> {
                        output.error(tr(origin.getLocaleCode(), "commands.market.tax.invalid"));

                        return {};
                    });
            });
    }

    ll::Expected<void> MarketPlugin::registeryUI() {
        return form::GUIManager::getInstance().load("market", this->mImpl->mGuiPath)
            .and_then([this]() -> ll::Expected<void> {
                return form::GUIManager::getInstance().load("market.trade", this->mImpl->mGuiTradePath);
            })
            .and_then([this]() -> ll::Expected<void> {
                return form::GUIManager::getInstance().load("market.store", this->mImpl->mGuiStorePath);
            })
            .and_then([this]() -> ll::Expected<void> {
                return form::GUIManager::getInstance().load("market.quote", this->mImpl->mGuiQuotePath);
            })
            .and_then([this]() -> ll::Expected<void> {
                return form::GUIManager::getInstance().load("market.wanted", this->mImpl->mGuiWantedPath);
            })
            .and_then([this]() -> ll::Expected<void> {
                return form::GUIManager::getInstance().load("market.auction", this->mImpl->mGuiAuctionPath);
            })
            .and_then([this]() -> ll::Expected<void> {
                return this->mImpl->mGui->registerAll(*this);
            });
    }
    void MarketPlugin::listenEvent() {
        ll::event::EventBus& eventBus = ll::event::EventBus::getInstance();
        this->mImpl->PlayerJoinEventListener = eventBus.emplaceListener<ll::event::PlayerJoinEvent>([this](ll::event::PlayerJoinEvent& event) mutable -> void {
            if (event.self().isSimulatedPlayer())
                return;

            std::string uuid = event.self().getUuid().asString();

            this->mImpl->market->has(uuid)
                .and_then([this, uuid, name = event.self().getRealName()](bool exists) -> ll::Expected<void> {
                    if (!exists) {
                        auto named = this->mImpl->market->set(uuid, "name", name);
                        if (!named.has_value())
                            return named;

                        return this->mImpl->market->set(uuid, "score", 0LL);
                    }

                    return {};
                })
                .or_else(modules::defaultErrorHandler<MarketPlugin>);
            
            this->mImpl->market->get<long long>(uuid, "score", 0)
                .and_then([this, uuid, &event](long long mScore) -> ll::Expected<void> {
                    if (mScore <= 0)
                        return {};

                    {
                        std::lock_guard lock(this->mImpl->mTradeMutex);
                        if (this->mImpl->mSettling.contains(uuid))
                            return {};

                        this->mImpl->mSettling[uuid] = true;
                    }
                    auto guard = make_scope_guard([this, uuid]() -> void {
                        std::lock_guard lock(this->mImpl->mTradeMutex);
                        this->mImpl->mSettling.erase(uuid);
                    });

                    ScoreboardUtils::addScore(event.self(), this->mImpl->options.TargetScoreboard, static_cast<int>(mScore));

                    return this->mImpl->market->set(uuid, "score", 0LL)
                        .or_else([this, uuid, mScore, &event](ll::Error e) -> ll::Expected<void> {
                            ScoreboardUtils::reduceScore(event.self(), this->mImpl->options.TargetScoreboard, static_cast<int>(mScore));

                            return ll::Unexpected(std::move(e));
                        });
                })
                .or_else(modules::defaultErrorHandler<MarketPlugin>);
        });
        this->mImpl->MarketItemSoldEventListener = eventBus.emplaceListener<LOICollection::server::Events::MarketItemSoldEvent>([this](LOICollection::server::Events::MarketItemSoldEvent& event) mutable -> void {
            if (!this->mImpl->mQuote)
                return;

            this->mImpl->mQuote->onItemSold(
                event.getItemName(),
                event.getPrice(),
                event.getTax(),
                event.getTime(),
                event.getSellerUuid(),
                event.getBuyerUuid()
            );
        });
    }

    void MarketPlugin::unlistenEvent() {
        ll::event::EventBus& eventBus = ll::event::EventBus::getInstance();
        if (this->mImpl->PlayerJoinEventListener)
            eventBus.removeListener(this->mImpl->PlayerJoinEventListener);
        if (this->mImpl->MarketItemSoldEventListener)
            eventBus.removeListener(this->mImpl->MarketItemSoldEventListener);

        this->mImpl->PlayerJoinEventListener = nullptr;
        this->mImpl->MarketItemSoldEventListener = nullptr;

        this->mImpl->mTimerManager->cancelAndWaitAll();

        std::lock_guard lock(this->mImpl->mTradeMutex);
        this->mImpl->mTrades.clear();
        this->mImpl->mTradeRequests.clear();
        this->mImpl->mSettling.clear();
    }

    ll::Expected<ListingPurchase> MarketPlugin::purchaseListingData(const std::string& id, const std::string& buyerUuid, const std::string& buyerName, const std::function<ll::Expected<void>(long long)>& debit, const std::function<ll::Expected<void>(long long)>& credit) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        auto row = this->getItemData(id);
        if (!row.has_value())
            return ll::Unexpected(row.error());
        if (row->empty())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::ItemNotFound));

        const auto& data = row.value();
        for (const char* column : { "score", "data", "name", "player_uuid" }) {
            if (data.contains(column))
                continue;

            return ll::makeStringError(fmt::format("listing {} has no {} column", id, column));
        }

        long long price = SystemUtils::toLongLong(data.at("score"), 0);
        if (price <= 0)
            return ll::makeStringError("listing has an invalid price");

        std::string sellerUuid = data.at("player_uuid");
        if (sellerUuid.empty())
            return ll::makeStringError("listing has no seller");
        std::string sellerName = MarketPluginDetail::fieldOf(data, "player_name", "Unknown");

        auto debited = debit(price);
        if (!debited.has_value())
            return ll::Unexpected(debited.error());

        auto removed = this->delItem(id);
        if (!removed.has_value()) {
            if (credit)
                credit(price).or_else(modules::defaultErrorHandler<MarketPlugin>);
            return ll::Unexpected(removed.error());
        }

        auto creditSeller = [this, sellerUuid, sellerName, price]() -> ll::Expected<void> {
            auto level = ll::service::getLevel();
            if (level) {
                if (auto seller = level->getPlayer(mce::UUID::fromString(sellerUuid))) {
                    ScoreboardUtils::addScore(*seller, this->mImpl->options.TargetScoreboard, static_cast<int>(std::min<long long>(price, std::numeric_limits<int>::max())));
                    auto wallet = WalletPlugin::getShared();
                    if (wallet->isValid()) {
                        wallet->updateBalanceSnapshot(sellerUuid, ScoreboardUtils::getScore(*seller, this->mImpl->options.TargetScoreboard))
                            .or_else(modules::defaultErrorHandler<MarketPlugin>);
                    }
                    return {};
                }
            }

            auto current = this->mImpl->market->get<long long>(sellerUuid, "score", 0);
            if (!current.has_value())
                return ll::Unexpected(current.error());

            auto tx = this->mImpl->market->tx();
            if (!tx.has_value())
                return ll::Unexpected(tx.error());

            return tx->set(sellerUuid, "score", current.value() + price)
                .and_then([&tx, &sellerUuid, &sellerName]() -> ll::Expected<void> {
                    return tx->set(sellerUuid, "name", sellerName);
                })
                .and_then([&tx]() -> ll::Expected<void> {
                    return tx->commit().transform([](bool) -> void {});
                });
        };

        auto credited = creditSeller();
        if (!credited.has_value()) {
            auto restored = this->mImpl->item->setRow(id, data);
            if (!restored.has_value() && this->getLogger())
                restored.error().log(*this->getLogger());
            if (credit)
                credit(price).or_else(modules::defaultErrorHandler<MarketPlugin>);
            if (this->getLogger())
                credited.error().log(*this->getLogger());
            return ll::Unexpected(credited.error());
        }

        long long timeNs = SystemUtils::toLongLong(SystemUtils::getCurrentTimestamp(), 0);
        int score = static_cast<int>(std::min<long long>(price, std::numeric_limits<int>::max()));
        ll::event::EventBus::getInstance().publish(LOICollection::server::Events::MarketItemSoldEvent(
            data.at("name"), score, 0, buyerUuid, sellerUuid, timeNs
        ));

        if (this->getLogger())
            this->getLogger()->info("Market listing sold: buyer={} listing={} item={} price={}", buyerName, id, data.at("name"), price);

        return ListingPurchase{ id, data.at("name"), data.at("data"), sellerUuid, sellerName, price };
    }

    ll::Expected<ListingPurchase> MarketPlugin::buyListingHeadless(const std::string& buyerUuid, const std::string& buyerName, const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        auto wallet = WalletPlugin::getShared();
        if (!wallet->isValid())
            return ll::makeErrorCodeError(WalletPlugin::makeErrorCode(WalletPluginErrorCode::Invalid));

        auto debit = [wallet, buyerUuid](long long price) -> ll::Expected<void> {
            return wallet->debit(buyerUuid, price);
        };
        auto credit = [wallet, buyerUuid](long long price) -> ll::Expected<void> {
            return wallet->credit(buyerUuid, price);
        };

        return this->purchaseListingData(id, buyerUuid, buyerName, debit, credit);
    }

    ll::Expected<ListingPage> MarketPlugin::getListingsPage(const std::string& query, const std::string& sort, const std::string& before, int limit) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        auto rows = this->mImpl->item->getRows();
        if (!rows.has_value())
            return ll::Unexpected(rows.error());

        std::vector<ListingSummary> items;
        items.reserve(rows->size());
        for (const auto& [id, row] : rows.value()) {
            ListingSummary item;
            item.id = id;
            item.name = MarketPluginDetail::fieldOf(row, "name");
            item.icon = MarketPluginDetail::fieldOf(row, "icon");
            item.introduce = MarketPluginDetail::fieldOf(row, "introduce");
            item.sellerUuid = MarketPluginDetail::fieldOf(row, "player_uuid");
            item.sellerName = MarketPluginDetail::fieldOf(row, "player_name", "Unknown");
            item.price = SystemUtils::toLongLong(MarketPluginDetail::fieldOf(row, "score", "0"), 0);
            item.quantity = MarketPluginDetail::parseQuantity(MarketPluginDetail::fieldOf(row, "data"));
            item.timeNs = SystemUtils::toLongLong(id, 0);

            if (!query.empty()
                && !MarketPluginDetail::containsIgnoreCase(item.name, query)
                && !MarketPluginDetail::containsIgnoreCase(item.introduce, query))
                continue;

            items.push_back(std::move(item));
        }

        bool hasCursor = false;
        long long cursorTime = 0;
        std::string cursorId;
        if (!before.empty()) {
            size_t separator = before.find(':');
            if (separator != std::string::npos) {
                cursorTime = SystemUtils::toLongLong(before.substr(0, separator), -1);
                if (cursorTime >= 0) {
                    cursorId = before.substr(separator + 1);
                    hasCursor = true;
                }
            }
        }

        if (hasCursor) {
            std::vector<ListingSummary> filtered;
            filtered.reserve(items.size());
            for (auto& item : items) {
                if (item.timeNs < cursorTime || (item.timeNs == cursorTime && item.id < cursorId))
                    filtered.push_back(std::move(item));
            }
            items = std::move(filtered);
        }

        std::string order = sort.empty() ? std::string("new") : MarketPluginDetail::toLowerAscii(sort);
        std::sort(items.begin(), items.end(), [&order](const ListingSummary& left, const ListingSummary& right) {
            if (order == "price_asc") {
                if (left.price != right.price)
                    return left.price < right.price;
            } else if (order == "price_desc") {
                if (left.price != right.price)
                    return left.price > right.price;
            } else if (order == "name") {
                std::string leftName = MarketPluginDetail::toLowerAscii(left.name);
                std::string rightName = MarketPluginDetail::toLowerAscii(right.name);
                if (leftName != rightName)
                    return leftName < rightName;
            }

            if (left.timeNs != right.timeNs)
                return left.timeNs > right.timeNs;
            return left.id > right.id;
        });

        int maxItems = std::clamp(limit <= 0 ? 20 : limit, 1, 50);
        size_t take = std::min(items.size(), static_cast<size_t>(maxItems));

        ListingPage page;
        page.items.assign(items.begin(), items.begin() + static_cast<std::ptrdiff_t>(take));
        page.hasMore = items.size() > take;
        if (page.hasMore && !page.items.empty()) {
            const auto& last = page.items.back();
            page.nextCursor = MarketPluginDetail::encodeCursor(last.timeNs, last.id);
        }
        return page;
    }

    ll::Expected<std::vector<ListingSummary>> MarketPlugin::getListingsBySeller(const std::string& uuid) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        auto rows = this->mImpl->item->getRows(FindMode::And, {
            { ItemCol::player_uuid, uuid }
        });
        if (!rows.has_value())
            return ll::Unexpected(rows.error());

        std::vector<ListingSummary> items;
        items.reserve(rows->size());
        for (const auto& [id, row] : rows.value()) {
            ListingSummary item;
            item.id = id;
            item.name = MarketPluginDetail::fieldOf(row, "name");
            item.icon = MarketPluginDetail::fieldOf(row, "icon");
            item.introduce = MarketPluginDetail::fieldOf(row, "introduce");
            item.sellerUuid = MarketPluginDetail::fieldOf(row, "player_uuid");
            item.sellerName = MarketPluginDetail::fieldOf(row, "player_name", "Unknown");
            item.price = SystemUtils::toLongLong(MarketPluginDetail::fieldOf(row, "score", "0"), 0);
            item.quantity = MarketPluginDetail::parseQuantity(MarketPluginDetail::fieldOf(row, "data"));
            item.timeNs = SystemUtils::toLongLong(id, 0);
            items.push_back(std::move(item));
        }

        std::sort(items.begin(), items.end(), [](const ListingSummary& left, const ListingSummary& right) {
            if (left.timeNs != right.timeNs)
                return left.timeNs > right.timeNs;
            return left.id > right.id;
        });
        return items;
    }

    ll::Expected<std::vector<std::pair<std::string, std::unordered_map<std::string, std::string>>>> MarketPlugin::getAllStores() {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        auto rows = this->mImpl->mStore->stores().getRows();
        if (!rows.has_value())
            return ll::Unexpected(rows.error());

        std::vector<std::pair<std::string, std::unordered_map<std::string, std::string>>> stores;
        stores.reserve(rows->size());
        for (const auto& [id, row] : rows.value())
            stores.emplace_back(id, row);
        return stores;
    }

    ll::Expected<bool> MarketPlugin::buyItem(Player& player, const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        std::string buyerUuid = player.getUuid().asString();
        std::string buyerName = player.getRealName();
        std::string scoreboard = this->mImpl->options.TargetScoreboard;

        auto debit = [&player, scoreboard](long long price) -> ll::Expected<void> {
            if (ScoreboardUtils::getScore(player, scoreboard) < price)
                return ll::makeErrorCodeError(WalletPlugin::makeErrorCode(WalletPluginErrorCode::InsufficientBalance));

            ScoreboardUtils::reduceScore(player, scoreboard, static_cast<int>(std::min<long long>(price, std::numeric_limits<int>::max())));
            return {};
        };
        auto credit = [&player, scoreboard](long long price) -> ll::Expected<void> {
            ScoreboardUtils::addScore(player, scoreboard, static_cast<int>(std::min<long long>(price, std::numeric_limits<int>::max())));
            return {};
        };

        auto purchased = this->purchaseListingData(id, buyerUuid, buyerName, debit, credit);
        if (!purchased.has_value()) {
            if (purchased.error().isA<ll::ErrorCodeError>()) {
                auto ec = purchased.error().as<ll::ErrorCodeError>().ec;
                if (ec == makeErrorCode(MarketPluginErrorCode::ItemNotFound)
                    || ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::InsufficientBalance))
                    return false;
            }

            return ll::Unexpected(purchased.error());
        }

        const auto& data = purchased.value();
        ItemStack itemStack = ItemStack::fromTag(CompoundTag::fromSnbt(data.itemData)->mTags);
        InventoryUtils::giveItem(player, itemStack, static_cast<int>(itemStack.mCount));
        player.refreshInventory();

        if (this->getLogger())
            this->getLogger()->info(fmt::runtime(LOICollectionAPI::CallbackUtils::getInstance().translate(tr({}, "market.log2"), player)), data.itemName);

        if (auto seller = ll::service::getLevel()->getPlayer(mce::UUID::fromString(data.sellerUuid))) {
            LanguagePlugin::getShared()->getLanguage(*seller)
                .transform([&data, seller](const std::string& language) -> bool {
                    seller->sendMessage(fmt::format(fmt::runtime(tr(language, "market.gui.sell.sellItem.tips1")), data.itemName));
                    return true;
                })
                .or_else(modules::defaultErrorHandler<MarketPlugin, bool>);
        }

        return true;
    }

    ll::Expected<bool> MarketPlugin::offshelfItem(Player& player, const std::string& id, bool returnItem) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->getItemData(id)
            .and_then([this, id, returnItem, &player](std::unordered_map<std::string, std::string> data) -> ll::Expected<bool> {
                if (!canOperate(player, data.at("player_uuid")))
                    return false;

                if (returnItem) {
                    ItemStack mItemStack = ItemStack::fromTag(CompoundTag::fromSnbt(data.at("data"))->mTags);
                    InventoryUtils::giveItem(player, mItemStack, static_cast<int>(mItemStack.mCount));
                }

                return LanguagePlugin::getShared()->getLanguage(player)
                    .and_then([this, id, &data, &player](const std::string& language) -> ll::Expected<void> {
                        player.sendMessage(fmt::format(fmt::runtime(tr(language, "market.gui.sell.sellItem.tips2")), data.at("name")));

                        return this->delItem(id);
                    })
                    .transform([this, &data, &player]() -> bool {
                        this->getLogger()->info(fmt::runtime(LOICollectionAPI::CallbackUtils::getInstance().translate(tr({}, "market.log3"), player)), data.at("name"));

                        return true;
                    });
            });
    }
    
    ll::Expected<bool> MarketPlugin::sellItem(Player& player, int slot, const std::string& name, const std::string& icon, const std::string& intr, int score) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        ItemStack mItemStack = player.mInventory->mInventory->getItem(slot);
        if (!mItemStack || mItemStack.isNull())
            return false;

        if (std::find(this->mImpl->options.ProhibitedItems.begin(), this->mImpl->options.ProhibitedItems.end(), mItemStack.getTypeName()) != this->mImpl->options.ProhibitedItems.end())
            return false;

        std::string mName = name.empty() ? mItemStack.getName() : name;

        return this->guardPriceRange(player, mName, score)
            .and_then([this, &player, &mItemStack, &name, &icon, &intr, score, slot](bool allowed) -> ll::Expected<bool> {
                if (!allowed)
                    return false;

                return this->addItem(player, mItemStack, name, icon, intr, score)
                    .transform([&player, slot]() -> bool {
                        player.mInventory->mInventory->removeItem(slot, 64);
                        player.refreshInventory();

                        return true;
                    });
            });
    }

    ll::Expected<void> MarketPlugin::addBlacklist(Player& player, Player& target) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        std::string mObject = player.getUuid().asString();
        std::string mTargetObject = target.getUuid().asString();
        std::string mTimestamp = SystemUtils::getCurrentTimestamp();

        std::unordered_map<std::string, std::string> mData = {
            { "name", target.getRealName() },
            { "target", mTargetObject },
            { "author", mObject },
            { "time", mTimestamp }
        };

        return this->mImpl->blacklist->setRow(mTimestamp, mData)
            .transform([this, mObject, mTargetObject, mTimestamp, &player]() -> void {
                this->getLogger()->info(fmt::runtime(LOICollectionAPI::CallbackUtils::getInstance().translate(tr({}, "market.log4"), player)), mTargetObject);

                this->mImpl->BlacklistCache.update(mObject, [mTimestamp](std::shared_ptr<std::vector<std::string>> mList) -> void {
                    mList->push_back(mTimestamp);
                });
            });
    }

    ll::Expected<void> MarketPlugin::addItem(Player& player, ItemStack& item, const std::string& name, const std::string& icon, const std::string& intr, int score) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        std::string mTimestamp = SystemUtils::getCurrentTimestamp();

        std::unordered_map<std::string, std::string> mData = {
            { "name", name },
            { "icon", icon },
            { "introduce", intr },
            { "data", item.save(*SaveContextFactory::createCloneSaveContext())->toSnbt(SnbtFormat::Minimize, 0) },
            { "player_name", player.getRealName() },
            { "player_uuid", player.getUuid().asString() }
        };

        auto tx = this->mImpl->item->tx();
        if (!tx.has_value())
            return ll::Unexpected(tx.error());

        for (const auto& [mColumn, mValue] : mData) {
            auto setResult = tx->set(mTimestamp, mColumn, mValue);
            if (!setResult.has_value()) {
                static_cast<void>(tx->rollback());

                return ll::Unexpected(setResult.error());
            }
        }

        auto scoreResult = tx->set(mTimestamp, "score", static_cast<long long>(score));
        if (!scoreResult.has_value()) {
            static_cast<void>(tx->rollback());

            return ll::Unexpected(scoreResult.error());
        }

        auto commitResult = tx->commit();
        if (!commitResult.has_value()) {
            static_cast<void>(tx->rollback());

            return ll::Unexpected(commitResult.error());
        }

        this->getLogger()->info(fmt::runtime(LOICollectionAPI::CallbackUtils::getInstance().translate(tr({}, "market.log2"), player)), name);

        return {};
    }

    ll::Expected<void> MarketPlugin::delBlacklist(Player& player, const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->hasBlacklist(player, id)
            .and_then([this, id](bool exists) -> ll::Expected<void> {
                if (!exists) {
                    this->getLogger()->warn(fmt::runtime(tr({}, "console.log.error.object")), this->getName());

                    return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::BlacklistNotFound));
                }

                return this->mImpl->blacklist->del(id);
            })
            .transform([this, id, &player]() -> void {
                this->getLogger()->info(fmt::runtime(LOICollectionAPI::CallbackUtils::getInstance().translate(tr({}, "market.log5"), player)), id);

                this->mImpl->BlacklistCache.update(player.getUuid().asString(), [id](std::shared_ptr<std::vector<std::string>> mList) -> void {
                    mList->erase(std::remove(mList->begin(), mList->end(), id), mList->end());
                });
            });
    }

    ll::Expected<void> MarketPlugin::delItem(const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->hasItem(id)
            .and_then([this, id](bool exists) -> ll::Expected<void> {
                if (!exists) {
                    this->getLogger()->warn(fmt::runtime(tr({}, "console.log.error.object")), this->getName());

                    return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::ItemNotFound));
                }

                return this->mImpl->item->del(id);
            });
    }

    ll::Expected<void> MarketPlugin::setExecutor(const ll::coro::Executor& executor) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        this->mImpl->mTimerManager->setExecutor(executor);

        return {};
    }

    ll::Expected<bool> MarketPlugin::acceptRequest(Player& player) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        std::string mObject = player.getUuid().asString();
        TradeEntry mEntry;
        {
            std::lock_guard lock(this->mImpl->mTradeMutex);
            auto it = this->mImpl->mTradeRequests.find(mObject);
            if (it == this->mImpl->mTradeRequests.end())
                return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::RequestNotFound));

            mEntry = it->second;
        }

        Player* sourcePlayer = ll::service::getLevel()->getPlayer(mce::UUID::fromString(mEntry.source));
        if (!sourcePlayer) {
            return LanguagePlugin::getShared()->getLanguage(player)
                .transform([&player](const std::string& language) -> bool {
                    player.sendMessage(tr(language, "market.gui.error"));

                    return false;
                });
        }

        auto languageResult = LanguagePlugin::getShared()->getLanguage(*sourcePlayer);
        if (!languageResult.has_value())
            return ll::Unexpected(languageResult.error());

        sourcePlayer->sendMessage(tr(languageResult.value(), "market.yes.tips"));

        auto& mover = (mEntry.type == MarketTradeType::sell) ? player : *sourcePlayer;
        auto moverLanguage = LanguagePlugin::getShared()->getLanguage(mover);
        if (!moverLanguage.has_value())
            return ll::Unexpected(moverLanguage.error());

        mover.sendMessage(tr(moverLanguage.value(), "market.tips4"));

        TradeEntry claimed;
        if (!this->mImpl->takeTradeRequest(mObject, claimed))
            return false;

        this->mImpl->mTimerManager->cancel(mEntry.source);

        if (auto result = this->sendTrade(*sourcePlayer, player, mEntry.type); !result.has_value())
            return ll::Unexpected(result.error());

        return true;
    }

    ll::Expected<bool> MarketPlugin::rejectRequest(Player& player) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        std::string mObject = player.getUuid().asString();
        TradeEntry mEntry;
        if (!this->mImpl->takeTradeRequest(mObject, mEntry))
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::RequestNotFound));

        if (Player* sourcePlayer = ll::service::getLevel()->getPlayer(mce::UUID::fromString(mEntry.source)); sourcePlayer) {
            auto language = LanguagePlugin::getShared()->getLanguage(*sourcePlayer);
            if (!language.has_value())
                return ll::Unexpected(language.error());

            sourcePlayer->sendMessage(tr(language.value(), "market.no.tips"));
        }

        this->mImpl->mTimerManager->cancel(mEntry.source);

        return true;
    }

    ll::Expected<bool> MarketPlugin::cancelRequest(Player& player) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        TradeEntry mEntry;
        if (!this->mImpl->takeTradeRequest(player.getUuid().asString(), mEntry))
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::RequestNotFound));

        this->mImpl->mTimerManager->cancel(mEntry.source);

        return true;
    }

    ll::Expected<bool> MarketPlugin::acceptTrade(Player& player, int slot, int score) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        std::string mObject = player.getUuid().asString();
        TradeEntry mEntry;
        {
            std::lock_guard lock(this->mImpl->mTradeMutex);
            auto it = this->mImpl->mTrades.find(mObject);
            if (it == this->mImpl->mTrades.end())
                return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::TradeNotFound));

            mEntry = it->second;
        }

        ItemStack mItemStack = player.getInventory().getItem(slot);
        if (!mItemStack || mItemStack.isNull())
            return false;

        Player* mPlayer = (mEntry.source == mObject) ?
            ll::service::getLevel()->getPlayer(mce::UUID::fromString(mEntry.target)) :
            ll::service::getLevel()->getPlayer(mce::UUID::fromString(mEntry.source));

        if (!mPlayer)
            return false;

        if (ScoreboardUtils::getScore(*mPlayer, this->mImpl->options.TargetScoreboard) < score || score <= 0)
            return false;

        TradeEntry claimed;
        if (!this->mImpl->takeTrade(mObject, claimed))
            return false;

        player.mInventory->mInventory->removeItem(slot, 64);
        mPlayer->getInventory().addItem(mItemStack);

        player.refreshInventory();
        mPlayer->refreshInventory();

        ScoreboardUtils::addScore(player, this->mImpl->options.TargetScoreboard, score);
        ScoreboardUtils::reduceScore(*mPlayer, this->mImpl->options.TargetScoreboard, score);

        this->mImpl->mTimerManager->cancel(mEntry.source + "_trade");

        return true;
    }

    ll::Expected<bool> MarketPlugin::cancelTrade(Player& player) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        std::string mObject = player.getUuid().asString();
        TradeEntry mEntry;
        if (!this->mImpl->takeTrade(mObject, mEntry))
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::TradeNotFound));

        Player* mPlayer = (mEntry.source == mObject) ?
            ll::service::getLevel()->getPlayer(mce::UUID::fromString(mEntry.target)) :
            ll::service::getLevel()->getPlayer(mce::UUID::fromString(mEntry.source));
        if (mPlayer) {
            auto language = LanguagePlugin::getShared()->getLanguage(*mPlayer);
            if (!language.has_value())
                return ll::Unexpected(language.error());

            mPlayer->sendMessage(tr(language.value(), "market.tips6"));
        }

        this->mImpl->mTimerManager->cancel(mEntry.source + "_trade");

        this->getLogger()->info(fmt::runtime(tr({}, "market.log8")), player.getRealName());

        return true;
    }

    ll::Expected<void> MarketPlugin::sendRequest(Player& player, Player& target, MarketTradeType type) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        std::string mObject = player.getUuid().asString();
        std::string mTargetObject = target.getUuid().asString();

        TradeEntry mEntry{ mObject, mTargetObject, type };
        {
            std::lock_guard lock(this->mImpl->mTradeMutex);
            this->mImpl->mTradeRequests[mObject] = mEntry;
            this->mImpl->mTradeRequests[mTargetObject] = mEntry;
        }

        this->mImpl->mTimerManager->schedule(mObject, std::chrono::seconds(this->mImpl->options.TradeRequestTimeout), [this, mObject, mTargetObject]() -> void {
            TradeEntry entry;
            if (!this->mImpl->takeTradeRequest(mObject, entry))
                return;

            if (Player* mPlayer = ll::service::getLevel()->getPlayer(mce::UUID::fromString(mObject)); mPlayer) {
                LanguagePlugin::getShared()->getLanguage(*mPlayer)
                    .transform([&mPlayer](const std::string& language) -> void {
                        mPlayer->sendMessage(tr(language, "market.tips2"));
                    })
                    .or_else(modules::defaultErrorHandler<MarketPlugin>);
            }

            if (Player* mPlayer = ll::service::getLevel()->getPlayer(mce::UUID::fromString(mTargetObject)); mPlayer) {
                LanguagePlugin::getShared()->getLanguage(*mPlayer)
                    .transform([&mPlayer](const std::string& language) -> void {
                        mPlayer->sendMessage(tr(language, "market.tips2"));
                    })
                    .or_else(modules::defaultErrorHandler<MarketPlugin>);
            }
        });

        return LanguagePlugin::getShared()->getLanguage(player)
            .transform([this, &player, name = target.getRealName()](const std::string& language) -> void {
                player.sendMessage(tr(language, "market.tips1"));

                this->getLogger()->info(fmt::runtime(tr({}, "market.log6")), player.getRealName(), name);
            });
    }

    ll::Expected<void> MarketPlugin::sendTrade(Player& player, Player& target, MarketTradeType type) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        std::string mObject = player.getUuid().asString();
        std::string mTargetObject = target.getUuid().asString();

        TradeEntry mEntry{ mObject, mTargetObject, type };
        {
            std::lock_guard lock(this->mImpl->mTradeMutex);
            this->mImpl->mTrades[mObject] = mEntry;
            this->mImpl->mTrades[mTargetObject] = mEntry;
        }

        this->mImpl->mTimerManager->schedule(mObject + "_trade", std::chrono::seconds(this->mImpl->options.TradeTimeout), [this, mObject, mTargetObject]() -> void {
            TradeEntry entry;
            if (!this->mImpl->takeTrade(mObject, entry))
                return;

            if (Player* mPlayer = ll::service::getLevel()->getPlayer(mce::UUID::fromString(mObject)); mPlayer) {
                LanguagePlugin::getShared()->getLanguage(*mPlayer)
                    .transform([&mPlayer](const std::string& language) -> void {
                        mPlayer->sendMessage(tr(language, "market.tips5"));
                    })
                    .or_else(modules::defaultErrorHandler<MarketPlugin>);
            }

            if (Player* mPlayer = ll::service::getLevel()->getPlayer(mce::UUID::fromString(mTargetObject)); mPlayer) {
                LanguagePlugin::getShared()->getLanguage(*mPlayer)
                    .transform([&mPlayer](const std::string& language) -> void {
                        mPlayer->sendMessage(tr(language, "market.tips5"));
                    })
                    .or_else(modules::defaultErrorHandler<MarketPlugin>);
            }
        });

        this->getLogger()->info(fmt::runtime(tr({}, "market.log7")), player.getRealName(), target.getRealName());

        return {};
    }

    ll::Expected<bool> MarketPlugin::hasTrade(Player& player) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        std::string mObject = player.getUuid().asString();
        std::lock_guard lock(this->mImpl->mTradeMutex);
        return this->mImpl->mTradeRequests.contains(mObject) || this->mImpl->mTrades.contains(mObject);
    }

    ll::Expected<std::string> MarketPlugin::getBlacklist(Player& player, Player& target) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->blacklist->findFirst(FindMode::And, {
            { MarketBlacklistCol::target, target.getUuid().asString() },
            { MarketBlacklistCol::author, player.getUuid().asString() }
        });
    }

    ll::Expected<std::vector<std::string>> MarketPlugin::getBlacklist(Player& player) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->getBlacklist(player.getUuid().asString());
    }

    ll::Expected<std::vector<std::string>> MarketPlugin::getBlacklist(const std::string& target) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        this->mImpl->refreshCache();
        if (auto cached = this->mImpl->BlacklistCache.get(target); cached.has_value())
            return *cached.value();

        return this->mImpl->blacklist->find(FindMode::And, {
            { MarketBlacklistCol::target, target }
        })
            .transform([this, target](const std::vector<std::string>& ids) -> std::vector<std::string> {
                this->mImpl->BlacklistCache.put(target, ids);

                return ids;
            });
    }

    ll::Expected<std::vector<std::string>> MarketPlugin::getItems() {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->item->list();
    }

    ll::Expected<std::vector<std::string>> MarketPlugin::getItems(Player& player) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->item->find(FindMode::And, {
            { ItemCol::player_uuid, player.getUuid().asString() }
        });
    }

    ll::Expected<std::unordered_map<std::string, std::string>> MarketPlugin::getItemData(const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->item->getRow(id);
    }

    ll::Expected<std::unordered_map<std::string, std::string>> MarketPlugin::getBlacklistData(const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->blacklist->getRow(id);
    }

    ll::Expected<std::unordered_map<std::string, std::unordered_map<std::string, std::string>>> MarketPlugin::getItemsData(const std::vector<std::string>& ids) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        std::unordered_map<std::string, std::unordered_map<std::string, std::string>> result;
        result.reserve(ids.size());

        for (const auto& id : ids) {
            auto row = this->mImpl->item->getRow(id);
            if (!row.has_value())
                return ll::Unexpected(row.error());

            result.emplace(id, std::move(row.value()));
        }

        return result;
    }

    ll::Expected<bool> MarketPlugin::hasItem(const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->item->has(id);
    }

    ll::Expected<bool> MarketPlugin::hasBlacklist(Player& player, const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        std::string mObject = player.getUuid().asString();
        this->mImpl->refreshCache();
        if (auto mKeys = this->mImpl->BlacklistCache.get(mObject); mKeys.has_value())
            return std::find(mKeys.value()->begin(), mKeys.value()->end(), id) != mKeys.value()->end();

        return this->mImpl->blacklist->has(id);
    }

    const Config::C_Market& MarketPlugin::getOptions() const {
        return this->mImpl->options;
    }

    ll::Expected<std::vector<std::string>> MarketPlugin::getStoreRanking() {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mStore->getStoreRanking();
    }

    ll::Expected<std::unordered_map<std::string, std::string>> MarketPlugin::getStore(const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mStore->getStore(id);
    }

    ll::Expected<std::unordered_map<std::string, std::string>> MarketPlugin::getStore(Player& player) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mStore->getStore(player);
    }

    ll::Expected<std::vector<std::string>> MarketPlugin::getStoreItems(const std::string& storeId) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mStore->getStoreItems(storeId);
    }

    ll::Expected<std::unordered_map<std::string, std::string>> MarketPlugin::getStoreItemData(const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mStore->getStoreItemData(id);
    }

    ll::Expected<bool> MarketPlugin::hasPurchasedInStore(Player& player, const std::string& storeId) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mStore->hasPurchasedInStore(player, storeId);
    }

    ll::Expected<std::vector<std::string>> MarketPlugin::getReviews(const std::string& storeId, MarketStoreReviewStatus status) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mStore->getReviews(storeId, status);
    }

    ll::Expected<std::unordered_map<std::string, std::string>> MarketPlugin::getReviewData(const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mStore->getReviewData(id);
    }

    StoreTable& MarketPlugin::stores() {
        return this->mImpl->mStore->stores();
    }

    StoreItemTable& MarketPlugin::items() {
        return this->mImpl->mStore->items();
    }

    StoreSaleTable& MarketPlugin::sales() {
        return this->mImpl->mStore->sales();
    }

    StoreReviewTable& MarketPlugin::reviews() {
        return this->mImpl->mStore->reviews();
    }

    ll::Expected<bool> MarketPlugin::createStore(Player& player, const std::string& name, const std::string& icon, const std::string& introduce) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mStore->createStore(player, name, icon, introduce);
    }

    ll::Expected<bool> MarketPlugin::dissolveStore(Player& player) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mStore->dissolveStore(player);
    }

    ll::Expected<bool> MarketPlugin::uploadStoreItem(Player& player, int slot, const std::string& name, const std::string& icon, const std::string& intr, int score) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->guardPriceRange(player, name, score)
            .and_then([this, &player, slot, &name, &icon, &intr, score](bool allowed) -> ll::Expected<bool> {
                if (!allowed)
                    return false;

                return this->mImpl->mStore->uploadStoreItem(player, slot, name, icon, intr, score);
            });
    }

    ll::Expected<bool> MarketPlugin::offshelfStoreItem(Player& player, const std::string& id, bool returnItem) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mStore->offshelfStoreItem(player, id, returnItem);
    }

    ll::Expected<bool> MarketPlugin::buyStoreItem(Player& player, const std::string& id, int count) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mStore->buyStoreItem(player, id, count);
    }

    ll::Expected<bool> MarketPlugin::addReview(Player& player, const std::string& storeId, int rating, const std::string& content) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mStore->addReview(player, storeId, rating, content);
    }

    ll::Expected<bool> MarketPlugin::auditReview(Player& player, const std::string& id, bool approve) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mStore->auditReview(player, id, approve);
    }

    double MarketPlugin::computeStoreScore(const StoreScoreInput& input, const Config::C_Market& options) {
        return MarketStore::computeStoreScore(input, options);
    }

    int MarketPlugin::computeTax(int price, double rate) {
        return static_cast<int>(std::floor(price * rate));
    }

    bool MarketPlugin::isPriceAboveCeiling(int price, int referencePrice, double ratio) {
        if (ratio <= 0.0 || referencePrice <= 0)
            return false;

        return static_cast<double>(price) > static_cast<double>(referencePrice) * ratio;
    }

    ll::Expected<double> MarketPlugin::getTaxRate() {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        auto revision = LOICollection::data::typedTableRevision();
        if (this->mImpl->TaxRevision.exchange(revision, std::memory_order_acq_rel) != revision)
            this->mImpl->mTaxRateLoaded.store(false, std::memory_order_release);

        if (this->mImpl->mTaxRateLoaded.load(std::memory_order_acquire))
            return this->mImpl->mTaxRate.load(std::memory_order_relaxed);

        return this->mImpl->tax->get<double>("rate", "rate", -1.0)
            .transform([this](double value) -> double {
                double rate = value < 0.0
                    ? this->mImpl->options.StoreTransactionTaxRate
                    : value;

                this->mImpl->mTaxRate.store(rate, std::memory_order_relaxed);
                this->mImpl->mTaxRateLoaded.store(true, std::memory_order_release);
                this->mImpl->TaxRevision.store(
                    LOICollection::data::typedTableRevision(), std::memory_order_release
                );

                return rate;
            });
    }

    ll::Expected<void> MarketPlugin::setTaxRate(double rate) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        if (rate < 0.0 || rate > 1.0)
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::TaxRateInvalid));

        return this->mImpl->tax->set("rate", "rate", rate)
            .transform([this, rate]() -> void {
                this->mImpl->mTaxRate.store(rate, std::memory_order_relaxed);
                this->mImpl->mTaxRateLoaded.store(true, std::memory_order_release);
                this->mImpl->TaxRevision.store(
                    LOICollection::data::typedTableRevision(), std::memory_order_release
                );
            });
    }

    bool MarketPlugin::canOperate(Player& player, const std::string& ownerUuid) {
        return ownerUuid == player.getUuid().asString()
            || player.getCommandPermissionLevel() >= CommandPermissionLevel::GameDirectors;
    }

    ll::Expected<bool> MarketPlugin::ensurePositivePrice(Player& player, int price) {
        if (price > 0)
            return true;

        return LanguagePlugin::getShared()->getLanguage(player)
            .transform([&player](const std::string& language) -> bool {
                player.sendMessage(tr(language, "market.gui.price.invalid"));

                return false;
            });
    }

    ll::Expected<bool> MarketPlugin::guardPriceRange(Player& player, const std::string& itemName, int price) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->ensurePositivePrice(player, price)
            .and_then([this, &player, &itemName, price](bool positive) -> ll::Expected<bool> {
                if (!positive)
                    return false;

                double ratio = this->mImpl->options.StorePriceCeilingRatio;
                if (ratio <= 0.0)
                    return true;

                return this->getQuote(itemName)
                    .and_then([&player, price, ratio](std::optional<QuoteInfo> quote) -> ll::Expected<bool> {
                        if (!quote.has_value())
                            return true;

                        int reference = quote->avg30d > 0 ? quote->avg30d : quote->lastPrice;
                        if (!isPriceAboveCeiling(price, reference, ratio))
                            return true;

                        return LanguagePlugin::getShared()->getLanguage(player)
                            .transform([&player, reference](const std::string& language) -> bool {
                                player.sendMessage(fmt::format(fmt::runtime(tr(language, "market.gui.price.ceiling")), reference));

                                return false;
                            });
                    });
            });
    }

    ll::Expected<std::optional<QuoteInfo>> MarketPlugin::getQuote(const std::string& itemName) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mQuote->getQuote(itemName);
    }

    ll::Expected<std::vector<std::pair<std::string, long long>>> MarketPlugin::getTopVolume(int limit, int days) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mQuote->getTopVolume(limit, days);
    }

    ll::Expected<std::vector<std::pair<std::string, long long>>> MarketPlugin::getTopTurnover(int limit, int days) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mQuote->getTopTurnover(limit, days);
    }

    ll::Expected<QuoteReport> MarketPlugin::getReport(int days) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mQuote->getReport(days);
    }

    ll::Expected<bool> MarketPlugin::createWanted(Player& player, int slot, const std::string& name, int unitPrice, int amount) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->guardPriceRange(player, name, unitPrice)
            .and_then([this, &player, slot, &name, unitPrice, amount](bool allowed) -> ll::Expected<bool> {
                if (!allowed)
                    return false;

                return this->mImpl->mWanted->createWanted(player, slot, name, unitPrice, amount);
            });
    }

    ll::Expected<bool> MarketPlugin::cancelWanted(Player& player, const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mWanted->cancelWanted(player, id);
    }

    ll::Expected<bool> MarketPlugin::fillWanted(Player& player, const std::string& id, int amount) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mWanted->fillWanted(player, id, amount);
    }

    ll::Expected<std::vector<std::string>> MarketPlugin::getWantedList() {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mWanted->getWantedList();
    }

    ll::Expected<std::vector<std::string>> MarketPlugin::getWantedItems(Player& player) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mWanted->getWantedItems(player);
    }

    ll::Expected<std::unordered_map<std::string, std::string>> MarketPlugin::getWantedData(const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mWanted->getWantedData(id);
    }

    ll::Expected<bool> MarketPlugin::createAuction(Player& player, int slot, const std::string& name, int startPrice, int durationSeconds) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->guardPriceRange(player, name, startPrice)
            .and_then([this, &player, slot, &name, startPrice, durationSeconds](bool allowed) -> ll::Expected<bool> {
                if (!allowed)
                    return false;

                return this->mImpl->mAuction->createAuction(player, slot, name, startPrice, durationSeconds);
            });
    }

    ll::Expected<bool> MarketPlugin::bidAuction(Player& player, const std::string& id, int price) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mAuction->bidAuction(player, id, price);
    }

    ll::Expected<std::vector<std::string>> MarketPlugin::getAuctionList() {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mAuction->getAuctionList();
    }

    ll::Expected<std::vector<std::string>> MarketPlugin::getAuctionItems(Player& player) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mAuction->getAuctionItems(player);
    }

    ll::Expected<std::unordered_map<std::string, std::string>> MarketPlugin::getAuctionData(const std::string& id) {
        if (!this->isValid())
            return ll::makeErrorCodeError(makeErrorCode(MarketPluginErrorCode::Invalid));

        return this->mImpl->mAuction->getAuctionData(id);
    }

    void MarketPlugin::clearStoreRankCache() {
        if (this->mImpl->mStore)
            this->mImpl->mStore->clearRankCache();
    }

    void MarketPlugin::startStoreRankRefresh() {
        if (this->mImpl->mStore)
            this->mImpl->mStore->startRankRefresh();
    }

    bool MarketPlugin::isValid() {
        return this->mImpl->mLoaded.load(std::memory_order_acquire);
    }

    std::vector<std::string> MarketPlugin::getProhibitedItems() {
        return this->mImpl->options.ProhibitedItems;
    }

    int MarketPlugin::getBlacklistUpload() {
        return this->mImpl->options.BlacklistUpload;
    }

    int MarketPlugin::getMaximumUpload() {
        return this->mImpl->options.MaximumUpload;
    }

    std::string MarketPlugin::getName() {
        return "MarketPlugin";
    }

    modules::ModulePriority MarketPlugin::getPriority() {
        return modules::ModulePriority::High;
    }

    ll::Expected<bool> MarketPlugin::load() {
        if (!ServiceProvider::getInstance().getService<ReadOnlyWrapper<Config::C_Config>>("Config")->get().ServerConfig.Plugins.Market.ModuleEnabled)
            return false;
        
        auto mDataPath = std::filesystem::path(ServiceProvider::getInstance().getService<std::string>("DataPath")->data());

        auto localDb = BlockRepository::open((mDataPath / "market.db").string(), 4);
        if (!localDb)
            return ll::makeStringError(localDb.error().message());
        this->mImpl->db = std::move(localDb.value());
        this->mImpl->db2 = ServiceProvider::getInstance().getService<BlockRepository>("SettingsDB");
        this->mImpl->logger = ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA");
        this->mImpl->options = ServiceProvider::getInstance().getService<ReadOnlyWrapper<Config::C_Config>>("Config")->get().ServerConfig.Plugins.Market;
        
        auto mGuiPath = std::filesystem::path(ServiceProvider::getInstance().getService<std::string>("GuiPath")->data());

        this->mImpl->mGuiPath = (mGuiPath / "market.lcui").string();
        this->mImpl->mGuiTradePath = (mGuiPath / "market_trade.lcui").string();
        this->mImpl->mGuiStorePath = (mGuiPath / "market_store.lcui").string();
        this->mImpl->mGuiQuotePath = (mGuiPath / "market_quote.lcui").string();
        this->mImpl->mGuiWantedPath = (mGuiPath / "market_wanted.lcui").string();
        this->mImpl->mGuiAuctionPath = (mGuiPath / "market_auction.lcui").string();

        auto taxRateProvider = [this]() -> double {
            auto rate = this->getTaxRate();
            return rate.has_value() ? rate.value() : this->mImpl->options.StoreTransactionTaxRate;
        };

        this->mImpl->mStore = std::make_unique<MarketStore>(
            this->mImpl->db,
            this->mImpl->db2,
            this->mImpl->options,
            this->mImpl->logger,
            *this->mImpl->mTimerManager,
            [this](const std::string& target) -> ll::Expected<std::vector<std::string>> {
                return this->getBlacklist(target);
            },
            taxRateProvider
        );
        this->mImpl->mQuote = std::make_unique<MarketQuote>(
            this->mImpl->db,
            this->mImpl->options,
            this->mImpl->logger,
            *this->mImpl->mTimerManager
        );
        this->mImpl->mWanted = std::make_unique<MarketWanted>(
            this->mImpl->db,
            this->mImpl->db2,
            this->mImpl->options,
            this->mImpl->logger,
            *this->mImpl->mTimerManager,
            [this](const std::string& target) -> ll::Expected<std::vector<std::string>> {
                return this->getBlacklist(target);
            },
            taxRateProvider
        );
        this->mImpl->mAuction = std::make_unique<MarketAuction>(
            this->mImpl->db,
            this->mImpl->db2,
            this->mImpl->options,
            this->mImpl->logger,
            *this->mImpl->mTimerManager,
            [this](const std::string& target) -> ll::Expected<std::vector<std::string>> {
                return this->getBlacklist(target);
            },
            taxRateProvider
        );
        this->mImpl->mGui = std::make_unique<MarketGui>();
        this->mImpl->mLoaded.store(true, std::memory_order_release);

        return true;
    }

    ll::Expected<bool> MarketPlugin::unload() {
        if (!this->mImpl->options.ModuleEnabled)
            return false;

        if (this->mImpl->mRegistered.load(std::memory_order_acquire)) {
            this->unlistenEvent();
            this->mImpl->mRegistered.store(false, std::memory_order_release);
        } else {
            this->mImpl->mTimerManager->cancelAndWaitAll();
            std::lock_guard lock(this->mImpl->mTradeMutex);
            this->mImpl->mTrades.clear();
            this->mImpl->mTradeRequests.clear();
            this->mImpl->mSettling.clear();
        }

        this->mImpl->mLoaded.store(false, std::memory_order_release);
        this->mImpl->mGui.reset();
        this->mImpl->mAuction.reset();
        this->mImpl->mWanted.reset();
        this->mImpl->mQuote.reset();
        this->mImpl->mStore.reset();

        this->mImpl->mTaxRate.store(0.0, std::memory_order_relaxed);
        this->mImpl->mTaxRateLoaded.store(false, std::memory_order_release);

        this->mImpl->blacklist.reset();
        this->mImpl->item.reset();
        this->mImpl->tax.reset();
        this->mImpl->market.reset();
        this->mImpl->db2.reset();
        this->mImpl->db.reset();
        this->mImpl->logger.reset();
        this->mImpl->options = {};

        return true;
    }

    ll::Expected<bool> MarketPlugin::registry() {
        if (!this->mImpl->options.ModuleEnabled)
            return false;

        return MarketTable::open(*this->mImpl->db2, "Market")
            .and_then([this](MarketTable table) -> ll::Expected<MarketTaxTable> {
                this->mImpl->market.emplace(std::move(table));

                return MarketTaxTable::open(*this->mImpl->db2, "MarketTax");
            })
            .and_then([this](MarketTaxTable table) -> ll::Expected<ItemTable> {
                this->mImpl->tax.emplace(std::move(table));

                return ItemTable::open(*this->mImpl->db, "Item");
            })
            .and_then([this](ItemTable table) -> ll::Expected<MarketBlacklistTable> {
                this->mImpl->item.emplace(std::move(table));

                return MarketBlacklistTable::open(*this->mImpl->db, "Blacklist");
            })
            .and_then([this](MarketBlacklistTable table) -> ll::Expected<void> {
                this->mImpl->blacklist.emplace(std::move(table));

                return this->mImpl->mStore->createTables();
            }).and_then([this]() -> ll::Expected<void> {
                return this->mImpl->mWanted->createTables();
            }).and_then([this]() -> ll::Expected<void> {
                return this->mImpl->mAuction->createTables();
            }).and_then([this]() -> ll::Expected<void> {
                return this->mImpl->mQuote->start();
            }).and_then([this]() -> ll::Expected<void> {
                this->mImpl->mWanted->startSweep();
                this->mImpl->mAuction->startSweep();

                return {};
            }).and_then([this]() -> ll::Expected<void> {
                return this->registeryUI();
            }).transform([this]() -> bool {
            this->registeryCommand();
            this->listenEvent();
            this->startStoreRankRefresh();

            this->mImpl->mRegistered.store(true, std::memory_order_release);

            return true;
        }); 
    }

    ll::Expected<bool> MarketPlugin::unregistry() {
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
