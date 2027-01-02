#include <gtest/gtest.h>

#include <memory>
#include <string>

#include <oatpp/parser/json/mapping/ObjectMapper.hpp>

#include "LOICollectionA/modules/server/Plugins/web/WebDto.h"

namespace WebDtoTestSupport {
    std::shared_ptr<oatpp::parser::json::mapping::ObjectMapper> createStrictMapper() {
        auto serializerConfig = oatpp::parser::json::mapping::Serializer::Config::createShared();
        serializerConfig->includeNullFields = false;
        auto deserializerConfig = oatpp::parser::json::mapping::Deserializer::Config::createShared();
        deserializerConfig->allowUnknownFields = false;
        return oatpp::parser::json::mapping::ObjectMapper::createShared(serializerConfig, deserializerConfig);
    }
}

TEST(WebDtoTest, StrictDeserialization) {
    auto mapper = WebDtoTestSupport::createStrictMapper();

    auto dto = mapper->readFromString<oatpp::Object<WebBindRequest>>("{\"code\":\"ABC234\"}");
    ASSERT_TRUE(dto);
    ASSERT_TRUE(dto->code);
    EXPECT_EQ(std::string(dto->code->data(), dto->code->size()), "ABC234");

    EXPECT_ANY_THROW(mapper->readFromString<oatpp::Object<WebBindRequest>>("{\"code\":\"ABC234\",\"extra\":1}"));
    EXPECT_ANY_THROW(mapper->readFromString<oatpp::Object<WebBindRequest>>("{\"code\":123}"));
    EXPECT_ANY_THROW(mapper->readFromString<oatpp::Object<WebBindRequest>>("{not json"));

    auto transfer = mapper->readFromString<oatpp::Object<WebTransferRequest>>("{\"target\":\"Steve\",\"amount\":100,\"confirmed\":true}");
    ASSERT_TRUE(transfer);
    EXPECT_EQ(static_cast<long long>(*transfer->amount), 100);
    EXPECT_TRUE(*transfer->confirmed);
}

TEST(WebDtoTest, ErrorEnvelopeOmitsNullFields) {
    auto mapper = WebDtoTestSupport::createStrictMapper();

    auto error = WebError::createShared();
    error->code = "not_found";
    error->message = "Target not found";

    auto dto = WebErrorResponse::createShared();
    dto->ok = false;
    dto->error = error;

    std::string body = mapper->writeToString(dto);
    EXPECT_NE(body.find("\"ok\":false"), std::string::npos);
    EXPECT_NE(body.find("\"not_found\""), std::string::npos);
    EXPECT_EQ(body.find("\"data\""), std::string::npos);

    auto empty = WebEmptyResponse::createShared();
    empty->ok = true;
    empty->data = WebEmptyData::createShared();
    std::string emptyBody = mapper->writeToString(empty);
    EXPECT_NE(emptyBody.find("\"ok\":true"), std::string::npos);
    EXPECT_NE(emptyBody.find("\"data\":{}"), std::string::npos);
}
