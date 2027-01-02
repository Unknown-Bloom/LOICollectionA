#pragma once

#include <oatpp/Types.hpp>
#include <oatpp/macro/codegen.hpp>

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
    DTO_FIELD(Boolean, admin) = false;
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
    DTO_FIELD(Boolean, admin) = false;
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

class WebI18nData : public oatpp::DTO {
    DTO_INIT(WebI18nData, DTO)
    DTO_FIELD(String, locale);
    DTO_FIELD(String, defaultLocale);
    DTO_FIELD(Fields<String>, locales);
    DTO_FIELD(Fields<String>, messages);
};

class WebI18nResponse : public oatpp::DTO {
    DTO_INIT(WebI18nResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebI18nData>, data);
};

#include OATPP_CODEGEN_END(DTO)
