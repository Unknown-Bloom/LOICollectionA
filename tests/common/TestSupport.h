#pragma once

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <latch>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace test_support {
    template <typename Fn>
    void runConcurrently(std::size_t threads, Fn&& fn) {
        std::latch ready(static_cast<std::ptrdiff_t>(threads));
        std::latch go(1);
        std::vector<std::thread> workers;
        workers.reserve(threads);

        for (std::size_t i = 0; i < threads; ++i) {
            workers.emplace_back([&, i]() mutable {
                ready.count_down();
                go.wait();
                fn(i);
            });
        }

        ready.wait();
        go.count_down();

        for (auto& worker : workers)
            worker.join();
    }

    template <typename Fn>
    void benchmark(std::string_view name, std::size_t iterations, Fn&& fn) {
        const auto started = std::chrono::steady_clock::now();

        for (std::size_t i = 0; i < iterations; ++i)
            fn(i);

        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started
        );

        const auto nsPerOp = elapsed.count() / static_cast<std::int64_t>(iterations);

        testing::Test::RecordProperty(std::string(name), nsPerOp);
    }
}
