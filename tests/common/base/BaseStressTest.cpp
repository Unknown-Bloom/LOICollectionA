#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>

#include "common/TestSupport.h"

#include "LOICollectionA/base/Cache.h"
#include "LOICollectionA/base/ServiceContainer.h"
#include "LOICollectionA/base/Throttle.h"

using namespace std::chrono_literals;

namespace base_stress_test {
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

TEST(ServiceContainerStressTest, ConcurrentMixedReadWriteAndRemoveStaySafe) {
    using namespace base_stress_test;

    ServiceContainer container;
    container.registerInstance<Service>(std::make_shared<ServiceImpl>(1), "base");

    std::atomic<int> failures{ 0 };

    test_support::runConcurrently(8, [&](std::size_t thread) {
        if (thread < 4) {
            for (int i = 0; i < 3000; ++i) {
                auto service = container.getService<Service>("base");
                if (!service || service->value() != 1)
                    failures.fetch_add(1, std::memory_order_relaxed);

                if (!container.isRegistered<Service>("base"))
                    failures.fetch_add(1, std::memory_order_relaxed);

                if (container.getServiceNames<Service>().empty())
                    failures.fetch_add(1, std::memory_order_relaxed);

                std::string name = "base_stress_" + std::to_string((thread + i) % 2) + "_" + std::to_string(i % 16);
                if (auto dynamic = container.getService<Service>(name); dynamic && dynamic->value() != 2)
                    failures.fetch_add(1, std::memory_order_relaxed);
            }
            return;
        }

        if (thread < 6) {
            for (int i = 0; i < 800; ++i) {
                std::string name = "base_stress_" + std::to_string(thread - 4) + "_" + std::to_string(i % 16);
                container.registerInstance<Service>(std::make_shared<ServiceImpl>(2), name);

                auto service = container.getService<Service>(name);
                if (!service || service->value() != 2)
                    failures.fetch_add(1, std::memory_order_relaxed);
            }
            return;
        }

        for (int i = 0; i < 800; ++i) {
            std::string name = "base_stress_" + std::to_string(thread - 6) + "_" + std::to_string(i % 16);
            container.removeService<Service>(name);
            (void)container.isRegistered<Service>(name);
        }
    });

    EXPECT_EQ(failures.load(), 0);

    container.clear();
    EXPECT_FALSE(container.isRegistered<Service>("base"));
}

TEST(ServiceContainerStressTest, ConcurrentClearAndQueriesStaySafe) {
    using namespace base_stress_test;

    ServiceContainer container;
    std::atomic<int> failures{ 0 };

    test_support::runConcurrently(6, [&](std::size_t thread) {
        for (int i = 0; i < 2000; ++i) {
            std::string name = "clear_" + std::to_string(i % 8);

            if (thread == 0) {
                container.registerInstance<Service>(std::make_shared<ServiceImpl>(1), name);
                if (i % 20 == 0)
                    container.clear();
                continue;
            }

            auto service = container.getService<Service>(name);
            if (service && service->value() != 1)
                failures.fetch_add(1, std::memory_order_relaxed);

            (void)container.isRegistered<Service>(name);
            (void)container.getServiceNames<Service>();
        }
    });

    EXPECT_EQ(failures.load(), 0);
}

TEST(ThrottleStressTest, ConcurrentOperatorExecutesCallbackOnce) {
    Throttle throttle(60s);
    std::atomic<int> executed{ 0 };

    test_support::runConcurrently(8, [&](std::size_t) {
        for (int i = 0; i < 2000; ++i)
            throttle([&]() -> void { executed.fetch_add(1, std::memory_order_relaxed); });
    });

    EXPECT_EQ(executed.load(), 1);
}

TEST(ThrottleStressTest, ConcurrentConfigurationAndQueriesStayConsistent) {
    Throttle throttle(150ms);
    std::atomic<int> failures{ 0 };

    test_support::runConcurrently(6, [&](std::size_t thread) {
        if (thread < 2) {
            for (int i = 0; i < 3000; ++i) {
                throttle.setInterval(std::chrono::milliseconds(100 + (i % 100)));
                throttle.reset();
            }
            return;
        }

        if (thread < 4) {
            for (int i = 0; i < 3000; ++i)
                (void)throttle.allow();
            return;
        }

        for (int i = 0; i < 3000; ++i) {
            auto interval = throttle.getInterval();
            if (interval < 100ms || interval > 199ms)
                failures.fetch_add(1, std::memory_order_relaxed);

            (void)throttle.getLastExecution();
        }
    });

    EXPECT_EQ(failures.load(), 0);

    throttle.setInterval(250ms);
    EXPECT_EQ(throttle.getInterval(), 250ms);
}

TEST(LRUCacheStressTest, ConcurrentMixedOperationsStayConsistent) {
    LRUCache<int, int> cache(64);
    std::atomic<int> failures{ 0 };

    test_support::runConcurrently(8, [&](std::size_t thread) {
        for (int i = 0; i < 3000; ++i) {
            int key = static_cast<int>((i * 7 + thread * 13) % 256);

            switch (i % 5) {
            case 0:
            case 1:
                cache.put(key, std::make_shared<int>(key));
                break;
            case 2: {
                auto value = cache.get(key);
                if (value.has_value() && **value != key)
                    failures.fetch_add(1, std::memory_order_relaxed);
                break;
            }
            case 3:
                (void)cache.update(key, [key](std::shared_ptr<int>& value) -> void {
                    value = std::make_shared<int>(key);
                });
                break;
            default:
                cache.erase(key);
                break;
            }

            if (i % 11 == 0) {
                (void)cache.caches();
                (void)cache.contains(key);
                (void)cache.size();
            }
        }
    });

    EXPECT_EQ(failures.load(), 0);
    EXPECT_LE(cache.size(), 64u);
}

TEST(LRUKCacheStressTest, ConcurrentMixedOperationsStayConsistent) {
    LRUKCache<int, int> cache(32, 32, 2);
    std::atomic<int> failures{ 0 };

    test_support::runConcurrently(8, [&](std::size_t thread) {
        for (int i = 0; i < 2500; ++i) {
            int key = static_cast<int>((i * 5 + thread * 17) % 128);

            switch (i % 6) {
            case 0:
                cache.put(key, std::make_shared<int>(key));
                break;
            case 1:
            case 2: {
                auto value = cache.get(key);
                if (value.has_value() && **value != key)
                    failures.fetch_add(1, std::memory_order_relaxed);
                break;
            }
            case 3:
                (void)cache.update(key, [key](std::shared_ptr<int>& value) -> void {
                    value = std::make_shared<int>(key);
                });
                break;
            case 4:
                cache.erase(key);
                break;
            default:
                (void)cache.caches();
                (void)cache.historys();
                (void)cache.empty();
                break;
            }
        }
    });

    EXPECT_EQ(failures.load(), 0);
    EXPECT_EQ(cache.k(), 2u);
    EXPECT_LE(cache.caches().size(), 32u);
    EXPECT_LE(cache.historys().size(), 32u);
}
