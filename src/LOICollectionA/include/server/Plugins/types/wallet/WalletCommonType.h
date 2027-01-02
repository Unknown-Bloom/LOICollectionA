#pragma once

#include <algorithm>
#include <limits>
#include <string>
#include <vector>

namespace LOICollection::server::Plugins {
    enum class WalletTransferType {
        online,
        offline
    };

    namespace detail {
        inline int toScore(long long value) {
            return static_cast<int>(std::clamp<long long>(value, 0, std::numeric_limits<int>::max()));
        }
    }

    struct WalletLedgerEntry {
        std::string id;
        std::string fromUuid;
        std::string fromName;
        std::string toUuid;
        std::string toName;
        std::string type;
        std::string time;
        long long amount = 0;
        long long fee = 0;
        long long timeNs = 0;
        bool outgoing = false;
    };

    struct WalletLedgerPage {
        std::vector<WalletLedgerEntry> entries;
        std::string nextCursor;
        bool hasMore = false;
    };

    struct WalletTransferResult {
        long long amount = 0;
        long long fee = 0;
        long long received = 0;
        long long balance = 0;
        std::string targetUuid;
        std::string targetName;
    };

    struct WalletBankInfo {
        long long principal = 0;
        long long interest = 0;
    };

    struct RedEnvelopeEntry {
        std::string id;
        std::string chatKey;
        std::string senderUuid;
        std::string senderName;

        int count;
        long long expireAt;

        std::string kingUuid;
        std::string kingName;
        long long kingAmount;

        long long total;
    };

    struct WealthEntry {
        std::string uuid;
        std::string name;
        long long balance;
    };
}
