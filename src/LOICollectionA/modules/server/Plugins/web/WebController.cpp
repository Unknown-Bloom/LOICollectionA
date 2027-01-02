#include <memory>
#include <utility>
#include <vector>

#include "LOICollectionA/include/server/Plugins/web/WebController.h"

#include "LOICollectionA/include/server/Plugins/web/detail/WebControllers.h"

namespace LOICollection::server::Plugins {
    std::vector<std::shared_ptr<oatpp::web::server::api::ApiController>> createWebControllers(
        WebRuntime runtime,
        std::shared_ptr<oatpp::data::mapping::ObjectMapper> mapper
    ) {
        std::vector<std::shared_ptr<oatpp::web::server::api::ApiController>> controllers;
        controllers.reserve(8);
        controllers.push_back(WebDetail::createWebAuthController(runtime, mapper));
        controllers.push_back(WebDetail::createWebWalletController(runtime, mapper));
        controllers.push_back(WebDetail::createWebMarketListingController(runtime, mapper));
        controllers.push_back(WebDetail::createWebMarketStoreController(runtime, mapper));
        controllers.push_back(WebDetail::createWebMarketTradeController(runtime, mapper));
        controllers.push_back(WebDetail::createWebCommunityController(runtime, mapper));
        controllers.push_back(WebDetail::createWebAdminController(runtime, mapper));
        controllers.push_back(WebDetail::createWebStaticController(runtime, mapper));
        return controllers;
    }
}
