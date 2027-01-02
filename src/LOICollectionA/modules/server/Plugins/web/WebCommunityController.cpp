#include <algorithm>
#include <any>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <ll/api/io/Logger.h>

#include <oatpp/macro/codegen.hpp>
#include <oatpp/web/protocol/http/incoming/Request.hpp>
#include <oatpp/web/server/api/ApiController.hpp>

#include <nlohmann/json.hpp>

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"
#include "LOICollectionA/include/server/Plugins/ChatPlugin.h"
#include "LOICollectionA/include/server/Plugins/NoticePlugin.h"
#include "LOICollectionA/include/server/Plugins/market/MarketPlugin.h"

#include "LOICollectionA/data/json/JsonStorage.h"

#include "LOICollectionA/include/server/Plugins/web/WebAuth.h"
#include "LOICollectionA/include/server/Plugins/web/WebDispatch.h"
#include "LOICollectionA/include/server/Plugins/web/WebDto.h"
#include "LOICollectionA/include/server/Plugins/web/WebHub.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"

#include "LOICollectionA/modules/server/Plugins/web/detail/WebControllers.h"
#include "LOICollectionA/modules/server/Plugins/web/detail/WebSupport.h"

namespace LOICollection::server::Plugins::WebDetail {
    namespace {
        class WebCommunityController final : public oatpp::web::server::api::ApiController {
            typedef WebCommunityController __ControllerType;

        public:
            WebCommunityController(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
                : ApiController(mapper), mImpl(std::make_unique<Impl>(std::move(runtime), std::move(mapper))) {}

            ~WebCommunityController() override;

            std::shared_ptr<OutgoingResponse> handleChatHistory(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> startChatSend(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            );

            std::shared_ptr<OutgoingResponse> finishChatSend(const std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> handleNotices(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> handleMarketStores(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> handleWealthRanking(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> handleStoreRanking(const std::shared_ptr<IncomingRequest>& request);

        private:
            struct Impl;

            std::unique_ptr<Impl> mImpl;

        public:
#include OATPP_CODEGEN_BEGIN(ApiController)

            ENDPOINT_ASYNC("GET", "/api/chat/history", ChatHistory) {
                ENDPOINT_ASYNC_INIT(ChatHistory)

                Action act() override {
                    return _return(controller->handleChatHistory(request));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/chat/messages", ChatSend) {
                ENDPOINT_ASYNC_INIT(ChatSend)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&ChatSend::onBody);
                }

                Action onBody(const oatpp::String& body) {
                    if (auto immediate = controller->startChatSend(request, body, mSlot))
                        return _return(immediate);
                    return yieldTo(&ChatSend::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishChatSend(mSlot));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/notices", Notices) {
                ENDPOINT_ASYNC_INIT(Notices)

                Action act() override {
                    return _return(controller->handleNotices(request));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/market/stores", MarketStores) {
                ENDPOINT_ASYNC_INIT(MarketStores)

                Action act() override {
                    return _return(controller->handleMarketStores(request));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/ranking/wealth", WealthRanking) {
                ENDPOINT_ASYNC_INIT(WealthRanking)

                Action act() override {
                    return _return(controller->handleWealthRanking(request));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/ranking/stores", StoreRanking) {
                ENDPOINT_ASYNC_INIT(StoreRanking)

                Action act() override {
                    return _return(controller->handleStoreRanking(request));
                }
            };

#include OATPP_CODEGEN_END(ApiController)
        };

        struct WebCommunityController::Impl {
            WebApiContext context;

            Impl(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
                : context(std::move(runtime), std::move(mapper)) {}

            std::shared_ptr<OutgoingResponse> handleChatHistory(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& runtime = this->context.runtime();
                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                if (!ChatPlugin::getShared()->isValid() || !options.AllowChat)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Chat is disabled");

                if (!runtime.hub)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

                std::string before = queryOf(request, "before");
                int limit = std::clamp(SystemUtils::toInt(queryOf(request, "limit", "50"), 50), 1, 100);

                auto messages = runtime.hub->history(before, limit + 1);
                bool hasMore = static_cast<int>(messages.size()) > limit;
                if (hasMore)
                    messages.erase(messages.begin());

                auto list = oatpp::List<oatpp::Object<WebChatMessageDto>>::createShared();
                for (const auto& message : messages) {
                    auto item = WebChatMessageDto::createShared();
                    item->id = message.id.c_str();
                    item->uuid = message.uuid.c_str();
                    item->name = message.name.c_str();
                    item->content = message.content.c_str();
                    item->formatted = message.formatted.c_str();
                    item->time = message.time;
                    list->push_back(item);
                }

                auto data = WebChatHistoryData::createShared();
                data->messages = list;
                data->hasMore = hasMore;

                auto dto = WebChatHistoryResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> startChatSend(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            ) {
                const auto& runtime = this->context.runtime();
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                if (!ChatPlugin::getShared()->isValid() || !options.AllowChat)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Chat is disabled");

                auto parsed = parseJson<WebChatRequest>(this->context.mapper(), body);
                if (!parsed.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

                int maxLength = std::clamp(options.ChatMaxLength, 1, 1024);
                std::string content = WebAuth::sanitizeText(toStd(parsed.value()->content), maxLength);
                if (content.empty())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Message content is empty");

                const auto& session = auth.value().session;
                std::string ip = WebServer::clientIp(request, options);
                if (runtime.limiter) {
                    if (!runtime.limiter->allow("chat_fast", session.tokenHash, 5.0, 1.0)
                        || !runtime.limiter->allow("chat_ip", ip, 30.0, 0.5))
                        return this->context.fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");
                }

                if (!runtime.dispatch)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

                std::string uuid = session.uuid;
                std::string name = session.name;
                slot = runtime.dispatch->submit([runtime, uuid, name, content]() -> WebDispatchOutcome {
                    auto chat = ChatPlugin::getShared();
                    auto result = chat->broadcastHeadless(uuid, name, content, "web");
                    if (!result.has_value())
                        return chatErrorOutcome(result.error(), runtime.plugin);

                    ChatPayload payload;
                    payload.id = std::to_string(result->time) + "_" + uuid;
                    payload.uuid = uuid;
                    payload.name = name;
                    payload.content = result->content;
                    payload.formatted = result->formatted;
                    payload.time = result->time;
                    return dispatchPayload(std::move(payload));
                });
                return nullptr;
            }

            std::shared_ptr<OutgoingResponse> finishChatSend(const std::shared_ptr<WebDispatchSlot>& slot) const {
                auto outcome = WebDispatch::take(slot);
                if (!outcome.ok)
                    return this->context.failDispatch(outcome);

                auto payload = std::any_cast<ChatPayload>(outcome.payload);
                auto message = WebChatMessageDto::createShared();
                message->id = payload.id.c_str();
                message->uuid = payload.uuid.c_str();
                message->name = payload.name.c_str();
                message->content = payload.content.c_str();
                message->formatted = payload.formatted.c_str();
                message->time = payload.time;

                auto data = WebChatSendData::createShared();
                data->message = message;

                auto dto = WebChatSendResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> handleNotices(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                auto notice = NoticePlugin::getShared();
                if (!notice->isValid() || !notice->getDatabase())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Notice module is disabled");

                auto storage = notice->getDatabase();
                nlohmann::ordered_json data = storage->get();
                std::vector<std::pair<int, std::string>> order;
                order.reserve(data.size());
                for (auto it = data.begin(); it != data.end(); ++it)
                    order.emplace_back(it.value().value("priority", 0), it.key());
                std::sort(order.begin(), order.end(), [](const auto& left, const auto& right) {
                    if (left.first != right.first)
                        return left.first < right.first;
                    return left.second < right.second;
                });

                auto list = oatpp::List<oatpp::Object<WebNotice>>::createShared();
                for (const auto& [priority, id] : order) {
                    if (!data.contains(id))
                        continue;

                    const auto& row = data.at(id);
                    if (!row.is_object())
                        continue;
                    auto item = WebNotice::createShared();
                    item->id = id.c_str();
                    item->title = row.value("title", std::string{}).c_str();
                    item->priority = priority;
                    item->popup = row.value("poiontout", false);

                    auto lines = oatpp::List<oatpp::String>::createShared();
                    if (row.contains("content") && row.at("content").is_array()) {
                        for (const auto& line : row.at("content")) {
                            if (line.is_string())
                                lines->push_back(oatpp::String(line.get<std::string>()));
                        }
                    }
                    item->content = lines;
                    list->push_back(item);
                }

                auto payload = WebNoticesData::createShared();
                payload->notices = list;

                auto dto = WebNoticesResponse::createShared();
                dto->ok = true;
                dto->data = payload;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> handleMarketStores(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& runtime = this->context.runtime();
                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                if (!MarketPlugin::getShared()->isValid() || !options.AllowMarket)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

                auto stores = runtime.plugin ? runtime.plugin->getStoreRankingSnapshot() : std::vector<WebStoreSnapshot>{};
                auto list = oatpp::List<oatpp::Object<WebStoreInfo>>::createShared();
                for (const auto& entry : stores) {
                    auto store = WebStoreInfo::createShared();
                    store->id = entry.id.c_str();
                    store->name = entry.name.c_str();
                    store->icon = entry.icon.c_str();
                    store->owner = entry.owner.c_str();
                    store->introduce = entry.introduce.c_str();
                    list->push_back(store);
                }

                auto data = WebStoresData::createShared();
                data->stores = list;

                auto dto = WebStoresResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> handleWealthRanking(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& runtime = this->context.runtime();
                auto ranking = runtime.plugin ? runtime.plugin->getWealthRankingSnapshot() : std::vector<std::pair<std::string, long long>>{};
                auto list = oatpp::List<oatpp::Object<WebWealthRankEntry>>::createShared();
                int rank = 1;
                for (const auto& [name, balance] : ranking) {
                    auto entry = WebWealthRankEntry::createShared();
                    entry->rank = rank++;
                    entry->name = name.c_str();
                    entry->balance = balance;
                    list->push_back(entry);
                }

                auto data = WebWealthRankingData::createShared();
                data->entries = list;

                auto dto = WebWealthRankingResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> handleStoreRanking(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& runtime = this->context.runtime();
                auto stores = runtime.plugin ? runtime.plugin->getStoreRankingSnapshot() : std::vector<WebStoreSnapshot>{};
                auto list = oatpp::List<oatpp::Object<WebStoreRankEntry>>::createShared();
                int rank = 1;
                for (const auto& entry : stores) {
                    auto item = WebStoreRankEntry::createShared();
                    item->rank = rank++;
                    item->id = entry.id.c_str();
                    item->name = entry.name.c_str();
                    item->icon = entry.icon.c_str();
                    item->owner = entry.owner.c_str();
                    item->introduce = entry.introduce.c_str();
                    list->push_back(item);
                }

                auto data = WebStoreRankingData::createShared();
                data->stores = list;

                auto dto = WebStoreRankingResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }
        };

        WebCommunityController::~WebCommunityController() = default;

        std::shared_ptr<OutgoingResponse> WebCommunityController::handleChatHistory(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleChatHistory(request);
        }

        std::shared_ptr<OutgoingResponse> WebCommunityController::startChatSend(
            const std::shared_ptr<IncomingRequest>& request,
            const oatpp::String& body,
            std::shared_ptr<WebDispatchSlot>& slot
        ) {
            return this->mImpl->startChatSend(request, body, slot);
        }

        std::shared_ptr<OutgoingResponse> WebCommunityController::finishChatSend(const std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->finishChatSend(slot);
        }

        std::shared_ptr<OutgoingResponse> WebCommunityController::handleNotices(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleNotices(request);
        }

        std::shared_ptr<OutgoingResponse> WebCommunityController::handleMarketStores(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleMarketStores(request);
        }

        std::shared_ptr<OutgoingResponse> WebCommunityController::handleWealthRanking(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleWealthRanking(request);
        }

        std::shared_ptr<OutgoingResponse> WebCommunityController::handleStoreRanking(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleStoreRanking(request);
        }
    }

    std::shared_ptr<oatpp::web::server::api::ApiController> createWebCommunityController(
        WebRuntime runtime,
        std::shared_ptr<ObjectMapper> mapper
    ) {
        return std::make_shared<WebCommunityController>(std::move(runtime), std::move(mapper));
    }
}
