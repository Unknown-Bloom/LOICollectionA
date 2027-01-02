#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <sodium.h>

#include <ll/api/Expected.h>
#include <ll/api/io/Logger.h>

#include "LOICollectionA/utils/core/Sha256.h"

#include "LOICollectionA/ConfigPlugin.h"

#include "LOICollectionA/modules/server/Plugins/web/WebStore.h"
#include "LOICollectionA/modules/server/Plugins/web/WebAuth.h"

namespace LOICollection::server::Plugins {
    namespace WebAuthDetail {
        constexpr const char* kBindAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
        constexpr const char* kBase64UrlAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

        void ensureSodium() {
            static bool initialized = []() -> bool {
                return sodium_init() >= 0;
            }();
            static_cast<void>(initialized);
        }

        std::optional<std::vector<std::uint32_t>> decodeUtf8(const std::string& text) {
            std::vector<std::uint32_t> codepoints;
            codepoints.reserve(text.size());

            size_t index = 0;
            while (index < text.size()) {
                unsigned char lead = static_cast<unsigned char>(text[index]);
                std::uint32_t codepoint = 0;
                size_t length = 0;

                if (lead < 0x80) {
                    codepoint = lead;
                    length = 1;
                } else if ((lead & 0xE0) == 0xC0) {
                    codepoint = lead & 0x1F;
                    length = 2;
                } else if ((lead & 0xF0) == 0xE0) {
                    codepoint = lead & 0x0F;
                    length = 3;
                } else if ((lead & 0xF8) == 0xF0) {
                    codepoint = lead & 0x07;
                    length = 4;
                } else {
                    return std::nullopt;
                }

                if (index + length > text.size())
                    return std::nullopt;

                for (size_t offset = 1; offset < length; ++offset) {
                    unsigned char next = static_cast<unsigned char>(text[index + offset]);
                    if ((next & 0xC0) != 0x80)
                        return std::nullopt;
                    codepoint = (codepoint << 6) | (next & 0x3F);
                }

                if ((length == 2 && codepoint < 0x80)
                    || (length == 3 && codepoint < 0x800)
                    || (length == 4 && codepoint < 0x10000)
                    || codepoint > 0x10FFFF
                    || (codepoint >= 0xD800 && codepoint <= 0xDFFF))
                    return std::nullopt;

                codepoints.push_back(codepoint);
                index += length;
            }

            return codepoints;
        }

        bool isControl(std::uint32_t codepoint) {
            return codepoint < 0x20 || codepoint == 0x7F || (codepoint >= 0x80 && codepoint <= 0x9F);
        }

        bool isSpace(std::uint32_t codepoint) {
            return codepoint == 0x20 || codepoint == 0x09 || codepoint == 0x0A || codepoint == 0x0D || codepoint == 0x0B || codepoint == 0x0C;
        }

        void appendUtf8(std::string& out, std::uint32_t codepoint) {
            if (codepoint < 0x80) {
                out.push_back(static_cast<char>(codepoint));
            } else if (codepoint < 0x800) {
                out.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
                out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
            } else if (codepoint < 0x10000) {
                out.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
                out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
            } else {
                out.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
                out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
            }
        }

        bool isUrlTokenChar(char c, bool allowDashUnderscore) {
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
                return true;
            return allowDashUnderscore && (c == '-' || c == '_');
        }

        std::string trim(const std::string& text) {
            size_t start = 0;
            size_t end = text.size();
            while (start < end && (text[start] == ' ' || text[start] == '\t' || text[start] == '\r' || text[start] == '\n'))
                ++start;
            while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' || text[end - 1] == '\n'))
                --end;
            return text.substr(start, end - start);
        }
    }

    struct WebAuth::Impl {
        observer<WebStore> store = nullptr;
        Config::C_Web options;
        std::shared_ptr<ll::io::Logger> logger;

        Impl(observer<WebStore> store_, const Config::C_Web& options_, std::shared_ptr<ll::io::Logger> logger_)
            : store(store_), options(options_), logger(std::move(logger_)) {}
    };

    WebAuth::WebAuth(observer<WebStore> store, const Config::C_Web& options, std::shared_ptr<ll::io::Logger> logger)
        : mImpl(std::make_unique<Impl>(store, options, std::move(logger))) {}

    WebAuth::~WebAuth() = default;

    std::error_code WebAuth::makeErrorCode(WebAuthErrorCode e) {
        static WebAuthErrorCategory cat;
        return std::error_code{ static_cast<int>(e), cat };
    }

    std::string WebAuth::generateBindCode() {
        WebAuthDetail::ensureSodium();

        std::string code;
        code.reserve(6);
        for (int i = 0; i < 6; ++i)
            code.push_back(WebAuthDetail::kBindAlphabet[randombytes_uniform(32)]);

        return code;
    }

    std::string WebAuth::generateToken() {
        WebAuthDetail::ensureSodium();

        unsigned char bytes[32];
        randombytes_buf(bytes, sizeof(bytes));

        std::string token;
        token.reserve(43);

        size_t index = 0;
        while (index + 3 <= sizeof(bytes)) {
            std::uint32_t chunk = (static_cast<std::uint32_t>(bytes[index]) << 16)
                | (static_cast<std::uint32_t>(bytes[index + 1]) << 8)
                | static_cast<std::uint32_t>(bytes[index + 2]);
            token.push_back(WebAuthDetail::kBase64UrlAlphabet[(chunk >> 18) & 0x3F]);
            token.push_back(WebAuthDetail::kBase64UrlAlphabet[(chunk >> 12) & 0x3F]);
            token.push_back(WebAuthDetail::kBase64UrlAlphabet[(chunk >> 6) & 0x3F]);
            token.push_back(WebAuthDetail::kBase64UrlAlphabet[chunk & 0x3F]);
            index += 3;
        }

        std::uint32_t tail = (static_cast<std::uint32_t>(bytes[30]) << 16)
            | (static_cast<std::uint32_t>(bytes[31]) << 8);
        token.push_back(WebAuthDetail::kBase64UrlAlphabet[(tail >> 18) & 0x3F]);
        token.push_back(WebAuthDetail::kBase64UrlAlphabet[(tail >> 12) & 0x3F]);
        token.push_back(WebAuthDetail::kBase64UrlAlphabet[(tail >> 6) & 0x3F]);

        return token;
    }

    std::string WebAuth::hashSecret(const std::string& secret) {
        return LOICollection::utils::Sha256::toHex(LOICollection::utils::Sha256::compute(secret));
    }

    std::string WebAuth::normalizeCode(const std::string& code) {
        std::string result = WebAuthDetail::trim(code);
        for (char& c : result) {
            if (c >= 'a' && c <= 'z')
                c = static_cast<char>(c - 'a' + 'A');
        }
        return result;
    }

    bool WebAuth::isValidBindCode(const std::string& code) {
        if (code.size() != 6)
            return false;

        for (char c : code) {
            if (std::string_view(WebAuthDetail::kBindAlphabet).find(c) == std::string_view::npos)
                return false;
        }
        return true;
    }

    bool WebAuth::isValidPlayerName(const std::string& name) {
        auto codepoints = WebAuthDetail::decodeUtf8(name);
        if (!codepoints.has_value())
            return false;

        const auto& points = codepoints.value();
        if (points.empty() || points.size() > 32)
            return false;

        if (WebAuthDetail::isSpace(points.front()) || WebAuthDetail::isSpace(points.back()))
            return false;

        for (std::uint32_t codepoint : points) {
            if (WebAuthDetail::isControl(codepoint))
                return false;
        }

        return true;
    }

    bool WebAuth::isValidListingId(const std::string& id) {
        if (id.empty() || id.size() > 64)
            return false;

        return std::all_of(id.begin(), id.end(), [](char c) -> bool {
            return WebAuthDetail::isUrlTokenChar(c, true);
        });
    }

    bool WebAuth::isValidIdempotencyKey(const std::string& key) {
        if (key.size() < 8 || key.size() > 64)
            return false;

        return std::all_of(key.begin(), key.end(), [](char c) -> bool {
            return WebAuthDetail::isUrlTokenChar(c, true);
        });
    }

    bool WebAuth::isValidAmount(long long amount) {
        return amount >= 1 && amount <= 999999999LL;
    }

    std::string WebAuth::sanitizeText(const std::string& text, int maxCodepoints) {
        auto codepoints = WebAuthDetail::decodeUtf8(text);
        if (!codepoints.has_value())
            return {};

        std::string result;
        result.reserve(text.size());

        int count = 0;
        for (std::uint32_t codepoint : codepoints.value()) {
            if (maxCodepoints > 0 && count >= maxCodepoints)
                break;
            if (WebAuthDetail::isControl(codepoint))
                continue;

            WebAuthDetail::appendUtf8(result, codepoint);
            ++count;
        }

        return result;
    }

    std::string WebAuth::cookieValue(const std::string& cookieHeader, const std::string& name) {
        size_t position = 0;
        while (position < cookieHeader.size()) {
            size_t end = cookieHeader.find(';', position);
            if (end == std::string::npos)
                end = cookieHeader.size();

            std::string part = WebAuthDetail::trim(cookieHeader.substr(position, end - position));
            size_t equals = part.find('=');
            if (equals != std::string::npos && part.substr(0, equals) == name)
                return part.substr(equals + 1);

            position = end + 1;
        }

        return {};
    }

    std::string WebAuth::sessionCookie(const std::string& token, int maxAgeSeconds, bool secure) {
        std::string cookie = "loi_session=" + token + "; HttpOnly; SameSite=Strict; Path=/; Max-Age=" + std::to_string(std::max(0, maxAgeSeconds));
        if (secure)
            cookie += "; Secure";
        return cookie;
    }

    ll::Expected<WebAuth::BindResult> WebAuth::bind(const std::string& code, long long now) {
        if (!this->mImpl->store)
            return ll::makeErrorCodeError(makeErrorCode(WebAuthErrorCode::Invalid));

        WebAuthDetail::ensureSodium();

        std::string normalized = normalizeCode(code);
        if (!isValidBindCode(normalized))
            return ll::makeErrorCodeError(makeErrorCode(WebAuthErrorCode::Invalid));

        std::string codeHash = hashSecret(normalized);

        auto stored = this->mImpl->store->getBindCode(codeHash);
        if (!stored.has_value())
            return ll::Unexpected(stored.error());
        if (!stored->has_value())
            return ll::makeErrorCodeError(makeErrorCode(WebAuthErrorCode::Unauthorized));

        WebBindCode record = stored.value().value();
        if (record.expireAt > 0 && record.expireAt <= now) {
            static_cast<void>(this->mImpl->store->deleteBindCode(codeHash));
            return ll::makeErrorCodeError(makeErrorCode(WebAuthErrorCode::Unauthorized));
        }

        if (this->mImpl->options.BindCodeMaxAttempts > 0 && record.attempts >= this->mImpl->options.BindCodeMaxAttempts) {
            static_cast<void>(this->mImpl->store->deleteBindCode(codeHash));
            return ll::makeErrorCodeError(makeErrorCode(WebAuthErrorCode::Unauthorized));
        }

        bool matches = record.codeHash.size() == codeHash.size()
            && sodium_memcmp(record.codeHash.data(), codeHash.data(), codeHash.size()) == 0;
        if (!matches) {
            static_cast<void>(this->mImpl->store->incrementBindAttempt(codeHash, this->mImpl->options.BindCodeMaxAttempts));
            return ll::makeErrorCodeError(makeErrorCode(WebAuthErrorCode::Unauthorized));
        }

        auto removed = this->mImpl->store->deleteBindCode(codeHash);
        if (!removed.has_value())
            return ll::Unexpected(removed.error());

        std::string token = generateToken();
        WebSession session;
        session.tokenHash = hashSecret(token);
        session.uuid = record.uuid;
        session.name = record.name;
        session.createdAt = now;
        session.expireAt = now + static_cast<long long>(std::max(1, this->mImpl->options.SessionTtlHours)) * 3600LL;
        session.lastSeenAt = now;

        auto evicted = this->mImpl->store->createSession(session, this->mImpl->options.MaxSessionsPerPlayer);
        if (!evicted.has_value())
            return ll::Unexpected(evicted.error());

        return BindResult{ token, session, evicted.value() };
    }

    ll::Expected<WebSession> WebAuth::authenticate(const std::string& token, long long now) {
        if (!this->mImpl->store || token.empty())
            return ll::makeErrorCodeError(makeErrorCode(WebAuthErrorCode::Unauthorized));

        std::string tokenHash = hashSecret(token);
        auto stored = this->mImpl->store->getSession(tokenHash);
        if (!stored.has_value())
            return ll::Unexpected(stored.error());
        if (!stored->has_value())
            return ll::makeErrorCodeError(makeErrorCode(WebAuthErrorCode::Unauthorized));

        WebSession session = stored.value().value();
        if (session.expireAt > 0 && session.expireAt <= now) {
            static_cast<void>(this->mImpl->store->deleteSession(tokenHash));
            return ll::makeErrorCodeError(makeErrorCode(WebAuthErrorCode::Unauthorized));
        }

        if (now - session.lastSeenAt >= 300) {
            auto touched = this->mImpl->store->touchSession(tokenHash, now);
            if (!touched.has_value())
                return ll::Unexpected(touched.error());
            session.lastSeenAt = now;
        }

        return session;
    }

    ll::Expected<void> WebAuth::logout(const std::string& token) {
        if (!this->mImpl->store || token.empty())
            return {};

        return this->mImpl->store->deleteSession(hashSecret(token));
    }
}
