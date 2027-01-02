#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <ll/api/io/Logger.h>

#include <oatpp/core/data/stream/BufferStream.hpp>
#include <oatpp/core/data/share/MemoryLabel.hpp>
#include <oatpp/core/macro/codegen.hpp>
#include <oatpp/network/Address.hpp>
#include <oatpp/network/Server.hpp>
#include <oatpp/network/tcp/server/ConnectionProvider.hpp>
#include <oatpp/parser/json/mapping/ObjectMapper.hpp>
#include <oatpp/web/protocol/http/incoming/Request.hpp>
#include <oatpp/web/protocol/http/outgoing/ResponseFactory.hpp>
#include <oatpp/web/server/AsyncHttpConnectionHandler.hpp>
#include <oatpp/web/server/HttpRouter.hpp>
#include <oatpp/web/server/api/ApiController.hpp>
#include <oatpp/web/server/handler/ErrorHandler.hpp>
#include <oatpp/web/server/interceptor/RequestInterceptor.hpp>
#include <oatpp/web/server/interceptor/ResponseInterceptor.hpp>
#include <oatpp-websocket/AsyncConnectionHandler.hpp>

#include "LOICollectionA/utils/core/Sha256.h"

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"

#include "LOICollectionA/include/server/Plugins/web/WebAuth.h"
#include "LOICollectionA/include/server/Plugins/web/WebController.h"
#include "LOICollectionA/include/server/Plugins/web/WebDispatch.h"
#include "LOICollectionA/include/server/Plugins/web/WebDto.h"
#include "LOICollectionA/include/server/Plugins/web/WebHub.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"
#include "LOICollectionA/include/server/Plugins/web/WebStatus.h"
#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

namespace LOICollection::server::Plugins {
    namespace WebServerDetail {
        std::string toLower(std::string text) {
            for (char& c : text) {
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
            }
            return text;
        }

        std::string trim(std::string text) {
            size_t start = 0;
            size_t end = text.size();
            while (start < end && (text[start] == ' ' || text[start] == '\t' || text[start] == '\r' || text[start] == '\n'))
                ++start;
            while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' || text[end - 1] == '\n'))
                --end;
            return text.substr(start, end - start);
        }

        std::string toStd(const oatpp::String& value) {
            if (!value)
                return {};
            return std::string(value->data(), value->size());
        }

        bool parseContentLength(const std::string& value, long long& length) {
            if (value.empty())
                return false;

            auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), length);
            return ec == std::errc() && ptr == value.data() + value.size() && length >= 0;
        }

        std::string contentTypeOf(const std::string& extension) {
            if (extension == ".html") return "text/html; charset=utf-8";
            if (extension == ".css") return "text/css; charset=utf-8";
            if (extension == ".js") return "text/javascript; charset=utf-8";
            if (extension == ".json") return "application/json; charset=utf-8";
            if (extension == ".svg") return "image/svg+xml";
            if (extension == ".png") return "image/png";
            if (extension == ".ico") return "image/x-icon";
            if (extension == ".webmanifest") return "application/manifest+json";
            return {};
        }

        bool allowedExtension(const std::string& extension) {
            return extension == ".html" || extension == ".css" || extension == ".js"
                || extension == ".json" || extension == ".svg" || extension == ".png"
                || extension == ".ico" || extension == ".webmanifest";
        }

        std::shared_ptr<oatpp::web::protocol::http::outgoing::Response> makeErrorResponse(
            const std::shared_ptr<oatpp::parser::json::mapping::ObjectMapper>& mapper,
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
    }

    WebRateLimiter::WebRateLimiter(std::size_t maxEntries) : mMaxEntries(maxEntries > 0 ? maxEntries : 1024) {}

    WebRateLimiter::~WebRateLimiter() = default;

    bool WebRateLimiter::allow(const std::string& scope, const std::string& key, double capacity, double refillPerSecond, double cost) {
        return this->allowAt(scope, key, capacity, refillPerSecond, cost, Clock::now());
    }

    bool WebRateLimiter::allowAt(const std::string& scope, const std::string& key, double capacity, double refillPerSecond, double cost, Clock::time_point now) {
        std::string fullKey = scope + ":" + key;
        std::lock_guard lock(this->mMutex);

        auto it = this->mEntries.find(fullKey);
        if (it == this->mEntries.end()) {
            if (this->mEntries.size() >= this->mMaxEntries) {
                if (!this->mOrder.empty()) {
                    std::string oldest = std::move(this->mOrder.back());
                    this->mOrder.pop_back();
                    this->mEntries.erase(oldest);
                }
            }

            Bucket bucket;
            bucket.tokens = capacity;
            bucket.last = now;

            this->mOrder.push_front(fullKey);
            auto inserted = this->mEntries.emplace(fullKey, Entry{ bucket, this->mOrder.begin() });
            it = inserted.first;
        } else {
            this->mOrder.splice(this->mOrder.begin(), this->mOrder, it->second.position);
            it->second.position = this->mOrder.begin();
        }

        auto& bucket = it->second.bucket;
        double elapsed = std::chrono::duration<double>(now - bucket.last).count();
        if (elapsed > 0.0) {
            bucket.tokens = std::min(capacity, bucket.tokens + elapsed * refillPerSecond);
            bucket.last = now;
        }

        if (bucket.tokens + 1e-9 < cost)
            return false;

        bucket.tokens -= cost;
        return true;
    }

    void WebRateLimiter::clear() {
        std::lock_guard lock(this->mMutex);
        this->mEntries.clear();
        this->mOrder.clear();
    }

    std::size_t WebRateLimiter::size() const {
        std::lock_guard lock(this->mMutex);
        return this->mEntries.size();
    }

    void WebAssetStore::load(const std::filesystem::path& root) {
        this->mAssets.clear();
        std::error_code ec;
        if (!std::filesystem::exists(root, ec) || !std::filesystem::is_directory(root, ec))
            return;

        std::filesystem::recursive_directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec);
        std::filesystem::recursive_directory_iterator end;
        for (; it != end; it.increment(ec)) {
            if (ec)
                break;

            const auto& entry = *it;
            std::error_code entryEc;
            if (entry.is_symlink(entryEc) || !entry.is_regular_file(entryEc))
                continue;

            std::string extension = entry.path().extension().string();
            std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) -> char {
                return static_cast<char>(std::tolower(c));
            });
            if (!WebServerDetail::allowedExtension(extension))
                continue;

            auto relative = std::filesystem::relative(entry.path(), root, entryEc);
            if (entryEc)
                continue;

            std::string url = "/" + relative.generic_string();
            std::ifstream stream(entry.path(), std::ios::binary);
            if (!stream)
                continue;

            std::string body((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
            if (body.size() > 512 * 1024)
                continue;

            WebAsset asset;
            asset.contentType = WebServerDetail::contentTypeOf(extension);
            asset.etag = "\"" + LOICollection::utils::Sha256::toHex(LOICollection::utils::Sha256::compute(body)) + "\"";
            asset.body = std::move(body);
            this->mAssets.emplace(std::move(url), std::move(asset));
        }
    }

    observer<const WebAsset> WebAssetStore::find(const std::string& path) const {
        auto it = this->mAssets.find(path);
        return it == this->mAssets.end() ? nullptr : &it->second;
    }

    std::size_t WebAssetStore::size() const {
        return this->mAssets.size();
    }

    namespace WebServerDetail {
        class WebHttpConnectionHandler final : public oatpp::web::server::AsyncHttpConnectionHandler {
        public:
            WebHttpConnectionHandler(
                const std::shared_ptr<oatpp::web::server::HttpRouter>& router,
                const std::shared_ptr<oatpp::async::Executor>& executor,
                std::size_t maxConnections
            ) : AsyncHttpConnectionHandler(router, executor), mMaxConnections(maxConnections) {}

            void handleConnection(const oatpp::provider::ResourceHandle<IOStream>& connection, const std::shared_ptr<const ParameterMap>& params) override {
                if (this->mMaxConnections > 0) {
                    auto active = this->mActive.fetch_add(1, std::memory_order_acq_rel);
                    if (active >= this->mMaxConnections) {
                        this->mActive.fetch_sub(1, std::memory_order_acq_rel);
                        if (connection.invalidator)
                            connection.invalidator->invalidate(connection.object);
                        return;
                    }
                } else {
                    this->mActive.fetch_add(1, std::memory_order_acq_rel);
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
            WebRequestInterceptor(WebRuntime runtime, std::shared_ptr<oatpp::parser::json::mapping::ObjectMapper> mapper)
                : mRuntime(std::move(runtime)), mMapper(std::move(mapper)) {}

            std::shared_ptr<OutgoingResponse> intercept(const std::shared_ptr<IncomingRequest>& request) override {
                std::string path = request->getStartingLine().path.std_str();
                if (path != "/api" && !path.starts_with("/api/"))
                    return nullptr;

                const Config::C_Web& options = this->mRuntime.config.ServerConfig.Plugins.Web;

                std::string host = WebServerDetail::toStd(request->getHeader("Host"));
                if (!WebServer::validHost(host))
                    return WebServerDetail::makeErrorResponse(this->mMapper, oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid Host header");

                std::string ip = WebServer::clientIp(request, options);
                if (this->mRuntime.limiter && !this->mRuntime.limiter->allow("api", ip, 120.0, 2.0))
                    return WebServerDetail::makeErrorResponse(this->mMapper, oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");

                std::string method = request->getStartingLine().method.std_str();
                bool write = method == "POST" || method == "DELETE" || method == "PUT" || method == "PATCH";
                if (write) {
                    if (request->getHeader("Transfer-Encoding"))
                        return WebServerDetail::makeErrorResponse(this->mMapper, oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Chunked request bodies are not supported");
                    if (request->getHeader("Content-Encoding"))
                        return WebServerDetail::makeErrorResponse(this->mMapper, oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Content encoding is not supported");

                    std::string contentLength = WebServerDetail::toStd(request->getHeader("Content-Length"));
                    if (!contentLength.empty()) {
                        long long length = 0;
                        if (!WebServerDetail::parseContentLength(WebServerDetail::trim(contentLength), length))
                            return WebServerDetail::makeErrorResponse(this->mMapper, oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid Content-Length");
                        if (length > static_cast<long long>(WebServer::maxBodyBytes))
                            return WebServerDetail::makeErrorResponse(this->mMapper, oatpp::web::protocol::http::Status::CODE_413, "payload_too_large", "Request body too large");
                    }

                    std::string client = WebServerDetail::toStd(request->getHeader("X-LOI-Client"));
                    if (WebServerDetail::toLower(client) != "web")
                        return WebServerDetail::makeErrorResponse(this->mMapper, oatpp::web::protocol::http::Status::CODE_403, "forbidden", "Missing client header");

                    std::string origin = WebServerDetail::toStd(request->getHeader("Origin"));
                    std::string expected = options.PublicUrl.empty()
                        ? WebServer::originHost("http://" + host)
                        : WebServer::originHost(options.PublicUrl);
                    if (origin.empty() || !WebServer::originMatchesHost(origin, expected))
                        return WebServerDetail::makeErrorResponse(this->mMapper, oatpp::web::protocol::http::Status::CODE_403, "forbidden", "Origin mismatch");
                }

                return nullptr;
            }

        private:
            WebRuntime mRuntime;
            std::shared_ptr<oatpp::parser::json::mapping::ObjectMapper> mMapper;
        };

        class WebResponseInterceptor final : public oatpp::web::server::interceptor::ResponseInterceptor {
        public:
            explicit WebResponseInterceptor(WebRuntime runtime) : mRuntime(std::move(runtime)) {}

            std::shared_ptr<OutgoingResponse> intercept(const std::shared_ptr<IncomingRequest>& request, const std::shared_ptr<OutgoingResponse>& response) override {
                const Config::C_Web& options = this->mRuntime.config.ServerConfig.Plugins.Web;
                std::string host = WebServer::cspHost(options.PublicUrl, WebServerDetail::toStd(request->getHeader("Host")));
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
            explicit WebErrorHandler(std::shared_ptr<oatpp::parser::json::mapping::ObjectMapper> mapper)
                : mMapper(std::move(mapper)) {}

            std::shared_ptr<oatpp::web::protocol::http::outgoing::Response> handleError(
                const oatpp::web::protocol::http::Status& status,
                const oatpp::String& message,
                const Headers&
            ) override {
                std::string code = WebServerDetail::statusToCode(status);
                std::string text = code == "internal_error" ? "Internal error" : WebServerDetail::toStd(message);
                if (text.empty())
                    text = code;
                return WebServerDetail::makeErrorResponse(this->mMapper, status, code, text);
            }

        private:
            std::shared_ptr<oatpp::parser::json::mapping::ObjectMapper> mMapper;
        };
    }

    struct WebServer::Impl {
        WebRuntime runtime;
        WebAssetStore assets;
        std::shared_ptr<oatpp::async::Executor> executor;
        std::shared_ptr<oatpp::parser::json::mapping::ObjectMapper> mapper;
        std::shared_ptr<oatpp::web::server::HttpRouter> router;
        std::shared_ptr<oatpp::web::server::api::ApiController> controller;
        std::shared_ptr<WebServerDetail::WebHttpConnectionHandler> httpHandler;
        std::shared_ptr<oatpp::websocket::AsyncConnectionHandler> wsHandler;
        std::shared_ptr<oatpp::network::tcp::server::ConnectionProvider> provider;
        std::shared_ptr<oatpp::network::Server> server;
        std::jthread acceptThread;
        std::atomic<bool> running{ false };

        explicit Impl(WebRuntime runtime_) : runtime(std::move(runtime_)) {}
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

            auto serializerConfig = oatpp::parser::json::mapping::Serializer::Config::createShared();
            serializerConfig->includeNullFields = false;
            auto deserializerConfig = oatpp::parser::json::mapping::Deserializer::Config::createShared();
            deserializerConfig->allowUnknownFields = false;
            this->mImpl->mapper = oatpp::parser::json::mapping::ObjectMapper::createShared(serializerConfig, deserializerConfig);

            int processorThreads = std::max(1, options.ProcessorThreads);
            int ioThreads = std::max(1, options.IoThreads);
            this->mImpl->executor = std::make_shared<oatpp::async::Executor>(processorThreads, ioThreads, 1);

            if (this->mImpl->runtime.hub)
                this->mImpl->runtime.hub->attach(this->mImpl->executor);

            this->mImpl->router = oatpp::web::server::HttpRouter::createShared();
            this->mImpl->controller = createWebController(this->mImpl->runtime, this->mImpl->mapper);
            this->mImpl->router->addController(this->mImpl->controller);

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
            this->mImpl->server.reset();
            this->mImpl->provider.reset();
            this->mImpl->wsHandler.reset();
            this->mImpl->httpHandler.reset();
            this->mImpl->controller.reset();
            this->mImpl->router.reset();
            this->mImpl->executor.reset();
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

        this->mImpl->server.reset();
        this->mImpl->provider.reset();
        this->mImpl->wsHandler.reset();
        this->mImpl->httpHandler.reset();
        this->mImpl->controller.reset();
        this->mImpl->router.reset();
        this->mImpl->executor.reset();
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
            peer = WebServerDetail::toStd(properties.get("peer_address"));
        }

        auto isTrusted = [&options](const std::string& ip) -> bool {
            return std::find(options.TrustedProxies.begin(), options.TrustedProxies.end(), ip) != options.TrustedProxies.end();
        };

        if (!peer.empty() && isTrusted(peer) && request) {
            std::string forwarded = WebServerDetail::toStd(request->getHeader("X-Forwarded-For"));
            if (!forwarded.empty()) {
                std::vector<std::string> parts;
                size_t start = 0;
                while (start <= forwarded.size()) {
                    size_t comma = forwarded.find(',', start);
                    if (comma == std::string::npos)
                        comma = forwarded.size();
                    std::string part = WebServerDetail::trim(forwarded.substr(start, comma - start));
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

        for (char c : host) {
            bool allowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
                || c == '.' || c == '-' || c == ':' || c == '[' || c == ']';
            if (!allowed)
                return false;
        }

        return true;
    }

    std::string WebServer::originHost(const std::string& origin) {
        size_t schemeEnd = origin.find("://");
        if (schemeEnd == std::string::npos)
            return {};

        std::string scheme = WebServerDetail::toLower(origin.substr(0, schemeEnd));
        if (scheme != "http" && scheme != "https")
            return {};

        std::string rest = origin.substr(schemeEnd + 3);
        size_t slash = rest.find('/');
        if (slash != std::string::npos)
            rest = rest.substr(0, slash);

        std::string host = WebServerDetail::toLower(rest);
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
            expected = WebServerDetail::toLower(WebServerDetail::trim(expected));
            if (origin.starts_with("http://") && expected.ends_with(":80"))
                expected.resize(expected.size() - 3);
            else if (origin.starts_with("https://") && expected.ends_with(":443"))
                expected.resize(expected.size() - 4);
        }

        return originValue == expected;
    }

    std::string WebServer::cspHost(const std::string& publicUrl, const std::string& hostHeader) {
        std::string host = publicUrl.empty() ? WebServerDetail::toLower(hostHeader) : originHost(publicUrl);
        if (host.empty() || !validHost(host))
            return {};
        return host;
    }
}
