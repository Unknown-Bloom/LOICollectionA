#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "LOICollectionA/ConfigPlugin.h"
#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/base/Ownership.h"

#include "LOICollectionA/include/server/Plugins/PlayerDelivery.h"

namespace oatpp::web::protocol::http::incoming {
    class Request;
}

namespace LOICollection::server::Plugins {
    class WebStore;
    class WebAuth;
    class WebHub;
    class WebDispatch;
    class WebPlugin;

    class WebRateLimiter {
    public:
        using Clock = std::chrono::steady_clock;

        explicit WebRateLimiter(std::size_t maxEntries = 1024);

        ~WebRateLimiter();

        LOICOLLECTION_A_NDAPI bool allow(const std::string& scope, const std::string& key, double capacity, double refillPerSecond, double cost = 1.0);

        LOICOLLECTION_A_NDAPI bool allowAt(const std::string& scope, const std::string& key, double capacity, double refillPerSecond, double cost, Clock::time_point now);

        LOICOLLECTION_A_API void clear();

        LOICOLLECTION_A_NDAPI std::size_t size() const;

    private:
        struct Bucket {
            double tokens = 0.0;
            Clock::time_point last;
        };

        struct Entry {
            Bucket bucket;
            std::list<std::string>::iterator position;
        };

        std::size_t mMaxEntries;
        mutable std::mutex mMutex;
        std::list<std::string> mOrder;
        std::unordered_map<std::string, Entry> mEntries;
    };

    struct WebAsset {
        std::string body;
        std::string contentType;
        std::string etag;
    };

    class WebAssetStore {
    public:
        LOICOLLECTION_A_API void load(const std::filesystem::path& root);

        LOICOLLECTION_A_NDAPI observer<const WebAsset> find(const std::string& path) const;

        LOICOLLECTION_A_NDAPI std::size_t size() const;

    private:
        std::unordered_map<std::string, WebAsset> mAssets;
    };

    struct WebRuntime {
        std::shared_ptr<WebStore> store;
        std::shared_ptr<WebAuth> auth;
        std::shared_ptr<WebHub> hub;
        std::shared_ptr<WebDispatch> dispatch;
        std::shared_ptr<WebRateLimiter> limiter;
        std::shared_ptr<PlayerDeliveryStore> delivery;
        observer<WebPlugin> plugin = nullptr;
        observer<const WebAssetStore> assets = nullptr;
        Config::C_Config config;
        std::filesystem::path webRoot;
    };

    class WebServer {
    public:
        static constexpr std::size_t maxBodyBytes = 64 * 1024;

        explicit WebServer(WebRuntime runtime);

        ~WebServer();

        WebServer(WebServer const&) = delete;
        WebServer(WebServer&&) = delete;
        WebServer& operator=(WebServer const&) = delete;
        WebServer& operator=(WebServer&&) = delete;

    public:
        LOICOLLECTION_A_NDAPI bool start();

        LOICOLLECTION_A_API void stop();

        LOICOLLECTION_A_NDAPI bool isRunning() const;

        LOICOLLECTION_A_NDAPI observer<const WebAssetStore> assets() const;

        LOICOLLECTION_A_NDAPI static std::string clientIp(const std::shared_ptr<oatpp::web::protocol::http::incoming::Request>& request, const Config::C_Web& options);

        LOICOLLECTION_A_NDAPI static bool validHost(const std::string& host);

        LOICOLLECTION_A_NDAPI static std::string originHost(const std::string& origin);

        LOICOLLECTION_A_NDAPI static bool originMatchesHost(const std::string& origin, const std::string& expectedHost);

        LOICOLLECTION_A_NDAPI static bool originAllowed(const std::string& origin, const std::string& hostHeader, const std::string& publicUrl);

        LOICOLLECTION_A_NDAPI static std::string cspHost(const std::string& publicUrl, const std::string& hostHeader);

    private:
        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
