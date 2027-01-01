#include <algorithm>
#include <exception>
#include <stdexcept>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "SandboxFiber.h"
#include "SandboxScheduler.h"

namespace loic::test {
    struct SandboxScheduler::Task {
        std::uint64_t id = 0;
        NodeId nodeId = 0;
        std::function<void()> fn;
        std::unique_ptr<SandboxFiber> fiber;
        bool finished = false;
        bool blocked = false;
        bool inSleepers = false;
        bool cancelled = false;
        bool host = false;
        std::uint64_t sleepToken = 0;
        std::uint64_t wakeSequence = 0;
        std::shared_ptr<ScheduledEvent> sleepEvent;
        std::string error;
    };

    thread_local SandboxScheduler::Task* SandboxScheduler::sCurrent = nullptr;

    bool SandboxScheduler::ReadyCompare::operator()(
        std::shared_ptr<Task> const& a, std::shared_ptr<Task> const& b
    ) const {
        return a->wakeSequence > b->wakeSequence;
    }

    bool SandboxScheduler::EventCompare::operator()(
        std::shared_ptr<ScheduledEvent> const& a, std::shared_ptr<ScheduledEvent> const& b
    ) const {
        if (a->timeMs != b->timeMs)
            return a->timeMs > b->timeMs;
        return a->sequence > b->sequence;
    }

    SandboxScheduler::SandboxScheduler(bool strict) : mStrict(strict) {}

    SandboxScheduler::~SandboxScheduler() = default;

    std::int64_t SandboxScheduler::nowMs() const noexcept {
        return this->mNowMs;
    }

    std::int64_t SandboxScheduler::wallMs() const noexcept {
        return this->mWallBaseMs + this->mNowMs;
    }

    bool SandboxScheduler::strict() const noexcept {
        return this->mStrict;
    }

    void SandboxScheduler::requireTask(char const* api) const {
        if (!this->mStrict)
            return;
        if (sCurrent != nullptr)
            return;
        ADD_FAILURE() << "Sandbox strict violation: " << api << " called outside a scheduled task";
        throw std::runtime_error(std::string("sandbox strict violation: ") + api);
    }

    bool SandboxScheduler::hasCurrentTask() const noexcept {
        return sCurrent != nullptr;
    }

    NodeId SandboxScheduler::currentTaskNode() const noexcept {
        return sCurrent ? sCurrent->nodeId : NodeId{ 0 };
    }

    std::shared_ptr<ScheduledEvent> SandboxScheduler::scheduleEvent(
        std::int64_t timeMs, std::function<void()> fn
    ) {
        if (timeMs < this->mNowMs)
            timeMs = this->mNowMs;
        auto event = std::make_shared<ScheduledEvent>();
        event->timeMs = timeMs;
        event->sequence = ++this->mEventSequence;
        event->fn = std::move(fn);
        this->mEvents.push(event);
        return event;
    }

    std::shared_ptr<SandboxScheduler::Task> SandboxScheduler::createTask(
        NodeId nodeId, std::function<void()> fn
    ) {
        auto task = std::make_shared<Task>();
        task->id = this->mNextTaskId++;
        task->nodeId = nodeId;
        task->fn = std::move(fn);
        task->fiber = std::make_unique<SandboxFiber>();
        auto* raw = task.get();
        task->fiber->start([this, raw]() -> void { this->runTaskBody(raw); });
        return task;
    }

    void SandboxScheduler::enqueueReady(std::shared_ptr<Task> task) {
        if (!task || task->finished || task->cancelled)
            return;
        task->wakeSequence = ++this->mWakeSequence;
        this->mReady.push(std::move(task));
    }

    void SandboxScheduler::runTaskBody(Task* task) {
        try {
            if (task->fn)
                task->fn();
        } catch (std::exception const& e) {
            task->error = e.what();
            this->recordEvent(task->nodeId, "task.error", task->error);
        } catch (...) {
            task->error = "unknown exception";
            this->recordEvent(task->nodeId, "task.error", task->error);
        }
        task->finished = true;
    }

    void SandboxScheduler::spawn(NodeId nodeId, std::function<void()> fn) {
        auto task = this->createTask(nodeId, std::move(fn));
        this->mTasks.emplace(task->id, task);
        this->enqueueReady(std::move(task));
    }

    void SandboxScheduler::runInline(NodeId nodeId, std::function<void()> fn) {
        auto task = this->createTask(nodeId, std::move(fn));
        task->host = true;
        auto id = task->id;
        this->mTasks.emplace(id, task);
        auto* raw = task.get();
        sCurrent = raw;
        try {
            raw->fiber->resume();
        } catch (...) {
            sCurrent = nullptr;
            this->mTasks.erase(id);
            throw;
        }
        sCurrent = nullptr;
        if (!raw->finished) {
            raw->cancelled = true;
            this->mTasks.erase(id);
            ADD_FAILURE() << "Sandbox control task blocked unexpectedly";
            throw std::runtime_error("sandbox control task blocked");
        }
        auto error = raw->error;
        this->mTasks.erase(id);
        if (!error.empty())
            throw std::runtime_error(error);
    }

    void SandboxScheduler::blockUntil(std::int64_t deadlineMs) {
        auto* task = sCurrent;
        if (!task || deadlineMs <= this->mNowMs)
            return;
        auto found = this->mTasks.find(task->id);
        if (found == this->mTasks.end())
            return;
        auto self = found->second;
        task->blocked = true;
        task->inSleepers = true;
        auto token = ++this->mSleepToken;
        task->sleepToken = token;
        std::weak_ptr<Task> weak = self;
        task->sleepEvent = this->scheduleEvent(deadlineMs, [this, weak, token]() -> void {
            auto locked = weak.lock();
            if (!locked || locked->finished || !locked->inSleepers || locked->sleepToken != token)
                return;
            locked->inSleepers = false;
            locked->blocked = false;
            locked->sleepEvent.reset();
            this->enqueueReady(locked);
        });
        this->mSleepers.emplace_back(self);
        task->fiber->yield();
    }

    void SandboxScheduler::wakeAllSleepers() {
        auto sleepers = std::move(this->mSleepers);
        this->mSleepers.clear();
        for (auto& weak : sleepers) {
            auto task = weak.lock();
            if (!task || task->finished || !task->inSleepers)
                continue;
            task->inSleepers = false;
            task->blocked = false;
            ++task->sleepToken;
            if (task->sleepEvent) {
                task->sleepEvent->cancelled = true;
                task->sleepEvent.reset();
            }
            this->enqueueReady(task);
        }
    }

    void SandboxScheduler::yieldCurrent() {
        auto* task = sCurrent;
        if (!task)
            return;
        auto found = this->mTasks.find(task->id);
        if (found == this->mTasks.end())
            return;
        auto self = found->second;
        task->blocked = true;
        this->enqueueReady(self);
        task->fiber->yield();
    }

    void SandboxScheduler::runFor(std::int64_t ms) {
        if (sCurrent != nullptr)
            throw std::logic_error("runFor cannot be called from inside a sandbox task");
        constexpr std::size_t kMaxOperations = 5'000'000;
        auto target = this->mNowMs + std::max<std::int64_t>(0, ms);
        std::size_t operations = 0;
        for (;;) {
            if (!this->mReady.empty()) {
                auto task = this->mReady.top();
                this->mReady.pop();
                if (!task || task->finished || task->cancelled)
                    continue;
                sCurrent = task.get();
                task->blocked = false;
                task->fiber->resume();
                sCurrent = nullptr;
                ++operations;
                if (operations > kMaxOperations) {
                    this->recordEvent(0, "scheduler.limit", "");
                    ADD_FAILURE() << "Sandbox scheduler exceeded operation limit in runFor";
                    throw std::runtime_error("sandbox scheduler operation limit exceeded");
                }
                if (task->finished)
                    this->mTasks.erase(task->id);
                continue;
            }
            if (this->mEvents.empty()) {
                this->mNowMs = target;
                break;
            }
            auto next = this->mEvents.top();
            if (next->timeMs > target) {
                this->mNowMs = target;
                break;
            }
            this->mNowMs = std::max(this->mNowMs, next->timeMs);
            while (!this->mEvents.empty() && this->mEvents.top()->timeMs <= this->mNowMs) {
                auto event = this->mEvents.top();
                this->mEvents.pop();
                if (event->cancelled)
                    continue;
                if (event->fn)
                    event->fn();
            }
        }
    }

    void SandboxScheduler::recordEvent(NodeId nodeId, std::string_view type, std::string_view key) {
        this->mEventLog.push_back(SandboxEventRecord{
            this->mNowMs, nodeId, std::string(type), std::string(key)
        });
    }

    std::vector<SandboxEventRecord> const& SandboxScheduler::events() const noexcept {
        return this->mEventLog;
    }
}
