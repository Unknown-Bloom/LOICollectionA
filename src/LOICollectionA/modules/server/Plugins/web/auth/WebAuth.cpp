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

#include "LOICollectionA/include/server/Plugins/web/WebStore.h"
#include "LOICollectionA/include/server/Plugins/web/WebAuth.h"

#include "LOICollectionA/include/server/Plugins/web/detail/WebText.h"

namespace LOICollection::server::Plugins {
    namespace WebAuthDetail {
        constexpr const char* kBindAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
        constexpr std::size_t kBindCodeLength = 10;
        constexpr long long kBindLockSeconds = 900;

        void ensureSodium() {
            static const bool ready = sodium_init() >= 0;
            static_cast<void>(ready);
        }

        bool nextCodepoint(std::string_view text, std::size_t& index, std::uint32_t& codepoint) {
            auto lead = static_cast<unsigned char>(text[index]);
            std::size_t length = 0;
            std::uint32_t value = 0;

            if (lead < 0x80) {
                value = lead;
                length = 1;
            } else if ((lead & 0xE0) == 0xC0) {
                value = lead & 0x1F;
                length = 2;
            } else if ((lead & 0xF0) == 0xE0) {
                value = lead & 0x0F;
                length = 3;
            } else if ((lead & 0xF8) == 0xF0) {
                value = lead & 0x07;
                length = 4;
            } else {
                return false;
            }

            if (index + length > text.size())
                return false;

            for (std::size_t offset = 1; offset < length; ++offset) {
                auto next = static_cast<unsigned char>(text[index + offset]);
                if ((next & 0xC0) != 0x80)
                    return false;
                value = (value << 6) | (next & 0x3F);
            }

            if ((length == 2 && value < 0x80)
                || (length == 3 && value < 0x800)
                || (length == 4 && value < 0x10000)
                || value > 0x10FFFF
                || (value >= 0xD800 && value <= 0xDFFF))
                return false;

            codepoint = value;
            index += length;
            return true;
        }

        bool isControl(std::uint32_t codepoint) {
            return codepoint < 0x20 || codepoint == 0x7F || (codepoint >= 0x80 && codepoint <= 0x9F);
        }

        bool isSpace(std::uint32_t codepoint) {
            return codepoint == 0x20 || codepoint == 0x09 || codepoint == 0x0A || codepoint == 0x0D || codepoint == 0x0B || codepoint == 0x0C;
        }

        bool isUrlTokenChar(char c, bool allowDashUnderscore) {
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
                return true;
            return allowDashUnderscore && (c == '-' || c == '_');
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

        unsigned char bytes[WebAuthDetail::kBindCodeLength];
        randombytes_buf(bytes, sizeof(bytes));

        std::string code;
        code.reserve(WebAuthDetail::kBindCodeLength);
        for (unsigned char byte : bytes)
            code.push_back(WebAuthDetail::kBindAlphabet[byte & 31]);

        return code;
    }

    std::string WebAuth::generateToken() {
        WebAuthDetail::ensureSodium();

        unsigned char bytes[32];
        randombytes_buf(bytes, sizeof(bytes));

        char encoded[sodium_base64_ENCODED_LEN(32, sodium_base64_VARIANT_URLSAFE_NO_PADDING)];
        sodium_bin2base64(encoded, sizeof(encoded), bytes, sizeof(bytes), sodium_base64_VARIANT_URLSAFE_NO_PADDING);
        return encoded;
    }

    std::string WebAuth::hashSecret(const std::string& secret) {
        return LOICollection::utils::Sha256::toHex(LOICollection::utils::Sha256::compute(secret));
    }

    std::string WebAuth::normalizeCode(const std::string& code) {
        std::string result = WebDetail::trim(code);
        for (char& c : result) {
            if (c >= 'a' && c <= 'z')
                c = static_cast<char>(c - 'a' + 'A');
        }
        return result;
    }

    bool WebAuth::isValidBindCode(const std::string& code) {
        if (code.size() != WebAuthDetail::kBindCodeLength)
            return false;

        for (char c : code) {
            if (std::string_view(WebAuthDetail::kBindAlphabet).find(c) == std::string_view::npos)
                return false;
        }
        return true;
    }

    bool WebAuth::isValidPlayerName(const std::string& name) {
        std::size_t index = 0;
        std::size_t count = 0;
        std::uint32_t first = 0;
        std::uint32_t last = 0;

        while (index < name.size()) {
            std::uint32_t codepoint = 0;
            if (!WebAuthDetail::nextCodepoint(name, index, codepoint))
                return false;
            if (WebAuthDetail::isControl(codepoint) || ++count > 32)
                return false;
            if (count == 1)
                first = codepoint;
            last = codepoint;
        }

        return count > 0 && !WebAuthDetail::isSpace(first) && !WebAuthDetail::isSpace(last);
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
        if (maxCodepoints <= 0)
            return {};

        std::string result;
        result.reserve(text.size());

        std::size_t index = 0;
        int count = 0;
        while (index < text.size()) {
            std::size_t start = index;
            std::uint32_t codepoint = 0;
            if (!WebAuthDetail::nextCodepoint(text, index, codepoint))
                return {};
            if (count >= maxCodepoints || WebAuthDetail::isControl(codepoint))
                continue;

            result.append(text, start, index - start);
            ++count;
        }

        return result;
    }

    std::string WebAuth::cookieValue(const std::string& cookieHeader, const std::string& name) {
        std::string_view header(cookieHeader);
        std::size_t position = 0;
        while (position < header.size()) {
            std::size_t end = header.find(';', position);
            if (end == std::string_view::npos)
                end = header.size();

            std::string_view part = WebDetail::trimView(header.substr(position, end - position));
            std::size_t equals = part.find('=');
            if (equals != std::string_view::npos && part.substr(0, equals) == name)
                return std::string(part.substr(equals + 1));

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

    ll::Expected<WebAuth::BindResult> WebAuth::bind(const std::string& code, const std::string& clientKey, long long now) {
        if (!this->mImpl->store)
            return ll::makeErrorCodeError(makeErrorCode(WebAuthErrorCode::Invalid));

        WebAuthDetail::ensureSodium();

        std::string attemptKey = clientKey.empty() ? std::string{} : "bind:" + hashSecret(clientKey);
        if (!attemptKey.empty()) {
            auto attempt = this->mImpl->store->getBindAttempt(attemptKey);
            if (!attempt.has_value())
                return ll::Unexpected(attempt.error());
            if (attempt->lockedUntil > now)
                return ll::makeErrorCodeError(makeErrorCode(WebAuthErrorCode::Locked));
        }

        auto recordFailure = [this, &attemptKey, now]() -> void {
            if (attemptKey.empty())
                return;

            auto stored = this->mImpl->store->getBindAttempt(attemptKey);
            if (!stored.has_value())
                return;

            WebBindAttempt attempt = stored.value();
            if (attempt.lockedUntil > 0 && attempt.lockedUntil <= now) {
                attempt.lockedUntil = 0;
                attempt.failures = 0;
            }

            ++attempt.failures;
            if (attempt.failures >= std::max(1, this->mImpl->options.BindCodeMaxAttempts)) {
                attempt.failures = 0;
                attempt.lockedUntil = now + WebAuthDetail::kBindLockSeconds;
            }
            attempt.updatedAt = now;
            static_cast<void>(this->mImpl->store->setBindAttempt(attempt));
        };

        std::string normalized = normalizeCode(code);
        if (!isValidBindCode(normalized))
            return ll::makeErrorCodeError(makeErrorCode(WebAuthErrorCode::Invalid));

        std::string codeHash = hashSecret(normalized);

        auto stored = this->mImpl->store->getBindCode(codeHash);
        if (!stored.has_value())
            return ll::Unexpected(stored.error());
        if (!stored->has_value()) {
            recordFailure();
            return ll::makeErrorCodeError(makeErrorCode(WebAuthErrorCode::Unauthorized));
        }

        WebBindCode record = stored.value().value();
        if (record.expireAt > 0 && record.expireAt <= now) {
            static_cast<void>(this->mImpl->store->deleteBindCode(codeHash));
            recordFailure();
            return ll::makeErrorCodeError(makeErrorCode(WebAuthErrorCode::Unauthorized));
        }

        auto removed = this->mImpl->store->deleteBindCode(codeHash);
        if (!removed.has_value())
            return ll::Unexpected(removed.error());

        if (!attemptKey.empty())
            static_cast<void>(this->mImpl->store->clearBindAttempt(attemptKey));

        std::string token = generateToken();
        WebSession session;
        session.tokenHash = hashSecret(token);
        session.uuid = record.uuid;
        session.name = record.name;
        session.createdAt = now;
        session.expireAt = now + static_cast<long long>(std::max(1, this->mImpl->options.SessionTtlHours)) * 3600LL;
        session.lastSeenAt = now;
        session.admin = record.admin;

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
