#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <asio.hpp>
#include <asio/thread_pool.hpp>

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
        asio::io_context mIo;
        std::unique_ptr<asio::executor_work_guard<asio::io_context::executor_type>> mWork;
        std::shared_ptr<asio::thread_pool> mWorkers;
        std::vector<std::thread> mIoThreads;
        std::mutex mMutex;
        int mIoThreadCount = 2;
        int mWorkerThreadCount = 4;
        bool mStarted = false;
    };

    class AsioExecutorFactory final : public ISyncExecutorFactory {
    public:
        std::shared_ptr<ISyncExecutor> create(int ioThreads, int workerThreads) override;
    };
}
