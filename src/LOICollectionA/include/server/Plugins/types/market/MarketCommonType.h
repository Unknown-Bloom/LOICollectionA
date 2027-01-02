#pragma once

#include <string>
#include <vector>

namespace LOICollection::server::Plugins {
    enum class MarketTradeType {
        sell,
        buy
    };

    enum class MarketStoreReviewStatus {
        pending,
        approved,
        rejected
    };

    struct StoreScoreInput {
        double ageDays = 0.0;
        int transactions30 = 0;
        long long volume30 = 0;
        int approvedReviews = 0;
        double approvedAverage = 0.0;
        int approved180 = 0;
        int badReviews30 = 0;
        int reviews30 = 0;
        double globalApprovedAverage = 0.0;
    };

    struct ListingSummary {
        std::string id;
        std::string name;
        std::string icon;
        std::string introduce;
        std::string sellerUuid;
        std::string sellerName;
        long long price = 0;
        int quantity = 1;
        long long timeNs = 0;
    };

    struct ListingPage {
        std::vector<ListingSummary> items;
        std::string nextCursor;
        bool hasMore = false;
    };

    struct ListingPurchase {
        std::string id;
        std::string itemName;
        std::string itemData;
        std::string sellerUuid;
        std::string sellerName;
        long long price = 0;
    };
}
