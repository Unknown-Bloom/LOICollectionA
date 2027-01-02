#pragma once

#include <memory>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/modules/server/Plugins/web/WebServer.h"

namespace oatpp::parser::json::mapping {
    class ObjectMapper;
}

namespace oatpp::web::server::api {
    class ApiController;
}

namespace LOICollection::server::Plugins {
    LOICOLLECTION_A_NDAPI std::shared_ptr<oatpp::web::server::api::ApiController> createWebController(
        WebRuntime runtime,
        std::shared_ptr<oatpp::parser::json::mapping::ObjectMapper> mapper
    );
}
