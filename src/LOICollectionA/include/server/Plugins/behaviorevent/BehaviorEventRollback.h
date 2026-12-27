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

        // Binary NBT restore payloads (preferred over the legacy text fields above).
        std::optional<std::vector<std::byte>> blockNbt;
        std::optional<std::vector<std::byte>> entityNbt;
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
        std::optional<std::vector<std::byte>> blockNbt;
        std::optional<std::vector<std::byte>> entityNbt;

        std::vector<std::int64_t> ids;
    };

    struct BehaviorEventSubChunkKey {
        int dimension = 0;
        int chunkX = 0;
        int subY = 0;
        int chunkZ = 0;

        auto operator<=>(BehaviorEventSubChunkKey const&) const = default;
    };

    struct BehaviorEventRestoreBatch {
        std::size_t begin = 0;
        std::size_t end = 0;

        [[nodiscard]] std::size_t size() const noexcept {
            return this->end - this->begin;
        }
    };

    class BehaviorEventRollback {
    public:
        static constexpr std::size_t kRestoreBatchTargets = 256;

        [[nodiscard]] static std::int64_t orderingKey(std::int64_t order, std::int64_t timestamp) noexcept {
            return order > 0 ? order : timestamp * 1000;
        }

        [[nodiscard]] static std::int64_t orderingKey(BehaviorEventRecord const& record) noexcept {
            return orderingKey(record.order, record.timestamp);
        }

        [[nodiscard]] static BehaviorEventSubChunkKey subChunkKey(BehaviorEventPosition const& position) noexcept {
            return BehaviorEventSubChunkKey{
                position.dimension, position.x >> 4, position.y >> 4, position.z >> 4
            };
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
                if (record.block) {
                    target.block = record.block;
                    target.blockNbt.reset();
                }
                if (record.blockNbt) {
                    target.blockNbt = record.blockNbt;
                    target.block.reset();
                }
                if (record.entity) {
                    target.entity = record.entity;
                    target.entityNbt.reset();
                }
                if (record.entityNbt) {
                    target.entityNbt = record.entityNbt;
                    target.entity.reset();
                }

                target.ids.emplace_back(record.id);
            }

            std::erase_if(targets, [](BehaviorEventRestoreTarget const& target) -> bool {
                return !target.block && !target.blockNbt && !target.entity && !target.entityNbt;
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

        [[nodiscard]] static std::vector<BehaviorEventRestoreBatch> arrangeBySubChunk(
            std::vector<BehaviorEventRestoreTarget>& targets,
            std::size_t maxTargetsPerBatch = kRestoreBatchTargets
        ) {
            if (targets.empty())
                return {};

            if (maxTargetsPerBatch == 0)
                maxTargetsPerBatch = 1;

            struct Entry {
                BehaviorEventSubChunkKey key;
                std::size_t index = 0;
            };

            std::vector<Entry> entries;
            entries.reserve(targets.size());

            for (std::size_t index = 0; index < targets.size(); ++index)
                entries.emplace_back(Entry{ subChunkKey(targets[index].position), index });

            std::ranges::sort(entries, [](Entry const& left, Entry const& right) {
                return std::tuple{ left.key, left.index } < std::tuple{ right.key, right.index };
            });

            std::vector<BehaviorEventRestoreTarget> arranged;
            arranged.reserve(targets.size());

            for (auto const& entry : entries)
                arranged.emplace_back(std::move(targets[entry.index]));

            targets = std::move(arranged);

            std::vector<BehaviorEventRestoreBatch> batches;
            std::size_t cursor = 0;

            while (cursor < entries.size()) {
                std::size_t begin = cursor;

                while (cursor < entries.size()) {
                    std::size_t groupEnd = cursor + 1;
                    while (groupEnd < entries.size() && entries[groupEnd].key == entries[cursor].key)
                        ++groupEnd;

                    if (cursor != begin && groupEnd - begin > maxTargetsPerBatch)
                        break;

                    cursor = groupEnd;
                }

                batches.push_back(BehaviorEventRestoreBatch{ begin, cursor });
            }

            return batches;
        }
    };
}
