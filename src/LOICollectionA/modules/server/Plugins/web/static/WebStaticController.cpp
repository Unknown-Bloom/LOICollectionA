#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <oatpp/macro/codegen.hpp>
#include <oatpp/web/protocol/http/incoming/Request.hpp>
#include <oatpp/web/protocol/http/outgoing/ResponseFactory.hpp>
#include <oatpp/web/server/api/ApiController.hpp>

#include "LOICollectionA/include/server/Plugins/web/WebServer.h"

#include "LOICollectionA/include/server/Plugins/web/detail/WebControllers.h"
#include "LOICollectionA/include/server/Plugins/web/detail/WebSupport.h"

namespace LOICollection::server::Plugins::WebDetail {
    namespace WebStaticControllerDetail {
        bool validStaticPath(std::string_view path) {
            if (path.empty() || path.front() != '/')
                return false;
            for (unsigned char c : path) {
                if (c < 0x20 || c == 0x7F || c == '\\')
                    return false;
            }
            return path.find("..") == std::string_view::npos;
        }

        class WebStaticController final : public oatpp::web::server::api::ApiController {
            typedef WebStaticController __ControllerType;

        public:
            WebStaticController(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper);

            ~WebStaticController() override;

            std::shared_ptr<OutgoingResponse> handleStatic(const std::shared_ptr<IncomingRequest>& request);

        private:
            struct Impl;

            std::unique_ptr<Impl> mImpl;

        public:
#include OATPP_CODEGEN_BEGIN(ApiController)

            ENDPOINT_ASYNC("GET", "*", StaticAsset) {
                ENDPOINT_ASYNC_INIT(StaticAsset)

                Action act() override {
                    return _return(controller->handleStatic(request));
                }
            };

#include OATPP_CODEGEN_END(ApiController)
        };

        struct WebStaticController::Impl {
            WebApiContext context;

            Impl(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
                : context(std::move(runtime), std::move(mapper)) {}

            std::shared_ptr<OutgoingResponse> handleStatic(const std::shared_ptr<IncomingRequest>& request) const {
                std::string path = pathOf(request);
                if (path == "/api" || path.starts_with("/api/"))
                    return this->context.failNotFound("Route not found");

                if (path == "/")
                    path = "/index.html";
                if (!validStaticPath(path))
                    return this->context.failNotFound("Not found");

                const auto& runtime = this->context.runtime();
                observer<const WebAsset> asset = runtime.assets ? runtime.assets->find(path) : nullptr;
                if (!asset)
                    return this->context.failNotFound("Not found");

                std::string ifNoneMatch = headerOf(request, "If-None-Match");
                if (!ifNoneMatch.empty() && ifNoneMatch == asset->etag) {
                    auto response = oatpp::web::protocol::http::outgoing::ResponseFactory::createResponse(
                        oatpp::web::protocol::http::Status::CODE_304, oatpp::String("")
                    );
                    response->putHeader("ETag", asset->etag.c_str());
                    response->putHeader("Cache-Control", "public, max-age=0, must-revalidate");
                    return response;
                }

                auto response = oatpp::web::protocol::http::outgoing::ResponseFactory::createResponse(
                    oatpp::web::protocol::http::Status::CODE_200, oatpp::String(asset->body)
                );
                response->putHeader("Content-Type", asset->contentType.c_str());
                response->putHeader("ETag", asset->etag.c_str());
                response->putHeader("Cache-Control", "public, max-age=0, must-revalidate");
                return response;
            }
        };

        WebStaticController::WebStaticController(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
            : ApiController(mapper), mImpl(std::make_unique<Impl>(std::move(runtime), std::move(mapper))) {}

        WebStaticController::~WebStaticController() = default;

        std::shared_ptr<OutgoingResponse> WebStaticController::handleStatic(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleStatic(request);
        }
    }

    std::shared_ptr<oatpp::web::server::api::ApiController> createWebStaticController(
        WebRuntime runtime,
        std::shared_ptr<ObjectMapper> mapper
    ) {
        return std::make_shared<WebStaticControllerDetail::WebStaticController>(std::move(runtime), std::move(mapper));
    }
}
