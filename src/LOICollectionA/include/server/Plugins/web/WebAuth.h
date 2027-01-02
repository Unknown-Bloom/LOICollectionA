#pragma once

#include <memory>
#include <string>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/base/Ownership.h"

#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

namespace ll::io {
    class Logger;
}

namespace Config {
    struct C_Web;
}

namespace LOICollection::server::Plugins {
    class WebStore;

    enum class WebAuthErrorCode : int {
        Invalid = 1,
        Unauthorized = 2,
        NotFound = 3,
        Locked = 4
    };

    struct WebAuthErrorCategory : std::error_category {
        [[nodiscard]] const char* name() const noexcept override {
            return "WebAuthError";
        }

        [[nodiscard]] std::string message(int ev) const override {
            switch (static_cast<WebAuthErrorCode>(ev)) {
                case WebAuthErrorCode::Invalid: return "Invalid argument";
                case WebAuthErrorCode::Unauthorized: return "Unauthorized";
                case WebAuthErrorCode::NotFound: return "Not found";
                case WebAuthErrorCode::Locked: return "Too many attempts";
                default:
                    return "Unknown";
            }
        }
    };

    class WebAuth {
    public:
        struct BindResult {
            std::string token;
            WebSession session;
            std::vector<std::string> evicted;
        };

        WebAuth(observer<WebStore> store, const Config::C_Web& options, std::shared_ptr<ll::io::Logger> logger);

        ~WebAuth();

        WebAuth(WebAuth const&) = delete;
        WebAuth(WebAuth&&) = delete;
        WebAuth& operator=(WebAuth const&) = delete;
        WebAuth& operator=(WebAuth&&) = delete;

    public:
        LOICOLLECTION_A_NDAPI static std::error_code makeErrorCode(WebAuthErrorCode e);

        LOICOLLECTION_A_NDAPI static std::string generateBindCode();

        LOICOLLECTION_A_NDAPI static std::string generateToken();

        LOICOLLECTION_A_NDAPI static std::string hashSecret(const std::string& secret);

        LOICOLLECTION_A_NDAPI static std::string normalizeCode(const std::string& code);

        LOICOLLECTION_A_NDAPI static bool isValidBindCode(const std::string& code);

        LOICOLLECTION_A_NDAPI static bool isValidPlayerName(const std::string& name);

        LOICOLLECTION_A_NDAPI static bool isValidListingId(const std::string& id);

        LOICOLLECTION_A_NDAPI static bool isValidIdempotencyKey(const std::string& key);

        LOICOLLECTION_A_NDAPI static bool isValidAmount(long long amount);

        LOICOLLECTION_A_NDAPI static std::string sanitizeText(const std::string& text, int maxCodepoints);

        LOICOLLECTION_A_NDAPI static std::string cookieValue(const std::string& cookieHeader, const std::string& name);

        LOICOLLECTION_A_NDAPI static std::string sessionCookie(const std::string& token, int maxAgeSeconds, bool secure);

        LOICOLLECTION_A_NDAPI ll::Expected<BindResult> bind(const std::string& code, const std::string& clientKey, long long now);

        LOICOLLECTION_A_NDAPI ll::Expected<WebSession> authenticate(const std::string& token, long long now);

        LOICOLLECTION_A_NDAPI ll::Expected<void> logout(const std::string& token);

    private:
        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
