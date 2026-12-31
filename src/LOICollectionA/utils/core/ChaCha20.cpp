#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "LOICollectionA/utils/core/ChaCha20.h"

namespace LOICollection::utils::detail {
    constexpr std::uint32_t kSigma[4] = { 0x61707865u, 0x3320646eu, 0x79622d32u, 0x6b206574u };

    std::uint32_t load32(unsigned char const* ptr) {
        return static_cast<std::uint32_t>(ptr[0])
             | (static_cast<std::uint32_t>(ptr[1]) << 8)
             | (static_cast<std::uint32_t>(ptr[2]) << 16)
             | (static_cast<std::uint32_t>(ptr[3]) << 24);
    }

    void store32(unsigned char* ptr, std::uint32_t value) {
        ptr[0] = static_cast<unsigned char>(value & 0xff);
        ptr[1] = static_cast<unsigned char>((value >> 8) & 0xff);
        ptr[2] = static_cast<unsigned char>((value >> 16) & 0xff);
        ptr[3] = static_cast<unsigned char>((value >> 24) & 0xff);
    }

    void quarterRound(std::uint32_t& a, std::uint32_t& b, std::uint32_t& c, std::uint32_t& d) {
        a += b; d ^= a; d = std::rotl(d, 16);
        c += d; b ^= c; b = std::rotl(b, 12);
        a += b; d ^= a; d = std::rotl(d, 8);
        c += d; b ^= c; b = std::rotl(b, 7);
    }

    std::array<std::uint32_t, 16> block(std::array<std::uint32_t, 16> const& state) {
        auto working = state;
        for (int i = 0; i < 10; ++i) {
            quarterRound(working[0], working[4], working[8], working[12]);
            quarterRound(working[1], working[5], working[9], working[13]);
            quarterRound(working[2], working[6], working[10], working[14]);
            quarterRound(working[3], working[7], working[11], working[15]);
            quarterRound(working[0], working[5], working[10], working[15]);
            quarterRound(working[1], working[6], working[11], working[12]);
            quarterRound(working[2], working[7], working[8], working[13]);
            quarterRound(working[3], working[4], working[9], working[14]);
        }

        for (int i = 0; i < 16; ++i)
            working[i] += state[i];

        return working;
    }

    std::array<std::uint32_t, 16> initialState(
        std::string_view key, std::string_view nonce, std::uint32_t counter
    ) {
        std::array<std::uint32_t, 16> state{};
        state[0] = kSigma[0];
        state[1] = kSigma[1];
        state[2] = kSigma[2];
        state[3] = kSigma[3];
        auto const* keyBytes = reinterpret_cast<unsigned char const*>(key.data());
        for (int i = 0; i < 8; ++i)
            state[4 + i] = load32(keyBytes + i * 4);
        state[12] = counter;
        auto const* nonceBytes = reinterpret_cast<unsigned char const*>(nonce.data());
        for (int i = 0; i < 3; ++i)
            state[13 + i] = load32(nonceBytes + i * 4);
        return state;
    }

    std::string stream(std::string_view key, std::string_view nonce, std::uint32_t counter, std::size_t size) {
        std::string out(size, '\0');
        std::size_t offset = 0;
        while (offset < size) {
            auto state = initialState(key, nonce, counter++);
            auto blockWords = block(state);
            unsigned char bytes[64];
            for (int i = 0; i < 16; ++i)
                store32(bytes + i * 4, blockWords[i]);

            auto chunk = std::min<std::size_t>(sizeof(bytes), size - offset);
            std::memcpy(out.data() + offset, bytes, chunk);
            offset += chunk;
        }
        return out;
    }
}

namespace LOICollection::utils {
    std::string ChaCha20::keystream(
        std::string_view key, std::string_view nonce, std::uint32_t counter, std::size_t size
    ) {
        if (key.size() != 32 || nonce.size() != 12)
            return {};
        return detail::stream(key, nonce, counter, size);
    }

    std::string ChaCha20::crypt(
        std::string_view key, std::string_view nonce, std::uint32_t counter, std::string_view data
    ) {
        if (key.size() != 32 || nonce.size() != 12)
            return {};

        auto stream = detail::stream(key, nonce, counter, data.size());
        std::string out(data.size(), '\0');
        for (std::size_t i = 0; i < data.size(); ++i)
            out[i] = static_cast<char>(static_cast<unsigned char>(data[i]) ^ static_cast<unsigned char>(stream[i]));
        return out;
    }
}
