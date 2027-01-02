#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <oatpp/core/async/Lock.hpp>
#include <oatpp/core/async/Coroutine.hpp>

#include <ll/api/thread/ServerThreadExecutor.h>

#include "LOICollectionA/include/server/Plugins/web/WebDispatch.h"

namespace LOICollection::server::Plugins {
    class WebDispatchSlot {
    public:
        WebDispatchSlot() {
            this->lock.lock();
        }

        void complete(WebDispatchOutcome value) {
            bool notify = false;
            {
                std::lock_guard lock(this->mMutex);
                if (this->mCompleted)
                    return;
                this->mCompleted = true;
                this->mOutcome = std::move(value);
                notify = true;
            }

            if (notify)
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

                    auto earliest = this->pending.front().deadline;
                    for (const auto& entry : this->pending) {
                        if (entry.deadline < earliest)
                            earliest = entry.deadline;
                    }

                    auto now = std::chrono::steady_clock::now();
                    if (now < earliest) {
                        this->cv.wait_until(lock, earliest);
                        continue;
                    }

                    for (auto it = this->pending.begin(); it != this->pending.end();) {
                        if (it->deadline <= now) {
                            expired.push_back(std::move(it->slot));
                            it = this->pending.erase(it);
                        } else {
                            ++it;
                        }
                    }
                }

                for (auto& slot : expired) {
                    WebDispatchOutcome timeout;
                    timeout.ok = false;
                    timeout.status = 504;
                    timeout.code = "request_timeout";
                    timeout.message = "Game thread did not respond in time";
                    slot->complete(std::move(timeout));
                }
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
                WebDispatchOutcome outcome;
                outcome.ok = false;
                outcome.status = 503;
                outcome.code = "internal_error";
                outcome.message = "Web dispatch is stopped";
                slot->complete(std::move(outcome));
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
                outcome.ok = false;
                outcome.status = 500;
                outcome.code = "internal_error";
                outcome.message = "Internal error";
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

        for (auto& slot : remaining) {
            WebDispatchOutcome outcome;
            outcome.ok = false;
            outcome.status = 504;
            outcome.code = "request_timeout";
            outcome.message = "Game thread did not respond in time";
            slot->complete(std::move(outcome));
        }
    }

    std::size_t WebDispatch::pending() const {
        std::lock_guard lock(this->mImpl->mutex);
        return this->mImpl->pending.size();
    }
}
