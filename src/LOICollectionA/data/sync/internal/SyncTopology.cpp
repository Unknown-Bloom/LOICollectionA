#include <algorithm>
#include <utility>

#include "LOICollectionA/data/sync/internal/SyncTopology.h"

namespace LOICollection::data::sync::service_detail {
    SpineTopology::SpineTopology(std::vector<NodeId> nodes, int fanout, int maxHops)
        : mFanout(fanout > 0 ? fanout : 5), mMaxHops(maxHops > 0 ? maxHops : 12) {
        std::sort(nodes.begin(), nodes.end());
        nodes.erase(std::unique(nodes.begin(), nodes.end()), nodes.end());
        this->mNodes = std::move(nodes);
        auto count = this->mNodes.size();
        this->mIndex.reserve(count);
        for (std::size_t i = 0; i < count; ++i)
            this->mIndex[this->mNodes[i]] = i;
        this->mParent.assign(count, std::nullopt);
        this->mChildren.assign(count, {});
        this->mDepth.assign(count, 0);
        for (std::size_t i = 1; i < count; ++i) {
            auto parentIndex = (i - 1) / static_cast<std::size_t>(this->mFanout);
            this->mParent[i] = this->mNodes[parentIndex];
            this->mChildren[parentIndex].push_back(this->mNodes[i]);
            this->mDepth[i] = this->mDepth[parentIndex] + 1;
        }
    }

    bool SpineTopology::contains(NodeId id) const noexcept {
        return this->mIndex.find(id) != this->mIndex.end();
    }

    std::optional<NodeId> SpineTopology::parentOf(NodeId id) const noexcept {
        auto it = this->mIndex.find(id);
        if (it == this->mIndex.end())
            return std::nullopt;
        return this->mParent[it->second];
    }

    std::vector<NodeId> SpineTopology::childrenOf(NodeId id) const {
        auto it = this->mIndex.find(id);
        if (it == this->mIndex.end())
            return {};
        return this->mChildren[it->second];
    }

    std::vector<NodeId> SpineTopology::neighborsOf(NodeId id) const {
        std::vector<NodeId> out;
        auto it = this->mIndex.find(id);
        if (it == this->mIndex.end())
            return out;
        if (this->mParent[it->second].has_value())
            out.push_back(*this->mParent[it->second]);
        out.insert(out.end(), this->mChildren[it->second].begin(), this->mChildren[it->second].end());
        return out;
    }

    std::vector<NodeId> SpineTopology::backupCandidates(NodeId id) const {
        std::vector<NodeId> out;
        auto it = this->mIndex.find(id);
        if (it == this->mIndex.end())
            return out;
        auto index = it->second;
        if (index == 0)
            return out;
        auto parent = this->mParent[index];
        if (!parent.has_value())
            return out;
        auto parentIt = this->mIndex.find(*parent);
        if (parentIt == this->mIndex.end())
            return out;
        auto const& siblings = this->mChildren[parentIt->second];
        auto position = std::find(siblings.begin(), siblings.end(), id);
        if (position != siblings.end()) {
            auto start = static_cast<std::size_t>(position - siblings.begin());
            for (std::size_t step = 1; step < siblings.size(); ++step)
                out.push_back(siblings[(start + step) % siblings.size()]);
        }
        for (auto const& neighbourParent : this->mNodes) {
            if (neighbourParent == *parent || neighbourParent == id)
                continue;
            auto parentIndex = this->mIndex.find(neighbourParent);
            if (parentIndex == this->mIndex.end())
                continue;
            if (this->mDepth[parentIndex->second] != this->mDepth[it->second] - 1)
                continue;
            for (auto const& cousin : this->mChildren[parentIndex->second]) {
                if (cousin == id)
                    continue;
                if (std::find(out.begin(), out.end(), cousin) == out.end())
                    out.push_back(cousin);
            }
        }
        auto currentParent = parent;
        while (currentParent.has_value()) {
            auto parentIndex = this->mIndex.find(*currentParent);
            if (parentIndex == this->mIndex.end())
                break;
            auto grand = this->mParent[parentIndex->second];
            if (grand.has_value() && std::find(out.begin(), out.end(), *grand) == out.end())
                out.push_back(*grand);
            currentParent = grand;
        }
        return out;
    }

    std::optional<NodeId> SpineTopology::nextHop(NodeId from, NodeId to) const {
        if (from == to)
            return std::nullopt;
        auto fromIt = this->mIndex.find(from);
        auto toIt = this->mIndex.find(to);
        if (fromIt == this->mIndex.end() || toIt == this->mIndex.end())
            return std::nullopt;
        auto ancestor = toIt->second;
        while (ancestor > 0) {
            auto parent = (ancestor - 1) / static_cast<std::size_t>(this->mFanout);
            if (parent == fromIt->second) {
                std::size_t childIndex = ancestor;
                while ((childIndex - 1) / static_cast<std::size_t>(this->mFanout) != fromIt->second)
                    childIndex = (childIndex - 1) / static_cast<std::size_t>(this->mFanout);
                return this->mNodes[childIndex];
            }
            ancestor = parent;
        }
        if (this->mParent[fromIt->second].has_value())
            return this->mParent[fromIt->second];
        auto child = this->mChildren[fromIt->second];
        if (!child.empty())
            return child.front();
        return std::nullopt;
    }

    std::optional<NodeId> SpineTopology::root() const noexcept {
        if (this->mNodes.empty())
            return std::nullopt;
        return this->mNodes.front();
    }

    std::size_t SpineTopology::depthOf(NodeId id) const noexcept {
        auto it = this->mIndex.find(id);
        if (it == this->mIndex.end())
            return 0;
        return this->mDepth[it->second];
    }

    int SpineTopology::maxHops() const noexcept {
        return this->mMaxHops;
    }

    bool SpineTopology::isTreeNeighbor(NodeId a, NodeId b) const noexcept {
        auto parent = this->parentOf(a);
        return (parent.has_value() && *parent == b) || this->parentOf(b) == a;
    }

    FloodDedup::FloodDedup(std::size_t capacity)
        : mCapacity(capacity > 0 ? capacity : 4096) {}

    bool FloodDedup::seen(NodeId source, std::uint64_t messageId) {
        auto key = std::to_string(source) + ":" + std::to_string(messageId);
        std::lock_guard lock(this->mMutex);
        if (!this->mKeys.insert(key).second)
            return true;
        this->mOrder.push_back(std::move(key));
        while (this->mOrder.size() > this->mCapacity)
            this->eraseOldest();
        return false;
    }

    void FloodDedup::clear() {
        std::lock_guard lock(this->mMutex);
        this->mOrder.clear();
        this->mKeys.clear();
    }

    void FloodDedup::eraseOldest() {
        if (this->mOrder.empty())
            return;
        this->mKeys.erase(this->mOrder.front());
        this->mOrder.pop_front();
    }
}
