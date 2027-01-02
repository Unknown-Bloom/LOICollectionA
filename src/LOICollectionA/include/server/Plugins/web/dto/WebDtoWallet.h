#pragma once

#include <oatpp/Types.hpp>
#include <oatpp/macro/codegen.hpp>

#include OATPP_CODEGEN_BEGIN(DTO)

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

#include OATPP_CODEGEN_END(DTO)
