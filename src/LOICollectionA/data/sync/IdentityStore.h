#pragma once

#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <shared_mutex>
#include <unordered_map>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"

namespace SQLite {
    class Database;
}

namespace LOICollection::data::sync {
    class IdentityStore {
    public:
        LOICOLLECTION_A_NDAPI static IdentityStore& getInstance();

        LOICOLLECTION_A_NDAPI ll::Expected<void> open(std::filesystem::path const& path);
        LOICOLLECTION_A_API void close();

        LOICOLLECTION_A_NDAPI bool opened() const noexcept;

        LOICOLLECTION_A_API void record(
            std::string const& localUuid, std::string const& xuid,
            std::string const& name, bool verified
        );

        LOICOLLECTION_A_NDAPI std::optional<std::string> xuidOf(std::string_view localUuid) const;
        LOICOLLECTION_A_NDAPI std::optional<std::string> localUuidOf(std::string_view xuid) const;

        LOICOLLECTION_A_NDAPI static bool isCanonicalKey(std::string_view key) noexcept;
        LOICOLLECTION_A_NDAPI static std::string canonicalKey(std::string_view xuid);
        LOICOLLECTION_A_NDAPI static std::string localKey(std::uint64_t nodeId, std::string_view rowKey);
        LOICOLLECTION_A_NDAPI static std::optional<std::string> xuidFromCanonical(std::string_view key);

    private:
        IdentityStore();
        ~IdentityStore();

        mutable std::shared_mutex mMapMutex;
        std::unordered_map<std::string, std::string> mByUuid;
        std::unordered_map<std::string, std::string> mByXuid;

        mutable std::mutex mDbMutex;
        std::unique_ptr<SQLite::Database> mDatabase;
    };
}
