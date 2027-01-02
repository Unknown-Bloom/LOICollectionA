#include <algorithm>
#include <cstdint>
#include <utility>

#include "SandboxExecutor.h"
#include "SandboxScheduler.h"

namespace loic::test {
    namespace {
        struct SandboxTimerState {
            SandboxScheduler* scheduler = nullptr;
            NodeId nodeId = 0;
            std::shared_ptr<SandboxExecutorState> executorState;
            std::function<void()> fn;
            bool cancelled = false;
        };

        class SandboxTimer final
            : public LOICollection::data::sync::service_detail::ITimer {
        public:
            SandboxTimer(
                std::shared_ptr<SandboxTimerState> state,
                std::shared_ptr<ScheduledEvent> event
            )
                : mState(std::move(state)), mEvent(std::move(event)) {}

            void cancel() override {
                if (this->mState)
                    this->mState->cancelled = true;
                if (this->mEvent)
                    this->mEvent->cancelled = true;
            }

        private:
            std::shared_ptr<SandboxTimerState> mState;
            std::shared_ptr<ScheduledEvent> mEvent;
        };
    }

    SandboxExecutor::SandboxExecutor(
        std::shared_ptr<SandboxNodeContext> context,
        std::shared_ptr<SandboxExecutorState> state
    )
        : mContext(std::move(context)), mState(std::move(state)) {}

    ll::Expected<void> SandboxExecutor::start() {
        if (this->mState)
            this->mState->stopped.store(false);
        return {};
    }

    void SandboxExecutor::stop() {
        if (this->mState)
            this->mState->stopped.store(true);
    }

    void SandboxExecutor::postWorker(std::function<void()> fn) {
        if (!fn || !this->mContext || !this->mContext->scheduler || !this->mState)
            return;
        auto& scheduler = *this->mContext->scheduler;
        scheduler.requireTask("SandboxExecutor::postWorker");
        if (this->mState->stopped.load())
            return;
        auto state = this->mState;
        auto nodeId = this->mContext->nodeId;
        scheduler.spawn(nodeId, [state, fn = std::move(fn)]() mutable -> void {
            if (state->stopped.load())
                return;
            if (fn)
                fn();
        });
    }

    void SandboxExecutor::postIo(std::function<void()> fn) {
        if (!fn || !this->mContext || !this->mContext->scheduler || !this->mState)
            return;
        auto& scheduler = *this->mContext->scheduler;
        scheduler.requireTask("SandboxExecutor::postIo");
        if (this->mState->stopped.load())
            return;
        auto state = this->mState;
        auto nodeId = this->mContext->nodeId;
        scheduler.spawn(nodeId, [state, fn = std::move(fn)]() mutable -> void {
            if (state->stopped.load())
                return;
            if (fn)
                fn();
        });
    }

    std::shared_ptr<LOICollection::data::sync::service_detail::ITimer> SandboxExecutor::schedule(
        std::int64_t delayMs, std::function<void()> fn
    ) {
        if (!this->mContext || !this->mContext->scheduler || !this->mState)
            return {};
        auto& scheduler = *this->mContext->scheduler;
        scheduler.requireTask("SandboxExecutor::schedule");
        if (this->mState->stopped.load())
            return {};
        auto state = std::make_shared<SandboxTimerState>();
        state->scheduler = &scheduler;
        state->nodeId = this->mContext->nodeId;
        state->executorState = this->mState;
        state->fn = std::move(fn);
        auto when = scheduler.nowMs() + std::max<std::int64_t>(0, delayMs);
        auto event = scheduler.scheduleEvent(when, [state]() -> void {
            if (state->cancelled || (state->executorState && state->executorState->stopped.load()))
                return;
            auto fn = std::move(state->fn);
            state->fn = {};
            if (!fn)
                return;
            auto execState = state->executorState;
            state->scheduler->spawn(
                state->nodeId,
                [execState, fn = std::move(fn)]() mutable -> void {
                    if (execState && execState->stopped.load())
                        return;
                    fn();
                }
            );
        });
        return std::make_shared<SandboxTimer>(state, event);
    }

    std::shared_ptr<SandboxExecutorState> SandboxExecutor::state() const noexcept {
        return this->mState;
    }

    SandboxExecutorFactory::SandboxExecutorFactory(std::shared_ptr<SandboxNodeContext> context)
        : mContext(std::move(context)) {}

    std::shared_ptr<LOICollection::data::sync::service_detail::ISyncExecutor>
    SandboxExecutorFactory::create(int, int) {
        auto state = std::make_shared<SandboxExecutorState>();
        this->mContext->state = state;
        return std::make_shared<SandboxExecutor>(this->mContext, state);
    }
}
