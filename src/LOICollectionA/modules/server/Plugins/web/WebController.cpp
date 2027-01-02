#include <algorithm>
#include <any>
#include <functional>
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
#include <mc/world/actor/player/PlayerInventory.h>
#include <mc/world/actor/player/Inventory.h>
#include <mc/world/item/ItemStack.h>

#include <oatpp/core/macro/codegen.hpp>
#include <oatpp/parser/json/mapping/ObjectMapper.hpp>
#include <oatpp/web/protocol/http/incoming/Request.hpp>
#include <oatpp/web/protocol/http/outgoing/ResponseFactory.hpp>
#include <oatpp/web/server/api/ApiController.hpp>
#include <oatpp-websocket/AsyncConnectionHandler.hpp>
#include <oatpp-websocket/Handshaker.hpp>

#include <nlohmann/json.hpp>

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"
#include "LOICollectionA/include/server/Plugins/ChatPlugin.h"
#include "LOICollectionA/include/server/Plugins/NoticePlugin.h"
#include "LOICollectionA/include/server/Plugins/market/MarketPlugin.h"
#include "LOICollectionA/include/server/Plugins/wallet/WalletPlugin.h"

#include "LOICollectionA/data/json/JsonStorage.h"

#include "LOICollectionA/include/server/Plugins/web/WebAuth.h"
#include "LOICollectionA/include/server/Plugins/web/WebController.h"
#include "LOICollectionA/include/server/Plugins/web/WebDispatch.h"
#include "LOICollectionA/include/server/Plugins/web/WebDto.h"
#include "LOICollectionA/include/server/Plugins/web/WebHub.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"
#include "LOICollectionA/include/server/Plugins/web/WebStatus.h"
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

        bool hasRequestBody(const std::shared_ptr<oatpp::web::protocol::http::incoming::Request>& request) {
            return headerOf(request, "Content-Length").find_first_not_of("0 \t") != std::string::npos;
        }

        template <typename T>
        std::optional<oatpp::Object<T>> parseJson(const std::shared_ptr<oatpp::data::mapping::ObjectMapper>& mapper, const oatpp::String& body) {
            if (!mapper)
                return std::nullopt;
            try {
                auto dto = mapper->readFromString<oatpp::Object<T>>(body ? body : oatpp::String("{}"));
                if (!dto)
                    return std::nullopt;
                return dto;
            } catch (...) {
                return std::nullopt;
            }
        }

        WebDispatchOutcome dispatchError(int status, std::string code, std::string message) {
            WebDispatchOutcome outcome;
            outcome.ok = false;
            outcome.status = status;
            outcome.code = std::move(code);
            outcome.message = std::move(message);
            return outcome;
        }

        WebDispatchOutcome dispatchBody(std::string body) {
            WebDispatchOutcome outcome;
            outcome.ok = true;
            outcome.status = 200;
            outcome.body = std::move(body);
            return outcome;
        }

        WebDispatchOutcome dispatchOk() {
            WebDispatchOutcome outcome;
            outcome.ok = true;
            outcome.status = 200;
            return outcome;
        }

        template <typename T>
        WebDispatchOutcome dispatchPayload(T payload) {
            WebDispatchOutcome outcome;
            outcome.ok = true;
            outcome.status = 200;
            outcome.payload = std::move(payload);
            return outcome;
        }

        void discardIdempotency(observer<WebStore> store, const std::string& key) {
            if (store)
                store->failIdempotency(key).or_else([](ll::Error) -> ll::Expected<void> { return {}; });
        }

        void saveIdempotencyResponse(observer<WebStore> store, const std::string& key, const std::string& response) {
            if (store)
                store->completeIdempotency(key, response).or_else([](ll::Error) -> ll::Expected<void> { return {}; });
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
            WebServerStatus server;
        };

        long long localNodeId(const WebRuntime& runtime) {
            return runtime.plugin
                ? runtime.plugin->getNodeId()
                : static_cast<long long>(runtime.config.ServerConfig.DatabaseSync.NodeId);
        }

        long long resolvePlayerNode(const WebRuntime& runtime, const std::string& uuid) {
            long long local = localNodeId(runtime);
            if (auto level = ll::service::getLevel(); level && level->getPlayer(mce::UUID::fromString(uuid)))
                return local;

            if (runtime.store) {
                auto found = runtime.store->findOnlineNode(uuid, SystemUtils::getEpochSeconds() - 30);
                if (found.has_value() && found.value() > 0)
                    return found.value();
            }
            return 0;
        }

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

        struct InventoryItemPayload {
            int slot = 0;
            std::string name;
            std::string type;
            int count = 0;
        };

        struct InventoryPayload {
            std::vector<InventoryItemPayload> items;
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
                if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::StoreNotFound)
                    || ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::StoreItemNotFound)
                    || ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::StoreReviewNotFound)
                    || ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::WantedNotFound)
                    || ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::AuctionNotFound))
                    return { 404, "not_found", "Market entry not found" };
                if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::StoreAlreadyExists))
                    return { 409, "already_exists", "Store already exists" };
                if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::StoreCostInsufficient))
                    return { 409, "insufficient_balance", "Insufficient balance" };
                if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::WantedExpired))
                    return { 409, "wanted_expired", "Wanted order has expired" };
                if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::WantedFilled))
                    return { 409, "wanted_filled", "Wanted order is already filled" };
                if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::WantedFrozenFundFailed))
                    return { 409, "wanted_frozen_fund_failed", "Failed to freeze funds" };
                if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::AuctionBidTooLow))
                    return { 409, "bid_too_low", "Bid is too low" };
                if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::AuctionOutbidRefundFailed))
                    return { 500, "internal_error", "Internal error" };
                if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::CompensationRequired))
                    return { 500, "internal_error", "Internal error" };
                if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::TaxRateInvalid))
                    return { 400, "invalid_argument", "Invalid argument" };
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
            return dispatchError(info.status, info.code, info.message);
        }

        WebDispatchOutcome marketActionResult(const ll::Expected<bool>& result, observer<WebPlugin> plugin) {
            if (!result.has_value())
                return marketErrorOutcome(result.error(), plugin);
            if (!result.value())
                return dispatchError(409, "operation_failed", "Operation not allowed");
            return dispatchOk();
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
            return dispatchError(info.status, info.code, info.message);
        }

        WebDispatchOutcome chatErrorOutcome(const ll::Error& error, observer<WebPlugin> plugin) {
            auto info = chatErrorInfo(error);
            if (info.status == 500 && plugin && plugin->getLogger())
                error.log(*plugin->getLogger());
            return dispatchError(info.status, info.code, info.message);
        }

        oatpp::Object<WebLedgerEntry> ledgerEntryDto(const WalletLedgerEntry& entry) {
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
            return item;
        }

        std::string rowField(const std::unordered_map<std::string, std::string>& row, const char* key, const char* fallback = "") {
            auto it = row.find(key);
            return it == row.end() ? std::string(fallback) : it->second;
        }

        long long rowLong(const std::unordered_map<std::string, std::string>& row, const char* key, long long fallback = 0) {
            return SystemUtils::toLongLong(rowField(row, key), fallback);
        }

        oatpp::Object<WebMarketItem> listingDto(const ListingSummary& entry) {
            auto item = WebMarketItem::createShared();
            item->id = entry.id.c_str();
            item->name = entry.name.c_str();
            item->icon = entry.icon.c_str();
            item->introduce = entry.introduce.c_str();
            item->seller = entry.sellerName.c_str();
            item->sellerUuid = entry.sellerUuid.c_str();
            item->quantity = entry.quantity;
            item->price = entry.price;
            item->unitPrice = entry.quantity > 0
                ? static_cast<double>(entry.price) / static_cast<double>(entry.quantity)
                : static_cast<double>(entry.price);
            item->time = entry.timeNs / 1000000000LL;
            return item;
        }

        oatpp::Object<WebStoreInfo> storeDto(const std::string& id, const std::unordered_map<std::string, std::string>& row) {
            auto store = WebStoreInfo::createShared();
            store->id = id.c_str();
            store->name = rowField(row, "name").c_str();
            store->icon = rowField(row, "icon").c_str();
            store->owner = rowField(row, "owner_name").c_str();
            store->introduce = rowField(row, "introduce").c_str();
            return store;
        }

        oatpp::Object<WebStoreItem> storeItemDto(const std::string& id, const std::unordered_map<std::string, std::string>& row) {
            auto item = WebStoreItem::createShared();
            item->id = id.c_str();
            item->storeId = rowField(row, "store_id").c_str();
            item->name = rowField(row, "name").c_str();
            item->icon = rowField(row, "icon").c_str();
            item->introduce = rowField(row, "introduce").c_str();
            item->price = rowLong(row, "score");
            return item;
        }

        oatpp::Object<WebStoreReview> reviewDto(const std::string& id, const std::unordered_map<std::string, std::string>& row) {
            auto review = WebStoreReview::createShared();
            review->id = id.c_str();
            review->storeId = rowField(row, "store_id").c_str();
            review->buyerUuid = rowField(row, "buyer_uuid").c_str();
            review->buyerName = rowField(row, "buyer_name").c_str();
            review->rating = static_cast<int>(rowLong(row, "rating"));
            review->content = rowField(row, "content").c_str();
            review->time = rowLong(row, "time") / 1000000000LL;
            return review;
        }

        oatpp::Object<WebWantedOrder> wantedDto(const std::string& id, const std::unordered_map<std::string, std::string>& row) {
            auto order = WebWantedOrder::createShared();
            order->id = id.c_str();
            order->buyerUuid = rowField(row, "wanted_uuid").c_str();
            order->buyerName = rowField(row, "wanted_name").c_str();
            order->itemName = rowField(row, "item_name").c_str();
            order->itemType = rowField(row, "item_type").c_str();
            order->unitPrice = rowLong(row, "unit_price");
            order->amountTotal = static_cast<int>(rowLong(row, "amount_total"));
            order->amountFilled = static_cast<int>(rowLong(row, "amount_filled"));
            order->expireAt = rowLong(row, "expire_at");
            return order;
        }

        oatpp::Object<WebAuctionOrder> auctionDto(const std::string& id, const std::unordered_map<std::string, std::string>& row) {
            auto order = WebAuctionOrder::createShared();
            order->id = id.c_str();
            order->sellerUuid = rowField(row, "seller_uuid").c_str();
            order->sellerName = rowField(row, "seller_name").c_str();
            order->itemName = rowField(row, "item_name").c_str();
            order->itemType = rowField(row, "item_type").c_str();
            order->startPrice = rowLong(row, "start_price");
            order->currentPrice = rowLong(row, "current_price");
            order->bidderUuid = rowField(row, "bidder_uuid").c_str();
            order->bidderName = rowField(row, "bidder_name").c_str();
            order->bidCount = static_cast<int>(rowLong(row, "bid_count"));
            order->endAt = rowLong(row, "end_at");
            order->settled = rowField(row, "settled") == "1" || rowField(row, "settled") == "true";
            return order;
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
            const Config::C_Web& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            std::string ip = WebServer::clientIp(request, options);
            if (this->mRuntime.limiter) {
                int capacity = std::clamp(options.BindCodeMaxAttempts, 1, 100);
                if (!this->mRuntime.limiter->allow("bind", ip, static_cast<double>(capacity), static_cast<double>(capacity) / 60.0))
                    return this->fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");
            }

            auto parsed = WebControllerDetail::parseJson<WebBindRequest>(this->mMapper, body);
            if (!parsed.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            auto dto = parsed.value();
            if (!dto->code || options.BindCodeTtlSeconds <= 0)
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Missing bind code");

            if (!this->mRuntime.auth)
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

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
            bool noticeValid = NoticePlugin::getShared()->isValid();

            auto player = WebPlayer::createShared();
            player->uuid = session.uuid.c_str();
            player->name = session.name.c_str();

            auto modules = WebModules::createShared();
            modules->wallet = walletValid;
            modules->transfer = walletValid && config.Web.AllowTransfer;
            modules->bank = walletValid && config.Web.AllowBank;
            modules->market = marketValid && config.Web.AllowMarket;
            modules->chat = chatValid && config.Web.AllowChat;
            modules->notice = noticeValid;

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

        std::shared_ptr<OutgoingResponse> handleIdempotencyResult(const ll::Expected<WebIdempotencyResult>& begun) const {
            if (!begun.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

            if (begun->state == WebIdempotencyState::Completed)
                return this->rawJson(200, begun->response);

            if (begun->state == WebIdempotencyState::Pending) {
                auto response = this->fail(oatpp::web::protocol::http::Status::CODE_409, "idempotency_conflict", "Request is still processing");
                return this->withHeader(response, "Retry-After", "1");
            }

            return nullptr;
        }

        using MarketPlayerTask = std::function<WebDispatchOutcome(Player&, const WebRuntime&)>;

        std::shared_ptr<OutgoingResponse> startMarketPlayerAction(
            const std::shared_ptr<IncomingRequest>& request,
            std::shared_ptr<WebDispatchSlot>& slot,
            const std::string& action,
            const std::string& idempotencyAction,
            MarketPlayerTask task
        ) {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto market = MarketPlugin::getShared();
            if (!market->isValid() || !options.AllowMarket)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

            const auto& session = auth.value().session;
            if (this->mRuntime.limiter && !this->mRuntime.limiter->allow(action, session.tokenHash, 10.0, 10.0 / 60.0))
                return this->fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");

            std::string clientKey = WebControllerDetail::headerOf(request, "Idempotency-Key");
            if (!WebAuth::isValidIdempotencyKey(clientKey))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid Idempotency-Key");

            if (!this->mRuntime.store || !this->mRuntime.dispatch)
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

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
                    WebControllerDetail::discardIdempotency(runtime.store.get(), key);
                    return WebControllerDetail::dispatchError(500, "internal_error", "Internal error");
                }

                auto player = level->getPlayer(mce::UUID::fromString(uuid));
                if (!player) {
                    WebControllerDetail::discardIdempotency(runtime.store.get(), key);
                    return WebControllerDetail::dispatchError(409, "player_offline", "Player must be online on this node");
                }

                WebDispatchOutcome outcome = task(*player, runtime);
                if (!outcome.ok) {
                    WebControllerDetail::discardIdempotency(runtime.store.get(), key);
                    return outcome;
                }

                auto empty = WebEmptyResponse::createShared();
                empty->ok = true;
                empty->data = WebEmptyData::createShared();
                std::string responseBody = WebControllerDetail::toStd(mapper->writeToString(empty));
                WebControllerDetail::saveIdempotencyResponse(runtime.store.get(), key, responseBody);
                return WebControllerDetail::dispatchBody(std::move(responseBody));
            });
            return nullptr;
        }

        std::shared_ptr<OutgoingResponse> finishMarketAction(const std::shared_ptr<WebDispatchSlot>& slot) const {
            auto outcome = WebDispatch::take(slot);
            return this->failDispatch(outcome);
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

                payload.server = collectWebServerStatus(
                    WebControllerDetail::localNodeId(runtime),
                    payload.online,
                    runtime.plugin ? runtime.plugin->getUptimeSeconds() : 0,
                    runtime.config.ServerConfig.DatabaseSync.Enabled
                );
                payload.server.playerNodeId = WebControllerDetail::resolvePlayerNode(runtime, uuid);
                if (runtime.config.ServerConfig.DatabaseSync.Enabled && runtime.store) {
                    auto nodes = runtime.store->countOnlineNodes(SystemUtils::getEpochSeconds() - 30);
                    if (nodes.has_value())
                        payload.server.clusterOnlineNodes = std::max(1, nodes.value());
                }
                return WebControllerDetail::dispatchPayload(std::move(payload));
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
            for (const auto& entry : payload.recent)
                recent->push_back(WebControllerDetail::ledgerEntryDto(entry));

            auto server = WebServerStatusData::createShared();
            server->nodeId = payload.server.nodeId;
            server->playerNodeId = payload.server.playerNodeId;
            server->cpuPercent = payload.server.cpuPercent;
            server->memoryPercent = payload.server.memoryPercent;
            server->memoryUsedMb = payload.server.memoryUsedMb;
            server->memoryTotalMb = payload.server.memoryTotalMb;
            server->uptimeSeconds = payload.server.uptimeSeconds;
            server->onlinePlayers = payload.server.onlinePlayers;
            server->clusterOnlineNodes = payload.server.clusterOnlineNodes;
            server->syncEnabled = payload.server.syncEnabled;

            auto data = WebOverviewData::createShared();
            data->balance = payload.balance;
            data->bank = bank;
            data->rank = payload.rank;
            data->rankTotal = payload.rankTotal;
            data->online = payload.online;
            data->recentLedger = recent;
            data->server = server;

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
            for (const auto& entry : page.value().entries)
                entries->push_back(WebControllerDetail::ledgerEntryDto(entry));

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

            auto parsed = WebControllerDetail::parseJson<WebTransferRequest>(this->mMapper, body);
            if (!parsed.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            auto dto = parsed.value();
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

            if (!this->mRuntime.store || !this->mRuntime.dispatch)
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

            long long now = SystemUtils::getEpochSeconds();
            std::string key = session.uuid + ":transfer:" + clientKey;

            auto begun = this->mRuntime.store->beginIdempotency(key, session.uuid, "transfer", now, now + 600);
            if (auto early = this->handleIdempotencyResult(begun))
                return early;

            auto runtime = this->mRuntime;
            auto mapper = this->mMapper;
            std::string uuid = session.uuid;
            std::string name = session.name;
            slot = runtime.dispatch->submit([runtime, mapper, uuid, name, target, amount, confirmed, note, key]() -> WebDispatchOutcome {
                auto wallet = WalletPlugin::getShared();
                if (!wallet->isValid()) {
                    WebControllerDetail::discardIdempotency(runtime.store.get(), key);
                    return WebControllerDetail::dispatchError(403, "module_disabled", "Wallet module is disabled");
                }

                std::string targetUuid = WebControllerDetail::resolvePlayerUuid(target);
                if (targetUuid.empty()) {
                    WebControllerDetail::discardIdempotency(runtime.store.get(), key);
                    return WebControllerDetail::dispatchError(404, "not_found", "Target player not found");
                }

                auto transferred = wallet->transferFrom(uuid, name, targetUuid, amount, confirmed);
                if (!transferred.has_value()) {
                    WebControllerDetail::discardIdempotency(runtime.store.get(), key);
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

                auto response = WebTransferResponse::createShared();
                response->ok = true;
                response->data = data;
                std::string responseBody = WebControllerDetail::toStd(mapper->writeToString(response));

                WebControllerDetail::saveIdempotencyResponse(runtime.store.get(), key, responseBody);

                if (runtime.plugin && runtime.plugin->getLogger()) {
                    runtime.plugin->getLogger()->info("Web transfer: from={} to={} amount={} fee={} confirmed={} note={}",
                        name, result.targetName, result.amount, result.fee, confirmed, note);
                }

                return WebControllerDetail::dispatchBody(std::move(responseBody));
            });
            return nullptr;
        }

        std::shared_ptr<OutgoingResponse> finishTransfer(const std::shared_ptr<WebDispatchSlot>& slot) const {
            auto outcome = WebDispatch::take(slot);
            return this->failDispatch(outcome);
        }

        std::shared_ptr<OutgoingResponse> startBankAction(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body, std::shared_ptr<WebDispatchSlot>& slot, bool deposit) {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto wallet = WalletPlugin::getShared();
            if (!wallet->isValid() || !options.AllowBank)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Bank is disabled");

            const auto& session = auth.value().session;
            if (this->mRuntime.limiter && !this->mRuntime.limiter->allow("bank", session.tokenHash, 10.0, 10.0 / 60.0))
                return this->fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");

            long long amount = 0;
            if (deposit) {
                auto parsed = WebControllerDetail::parseJson<WebBankDepositRequest>(this->mMapper, body);
                if (!parsed.has_value())
                    return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

                amount = parsed.value()->amount ? static_cast<long long>(*parsed.value()->amount) : 0;
                if (!WebAuth::isValidAmount(amount))
                    return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid amount");
            }

            if (!this->mRuntime.dispatch)
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

            auto runtime = this->mRuntime;
            std::string uuid = session.uuid;
            slot = runtime.dispatch->submit([runtime, uuid, amount, deposit]() -> WebDispatchOutcome {
                auto level = ll::service::getLevel();
                if (!level)
                    return WebControllerDetail::dispatchError(500, "internal_error", "Internal error");

                auto player = level->getPlayer(mce::UUID::fromString(uuid));
                if (!player)
                    return WebControllerDetail::dispatchError(409, "player_offline", "Player must be online for bank operations");

                auto wallet = WalletPlugin::getShared();
                if (deposit) {
                    auto deposited = wallet->bankDeposit(*player, amount);
                    if (!deposited.has_value())
                        return WebControllerDetail::walletErrorOutcome(deposited.error(), runtime.plugin);
                } else {
                    auto withdrawn = wallet->bankWithdraw(*player);
                    if (!withdrawn.has_value())
                        return WebControllerDetail::walletErrorOutcome(withdrawn.error(), runtime.plugin);
                }

                auto balance = wallet->getBalance(uuid);
                if (!balance.has_value())
                    return WebControllerDetail::walletErrorOutcome(balance.error(), runtime.plugin);

                return WebControllerDetail::dispatchPayload(WebControllerDetail::BankPayload{ balance.value() });
            });
            return nullptr;
        }

        std::shared_ptr<OutgoingResponse> startBankDeposit(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body, std::shared_ptr<WebDispatchSlot>& slot) {
            return this->startBankAction(request, body, slot, true);
        }

        std::shared_ptr<OutgoingResponse> startBankWithdraw(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            return this->startBankAction(request, nullptr, slot, false);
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

            auto parsed = WebControllerDetail::parseJson<WebChatRequest>(this->mMapper, body);
            if (!parsed.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            int maxLength = std::clamp(options.ChatMaxLength, 1, 1024);
            std::string content = WebAuth::sanitizeText(WebControllerDetail::toStd(parsed.value()->content), maxLength);
            if (content.empty())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Message content is empty");

            const auto& session = auth.value().session;
            std::string ip = WebServer::clientIp(request, options);
            if (this->mRuntime.limiter) {
                if (!this->mRuntime.limiter->allow("chat_fast", session.tokenHash, 5.0, 1.0)
                    || !this->mRuntime.limiter->allow("chat_ip", ip, 30.0, 0.5))
                    return this->fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");
            }

            if (!this->mRuntime.dispatch)
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

            auto runtime = this->mRuntime;
            std::string uuid = session.uuid;
            std::string name = session.name;
            slot = runtime.dispatch->submit([runtime, uuid, name, content]() -> WebDispatchOutcome {
                auto chat = ChatPlugin::getShared();
                auto result = chat->broadcastHeadless(uuid, name, content, "web");
                if (!result.has_value())
                    return WebControllerDetail::chatErrorOutcome(result.error(), runtime.plugin);

                WebControllerDetail::ChatPayload payload;
                payload.id = std::to_string(result->time) + "_" + uuid;
                payload.uuid = uuid;
                payload.name = name;
                payload.content = result->content;
                payload.formatted = result->formatted;
                payload.time = result->time;
                return WebControllerDetail::dispatchPayload(std::move(payload));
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

        std::shared_ptr<OutgoingResponse> handleNotices(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            auto notice = NoticePlugin::getShared();
            if (!notice->isValid() || !notice->getDatabase())
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Notice module is disabled");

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
            return this->ok(dto);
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

            if (!this->mRuntime.store || !this->mRuntime.dispatch)
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

            long long now = SystemUtils::getEpochSeconds();
            std::string key = session.uuid + ":market_buy:" + clientKey;

            auto begun = this->mRuntime.store->beginIdempotency(key, session.uuid, "market_buy", now, now + 600);
            if (auto early = this->handleIdempotencyResult(begun))
                return early;

            auto runtime = this->mRuntime;
            auto mapper = this->mMapper;
            std::string uuid = session.uuid;
            std::string name = session.name;
            slot = runtime.dispatch->submit([runtime, mapper, uuid, name, id, key, now]() -> WebDispatchOutcome {
                auto market = MarketPlugin::getShared();
                auto wallet = WalletPlugin::getShared();
                if (!market->isValid() || !wallet->isValid()) {
                    WebControllerDetail::discardIdempotency(runtime.store.get(), key);
                    return WebControllerDetail::dispatchError(403, "module_disabled", "Market module is disabled");
                }

                auto purchased = market->buyListingHeadless(uuid, name, id);
                if (!purchased.has_value()) {
                    WebControllerDetail::discardIdempotency(runtime.store.get(), key);
                    return WebControllerDetail::marketErrorOutcome(purchased.error(), runtime.plugin);
                }

                const auto& purchase = purchased.value();
                long long targetNode = WebControllerDetail::resolvePlayerNode(runtime, uuid);
                if (targetNode <= 0)
                    targetNode = WebControllerDetail::localNodeId(runtime);

                std::string deliveryId = WebControllerDetail::randomDeliveryId();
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
                        WebControllerDetail::discardIdempotency(runtime.store.get(), key);
                        return WebControllerDetail::dispatchError(500, "internal_error", "Internal error");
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
                std::string responseBody = WebControllerDetail::toStd(mapper->writeToString(response));

                WebControllerDetail::saveIdempotencyResponse(runtime.store.get(), key, responseBody);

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

                return WebControllerDetail::dispatchBody(std::move(responseBody));
            });
            return nullptr;
        }

        std::shared_ptr<OutgoingResponse> finishMarketBuy(const std::shared_ptr<WebDispatchSlot>& slot) const {
            auto outcome = WebDispatch::take(slot);
            return this->failDispatch(outcome);
        }

        std::shared_ptr<OutgoingResponse> handleMyMarketItems(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto market = MarketPlugin::getShared();
            if (!market->isValid() || !options.AllowMarket)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

            auto listings = market->getListingsBySeller(auth.value().session.uuid);
            if (!listings.has_value()) {
                auto info = WebControllerDetail::marketErrorInfo(listings.error());
                if (info.status == 500 && this->mRuntime.plugin && this->mRuntime.plugin->getLogger())
                    listings.error().log(*this->mRuntime.plugin->getLogger());
                return this->fail(oatpp::web::protocol::http::Status(info.status, "Error"), info.code, info.message);
            }

            auto items = oatpp::List<oatpp::Object<WebMarketItem>>::createShared();
            for (const auto& entry : listings.value())
                items->push_back(WebControllerDetail::listingDto(entry));

            auto data = WebMarketItemsData::createShared();
            data->items = items;
            data->nextCursor = "";
            data->hasMore = false;

            auto dto = WebMarketItemsResponse::createShared();
            dto->ok = true;
            dto->data = data;
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> startSellItem(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body, std::shared_ptr<WebDispatchSlot>& slot) {
            auto parsed = WebControllerDetail::parseJson<WebSellItemRequest>(this->mMapper, body);
            if (!parsed.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            auto dto = parsed.value();
            int slotIndex = dto->slot ? static_cast<int>(*dto->slot) : -1;
            long long price = dto->price ? static_cast<long long>(*dto->price) : 0;
            if (slotIndex < 0 || !WebAuth::isValidAmount(price))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid listing arguments");

            std::string name = WebAuth::sanitizeText(WebControllerDetail::toStd(dto->name), 64);
            std::string icon = WebAuth::sanitizeText(WebControllerDetail::toStd(dto->icon), 64);
            std::string introduce = WebAuth::sanitizeText(WebControllerDetail::toStd(dto->introduce), 256);
            if (name.empty())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Item name is empty");

            return this->startMarketPlayerAction(request, slot, "market_sell", "market_sell",
                [slotIndex, name, icon, introduce, price](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                    auto market = MarketPlugin::getShared();
                    return WebControllerDetail::marketActionResult(
                        market->sellItem(player, slotIndex, name, icon.empty() ? "minecraft:chest" : icon, introduce, static_cast<int>(price)),
                        runtime.plugin
                    );
                });
        }

        std::shared_ptr<OutgoingResponse> startOffshelfItem(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            std::string id = WebControllerDetail::toStd(request->getPathVariable("id"));
            if (!WebAuth::isValidListingId(id))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid listing id");

            return this->startMarketPlayerAction(request, slot, "market_offshelf", "market_offshelf",
                [id](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                    auto market = MarketPlugin::getShared();
                    return WebControllerDetail::marketActionResult(market->offshelfItem(player, id, true), runtime.plugin);
                });
        }

        std::shared_ptr<OutgoingResponse> startMarketInventory(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto market = MarketPlugin::getShared();
            if (!market->isValid() || !options.AllowMarket)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");
            if (!this->mRuntime.dispatch)
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

            auto runtime = this->mRuntime;
            std::string uuid = auth.value().session.uuid;
            slot = runtime.dispatch->submit([runtime, uuid]() -> WebDispatchOutcome {
                auto level = ll::service::getLevel();
                if (!level)
                    return WebControllerDetail::dispatchError(500, "internal_error", "Internal error");

                auto player = level->getPlayer(mce::UUID::fromString(uuid));
                if (!player)
                    return WebControllerDetail::dispatchError(409, "player_offline", "Player must be online on this node");

                auto market = MarketPlugin::getShared();
                auto prohibited = market->getProhibitedItems();
                WebControllerDetail::InventoryPayload payload;
                if (player->mInventory && player->mInventory->mInventory) {
                    auto& inventory = *player->mInventory->mInventory;
                    for (int slotIndex = 0; slotIndex < inventory.getContainerSize(); ++slotIndex) {
                        auto stack = inventory.getItem(slotIndex);
                        if (!stack || stack.isNull())
                            continue;
                        std::string type = stack.getTypeName();
                        if (std::find(prohibited.begin(), prohibited.end(), type) != prohibited.end())
                            continue;
                        payload.items.push_back(WebControllerDetail::InventoryItemPayload{
                            slotIndex,
                            stack.getName(),
                            type,
                            static_cast<int>(stack.mCount)
                        });
                    }
                }
                return WebControllerDetail::dispatchPayload(std::move(payload));
            });
            return nullptr;
        }

        std::shared_ptr<OutgoingResponse> finishMarketInventory(const std::shared_ptr<WebDispatchSlot>& slot) const {
            auto outcome = WebDispatch::take(slot);
            if (!outcome.ok)
                return this->failDispatch(outcome);

            auto payload = std::any_cast<WebControllerDetail::InventoryPayload>(outcome.payload);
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
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> handleAllStores(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto market = MarketPlugin::getShared();
            if (!market->isValid() || !options.AllowMarket)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

            auto stores = market->getAllStores();
            if (!stores.has_value()) {
                auto info = WebControllerDetail::marketErrorInfo(stores.error());
                return this->fail(oatpp::web::protocol::http::Status(info.status, "Error"), info.code, info.message);
            }

            auto list = oatpp::List<oatpp::Object<WebStoreInfo>>::createShared();
            for (const auto& [id, row] : stores.value())
                list->push_back(WebControllerDetail::storeDto(id, row));

            auto data = WebStoresData::createShared();
            data->stores = list;

            auto dto = WebStoresResponse::createShared();
            dto->ok = true;
            dto->data = data;
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> handleStoreDetail(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto market = MarketPlugin::getShared();
            if (!market->isValid() || !options.AllowMarket)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

            std::string id = WebControllerDetail::toStd(request->getPathVariable("id"));
            if (!WebAuth::isValidListingId(id))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid store id");

            auto store = market->getStore(id);
            if (!store.has_value() || store.value().empty())
                return this->fail(oatpp::web::protocol::http::Status::CODE_404, "not_found", "Store not found");

            auto itemIds = market->getStoreItems(id);
            if (!itemIds.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

            auto items = oatpp::List<oatpp::Object<WebStoreItem>>::createShared();
            for (const auto& itemId : itemIds.value()) {
                auto row = market->getStoreItemData(itemId);
                if (!row.has_value() || row.value().empty())
                    continue;
                items->push_back(WebControllerDetail::storeItemDto(itemId, row.value()));
            }

            auto data = WebStoreDetailData::createShared();
            data->store = WebControllerDetail::storeDto(id, store.value());
            data->items = items;

            auto dto = WebStoreDetailResponse::createShared();
            dto->ok = true;
            dto->data = data;
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> startCreateStore(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body, std::shared_ptr<WebDispatchSlot>& slot) {
            auto parsed = WebControllerDetail::parseJson<WebStoreCreateRequest>(this->mMapper, body);
            if (!parsed.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            std::string name = WebAuth::sanitizeText(WebControllerDetail::toStd(parsed.value()->name), 64);
            std::string icon = WebAuth::sanitizeText(WebControllerDetail::toStd(parsed.value()->icon), 64);
            std::string introduce = WebAuth::sanitizeText(WebControllerDetail::toStd(parsed.value()->introduce), 256);
            if (name.empty())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Store name is empty");

            return this->startMarketPlayerAction(request, slot, "market_store_create", "market_store_create",
                [name, icon, introduce](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                    auto market = MarketPlugin::getShared();
                    return WebControllerDetail::marketActionResult(
                        market->createStore(player, name, icon.empty() ? "minecraft:chest" : icon, introduce),
                        runtime.plugin
                    );
                });
        }

        std::shared_ptr<OutgoingResponse> startDissolveStore(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            return this->startMarketPlayerAction(request, slot, "market_store_dissolve", "market_store_dissolve",
                [](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                    auto market = MarketPlugin::getShared();
                    return WebControllerDetail::marketActionResult(market->dissolveStore(player), runtime.plugin);
                });
        }

        std::shared_ptr<OutgoingResponse> startUploadStoreItem(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body, std::shared_ptr<WebDispatchSlot>& slot) {
            auto parsed = WebControllerDetail::parseJson<WebStoreUploadRequest>(this->mMapper, body);
            if (!parsed.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            auto dto = parsed.value();
            int slotIndex = dto->slot ? static_cast<int>(*dto->slot) : -1;
            long long price = dto->price ? static_cast<long long>(*dto->price) : 0;
            if (slotIndex < 0 || !WebAuth::isValidAmount(price))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid store item arguments");

            std::string name = WebAuth::sanitizeText(WebControllerDetail::toStd(dto->name), 64);
            std::string icon = WebAuth::sanitizeText(WebControllerDetail::toStd(dto->icon), 64);
            std::string introduce = WebAuth::sanitizeText(WebControllerDetail::toStd(dto->introduce), 256);
            if (name.empty())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Item name is empty");

            return this->startMarketPlayerAction(request, slot, "market_store_upload", "market_store_upload",
                [slotIndex, name, icon, introduce, price](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                    auto market = MarketPlugin::getShared();
                    return WebControllerDetail::marketActionResult(
                        market->uploadStoreItem(player, slotIndex, name, icon.empty() ? "minecraft:chest" : icon, introduce, static_cast<int>(price)),
                        runtime.plugin
                    );
                });
        }

        std::shared_ptr<OutgoingResponse> startOffshelfStoreItem(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            std::string id = WebControllerDetail::toStd(request->getPathVariable("id"));
            if (!WebAuth::isValidListingId(id))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid store item id");

            return this->startMarketPlayerAction(request, slot, "market_store_offshelf", "market_store_offshelf",
                [id](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                    auto market = MarketPlugin::getShared();
                    return WebControllerDetail::marketActionResult(market->offshelfStoreItem(player, id, true), runtime.plugin);
                });
        }

        std::shared_ptr<OutgoingResponse> startBuyStoreItem(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body, std::shared_ptr<WebDispatchSlot>& slot) {
            std::string id = WebControllerDetail::toStd(request->getPathVariable("id"));
            if (!WebAuth::isValidListingId(id))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid store item id");

            auto parsed = WebControllerDetail::parseJson<WebStoreBuyRequest>(this->mMapper, body);
            if (!parsed.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            int count = parsed.value()->count ? static_cast<int>(*parsed.value()->count) : 1;
            if (count < 1 || count > 9999)
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid count");

            return this->startMarketPlayerAction(request, slot, "market_store_buy", "market_store_buy",
                [id, count](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                    auto market = MarketPlugin::getShared();
                    return WebControllerDetail::marketActionResult(market->buyStoreItem(player, id, count), runtime.plugin);
                });
        }

        std::shared_ptr<OutgoingResponse> handleStoreReviews(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto market = MarketPlugin::getShared();
            if (!market->isValid() || !options.AllowMarket)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

            std::string id = WebControllerDetail::toStd(request->getPathVariable("id"));
            if (!WebAuth::isValidListingId(id))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid store id");

            auto ids = market->getReviews(id, MarketStoreReviewStatus::approved);
            if (!ids.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

            auto list = oatpp::List<oatpp::Object<WebStoreReview>>::createShared();
            for (const auto& reviewId : ids.value()) {
                auto row = market->getReviewData(reviewId);
                if (!row.has_value() || row.value().empty())
                    continue;
                list->push_back(WebControllerDetail::reviewDto(reviewId, row.value()));
            }

            auto data = WebStoreReviewsData::createShared();
            data->reviews = list;

            auto dto = WebStoreReviewsResponse::createShared();
            dto->ok = true;
            dto->data = data;
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> startAddStoreReview(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body, std::shared_ptr<WebDispatchSlot>& slot) {
            std::string storeId = WebControllerDetail::toStd(request->getPathVariable("id"));
            if (!WebAuth::isValidListingId(storeId))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid store id");

            auto parsed = WebControllerDetail::parseJson<WebStoreReviewRequest>(this->mMapper, body);
            if (!parsed.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            int rating = parsed.value()->rating ? static_cast<int>(*parsed.value()->rating) : 0;
            std::string content = WebAuth::sanitizeText(WebControllerDetail::toStd(parsed.value()->content), 256);
            if (rating < 1 || rating > 5 || content.empty())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid review arguments");

            return this->startMarketPlayerAction(request, slot, "market_store_review", "market_store_review",
                [storeId, rating, content](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                    auto market = MarketPlugin::getShared();
                    return WebControllerDetail::marketActionResult(market->addReview(player, storeId, rating, content), runtime.plugin);
                });
        }

        std::shared_ptr<OutgoingResponse> handleWanted(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto market = MarketPlugin::getShared();
            if (!market->isValid() || !options.AllowMarket)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

            auto ids = market->getWantedList();
            if (!ids.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

            auto list = oatpp::List<oatpp::Object<WebWantedOrder>>::createShared();
            for (const auto& id : ids.value()) {
                auto row = market->getWantedData(id);
                if (!row.has_value() || row.value().empty())
                    continue;
                list->push_back(WebControllerDetail::wantedDto(id, row.value()));
            }

            auto data = WebWantedData::createShared();
            data->orders = list;

            auto dto = WebWantedResponse::createShared();
            dto->ok = true;
            dto->data = data;
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> startCreateWanted(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body, std::shared_ptr<WebDispatchSlot>& slot) {
            auto parsed = WebControllerDetail::parseJson<WebWantedCreateRequest>(this->mMapper, body);
            if (!parsed.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            auto dto = parsed.value();
            int slotIndex = dto->slot ? static_cast<int>(*dto->slot) : -1;
            long long unitPrice = dto->unitPrice ? static_cast<long long>(*dto->unitPrice) : 0;
            int amount = dto->amount ? static_cast<int>(*dto->amount) : 0;
            std::string name = WebAuth::sanitizeText(WebControllerDetail::toStd(dto->name), 64);
            if (slotIndex < 0 || !WebAuth::isValidAmount(unitPrice) || amount < 1 || amount > 9999 || name.empty())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid wanted arguments");

            return this->startMarketPlayerAction(request, slot, "market_wanted_create", "market_wanted_create",
                [slotIndex, name, unitPrice, amount](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                    auto market = MarketPlugin::getShared();
                    return WebControllerDetail::marketActionResult(
                        market->createWanted(player, slotIndex, name, static_cast<int>(unitPrice), amount),
                        runtime.plugin
                    );
                });
        }

        std::shared_ptr<OutgoingResponse> startFillWanted(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body, std::shared_ptr<WebDispatchSlot>& slot) {
            std::string id = WebControllerDetail::toStd(request->getPathVariable("id"));
            if (!WebAuth::isValidListingId(id))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid wanted id");

            auto parsed = WebControllerDetail::parseJson<WebWantedFillRequest>(this->mMapper, body);
            if (!parsed.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            int amount = parsed.value()->amount ? static_cast<int>(*parsed.value()->amount) : 0;
            if (amount < 1 || amount > 9999)
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid amount");

            return this->startMarketPlayerAction(request, slot, "market_wanted_fill", "market_wanted_fill",
                [id, amount](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                    auto market = MarketPlugin::getShared();
                    return WebControllerDetail::marketActionResult(market->fillWanted(player, id, amount), runtime.plugin);
                });
        }

        std::shared_ptr<OutgoingResponse> startCancelWanted(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            std::string id = WebControllerDetail::toStd(request->getPathVariable("id"));
            if (!WebAuth::isValidListingId(id))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid wanted id");

            return this->startMarketPlayerAction(request, slot, "market_wanted_cancel", "market_wanted_cancel",
                [id](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                    auto market = MarketPlugin::getShared();
                    return WebControllerDetail::marketActionResult(market->cancelWanted(player, id), runtime.plugin);
                });
        }

        std::shared_ptr<OutgoingResponse> handleAuctions(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto market = MarketPlugin::getShared();
            if (!market->isValid() || !options.AllowMarket)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

            auto ids = market->getAuctionList();
            if (!ids.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

            auto list = oatpp::List<oatpp::Object<WebAuctionOrder>>::createShared();
            for (const auto& id : ids.value()) {
                auto row = market->getAuctionData(id);
                if (!row.has_value() || row.value().empty())
                    continue;
                list->push_back(WebControllerDetail::auctionDto(id, row.value()));
            }

            auto data = WebAuctionData::createShared();
            data->auctions = list;

            auto dto = WebAuctionResponse::createShared();
            dto->ok = true;
            dto->data = data;
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> startCreateAuction(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body, std::shared_ptr<WebDispatchSlot>& slot) {
            auto parsed = WebControllerDetail::parseJson<WebAuctionCreateRequest>(this->mMapper, body);
            if (!parsed.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            auto dto = parsed.value();
            int slotIndex = dto->slot ? static_cast<int>(*dto->slot) : -1;
            long long startPrice = dto->startPrice ? static_cast<long long>(*dto->startPrice) : 0;
            int duration = dto->durationSeconds ? static_cast<int>(*dto->durationSeconds) : 0;
            std::string name = WebAuth::sanitizeText(WebControllerDetail::toStd(dto->name), 64);
            if (slotIndex < 0 || !WebAuth::isValidAmount(startPrice) || duration < 60 || duration > 7 * 24 * 3600 || name.empty())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid auction arguments");

            return this->startMarketPlayerAction(request, slot, "market_auction_create", "market_auction_create",
                [slotIndex, name, startPrice, duration](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                    auto market = MarketPlugin::getShared();
                    return WebControllerDetail::marketActionResult(
                        market->createAuction(player, slotIndex, name, static_cast<int>(startPrice), duration),
                        runtime.plugin
                    );
                });
        }

        std::shared_ptr<OutgoingResponse> startBidAuction(const std::shared_ptr<IncomingRequest>& request, const oatpp::String& body, std::shared_ptr<WebDispatchSlot>& slot) {
            std::string id = WebControllerDetail::toStd(request->getPathVariable("id"));
            if (!WebAuth::isValidListingId(id))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid auction id");

            auto parsed = WebControllerDetail::parseJson<WebAuctionBidRequest>(this->mMapper, body);
            if (!parsed.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

            long long price = parsed.value()->price ? static_cast<long long>(*parsed.value()->price) : 0;
            if (!WebAuth::isValidAmount(price))
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid bid price");

            return this->startMarketPlayerAction(request, slot, "market_auction_bid", "market_auction_bid",
                [id, price](Player& player, const WebRuntime& runtime) -> WebDispatchOutcome {
                    auto market = MarketPlugin::getShared();
                    return WebControllerDetail::marketActionResult(market->bidAuction(player, id, static_cast<int>(price)), runtime.plugin);
                });
        }

        std::shared_ptr<OutgoingResponse> handleQuote(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto market = MarketPlugin::getShared();
            if (!market->isValid() || !options.AllowMarket)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

            std::string item = WebAuth::sanitizeText(WebControllerDetail::queryOf(request, "item"), 64);
            if (item.empty())
                return this->fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Item name is empty");

            auto quote = market->getQuote(item);
            if (!quote.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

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
            return this->ok(dto);
        }

        std::shared_ptr<OutgoingResponse> handleReport(const std::shared_ptr<IncomingRequest>& request) const {
            auto auth = this->authenticate(request);
            if (!auth.has_value())
                return this->failAuth(auth.error());

            const auto& options = this->mRuntime.config.ServerConfig.Plugins.Web;
            auto market = MarketPlugin::getShared();
            if (!market->isValid() || !options.AllowMarket)
                return this->fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Market is disabled");

            int days = std::clamp(SystemUtils::toInt(WebControllerDetail::queryOf(request, "days", "7"), 7), 1, 365);
            auto report = market->getReport(days);
            if (!report.has_value())
                return this->fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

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
            return this->ok(dto);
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
                    return onBody(oatpp::String());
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
                if (!WebControllerDetail::hasRequestBody(request))
                    return onBody(oatpp::String());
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
                if (!WebControllerDetail::hasRequestBody(request))
                    return onBody(oatpp::String());
                return request->readBodyToStringAsync().callbackTo(&BankWithdraw::onBody);
            }

            Action onBody(const oatpp::String&) {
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
                if (!WebControllerDetail::hasRequestBody(request))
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
