#include <algorithm>
#include <chrono>
#include <list>
#include <mutex>
#include <string>
#include <unordered_map>

#include "LOICollectionA/include/server/Plugins/web/WebServer.h"

namespace LOICollection::server::Plugins {
    WebRateLimiter::WebRateLimiter(std::size_t maxEntries) : mMaxEntries(maxEntries > 0 ? maxEntries : 1024) {}

    WebRateLimiter::~WebRateLimiter() = default;

    bool WebRateLimiter::allow(const std::string& scope, const std::string& key, double capacity, double refillPerSecond, double cost) {
        return this->allowAt(scope, key, capacity, refillPerSecond, cost, Clock::now());
    }

    bool WebRateLimiter::allowAt(const std::string& scope, const std::string& key, double capacity, double refillPerSecond, double cost, Clock::time_point now) {
        std::string fullKey = scope + ":" + key;
        std::lock_guard lock(this->mMutex);

        auto it = this->mEntries.find(fullKey);
        if (it == this->mEntries.end()) {
            if (this->mEntries.size() >= this->mMaxEntries) {
                if (!this->mOrder.empty()) {
                    std::string oldest = std::move(this->mOrder.back());
                    this->mOrder.pop_back();
                    this->mEntries.erase(oldest);
                }
            }

            Bucket bucket;
            bucket.tokens = capacity;
            bucket.last = now;

            this->mOrder.push_front(fullKey);
            auto inserted = this->mEntries.emplace(fullKey, Entry{ bucket, this->mOrder.begin() });
            it = inserted.first;
        } else {
            this->mOrder.splice(this->mOrder.begin(), this->mOrder, it->second.position);
            it->second.position = this->mOrder.begin();
        }

        auto& bucket = it->second.bucket;
        double elapsed = std::chrono::duration<double>(now - bucket.last).count();
        if (elapsed > 0.0) {
            bucket.tokens = std::min(capacity, bucket.tokens + elapsed * refillPerSecond);
            bucket.last = now;
        }

        if (bucket.tokens + 1e-9 < cost)
            return false;

        bucket.tokens -= cost;
        return true;
    }

    void WebRateLimiter::clear() {
        std::lock_guard lock(this->mMutex);
        this->mEntries.clear();
        this->mOrder.clear();
    }

    std::size_t WebRateLimiter::size() const {
        std::lock_guard lock(this->mMutex);
        return this->mEntries.size();
    }
}
