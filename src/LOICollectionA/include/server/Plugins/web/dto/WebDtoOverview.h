#pragma once

#include <oatpp/Types.hpp>
#include <oatpp/macro/codegen.hpp>

#include "LOICollectionA/include/server/Plugins/web/dto/WebDtoWallet.h"

#include OATPP_CODEGEN_BEGIN(DTO)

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
