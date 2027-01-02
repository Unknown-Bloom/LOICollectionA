#include <algorithm>
#include <any>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <ll/api/io/Logger.h>
#include <ll/api/service/Bedrock.h>

#include <mc/world/level/Level.h>
#include <mc/world/actor/player/Player.h>
#include <mc/world/actor/player/PlayerInventory.h>
#include <mc/world/actor/player/Inventory.h>
#include <mc/world/item/ItemStack.h>

#include <oatpp/macro/codegen.hpp>
#include <oatpp/web/protocol/http/incoming/Request.hpp>
#include <oatpp/web/server/api/ApiController.hpp>

#include <nlohmann/json.hpp>

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"
#include "LOICollectionA/include/server/Plugins/market/MarketPlugin.h"
#include "LOICollectionA/include/server/Plugins/wallet/WalletPlugin.h"

#include "LOICollectionA/include/server/Plugins/web/WebAuth.h"
#include "LOICollectionA/include/server/Plugins/web/WebDispatch.h"
#include "LOICollectionA/include/server/Plugins/web/WebDto.h"
#include "LOICollectionA/include/server/Plugins/web/WebHub.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"
#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

#include "LOICollectionA/modules/server/Plugins/web/detail/WebControllers.h"
#include "LOICollectionA/modules/server/Plugins/web/detail/WebSupport.h"

namespace LOICollection::server::Plugins::WebDetail {
    namespace {
        class WebMarketListingController final : public oatpp::web::server::api::ApiController {
            typedef WebMarketListingController __ControllerType;

        public:
            WebMarketListingController(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
                : ApiController(mapper), mImpl(std::make_unique<Impl>(std::move(runtime), std::move(mapper))) {}

            ~WebMarketListingController() override;

            std::shared_ptr<OutgoingResponse> handleMarketItems(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> finishMarketAction(const std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> startMarketBuy(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> finishMarketBuy(const std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> handleMyMarketItems(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> startSellItem(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            );

            std::shared_ptr<OutgoingResponse> startOffshelfItem(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> startMarketInventory(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> finishMarketInventory(const std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> handleQuote(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> handleReport(const std::shared_ptr<IncomingRequest>& request);

        private:
            struct Impl;

            std::unique_ptr<Impl> mImpl;

        public:
#include OATPP_CODEGEN_BEGIN(ApiController)

            ENDPOINT_ASYNC("GET", "/api/market/items", MarketItems) {
                ENDPOINT_ASYNC_INIT(MarketItems)

                Action act() override {
                    return _return(controller->handleMarketItems(request));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/market/items/{id}/buy", MarketBuy) {
                ENDPOINT_ASYNC_INIT(MarketBuy)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&MarketBuy::onBody);
                }

                Action onBody(const oatpp::String&) {
                    if (auto immediate = controller->startMarketBuy(request, mSlot))
                        return _return(immediate);
                    return yieldTo(&MarketBuy::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketBuy(mSlot));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/market/my/items", MyMarketItems) {
                ENDPOINT_ASYNC_INIT(MyMarketItems)

                Action act() override {
                    return _return(controller->handleMyMarketItems(request));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/market/items", SellMarketItem) {
                ENDPOINT_ASYNC_INIT(SellMarketItem)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&SellMarketItem::onBody);
                }

                Action onBody(const oatpp::String& body) {
                    if (auto immediate = controller->startSellItem(request, body, mSlot))
                        return _return(immediate);
                    return yieldTo(&SellMarketItem::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketAction(mSlot));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/market/items/{id}/offshelf", OffshelfMarketItem) {
                ENDPOINT_ASYNC_INIT(OffshelfMarketItem)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&OffshelfMarketItem::onBody);
                }

                Action onBody(const oatpp::String&) {
                    if (auto immediate = controller->startOffshelfItem(request, mSlot))
                        return _return(immediate);
                    return yieldTo(&OffshelfMarketItem::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketAction(mSlot));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/market/inventory", MarketInventory) {
                ENDPOINT_ASYNC_INIT(MarketInventory)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (auto immediate = controller->startMarketInventory(request, mSlot))
                        return _return(immediate);
                    return yieldTo(&MarketInventory::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketInventory(mSlot));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/market/quote", MarketQuote) {
                ENDPOINT_ASYNC_INIT(MarketQuote)

                Action act() override {
                    return _return(controller->handleQuote(request));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/market/report", MarketReport) {
                ENDPOINT_ASYNC_INIT(MarketReport)

                Action act() override {
                    return _return(controller->handleReport(request));
                }
            };

#include OATPP_CODEGEN_END(ApiController)
        };

        struct WebMarketListingController::Impl {
            WebApiContext context;

            Impl(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
                : context(std::move(runtime), std::move(mapper)) {}

            std::shared_ptr<OutgoingResponse> handleMarketItems(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& runtime = this->context.runtime();
                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                auto market = MarketPlugin::getShared();
                if (!market->isValid() || !options.AllowMarket)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

                std::string query = WebAuth::sanitizeText(queryOf(request, "q"), 64);
                std::string sort = queryOf(request, "sort", "new");
                std::string before = queryOf(request, "before");
                int limit = std::clamp(SystemUtils::toInt(queryOf(request, "limit", "20"), 20), 1, 50);

                auto page = market->getListingsPage(query, sort, before, limit);
                if (!page.has_value()) {
                    auto info = marketErrorInfo(page.error());
                    if (info.status == 500 && runtime.plugin && runtime.plugin->getLogger())
                        page.error().log(*runtime.plugin->getLogger());
                    return this->context.failStatus(info.status, info.code, info.message);
                }

                auto items = oatpp::List<oatpp::Object<WebMarketItem>>::createShared();
                for (const auto& entry : page.value().items)
                    items->push_back(listingDto(entry));

                auto data = WebMarketItemsData::createShared();
                data->items = items;
                data->nextCursor = page.value().nextCursor.c_str();
                data->hasMore = page.value().hasMore;

                auto dto = WebMarketItemsResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> startMarketBuy(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
                const auto& runtime = this->context.runtime();
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                auto market = MarketPlugin::getShared();
                if (!market->isValid() || !options.AllowMarket)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

                std::string id = toStd(request->getPathVariable("id"));
                if (!WebAuth::isValidListingId(id))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid listing id");

                std::string clientKey = headerOf(request, "Idempotency-Key");
                if (!WebAuth::isValidIdempotencyKey(clientKey))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid Idempotency-Key");

                const auto& session = auth.value().session;
                if (runtime.limiter && !runtime.limiter->allow("buy", session.tokenHash, 2.0, 2.0))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");

                if (!runtime.store || !runtime.dispatch)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

                long long now = SystemUtils::getEpochSeconds();
                std::string key = session.uuid + ":market_buy:" + clientKey;

                auto begun = runtime.store->beginIdempotency(key, session.uuid, "market_buy", now, now + 600);
                if (auto early = this->context.handleIdempotencyResult(begun))
                    return early;

                auto mapper = this->context.mapper();
                std::string uuid = session.uuid;
                std::string name = session.name;
                slot = runtime.dispatch->submit([runtime, mapper, uuid, name, id, key, now]() -> WebDispatchOutcome {
                    auto market = MarketPlugin::getShared();
                    auto wallet = WalletPlugin::getShared();
                    if (!market->isValid() || !wallet->isValid()) {
                        discardIdempotency(runtime.store.get(), key);
                        return dispatchError(403, "module_disabled", "Market module is disabled");
                    }

                    auto purchased = market->buyListingHeadless(uuid, name, id);
                    if (!purchased.has_value()) {
                        discardIdempotency(runtime.store.get(), key);
                        return marketErrorOutcome(purchased.error(), runtime.plugin);
                    }

                    const auto& purchase = purchased.value();
                    long long targetNode = resolvePlayerNode(runtime, uuid);
                    if (targetNode <= 0)
                        targetNode = localNodeId(runtime);

                    std::string deliveryId = randomDeliveryId();
                    WebDelivery delivery;
                    delivery.id = deliveryId;
                    delivery.uuid = uuid;
                    delivery.name = name;
                    delivery.itemData = purchase.itemData;
                    delivery.source = id;
                    delivery.createdAt = now;
                    delivery.nodeId = targetNode;

                    if (runtime.store) {
                        auto queued = runtime.store->enqueueDelivery(delivery);
                        if (!queued.has_value()) {
                            if (runtime.plugin && runtime.plugin->getLogger())
                                queued.error().log(*runtime.plugin->getLogger());
                            discardIdempotency(runtime.store.get(), key);
                            return dispatchError(500, "internal_error", "Internal error");
                        }
                    }

                    long long balance = 0;
                    if (auto value = wallet->getBalance(uuid); value.has_value())
                        balance = value.value();

                    auto data = WebPurchaseData::createShared();
                    data->deliveryId = deliveryId.c_str();
                    data->itemName = purchase.itemName.c_str();
                    data->price = purchase.price;
                    data->balance = balance;
                    data->queued = true;
                    data->nodeId = targetNode;

                    auto response = WebPurchaseResponse::createShared();
                    response->ok = true;
                    response->data = data;
                    std::string responseBody = toStd(mapper->writeToString(response));

                    saveIdempotencyResponse(runtime.store.get(), key, responseBody);

                    if (runtime.hub) {
                        nlohmann::json event{
                            { "deliveryId", deliveryId },
                            { "itemName", purchase.itemName },
                            { "price", purchase.price },
                            { "time", now },
                            { "nodeId", targetNode },
                        };
                        runtime.hub->sendToUuid(uuid, "delivery.queued", event.dump());
                    }

                    if (runtime.plugin && runtime.plugin->getLogger())
                        runtime.plugin->getLogger()->info("Web market purchase: buyer={} listing={} item={} price={} delivery={} node={}",
                            name, id, purchase.itemName, purchase.price, deliveryId, targetNode);

                    return dispatchBody(std::move(responseBody));
                });
                return nullptr;
            }

            std::shared_ptr<OutgoingResponse> finishMarketBuy(const std::shared_ptr<WebDispatchSlot>& slot) const {
                auto outcome = WebDispatch::take(slot);
                return this->context.failDispatch(outcome);
            }

            std::shared_ptr<OutgoingResponse> handleMyMarketItems(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& runtime = this->context.runtime();
                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                auto market = MarketPlugin::getShared();
                if (!market->isValid() || !options.AllowMarket)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

                auto listings = market->getListingsBySeller(auth.value().session.uuid);
                if (!listings.has_value()) {
                    auto info = marketErrorInfo(listings.error());
                    if (info.status == 500 && runtime.plugin && runtime.plugin->getLogger())
                        listings.error().log(*runtime.plugin->getLogger());
                    return this->context.failStatus(info.status, info.code, info.message);
                }

                auto items = oatpp::List<oatpp::Object<WebMarketItem>>::createShared();
                for (const auto& entry : listings.value())
                    items->push_back(listingDto(entry));

                auto data = WebMarketItemsData::createShared();
                data->items = items;
                data->nextCursor = "";
                data->hasMore = false;

                auto dto = WebMarketItemsResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> startSellItem(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            ) {
                auto parsed = parseJson<WebSellItemRequest>(this->context.mapper(), body);
                if (!parsed.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

                auto dto = parsed.value();
                int slotIndex = dto->slot ? static_cast<int>(*dto->slot) : -1;
                long long price = dto->price ? static_cast<long long>(*dto->price) : 0;
                if (slotIndex < 0 || !WebAuth::isValidAmount(price))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid listing arguments");

                std::string name = WebAuth::sanitizeText(toStd(dto->name), 64);
                std::string icon = WebAuth::sanitizeText(toStd(dto->icon), 64);
                std::string introduce = WebAuth::sanitizeText(toStd(dto->introduce), 256);
                if (name.empty())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Item name is empty");

                return this->context.startMarketPlayerAction(request, slot, "market_sell", "market_sell",
                    [slotIndex, name, icon, introduce, price](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                        auto market = MarketPlugin::getShared();
                        return marketActionResult(
                            market->sellItem(player, slotIndex, name, icon.empty() ? "minecraft:chest" : icon, introduce, static_cast<int>(price)),
                            runtime.plugin
                        );
                    });
            }

            std::shared_ptr<OutgoingResponse> startOffshelfItem(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
                std::string id = toStd(request->getPathVariable("id"));
                if (!WebAuth::isValidListingId(id))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid listing id");

                return this->context.startMarketPlayerAction(request, slot, "market_offshelf", "market_offshelf",
                    [id](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                        auto market = MarketPlugin::getShared();
                        return marketActionResult(market->offshelfItem(player, id, true), runtime.plugin);
                    });
            }

            std::shared_ptr<OutgoingResponse> startMarketInventory(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
                const auto& runtime = this->context.runtime();
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                auto market = MarketPlugin::getShared();
                if (!market->isValid() || !options.AllowMarket)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");
                if (!runtime.dispatch)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

                std::string uuid = auth.value().session.uuid;
                slot = runtime.dispatch->submit([runtime, uuid]() -> WebDispatchOutcome {
                    auto level = ll::service::getLevel();
                    if (!level)
                        return dispatchError(500, "internal_error", "Internal error");

                    auto player = level->getPlayer(mce::UUID::fromString(uuid));
                    if (!player)
                        return dispatchError(409, "player_offline", "Player must be online on this node");

                    auto market = MarketPlugin::getShared();
                    auto prohibited = market->getProhibitedItems();
                    InventoryPayload payload;
                    if (player->mInventory && player->mInventory->mInventory) {
                        auto& inventory = *player->mInventory->mInventory;
                        for (int slotIndex = 0; slotIndex < inventory.getContainerSize(); ++slotIndex) {
                            auto stack = inventory.getItem(slotIndex);
                            if (!stack || stack.isNull())
                                continue;
                            std::string type = stack.getTypeName();
                            if (std::find(prohibited.begin(), prohibited.end(), type) != prohibited.end())
                                continue;
                            payload.items.push_back(InventoryItemPayload{
                                slotIndex,
                                stack.getName(),
                                type,
                                static_cast<int>(stack.mCount)
                            });
                        }
                    }
                    return dispatchPayload(std::move(payload));
                });
                return nullptr;
            }

            std::shared_ptr<OutgoingResponse> finishMarketInventory(const std::shared_ptr<WebDispatchSlot>& slot) const {
                auto outcome = WebDispatch::take(slot);
                if (!outcome.ok)
                    return this->context.failDispatch(outcome);

                auto payload = std::any_cast<InventoryPayload>(outcome.payload);
                auto items = oatpp::List<oatpp::Object<WebInventoryItem>>::createShared();
                for (const auto& entry : payload.items) {
                    auto item = WebInventoryItem::createShared();
                    item->slot = entry.slot;
                    item->name = entry.name.c_str();
                    item->type = entry.type.c_str();
                    item->count = entry.count;
                    items->push_back(item);
                }

                auto data = WebInventoryData::createShared();
                data->items = items;

                auto dto = WebInventoryResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> handleQuote(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& runtime = this->context.runtime();
                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                auto market = MarketPlugin::getShared();
                if (!market->isValid() || !options.AllowMarket)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

                std::string item = WebAuth::sanitizeText(queryOf(request, "item"), 64);
                if (item.empty())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Item name is empty");

                auto quote = market->getQuote(item);
                if (!quote.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

                auto data = WebQuoteData::createShared();
                data->found = quote.value().has_value();
                data->item = item.c_str();
                if (quote.value().has_value()) {
                    const auto& value = quote.value().value();
                    data->avg7d = value.avg7d;
                    data->avg30d = value.avg30d;
                    data->min30d = value.min30d;
                    data->max30d = value.max30d;
                    data->count30d = value.count30d;
                    data->lastPrice = value.lastPrice;
                }

                auto dto = WebQuoteResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> handleReport(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& runtime = this->context.runtime();
                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                auto market = MarketPlugin::getShared();
                if (!market->isValid() || !options.AllowMarket)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

                int days = std::clamp(SystemUtils::toInt(queryOf(request, "days", "7"), 7), 1, 365);
                auto report = market->getReport(days);
                if (!report.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

                auto volume = market->getTopVolume(10, days);
                auto turnover = market->getTopTurnover(10, days);
                auto toList = [](const ll::Expected<std::vector<std::pair<std::string, long long>>>& rows) {
                    auto list = oatpp::List<oatpp::Object<WebTopEntry>>::createShared();
                    if (!rows.has_value())
                        return list;
                    for (const auto& [name, value] : rows.value()) {
                        auto entry = WebTopEntry::createShared();
                        entry->name = name.c_str();
                        entry->value = value;
                        list->push_back(entry);
                    }
                    return list;
                };

                auto data = WebReportData::createShared();
                data->days = days;
                data->count = report.value().count;
                data->turnover = report.value().turnover;
                data->tax = report.value().tax;
                data->activeSellers = report.value().activeSellers;
                data->topVolume = toList(volume);
                data->topTurnover = toList(turnover);

                auto dto = WebReportResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }
        };

        WebMarketListingController::~WebMarketListingController() = default;

        std::shared_ptr<OutgoingResponse> WebMarketListingController::handleMarketItems(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleMarketItems(request);
        }

        std::shared_ptr<OutgoingResponse> WebMarketListingController::finishMarketAction(const std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->context.finishMarketAction(slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketListingController::startMarketBuy(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->startMarketBuy(request, slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketListingController::finishMarketBuy(const std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->finishMarketBuy(slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketListingController::handleMyMarketItems(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleMyMarketItems(request);
        }

        std::shared_ptr<OutgoingResponse> WebMarketListingController::startSellItem(
            const std::shared_ptr<IncomingRequest>& request,
            const oatpp::String& body,
            std::shared_ptr<WebDispatchSlot>& slot
        ) {
            return this->mImpl->startSellItem(request, body, slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketListingController::startOffshelfItem(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->startOffshelfItem(request, slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketListingController::startMarketInventory(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->startMarketInventory(request, slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketListingController::finishMarketInventory(const std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->finishMarketInventory(slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketListingController::handleQuote(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleQuote(request);
        }

        std::shared_ptr<OutgoingResponse> WebMarketListingController::handleReport(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleReport(request);
        }
    }

    std::shared_ptr<oatpp::web::server::api::ApiController> createWebMarketListingController(
        WebRuntime runtime,
        std::shared_ptr<ObjectMapper> mapper
    ) {
        return std::make_shared<WebMarketListingController>(std::move(runtime), std::move(mapper));
    }
}
