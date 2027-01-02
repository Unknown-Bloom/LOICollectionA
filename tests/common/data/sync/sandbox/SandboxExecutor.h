#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>

#include "LOICollectionA/data/sync/internal/SyncExecutor.h"
#include "SandboxScheduler.h"

namespace loic::test {
    class SandboxRandom;
    class SandboxNetwork;

    struct SandboxExecutorState {
        std::atomic<bool> stopped{ false };
    };

    struct SandboxNodeContext {
        SandboxScheduler* scheduler = nullptr;
        SandboxRandom* random = nullptr;
        SandboxNetwork* network = nullptr;
        NodeId nodeId = 0;
        std::shared_ptr<SandboxExecutorState> state;
    };

    class SandboxExecutor final : public LOICollection::data::sync::service_detail::ISyncExecutor {
    public:
        SandboxExecutor(
            std::shared_ptr<SandboxNodeContext> context,
            std::shared_ptr<SandboxExecutorState> state
        );

        ll::Expected<void> start() override;
        void stop() override;
        void postWorker(std::function<void()> fn) override;
        void postIo(std::function<void()> fn) override;
        std::shared_ptr<LOICollection::data::sync::service_detail::ITimer> schedule(
            std::int64_t delayMs, std::function<void()> fn
        ) override;

        std::shared_ptr<SandboxExecutorState> state() const noexcept;

    private:
        std::shared_ptr<SandboxNodeContext> mContext;
        std::shared_ptr<SandboxExecutorState> mState;
    };

    class SandboxExecutorFactory final
        : public LOICollection::data::sync::service_detail::ISyncExecutorFactory {
    public:
        explicit SandboxExecutorFactory(std::shared_ptr<SandboxNodeContext> context);

        std::shared_ptr<LOICollection::data::sync::service_detail::ISyncExecutor> create(
            int ioThreads, int workerThreads
        ) override;

    private:
        std::shared_ptr<SandboxNodeContext> mContext;
    };
}
