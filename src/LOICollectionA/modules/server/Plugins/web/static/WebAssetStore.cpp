#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "LOICollectionA/utils/core/Sha256.h"

#include "LOICollectionA/include/server/Plugins/web/WebServer.h"

#include "LOICollectionA/include/server/Plugins/web/detail/WebText.h"

namespace LOICollection::server::Plugins {
    namespace WebAssetDetail {
        constexpr std::size_t maxAssetBytes = 512 * 1024;

        std::string_view contentTypeOf(std::string_view extension) {
            static constexpr std::pair<std::string_view, std::string_view> types[] = {
                { ".html", "text/html; charset=utf-8" },
                { ".css", "text/css; charset=utf-8" },
                { ".js", "text/javascript; charset=utf-8" },
                { ".json", "application/json; charset=utf-8" },
                { ".svg", "image/svg+xml" },
                { ".png", "image/png" },
                { ".ico", "image/x-icon" },
                { ".webmanifest", "application/manifest+json" },
            };
            for (const auto& [ext, type] : types) {
                if (extension == ext)
                    return type;
            }
            return {};
        }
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

            std::string extension = WebDetail::toLower(entry.path().extension().string());
            std::string_view contentType = WebAssetDetail::contentTypeOf(extension);
            if (contentType.empty())
                continue;

            auto relative = std::filesystem::relative(entry.path(), root, entryEc);
            if (entryEc)
                continue;

            std::error_code sizeEc;
            auto fileSize = std::filesystem::file_size(entry.path(), sizeEc);
            if (sizeEc || fileSize > WebAssetDetail::maxAssetBytes)
                continue;

            std::ifstream stream(entry.path(), std::ios::binary);
            if (!stream)
                continue;

            std::string body(static_cast<std::size_t>(fileSize), '\0');
            if (!body.empty() && !stream.read(body.data(), static_cast<std::streamsize>(body.size())))
                continue;

            WebAsset asset;
            asset.contentType = std::string(contentType);
            asset.etag = "\"" + LOICollection::utils::Sha256::toHex(LOICollection::utils::Sha256::compute(body)) + "\"";
            asset.body = std::move(body);
            this->mAssets.emplace("/" + relative.generic_string(), std::move(asset));
        }
    }

    observer<const WebAsset> WebAssetStore::find(const std::string& path) const {
        auto it = this->mAssets.find(path);
        return it == this->mAssets.end() ? nullptr : &it->second;
    }

    std::size_t WebAssetStore::size() const {
        return this->mAssets.size();
    }
}
