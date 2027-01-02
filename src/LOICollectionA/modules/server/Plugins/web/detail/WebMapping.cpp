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

#include "LOICollectionA/modules/server/Plugins/web/detail/WebSupport.h"

namespace LOICollection::server::Plugins::WebDetail {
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
}
