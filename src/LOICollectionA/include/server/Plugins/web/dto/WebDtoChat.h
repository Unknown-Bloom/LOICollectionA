#pragma once

#include <oatpp/Types.hpp>
#include <oatpp/macro/codegen.hpp>

#include OATPP_CODEGEN_BEGIN(DTO)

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

#include OATPP_CODEGEN_END(DTO)
