#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "LOICollectionA/utils/core/Hmac.h"
#include "LOICollectionA/utils/core/Sha256.h"

namespace LOICollection::utils {
    std::string Hmac::sha256(std::string_view key, std::string_view data) {
        constexpr std::size_t kBlockSize = 64;
        std::array<char, kBlockSize> normalized{};

        if (key.size() > kBlockSize) {
            auto hashed = Sha256::compute(std::string(key));
            for (std::size_t i = 0; i < hashed.size() && i < kBlockSize; ++i)
                normalized[i] = hashed[i];
        } else {
            for (std::size_t i = 0; i < key.size(); ++i)
                normalized[i] = key[i];
        }

        std::string inner;
        inner.resize(kBlockSize);
        std::string outer;
        outer.resize(kBlockSize);
        for (std::size_t i = 0; i < kBlockSize; ++i) {
            inner[i] = static_cast<char>(normalized[i] ^ 0x36);
            outer[i] = static_cast<char>(normalized[i] ^ 0x5c);
        }

        Sha256 innerHash;
        innerHash.update(inner.data(), inner.size());
        innerHash.update(data.data(), data.size());
        auto innerDigest = innerHash.digest();

        Sha256 outerHash;
        outerHash.update(outer.data(), outer.size());
        outerHash.update(innerDigest.data(), innerDigest.size());
        return outerHash.digest();
    }

    bool Hmac::constantTimeEquals(std::string_view left, std::string_view right) noexcept {
        if (left.size() != right.size())
            return false;

        unsigned char diff = 0;
        for (std::size_t i = 0; i < left.size(); ++i)
            diff |= static_cast<unsigned char>(left[i]) ^ static_cast<unsigned char>(right[i]);

        return diff == 0;
    }
}
