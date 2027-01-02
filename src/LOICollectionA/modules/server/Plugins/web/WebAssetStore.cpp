#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_map>

#include "LOICollectionA/utils/core/Sha256.h"

#include "LOICollectionA/include/server/Plugins/web/WebServer.h"

namespace LOICollection::server::Plugins {
    namespace WebAssetDetail {
        std::string contentTypeOf(const std::string& extension) {
            if (extension == ".html") return "text/html; charset=utf-8";
            if (extension == ".css") return "text/css; charset=utf-8";
            if (extension == ".js") return "text/javascript; charset=utf-8";
            if (extension == ".json") return "application/json; charset=utf-8";
            if (extension == ".svg") return "image/svg+xml";
            if (extension == ".png") return "image/png";
            if (extension == ".ico") return "image/x-icon";
            if (extension == ".webmanifest") return "application/manifest+json";
            return {};
        }

        bool allowedExtension(const std::string& extension) {
            return extension == ".html" || extension == ".css" || extension == ".js"
                || extension == ".json" || extension == ".svg" || extension == ".png"
                || extension == ".ico" || extension == ".webmanifest";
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

            std::string extension = entry.path().extension().string();
            std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) -> char {
                return static_cast<char>(std::tolower(c));
            });
            if (!WebAssetDetail::allowedExtension(extension))
                continue;

            auto relative = std::filesystem::relative(entry.path(), root, entryEc);
            if (entryEc)
                continue;

            std::string url = "/" + relative.generic_string();
            std::ifstream stream(entry.path(), std::ios::binary);
            if (!stream)
                continue;

            std::string body((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
            if (body.size() > 512 * 1024)
                continue;

            WebAsset asset;
            asset.contentType = WebAssetDetail::contentTypeOf(extension);
            asset.etag = "\"" + LOICollection::utils::Sha256::toHex(LOICollection::utils::Sha256::compute(body)) + "\"";
            asset.body = std::move(body);
            this->mAssets.emplace(std::move(url), std::move(asset));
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
