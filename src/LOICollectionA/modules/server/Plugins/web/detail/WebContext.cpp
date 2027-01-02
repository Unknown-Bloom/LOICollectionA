#include <algorithm>
#include <memory>
#include <string>
#include <utility>

#include <ll/api/Expected.h>
#include <ll/api/io/Logger.h>
#include <ll/api/service/Bedrock.h>

#include <mc/world/level/Level.h>
#include <mc/world/actor/player/Player.h>

#include <oatpp/data/mapping/ObjectMapper.hpp>
#include <oatpp/web/protocol/http/incoming/Request.hpp>
#include <oatpp/web/protocol/http/outgoing/ResponseFactory.hpp>

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"
#include "LOICollectionA/include/server/Plugins/ChatPlugin.h"
#include "LOICollectionA/include/server/Plugins/NoticePlugin.h"
#include "LOICollectionA/include/server/Plugins/market/MarketPlugin.h"
#include "LOICollectionA/include/server/Plugins/wallet/WalletPlugin.h"

#include "LOICollectionA/include/server/Plugins/web/WebAuth.h"
#include "LOICollectionA/include/server/Plugins/web/WebDto.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"
#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

#include "LOICollectionA/include/server/Plugins/web/detail/WebSupport.h"

namespace LOICollection::server::Plugins::WebDetail {
    WebApiContext::WebApiContext(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
        : mRuntime(std::move(runtime)), mMapper(std::move(mapper)) {}

    const WebRuntime& WebApiContext::runtime() const {
        return this->mRuntime;
    }

    const std::shared_ptr<ObjectMapper>& WebApiContext::mapper() const {
        return this->mMapper;
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::ok(const oatpp::Void& dto) const {
        return oatpp::web::protocol::http::outgoing::ResponseFactory::createResponse(
            oatpp::web::protocol::http::Status::CODE_200, dto, this->mMapper
        );
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::fail(
        const oatpp::web::protocol::http::Status& status,
        const std::string& code,
        const std::string& message
    ) const {
        auto error = WebError::createShared();
        error->code = code.c_str();
        error->message = message.c_str();

        auto dto = WebErrorResponse::createShared();
        dto->ok = false;
        dto->error = error;

        return oatpp::web::protocol::http::outgoing::ResponseFactory::createResponse(status, dto, this->mMapper);
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::failStatus(int status, const std::string& code, const std::string& message) const {
        return this->fail(oatpp::web::protocol::http::Status(status, "Error"), code, message);
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::failInvalid(const std::string& message) const {
        return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", message);
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::failNotFound(const std::string& message) const {
        return this->fail(oatpp::web::protocol::http::Status::CODE_404, "not_found", message);
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::failDisabled(const std::string& message) const {
        return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", message);
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::failRateLimited() const {
        return this->fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::failInternal() const {
        return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::failAuth(const ll::Error& error) const {
        if (error.isA<ll::ErrorCodeError>()) {
            auto ec = error.as<ll::ErrorCodeError>().ec;
            if (ec == WebAuth::makeErrorCode(WebAuthErrorCode::Unauthorized))
                return this->fail(oatpp::web::protocol::http::Status::CODE_401, "unauthorized", "Unauthorized");
            if (ec == WebAuth::makeErrorCode(WebAuthErrorCode::Invalid))
                return this->failInvalid();
            if (ec == WebAuth::makeErrorCode(WebAuthErrorCode::NotFound))
                return this->failNotFound();
            if (ec == WebAuth::makeErrorCode(WebAuthErrorCode::Locked))
                return this->failStatus(429, "rate_limited", "Too many attempts");
        }

        if (this->mRuntime.plugin && this->mRuntime.plugin->getLogger())
            error.log(*this->mRuntime.plugin->getLogger());

        return this->failInternal();
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::failWallet(const ll::Error& error) const {
        auto info = walletErrorInfo(error);
        if (info.status == 500 && this->mRuntime.plugin && this->mRuntime.plugin->getLogger())
            error.log(*this->mRuntime.plugin->getLogger());
        return this->failStatus(info.status, info.code, info.message);
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::failMarket(const ll::Error& error) const {
        auto info = marketErrorInfo(error);
        if (info.status == 500 && this->mRuntime.plugin && this->mRuntime.plugin->getLogger())
            error.log(*this->mRuntime.plugin->getLogger());
        return this->failStatus(info.status, info.code, info.message);
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::failDispatch(const WebDispatchOutcome& outcome) const {
        if (!outcome.body.empty())
            return this->rawJson(outcome.status > 0 ? outcome.status : 200, outcome.body);

        int status = outcome.status > 0 ? outcome.status : 500;
        std::string code = outcome.code.empty() ? "internal_error" : outcome.code;
        std::string message = outcome.message.empty() ? code : outcome.message;
        return this->failStatus(status, code, message);
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::rawJson(int statusCode, const std::string& body) const {
        auto response = oatpp::web::protocol::http::outgoing::ResponseFactory::createResponse(
            oatpp::web::protocol::http::Status(statusCode, "OK"), oatpp::String(body)
        );
        response->putHeader("Content-Type", "application/json; charset=utf-8");
        return response;
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::withCookie(std::shared_ptr<OutgoingResponse> response, const std::string& cookie) const {
        if (!cookie.empty())
            response->putHeader("Set-Cookie", cookie.c_str());
        return response;
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::withHeader(
        std::shared_ptr<OutgoingResponse> response,
        const char* name,
        const std::string& value
    ) const {
        response->putHeader(name, value.c_str());
        return response;
    }

    bool WebApiContext::walletEnabled() const {
        return WalletPlugin::getShared()->isValid();
    }

    bool WebApiContext::transferEnabled() const {
        return this->walletEnabled() && this->mRuntime.config.ServerConfig.Plugins.Web.AllowTransfer;
    }

    bool WebApiContext::bankEnabled() const {
        return this->walletEnabled() && this->mRuntime.config.ServerConfig.Plugins.Web.AllowBank;
    }

    bool WebApiContext::marketEnabled() const {
        return MarketPlugin::getShared()->isValid() && this->mRuntime.config.ServerConfig.Plugins.Web.AllowMarket;
    }

    bool WebApiContext::chatEnabled() const {
        return ChatPlugin::getShared()->isValid() && this->mRuntime.config.ServerConfig.Plugins.Web.AllowChat;
    }

    bool WebApiContext::noticeEnabled() const {
        auto notice = NoticePlugin::getShared();
        return notice->isValid() && notice->getDatabase();
    }

    ll::Expected<AuthContext> WebApiContext::authenticate(const std::shared_ptr<IncomingRequest>& request) const {
        if (!this->mRuntime.auth)
            return ll::makeErrorCodeError(WebAuth::makeErrorCode(WebAuthErrorCode::Unauthorized));

        std::string cookie = headerOf(request, "Cookie");
        std::string token = WebAuth::cookieValue(cookie, "loi_session");
        if (token.empty())
            return ll::makeErrorCodeError(WebAuth::makeErrorCode(WebAuthErrorCode::Unauthorized));

        auto session = this->mRuntime.auth->authenticate(token, SystemUtils::getEpochSeconds());
        if (!session.has_value())
            return ll::Unexpected(session.error());

        return AuthContext{ session.value(), token };
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::handleIdempotencyResult(const ll::Expected<WebIdempotencyResult>& begun) const {
        if (!begun.has_value())
            return this->failInternal();

        if (begun->state == WebIdempotencyState::Completed)
            return this->rawJson(200, begun->response);

        if (begun->state == WebIdempotencyState::Pending) {
            auto response = this->fail(oatpp::web::protocol::http::Status::CODE_409, "idempotency_conflict", "Request is still processing");
            return this->withHeader(response, "Retry-After", "1");
        }

        return nullptr;
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::finishMarketAction(const std::shared_ptr<WebDispatchSlot>& slot) const {
        auto outcome = WebDispatch::take(slot);
        return this->failDispatch(outcome);
    }

    std::shared_ptr<OutgoingResponse> WebApiContext::startMarketPlayerAction(
        const std::shared_ptr<IncomingRequest>& request,
        std::shared_ptr<WebDispatchSlot>& slot,
        const std::string& action,
        const std::string& idempotencyAction,
        MarketPlayerTask task
    ) {
        auto auth = this->authenticate(request);
        if (!auth.has_value())
            return this->failAuth(auth.error());

        if (!this->marketEnabled())
            return this->failDisabled("Market is disabled");

        const auto& session = auth.value().session;
        if (this->mRuntime.limiter && !this->mRuntime.limiter->allow(action, session.tokenHash, 10.0, 10.0 / 60.0))
            return this->failRateLimited();

        std::string clientKey = headerOf(request, "Idempotency-Key");
        if (!WebAuth::isValidIdempotencyKey(clientKey))
            return this->failInvalid("Invalid Idempotency-Key");

        if (!this->mRuntime.store || !this->mRuntime.dispatch)
            return this->failInternal();

        long long now = SystemUtils::getEpochSeconds();
        std::string key = session.uuid + ":" + idempotencyAction + ":" + clientKey;
        auto begun = this->mRuntime.store->beginIdempotency(key, session.uuid, idempotencyAction, now, now + 600);
        if (auto early = this->handleIdempotencyResult(begun))
            return early;

        auto runtime = this->mRuntime;
        auto mapper = this->mMapper;
        std::string uuid = session.uuid;
        slot = runtime.dispatch->submit([runtime, mapper, uuid, key, task = std::move(task)]() -> WebDispatchOutcome {
            auto level = ll::service::getLevel();
            if (!level) {
                discardIdempotency(runtime.store.get(), key);
                return dispatchError(500, "internal_error", "Internal error");
            }

            auto player = level->getPlayer(mce::UUID::fromString(uuid));
            if (!player) {
                discardIdempotency(runtime.store.get(), key);
                return dispatchError(409, "player_offline", "Player must be online on this node");
            }

            WebDispatchOutcome outcome = task(*player, runtime);
            if (!outcome.ok) {
                discardIdempotency(runtime.store.get(), key);
                return outcome;
            }

            auto empty = WebEmptyResponse::createShared();
            empty->ok = true;
            empty->data = WebEmptyData::createShared();
            std::string responseBody = toStd(mapper->writeToString(empty));
            saveIdempotencyResponse(runtime.store.get(), key, responseBody);
            return dispatchBody(std::move(responseBody));
        });
        return nullptr;
    }
}
