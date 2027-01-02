#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>
#include <ll/api/io/Logger.h>

#include <mc/world/level/Level.h>
#include <mc/world/actor/player/Player.h>

#include <oatpp/core/macro/codegen.hpp>
#include <oatpp/parser/json/mapping/ObjectMapper.hpp>
#include <oatpp/web/protocol/http/incoming/Request.hpp>
#include <oatpp/web/protocol/http/outgoing/ResponseFactory.hpp>
#include <oatpp/web/server/api/ApiController.hpp>

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"
#include "LOICollectionA/include/server/Plugins/ChatPlugin.h"
#include "LOICollectionA/include/server/Plugins/market/MarketPlugin.h"
#include "LOICollectionA/include/server/Plugins/wallet/WalletPlugin.h"

#include "LOICollectionA/modules/server/Plugins/web/WebAuth.h"
#include "LOICollectionA/modules/server/Plugins/web/WebController.h"
#include "LOICollectionA/modules/server/Plugins/web/WebDispatch.h"
#include "LOICollectionA/modules/server/Plugins/web/WebDto.h"
#include "LOICollectionA/modules/server/Plugins/web/WebHub.h"
#include "LOICollectionA/modules/server/Plugins/web/WebServer.h"
#include "LOICollectionA/modules/server/Plugins/web/WebStore.h"

namespace LOICollection::server::Plugins {
    namespace WebControllerDetail {
        std::string toStd(const oatpp::String& value) {
            if (!value)
                return {};
            return std::string(value->data(), value->size());
        }

        std::string headerOf(const std::shared_ptr<oatpp::web::protocol::http::incoming::Request>& request, const char* name) {
            if (!request)
                return {};
            return toStd(request->getHeader(name));
        }

        std::string pathOf(const std::shared_ptr<oatpp::web::protocol::http::incoming::Request>& request) {
            if (!request)
                return {};
            return request->getStartingLine().path.std_str();
        }

        std::string queryOf(const std::shared_ptr<oatpp::web::protocol::http::incoming::Request>& request, const char* name, const char* fallback = "") {
            if (!request)
                return fallback;
            oatpp::String value = request->getQueryParameter(name);
            return value ? toStd(value) : std::string(fallback);
        }

        struct AuthContext {
            WebSession session;
            std::string token;
        };
    }

    class WebController final : public oatpp::web::server::api::ApiController {
        typedef WebController __ControllerType;

    public:
        WebController(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
            : ApiController(mapper), mRuntime(std::move(runtime)), mMapper(std::move(mapper)) {}

        std::shared_ptr<OutgoingResponse> ok(const oatpp::Void& dto) const {
            return this->createDtoResponse(oatpp::web::protocol::http::Status::CODE_200, dto);
        }

        std::shared_ptr<OutgoingResponse> fail(const oatpp::web::protocol::http::Status& status, const std::string& code, const std::string& message) const {
            auto error = WebError::createShared();
            error->code = code.c_str();
            error->message = message.c_str();

            auto dto = WebErrorResponse::createShared();
            dto->ok = false;
            dto->error = error;

            return this->createDtoResponse(status, dto);
        }

        std::shared_ptr<OutgoingResponse> failAuth(const ll::Error& error) const {
            if (error.isA<ll::ErrorCodeError>()) {
                auto ec = error.as<ll::ErrorCodeError>().ec;
                if (ec == WebAuth::makeErrorCode(WebAuthErrorCode::Unauthorized))
                    return this->fail(oatpp::web::protocol::http::Status::CODE_401, "unauthorized", "Unauthorized");
                if (ec == WebAuth::makeErrorCode(WebAuthErrorCode::Invalid))
                    return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid argument");
                if (ec == WebAuth::makeErrorCode(WebAuthErrorCode::NotFound))
                    return this->fail(oatpp::web::protocol::http::Status::CODE_404, "not_found", "Not found");
            }

            if (this->mRuntime.plugin && this->mRuntime.plugin->getLogger())
                error.log(*this->mRuntime.plugin->getLogger());

            return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");
        }

        ll::Expected<WebControllerDetail::AuthContext> authenticate(const std::shared_ptr<oatpp::web::protocol::http::incoming::Request>& request) const {
            if (!this->mRuntime.auth)
                return ll::makeErrorCodeError(WebAuth::makeErrorCode(WebAuthErrorCode::Unauthorized));

            std::string cookie = WebControllerDetail::headerOf(request, "Cookie");
            std::string token = WebAuth::cookieValue(cookie, "loi_session");
            if (token.empty())
                return ll::makeErrorCodeError(WebAuth::makeErrorCode(WebAuthErrorCode::Unauthorized));

            auto session = this->mRuntime.auth->authenticate(token, SystemUtils::getEpochSeconds());
            if (!session.has_value())
                return ll::Unexpected(session.error());

            return WebControllerDetail::AuthContext{ session.value(), token };
        }

        std::shared_ptr<OutgoingResponse> withCookie(std::shared_ptr<OutgoingResponse> response, const std::string& cookie) const {
            if (!cookie.empty())
                response->putHeader("Set-Cookie", cookie.c_str());
            return response;
        }

        std::shared_ptr<OutgoingResponse> handleBind(const std::shared_ptr<oatpp::web::protocol::http::incoming::Request>& request, const oatpp::String& body) {
            if (body && body->size() > 64 * 1024)
                return this->fail(oatpp::web::protocol::http::Status::CODE_413, "payload_too_large", "Request body too large");

            oatpp::Object<WebBindRequest> dto;
            try {
                dto = this->mMapper->readFromString<oatpp::Object<WebBindRequest>>(body ? body : oatpp::String("{}"));
            } catch (...) {
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");
            }

            if (!dto || !dto->code || this->mRuntime.config.ServerConfig.Plugins.Web.BindCodeTtlSeconds <= 0)
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Missing bind code");

            const Config::C_Web& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            std::string ip = WebServer::clientIp(request, options);
            if (this->mRuntime.limiter && !this->mRuntime.limiter->allow("bind", ip, 5.0, 5.0 / 60.0))
                return this->fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");

            std::string code = WebControllerDetail::toStd(dto->code);
            long long now = SystemUtils::getEpochSeconds();
            auto bound = this->mRuntime.auth->bind(code, now);
            if (!bound.has_value()) {
                if (this->mRuntime.plugin && this->mRuntime.plugin->getLogger())
                    this->mRuntime.plugin->getLogger()->warn("Web bind failed from {}", ip);
                return this->failAuth(bound.error());
            }

            auto& result = bound.value();
            if (this->mRuntime.hub) {
                for (const auto& evicted : result.evicted)
                    this->mRuntime.hub->disconnectSession(evicted);
            }

            auto player = WebPlayer::createShared();
            player->uuid = result.session.uuid.c_str();
            player->name = result.session.name.c_str();

            auto data = WebBindData::createShared();
            data->player = player;
            data->expiresAt = result.session.expireAt;

            auto responseDto = WebBindResponse::createShared();
            responseDto->ok = true;
            responseDto->data = data;

            int ttl = static_cast<int>(std::max(1LL, result.session.expireAt - now));
            auto response = this->ok(responseDto);
            response = this->withCookie(response, WebAuth::sessionCookie(result.token, ttl, options.CookieSecure));

            if (this->mRuntime.plugin && this->mRuntime.plugin->getLogger())
                this->mRuntime.plugin->getLogger()->info("Web bind success: player={} uuid={}", result.session.name, result.session.uuid);

            return response;
        }

        std::shared_ptr<OutgoingResponse> handleLogout(const std::shared_ptr<oatpp::web::protocol::http::incoming::Request>& request) {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            std::string token = auth.value().token;
            std::string tokenHash = WebAuth::hashSecret(token);
            auto removed = this->mRuntime.auth->logout(token);
            if (!removed.has_value())
                return this->failAuth(removed.error());

            if (this->mRuntime.hub)
                this->mRuntime.hub->disconnectSession(tokenHash);

            const Config::C_Web& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto response = this->ok(WebEmptyResponse::createShared());
            response = this->withCookie(response, WebAuth::sessionCookie({}, 0, options.CookieSecure));

            if (this->mRuntime.plugin && this->mRuntime.plugin->getLogger())
                this->mRuntime.plugin->getLogger()->info("Web logout: player={} uuid={}", auth.value().session.name, auth.value().session.uuid);

            return response;
        }

        std::shared_ptr<OutgoingResponse> handleSession(const std::shared_ptr<oatpp::web::protocol::http::incoming::Request>& request) {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& session = auth.value().session;
            const auto& config = this->mRuntime.config.ServerConfig.Plugins;
            bool walletValid = WalletPlugin::getShared()->isValid();
            bool marketValid = MarketPlugin::getShared()->isValid();
            bool chatValid = ChatPlugin::getShared()->isValid();

            auto player = WebPlayer::createShared();
            player->uuid = session.uuid.c_str();
            player->name = session.name.c_str();

            auto modules = WebModules::createShared();
            modules->wallet = walletValid;
            modules->transfer = walletValid && config.Web.AllowTransfer;
            modules->bank = walletValid && config.Web.AllowBank;
            modules->market = marketValid && config.Web.AllowMarket;
            modules->chat = chatValid && config.Web.AllowChat;

            auto webConfig = WebConfigData::createShared();
            webConfig->transferMinAmount = config.Wallet.TransferMinAmount;
            webConfig->exchangeRate = config.Wallet.ExchangeRate;
            webConfig->transferConfirmThreshold = config.Wallet.TransferConfirmThreshold;
            webConfig->transferCooldownSeconds = config.Wallet.TransferCooldownSeconds;
            webConfig->transferDailyLimit = config.Wallet.TransferDailyLimit;
            webConfig->bankMinDeposit = config.Wallet.WalletBankMinDeposit;
            webConfig->bankDailyRate = config.Wallet.WalletBankDailyRate;
            webConfig->chatMaxLength = config.Web.ChatMaxLength;

            auto data = WebSessionData::createShared();
            data->player = player;
            data->online = this->mRuntime.plugin ? this->mRuntime.plugin->isPlayerOnline(session.uuid) : false;
            data->expiresAt = session.expireAt;
            data->modules = modules;
            data->config = webConfig;

            auto dto = WebSessionResponse::createShared();
            dto->ok = true;
            dto->data = data;
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> handleStatic(const std::shared_ptr<oatpp::web::protocol::http::incoming::Request>& request) {
            std::string path = WebControllerDetail::pathOf(request);
            if (path == "/api" || path.starts_with("/api/"))
                return this->fail(oatpp::web::protocol::http::Status::CODE_404, "not_found", "Route not found");

            if (path == "/")
                path = "/index.html";

            if (path.find("..") != std::string::npos)
                return this->fail(oatpp::web::protocol::http::Status::CODE_404, "not_found", "Not found");

            observer<const WebAsset> asset = this->mRuntime.assets ? this->mRuntime.assets->find(path) : nullptr;
            if (!asset)
                return this->fail(oatpp::web::protocol::http::Status::CODE_404, "not_found", "Not found");

            std::string ifNoneMatch = WebControllerDetail::headerOf(request, "If-None-Match");
            if (!ifNoneMatch.empty() && ifNoneMatch == asset->etag) {
                auto response = this->createResponse(oatpp::web::protocol::http::Status::CODE_304, oatpp::String(""));
                response->putHeader("ETag", asset->etag.c_str());
                return response;
            }

            auto response = this->createResponse(oatpp::web::protocol::http::Status::CODE_200, oatpp::String(asset->body));
            response->putHeader("Content-Type", asset->contentType.c_str());
            response->putHeader("ETag", asset->etag.c_str());
            response->putHeader("Cache-Control", "public, max-age=0, must-revalidate");
            return response;
        }

    public:
#include OATPP_CODEGEN_BEGIN(ApiController)

        ENDPOINT_ASYNC("POST", "/api/auth/bind", Bind) {
            ENDPOINT_ASYNC_INIT(Bind)

            Action act() override {
                return request->readBodyToStringAsync().callbackTo(&Bind::onBody);
            }

            Action onBody(const oatpp::String& body) {
                return _return(controller->handleBind(request, body));
            }
        };

        ENDPOINT_ASYNC("POST", "/api/auth/logout", Logout) {
            ENDPOINT_ASYNC_INIT(Logout)

            Action act() override {
                return _return(controller->handleLogout(request));
            }
        };

        ENDPOINT_ASYNC("GET", "/api/session", Session) {
            ENDPOINT_ASYNC_INIT(Session)

            Action act() override {
                return _return(controller->handleSession(request));
            }
        };

        ENDPOINT_ASYNC("GET", "*", StaticAsset) {
            ENDPOINT_ASYNC_INIT(StaticAsset)

            Action act() override {
                return _return(controller->handleStatic(request));
            }
        };

#include OATPP_CODEGEN_END(ApiController)

    private:
        WebRuntime mRuntime;
        std::shared_ptr<ObjectMapper> mMapper;
    };

    std::shared_ptr<oatpp::web::server::api::ApiController> createWebController(
        WebRuntime runtime,
        std::shared_ptr<oatpp::parser::json::mapping::ObjectMapper> mapper
    ) {
        return std::make_shared<WebController>(std::move(runtime), std::move(mapper));
    }
}
