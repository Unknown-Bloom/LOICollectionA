#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "LOICollectionA/data/sync/SyncConfig.h"

namespace loic::test {
    inline constexpr std::string_view kSandboxSecret =
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    inline constexpr std::string_view kSandboxDataset = "data:test";
    inline constexpr std::string_view kTempDirPrefix = "loic-sync-sandbox-";

    class TempDir {
    public:
        explicit TempDir(std::string const& prefix = std::string(kTempDirPrefix)) {
            static std::atomic<std::uint64_t> sequence{ 1 };
            auto tag = sequence.fetch_add(1, std::memory_order_relaxed);
            this->mPath = std::filesystem::temp_directory_path()
                / (prefix + std::to_string(tag));
            std::error_code ec;
            std::filesystem::remove_all(this->mPath, ec);
            std::filesystem::create_directories(this->mPath, ec);
        }

        ~TempDir() {
            std::error_code ec;
            std::filesystem::remove_all(this->mPath, ec);
        }

        TempDir(TempDir const&) = delete;
        TempDir& operator=(TempDir const&) = delete;

        [[nodiscard]] std::filesystem::path const& path() const noexcept {
            return this->mPath;
        }

    private:
        std::filesystem::path mPath;
    };

    inline LOICollection::data::sync::SyncConfig makeSandboxNodeConfig(
        LOICollection::data::sync::NodeId nodeId,
        std::size_t nodeCount,
        std::uint16_t basePort
    ) {
        LOICollection::data::sync::SyncConfig config;
        config.enabled = true;
        config.nodeId = nodeId;
        config.bindAddress = "127.0.0.1";
        config.port = static_cast<std::uint16_t>(basePort + nodeId);
        config.secret = std::string(kSandboxSecret);
        config.datasets = { std::string(kSandboxDataset) };
        config.nodes.clear();
        config.nodes.reserve(nodeCount);
        for (std::size_t index = 1; index <= nodeCount; ++index) {
            LOICollection::data::sync::SyncNodeConfig node;
            node.id = static_cast<LOICollection::data::sync::NodeId>(index);
            node.address = "127.0.0.1";
            node.port = static_cast<std::uint16_t>(basePort + index);
            config.nodes.push_back(std::move(node));
        }
        return config;
    }
}
