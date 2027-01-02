#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/internal/SyncExecutor.h"

namespace LOICollection::data::sync::service_detail {
    class AsioExecutor final : public ISyncExecutor {
    public:
        LOICOLLECTION_A_API AsioExecutor(int ioThreads, int workerThreads);
        LOICOLLECTION_A_API ~AsioExecutor() override;

        LOICOLLECTION_A_API ll::Expected<void> start() override;
        LOICOLLECTION_A_API void stop() override;
        LOICOLLECTION_A_API void postWorker(std::function<void()> fn) override;
        LOICOLLECTION_A_API void postIo(std::function<void()> fn) override;
        LOICOLLECTION_A_API std::shared_ptr<ITimer> schedule(std::int64_t delayMs, std::function<void()> fn) override;

    private:
        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };

    class AsioExecutorFactory final : public ISyncExecutorFactory {
    public:
        LOICOLLECTION_A_API std::shared_ptr<ISyncExecutor> create(int ioThreads, int workerThreads) override;
    };
}
