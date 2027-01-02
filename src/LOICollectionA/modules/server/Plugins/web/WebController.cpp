#include <algorithm>
#include <any>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>
#include <ll/api/io/Logger.h>
#include <ll/api/service/Bedrock.h>

#include <sodium.h>

#include <mc/world/level/Level.h>
#include <mc/world/actor/player/Player.h>

#include <oatpp/core/macro/codegen.hpp>
#include <oatpp/parser/json/mapping/ObjectMapper.hpp>
#include <oatpp/web/protocol/http/incoming/Request.hpp>
#include <oatpp/web/protocol/http/outgoing/ResponseFactory.hpp>
#include <oatpp/web/server/api/ApiController.hpp>
#include <oatpp-websocket/AsyncConnectionHandler.hpp>
#include <oatpp-websocket/Handshaker.hpp>

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"
#include "LOICollectionA/include/server/Plugins/ChatPlugin.h"
#include "LOICollectionA/include/server/Plugins/market/MarketPlugin.h"
#include "LOICollectionA/include/server/Plugins/wallet/WalletPlugin.h"

#include "LOICollectionA/include/server/Plugins/web/WebAuth.h"
#include "LOICollectionA/include/server/Plugins/web/WebController.h"
#include "LOICollectionA/include/server/Plugins/web/WebDispatch.h"
#include "LOICollectionA/include/server/Plugins/web/WebDto.h"
#include "LOICollectionA/include/server/Plugins/web/WebHub.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"
#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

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

        struct ErrorInfo {
            int status = 500;
            std::string code = "internal_error";
            std::string message = "Internal error";
        };

        struct OverviewPayload {
            long long balance = 0;
            long long principal = 0;
            long long interest = 0;
            int rank = 0;
            int rankTotal = 0;
            int online = 0;
            std::vector<WalletLedgerEntry> recent;
        };

        struct BankPayload {
            long long balance = 0;
        };

        struct ChatPayload {
            std::string id;
            std::string uuid;
            std::string name;
            std::string content;
            std::string formatted;
            long long time = 0;
        };

        ErrorInfo chatErrorInfo(const ll::Error& error) {
            if (error.isA<ll::ErrorCodeError>()) {
                auto ec = error.as<ll::ErrorCodeError>().ec;
                if (ec == ChatPlugin::makeErrorCode(ChatPluginErrorCode::Muted))
                    return { 409, "muted", "Player is muted" };
                if (ec == ChatPlugin::makeErrorCode(ChatPluginErrorCode::Invalid))
                    return { 403, "module_disabled", "Chat module is disabled" };
            }
            return { 500, "internal_error", "Internal error" };
        }

        ErrorInfo marketErrorInfo(const ll::Error& error) {
            if (error.isA<ll::ErrorCodeError>()) {
                auto ec = error.as<ll::ErrorCodeError>().ec;
                if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::Invalid)
                    || ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::Invalid))
                    return { 403, "module_disabled", "Market module is disabled" };
                if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::ItemNotFound))
                    return { 404, "not_found", "Listing not found" };
                if (ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::InsufficientBalance))
                    return { 409, "insufficient_balance", "Insufficient balance" };
                if (ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::InvalidArgument))
                    return { 400, "invalid_argument", "Invalid argument" };
            }
            return { 500, "internal_error", "Internal error" };
        }

        WebDispatchOutcome marketErrorOutcome(const ll::Error& error, observer<WebPlugin> plugin) {
            auto info = marketErrorInfo(error);
            if (info.status == 500 && plugin && plugin->getLogger())
                error.log(*plugin->getLogger());

            WebDispatchOutcome outcome;
            outcome.ok = false;
            outcome.status = info.status;
            outcome.code = info.code;
            outcome.message = info.message;
            return outcome;
        }

        std::string randomDeliveryId() {
            static bool initialized = sodium_init() >= 0;
            static_cast<void>(initialized);

            unsigned char bytes[8];
            randombytes_buf(bytes, sizeof(bytes));

            static const char* digits = "0123456789abcdef";
            std::string id;
            id.reserve(16);
            for (unsigned char byte : bytes) {
                id.push_back(digits[(byte >> 4) & 0x0F]);
                id.push_back(digits[byte & 0x0F]);
            }
            return id;
        }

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

        ErrorInfo walletErrorInfo(const ll::Error& error) {
            if (error.isA<ll::ErrorCodeError>()) {
                auto ec = error.as<ll::ErrorCodeError>().ec;
                if (ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::Invalid))
                    return { 403, "module_disabled", "Wallet module is disabled" };
                if (ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::NotFound))
                    return { 404, "not_found", "Target player not found" };
                if (ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::BelowMinimum))
                    return { 409, "below_minimum", "Transfer amount below minimum" };
                if (ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::DailyLimitExceeded))
                    return { 429, "daily_limit_exceeded", "Daily transfer limit exceeded" };
                if (ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::CooldownActive))
                    return { 429, "cooldown_active", "Transfer cooldown is active" };
                if (ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::ConfirmRequired))
                    return { 409, "confirm_required", "Large transfer requires confirmation" };
                if (ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::BankEmpty))
                    return { 404, "not_found", "No bank deposit found" };
                if (ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::BelowMinDeposit))
                    return { 409, "below_min_deposit", "Deposit below the minimum amount" };
                if (ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::InsufficientBalance))
                    return { 409, "insufficient_balance", "Insufficient balance" };
                if (ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::InvalidArgument))
                    return { 400, "invalid_argument", "Invalid argument" };
            }
            return { 500, "internal_error", "Internal error" };
        }

        WebDispatchOutcome walletErrorOutcome(const ll::Error& error, observer<WebPlugin> plugin) {
            auto info = walletErrorInfo(error);
            if (info.status == 500 && plugin && plugin->getLogger())
                error.log(*plugin->getLogger());

            WebDispatchOutcome outcome;
            outcome.ok = false;
            outcome.status = info.status;
            outcome.code = info.code;
            outcome.message = info.message;
            return outcome;
        }

        std::string resolvePlayerUuid(const std::string& name) {
            if (name.empty())
                return {};

            auto level = ll::service::getLevel();
            if (!level)
                return {};

            if (auto player = level->getPlayer(name))
                return player->getUuid().asString();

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

        std::string transferEventJson(const WalletTransferResult& result, const std::string& fromUuid, const std::string& fromName, long long time) {
            return std::string("{\"fromUuid\":\"") + jsonEscape(fromUuid)
                + "\",\"fromName\":\"" + jsonEscape(fromName)
                + "\",\"toUuid\":\"" + jsonEscape(result.targetUuid)
                + "\",\"toName\":\"" + jsonEscape(result.targetName)
                + "\",\"amount\":" + std::to_string(result.amount)
                + ",\"fee\":" + std::to_string(result.fee)
                + ",\"received\":" + std::to_string(result.received)
                + ",\"time\":" + std::to_string(time)
                + "}";
        }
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
            auto empty = WebEmptyResponse::createShared();
            empty->ok = true;
            empty->data = WebEmptyData::createShared();
            auto response = this->ok(empty);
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

        std::shared_ptr<OutgoingResponse> rawJson(int statusCode, const std::string& body) const {
            auto response = this->createResponse(oatpp::web::protocol::http::Status(statusCode, "OK"), oatpp::String(body));
            response->putHeader("Content-Type", "application/json; charset=utf-8");
            return response;
        }

        std::shared_ptr<OutgoingResponse> withHeader(std::shared_ptr<OutgoingResponse> response, const char* name, const std::string& value) const {
            response->putHeader(name, value.c_str());
            return response;
        }

        std::string serialize(const oatpp::Void& dto) const {
            return WebControllerDetail::toStd(this->mMapper->writeToString(dto));
        }

        std::shared_ptr<OutgoingResponse> failWallet(const ll::Error& error) const {
            auto info = WebControllerDetail::walletErrorInfo(error);
            if (info.status == 500 && this->mRuntime.plugin && this->mRuntime.plugin->getLogger())
                error.log(*this->mRuntime.plugin->getLogger());
            return this->fail(oatpp::web::protocol::http::Status(info.status, "Error"), info.code, info.message);
        }

        std::shared_ptr<OutgoingResponse> failDispatch(const WebDispatchOutcome& outcome) const {
            if (!outcome.body.empty())
                return this->rawJson(outcome.status > 0 ? outcome.status : 200, outcome.body);

            int status = outcome.status > 0 ? outcome.status : 500;
            std::string code = outcome.code.empty() ? "internal_error" : outcome.code;
            std::string message = outcome.message.empty() ? code : outcome.message;
            return this->fail(oatpp::web::protocol::http::Status(status, "Error"), code, message);
        }

        std::shared_ptr<OutgoingResponse> startOverview(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            auto runtime = this->mRuntime;
            std::string uuid = auth.value().session.uuid;
            slot = runtime.dispatch->submit([runtime, uuid]() -> WebDispatchOutcome {
                WebControllerDetail::OverviewPayload payload;
                auto wallet = WalletPlugin::getShared();
                if (wallet->isValid()) {
                    if (auto value = wallet->getBalance(uuid); value.has_value())
                        payload.balance = value.value();
                    if (auto value = wallet->getBank(uuid); value.has_value()) {
                        payload.principal = value->principal;
                        payload.interest = value->interest;
                    }
                    if (auto value = wallet->getWealthRank(uuid); value.has_value())
                        payload.rank = value->first;
                    if (auto value = wallet->getWealthRanking(0); value.has_value())
                        payload.rankTotal = static_cast<int>(value->size());
                    if (auto value = wallet->getLedgerPage(uuid, "", 5); value.has_value())
                        payload.recent = std::move(value->entries);
                }
                if (runtime.plugin)
                    payload.online = runtime.plugin->getOnlineCount();

                WebDispatchOutcome outcome;
                outcome.ok = true;
                outcome.status = 200;
                outcome.payload = std::move(payload);
                return outcome;
            });
            return nullptr;
        }

        std::shared_ptr<OutgoingResponse> finishOverview(const std::shared_ptr<WebDispatchSlot>& slot) const {
            auto outcome = WebDispatch::take(slot);
            if (!outcome.ok)
                return this->failDispatch(outcome);

            auto payload = std::any_cast<WebControllerDetail::OverviewPayload>(outcome.payload);

            auto bank = WebBankData::createShared();
            bank->principal = payload.principal;
            bank->interest = payload.interest;

            auto recent = oatpp::List<oatpp::Object<WebLedgerEntry>>::createShared();
            for (const auto& entry : payload.recent) {
                auto item = WebLedgerEntry::createShared();
                item->id = entry.id.c_str();
                item->fromUuid = entry.fromUuid.c_str();
                item->fromName = entry.fromName.c_str();
                item->toUuid = entry.toUuid.c_str();
                item->toName = entry.toName.c_str();
                item->type = entry.type.c_str();
                item->amount = entry.amount;
                item->fee = entry.fee;
                item->time = entry.timeNs / 1000000000LL;
                item->direction = entry.outgoing ? "out" : "in";
                recent->push_back(item);
            }

            auto data = WebOverviewData::createShared();
            data->balance = payload.balance;
            data->bank = bank;
            data->rank = payload.rank;
            data->rankTotal = payload.rankTotal;
            data->online = payload.online;
            data->recentLedger = recent;

            auto dto = WebOverviewResponse::createShared();
            dto->ok = true;
            dto->data = data;
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> handleLedger(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            auto wallet = WalletPlugin::getShared();
            if (!wallet->isValid())
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Wallet module is disabled");

            std::string before = WebControllerDetail::queryOf(request, "before");
            int limit = SystemUtils::toInt(WebControllerDetail::queryOf(request, "limit", "20"), 20);

            auto page = wallet->getLedgerPage(auth.value().session.uuid, before, limit);
            if (!page.has_value())
                return this->failWallet(page.error());

            auto entries = oatpp::List<oatpp::Object<WebLedgerEntry>>::createShared();
            for (const auto& entry : page.value().entries) {
                auto item = WebLedgerEntry::createShared();
                item->id = entry.id.c_str();
                item->fromUuid = entry.fromUuid.c_str();
                item->fromName = entry.fromName.c_str();
                item->toUuid = entry.toUuid.c_str();
                item->toName = entry.toName.c_str();
                item->type = entry.type.c_str();
                item->amount = entry.amount;
                item->fee = entry.fee;
                item->time = entry.timeNs / 1000000000LL;
                item->direction = entry.outgoing ? "out" : "in";
                entries->push_back(item);
            }

            auto data = WebLedgerPageData::createShared();
            data->entries = entries;
            data->nextCursor = page.value().nextCursor.c_str();
            data->hasMore = page.value().hasMore;

            auto dto = WebLedgerPageResponse::createShared();
            dto->ok = true;
            dto->data = data;
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> handleBank(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            auto wallet = WalletPlugin::getShared();
            if (!wallet->isValid())
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Wallet module is disabled");

            auto bank = wallet->getBank(auth.value().session.uuid);
            if (!bank.has_value())
                return this->failWallet(bank.error());

            auto data = WebBankData::createShared();
            data->principal = bank->principal;
            data->interest = bank->interest;

            auto dto = WebBankResponse::createShared();
            dto->ok = true;
            dto->data = data;
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> startTransfer(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body, std::shared_ptr<WebDispatchSlot>& slot) {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto wallet = WalletPlugin::getShared();
            if (!wallet->isValid() || !options.AllowTransfer)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Transfer is disabled");

            if (body && body->size() > 64 * 1024)
                return this->fail(oatpp::web::protocol::http::Status::CODE_413, "payload_too_large", "Request body too large");

            oatpp::Object<WebTransferRequest> dto;
            try {
                dto = this->mMapper->readFromString<oatpp::Object<WebTransferRequest>>(body ? body : oatpp::String("{}"));
            } catch (...) {
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");
            }

            if (!dto)
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            std::string target = WebControllerDetail::toStd(dto->target);
            if (!WebAuth::isValidPlayerName(target))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid target player name");

            long long amount = dto->amount ? static_cast<long long>(*dto->amount) : 0;
            if (!WebAuth::isValidAmount(amount))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid amount");

            bool confirmed = dto->confirmed ? static_cast<bool>(*dto->confirmed) : false;
            std::string note = WebAuth::sanitizeText(WebControllerDetail::toStd(dto->note), 64);

            std::string clientKey = WebControllerDetail::headerOf(request, "Idempotency-Key");
            if (!WebAuth::isValidIdempotencyKey(clientKey))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid Idempotency-Key");

            const auto& session = auth.value().session;
            if (this->mRuntime.limiter) {
                if (!this->mRuntime.limiter->allow("transfer_fast", session.tokenHash, 1.0, 0.5)
                    || !this->mRuntime.limiter->allow("transfer_min", session.tokenHash, 20.0, 20.0 / 60.0))
                    return this->fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");
            }

            long long now = SystemUtils::getEpochSeconds();
            std::string key = session.uuid + ":transfer:" + clientKey;

            auto begun = this->mRuntime.store->beginIdempotency(key, session.uuid, "transfer", now, now + 600);
            if (!begun.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

            if (begun->state == WebIdempotencyState::Completed)
                return this->rawJson(200, begun->response);

            if (begun->state == WebIdempotencyState::Pending) {
                auto response = this->fail(oatpp::web::protocol::http::Status::CODE_409, "idempotency_conflict", "Request is still processing");
                return this->withHeader(response, "Retry-After", "1");
            }

            auto runtime = this->mRuntime;
            auto mapper = this->mMapper;
            std::string uuid = session.uuid;
            std::string name = session.name;
            slot = runtime.dispatch->submit([runtime, mapper, uuid, name, target, amount, confirmed, note, key, now]() -> WebDispatchOutcome {
                auto wallet = WalletPlugin::getShared();
                if (!wallet->isValid()) {
                    if (runtime.store)
                        runtime.store->failIdempotency(key).or_else([](ll::Error) -> ll::Expected<void> { return {}; });
                    WebDispatchOutcome outcome;
                    outcome.ok = false;
                    outcome.status = 403;
                    outcome.code = "module_disabled";
                    outcome.message = "Wallet module is disabled";
                    return outcome;
                }

                std::string targetUuid = WebControllerDetail::resolvePlayerUuid(target);
                if (targetUuid.empty()) {
                    if (runtime.store)
                        runtime.store->failIdempotency(key).or_else([](ll::Error) -> ll::Expected<void> { return {}; });
                    WebDispatchOutcome outcome;
                    outcome.ok = false;
                    outcome.status = 404;
                    outcome.code = "not_found";
                    outcome.message = "Target player not found";
                    return outcome;
                }

                auto transferred = wallet->transferFrom(uuid, name, targetUuid, amount, confirmed);
                if (!transferred.has_value()) {
                    if (runtime.store)
                        runtime.store->failIdempotency(key).or_else([](ll::Error) -> ll::Expected<void> { return {}; });
                    return WebControllerDetail::walletErrorOutcome(transferred.error(), runtime.plugin);
                }

                const auto& result = transferred.value();

                auto data = WebTransferData::createShared();
                data->amount = result.amount;
                data->fee = result.fee;
                data->received = result.received;
                data->balance = result.balance;
                data->target = result.targetUuid.c_str();
                data->targetName = result.targetName.c_str();

                auto dto = WebTransferResponse::createShared();
                dto->ok = true;
                dto->data = data;
                std::string responseBody = WebControllerDetail::toStd(mapper->writeToString(dto));

                if (runtime.store)
                    runtime.store->completeIdempotency(key, responseBody).or_else([](ll::Error) -> ll::Expected<void> { return {}; });

                if (runtime.plugin && runtime.plugin->getLogger()) {
                    runtime.plugin->getLogger()->info("Web transfer: from={} to={} amount={} fee={} confirmed={} note={}",
                        name, result.targetName, result.amount, result.fee, confirmed, note);
                }

                WebDispatchOutcome outcome;
                outcome.ok = true;
                outcome.status = 200;
                outcome.body = std::move(responseBody);
                return outcome;
            });
            return nullptr;
        }

        std::shared_ptr<OutgoingResponse> finishTransfer(const std::shared_ptr<WebDispatchSlot>& slot) const {
            auto outcome = WebDispatch::take(slot);
            return this->failDispatch(outcome);
        }

        std::shared_ptr<OutgoingResponse> startBankDeposit(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body, std::shared_ptr<WebDispatchSlot>& slot) {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto wallet = WalletPlugin::getShared();
            if (!wallet->isValid() || !options.AllowBank)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Bank is disabled");

            if (body && body->size() > 64 * 1024)
                return this->fail(oatpp::web::protocol::http::Status::CODE_413, "payload_too_large", "Request body too large");

            oatpp::Object<WebBankDepositRequest> dto;
            try {
                dto = this->mMapper->readFromString<oatpp::Object<WebBankDepositRequest>>(body ? body : oatpp::String("{}"));
            } catch (...) {
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");
            }

            if (!dto)
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            long long amount = dto->amount ? static_cast<long long>(*dto->amount) : 0;
            if (!WebAuth::isValidAmount(amount))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid amount");

            auto runtime = this->mRuntime;
            std::string uuid = auth.value().session.uuid;
            slot = runtime.dispatch->submit([runtime, uuid, amount]() -> WebDispatchOutcome {
                auto level = ll::service::getLevel();
                if (!level) {
                    WebDispatchOutcome outcome;
                    outcome.ok = false;
                    outcome.status = 500;
                    outcome.code = "internal_error";
                    outcome.message = "Internal error";
                    return outcome;
                }

                auto player = level->getPlayer(mce::UUID::fromString(uuid));
                if (!player) {
                    WebDispatchOutcome outcome;
                    outcome.ok = false;
                    outcome.status = 409;
                    outcome.code = "player_offline";
                    outcome.message = "Player must be online for bank operations";
                    return outcome;
                }

                auto wallet = WalletPlugin::getShared();
                auto deposited = wallet->bankDeposit(*player, amount);
                if (!deposited.has_value())
                    return WebControllerDetail::walletErrorOutcome(deposited.error(), runtime.plugin);

                auto balance = wallet->getBalance(uuid);
                if (!balance.has_value())
                    return WebControllerDetail::walletErrorOutcome(balance.error(), runtime.plugin);

                WebControllerDetail::BankPayload payload{ balance.value() };
                WebDispatchOutcome outcome;
                outcome.ok = true;
                outcome.status = 200;
                outcome.payload = payload;
                return outcome;
            });
            return nullptr;
        }

        std::shared_ptr<OutgoingResponse> startBankWithdraw(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto wallet = WalletPlugin::getShared();
            if (!wallet->isValid() || !options.AllowBank)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Bank is disabled");

            auto runtime = this->mRuntime;
            std::string uuid = auth.value().session.uuid;
            slot = runtime.dispatch->submit([runtime, uuid]() -> WebDispatchOutcome {
                auto level = ll::service::getLevel();
                if (!level) {
                    WebDispatchOutcome outcome;
                    outcome.ok = false;
                    outcome.status = 500;
                    outcome.code = "internal_error";
                    outcome.message = "Internal error";
                    return outcome;
                }

                auto player = level->getPlayer(mce::UUID::fromString(uuid));
                if (!player) {
                    WebDispatchOutcome outcome;
                    outcome.ok = false;
                    outcome.status = 409;
                    outcome.code = "player_offline";
                    outcome.message = "Player must be online for bank operations";
                    return outcome;
                }

                auto wallet = WalletPlugin::getShared();
                auto withdrawn = wallet->bankWithdraw(*player);
                if (!withdrawn.has_value())
                    return WebControllerDetail::walletErrorOutcome(withdrawn.error(), runtime.plugin);

                auto balance = wallet->getBalance(uuid);
                if (!balance.has_value())
                    return WebControllerDetail::walletErrorOutcome(balance.error(), runtime.plugin);

                WebControllerDetail::BankPayload payload{ balance.value() };
                WebDispatchOutcome outcome;
                outcome.ok = true;
                outcome.status = 200;
                outcome.payload = payload;
                return outcome;
            });
            return nullptr;
        }

        std::shared_ptr<OutgoingResponse> finishBank(const std::shared_ptr<WebDispatchSlot>& slot) const {
            auto outcome = WebDispatch::take(slot);
            if (!outcome.ok)
                return this->failDispatch(outcome);

            auto payload = std::any_cast<WebControllerDetail::BankPayload>(outcome.payload);
            auto data = WebBankActionData::createShared();
            data->balance = payload.balance;

            auto dto = WebBankActionResponse::createShared();
            dto->ok = true;
            dto->data = data;
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> handleChatHistory(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            if (!ChatPlugin::getShared()->isValid() || !options.AllowChat)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Chat is disabled");

            if (!this->mRuntime.hub)
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

            std::string before = WebControllerDetail::queryOf(request, "before");
            int limit = std::clamp(SystemUtils::toInt(WebControllerDetail::queryOf(request, "limit", "50"), 50), 1, 100);

            auto messages = this->mRuntime.hub->history(before, limit + 1);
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
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> startChatSend(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body, std::shared_ptr<WebDispatchSlot>& slot) {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            if (!ChatPlugin::getShared()->isValid() || !options.AllowChat)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Chat is disabled");

            if (body && body->size() > 64 * 1024)
                return this->fail(oatpp::web::protocol::http::Status::CODE_413, "payload_too_large", "Request body too large");

            oatpp::Object<WebChatRequest> dto;
            try {
                dto = this->mMapper->readFromString<oatpp::Object<WebChatRequest>>(body ? body : oatpp::String("{}"));
            } catch (...) {
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");
            }

            if (!dto)
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            std::string content = WebAuth::sanitizeText(WebControllerDetail::toStd(dto->content), options.ChatMaxLength);
            if (content.empty())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Message content is empty");

            const auto& session = auth.value().session;
            std::string ip = WebServer::clientIp(request, options);
            if (this->mRuntime.limiter) {
                if (!this->mRuntime.limiter->allow("chat_fast", session.tokenHash, 5.0, 1.0)
                    || !this->mRuntime.limiter->allow("chat_ip", ip, 30.0, 0.5))
                    return this->fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");
            }

            auto runtime = this->mRuntime;
            std::string uuid = session.uuid;
            std::string name = session.name;
            slot = runtime.dispatch->submit([runtime, uuid, name, content]() -> WebDispatchOutcome {
                auto chat = ChatPlugin::getShared();
                auto result = chat->broadcastHeadless(uuid, name, content, "web");
                if (!result.has_value()) {
                    auto info = WebControllerDetail::chatErrorInfo(result.error());
                    if (info.status == 500 && runtime.plugin && runtime.plugin->getLogger())
                        result.error().log(*runtime.plugin->getLogger());

                    WebDispatchOutcome outcome;
                    outcome.ok = false;
                    outcome.status = info.status;
                    outcome.code = info.code;
                    outcome.message = info.message;
                    return outcome;
                }

                WebControllerDetail::ChatPayload payload;
                payload.id = std::to_string(result->time) + "_" + uuid;
                payload.uuid = uuid;
                payload.name = name;
                payload.content = result->content;
                payload.formatted = result->formatted;
                payload.time = result->time;

                WebDispatchOutcome outcome;
                outcome.ok = true;
                outcome.status = 200;
                outcome.payload = std::move(payload);
                return outcome;
            });
            return nullptr;
        }

        std::shared_ptr<OutgoingResponse> finishChatSend(const std::shared_ptr<WebDispatchSlot>& slot) const {
            auto outcome = WebDispatch::take(slot);
            if (!outcome.ok)
                return this->failDispatch(outcome);

            auto payload = std::any_cast<WebControllerDetail::ChatPayload>(outcome.payload);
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
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> handleWsUpgrade(const std::shared_ptr<IncomingRequest>& request) {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            std::string host = WebControllerDetail::headerOf(request, "Host");
            std::string origin = WebControllerDetail::headerOf(request, "Origin");
            std::string expected = options.PublicUrl.empty()
                ? WebServer::originHost("http://" + host)
                : WebServer::originHost(options.PublicUrl);
            if (origin.empty() || !WebServer::originMatchesHost(origin, expected))
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "forbidden", "Origin mismatch");

            std::string ip = WebServer::clientIp(request, options);
            if (this->mRuntime.limiter && !this->mRuntime.limiter->allow("ws", ip, 6.0, 0.1))
                return this->fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");

            if (!this->mRuntime.hub)
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

            const auto& session = auth.value().session;
            if (this->mRuntime.hub->sessionConnectionCount(session.tokenHash) >= 2
                || this->mRuntime.hub->connectionCount() >= static_cast<std::size_t>(std::max(1, options.MaxConnections)))
                return this->fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many connections");

            std::string connectionId = this->mRuntime.hub->nextConnectionId();
            auto params = std::make_shared<oatpp::network::ConnectionHandler::ParameterMap>();
            (*params)["id"] = oatpp::String(connectionId);
            (*params)["token"] = oatpp::String(session.tokenHash);
            (*params)["uuid"] = oatpp::String(session.uuid);
            (*params)["name"] = oatpp::String(session.name);

            auto response = oatpp::websocket::Handshaker::serversideHandshake(
                request->getHeaders(), this->mRuntime.hub->createHandler()
            );
            response->setConnectionUpgradeParameters(params);
            return response;
        }

        std::shared_ptr<OutgoingResponse> handleMarketItems(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto market = MarketPlugin::getShared();
            if (!market->isValid() || !options.AllowMarket)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

            std::string query = WebAuth::sanitizeText(WebControllerDetail::queryOf(request, "q"), 64);
            std::string sort = WebControllerDetail::queryOf(request, "sort", "new");
            std::string before = WebControllerDetail::queryOf(request, "before");
            int limit = std::clamp(SystemUtils::toInt(WebControllerDetail::queryOf(request, "limit", "20"), 20), 1, 50);

            auto page = market->getListingsPage(query, sort, before, limit);
            if (!page.has_value()) {
                auto info = WebControllerDetail::marketErrorInfo(page.error());
                if (info.status == 500 && this->mRuntime.plugin && this->mRuntime.plugin->getLogger())
                    page.error().log(*this->mRuntime.plugin->getLogger());
                return this->fail(oatpp::web::protocol::http::Status(info.status, "Error"), info.code, info.message);
            }

            auto items = oatpp::List<oatpp::Object<WebMarketItem>>::createShared();
            for (const auto& entry : page.value().items) {
                auto item = WebMarketItem::createShared();
                item->id = entry.id.c_str();
                item->name = entry.name.c_str();
                item->icon = entry.icon.c_str();
                item->introduce = entry.introduce.c_str();
                item->seller = entry.sellerName.c_str();
                item->sellerUuid = entry.sellerUuid.c_str();
                item->quantity = entry.quantity;
                item->price = entry.price;
                item->unitPrice = entry.quantity > 0 ? static_cast<double>(entry.price) / static_cast<double>(entry.quantity) : static_cast<double>(entry.price);
                item->time = entry.timeNs / 1000000000LL;
                items->push_back(item);
            }

            auto data = WebMarketItemsData::createShared();
            data->items = items;
            data->nextCursor = page.value().nextCursor.c_str();
            data->hasMore = page.value().hasMore;

            auto dto = WebMarketItemsResponse::createShared();
            dto->ok = true;
            dto->data = data;
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> startMarketBuy(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto market = MarketPlugin::getShared();
            if (!market->isValid() || !options.AllowMarket)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

            std::string id = WebControllerDetail::toStd(request->getPathVariable("id"));
            if (!WebAuth::isValidListingId(id))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid listing id");

            std::string clientKey = WebControllerDetail::headerOf(request, "Idempotency-Key");
            if (!WebAuth::isValidIdempotencyKey(clientKey))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid Idempotency-Key");

            const auto& session = auth.value().session;
            if (this->mRuntime.limiter && !this->mRuntime.limiter->allow("buy", session.tokenHash, 2.0, 2.0))
                return this->fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");

            long long now = SystemUtils::getEpochSeconds();
            std::string key = session.uuid + ":market_buy:" + clientKey;

            auto begun = this->mRuntime.store->beginIdempotency(key, session.uuid, "market_buy", now, now + 600);
            if (!begun.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

            if (begun->state == WebIdempotencyState::Completed)
                return this->rawJson(200, begun->response);

            if (begun->state == WebIdempotencyState::Pending) {
                auto response = this->fail(oatpp::web::protocol::http::Status::CODE_409, "idempotency_conflict", "Request is still processing");
                return this->withHeader(response, "Retry-After", "1");
            }

            auto runtime = this->mRuntime;
            auto mapper = this->mMapper;
            std::string uuid = session.uuid;
            std::string name = session.name;
            slot = runtime.dispatch->submit([runtime, mapper, uuid, name, id, key, now]() -> WebDispatchOutcome {
                auto market = MarketPlugin::getShared();
                auto wallet = WalletPlugin::getShared();
                if (!market->isValid() || !wallet->isValid()) {
                    if (runtime.store)
                        runtime.store->failIdempotency(key).or_else([](ll::Error) -> ll::Expected<void> { return {}; });
                    WebDispatchOutcome outcome;
                    outcome.ok = false;
                    outcome.status = 403;
                    outcome.code = "module_disabled";
                    outcome.message = "Market module is disabled";
                    return outcome;
                }

                auto purchased = market->buyListingHeadless(uuid, name, id);
                if (!purchased.has_value()) {
                    if (runtime.store)
                        runtime.store->failIdempotency(key).or_else([](ll::Error) -> ll::Expected<void> { return {}; });
                    return WebControllerDetail::marketErrorOutcome(purchased.error(), runtime.plugin);
                }

                const auto& purchase = purchased.value();
                std::string deliveryId = WebControllerDetail::randomDeliveryId();
                WebDelivery delivery;
                delivery.id = deliveryId;
                delivery.uuid = uuid;
                delivery.name = name;
                delivery.itemData = purchase.itemData;
                delivery.source = id;
                delivery.createdAt = now;

                if (runtime.store) {
                    auto queued = runtime.store->enqueueDelivery(delivery);
                    if (!queued.has_value()) {
                        if (runtime.plugin && runtime.plugin->getLogger())
                            queued.error().log(*runtime.plugin->getLogger());
                        runtime.store->failIdempotency(key).or_else([](ll::Error) -> ll::Expected<void> { return {}; });
                        WebDispatchOutcome outcome;
                        outcome.ok = false;
                        outcome.status = 500;
                        outcome.code = "internal_error";
                        outcome.message = "Internal error";
                        return outcome;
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

                auto dto = WebPurchaseResponse::createShared();
                dto->ok = true;
                dto->data = data;
                std::string responseBody = WebControllerDetail::toStd(mapper->writeToString(dto));

                if (runtime.store)
                    runtime.store->completeIdempotency(key, responseBody).or_else([](ll::Error) -> ll::Expected<void> { return {}; });

                if (runtime.hub) {
                    std::string eventJson = "{\"deliveryId\":\"" + WebControllerDetail::jsonEscape(deliveryId)
                        + "\",\"itemName\":\"" + WebControllerDetail::jsonEscape(purchase.itemName)
                        + "\",\"price\":" + std::to_string(purchase.price)
                        + ",\"time\":" + std::to_string(now) + "}";
                    runtime.hub->sendToUuid(uuid, "delivery.queued", eventJson);
                }

                if (runtime.plugin && runtime.plugin->getLogger())
                    runtime.plugin->getLogger()->info("Web market purchase: buyer={} listing={} item={} price={} delivery={}",
                        name, id, purchase.itemName, purchase.price, deliveryId);

                WebDispatchOutcome outcome;
                outcome.ok = true;
                outcome.status = 200;
                outcome.body = std::move(responseBody);
                return outcome;
            });
            return nullptr;
        }

        std::shared_ptr<OutgoingResponse> finishMarketBuy(const std::shared_ptr<WebDispatchSlot>& slot) const {
            auto outcome = WebDispatch::take(slot);
            return this->failDispatch(outcome);
        }

        std::shared_ptr<OutgoingResponse> handleMarketStores(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            if (!MarketPlugin::getShared()->isValid() || !options.AllowMarket)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

            auto stores = this->mRuntime.plugin ? this->mRuntime.plugin->getStoreRankingSnapshot() : std::vector<WebStoreSnapshot>{};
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
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> handleWealthRanking(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            auto ranking = this->mRuntime.plugin ? this->mRuntime.plugin->getWealthRankingSnapshot() : std::vector<std::pair<std::string, long long>>{};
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
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> handleStoreRanking(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            auto stores = this->mRuntime.plugin ? this->mRuntime.plugin->getStoreRankingSnapshot() : std::vector<WebStoreSnapshot>{};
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
            return this->ok(dto);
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
                return request->readBodyToStringAsync().callbackTo(&Logout::onBody);
            }

            Action onBody(const oatpp::String& body) {
                if (body && body->size() > 64 * 1024)
                    return _return(controller->fail(oatpp::web::protocol::http::Status::CODE_413, "payload_too_large", "Request body too large"));
                return _return(controller->handleLogout(request));
            }
        };

        ENDPOINT_ASYNC("GET", "/api/session", Session) {
            ENDPOINT_ASYNC_INIT(Session)

            Action act() override {
                return _return(controller->handleSession(request));
            }
        };

        ENDPOINT_ASYNC("GET", "/api/overview", Overview) {
            ENDPOINT_ASYNC_INIT(Overview)

            std::shared_ptr<WebDispatchSlot> mSlot;

            Action act() override {
                if (auto immediate = controller->startOverview(request, mSlot))
                    return _return(immediate);
                return yieldTo(&Overview::awaitResult);
            }

            Action awaitResult() {
                if (!WebDispatch::done(mSlot))
                    return WebDispatch::waitAsync(mSlot);
                return _return(controller->finishOverview(mSlot));
            }
        };

        ENDPOINT_ASYNC("GET", "/api/wallet/ledger", Ledger) {
            ENDPOINT_ASYNC_INIT(Ledger)

            Action act() override {
                return _return(controller->handleLedger(request));
            }
        };

        ENDPOINT_ASYNC("POST", "/api/wallet/transfer", Transfer) {
            ENDPOINT_ASYNC_INIT(Transfer)

            std::shared_ptr<WebDispatchSlot> mSlot;

            Action act() override {
                return request->readBodyToStringAsync().callbackTo(&Transfer::onBody);
            }

            Action onBody(const oatpp::String& body) {
                if (auto immediate = controller->startTransfer(request, body, mSlot))
                    return _return(immediate);
                return yieldTo(&Transfer::awaitResult);
            }

            Action awaitResult() {
                if (!WebDispatch::done(mSlot))
                    return WebDispatch::waitAsync(mSlot);
                return _return(controller->finishTransfer(mSlot));
            }
        };

        ENDPOINT_ASYNC("GET", "/api/wallet/bank", Bank) {
            ENDPOINT_ASYNC_INIT(Bank)

            Action act() override {
                return _return(controller->handleBank(request));
            }
        };

        ENDPOINT_ASYNC("POST", "/api/wallet/bank/deposit", BankDeposit) {
            ENDPOINT_ASYNC_INIT(BankDeposit)

            std::shared_ptr<WebDispatchSlot> mSlot;

            Action act() override {
                return request->readBodyToStringAsync().callbackTo(&BankDeposit::onBody);
            }

            Action onBody(const oatpp::String& body) {
                if (auto immediate = controller->startBankDeposit(request, body, mSlot))
                    return _return(immediate);
                return yieldTo(&BankDeposit::awaitResult);
            }

            Action awaitResult() {
                if (!WebDispatch::done(mSlot))
                    return WebDispatch::waitAsync(mSlot);
                return _return(controller->finishBank(mSlot));
            }
        };

        ENDPOINT_ASYNC("POST", "/api/wallet/bank/withdraw", BankWithdraw) {
            ENDPOINT_ASYNC_INIT(BankWithdraw)

            std::shared_ptr<WebDispatchSlot> mSlot;

            Action act() override {
                return request->readBodyToStringAsync().callbackTo(&BankWithdraw::onBody);
            }

            Action onBody(const oatpp::String& body) {
                if (body && body->size() > 64 * 1024)
                    return _return(controller->fail(oatpp::web::protocol::http::Status::CODE_413, "payload_too_large", "Request body too large"));
                if (auto immediate = controller->startBankWithdraw(request, mSlot))
                    return _return(immediate);
                return yieldTo(&BankWithdraw::awaitResult);
            }

            Action awaitResult() {
                if (!WebDispatch::done(mSlot))
                    return WebDispatch::waitAsync(mSlot);
                return _return(controller->finishBank(mSlot));
            }
        };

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

        ENDPOINT_ASYNC("GET", "/api/ws", Ws) {
            ENDPOINT_ASYNC_INIT(Ws)

            Action act() override {
                return _return(controller->handleWsUpgrade(request));
            }
        };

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
                return request->readBodyToStringAsync().callbackTo(&MarketBuy::onBody);
            }

            Action onBody(const oatpp::String& body) {
                if (body && body->size() > 64 * 1024)
                    return _return(controller->fail(oatpp::web::protocol::http::Status::CODE_413, "payload_too_large", "Request body too large"));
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
