#pragma once

#include <oatpp/Types.hpp>
#include <oatpp/macro/codegen.hpp>

#include OATPP_CODEGEN_BEGIN(DTO)

class WebAdminSession : public oatpp::DTO {
    DTO_INIT(WebAdminSession, DTO)
    DTO_FIELD(String, id);
    DTO_FIELD(String, uuid);
    DTO_FIELD(String, name);
    DTO_FIELD(Boolean, admin) = false;
    DTO_FIELD(Boolean, online) = false;
    DTO_FIELD(Int64, createdAt);
    DTO_FIELD(Int64, expireAt);
    DTO_FIELD(Int64, lastSeenAt);
};

class WebAdminSessionsData : public oatpp::DTO {
    DTO_INIT(WebAdminSessionsData, DTO)
    DTO_FIELD(List<Object<WebAdminSession>>, sessions);
};

class WebAdminSessionsResponse : public oatpp::DTO {
    DTO_INIT(WebAdminSessionsResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebAdminSessionsData>, data);
};

class WebAdminAuditEntry : public oatpp::DTO {
    DTO_INIT(WebAdminAuditEntry, DTO)
    DTO_FIELD(String, id);
    DTO_FIELD(Int64, time);
    DTO_FIELD(String, actorUuid);
    DTO_FIELD(String, actorName);
    DTO_FIELD(String, action);
    DTO_FIELD(String, target);
    DTO_FIELD(String, detail);
};

class WebAdminAuditData : public oatpp::DTO {
    DTO_INIT(WebAdminAuditData, DTO)
    DTO_FIELD(List<Object<WebAdminAuditEntry>>, entries);
};

class WebAdminAuditResponse : public oatpp::DTO {
    DTO_INIT(WebAdminAuditResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebAdminAuditData>, data);
};

class WebAdminRevokeData : public oatpp::DTO {
    DTO_INIT(WebAdminRevokeData, DTO)
    DTO_FIELD(Int32, revoked) = 0;
};

class WebAdminRevokeResponse : public oatpp::DTO {
    DTO_INIT(WebAdminRevokeResponse, DTO)
    DTO_FIELD(Boolean, ok) = true;
    DTO_FIELD(Object<WebAdminRevokeData>, data);
};

#include OATPP_CODEGEN_END(DTO)
