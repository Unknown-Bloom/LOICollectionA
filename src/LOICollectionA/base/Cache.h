#pragma once

#include <concepts>
#include <cstddef>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

template<typename Key, typename Value>
class LRUCache {
private:
    struct CacheEntry {
        std::shared_ptr<Value> mValue;

        explicit CacheEntry(std::shared_ptr<Value> val) : mValue(std::move(val)) {}
    };

    struct Slot {
        std::shared_ptr<CacheEntry> entry;
        typename std::list<Key>::iterator position;
    };

    using Map = std::unordered_map<Key, Slot>;
    using MapIterator = typename Map::iterator;

    std::list<Key> mCaches;
    Map mCacheMap;
    size_t mCacheCapacity;

    mutable std::shared_mutex mMutex;

    void touch(MapIterator it) {
        mCaches.splice(mCaches.begin(), mCaches, it->second.position);
    }

    void evictOldest() {
        mCacheMap.erase(mCaches.back());
        mCaches.pop_back();
    }

public:
    explicit LRUCache(size_t cacheCapacity) : mCacheCapacity(cacheCapacity) {
        mCacheMap.reserve(cacheCapacity);
    }

    std::optional<std::shared_ptr<Value>> get(const Key& key) {
        std::unique_lock lock(mMutex);

        auto it = mCacheMap.find(key);
        if (it == mCacheMap.end())
            return std::nullopt;

        this->touch(it);

        return it->second.entry->mValue;
    }

    void put(const Key& key, std::shared_ptr<Value> value) {
        std::unique_lock lock(mMutex);

        if (mCacheCapacity == 0)
            return;

        if (auto it = mCacheMap.find(key); it != mCacheMap.end()) {
            it->second.entry->mValue = std::move(value);
            this->touch(it);

            return;
        }

        if (mCaches.size() >= mCacheCapacity)
            this->evictOldest();

        mCaches.push_front(key);
        mCacheMap.emplace(key, Slot{ std::make_shared<CacheEntry>(std::move(value)), mCaches.begin() });
    }

    void put(const Key& key, Value value) {
        put(key, std::make_shared<Value>(std::move(value)));
    }

    template <typename Modifier>
        requires std::invocable<Modifier&, std::shared_ptr<Value>&>
    bool update(const Key& key, Modifier&& modifier) {
        std::unique_lock lock(mMutex);

        auto it = mCacheMap.find(key);
        if (it == mCacheMap.end())
            return false;

        modifier(it->second.entry->mValue);
        this->touch(it);

        return true;
    }

    bool contains(const Key& key) const {
        std::shared_lock lock(mMutex);

        return mCacheMap.contains(key);
    }

    bool erase(const Key& key) {
        std::unique_lock lock(mMutex);

        auto it = mCacheMap.find(key);
        if (it == mCacheMap.end())
            return false;

        mCaches.erase(it->second.position);
        mCacheMap.erase(it);

        return true;
    }

    void clear() {
        std::unique_lock lock(mMutex);

        mCaches.clear();
        mCacheMap.clear();
    }

    size_t size() const {
        std::shared_lock lock(mMutex);
        return mCaches.size();
    }

    bool empty() const {
        std::shared_lock lock(mMutex);
        return mCaches.empty();
    }

    std::vector<Key> caches() const {
        std::shared_lock lock(mMutex);
        return std::vector<Key>(mCaches.begin(), mCaches.end());
    }
};

template<typename Key, typename Value>
class LRUKCache {
private:
    struct CacheEntry {
        std::shared_ptr<Value> mValue;
        size_t mAccessCount;

        explicit CacheEntry(std::shared_ptr<Value> val) : mValue(std::move(val)), mAccessCount(0) {}
    };

    struct Slot {
        std::shared_ptr<CacheEntry> entry;
        typename std::list<Key>::iterator position;
    };

    using Map = std::unordered_map<Key, Slot>;
    using MapIterator = typename Map::iterator;

    std::list<Key> mCaches;
    Map mCacheMap;
    size_t mCacheCapacity;

    std::list<Key> mHistorys;
    Map mHistoryMap;
    size_t mHistoryCapacity;

    const size_t mK;

    mutable std::shared_mutex mMutex;

    void touchCache(MapIterator it) {
        mCaches.splice(mCaches.begin(), mCaches, it->second.position);
    }

    void touchHistory(MapIterator it) {
        mHistorys.splice(mHistorys.begin(), mHistorys, it->second.position);
    }

    void promote(const Key& key, MapIterator historyIt) {
        auto entry = historyIt->second.entry;
        entry->mAccessCount = 0;

        if (mCacheCapacity == 0) {
            mHistorys.erase(historyIt->second.position);
            mHistoryMap.erase(historyIt);

            return;
        }

        if (mCaches.size() >= mCacheCapacity) {
            mCacheMap.erase(mCaches.back());
            mCaches.pop_back();
        }

        mCaches.splice(mCaches.begin(), mHistorys, historyIt->second.position);
        mHistoryMap.erase(historyIt);
        mCacheMap.emplace(key, Slot{ std::move(entry), mCaches.begin() });
    }

    void accessHistory(const Key& key, MapIterator it) {
        auto entry = it->second.entry;
        ++entry->mAccessCount;

        if (entry->mAccessCount >= mK)
            this->promote(key, it);
        else
            this->touchHistory(it);
    }

public:
    explicit LRUKCache(size_t cacheCapacity, size_t historyCapacity, size_t k = 2)
        : mCacheCapacity(cacheCapacity), mHistoryCapacity(historyCapacity), mK(k) {
        if (k < 2)
            throw std::invalid_argument("k must be greater than or equal to 2");

        mCacheMap.reserve(cacheCapacity);
        mHistoryMap.reserve(historyCapacity);
    }

    std::optional<std::shared_ptr<Value>> get(const Key& key) {
        std::unique_lock lock(mMutex);

        if (auto it = mCacheMap.find(key); it != mCacheMap.end()) {
            this->touchCache(it);

            return it->second.entry->mValue;
        }

        if (auto it = mHistoryMap.find(key); it != mHistoryMap.end()) {
            auto entry = it->second.entry;
            this->accessHistory(key, it);

            return entry->mValue;
        }

        return std::nullopt;
    }

    void put(const Key& key, std::shared_ptr<Value> value) {
        std::unique_lock lock(mMutex);

        if (auto it = mCacheMap.find(key); it != mCacheMap.end()) {
            it->second.entry->mValue = std::move(value);
            this->touchCache(it);

            return;
        }

        if (auto it = mHistoryMap.find(key); it != mHistoryMap.end()) {
            it->second.entry->mValue = std::move(value);
            this->accessHistory(key, it);

            return;
        }

        if (mHistoryCapacity == 0)
            return;

        if (mHistorys.size() >= mHistoryCapacity) {
            mHistoryMap.erase(mHistorys.back());
            mHistorys.pop_back();
        }

        auto entry = std::make_shared<CacheEntry>(std::move(value));
        entry->mAccessCount = 1;

        mHistorys.push_front(key);
        mHistoryMap.emplace(key, Slot{ std::move(entry), mHistorys.begin() });
    }

    void put(const Key& key, Value value) {
        put(key, std::make_shared<Value>(std::move(value)));
    }

    template <typename Modifier>
        requires std::invocable<Modifier&, std::shared_ptr<Value>&>
    bool update(const Key& key, Modifier&& modifier) {
        std::unique_lock lock(mMutex);

        if (auto it = mCacheMap.find(key); it != mCacheMap.end()) {
            modifier(it->second.entry->mValue);
            this->touchCache(it);

            return true;
        }

        if (auto it = mHistoryMap.find(key); it != mHistoryMap.end()) {
            modifier(it->second.entry->mValue);
            this->accessHistory(key, it);

            return true;
        }

        return false;
    }

    bool contains(const Key& key) const {
        std::shared_lock lock(mMutex);

        return mCacheMap.contains(key);
    }

    bool erase(const Key& key) {
        std::unique_lock lock(mMutex);

        bool found = false;

        if (auto it = mCacheMap.find(key); it != mCacheMap.end()) {
            mCaches.erase(it->second.position);
            mCacheMap.erase(it);

            found = true;
        }

        if (auto it = mHistoryMap.find(key); it != mHistoryMap.end()) {
            mHistorys.erase(it->second.position);
            mHistoryMap.erase(it);

            found = true;
        }

        return found;
    }

    void clear() {
        std::unique_lock lock(mMutex);

        mCaches.clear();
        mCacheMap.clear();
        mHistorys.clear();
        mHistoryMap.clear();
    }

    size_t k() const {
        return mK;
    }

    bool empty() const {
        std::shared_lock lock(mMutex);
        return mCaches.empty() && mHistorys.empty();
    }

    std::vector<Key> caches() const {
        std::shared_lock lock(mMutex);
        return std::vector<Key>(mCaches.begin(), mCaches.end());
    }

    std::vector<Key> historys() const {
        std::shared_lock lock(mMutex);
        return std::vector<Key>(mHistorys.begin(), mHistorys.end());
    }
};
