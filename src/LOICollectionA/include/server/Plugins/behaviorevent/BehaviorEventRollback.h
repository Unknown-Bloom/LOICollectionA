#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <tuple>
#include <vector>
#include <string>
#include <compare>
#include <optional>
#include <algorithm>
#include <unordered_map>

namespace LOICollection::server::Plugins {
    struct BehaviorEventRecord {
        std::int64_t id = 0;
        std::int64_t order = 0;
        std::int64_t timestamp = 0;

        int posX = 0;
        int posY = 0;
        int posZ = 0;
        int dimension = 0;

        std::optional<std::string> block;
        std::optional<std::string> entity;
    };

    struct BehaviorEventPosition {
        int dimension = 0;
        int x = 0;
        int y = 0;
        int z = 0;

        auto operator<=>(BehaviorEventPosition const&) const = default;
    };

    struct BehaviorEventPositionHash {
        [[nodiscard]] std::size_t operator()(BehaviorEventPosition const& position) const noexcept {
            std::size_t seed = static_cast<std::size_t>(position.dimension);

            for (int value : { position.x, position.y, position.z })
                seed ^= static_cast<std::size_t>(value) + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2);

            return seed;
        }
    };

    struct BehaviorEventRestoreTarget {
        BehaviorEventPosition position;

        std::optional<std::string> block;
        std::optional<std::string> entity;

        std::vector<std::int64_t> ids;
    };

    class BehaviorEventRollback {
    public:
        [[nodiscard]] static std::int64_t orderingKey(std::int64_t order, std::int64_t timestamp) noexcept {
            return order > 0 ? order : timestamp * 1000;
        }

        [[nodiscard]] static std::int64_t orderingKey(BehaviorEventRecord const& record) noexcept {
            return orderingKey(record.order, record.timestamp);
        }

        [[nodiscard]] static std::vector<BehaviorEventRestoreTarget> merge(std::span<const BehaviorEventRecord> records) {
            std::vector<const BehaviorEventRecord*> ordered;
            ordered.reserve(records.size());

            for (auto const& record : records)
                ordered.emplace_back(&record);

            std::ranges::sort(ordered, [](auto const* left, auto const* right) {
                return std::tuple{ orderingKey(*left), left->timestamp, left->id }
                    < std::tuple{ orderingKey(*right), right->timestamp, right->id };
            });

            std::vector<BehaviorEventRestoreTarget> targets;
            std::unordered_map<BehaviorEventPosition, std::size_t, BehaviorEventPositionHash> index;
            index.reserve(ordered.size());

            for (auto it = ordered.rbegin(); it != ordered.rend(); ++it) {
                auto const& record = **it;
                BehaviorEventPosition position{ record.dimension, record.posX, record.posY, record.posZ };

                auto [found, inserted] = index.emplace(position, targets.size());
                if (inserted)
                    targets.emplace_back(BehaviorEventRestoreTarget{ position, std::nullopt, std::nullopt, {} });

                auto& target = targets[found->second];
                if (record.block)
                    target.block = record.block;
                if (record.entity)
                    target.entity = record.entity;

                target.ids.emplace_back(record.id);
            }

            std::erase_if(targets, [](BehaviorEventRestoreTarget const& target) -> bool {
                return !target.block && !target.entity;
            });

            std::ranges::sort(targets, {}, [](BehaviorEventRestoreTarget const& target) {
                return target.position;
            });

            for (auto& target : targets) {
                std::ranges::sort(target.ids);
                auto [first, last] = std::ranges::unique(target.ids);
                target.ids.erase(first, last);
            }

            return targets;
        }
    };
}
