#pragma once

#include <string>
#include <string_view>

#include <oatpp/Types.hpp>

namespace LOICollection::server::Plugins::WebDetail {
    inline std::string toStd(const oatpp::String& value) {
        if (!value)
            return {};
        return std::string(value->data(), value->size());
    }

    inline std::string_view trimView(std::string_view text) {
        while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
            text.remove_prefix(1);
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n'))
            text.remove_suffix(1);
        return text;
    }

    inline std::string trim(std::string_view text) {
        return std::string(trimView(text));
    }

    inline std::string toLower(std::string_view text) {
        std::string result(text);
        for (char& c : result) {
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        }
        return result;
    }
}
