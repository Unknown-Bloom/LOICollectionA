#include <algorithm>
#include <memory>
#include <string>
#include <utility>

#include <ll/api/io/Logger.h>

#include <oatpp/macro/codegen.hpp>
#include <oatpp/network/ConnectionHandler.hpp>
#include <oatpp/web/protocol/http/incoming/Request.hpp>
#include <oatpp/web/server/api/ApiController.hpp>
#include <oatpp-websocket/AsyncConnectionHandler.hpp>
#include <oatpp-websocket/Handshaker.hpp>

#include "LOICollectionA/utils/core/SystemUtils.h"
#include "LOICollectionA/utils/I18nUtils.h"

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"

#include "LOICollectionA/include/server/Plugins/web/WebAuth.h"
#include "LOICollectionA/include/server/Plugins/web/WebDispatch.h"
#include "LOICollectionA/include/server/Plugins/web/WebDto.h"
#include "LOICollectionA/include/server/Plugins/web/WebHub.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"
#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

#include "LOICollectionA/include/server/Plugins/web/detail/WebControllers.h"
#include "LOICollectionA/include/server/Plugins/web/detail/WebSupport.h"

namespace LOICollection::server::Plugins::WebDetail {
    namespace WebAuthControllerDetail {
        class WebAuthController final : public oatpp::web::server::api::ApiController {
            typedef WebAuthController __ControllerType;

        public:
            WebAuthController(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper);

            ~WebAuthController() override;

            std::shared_ptr<OutgoingResponse> handleBind(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body);

            std::shared_ptr<OutgoingResponse> handleLogout(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> handleSession(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> handleI18n(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> handleWsUpgrade(const std::shared_ptr<IncomingRequest>& request);

        private:
            struct Impl;

            std::unique_ptr<Impl> mImpl;

        public:
#include OATPP_CODEGEN_BEGIN(ApiController)

            ENDPOINT_ASYNC("POST", "/api/auth/bind", Bind) {
                ENDPOINT_ASYNC_INIT(Bind)

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&Bind::onBody);
                }

                Action onBody(const oatpp::String& body) {
                    return _return(controller->handleBind(request, body));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/auth/logout", Logout) {
                ENDPOINT_ASYNC_INIT(Logout)

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&Logout::onBody);
                }

                Action onBody(const oatpp::String&) {
                    return _return(controller->handleLogout(request));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/session", Session) {
                ENDPOINT_ASYNC_INIT(Session)

                Action act() override {
                    return _return(controller->handleSession(request));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/i18n/{locale}", I18n) {
                ENDPOINT_ASYNC_INIT(I18n)

                Action act() override {
                    return _return(controller->handleI18n(request));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/ws", Ws) {
                ENDPOINT_ASYNC_INIT(Ws)

                Action act() override {
                    return _return(controller->handleWsUpgrade(request));
                }
            };

#include OATPP_CODEGEN_END(ApiController)
        };

        struct WebAuthController::Impl {
            WebApiContext context;

            Impl(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
                : context(std::move(runtime), std::move(mapper)) {}

            std::shared_ptr<OutgoingResponse> handleBind(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body) {
                const auto& runtime = this->context.runtime();
                const Config::C_Web& options = runtime.config.ServerConfig.Plugins.Web;
                std::string ip = WebServer::clientIp(request, options);
                if (runtime.limiter) {
                    int capacity = std::clamp(options.BindCodeMaxAttempts, 1, 100);
                    if (!runtime.limiter->allow("bind", ip, static_cast<double>(capacity), static_cast<double>(capacity) / 60.0))
                        return this->context.failRateLimited();
                }

                auto parsed = parseJson<WebBindRequest>(this->context.mapper(), body);
                if (!parsed.has_value())
                    return this->context.failInvalid("Invalid request body");

                auto dto = parsed.value();
                if (!dto->code || options.BindCodeTtlSeconds <= 0)
                    return this->context.failInvalid("Missing bind code");

                if (!runtime.auth)
                    return this->context.failInternal();

                std::string code = toStd(dto->code);
                long long now = SystemUtils::getEpochSeconds();
                auto bound = runtime.auth->bind(code, ip, now);
                if (!bound.has_value()) {
                    if (runtime.store) {
                        static_cast<void>(runtime.store->appendAudit(WebAuditEntry{
                            .time = now,
                            .actorUuid = {},
                            .actorName = {},
                            .action = "auth.bind_failed",
                            .target = ip,
                            .detail = bound.error().message(),
                        }));
                    }
                    if (runtime.plugin && runtime.plugin->getLogger())
                        runtime.plugin->getLogger()->warn("Web bind failed from {}", ip);
                    return this->context.failAuth(bound.error());
                }

                auto& result = bound.value();
                if (runtime.hub) {
                    for (const auto& evicted : result.evicted)
                        runtime.hub->disconnectSession(evicted);
                }
                if (runtime.store) {
                    static_cast<void>(runtime.store->appendAudit(WebAuditEntry{
                        .time = now,
                        .actorUuid = result.session.uuid,
                        .actorName = result.session.name,
                        .action = "auth.bind",
                        .target = "web",
                        .detail = result.session.admin ? std::string("admin") : std::string("player"),
                    }));
                }

                auto player = WebPlayer::createShared();
                player->uuid = result.session.uuid.c_str();
                player->name = result.session.name.c_str();

                auto data = WebBindData::createShared();
                data->player = player;
                data->admin = result.session.admin;
                data->expiresAt = result.session.expireAt;

                auto responseDto = WebBindResponse::createShared();
                responseDto->ok = true;
                responseDto->data = data;

                int ttl = static_cast<int>(std::max(1LL, result.session.expireAt - now));
                auto response = this->context.ok(responseDto);
                response = this->context.withCookie(response, WebAuth::sessionCookie(result.token, ttl, options.CookieSecure));

                if (runtime.plugin && runtime.plugin->getLogger())
                    runtime.plugin->getLogger()->info("Web bind success: player={} uuid={}", result.session.name, result.session.uuid);

                return response;
            }

            std::shared_ptr<OutgoingResponse> handleLogout(const std::shared_ptr<IncomingRequest>& request) {
                const auto& runtime = this->context.runtime();
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                std::string token = auth.value().token;
                std::string tokenHash = WebAuth::hashSecret(token);
                auto removed = runtime.auth->logout(token);
                if (!removed.has_value())
                    return this->context.failAuth(removed.error());

                if (runtime.hub)
                    runtime.hub->disconnectSession(tokenHash);
                if (runtime.store) {
                    static_cast<void>(runtime.store->appendAudit(WebAuditEntry{
                        .time = SystemUtils::getEpochSeconds(),
                        .actorUuid = auth.value().session.uuid,
                        .actorName = auth.value().session.name,
                        .action = "auth.logout",
                        .target = auth.value().session.uuid,
                        .detail = {},
                    }));
                }

                const Config::C_Web& options = runtime.config.ServerConfig.Plugins.Web;
                auto empty = WebEmptyResponse::createShared();
                empty->ok = true;
                empty->data = WebEmptyData::createShared();
                auto response = this->context.ok(empty);
                response = this->context.withCookie(response, WebAuth::sessionCookie({}, 0, options.CookieSecure));

                if (runtime.plugin && runtime.plugin->getLogger())
                    runtime.plugin->getLogger()->info("Web logout: player={} uuid={}", auth.value().session.name, auth.value().session.uuid);

                return response;
            }

            std::shared_ptr<OutgoingResponse> handleSession(const std::shared_ptr<IncomingRequest>& request) {
                const auto& runtime = this->context.runtime();
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& session = auth.value().session;
                const auto& config = runtime.config.ServerConfig.Plugins;

                auto player = WebPlayer::createShared();
                player->uuid = session.uuid.c_str();
                player->name = session.name.c_str();

                auto modules = WebModules::createShared();
                modules->wallet = this->context.walletEnabled();
                modules->transfer = this->context.transferEnabled();
                modules->bank = this->context.bankEnabled();
                modules->market = this->context.marketEnabled();
                modules->chat = this->context.chatEnabled();
                modules->notice = this->context.noticeEnabled();

                auto webConfig = WebConfigData::createShared();
                webConfig->transferMinAmount = config.Wallet.TransferMinAmount;
                webConfig->exchangeRate = config.Wallet.ExchangeRate;
                webConfig->transferConfirmThreshold = config.Wallet.TransferConfirmThreshold;
                webConfig->transferCooldownSeconds = config.Wallet.TransferCooldownSeconds;
                webConfig->transferDailyLimit = config.Wallet.TransferDailyLimit;
                webConfig->bankMinDeposit = config.Wallet.WalletBankMinDeposit;
                webConfig->bankDailyRate = config.Wallet.WalletBankDailyRate;
                webConfig->chatMaxLength = std::clamp(config.Web.ChatMaxLength, 1, 1024);

                auto data = WebSessionData::createShared();
                data->player = player;
                data->admin = session.admin;
                data->online = runtime.plugin ? runtime.plugin->isPlayerOnline(session.uuid) : false;
                data->expiresAt = session.expireAt;
                data->modules = modules;
                data->config = webConfig;

                auto dto = WebSessionResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> handleI18n(const std::shared_ptr<IncomingRequest>& request) {
                observer<I18nUtils> i18n = I18nUtils::getInstance().get();
                if (!i18n)
                    return this->context.failInternal();

                std::string requested = toStd(request->getPathVariable("locale"));
                std::string locale = i18n->has(requested) ? requested : i18n->defaultLocale;
                if (!i18n->has(locale)) {
                    auto available = i18n->locales();
                    if (available.empty())
                        return this->context.failInternal();
                    locale = available.front();
                }

                auto data = WebI18nData::createShared();
                data->locale = locale.c_str();
                data->defaultLocale = i18n->defaultLocale.c_str();
                data->locales = data->locales.createShared();
                for (const auto& code : i18n->locales()) {
                    std::string name = i18n->get(code, "name");
                    data->locales[oatpp::String(code)] = oatpp::String(name == "name" ? code : name);
                }
                data->messages = data->messages.createShared();
                for (const auto& [key, value] : i18n->snapshot(locale)) {
                    if (key.starts_with("web."))
                        data->messages[oatpp::String(key.substr(4))] = oatpp::String(value);
                }

                auto dto = WebI18nResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> handleWsUpgrade(const std::shared_ptr<IncomingRequest>& request) {
                const auto& runtime = this->context.runtime();
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const Config::C_Web& options = runtime.config.ServerConfig.Plugins.Web;
                std::string host = headerOf(request, "Host");
                if (!WebServer::originAllowed(headerOf(request, "Origin"), host, options.PublicUrl))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "forbidden", "Origin mismatch");

                std::string ip = WebServer::clientIp(request, options);
                if (runtime.limiter && !runtime.limiter->allow("ws", ip, 6.0, 0.1))
                    return this->context.failRateLimited();

                if (!runtime.hub)
                    return this->context.failInternal();

                const auto& session = auth.value().session;
                if (runtime.hub->sessionConnectionCount(session.tokenHash) >= 2
                    || runtime.hub->connectionCount() >= static_cast<std::size_t>(std::max(1, options.MaxConnections)))
                    return this->context.failStatus(429, "rate_limited", "Too many connections");

                std::string connectionId = runtime.hub->nextConnectionId();
                auto params = std::make_shared<oatpp::network::ConnectionHandler::ParameterMap>();
                (*params)["id"] = oatpp::String(connectionId);
                (*params)["token"] = oatpp::String(session.tokenHash);
                (*params)["uuid"] = oatpp::String(session.uuid);
                (*params)["name"] = oatpp::String(session.name);

                auto response = oatpp::websocket::Handshaker::serversideHandshake(
                    request->getHeaders(), runtime.hub->createHandler()
                );
                response->setConnectionUpgradeParameters(params);
                return response;
            }
        };

        WebAuthController::WebAuthController(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
            : ApiController(mapper), mImpl(std::make_unique<Impl>(std::move(runtime), std::move(mapper))) {}

        WebAuthController::~WebAuthController() = default;

        std::shared_ptr<OutgoingResponse> WebAuthController::handleBind(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body) {
            return this->mImpl->handleBind(request, body);
        }

        std::shared_ptr<OutgoingResponse> WebAuthController::handleLogout(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleLogout(request);
        }

        std::shared_ptr<OutgoingResponse> WebAuthController::handleSession(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleSession(request);
        }

        std::shared_ptr<OutgoingResponse> WebAuthController::handleI18n(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleI18n(request);
        }

        std::shared_ptr<OutgoingResponse> WebAuthController::handleWsUpgrade(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleWsUpgrade(request);
        }
    }

    std::shared_ptr<oatpp::web::server::api::ApiController> createWebAuthController(
        WebRuntime runtime,
        std::shared_ptr<ObjectMapper> mapper
    ) {
        return std::make_shared<WebAuthControllerDetail::WebAuthController>(std::move(runtime), std::move(mapper));
    }
}
