#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

namespace LOICollection::data::sync::service_detail {
    class SpineTopology {
    public:
        LOICOLLECTION_A_NDAPI SpineTopology() = default;
        LOICOLLECTION_A_NDAPI SpineTopology(
            std::vector<NodeId> nodes, int fanout, int maxHops
        );

        [[nodiscard]] LOICOLLECTION_A_NDAPI bool contains(NodeId id) const noexcept;
        [[nodiscard]] LOICOLLECTION_A_NDAPI std::optional<NodeId> parentOf(NodeId id) const noexcept;
        [[nodiscard]] LOICOLLECTION_A_NDAPI std::vector<NodeId> childrenOf(NodeId id) const;
        [[nodiscard]] LOICOLLECTION_A_NDAPI std::vector<NodeId> neighborsOf(NodeId id) const;
        [[nodiscard]] LOICOLLECTION_A_NDAPI std::vector<NodeId> backupCandidates(NodeId id) const;
        [[nodiscard]] LOICOLLECTION_A_NDAPI std::optional<NodeId> nextHop(NodeId from, NodeId to) const;
        [[nodiscard]] LOICOLLECTION_A_NDAPI std::optional<NodeId> root() const noexcept;
        [[nodiscard]] LOICOLLECTION_A_NDAPI std::size_t depthOf(NodeId id) const noexcept;
        [[nodiscard]] LOICOLLECTION_A_NDAPI int maxHops() const noexcept;
        [[nodiscard]] LOICOLLECTION_A_NDAPI bool isTreeNeighbor(NodeId a, NodeId b) const noexcept;

    private:
        std::vector<NodeId> mNodes;
        std::unordered_map<NodeId, std::size_t> mIndex;
        std::vector<std::optional<NodeId>> mParent;
        std::vector<std::vector<NodeId>> mChildren;
        std::vector<std::size_t> mDepth;
        int mFanout = 5;
        int mMaxHops = 12;
    };

    class FloodDedup {
    public:
        LOICOLLECTION_A_NDAPI explicit FloodDedup(std::size_t capacity = 4096);

        LOICOLLECTION_A_NDAPI bool seen(NodeId source, std::uint64_t messageId);
        LOICOLLECTION_A_API void clear();

    private:
        void eraseOldest();

        std::size_t mCapacity = 4096;
        std::mutex mMutex;
        std::deque<std::string> mOrder;
        std::unordered_set<std::string> mKeys;
    };
}
