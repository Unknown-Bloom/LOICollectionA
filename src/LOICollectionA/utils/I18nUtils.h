#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <shared_mutex>
#include <mutex>

class I18nUtils final {
public:
    struct StringHash {
        using is_transparent = void;

        std::size_t operator()(std::string_view value) const noexcept {
            return std::hash<std::string_view>{}(value);
        }
    };

    struct StringEqual {
        using is_transparent = void;

        bool operator()(std::string_view left, std::string_view right) const noexcept {
            return left == right;
        }
    };

    using Translations = std::unordered_map<std::string, std::string, StringHash, StringEqual>;
    using Table = std::unordered_map<std::string, Translations, StringHash, StringEqual>;

    inline static std::unique_ptr<I18nUtils>& getInstance() {
        static std::unique_ptr<I18nUtils> instance;
        return instance;
    }

    explicit I18nUtils(const std::string& path);
    ~I18nUtils() = default;

    void set(std::string_view local, std::string_view key, std::string_view value);

    [[nodiscard]] bool has(std::string_view local) const;

    [[nodiscard]] const Translations* findTable(std::string_view local) const;

    [[nodiscard]] Translations snapshot(std::string_view local) const;

    [[nodiscard]] std::string get(std::string_view local, std::string_view key) const;

    [[nodiscard]] std::vector<std::string> locales() const;

    [[nodiscard]] std::string translate(std::string_view local, std::string_view key) const;

public:
    Table data;
    std::string defaultLocale{};

private:
    mutable std::shared_mutex mMutex;
};

namespace I18nUtilsTools {
    inline std::string tr(std::string_view local, std::string_view key) {
        return I18nUtils::getInstance()->translate(local, key);
    }
}