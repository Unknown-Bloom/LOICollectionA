#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <oatpp/async/Lock.hpp>
#include <oatpp/async/Coroutine.hpp>

#include <ll/api/thread/ServerThreadExecutor.h>

#include "LOICollectionA/include/server/Plugins/web/WebDispatch.h"

namespace LOICollection::server::Plugins {
    class WebDispatchSlot {
    public:
        WebDispatchSlot() {
            this->lock.lock();
        }

        void complete(WebDispatchOutcome value) {
            {
                std::lock_guard lock(this->mMutex);
                if (this->mCompleted)
                    return;
                this->mCompleted = true;
                this->mOutcome = std::move(value);
            }
            this->lock.unlock();
        }

        bool done() const {
            std::lock_guard lock(this->mMutex);
            return this->mCompleted;
        }

        WebDispatchOutcome outcome() const {
            std::lock_guard lock(this->mMutex);
            return this->mOutcome;
        }

        oatpp::async::Lock lock;

    private:
        mutable std::mutex mMutex;
        bool mCompleted = false;
        WebDispatchOutcome mOutcome;
    };

    struct WebDispatch::Impl {
        struct Pending {
            std::chrono::steady_clock::time_point deadline;
            std::shared_ptr<WebDispatchSlot> slot;
        };

        static WebDispatchOutcome timeoutOutcome() {
            return WebDispatchOutcome{
                .ok = false,
                .status = 504,
                .code = "request_timeout",
                .message = "Game thread did not respond in time"
            };
        }

        int timeoutMs = 3000;
        mutable std::mutex mutex;
        std::condition_variable cv;
        std::vector<Pending> pending;
        std::jthread thread;
        bool stopped = false;

        explicit Impl(int timeoutMs_) : timeoutMs(timeoutMs_) {
            this->thread = std::jthread([this]() -> void { this->loop(); });
        }

        void loop() {
            for (;;) {
                std::vector<std::shared_ptr<WebDispatchSlot>> expired;
                {
                    std::unique_lock lock(this->mutex);
                    if (this->stopped)
                        return;
                    if (this->pending.empty()) {
                        this->cv.wait(lock, [this]() -> bool {
                            return this->stopped || !this->pending.empty();
                        });
                        continue;
                    }

                    auto now = std::chrono::steady_clock::now();
                    if (now < this->pending.front().deadline) {
                        this->cv.wait_until(lock, this->pending.front().deadline);
                        continue;
                    }

                    auto expiredEnd = std::find_if(this->pending.begin(), this->pending.end(), [now](const Pending& entry) -> bool {
                        return entry.deadline > now;
                    });
                    expired.reserve(static_cast<std::size_t>(expiredEnd - this->pending.begin()));
                    for (auto it = this->pending.begin(); it != expiredEnd; ++it)
                        expired.push_back(std::move(it->slot));
                    this->pending.erase(this->pending.begin(), expiredEnd);
                }

                for (auto& slot : expired)
                    slot->complete(Impl::timeoutOutcome());
            }
        }
    };

    WebDispatch::WebDispatch(int timeoutMs) : mImpl(std::make_unique<Impl>(timeoutMs)) {}

    WebDispatch::~WebDispatch() {
        this->stop();
    }

    std::shared_ptr<WebDispatchSlot> WebDispatch::submit(std::function<WebDispatchOutcome()> task) {
        auto slot = std::make_shared<WebDispatchSlot>();

        {
            std::lock_guard lock(this->mImpl->mutex);
            if (this->mImpl->stopped) {
                slot->complete(WebDispatchOutcome{
                    .ok = false,
                    .status = 503,
                    .code = "internal_error",
                    .message = "Web dispatch is stopped"
                });
                return slot;
            }

            auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, this->mImpl->timeoutMs));
            this->mImpl->pending.push_back(Impl::Pending{ deadline, slot });
        }
        this->mImpl->cv.notify_all();

        ll::thread::ServerThreadExecutor::getDefault().execute([slot, task = std::move(task)]() mutable {
            WebDispatchOutcome outcome;
            try {
                outcome = task();
            } catch (...) {
                outcome = WebDispatchOutcome{ .ok = false, .status = 500, .code = "internal_error", .message = "Internal error" };
            }
            slot->complete(std::move(outcome));
        });

        return slot;
    }

    bool WebDispatch::done(const std::shared_ptr<WebDispatchSlot>& slot) {
        return slot && slot->done();
    }

    WebDispatchOutcome WebDispatch::take(const std::shared_ptr<WebDispatchSlot>& slot) {
        if (!slot)
            return {};
        return slot->outcome();
    }

    oatpp::async::Action WebDispatch::waitAsync(const std::shared_ptr<WebDispatchSlot>& slot) {
        if (!slot)
            return oatpp::async::Action::createActionByType(oatpp::async::Action::TYPE_FINISH);
        return slot->lock.waitAsync();
    }

    void WebDispatch::stop() {
        {
            std::lock_guard lock(this->mImpl->mutex);
            if (this->mImpl->stopped)
                return;
            this->mImpl->stopped = true;
        }
        this->mImpl->cv.notify_all();
        if (this->mImpl->thread.joinable())
            this->mImpl->thread.join();

        std::vector<std::shared_ptr<WebDispatchSlot>> remaining;
        {
            std::lock_guard lock(this->mImpl->mutex);
            for (auto& entry : this->mImpl->pending)
                remaining.push_back(std::move(entry.slot));
            this->mImpl->pending.clear();
        }

        for (auto& slot : remaining)
            slot->complete(Impl::timeoutOutcome());
    }

    std::size_t WebDispatch::pending() const {
        std::lock_guard lock(this->mImpl->mutex);
        return this->mImpl->pending.size();
    }
}
