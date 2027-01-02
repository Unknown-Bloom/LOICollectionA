#include <string>
#include <unordered_map>
#include <utility>

#include <ll/api/Expected.h>
#include <ll/api/io/Logger.h>

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"
#include "LOICollectionA/include/server/Plugins/ChatPlugin.h"
#include "LOICollectionA/include/server/Plugins/market/MarketPlugin.h"
#include "LOICollectionA/include/server/Plugins/wallet/WalletPlugin.h"

#include "LOICollectionA/include/server/Plugins/web/WebDto.h"

#include "LOICollectionA/include/server/Plugins/web/detail/WebSupport.h"

namespace LOICollection::server::Plugins::WebDetail {
    ErrorInfo chatErrorInfo(ll::Error& error) {
        if (error.isA<ll::ErrorCodeError>()) {
            auto ec = error.as<ll::ErrorCodeError>().ec;
            if (ec == ChatPlugin::makeErrorCode(ChatPluginErrorCode::Muted))
                return { 409, "muted", "Player is muted" };
            if (ec == ChatPlugin::makeErrorCode(ChatPluginErrorCode::Invalid))
                return { 403, "module_disabled", "Chat module is disabled" };
        }
        return { 500, "internal_error", "Internal error" };
    }

    ErrorInfo marketErrorInfo(ll::Error& error) {
        if (error.isA<ll::ErrorCodeError>()) {
            auto ec = error.as<ll::ErrorCodeError>().ec;
            if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::Invalid)
                || ec == WalletPlugin::makeErrorCode(WalletPluginErrorCode::Invalid))
                return { 403, "module_disabled", "Market module is disabled" };
            if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::ItemNotFound))
                return { 404, "not_found", "Listing not found" };
            if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::StoreNotFound)
                || ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::StoreItemNotFound)
                || ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::StoreReviewNotFound))
                return { 404, "not_found", "Market entry not found" };
            if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::StoreAlreadyExists))
                return { 409, "already_exists", "Store already exists" };
            if (ec == MarketPlugin::makeErrorCode(MarketPluginErrorCode::StoreCostInsufficient))
                return { 409, "insufficient_balance", "Insufficient balance" };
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

    WebDispatchOutcome marketErrorOutcome(ll::Error& error, observer<WebPlugin> plugin) {
        auto info = marketErrorInfo(error);
        if (info.status == 500 && plugin && plugin->getLogger())
            error.log(*plugin->getLogger());
        return dispatchError(info.status, info.code, info.message);
    }

    WebDispatchOutcome marketActionResult(ll::Expected<bool> result, observer<WebPlugin> plugin) {
        if (!result.has_value())
            return marketErrorOutcome(result.error(), plugin);
        if (!result.value())
            return dispatchError(409, "operation_failed", "Operation not allowed");
        return dispatchOk();
    }

    ErrorInfo walletErrorInfo(ll::Error& error) {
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

    WebDispatchOutcome walletErrorOutcome(ll::Error& error, observer<WebPlugin> plugin) {
        auto info = walletErrorInfo(error);
        if (info.status == 500 && plugin && plugin->getLogger())
            error.log(*plugin->getLogger());
        return dispatchError(info.status, info.code, info.message);
    }

    WebDispatchOutcome chatErrorOutcome(ll::Error& error, observer<WebPlugin> plugin) {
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

    std::string rowField(const std::unordered_map<std::string, std::string>& row, const char* key, const char* fallback) {
        auto it = row.find(key);
        return it == row.end() ? std::string(fallback) : it->second;
    }

    long long rowLong(const std::unordered_map<std::string, std::string>& row, const char* key, long long fallback) {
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
}
