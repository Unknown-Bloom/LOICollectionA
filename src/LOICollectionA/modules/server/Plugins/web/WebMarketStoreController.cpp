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
        class WebMarketStoreController final : public oatpp::web::server::api::ApiController {
            typedef WebMarketStoreController __ControllerType;

        public:
            WebMarketStoreController(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
                : ApiController(mapper), mImpl(std::make_unique<Impl>(std::move(runtime), std::move(mapper))) {}

            ~WebMarketStoreController() override;

            std::shared_ptr<OutgoingResponse> handleAllStores(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> finishMarketAction(const std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> handleStoreDetail(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> startCreateStore(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            );

            std::shared_ptr<OutgoingResponse> startDissolveStore(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> startUploadStoreItem(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            );

            std::shared_ptr<OutgoingResponse> startOffshelfStoreItem(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> startBuyStoreItem(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            );

            std::shared_ptr<OutgoingResponse> handleStoreReviews(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> startAddStoreReview(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            );

        private:
            struct Impl;

            std::unique_ptr<Impl> mImpl;

        public:
#include OATPP_CODEGEN_BEGIN(ApiController)

            ENDPOINT_ASYNC("GET", "/api/market/stores/all", AllMarketStores) {
                ENDPOINT_ASYNC_INIT(AllMarketStores)

                Action act() override {
                    return _return(controller->handleAllStores(request));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/market/stores/{id}/items", StoreDetail) {
                ENDPOINT_ASYNC_INIT(StoreDetail)

                Action act() override {
                    return _return(controller->handleStoreDetail(request));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/market/stores", CreateStore) {
                ENDPOINT_ASYNC_INIT(CreateStore)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&CreateStore::onBody);
                }

                Action onBody(const oatpp::String& body) {
                    if (auto immediate = controller->startCreateStore(request, body, mSlot))
                        return _return(immediate);
                    return yieldTo(&CreateStore::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketAction(mSlot));
                }
            };

            ENDPOINT_ASYNC("DELETE", "/api/market/stores", DissolveStore) {
                ENDPOINT_ASYNC_INIT(DissolveStore)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&DissolveStore::onBody);
                }

                Action onBody(const oatpp::String&) {
                    if (auto immediate = controller->startDissolveStore(request, mSlot))
                        return _return(immediate);
                    return yieldTo(&DissolveStore::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketAction(mSlot));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/market/stores/items", UploadStoreItem) {
                ENDPOINT_ASYNC_INIT(UploadStoreItem)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&UploadStoreItem::onBody);
                }

                Action onBody(const oatpp::String& body) {
                    if (auto immediate = controller->startUploadStoreItem(request, body, mSlot))
                        return _return(immediate);
                    return yieldTo(&UploadStoreItem::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketAction(mSlot));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/market/stores/items/{id}/offshelf", OffshelfStoreItem) {
                ENDPOINT_ASYNC_INIT(OffshelfStoreItem)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&OffshelfStoreItem::onBody);
                }

                Action onBody(const oatpp::String&) {
                    if (auto immediate = controller->startOffshelfStoreItem(request, mSlot))
                        return _return(immediate);
                    return yieldTo(&OffshelfStoreItem::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketAction(mSlot));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/market/stores/items/{id}/buy", BuyStoreItem) {
                ENDPOINT_ASYNC_INIT(BuyStoreItem)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&BuyStoreItem::onBody);
                }

                Action onBody(const oatpp::String& body) {
                    if (auto immediate = controller->startBuyStoreItem(request, body, mSlot))
                        return _return(immediate);
                    return yieldTo(&BuyStoreItem::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketAction(mSlot));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/market/stores/{id}/reviews", StoreReviews) {
                ENDPOINT_ASYNC_INIT(StoreReviews)

                Action act() override {
                    return _return(controller->handleStoreReviews(request));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/market/stores/{id}/reviews", AddStoreReview) {
                ENDPOINT_ASYNC_INIT(AddStoreReview)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&AddStoreReview::onBody);
                }

                Action onBody(const oatpp::String& body) {
                    if (auto immediate = controller->startAddStoreReview(request, body, mSlot))
                        return _return(immediate);
                    return yieldTo(&AddStoreReview::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishMarketAction(mSlot));
                }
            };

#include OATPP_CODEGEN_END(ApiController)
        };

        struct WebMarketStoreController::Impl {
            WebApiContext context;

            Impl(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
                : context(std::move(runtime), std::move(mapper)) {}

            std::shared_ptr<OutgoingResponse> handleAllStores(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& runtime = this->context.runtime();
                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                auto market = MarketPlugin::getShared();
                if (!market->isValid() || !options.AllowMarket)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

                auto stores = market->getAllStores();
                if (!stores.has_value()) {
                    auto info = marketErrorInfo(stores.error());
                    return this->context.failStatus(info.status, info.code, info.message);
                }

                auto list = oatpp::List<oatpp::Object<WebStoreInfo>>::createShared();
                for (const auto& [id, row] : stores.value())
                    list->push_back(storeDto(id, row));

                auto data = WebStoresData::createShared();
                data->stores = list;

                auto dto = WebStoresResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> handleStoreDetail(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& runtime = this->context.runtime();
                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                auto market = MarketPlugin::getShared();
                if (!market->isValid() || !options.AllowMarket)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

                std::string id = toStd(request->getPathVariable("id"));
                if (!WebAuth::isValidListingId(id))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid store id");

                auto store = market->getStore(id);
                if (!store.has_value() || store.value().empty())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_404, "not_found", "Store not found");

                auto itemIds = market->getStoreItems(id);
                if (!itemIds.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

                auto items = oatpp::List<oatpp::Object<WebStoreItem>>::createShared();
                for (const auto& itemId : itemIds.value()) {
                    auto row = market->getStoreItemData(itemId);
                    if (!row.has_value() || row.value().empty())
                        continue;
                    items->push_back(storeItemDto(itemId, row.value()));
                }

                auto data = WebStoreDetailData::createShared();
                data->store = storeDto(id, store.value());
                data->items = items;

                auto dto = WebStoreDetailResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> startCreateStore(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            ) {
                auto parsed = parseJson<WebStoreCreateRequest>(this->context.mapper(), body);
                if (!parsed.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

                std::string name = WebAuth::sanitizeText(toStd(parsed.value()->name), 64);
                std::string icon = WebAuth::sanitizeText(toStd(parsed.value()->icon), 64);
                std::string introduce = WebAuth::sanitizeText(toStd(parsed.value()->introduce), 256);
                if (name.empty())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Store name is empty");

                return this->context.startMarketPlayerAction(request, slot, "market_store_create", "market_store_create",
                    [name, icon, introduce](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                        auto market = MarketPlugin::getShared();
                        return marketActionResult(
                            market->createStore(player, name, icon.empty() ? "minecraft:chest" : icon, introduce),
                            runtime.plugin
                        );
                    });
            }

            std::shared_ptr<OutgoingResponse> startDissolveStore(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
                return this->context.startMarketPlayerAction(request, slot, "market_store_dissolve", "market_store_dissolve",
                    [](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                        auto market = MarketPlugin::getShared();
                        return marketActionResult(market->dissolveStore(player), runtime.plugin);
                    });
            }

            std::shared_ptr<OutgoingResponse> startUploadStoreItem(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            ) {
                auto parsed = parseJson<WebStoreUploadRequest>(this->context.mapper(), body);
                if (!parsed.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

                auto dto = parsed.value();
                int slotIndex = dto->slot ? static_cast<int>(*dto->slot) : -1;
                long long price = dto->price ? static_cast<long long>(*dto->price) : 0;
                if (slotIndex < 0 || !WebAuth::isValidAmount(price))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid store item arguments");

                std::string name = WebAuth::sanitizeText(toStd(dto->name), 64);
                std::string icon = WebAuth::sanitizeText(toStd(dto->icon), 64);
                std::string introduce = WebAuth::sanitizeText(toStd(dto->introduce), 256);
                if (name.empty())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Item name is empty");

                return this->context.startMarketPlayerAction(request, slot, "market_store_upload", "market_store_upload",
                    [slotIndex, name, icon, introduce, price](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                        auto market = MarketPlugin::getShared();
                        return marketActionResult(
                            market->uploadStoreItem(player, slotIndex, name, icon.empty() ? "minecraft:chest" : icon, introduce, static_cast<int>(price)),
                            runtime.plugin
                        );
                    });
            }

            std::shared_ptr<OutgoingResponse> startOffshelfStoreItem(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
                std::string id = toStd(request->getPathVariable("id"));
                if (!WebAuth::isValidListingId(id))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid store item id");

                return this->context.startMarketPlayerAction(request, slot, "market_store_offshelf", "market_store_offshelf",
                    [id](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                        auto market = MarketPlugin::getShared();
                        return marketActionResult(market->offshelfStoreItem(player, id, true), runtime.plugin);
                    });
            }

            std::shared_ptr<OutgoingResponse> startBuyStoreItem(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            ) {
                std::string id = toStd(request->getPathVariable("id"));
                if (!WebAuth::isValidListingId(id))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid store item id");

                auto parsed = parseJson<WebStoreBuyRequest>(this->context.mapper(), body);
                if (!parsed.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

                int count = parsed.value()->count ? static_cast<int>(*parsed.value()->count) : 1;
                if (count < 1 || count > 9999)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid count");

                return this->context.startMarketPlayerAction(request, slot, "market_store_buy", "market_store_buy",
                    [id, count](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                        auto market = MarketPlugin::getShared();
                        return marketActionResult(market->buyStoreItem(player, id, count), runtime.plugin);
                    });
            }

            std::shared_ptr<OutgoingResponse> handleStoreReviews(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& runtime = this->context.runtime();
                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                auto market = MarketPlugin::getShared();
                if (!market->isValid() || !options.AllowMarket)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

                std::string id = toStd(request->getPathVariable("id"));
                if (!WebAuth::isValidListingId(id))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid store id");

                auto ids = market->getReviews(id, MarketStoreReviewStatus::approved);
                if (!ids.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

                auto list = oatpp::List<oatpp::Object<WebStoreReview>>::createShared();
                for (const auto& reviewId : ids.value()) {
                    auto row = market->getReviewData(reviewId);
                    if (!row.has_value() || row.value().empty())
                        continue;
                    list->push_back(reviewDto(reviewId, row.value()));
                }

                auto data = WebStoreReviewsData::createShared();
                data->reviews = list;

                auto dto = WebStoreReviewsResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> startAddStoreReview(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            ) {
                std::string storeId = toStd(request->getPathVariable("id"));
                if (!WebAuth::isValidListingId(storeId))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid store id");

                auto parsed = parseJson<WebStoreReviewRequest>(this->context.mapper(), body);
                if (!parsed.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

                int rating = parsed.value()->rating ? static_cast<int>(*parsed.value()->rating) : 0;
                std::string content = WebAuth::sanitizeText(toStd(parsed.value()->content), 256);
                if (rating < 1 || rating > 5 || content.empty())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid review arguments");

                return this->context.startMarketPlayerAction(request, slot, "market_store_review", "market_store_review",
                    [storeId, rating, content](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                        auto market = MarketPlugin::getShared();
                        return marketActionResult(market->addReview(player, storeId, rating, content), runtime.plugin);
                    });
            }
        };

        WebMarketStoreController::~WebMarketStoreController() = default;

        std::shared_ptr<OutgoingResponse> WebMarketStoreController::handleAllStores(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleAllStores(request);
        }

        std::shared_ptr<OutgoingResponse> WebMarketStoreController::finishMarketAction(const std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->context.finishMarketAction(slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketStoreController::handleStoreDetail(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleStoreDetail(request);
        }

        std::shared_ptr<OutgoingResponse> WebMarketStoreController::startCreateStore(
            const std::shared_ptr<IncomingRequest>& request,
            const oatpp::String& body,
            std::shared_ptr<WebDispatchSlot>& slot
        ) {
            return this->mImpl->startCreateStore(request, body, slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketStoreController::startDissolveStore(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->startDissolveStore(request, slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketStoreController::startUploadStoreItem(
            const std::shared_ptr<IncomingRequest>& request,
            const oatpp::String& body,
            std::shared_ptr<WebDispatchSlot>& slot
        ) {
            return this->mImpl->startUploadStoreItem(request, body, slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketStoreController::startOffshelfStoreItem(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->startOffshelfStoreItem(request, slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketStoreController::startBuyStoreItem(
            const std::shared_ptr<IncomingRequest>& request,
            const oatpp::String& body,
            std::shared_ptr<WebDispatchSlot>& slot
        ) {
            return this->mImpl->startBuyStoreItem(request, body, slot);
        }

        std::shared_ptr<OutgoingResponse> WebMarketStoreController::handleStoreReviews(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleStoreReviews(request);
        }

        std::shared_ptr<OutgoingResponse> WebMarketStoreController::startAddStoreReview(
            const std::shared_ptr<IncomingRequest>& request,
            const oatpp::String& body,
            std::shared_ptr<WebDispatchSlot>& slot
        ) {
            return this->mImpl->startAddStoreReview(request, body, slot);
        }
    }

    std::shared_ptr<oatpp::web::server::api::ApiController> createWebMarketStoreController(
        WebRuntime runtime,
        std::shared_ptr<ObjectMapper> mapper
    ) {
        return std::make_shared<WebMarketStoreController>(std::move(runtime), std::move(mapper));
    }
}
