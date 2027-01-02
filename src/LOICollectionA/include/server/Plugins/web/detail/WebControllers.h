#pragma once

#include <memory>

#include "LOICollectionA/base/Macro.h"

namespace oatpp::data::mapping {
    class ObjectMapper;
}

namespace oatpp::web::server::api {
    class ApiController;
}

namespace LOICollection::server::Plugins {
    struct WebRuntime;

    namespace WebDetail {
        LOICOLLECTION_A_NDAPI std::shared_ptr<oatpp::web::server::api::ApiController> createWebAuthController(
            WebRuntime runtime,
            std::shared_ptr<oatpp::data::mapping::ObjectMapper> mapper
        );

        LOICOLLECTION_A_NDAPI std::shared_ptr<oatpp::web::server::api::ApiController> createWebWalletController(
            WebRuntime runtime,
            std::shared_ptr<oatpp::data::mapping::ObjectMapper> mapper
        );

        LOICOLLECTION_A_NDAPI std::shared_ptr<oatpp::web::server::api::ApiController> createWebMarketListingController(
            WebRuntime runtime,
            std::shared_ptr<oatpp::data::mapping::ObjectMapper> mapper
        );

        LOICOLLECTION_A_NDAPI std::shared_ptr<oatpp::web::server::api::ApiController> createWebMarketStoreController(
            WebRuntime runtime,
            std::shared_ptr<oatpp::data::mapping::ObjectMapper> mapper
        );

        LOICOLLECTION_A_NDAPI std::shared_ptr<oatpp::web::server::api::ApiController> createWebMarketTradeController(
            WebRuntime runtime,
            std::shared_ptr<oatpp::data::mapping::ObjectMapper> mapper
        );

        LOICOLLECTION_A_NDAPI std::shared_ptr<oatpp::web::server::api::ApiController> createWebCommunityController(
            WebRuntime runtime,
            std::shared_ptr<oatpp::data::mapping::ObjectMapper> mapper
        );

        LOICOLLECTION_A_NDAPI std::shared_ptr<oatpp::web::server::api::ApiController> createWebAdminController(
            WebRuntime runtime,
            std::shared_ptr<oatpp::data::mapping::ObjectMapper> mapper
        );

        LOICOLLECTION_A_NDAPI std::shared_ptr<oatpp::web::server::api::ApiController> createWebStaticController(
            WebRuntime runtime,
            std::shared_ptr<oatpp::data::mapping::ObjectMapper> mapper
        );
    }
}
