#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "LOICollectionA/data/sync/internal/SyncExecutor.h"

namespace LOICollection::data::sync::service_detail {
    class AsioExecutor final : public ISyncExecutor {
    public:
        AsioExecutor(int ioThreads, int workerThreads);
        ~AsioExecutor() override;

        ll::Expected<void> start() override;
        void stop() override;
        void postWorker(std::function<void()> fn) override;
        void postIo(std::function<void()> fn) override;
        std::shared_ptr<ITimer> schedule(std::int64_t delayMs, std::function<void()> fn) override;

    private:
        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };

    class AsioExecutorFactory final : public ISyncExecutorFactory {
    public:
        std::shared_ptr<ISyncExecutor> create(int ioThreads, int workerThreads) override;
    };
}
