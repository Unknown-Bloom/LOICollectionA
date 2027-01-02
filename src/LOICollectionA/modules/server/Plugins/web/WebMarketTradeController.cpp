#include <memory>
#include <string>
#include <utility>

#include <ll/api/io/Logger.h>

#include <mc/world/actor/player/Player.h>

#include <oatpp/macro/codegen.hpp>
#include <oatpp/web/protocol/http/incoming/Request.hpp>
#include <oatpp/web/server/api/ApiController.hpp>

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"
#include "LOICollectionA/include/server/Plugins/market/MarketPlugin.h"

#include "LOICollectionA/include/server/Plugins/web/WebAuth.h"
#include "LOICollectionA/include/server/Plugins/web/WebDispatch.h"
#include "LOICollectionA/include/server/Plugins/web/WebDto.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"

#include "LOICollectionA/modules/server/Plugins/web/detail/WebControllers.h"
#include "LOICollectionA/modules/server/Plugins/web/detail/WebSupport.h"

namespace LOICollection::server::Plugins::WebDetail {
    namespace {
        class WebMarketTradeController final : public oatpp::web::server::api::ApiController {
            typedef WebMarketTradeController __ControllerType;

        public:
            WebMarketTradeController(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
                : ApiController(mapper), mImpl(std::make_unique<Impl>(std::move(runtime), std::move(mapper))) {}

            ~WebMarketTradeController() override;

            std::shared_ptr<OutgoingResponse> handleWanted(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> finishMarketAction(const std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> startCreateWanted(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            );

            std::shared_ptr<OutgoingResponse> startFillWanted(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            );

            std::shared_ptr<OutgoingResponse> startCancelWanted(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> handleAuctions(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> startCreateAuction(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            );

            std::shared_ptr<OutgoingResponse> startBidAuction(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            );

        private:
            struct Impl;

            std::unique_ptr<Impl> mImpl;

        public:
#include OATPP_CODEGEN_BEGIN(ApiController)

            ENDPOINT_ASYNC("GET", "/api/market/wanted", WantedList) {
                ENDPOINT_ASYNC_INIT(WantedList)

                Action act() override {
                    return _return(controller->handleWanted(request));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/market/wanted", CreateWanted) {
                ENDPOINT_ASYNC_INIT(CreateWanted)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&CreateWanted::onBody);
                }

                Action onBody(const oatpp::String& body) {
                    if (auto immediate = controller->startCreateWanted(request, body, mSlot))
                        return _return(immediate);
                    return yieldTo(&CreateWanted::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketAction(mSlot));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/market/wanted/{id}/fill", FillWanted) {
                ENDPOINT_ASYNC_INIT(FillWanted)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&FillWanted::onBody);
                }

                Action onBody(const oatpp::String& body) {
                    if (auto immediate = controller->startFillWanted(request, body, mSlot))
                        return _return(immediate);
                    return yieldTo(&FillWanted::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketAction(mSlot));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/market/wanted/{id}/cancel", CancelWanted) {
                ENDPOINT_ASYNC_INIT(CancelWanted)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&CancelWanted::onBody);
                }

                Action onBody(const oatpp::String&) {
                    if (auto immediate = controller->startCancelWanted(request, mSlot))
                        return _return(immediate);
                    return yieldTo(&CancelWanted::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketAction(mSlot));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/market/auctions", AuctionList) {
                ENDPOINT_ASYNC_INIT(AuctionList)

                Action act() override {
                    return _return(controller->handleAuctions(request));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/market/auctions", CreateAuction) {
                ENDPOINT_ASYNC_INIT(CreateAuction)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&CreateAuction::onBody);
                }

                Action onBody(const oatpp::String& body) {
                    if (auto immediate = controller->startCreateAuction(request, body, mSlot))
                        return _return(immediate);
                    return yieldTo(&CreateAuction::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketAction(mSlot));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/market/auctions/{id}/bid", BidAuction) {
                ENDPOINT_ASYNC_INIT(BidAuction)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&BidAuction::onBody);
                }

                Action onBody(const oatpp::String& body) {
                    if (auto immediate = controller->startBidAuction(request, body, mSlot))
                        return _return(immediate);
                    return yieldTo(&BidAuction::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketAction(mSlot));
                }
            };

#include OATPP_CODEGEN_END(ApiController)
        };

        struct WebMarketTradeController::Impl {
            WebApiContext context;

            Impl(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
                : context(std::move(runtime), std::move(mapper)) {}

            std::shared_ptr<OutgoingResponse> handleWanted(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& runtime = this->context.runtime();
                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                auto market = MarketPlugin::getShared();
                if (!market->isValid() || !options.AllowMarket)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

                auto ids = market->getWantedList();
                if (!ids.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

                auto list = oatpp::List<oatpp::Object<WebWantedOrder>>::createShared();
                for (const auto& id : ids.value()) {
                    auto row = market->getWantedData(id);
                    if (!row.has_value() || row.value().empty())
                        continue;
                    list->push_back(wantedDto(id, row.value()));
                }

                auto data = WebWantedData::createShared();
                data->orders = list;

                auto dto = WebWantedResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> startCreateWanted(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            ) {
                auto parsed = parseJson<WebWantedCreateRequest>(this->context.mapper(), body);
                if (!parsed.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

                auto dto = parsed.value();
                int slotIndex = dto->slot ? static_cast<int>(*dto->slot) : -1;
                long long unitPrice = dto->unitPrice ? static_cast<long long>(*dto->unitPrice) : 0;
                int amount = dto->amount ? static_cast<int>(*dto->amount) : 0;
                std::string name = WebAuth::sanitizeText(toStd(dto->name), 64);
                if (slotIndex < 0 || !WebAuth::isValidAmount(unitPrice) || amount < 1 || amount > 9999 || name.empty())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid wanted arguments");

                return this->context.startMarketPlayerAction(request, slot, "market_wanted_create", "market_wanted_create",
                    [slotIndex, name, unitPrice, amount](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                        auto market = MarketPlugin::getShared();
                        return marketActionResult(
                            market->createWanted(player, slotIndex, name, static_cast<int>(unitPrice), amount),
                            runtime.plugin
                        );
                    });
            }

            std::shared_ptr<OutgoingResponse> startFillWanted(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            ) {
                std::string id = toStd(request->getPathVariable("id"));
                if (!WebAuth::isValidListingId(id))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid wanted id");

                auto parsed = parseJson<WebWantedFillRequest>(this->context.mapper(), body);
                if (!parsed.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

                int amount = parsed.value()->amount ? static_cast<int>(*parsed.value()->amount) : 0;
                if (amount < 1 || amount > 9999)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid amount");

                return this->context.startMarketPlayerAction(request, slot, "market_wanted_fill", "market_wanted_fill",
                    [id, amount](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                        auto market = MarketPlugin::getShared();
                        return marketActionResult(market->fillWanted(player, id, amount), runtime.plugin);
                    });
            }

            std::shared_ptr<OutgoingResponse> startCancelWanted(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
                std::string id = toStd(request->getPathVariable("id"));
                if (!WebAuth::isValidListingId(id))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid wanted id");

                return this->context.startMarketPlayerAction(request, slot, "market_wanted_cancel", "market_wanted_cancel",
                    [id](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                        auto market = MarketPlugin::getShared();
                        return marketActionResult(market->cancelWanted(player, id), runtime.plugin);
                    });
            }

            std::shared_ptr<OutgoingResponse> handleAuctions(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& runtime = this->context.runtime();
                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                auto market = MarketPlugin::getShared();
                if (!market->isValid() || !options.AllowMarket)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

                auto ids = market->getAuctionList();
                if (!ids.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

                auto list = oatpp::List<oatpp::Object<WebAuctionOrder>>::createShared();
                for (const auto& id : ids.value()) {
                    auto row = market->getAuctionData(id);
                    if (!row.has_value() || row.value().empty())
                        continue;
                    list->push_back(auctionDto(id, row.value()));
                }

                auto data = WebAuctionData::createShared();
                data->auctions = list;

                auto dto = WebAuctionResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> startCreateAuction(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            ) {
                auto parsed = parseJson<WebAuctionCreateRequest>(this->context.mapper(), body);
                if (!parsed.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

                auto dto = parsed.value();
                int slotIndex = dto->slot ? static_cast<int>(*dto->slot) : -1;
                long long startPrice = dto->startPrice ? static_cast<long long>(*dto->startPrice) : 0;
                int duration = dto->durationSeconds ? static_cast<int>(*dto->durationSeconds) : 0;
                std::string name = WebAuth::sanitizeText(toStd(dto->name), 64);
                if (slotIndex < 0 || !WebAuth::isValidAmount(startPrice) || duration < 60 || duration > 7 * 24 * 3600 || name.empty())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid auction arguments");

                return this->context.startMarketPlayerAction(request, slot, "market_auction_create", "market_auction_create",
                    [slotIndex, name, startPrice, duration](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                        auto market = MarketPlugin::getShared();
                        return marketActionResult(
                            market->createAuction(player, slotIndex, name, static_cast<int>(startPrice), duration),
                            runtime.plugin
                        );
                    });
            }

            std::shared_ptr<OutgoingResponse> startBidAuction(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            ) {
                std::string id = toStd(request->getPathVariable("id"));
                if (!WebAuth::isValidListingId(id))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid auction id");

                auto parsed = parseJson<WebAuctionBidRequest>(this->context.mapper(), body);
                if (!parsed.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

                long long price = parsed.value()->price ? static_cast<long long>(*parsed.value()->price) : 0;
                if (!WebAuth::isValidAmount(price))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid bid price");

                return this->context.startMarketPlayerAction(request, slot, "market_auction_bid", "market_auction_bid",
                    [id, price](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                        auto market = MarketPlugin::getShared();
                        return marketActionResult(market->bidAuction(player, id, static_cast<int>(price)), runtime.plugin);
                    });
            }
        };

        WebMarketTradeController::~WebMarketTradeController() = default;

        std::shared_ptr<OutgoingResponse> WebMarketTradeController::handleWanted(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleWanted(request);
        }

        std::shared_ptr<OutgoingResponse> WebMarketTradeController::finishMarketAction(const std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->context.finishMarketAction(slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketTradeController::startCreateWanted(
            const std::shared_ptr<IncomingRequest>& request,
            const oatpp::String& body,
            std::shared_ptr<WebDispatchSlot>& slot
        ) {
            return this->mImpl->startCreateWanted(request, body, slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketTradeController::startFillWanted(
            const std::shared_ptr<IncomingRequest>& request,
            const oatpp::String& body,
            std::shared_ptr<WebDispatchSlot>& slot
        ) {
            return this->mImpl->startFillWanted(request, body, slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketTradeController::startCancelWanted(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->startCancelWanted(request, slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketTradeController::handleAuctions(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleAuctions(request);
        }

        std::shared_ptr<OutgoingResponse> WebMarketTradeController::startCreateAuction(
            const std::shared_ptr<IncomingRequest>& request,
            const oatpp::String& body,
            std::shared_ptr<WebDispatchSlot>& slot
        ) {
            return this->mImpl->startCreateAuction(request, body, slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketTradeController::startBidAuction(
            const std::shared_ptr<IncomingRequest>& request,
            const oatpp::String& body,
            std::shared_ptr<WebDispatchSlot>& slot
        ) {
            return this->mImpl->startBidAuction(request, body, slot);
        }
    }

    std::shared_ptr<oatpp::web::server::api::ApiController> createWebMarketTradeController(
        WebRuntime runtime,
        std::shared_ptr<ObjectMapper> mapper
    ) {
        return std::make_shared<WebMarketTradeController>(std::move(runtime), std::move(mapper));
    }
}
