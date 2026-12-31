#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <string>

#include "common/TestSupport.h"

#include "LOICollectionA/base/Cache.h"
#include "LOICollectionA/base/ServiceContainer.h"
#include "LOICollectionA/base/Throttle.h"

using namespace std::chrono_literals;

namespace base_benchmark_test {
    struct Service {
        virtual ~Service() = default;
        [[nodiscard]] virtual int value() const = 0;
    };

    struct ServiceImpl final : Service {
        int mValue;

        explicit ServiceImpl(int value) : mValue(value) {}

        [[nodiscard]] int value() const override {
            return this->mValue;
        }
    };
}

TEST(ServiceContainerBenchmarkTest, GetServiceHit) {
    using namespace base_benchmark_test;

    ServiceContainer container;
    auto service = std::make_shared<ServiceImpl>(1);
    container.registerInstance<Service>(service, "shared");

    std::size_t hits = 0;

    test_support::benchmark("ServiceContainer.getService", 100'000, [&](std::size_t) {
        if (container.getService<Service>("shared") == service)
            ++hits;
    });

    EXPECT_EQ(hits, 100'000u);
}

TEST(ServiceContainerBenchmarkTest, IsRegistered) {
    using namespace base_benchmark_test;

    ServiceContainer container;
    container.registerInstance<Service>(std::make_shared<ServiceImpl>(1), "shared");

    std::size_t hits = 0;

    test_support::benchmark("ServiceContainer.isRegistered", 100'000, [&](std::size_t) {
        if (container.isRegistered<Service>("shared"))
            ++hits;
    });

    EXPECT_EQ(hits, 100'000u);
}

TEST(ServiceContainerBenchmarkTest, RegisterInstance) {
    using namespace base_benchmark_test;

    ServiceContainer container;
    auto service = std::make_shared<ServiceImpl>(1);

    test_support::benchmark("ServiceContainer.registerInstance", 50'000, [&](std::size_t) {
        container.registerInstance<Service>(service, "shared");
    });
}

TEST(ServiceContainerBenchmarkTest, GetServiceNames) {
    using namespace base_benchmark_test;

    ServiceContainer container;

    for (int i = 0; i < 16; ++i)
        container.registerInstance<Service>(std::make_shared<ServiceImpl>(i), "service_" + std::to_string(i));

    std::size_t total = 0;

    test_support::benchmark("ServiceContainer.getServiceNames", 10'000, [&](std::size_t) {
        total += container.getServiceNames<Service>().size();
    });

    EXPECT_EQ(total, 10'000u * 16u);
}

TEST(ThrottleBenchmarkTest, AllowRejected) {
    Throttle throttle(60s);

    ASSERT_TRUE(throttle.allow());

    std::size_t rejected = 0;

    test_support::benchmark("Throttle.allowRejected", 100'000, [&](std::size_t) {
        if (!throttle.allow())
            ++rejected;
    });

    EXPECT_EQ(rejected, 100'000u);
}

TEST(ThrottleBenchmarkTest, GetInterval) {
    Throttle throttle(250ms);
    std::size_t total = 0;

    test_support::benchmark("Throttle.getInterval", 100'000, [&](std::size_t) {
        total += static_cast<std::size_t>(throttle.getInterval().count());
    });

    EXPECT_EQ(total, 100'000u * 250u);
}

TEST(LRUCacheBenchmarkTest, GetHit) {
    LRUCache<int, int> cache(1024);

    for (int i = 0; i < 512; ++i)
        cache.put(i, std::make_shared<int>(i));

    std::size_t hits = 0;

    test_support::benchmark("LRUCache.getHit", 100'000, [&](std::size_t i) {
        if (cache.get(static_cast<int>(i & 511)).has_value())
            ++hits;
    });

    EXPECT_EQ(hits, 100'000u);
}

TEST(LRUCacheBenchmarkTest, PutWithEviction) {
    LRUCache<int, int> cache(1024);
    auto value = std::make_shared<int>(7);

    test_support::benchmark("LRUCache.putEvict", 50'000, [&](std::size_t i) {
        cache.put(static_cast<int>(i), value);
    });

    EXPECT_EQ(cache.size(), 1024u);
}

TEST(LRUCacheBenchmarkTest, Update) {
    LRUCache<int, int> cache(1024);

    for (int i = 0; i < 512; ++i)
        cache.put(i, std::make_shared<int>(i));

    auto value = std::make_shared<int>(0);
    std::size_t updated = 0;

    test_support::benchmark("LRUCache.update", 50'000, [&](std::size_t i) {
        if (cache.update(static_cast<int>(i & 511), [&value](std::shared_ptr<int>& slot) -> void {
            slot = value;
        }))
            ++updated;
    });

    EXPECT_EQ(updated, 50'000u);
}

TEST(LRUKCacheBenchmarkTest, GetHit) {
    LRUKCache<int, int> cache(1024, 1024, 2);

    for (int i = 0; i < 512; ++i) {
        cache.put(i, std::make_shared<int>(i));
        cache.get(i);
    }

    std::size_t hits = 0;

    test_support::benchmark("LRUKCache.getHit", 100'000, [&](std::size_t i) {
        if (cache.get(static_cast<int>(i & 511)).has_value())
            ++hits;
    });

    EXPECT_EQ(hits, 100'000u);
}

TEST(LRUKCacheBenchmarkTest, PutWithEviction) {
    LRUKCache<int, int> cache(1024, 1024, 2);
    auto value = std::make_shared<int>(7);

    test_support::benchmark("LRUKCache.putEvict", 50'000, [&](std::size_t i) {
        cache.put(static_cast<int>(i), value);
    });

    EXPECT_LE(cache.caches().size(), 1024u);
    EXPECT_LE(cache.historys().size(), 1024u);
}
