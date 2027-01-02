#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include <ll/api/Expected.h>

namespace LOICollection::data::sync::service_detail {
    class ITimer {
    public:
        virtual ~ITimer() = default;

        virtual void cancel() = 0;
    };

    class ISyncExecutor {
    public:
        virtual ~ISyncExecutor() = default;

        virtual ll::Expected<void> start() = 0;
        virtual void stop() = 0;
        virtual void postWorker(std::function<void()> fn) = 0;
        virtual void postIo(std::function<void()> fn) = 0;
        virtual std::shared_ptr<ITimer> schedule(std::int64_t delayMs, std::function<void()> fn) = 0;
    };

    class ISyncExecutorFactory {
    public:
        virtual ~ISyncExecutorFactory() = default;

        virtual std::shared_ptr<ISyncExecutor> create(int ioThreads, int workerThreads) = 0;
    };
}
