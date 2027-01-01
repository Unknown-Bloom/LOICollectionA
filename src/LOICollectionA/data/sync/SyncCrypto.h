#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

namespace LOICollection::data::sync {
    class ISyncRandom;

    struct EphemeralKeyPair {
        std::array<std::uint8_t, 32> publicKey{};
        std::array<std::uint8_t, 32> secretKey{};
    };

    struct NodeIdentity {
        std::array<std::uint8_t, 32> publicKey{};
        std::array<std::uint8_t, 64> secretKey{};
    };

    class SyncCrypto {
    public:
        LOICOLLECTION_A_API static void ensureInitialized();

        LOICOLLECTION_A_NDAPI static std::array<std::uint8_t, 32> randomNonce(ISyncRandom& random);
        LOICOLLECTION_A_NDAPI static std::string toHex(std::uint8_t const* data, std::size_t size);
        LOICOLLECTION_A_NDAPI static std::optional<std::array<std::uint8_t, 32>> fromHex32(std::string_view hex);

        LOICOLLECTION_A_NDAPI static std::array<std::uint8_t, 32> hash(std::string_view message);
        LOICOLLECTION_A_NDAPI static std::array<std::uint8_t, 32> keyedHash(
            std::string_view key, std::string_view message
        );
        LOICOLLECTION_A_NDAPI static std::string hkdfSha256(
            std::string_view ikm, std::string_view salt, std::string_view info, std::size_t outLength
        );

        LOICOLLECTION_A_NDAPI static bool constantTimeEquals(std::string_view a, std::string_view b);
        LOICOLLECTION_A_API static void wipe(void* data, std::size_t size);

        LOICOLLECTION_A_NDAPI static EphemeralKeyPair generateEphemeral(ISyncRandom& random);
        LOICOLLECTION_A_NDAPI static ll::Expected<std::array<std::uint8_t, 32>> deriveShared(
            std::array<std::uint8_t, 32> const& secretKey, std::array<std::uint8_t, 32> const& publicKey
        );

        LOICOLLECTION_A_NDAPI static NodeIdentity generateIdentity(ISyncRandom& random);
        LOICOLLECTION_A_NDAPI static ll::Expected<NodeIdentity> loadOrCreateIdentity(
            std::filesystem::path const& path, ISyncRandom& random
        );

        LOICOLLECTION_A_NDAPI static std::array<std::uint8_t, 64> sign(
            std::string_view message, std::array<std::uint8_t, 64> const& secretKey
        );
        LOICOLLECTION_A_NDAPI static bool verify(
            std::array<std::uint8_t, 64> const& signature, std::string_view message,
            std::array<std::uint8_t, 32> const& publicKey
        );

        LOICOLLECTION_A_API static ll::Expected<void> writeFileAtomic(
            std::filesystem::path const& path, std::string_view content
        );
    };

    class TrustStore {
    public:
        LOICOLLECTION_A_NDAPI ll::Expected<void> load(std::filesystem::path path);
        LOICOLLECTION_A_NDAPI std::optional<std::array<std::uint8_t, 32>> lookup(NodeId nodeId) const;
        LOICOLLECTION_A_NDAPI bool verifyOrPin(
            NodeId nodeId, std::array<std::uint8_t, 32> const& publicKey, bool allowTofu, bool persist
        );

    private:
        LOICOLLECTION_A_NDAPI ll::Expected<void> saveLocked() const;

        mutable std::mutex mMutex;
        std::filesystem::path mPath;
        std::map<NodeId, std::array<std::uint8_t, 32>> mPins;
    };
}
