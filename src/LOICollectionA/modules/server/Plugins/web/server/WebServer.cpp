#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <limits>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <ll/api/io/Logger.h>

#include <oatpp/data/mapping/ObjectMapper.hpp>
#include <oatpp/json/ObjectMapper.hpp>
#include <oatpp/network/Address.hpp>
#include <oatpp/network/Server.hpp>
#include <oatpp/network/tcp/server/ConnectionProvider.hpp>
#include <oatpp/web/protocol/http/Http.hpp>
#include <oatpp/web/protocol/http/incoming/Request.hpp>
#include <oatpp/web/protocol/http/outgoing/ResponseFactory.hpp>
#include <oatpp/web/server/AsyncHttpConnectionHandler.hpp>
#include <oatpp/web/server/HttpRouter.hpp>
#include <oatpp/web/server/api/ApiController.hpp>
#include <oatpp/web/server/handler/ErrorHandler.hpp>
#include <oatpp/web/server/interceptor/RequestInterceptor.hpp>
#include <oatpp/web/server/interceptor/ResponseInterceptor.hpp>
#include <oatpp-websocket/AsyncConnectionHandler.hpp>

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"

#include "LOICollectionA/include/server/Plugins/web/WebAuth.h"
#include "LOICollectionA/include/server/Plugins/web/WebController.h"
#include "LOICollectionA/include/server/Plugins/web/WebDispatch.h"
#include "LOICollectionA/include/server/Plugins/web/WebDto.h"
#include "LOICollectionA/include/server/Plugins/web/WebHub.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"
#include "LOICollectionA/include/server/Plugins/web/WebStatus.h"
#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

#include "LOICollectionA/include/server/Plugins/web/detail/WebText.h"

namespace LOICollection::server::Plugins {
    namespace WebServerDetail {
        bool parseContentLength(const std::string& value, long long& length) {
            if (value.empty())
                return false;

            auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), length);
            return ec == std::errc() && ptr == value.data() + value.size() && length >= 0;
        }

        std::shared_ptr<oatpp::web::protocol::http::outgoing::Response> makeErrorResponse(
            const std::shared_ptr<oatpp::data::mapping::ObjectMapper>& mapper,
            const oatpp::web::protocol::http::Status& status,
            const std::string& code,
            const std::string& message
        ) {
            auto error = WebError::createShared();
            error->code = code.c_str();
            error->message = message.c_str();

            auto dto = WebErrorResponse::createShared();
            dto->ok = false;
            dto->error = error;

            return oatpp::web::protocol::http::outgoing::ResponseFactory::createResponse(status, dto, mapper);
        }

        std::string statusToCode(const oatpp::web::protocol::http::Status& status) {
            switch (status.code) {
                case 400: return "invalid_argument";
                case 401: return "unauthorized";
                case 403: return "forbidden";
                case 404: return "not_found";
                case 413: return "payload_too_large";
                case 429: return "rate_limited";
                default: return "internal_error";
            }
        }

        void unwrapHttpError(const std::exception& exception, oatpp::web::protocol::http::Status& status, std::string& message) {
            if (auto* httpError = dynamic_cast<const oatpp::web::protocol::http::HttpError*>(&exception)) {
                status = httpError->getInfo().status;
                message = httpError->what();
                return;
            }

            try {
                std::rethrow_if_nested(exception);
            } catch (const std::exception& nested) {
                unwrapHttpError(nested, status, message);
            } catch (...) {
            }
        }

        class WebHttpConnectionHandler final : public oatpp::web::server::AsyncHttpConnectionHandler {
        public:
            WebHttpConnectionHandler(
                const std::shared_ptr<oatpp::web::server::HttpRouter>& router,
                const std::shared_ptr<oatpp::async::Executor>& executor,
                std::size_t maxConnections
            ) : AsyncHttpConnectionHandler(router, executor),
                mMaxConnections(maxConnections > 0 ? maxConnections : std::numeric_limits<std::size_t>::max()) {}

            void handleConnection(const oatpp::provider::ResourceHandle<IOStream>& connection, const std::shared_ptr<const ParameterMap>& params) override {
                auto active = this->mActive.fetch_add(1, std::memory_order_acq_rel);
                if (active >= this->mMaxConnections) {
                    this->mActive.fetch_sub(1, std::memory_order_acq_rel);
                    if (connection.invalidator)
                        connection.invalidator->invalidate(connection.object);
                    return;
                }

                AsyncHttpConnectionHandler::handleConnection(connection, params);
            }

        protected:
            void onTaskEnd(const oatpp::provider::ResourceHandle<oatpp::data::stream::IOStream>& connection) override {
                this->mActive.fetch_sub(1, std::memory_order_acq_rel);
                AsyncHttpConnectionHandler::onTaskEnd(connection);
            }

        private:
            std::size_t mMaxConnections;
            std::atomic<std::size_t> mActive{ 0 };
        };

        class WebRequestInterceptor final : public oatpp::web::server::interceptor::RequestInterceptor {
        public:
            WebRequestInterceptor(WebRuntime runtime, std::shared_ptr<oatpp::data::mapping::ObjectMapper> mapper)
                : mRuntime(std::move(runtime)), mMapper(std::move(mapper)) {}

            std::shared_ptr<OutgoingResponse> intercept(const std::shared_ptr<IncomingRequest>& request) override {
                std::string path = request->getStartingLine().path.std_str();
                if (path != "/api" && !path.starts_with("/api/"))
                    return nullptr;

                const Config::C_Web& options = this->mRuntime.config.ServerConfig.Plugins.Web;
                auto fail = [this](int status, const char* code, const char* message) {
                    return WebServerDetail::makeErrorResponse(
                        this->mMapper, oatpp::web::protocol::http::Status(status, "Error"), code, message
                    );
                };

                std::string host = WebDetail::toStd(request->getHeader("Host"));
                if (!WebServer::validHost(host))
                    return fail(400, "invalid_argument", "Invalid Host header");

                std::string ip = WebServer::clientIp(request, options);
                if (this->mRuntime.limiter && !this->mRuntime.limiter->allow("api", ip, 120.0, 2.0))
                    return fail(429, "rate_limited", "Too many requests");

                std::string method = request->getStartingLine().method.std_str();
                bool write = method == "POST" || method == "DELETE" || method == "PUT" || method == "PATCH";
                if (write) {
                    if (request->getHeader("Transfer-Encoding"))
                        return fail(400, "invalid_argument", "Chunked request bodies are not supported");
                    if (request->getHeader("Content-Encoding"))
                        return fail(400, "invalid_argument", "Content encoding is not supported");

                    std::string contentLength = WebDetail::toStd(request->getHeader("Content-Length"));
                    if (!contentLength.empty()) {
                        long long length = 0;
                        if (!WebServerDetail::parseContentLength(WebDetail::trim(contentLength), length))
                            return fail(400, "invalid_argument", "Invalid Content-Length");
                        if (length > static_cast<long long>(WebServer::maxBodyBytes))
                            return fail(413, "payload_too_large", "Request body too large");
                    }

                    std::string client = WebDetail::toStd(request->getHeader("X-LOI-Client"));
                    if (WebDetail::toLower(client) != "web")
                        return fail(403, "forbidden", "Missing client header");

                    std::string origin = WebDetail::toStd(request->getHeader("Origin"));
                    if (!WebServer::originAllowed(origin, host, options.PublicUrl))
                        return fail(403, "forbidden", "Origin mismatch");
                }

                return nullptr;
            }

        private:
            WebRuntime mRuntime;
            std::shared_ptr<oatpp::data::mapping::ObjectMapper> mMapper;
        };

        class WebResponseInterceptor final : public oatpp::web::server::interceptor::ResponseInterceptor {
        public:
            explicit WebResponseInterceptor(WebRuntime runtime) : mRuntime(std::move(runtime)) {}

            std::shared_ptr<OutgoingResponse> intercept(const std::shared_ptr<IncomingRequest>& request, const std::shared_ptr<OutgoingResponse>& response) override {
                const Config::C_Web& options = this->mRuntime.config.ServerConfig.Plugins.Web;
                std::string host = WebServer::cspHost(options.PublicUrl, WebDetail::toStd(request->getHeader("Host")));
                if (host.empty())
                    host = "localhost";

                std::string csp = "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'self' ws://"
                    + host + " wss://" + host + "; frame-ancestors 'none'; base-uri 'none'; form-action 'self'";

                response->putHeaderIfNotExists("Content-Security-Policy", csp.c_str());
                response->putHeaderIfNotExists("X-Content-Type-Options", "nosniff");
                response->putHeaderIfNotExists("X-Frame-Options", "DENY");
                response->putHeaderIfNotExists("Referrer-Policy", "no-referrer");

                std::string path = request->getStartingLine().path.std_str();
                if (path == "/api" || path.starts_with("/api/"))
                    response->putHeaderIfNotExists("Cache-Control", "no-store");

                return response;
            }

        private:
            WebRuntime mRuntime;
        };

        class WebErrorHandler final : public oatpp::web::server::handler::ErrorHandler {
        public:
            explicit WebErrorHandler(std::shared_ptr<oatpp::data::mapping::ObjectMapper> mapper)
                : mMapper(std::move(mapper)) {}

            std::shared_ptr<oatpp::web::protocol::http::outgoing::Response> handleError(const std::exception_ptr& error) override {
                oatpp::web::protocol::http::Status status = oatpp::web::protocol::http::Status::CODE_500;
                std::string message;
                try {
                    if (error)
                        std::rethrow_exception(error);
                } catch (const std::exception& exception) {
                    WebServerDetail::unwrapHttpError(exception, status, message);
                } catch (...) {
                }

                std::string code = WebServerDetail::statusToCode(status);
                std::string text = code == "internal_error" ? "Internal error" : message;
                if (text.empty())
                    text = status.description ? status.description : code;
                return WebServerDetail::makeErrorResponse(this->mMapper, status, code, text);
            }

        private:
            std::shared_ptr<oatpp::data::mapping::ObjectMapper> mMapper;
        };
    }

    struct WebServer::Impl {
        WebRuntime runtime;
        WebAssetStore assets;
        std::shared_ptr<oatpp::async::Executor> executor;
        std::shared_ptr<oatpp::data::mapping::ObjectMapper> mapper;
        std::shared_ptr<oatpp::web::server::HttpRouter> router;
        std::vector<std::shared_ptr<oatpp::web::server::api::ApiController>> controllers;
        std::shared_ptr<WebServerDetail::WebHttpConnectionHandler> httpHandler;
        std::shared_ptr<oatpp::websocket::AsyncConnectionHandler> wsHandler;
        std::shared_ptr<oatpp::network::tcp::server::ConnectionProvider> provider;
        std::shared_ptr<oatpp::network::Server> server;
        std::jthread acceptThread;
        std::atomic<bool> running{ false };

        explicit Impl(WebRuntime runtime_) : runtime(std::move(runtime_)) {}

        void resetRuntime() {
            this->server.reset();
            this->provider.reset();
            this->wsHandler.reset();
            this->httpHandler.reset();
            this->controllers.clear();
            this->router.reset();
            this->executor.reset();
        }
    };

    WebServer::WebServer(WebRuntime runtime) : mImpl(std::make_unique<Impl>(std::move(runtime))) {}

    WebServer::~WebServer() {
        this->stop();
    }

    bool WebServer::start() {
        if (this->mImpl->running.load(std::memory_order_acquire))
            return true;

        const Config::C_Web& options = this->mImpl->runtime.config.ServerConfig.Plugins.Web;
        auto logger = WebPlugin::getShared()->getLogger();
        static_cast<void>(collectWebServerStatus(
            static_cast<long long>(this->mImpl->runtime.config.ServerConfig.DatabaseSync.NodeId),
            0,
            0,
            this->mImpl->runtime.config.ServerConfig.DatabaseSync.Enabled
        ));

        try {
            this->mImpl->assets.load(this->mImpl->runtime.webRoot);
            this->mImpl->runtime.assets = &this->mImpl->assets;

            oatpp::json::ObjectMapper::SerializerConfig serializerConfig;
            serializerConfig.mapper.includeNullFields = false;
            oatpp::json::ObjectMapper::DeserializerConfig deserializerConfig;
            deserializerConfig.mapper.allowUnknownFields = false;
            this->mImpl->mapper = std::make_shared<oatpp::json::ObjectMapper>(serializerConfig, deserializerConfig);

            int processorThreads = std::max(1, options.ProcessorThreads);
            int ioThreads = std::max(1, options.IoThreads);
            this->mImpl->executor = std::make_shared<oatpp::async::Executor>(processorThreads, ioThreads, 1);

            if (this->mImpl->runtime.hub)
                this->mImpl->runtime.hub->attach(this->mImpl->executor);

            this->mImpl->router = oatpp::web::server::HttpRouter::createShared();
            this->mImpl->controllers = createWebControllers(this->mImpl->runtime, this->mImpl->mapper);
            for (const auto& controller : this->mImpl->controllers)
                this->mImpl->router->addController(controller);

            this->mImpl->httpHandler = std::make_shared<WebServerDetail::WebHttpConnectionHandler>(
                this->mImpl->router, this->mImpl->executor, static_cast<std::size_t>(std::max(1, options.MaxConnections))
            );
            this->mImpl->httpHandler->setErrorHandler(std::make_shared<WebServerDetail::WebErrorHandler>(this->mImpl->mapper));
            this->mImpl->httpHandler->addRequestInterceptor(std::make_shared<WebServerDetail::WebRequestInterceptor>(this->mImpl->runtime, this->mImpl->mapper));
            this->mImpl->httpHandler->addResponseInterceptor(std::make_shared<WebServerDetail::WebResponseInterceptor>(this->mImpl->runtime));

            if (this->mImpl->runtime.hub)
                this->mImpl->wsHandler = this->mImpl->runtime.hub->createHandler();

            oatpp::network::Address address(
                options.ListenAddress.empty() ? "127.0.0.1" : options.ListenAddress.c_str(),
                static_cast<v_uint16>(std::clamp(options.ListenPort, 1, 65535)),
                oatpp::network::Address::IP_4
            );
            this->mImpl->provider = oatpp::network::tcp::server::ConnectionProvider::createShared(address, true);
            this->mImpl->server = std::make_shared<oatpp::network::Server>(this->mImpl->provider, this->mImpl->httpHandler);

            this->mImpl->running.store(true, std::memory_order_release);
            this->mImpl->acceptThread = std::jthread([this]() -> void {
                try {
                    this->mImpl->server->run();
                } catch (...) {
                }
            });

            if (logger)
                logger->info("Web console listening on {}:{}", options.ListenAddress, options.ListenPort);

            return true;
        } catch (...) {
            if (logger)
                logger->error("Failed to start web console on {}:{}", options.ListenAddress, options.ListenPort);
            this->mImpl->resetRuntime();
            return false;
        }
    }

    void WebServer::stop() {
        if (!this->mImpl->running.exchange(false, std::memory_order_acq_rel))
            return;

        if (this->mImpl->server)
            this->mImpl->server->stop();
        if (this->mImpl->provider)
            this->mImpl->provider->stop();
        if (this->mImpl->acceptThread.joinable())
            this->mImpl->acceptThread.join();

        if (this->mImpl->runtime.hub)
            this->mImpl->runtime.hub->closeAll();

        if (this->mImpl->httpHandler)
            this->mImpl->httpHandler->stop();
        if (this->mImpl->wsHandler)
            this->mImpl->wsHandler->stop();

        if (this->mImpl->executor) {
            this->mImpl->executor->stop();
            this->mImpl->executor->join();
        }

        this->mImpl->resetRuntime();
    }

    bool WebServer::isRunning() const {
        return this->mImpl->running.load(std::memory_order_acquire);
    }

    observer<const WebAssetStore> WebServer::assets() const {
        return &this->mImpl->assets;
    }

    std::string WebServer::clientIp(const std::shared_ptr<oatpp::web::protocol::http::incoming::Request>& request, const Config::C_Web& options) {
        std::string peer;
        if (request && request->getConnection()) {
            auto& properties = request->getConnection()->getInputStreamContext().getProperties();
            peer = WebDetail::toStd(properties.get("peer_address"));
        }

        auto isTrusted = [&options](const std::string& ip) -> bool {
            return std::find(options.TrustedProxies.begin(), options.TrustedProxies.end(), ip) != options.TrustedProxies.end();
        };

        if (!peer.empty() && isTrusted(peer) && request) {
            std::string forwarded = WebDetail::toStd(request->getHeader("X-Forwarded-For"));
            if (!forwarded.empty()) {
                std::vector<std::string> parts;
                size_t start = 0;
                while (start <= forwarded.size()) {
                    size_t comma = forwarded.find(',', start);
                    if (comma == std::string::npos)
                        comma = forwarded.size();
                    std::string part = WebDetail::trim(forwarded.substr(start, comma - start));
                    if (!part.empty())
                        parts.push_back(part);
                    if (comma == forwarded.size())
                        break;
                    start = comma + 1;
                }

                for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
                    if (!isTrusted(*it))
                        return *it;
                }
                if (!parts.empty())
                    return parts.front();
            }
        }

        return peer.empty() ? std::string("unknown") : peer;
    }

    bool WebServer::validHost(const std::string& host) {
        if (host.empty() || host.size() > 255)
            return false;

        auto isAlpha = [](char c) -> bool {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        };
        auto isDigit = [](char c) -> bool {
            return c >= '0' && c <= '9';
        };
        auto isHex = [&isDigit](char c) -> bool {
            return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        };

        std::size_t position = 0;
        if (host.front() == '[') {
            std::size_t close = host.find(']');
            if (close == std::string::npos || close == 1)
                return false;
            for (std::size_t i = 1; i < close; ++i) {
                char c = host[i];
                if (!isHex(c) && c != ':' && c != '.')
                    return false;
            }
            position = close + 1;
        } else {
            std::size_t colon = host.find(':');
            std::size_t end = colon == std::string::npos ? host.size() : colon;
            if (end == 0)
                return false;
            for (std::size_t i = 0; i < end; ++i) {
                char c = host[i];
                if (!isAlpha(c) && !isDigit(c) && c != '.' && c != '-')
                    return false;
            }
            if (colon == std::string::npos)
                return true;
            position = colon;
        }

        if (position == host.size())
            return true;
        if (host[position] != ':' || position + 1 == host.size() || host.size() - position - 1 > 5)
            return false;

        int port = 0;
        for (std::size_t i = position + 1; i < host.size(); ++i) {
            if (!isDigit(host[i]))
                return false;
            port = port * 10 + (host[i] - '0');
        }
        return port >= 1 && port <= 65535;
    }

    std::string WebServer::originHost(const std::string& origin) {
        std::string_view value(origin);
        std::size_t schemeEnd = value.find("://");
        if (schemeEnd == std::string_view::npos)
            return {};

        std::string scheme = WebDetail::toLower(value.substr(0, schemeEnd));
        if (scheme != "http" && scheme != "https")
            return {};

        value.remove_prefix(schemeEnd + 3);
        std::size_t slash = value.find('/');
        if (slash != std::string_view::npos)
            value = value.substr(0, slash);

        std::string host = WebDetail::toLower(value);
        if (host.empty() || !validHost(host))
            return {};

        if (scheme == "http" && host.ends_with(":80"))
            host.resize(host.size() - 3);
        else if (scheme == "https" && host.ends_with(":443"))
            host.resize(host.size() - 4);

        return host;
    }

    bool WebServer::originMatchesHost(const std::string& origin, const std::string& expectedHost) {
        std::string originValue = originHost(origin);
        if (originValue.empty())
            return false;

        std::string expected = expectedHost;
        if (expected.find("://") != std::string::npos) {
            expected = originHost(expected);
        } else {
            expected = WebDetail::toLower(WebDetail::trim(expected));
            if (origin.starts_with("http://") && expected.ends_with(":80"))
                expected.resize(expected.size() - 3);
            else if (origin.starts_with("https://") && expected.ends_with(":443"))
                expected.resize(expected.size() - 4);
        }

        return originValue == expected;
    }

    bool WebServer::originAllowed(const std::string& origin, const std::string& hostHeader, const std::string& publicUrl) {
        if (origin.empty())
            return false;
        std::string expected = publicUrl.empty() ? originHost("http://" + hostHeader) : originHost(publicUrl);
        return originMatchesHost(origin, expected);
    }

    std::string WebServer::cspHost(const std::string& publicUrl, const std::string& hostHeader) {
        std::string host = publicUrl.empty() ? WebDetail::toLower(hostHeader) : originHost(publicUrl);
        if (host.empty() || !validHost(host))
            return {};
        return host;
    }
}
