#pragma once

#include <any>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>

#include <oatpp/Types.hpp>
#include <oatpp/data/mapping/ObjectMapper.hpp>
#include <oatpp/web/protocol/http/incoming/Request.hpp>
#include <oatpp/web/protocol/http/outgoing/Response.hpp>

#include "LOICollectionA/base/Macro.h"

#include "LOICollectionA/include/server/Plugins/types/market/MarketCommonType.h"
#include "LOICollectionA/include/server/Plugins/types/wallet/WalletCommonType.h"

#include "LOICollectionA/include/server/Plugins/web/WebDto.h"
#include "LOICollectionA/include/server/Plugins/web/WebDispatch.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"
#include "LOICollectionA/include/server/Plugins/web/WebStatus.h"
#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

#include "LOICollectionA/include/server/Plugins/web/detail/WebText.h"

class Player;

namespace LOICollection::server::Plugins {
    class WebPlugin;
}

namespace LOICollection::server::Plugins::WebDetail {
    using IncomingRequest = oatpp::web::protocol::http::incoming::Request;
    using OutgoingResponse = oatpp::web::protocol::http::outgoing::Response;
    using ObjectMapper = oatpp::data::mapping::ObjectMapper;

    LOICOLLECTION_A_NDAPI std::string headerOf(const std::shared_ptr<IncomingRequest>& request, const char* name);

    LOICOLLECTION_A_NDAPI std::string pathOf(const std::shared_ptr<IncomingRequest>& request);

    LOICOLLECTION_A_NDAPI std::string queryOf(const std::shared_ptr<IncomingRequest>& request, const char* name, const char* fallback = "");

    LOICOLLECTION_A_NDAPI bool hasRequestBody(const std::shared_ptr<IncomingRequest>& request);

    template <typename T>
    std::optional<oatpp::Object<T>> parseJson(const std::shared_ptr<ObjectMapper>& mapper, const oatpp::String& body) {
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

    LOICOLLECTION_A_NDAPI WebDispatchOutcome dispatchError(int status, std::string code, std::string message);

    LOICOLLECTION_A_NDAPI WebDispatchOutcome dispatchBody(std::string body);

    LOICOLLECTION_A_NDAPI WebDispatchOutcome dispatchOk();

    template <typename T>
    WebDispatchOutcome dispatchPayload(T payload) {
        return WebDispatchOutcome{ .ok = true, .status = 200, .payload = std::move(payload) };
    }

    LOICOLLECTION_A_API void discardIdempotency(observer<WebStore> store, const std::string& key);

    LOICOLLECTION_A_API void saveIdempotencyResponse(observer<WebStore> store, const std::string& key, const std::string& response);

    LOICOLLECTION_A_NDAPI std::string randomDeliveryId();

    LOICOLLECTION_A_NDAPI long long localNodeId(const WebRuntime& runtime);

    LOICOLLECTION_A_NDAPI long long resolvePlayerNode(const WebRuntime& runtime, const std::string& uuid);

    LOICOLLECTION_A_NDAPI std::string resolvePlayerUuid(const std::string& name);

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

    LOICOLLECTION_A_NDAPI ErrorInfo chatErrorInfo(const ll::Error& error);

    LOICOLLECTION_A_NDAPI ErrorInfo marketErrorInfo(const ll::Error& error);

    LOICOLLECTION_A_NDAPI ErrorInfo walletErrorInfo(const ll::Error& error);

    LOICOLLECTION_A_NDAPI WebDispatchOutcome marketErrorOutcome(const ll::Error& error, observer<WebPlugin> plugin);

    LOICOLLECTION_A_NDAPI WebDispatchOutcome marketActionResult(const ll::Expected<bool>& result, observer<WebPlugin> plugin);

    LOICOLLECTION_A_NDAPI WebDispatchOutcome walletErrorOutcome(const ll::Error& error, observer<WebPlugin> plugin);

    LOICOLLECTION_A_NDAPI WebDispatchOutcome chatErrorOutcome(const ll::Error& error, observer<WebPlugin> plugin);

    LOICOLLECTION_A_NDAPI oatpp::Object<WebLedgerEntry> ledgerEntryDto(const WalletLedgerEntry& entry);

    LOICOLLECTION_A_NDAPI std::string rowField(const std::unordered_map<std::string, std::string>& row, const char* key, const char* fallback = "");

    LOICOLLECTION_A_NDAPI long long rowLong(const std::unordered_map<std::string, std::string>& row, const char* key, long long fallback = 0);

    LOICOLLECTION_A_NDAPI oatpp::Object<WebMarketItem> listingDto(const ListingSummary& entry);

    LOICOLLECTION_A_NDAPI oatpp::Object<WebStoreInfo> storeDto(const std::string& id, const std::unordered_map<std::string, std::string>& row);

    LOICOLLECTION_A_NDAPI oatpp::Object<WebStoreItem> storeItemDto(const std::string& id, const std::unordered_map<std::string, std::string>& row);

    LOICOLLECTION_A_NDAPI oatpp::Object<WebStoreReview> reviewDto(const std::string& id, const std::unordered_map<std::string, std::string>& row);

    LOICOLLECTION_A_NDAPI oatpp::Object<WebWantedOrder> wantedDto(const std::string& id, const std::unordered_map<std::string, std::string>& row);

    LOICOLLECTION_A_NDAPI oatpp::Object<WebAuctionOrder> auctionDto(const std::string& id, const std::unordered_map<std::string, std::string>& row);

    class WebApiContext {
    public:
        WebApiContext(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper);

        LOICOLLECTION_A_NDAPI const WebRuntime& runtime() const;

        LOICOLLECTION_A_NDAPI const std::shared_ptr<ObjectMapper>& mapper() const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> ok(const oatpp::Void& dto) const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> fail(
            const oatpp::web::protocol::http::Status& status,
            const std::string& code,
            const std::string& message
        ) const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> failStatus(int status, const std::string& code, const std::string& message) const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> failInvalid(const std::string& message = "Invalid argument") const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> failNotFound(const std::string& message = "Not found") const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> failDisabled(const std::string& message) const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> failRateLimited() const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> failInternal() const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> failAuth(const ll::Error& error) const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> failWallet(const ll::Error& error) const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> failMarket(const ll::Error& error) const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> failDispatch(const WebDispatchOutcome& outcome) const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> rawJson(int statusCode, const std::string& body) const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> withCookie(std::shared_ptr<OutgoingResponse> response, const std::string& cookie) const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> withHeader(
            std::shared_ptr<OutgoingResponse> response,
            const char* name,
            const std::string& value
        ) const;

        LOICOLLECTION_A_NDAPI bool walletEnabled() const;

        LOICOLLECTION_A_NDAPI bool transferEnabled() const;

        LOICOLLECTION_A_NDAPI bool bankEnabled() const;

        LOICOLLECTION_A_NDAPI bool marketEnabled() const;

        LOICOLLECTION_A_NDAPI bool chatEnabled() const;

        LOICOLLECTION_A_NDAPI bool noticeEnabled() const;

        LOICOLLECTION_A_NDAPI ll::Expected<AuthContext> authenticate(const std::shared_ptr<IncomingRequest>& request) const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> handleIdempotencyResult(const ll::Expected<WebIdempotencyResult>& begun) const;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> finishMarketAction(const std::shared_ptr<WebDispatchSlot>& slot) const;

        using MarketPlayerTask = std::function<WebDispatchOutcome(Player&, const WebRuntime&)>;

        LOICOLLECTION_A_NDAPI std::shared_ptr<OutgoingResponse> startMarketPlayerAction(
            const std::shared_ptr<IncomingRequest>& request,
            std::shared_ptr<WebDispatchSlot>& slot,
            const std::string& action,
            const std::string& idempotencyAction,
            MarketPlayerTask task
        );

    private:
        WebRuntime mRuntime;
        std::shared_ptr<ObjectMapper> mMapper;
    };
}
