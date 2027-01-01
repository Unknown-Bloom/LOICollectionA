#pragma once

#include <cstdint>
#include <limits>

namespace LOICollection::data::sync {
    class SyncRateLimiter {
    public:
        explicit SyncRateLimiter(std::uint64_t bytesPerSecond = 0) noexcept
            : mRate(bytesPerSecond), mTokens(static_cast<double>(bytesPerSecond)) {}

        void configure(std::uint64_t bytesPerSecond, std::int64_t nowMs = 0) noexcept {
            this->mRate = bytesPerSecond;
            this->mTokens = static_cast<double>(bytesPerSecond);
            this->mLastMs = nowMs;
        }

        [[nodiscard]] std::uint64_t bytesPerSecond() const noexcept {
            return this->mRate;
        }

        [[nodiscard]] bool unlimited() const noexcept {
            return this->mRate == 0;
        }

        [[nodiscard]] std::uint64_t available(std::int64_t nowMs) noexcept {
            if (this->mRate == 0)
                return std::numeric_limits<std::uint64_t>::max();
            this->refill(nowMs);
            return static_cast<std::uint64_t>(this->mTokens);
        }

        [[nodiscard]] bool tryAcquire(std::uint64_t bytes, std::int64_t nowMs) noexcept {
            if (this->mRate == 0 || bytes == 0)
                return true;
            this->refill(nowMs);
            double const capacity = static_cast<double>(this->mRate);
            if (bytes > this->mRate) {
                if (this->mTokens + 1e-9 < capacity)
                    return false;
                this->mTokens = 0.0;
                return true;
            }
            double const cost = static_cast<double>(bytes);
            if (this->mTokens + 1e-9 < cost)
                return false;
            this->mTokens -= cost;
            return true;
        }

    private:
        void refill(std::int64_t nowMs) noexcept {
            if (nowMs > this->mLastMs) {
                auto const elapsed = static_cast<double>(nowMs - this->mLastMs);
                this->mTokens += elapsed * static_cast<double>(this->mRate) / 1000.0;
                if (this->mTokens > static_cast<double>(this->mRate))
                    this->mTokens = static_cast<double>(this->mRate);
                this->mLastMs = nowMs;
                return;
            }
            if (nowMs < this->mLastMs)
                this->mLastMs = nowMs;
        }

        std::uint64_t mRate = 0;
        double mTokens = 0.0;
        std::int64_t mLastMs = 0;
    };
}
