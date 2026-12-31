#include <string>
#include <string_view>

#include "LOICollectionA/data/sync/SyncTypes.h"

namespace LOICollection::data::sync {
    std::string TableSchema::fingerprint() const {
        std::string out;
        out.reserve(64 + this->columns.size() * 16);
        out += this->name;
        out.push_back('\x1e');
        out += std::to_string(this->version);
        out.push_back('\x1e');
        out += this->typeName;
        out.push_back('\x1e');
        out += std::to_string(static_cast<int>(this->mode));
        for (auto const& column : this->columns) {
            out.push_back('\x1f');
            out += column.name;
            out.push_back(':');
            out.push_back(static_cast<char>('0' + static_cast<int>(column.affinity)));
            out.push_back(column.indexed ? '1' : '0');
        }
        return out;
    }

    std::optional<std::size_t> TableSchema::columnIndex(std::string_view column) const noexcept {
        for (std::size_t i = 0; i < this->columns.size(); ++i)
            if (this->columns[i].name == column)
                return i;
        return std::nullopt;
    }

    std::optional<std::size_t> TableSchema::rowXuidSlot() const noexcept {
        return this->columnIndex("xuid");
    }

    std::vector<std::pair<std::size_t, std::size_t>> TableSchema::refXuidSlots() const {
        std::vector<std::pair<std::size_t, std::size_t>> out;
        constexpr std::string_view suffix = "_xuid";
        for (std::size_t i = 0; i < this->columns.size(); ++i) {
            auto const& name = this->columns[i].name;
            if (!name.ends_with(suffix) || name == "xuid")
                continue;

            std::string base(name.substr(0, name.size() - suffix.size()));
            auto source = this->columnIndex(base + "_uuid");
            if (!source.has_value())
                source = this->columnIndex(base);
            if (source.has_value() && *source != i)
                out.emplace_back(*source, i);
        }
        return out;
    }

    bool TableSchema::timeFold() const noexcept {
        return isTimeFoldTable(this->name);
    }

    bool isTimeFoldTable(std::string_view table) noexcept {
        return table.starts_with(kTimeFoldPrefix);
    }

    std::string timeFoldTable(std::string_view name) {
        std::string out(kTimeFoldPrefix);
        out.append(name);
        return out;
    }

    std::string_view timeFoldName(std::string_view table) noexcept {
        if (!isTimeFoldTable(table))
            return {};

        return table.substr(kTimeFoldPrefix.size());
    }
}
