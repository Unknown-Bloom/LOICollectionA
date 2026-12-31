#include <vector>
#include <string>
#include <atomic>
#include <cstdint>
#include <system_error>
#include <fstream>
#include <filesystem>
#include <string_view>
#include <shared_mutex>

#include <nlohmann/json.hpp>

#include <ll/api/Expected.h>

#include "LOICollectionA/data/json/JsonStorage.h"
#include "LOICollectionA/data/sync/JsonSyncSource.h"

namespace LOICollection::data::json_storage_detail {
    ll::Expected<void> writeFileAtomic(std::filesystem::path const& path, std::string_view content) {
        static std::atomic<std::uint64_t> sequence{ 0 };

        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec)
            return ll::makeErrorCodeError(ec);

        auto tmp = path;
        tmp += ".tmp";
        tmp += std::to_string(sequence.fetch_add(1, std::memory_order_relaxed));

        {
            std::ofstream file(tmp, std::ios::binary | std::ios::trunc);
            if (!file.is_open())
                return ll::makeErrorCodeError(std::make_error_code(std::errc::permission_denied));

            file.write(content.data(), static_cast<std::streamsize>(content.size()));
            file.flush();
            if (!file.good()) {
                file.close();
                std::error_code cleanEc;
                std::filesystem::remove(tmp, cleanEc);
                return ll::makeErrorCodeError(std::make_error_code(std::errc::io_error));
            }
        }

        std::filesystem::rename(tmp, path, ec);
        if (ec) {
            std::error_code removeEc;
            std::filesystem::remove(path, removeEc);
            ec.clear();
            std::filesystem::rename(tmp, path, ec);
            if (ec) {
                std::error_code cleanEc;
                std::filesystem::remove(tmp, cleanEc);
                return ll::makeErrorCodeError(ec);
            }
        }

        return {};
    }

    ll::Expected<void> writeJsonAtomic(std::filesystem::path const& path, nlohmann::ordered_json const& json) {
        std::string text;
        try {
            text = json.dump(4);
        } catch (const std::exception& e) {
            return ll::makeStringError(std::string("json serialize failed: ") + e.what());
        }
        return writeFileAtomic(path, text);
    }
}

JsonStorage::JsonStorage(std::filesystem::path path) : mPath(std::move(path)){}
JsonStorage::~JsonStorage() {
    LOICollection::data::sync::jsonhook::onDestroy(this);
}

ll::Expected<void> JsonStorage::load() {
    {
        std::unique_lock lock(this->mMutex);

        std::error_code ec;
        if (!std::filesystem::exists(mPath, ec)) {
            if (ec)
                return ll::makeErrorCodeError(ec);

            this->mJson = nlohmann::ordered_json::object();
            auto written = LOICollection::data::json_storage_detail::writeJsonAtomic(this->mPath, this->mJson);
            if (!written.has_value())
                return ll::forwardError(written.error());
        } else {
            std::ifstream file(mPath, std::ios::binary);
            if (!file.is_open())
                return ll::makeErrorCodeError(std::make_error_code(std::errc::permission_denied));

            try {
                file >> this->mJson;
            } catch (const nlohmann::json::parse_error& e) {
                return ll::makeExceptionError(std::make_exception_ptr(e));
            }
        }
    }

    LOICollection::data::sync::jsonhook::onLoad(this);
    return {};
}

ll::Expected<void> JsonStorage::writeSynced(const nlohmann::ordered_json& json) {
    std::string text;
    try {
        text = json.dump(4);
    } catch (const std::exception& e) {
        return ll::makeStringError(std::string("json serialize failed: ") + e.what());
    }

    std::unique_lock lock(this->mMutex);
    auto written = LOICollection::data::json_storage_detail::writeFileAtomic(this->mPath, text);
    if (!written.has_value())
        return ll::forwardError(written.error());

    this->mJson = json;
    return {};
}

void JsonStorage::write(const nlohmann::ordered_json& json) {
    std::unique_lock lock(this->mMutex);

    this->mJson = json;
}

void JsonStorage::remove(std::string_view key) {
    std::unique_lock lock(this->mMutex);

    this->mJson.erase(key);
}

void JsonStorage::remove_ptr(std::string_view ptr) {
    std::unique_lock lock(this->mMutex);

    nlohmann::json_pointer<std::string> ptrs((std::string(ptr)));
    if (!this->mJson.contains(ptrs))
        return;

    auto& parent = this->mJson.at(ptrs.parent_pointer());
    parent.erase(ptrs.back());
}

bool JsonStorage::has(std::string_view key) const {
    std::shared_lock lock(this->mMutex);

    return this->mJson.contains(key);
}

bool JsonStorage::has_ptr(std::string_view ptr) const {
    std::shared_lock lock(this->mMutex);

    nlohmann::json_pointer<std::string> ptrs((std::string(ptr)));
    return this->mJson.contains(ptrs);
}

nlohmann::ordered_json JsonStorage::get() const {
    std::shared_lock lock(this->mMutex);

    return this->mJson;
}

std::vector<std::string> JsonStorage::keys() const {
    std::shared_lock lock(this->mMutex);

    std::vector<std::string> keys;
    keys.reserve(this->mJson.size());

    for (const auto& item : this->mJson.items())
        keys.emplace_back(item.key());

    return keys;
}

ll::Expected<void> JsonStorage::save() const {
    {
        std::unique_lock lock(this->mMutex);
        auto written = LOICollection::data::json_storage_detail::writeJsonAtomic(this->mPath, this->mJson);
        if (!written.has_value())
            return ll::forwardError(written.error());
    }

    return LOICollection::data::sync::jsonhook::onSave(const_cast<JsonStorage&>(*this));
}
