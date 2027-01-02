#pragma once

#include <memory>
#include <vector>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"

namespace oatpp::data::mapping {
    class ObjectMapper;
}

namespace oatpp::web::server::api {
    class ApiController;
}

namespace LOICollection::server::Plugins {
    LOICOLLECTION_A_NDAPI std::vector<std::shared_ptr<oatpp::web::server::api::ApiController>> createWebControllers(
        WebRuntime runtime,
        std::shared_ptr<oatpp::data::mapping::ObjectMapper> mapper
    );
}
