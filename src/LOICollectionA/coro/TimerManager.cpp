#include <string>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>
#include <cstdint>
#include <utility>
#include <functional>
#include <exception>
#include <condition_variable>
#include <unordered_map>

#include "ll/api/coro/Executor.h"
#include "ll/api/data/CancellableCallback.h"

#include "LOICollectionA/coro/TimerManager.h"

struct TimerManager::State : std::enable_shared_from_this<State> {
    using Handle = std::shared_ptr<ll::data::CancellableCallback>;

    struct Token {
        std::atomic<bool> cancelled{ false };
        std::size_t running = 0;
    };

    struct Entry {
        Handle handle;
        std::shared_ptr<Token> token;
        std::uint64_t generation = 0;
    };

    explicit State(ll::coro::NonNullExecutorRef executorRef) : executor(executorRef) {}

    void fire(
        std::string id,
        std::shared_ptr<Token> token,
        std::uint64_t generation,
        std::shared_ptr<std::function<void()>> callback,
        bool repeat,
        ll::coro::Duration delay
    );

    bool install(
        const std::string& id,
        const std::shared_ptr<Token>& token,
        std::uint64_t generation,
        Handle handle
    ) {
        std::lock_guard lock(this->mutex);

        auto it = this->timers.find(id);
        if (token->cancelled.load(std::memory_order_relaxed)
            || it == this->timers.end()
            || it->second.generation != generation
            || it->second.token != token)
            return false;

        it->second.handle = std::move(handle);

        return true;
    }

    void detachAllLocked(std::vector<Handle>& handles) {
        handles.reserve(this->timers.size());
        for (auto& [_, entry] : this->timers) {
            entry.token->cancelled.store(true, std::memory_order_release);
            if (entry.handle)
                handles.emplace_back(std::move(entry.handle));
        }

        this->timers.clear();
    }

    std::vector<Handle> detachAll() {
        std::vector<Handle> handles;
        {
            std::lock_guard lock(this->mutex);
            this->detachAllLocked(handles);
        }

        return handles;
    }

    mutable std::mutex mutex;
    std::condition_variable cv;
    std::unordered_map<std::string, Entry> timers;
    std::size_t inFlight = 0;
    std::uint64_t nextGeneration = 0;

    std::reference_wrapper<const ll::coro::Executor> executor;
};

void TimerManager::State::fire(
    std::string id,
    std::shared_ptr<Token> token,
    std::uint64_t generation,
    std::shared_ptr<std::function<void()>> callback,
    bool repeat,
    ll::coro::Duration delay
) {
    {
        std::lock_guard lock(this->mutex);

        if (token->cancelled.load(std::memory_order_relaxed))
            return;

        auto it = this->timers.find(id);
        if (it == this->timers.end() || it->second.generation != generation || it->second.token != token)
            return;

        ++token->running;
        ++this->inFlight;
    }

    std::exception_ptr error;
    try {
        (*callback)();
    } catch (...) {
        error = std::current_exception();
    }

    bool reschedule = false;
    std::uint64_t nextGeneration = 0;
    const ll::coro::Executor* nextExecutor = nullptr;

    {
        std::lock_guard lock(this->mutex);

        --token->running;
        --this->inFlight;
        this->cv.notify_all();

        auto it = this->timers.find(id);
        if (it != this->timers.end() && it->second.generation == generation && it->second.token == token) {
            if (!error && repeat && !token->cancelled.load(std::memory_order_relaxed)) {
                reschedule = true;
                nextGeneration = ++this->nextGeneration;
                nextExecutor = &this->executor.get();

                it->second.generation = nextGeneration;
            } else {
                this->timers.erase(it);
            }
        }
    }

    if (reschedule) {
        auto next = std::make_shared<std::function<void()>>(
            [weak = weak_from_this(), id, token, nextGeneration, callback, repeat, delay]() -> void {
                if (auto self = weak.lock())
                    self->fire(id, token, nextGeneration, callback, repeat, delay);
            }
        );

        auto handle = nextExecutor->executeAfter([next]() -> void { (*next)(); }, delay);

        if (!this->install(id, token, nextGeneration, handle) && handle)
            handle->cancel();
    }

    if (error)
        std::rethrow_exception(error);
}

TimerManager::TimerManager(ll::coro::NonNullExecutorRef executor)
    : mState(std::make_shared<State>(executor)) {}

TimerManager::~TimerManager() {
    this->cancelAll();
}

void TimerManager::startTimer(std::string id, ll::coro::Duration delay, std::function<void()> callback, bool repeat) {
    auto cb = std::make_shared<std::function<void()>>(std::move(callback));

    std::shared_ptr<State::Token> token;
    std::shared_ptr<ll::data::CancellableCallback> previous;
    std::uint64_t generation = 0;
    const ll::coro::Executor* executor = nullptr;

    {
        std::lock_guard lock(this->mState->mutex);

        if (auto it = this->mState->timers.find(id); it != this->mState->timers.end()) {
            it->second.token->cancelled.store(true, std::memory_order_release);
            previous = std::move(it->second.handle);
            this->mState->timers.erase(it);
        }

        token = std::make_shared<State::Token>();
        generation = ++this->mState->nextGeneration;
        this->mState->timers.emplace(id, State::Entry{ nullptr, token, generation });
        executor = &this->mState->executor.get();
    }

    if (previous)
        previous->cancel();

    auto weakState = std::weak_ptr<State>(this->mState);
    auto handle = executor->executeAfter(
        [weakState, id, token, generation, cb, repeat, delay]() -> void {
            if (auto state = weakState.lock())
                state->fire(id, token, generation, cb, repeat, delay);
        },
        delay
    );

    if (!this->mState->install(id, token, generation, handle) && handle)
        handle->cancel();
}

void TimerManager::schedule(std::string id, ll::coro::Duration delay, std::function<void()> callback) {
    this->startTimer(std::move(id), delay, std::move(callback), false);
}

void TimerManager::loopSchedule(std::string id, ll::coro::Duration delay, std::function<void()> callback) {
    this->startTimer(std::move(id), delay, std::move(callback), true);
}

bool TimerManager::cancel(const std::string& id) {
    std::shared_ptr<ll::data::CancellableCallback> handle;

    {
        std::lock_guard lock(this->mState->mutex);

        auto it = this->mState->timers.find(id);
        if (it == this->mState->timers.end())
            return false;

        it->second.token->cancelled.store(true, std::memory_order_release);
        handle = std::move(it->second.handle);
        this->mState->timers.erase(it);
    }

    if (handle)
        handle->cancel();

    return true;
}

void TimerManager::cancelAndWait(const std::string& id) {
    std::shared_ptr<State::Token> token;
    std::shared_ptr<ll::data::CancellableCallback> handle;

    {
        std::lock_guard lock(this->mState->mutex);

        auto it = this->mState->timers.find(id);
        if (it == this->mState->timers.end())
            return;

        token = it->second.token;
        token->cancelled.store(true, std::memory_order_release);
        handle = std::move(it->second.handle);
        this->mState->timers.erase(it);
    }

    if (handle)
        handle->cancel();

    std::unique_lock lock(this->mState->mutex);
    this->mState->cv.wait(lock, [&token]() -> bool { return token->running == 0; });
}

void TimerManager::cancelAll() {
    for (auto& handle : this->mState->detachAll())
        handle->cancel();
}

void TimerManager::cancelAndWaitAll() {
    for (;;) {
        this->cancelAll();

        std::unique_lock lock(this->mState->mutex);
        this->mState->cv.wait(lock, [this]() -> bool { return this->mState->inFlight == 0; });

        if (this->mState->timers.empty())
            return;
    }
}

bool TimerManager::has(const std::string& id) const {
    std::lock_guard lock(this->mState->mutex);

    return this->mState->timers.find(id) != this->mState->timers.end();
}

void TimerManager::remove(const std::string& id) {
    (void)this->cancel(id);
}

void TimerManager::setExecutor(ll::coro::NonNullExecutorRef executor) {
    std::vector<std::shared_ptr<ll::data::CancellableCallback>> handles;

    {
        std::lock_guard lock(this->mState->mutex);

        this->mState->detachAllLocked(handles);
        this->mState->executor = std::ref(executor);
    }

    for (auto& handle : handles)
        handle->cancel();
}

ll::coro::NonNullExecutorRef TimerManager::getExecutor() const {
    std::lock_guard lock(this->mState->mutex);

    return this->mState->executor.get();
}
