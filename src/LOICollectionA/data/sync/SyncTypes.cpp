#include <string>
#include <string_view>

#include "LOICollectionA/data/sync/SyncTypes.h"

namespace LOICollection::data::sync {
    namespace types_detail {
        std::uint64_t mix64(std::uint64_t value) noexcept {
            value ^= value >> 33;
            value *= 0xff51afd7ed558ccdULL;
            value ^= value >> 33;
            value *= 0xc4ceb9fe1a85ec53ULL;
            value ^= value >> 33;
            return value;
        }

        std::uint64_t hashText(std::string_view text) noexcept {
            std::uint64_t hash = 1469598103934665603ULL;
            for (unsigned char byte : text) {
                hash ^= byte;
                hash *= 1099511628211ULL;
            }
            return hash;
        }
    }

    std::uint64_t ownershipScore(
        std::string_view dataset, std::string_view table, std::string_view key, NodeId node
    ) noexcept {
        std::uint64_t hash = types_detail::hashText(dataset);
        hash ^= 0x1f;
        hash *= 1099511628211ULL;
        for (unsigned char byte : table) {
            hash ^= byte;
            hash *= 1099511628211ULL;
        }
        hash ^= 0x1f;
        hash *= 1099511628211ULL;
        for (unsigned char byte : key) {
            hash ^= byte;
            hash *= 1099511628211ULL;
        }
        return types_detail::mix64(types_detail::mix64(hash) ^ (node + 0x9e3779b97f4a7c15ULL));
    }

    NodeId selectRowOwner(
        std::string_view dataset, std::string_view table, std::string_view key,
        std::span<NodeId const> nodes, NodeId fallback
    ) noexcept {
        NodeId best = 0;
        std::uint64_t bestScore = 0;
        for (NodeId node : nodes) {
            if (node == 0)
                continue;
            auto score = ownershipScore(dataset, table, key, node);
            if (best == 0 || score > bestScore || (score == bestScore && node < best)) {
                best = node;
                bestScore = score;
            }
        }
        return best == 0 ? fallback : best;
    }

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
