#pragma once

#include <chrono>
#include <mutex>
#include <functional>

class Throttle {
public:
    using Clock = std::chrono::steady_clock;
    using Duration = std::chrono::milliseconds;

    explicit Throttle(Duration interval) : mInterval(interval) {
        mLastExecution = Clock::now() - mInterval;
    }

    ~Throttle() = default;

    bool allow() {
        std::lock_guard lock(this->mMutex);

        auto now = Clock::now();
        if (now - mLastExecution < mInterval)
            return false;

        mLastExecution = now;

        return true;
    }

    template <typename Func, typename... Args>
    bool operator()(Func&& func, Args&&... args) {
        if (!this->allow())
            return false;

        std::invoke(std::forward<Func>(func), std::forward<Args>(args)...);

        return true;
    }

    void reset() {
        std::lock_guard lock(this->mMutex);

        mLastExecution = Clock::now() - mInterval;
    }

    void setInterval(Duration interval) {
        std::lock_guard lock(this->mMutex);

        mInterval = interval;
        mLastExecution = Clock::now() - mInterval;
    }

    [[nodiscard]] Duration getInterval() const {
        std::lock_guard lock(this->mMutex);

        return mInterval;
    }

    [[nodiscard]] std::chrono::time_point<Clock> getLastExecution() const {
        std::lock_guard lock(this->mMutex);

        return mLastExecution;
    }

private:
    Duration mInterval;
    std::chrono::time_point<Clock> mLastExecution;
    mutable std::mutex mMutex;
};
