#pragma once

#include <oatpp/core/Types.hpp>
#include <oatpp/core/macro/codegen.hpp>

#include OATPP_CODEGEN_BEGIN(DTO)

class WebError : public oatpp::DTO {
    DTO_INIT(WebError, DTO)
    DTO_FIELD(String, code);
    DTO_FIELD(String, message);
};

class WebErrorResponse : public oatpp::DTO {
    DTO_INIT(WebErrorResponse, DTO)
    DTO_FIELD(Boolean, ok) = false;
    DTO_FIELD(Object<WebError>, error);
};

class WebPlayer : public oatpp::DTO {
    DTO_INIT(WebPlayer, DTO)
    DTO_FIELD(String, uuid);
    DTO_FIELD(String, name);
};

class WebBindRequest : public oatpp::DTO {
    DTO_INIT(WebBindRequest, DTO)
    DTO_FIELD(String, code);
};

class WebBindData : public oatpp::DTO {
    DTO_INIT(WebBindData, DTO)
    DTO_FIELD(Object<WebPlayer>, player);
    DTO_FIELD(Int64, expiresAt);
};

class WebBindResponse : public oatpp::DTO {
    DTO_INIT(WebBindResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebBindData>, data);
};

class WebEmptyData : public oatpp::DTO {
    DTO_INIT(WebEmptyData, DTO)
};

class WebEmptyResponse : public oatpp::DTO {
    DTO_INIT(WebEmptyResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebEmptyData>, data);
};

class WebModules : public oatpp::DTO {
    DTO_INIT(WebModules, DTO)
    DTO_FIELD(Boolean, wallet) = false;
    DTO_FIELD(Boolean, transfer) = false;
    DTO_FIELD(Boolean, bank) = false;
    DTO_FIELD(Boolean, market) = false;
    DTO_FIELD(Boolean, chat) = false;
    DTO_FIELD(Boolean, notice) = false;
};

class WebConfigData : public oatpp::DTO {
    DTO_INIT(WebConfigData, DTO)
    DTO_FIELD(Int64, transferMinAmount);
    DTO_FIELD(Float64, exchangeRate);
    DTO_FIELD(Int64, transferConfirmThreshold);
    DTO_FIELD(Int64, transferCooldownSeconds);
    DTO_FIELD(Int64, transferDailyLimit);
    DTO_FIELD(Int64, bankMinDeposit);
    DTO_FIELD(Float64, bankDailyRate);
    DTO_FIELD(Int64, chatMaxLength);
};

class WebSessionData : public oatpp::DTO {
    DTO_INIT(WebSessionData, DTO)
    DTO_FIELD(Object<WebPlayer>, player);
    DTO_FIELD(Boolean, online) = false;
    DTO_FIELD(Int64, expiresAt);
    DTO_FIELD(Object<WebModules>, modules);
    DTO_FIELD(Object<WebConfigData>, config);
};

class WebSessionResponse : public oatpp::DTO {
    DTO_INIT(WebSessionResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebSessionData>, data);
};

class WebBankData : public oatpp::DTO {
    DTO_INIT(WebBankData, DTO)
    DTO_FIELD(Int64, principal);
    DTO_FIELD(Int64, interest);
};

class WebBankResponse : public oatpp::DTO {
    DTO_INIT(WebBankResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebBankData>, data);
};

class WebLedgerEntry : public oatpp::DTO {
    DTO_INIT(WebLedgerEntry, DTO)
    DTO_FIELD(String, id);
    DTO_FIELD(String, fromUuid);
    DTO_FIELD(String, fromName);
    DTO_FIELD(String, toUuid);
    DTO_FIELD(String, toName);
    DTO_FIELD(String, type);
    DTO_FIELD(Int64, amount);
    DTO_FIELD(Int64, fee);
    DTO_FIELD(Int64, time);
    DTO_FIELD(String, direction);
};

class WebLedgerPageData : public oatpp::DTO {
    DTO_INIT(WebLedgerPageData, DTO)
    DTO_FIELD(List<Object<WebLedgerEntry>>, entries);
    DTO_FIELD(String, nextCursor);
    DTO_FIELD(Boolean, hasMore) = false;
};

class WebLedgerPageResponse : public oatpp::DTO {
    DTO_INIT(WebLedgerPageResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebLedgerPageData>, data);
};

class WebTransferRequest : public oatpp::DTO {
    DTO_INIT(WebTransferRequest, DTO)
    DTO_FIELD(String, target);
    DTO_FIELD(Int64, amount);
    DTO_FIELD(String, note);
    DTO_FIELD(Boolean, confirmed) = false;
};

class WebTransferData : public oatpp::DTO {
    DTO_INIT(WebTransferData, DTO)
    DTO_FIELD(Int64, amount);
    DTO_FIELD(Int64, fee);
    DTO_FIELD(Int64, received);
    DTO_FIELD(Int64, balance);
    DTO_FIELD(String, target);
    DTO_FIELD(String, targetName);
};

class WebTransferResponse : public oatpp::DTO {
    DTO_INIT(WebTransferResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebTransferData>, data);
};

class WebBankDepositRequest : public oatpp::DTO {
    DTO_INIT(WebBankDepositRequest, DTO)
    DTO_FIELD(Int64, amount);
};

class WebBankActionData : public oatpp::DTO {
    DTO_INIT(WebBankActionData, DTO)
    DTO_FIELD(Int64, balance);
};

class WebBankActionResponse : public oatpp::DTO {
    DTO_INIT(WebBankActionResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebBankActionData>, data);
};

class WebMarketItem : public oatpp::DTO {
    DTO_INIT(WebMarketItem, DTO)
    DTO_FIELD(String, id);
    DTO_FIELD(String, name);
    DTO_FIELD(String, icon);
    DTO_FIELD(String, introduce);
    DTO_FIELD(String, seller);
    DTO_FIELD(String, sellerUuid);
    DTO_FIELD(Int64, quantity);
    DTO_FIELD(Int64, price);
    DTO_FIELD(Float64, unitPrice);
    DTO_FIELD(Int64, time);
};

class WebMarketItemsData : public oatpp::DTO {
    DTO_INIT(WebMarketItemsData, DTO)
    DTO_FIELD(List<Object<WebMarketItem>>, items);
    DTO_FIELD(String, nextCursor);
    DTO_FIELD(Boolean, hasMore) = false;
};

class WebMarketItemsResponse : public oatpp::DTO {
    DTO_INIT(WebMarketItemsResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebMarketItemsData>, data);
};

class WebPurchaseData : public oatpp::DTO {
    DTO_INIT(WebPurchaseData, DTO)
    DTO_FIELD(String, deliveryId);
    DTO_FIELD(String, itemName);
    DTO_FIELD(Int64, price);
    DTO_FIELD(Int64, balance);
    DTO_FIELD(Boolean, queued) = true;
    DTO_FIELD(Int64, nodeId);
};

class WebPurchaseResponse : public oatpp::DTO {
    DTO_INIT(WebPurchaseResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebPurchaseData>, data);
};

class WebStoreInfo : public oatpp::DTO {
    DTO_INIT(WebStoreInfo, DTO)
    DTO_FIELD(String, id);
    DTO_FIELD(String, name);
    DTO_FIELD(String, icon);
    DTO_FIELD(String, owner);
    DTO_FIELD(String, introduce);
};

class WebStoresData : public oatpp::DTO {
    DTO_INIT(WebStoresData, DTO)
    DTO_FIELD(List<Object<WebStoreInfo>>, stores);
};

class WebStoresResponse : public oatpp::DTO {
    DTO_INIT(WebStoresResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebStoresData>, data);
};

class WebChatRequest : public oatpp::DTO {
    DTO_INIT(WebChatRequest, DTO)
    DTO_FIELD(String, content);
};

class WebChatMessageDto : public oatpp::DTO {
    DTO_INIT(WebChatMessageDto, DTO)
    DTO_FIELD(String, id);
    DTO_FIELD(String, uuid);
    DTO_FIELD(String, name);
    DTO_FIELD(String, content);
    DTO_FIELD(String, formatted);
    DTO_FIELD(Int64, time);
};

class WebChatHistoryData : public oatpp::DTO {
    DTO_INIT(WebChatHistoryData, DTO)
    DTO_FIELD(List<Object<WebChatMessageDto>>, messages);
    DTO_FIELD(Boolean, hasMore) = false;
};

class WebChatHistoryResponse : public oatpp::DTO {
    DTO_INIT(WebChatHistoryResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebChatHistoryData>, data);
};

class WebChatSendData : public oatpp::DTO {
    DTO_INIT(WebChatSendData, DTO)
    DTO_FIELD(Object<WebChatMessageDto>, message);
};

class WebChatSendResponse : public oatpp::DTO {
    DTO_INIT(WebChatSendResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebChatSendData>, data);
};

class WebInventoryItem : public oatpp::DTO {
    DTO_INIT(WebInventoryItem, DTO)
    DTO_FIELD(Int32, slot);
    DTO_FIELD(String, name);
    DTO_FIELD(String, type);
    DTO_FIELD(Int32, count);
};

class WebInventoryData : public oatpp::DTO {
    DTO_INIT(WebInventoryData, DTO)
    DTO_FIELD(List<Object<WebInventoryItem>>, items);
};

class WebInventoryResponse : public oatpp::DTO {
    DTO_INIT(WebInventoryResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebInventoryData>, data);
};

class WebSellItemRequest : public oatpp::DTO {
    DTO_INIT(WebSellItemRequest, DTO)
    DTO_FIELD(Int32, slot);
    DTO_FIELD(String, name);
    DTO_FIELD(String, icon);
    DTO_FIELD(String, introduce);
    DTO_FIELD(Int64, price);
};

class WebStoreItem : public oatpp::DTO {
    DTO_INIT(WebStoreItem, DTO)
    DTO_FIELD(String, id);
    DTO_FIELD(String, storeId);
    DTO_FIELD(String, name);
    DTO_FIELD(String, icon);
    DTO_FIELD(String, introduce);
    DTO_FIELD(Int64, price);
};

class WebStoreDetailData : public oatpp::DTO {
    DTO_INIT(WebStoreDetailData, DTO)
    DTO_FIELD(Object<WebStoreInfo>, store);
    DTO_FIELD(List<Object<WebStoreItem>>, items);
};

class WebStoreDetailResponse : public oatpp::DTO {
    DTO_INIT(WebStoreDetailResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebStoreDetailData>, data);
};

class WebStoreCreateRequest : public oatpp::DTO {
    DTO_INIT(WebStoreCreateRequest, DTO)
    DTO_FIELD(String, name);
    DTO_FIELD(String, icon);
    DTO_FIELD(String, introduce);
};

class WebStoreUploadRequest : public oatpp::DTO {
    DTO_INIT(WebStoreUploadRequest, DTO)
    DTO_FIELD(Int32, slot);
    DTO_FIELD(String, name);
    DTO_FIELD(String, icon);
    DTO_FIELD(String, introduce);
    DTO_FIELD(Int64, price);
};

class WebStoreBuyRequest : public oatpp::DTO {
    DTO_INIT(WebStoreBuyRequest, DTO)
    DTO_FIELD(Int32, count);
};

class WebStoreReview : public oatpp::DTO {
    DTO_INIT(WebStoreReview, DTO)
    DTO_FIELD(String, id);
    DTO_FIELD(String, storeId);
    DTO_FIELD(String, buyerUuid);
    DTO_FIELD(String, buyerName);
    DTO_FIELD(Int32, rating);
    DTO_FIELD(String, content);
    DTO_FIELD(Int64, time);
};

class WebStoreReviewsData : public oatpp::DTO {
    DTO_INIT(WebStoreReviewsData, DTO)
    DTO_FIELD(List<Object<WebStoreReview>>, reviews);
};

class WebStoreReviewsResponse : public oatpp::DTO {
    DTO_INIT(WebStoreReviewsResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebStoreReviewsData>, data);
};

class WebStoreReviewRequest : public oatpp::DTO {
    DTO_INIT(WebStoreReviewRequest, DTO)
    DTO_FIELD(Int32, rating);
    DTO_FIELD(String, content);
};

class WebWantedOrder : public oatpp::DTO {
    DTO_INIT(WebWantedOrder, DTO)
    DTO_FIELD(String, id);
    DTO_FIELD(String, buyerUuid);
    DTO_FIELD(String, buyerName);
    DTO_FIELD(String, itemName);
    DTO_FIELD(String, itemType);
    DTO_FIELD(Int64, unitPrice);
    DTO_FIELD(Int32, amountTotal);
    DTO_FIELD(Int32, amountFilled);
    DTO_FIELD(Int64, expireAt);
};

class WebWantedData : public oatpp::DTO {
    DTO_INIT(WebWantedData, DTO)
    DTO_FIELD(List<Object<WebWantedOrder>>, orders);
};

class WebWantedResponse : public oatpp::DTO {
    DTO_INIT(WebWantedResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebWantedData>, data);
};

class WebWantedCreateRequest : public oatpp::DTO {
    DTO_INIT(WebWantedCreateRequest, DTO)
    DTO_FIELD(Int32, slot);
    DTO_FIELD(String, name);
    DTO_FIELD(Int64, unitPrice);
    DTO_FIELD(Int32, amount);
};

class WebWantedFillRequest : public oatpp::DTO {
    DTO_INIT(WebWantedFillRequest, DTO)
    DTO_FIELD(Int32, amount);
};

class WebAuctionOrder : public oatpp::DTO {
    DTO_INIT(WebAuctionOrder, DTO)
    DTO_FIELD(String, id);
    DTO_FIELD(String, sellerUuid);
    DTO_FIELD(String, sellerName);
    DTO_FIELD(String, itemName);
    DTO_FIELD(String, itemType);
    DTO_FIELD(Int64, startPrice);
    DTO_FIELD(Int64, currentPrice);
    DTO_FIELD(String, bidderUuid);
    DTO_FIELD(String, bidderName);
    DTO_FIELD(Int32, bidCount);
    DTO_FIELD(Int64, endAt);
    DTO_FIELD(Boolean, settled) = false;
};

class WebAuctionData : public oatpp::DTO {
    DTO_INIT(WebAuctionData, DTO)
    DTO_FIELD(List<Object<WebAuctionOrder>>, auctions);
};

class WebAuctionResponse : public oatpp::DTO {
    DTO_INIT(WebAuctionResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebAuctionData>, data);
};

class WebAuctionCreateRequest : public oatpp::DTO {
    DTO_INIT(WebAuctionCreateRequest, DTO)
    DTO_FIELD(Int32, slot);
    DTO_FIELD(String, name);
    DTO_FIELD(Int64, startPrice);
    DTO_FIELD(Int32, durationSeconds);
};

class WebAuctionBidRequest : public oatpp::DTO {
    DTO_INIT(WebAuctionBidRequest, DTO)
    DTO_FIELD(Int64, price);
};

class WebQuoteData : public oatpp::DTO {
    DTO_INIT(WebQuoteData, DTO)
    DTO_FIELD(Boolean, found) = false;
    DTO_FIELD(String, item);
    DTO_FIELD(Int64, avg7d);
    DTO_FIELD(Int64, avg30d);
    DTO_FIELD(Int64, min30d);
    DTO_FIELD(Int64, max30d);
    DTO_FIELD(Int32, count30d);
    DTO_FIELD(Int64, lastPrice);
};

class WebQuoteResponse : public oatpp::DTO {
    DTO_INIT(WebQuoteResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebQuoteData>, data);
};

class WebTopEntry : public oatpp::DTO {
    DTO_INIT(WebTopEntry, DTO)
    DTO_FIELD(String, name);
    DTO_FIELD(Int64, value);
};

class WebReportData : public oatpp::DTO {
    DTO_INIT(WebReportData, DTO)
    DTO_FIELD(Int32, days);
    DTO_FIELD(Int64, count);
    DTO_FIELD(Int64, turnover);
    DTO_FIELD(Int64, tax);
    DTO_FIELD(Int64, activeSellers);
    DTO_FIELD(List<Object<WebTopEntry>>, topVolume);
    DTO_FIELD(List<Object<WebTopEntry>>, topTurnover);
};

class WebReportResponse : public oatpp::DTO {
    DTO_INIT(WebReportResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebReportData>, data);
};

class WebWealthRankEntry : public oatpp::DTO {
    DTO_INIT(WebWealthRankEntry, DTO)
    DTO_FIELD(Int32, rank);
    DTO_FIELD(String, name);
    DTO_FIELD(Int64, balance);
};

class WebWealthRankingData : public oatpp::DTO {
    DTO_INIT(WebWealthRankingData, DTO)
    DTO_FIELD(List<Object<WebWealthRankEntry>>, entries);
};

class WebWealthRankingResponse : public oatpp::DTO {
    DTO_INIT(WebWealthRankingResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebWealthRankingData>, data);
};

class WebStoreRankEntry : public oatpp::DTO {
    DTO_INIT(WebStoreRankEntry, DTO)
    DTO_FIELD(Int32, rank);
    DTO_FIELD(String, id);
    DTO_FIELD(String, name);
    DTO_FIELD(String, icon);
    DTO_FIELD(String, owner);
    DTO_FIELD(String, introduce);
};

class WebStoreRankingData : public oatpp::DTO {
    DTO_INIT(WebStoreRankingData, DTO)
    DTO_FIELD(List<Object<WebStoreRankEntry>>, stores);
};

class WebStoreRankingResponse : public oatpp::DTO {
    DTO_INIT(WebStoreRankingResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebStoreRankingData>, data);
};

class WebNotice : public oatpp::DTO {
    DTO_INIT(WebNotice, DTO)
    DTO_FIELD(String, id);
    DTO_FIELD(String, title);
    DTO_FIELD(Int32, priority);
    DTO_FIELD(Boolean, popup) = false;
    DTO_FIELD(List<String>, content);
};

class WebNoticesData : public oatpp::DTO {
    DTO_INIT(WebNoticesData, DTO)
    DTO_FIELD(List<Object<WebNotice>>, notices);
};

class WebNoticesResponse : public oatpp::DTO {
    DTO_INIT(WebNoticesResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebNoticesData>, data);
};

class WebServerStatusData : public oatpp::DTO {
    DTO_INIT(WebServerStatusData, DTO)
    DTO_FIELD(Int64, nodeId);
    DTO_FIELD(Int64, playerNodeId);
    DTO_FIELD(Float64, cpuPercent);
    DTO_FIELD(Float64, memoryPercent);
    DTO_FIELD(Float64, memoryUsedMb);
    DTO_FIELD(Float64, memoryTotalMb);
    DTO_FIELD(Int64, uptimeSeconds);
    DTO_FIELD(Int32, onlinePlayers);
    DTO_FIELD(Int32, clusterOnlineNodes);
    DTO_FIELD(Boolean, syncEnabled) = false;
};

class WebOverviewData : public oatpp::DTO {
    DTO_INIT(WebOverviewData, DTO)
    DTO_FIELD(Int64, balance);
    DTO_FIELD(Object<WebBankData>, bank);
    DTO_FIELD(Int32, rank);
    DTO_FIELD(Int32, rankTotal);
    DTO_FIELD(Int32, online);
    DTO_FIELD(List<Object<WebLedgerEntry>>, recentLedger);
    DTO_FIELD(Object<WebServerStatusData>, server);
};

class WebOverviewResponse : public oatpp::DTO {
    DTO_INIT(WebOverviewResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebOverviewData>, data);
};

#include OATPP_CODEGEN_END(DTO)
