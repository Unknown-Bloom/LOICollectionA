#include <atomic>
#include <chrono>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <asio.hpp>
#include <asio/thread_pool.hpp>

#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sync/internal/SyncAsioExecutor.h"

namespace LOICollection::data::sync::service_detail {
    namespace executor_detail {
        class AsioTimer final : public ITimer, public std::enable_shared_from_this<AsioTimer> {
        public:
            AsioTimer(asio::io_context& io, std::function<void()> fn)
                : mTimer(io), mFn(std::move(fn)) {}

            void arm(std::int64_t delayMs) {
                std::lock_guard lock(this->mMutex);
                this->mTimer.expires_after(std::chrono::milliseconds(delayMs > 0 ? delayMs : 0));
                auto self = this->shared_from_this();
                this->mTimer.async_wait([self](asio::error_code ec) -> void {
                    self->handleWait(ec);
                });
            }

            void cancel() override {
                std::lock_guard lock(this->mMutex);
                this->mCancelled = true;
                this->mTimer.cancel();
            }

        private:
            void handleWait(asio::error_code ec) {
                std::function<void()> fn;
                {
                    std::lock_guard lock(this->mMutex);
                    if (ec || this->mCancelled)
                        return;
                    fn = std::move(this->mFn);
                    this->mFn = {};
                }
                if (fn)
                    fn();
            }

            std::mutex mMutex;
            asio::steady_timer mTimer;
            std::function<void()> mFn;
            bool mCancelled = false;
        };
    }

    struct AsioExecutor::Impl {
        asio::io_context mIo;
        std::unique_ptr<asio::executor_work_guard<asio::io_context::executor_type>> mWork;
        std::shared_ptr<asio::thread_pool> mWorkers;
        std::vector<std::thread> mIoThreads;
        std::mutex mMutex;
        int mIoThreadCount = 2;
        int mWorkerThreadCount = 4;
        bool mStarted = false;

        Impl(int ioThreads, int workerThreads)
            : mIoThreadCount(ioThreads > 0 ? ioThreads : 2),
              mWorkerThreadCount(workerThreads > 0 ? workerThreads : 4) {}
    };

    AsioExecutor::AsioExecutor(int ioThreads, int workerThreads)
        : mImpl(makeOwned<Impl>(ioThreads, workerThreads)) {}

    AsioExecutor::~AsioExecutor() {
        this->stop();
    }

    ll::Expected<void> AsioExecutor::start() {
        std::lock_guard lock(this->mImpl->mMutex);
        if (this->mImpl->mStarted)
            return {};
        try {
            this->mImpl->mIo.restart();
            this->mImpl->mWork = std::make_unique<asio::executor_work_guard<asio::io_context::executor_type>>(
                asio::make_work_guard(this->mImpl->mIo)
            );
            this->mImpl->mWorkers = std::make_shared<asio::thread_pool>(
                static_cast<std::size_t>(this->mImpl->mWorkerThreadCount)
            );
            for (int i = 0; i < this->mImpl->mIoThreadCount; ++i)
                this->mImpl->mIoThreads.emplace_back([this]() -> void { this->mImpl->mIo.run(); });
            this->mImpl->mStarted = true;
        } catch (std::exception const& e) {
            if (this->mImpl->mWork)
                this->mImpl->mWork->reset();
            this->mImpl->mIo.stop();
            for (auto& thread : this->mImpl->mIoThreads)
                if (thread.joinable())
                    thread.join();
            this->mImpl->mIoThreads.clear();
            if (this->mImpl->mWorkers) {
                this->mImpl->mWorkers->join();
                this->mImpl->mWorkers.reset();
            }
            this->mImpl->mWork.reset();
            this->mImpl->mStarted = false;
            return ll::makeStringError(std::string("database sync executor start failed: ") + e.what());
        }
        return {};
    }

    void AsioExecutor::stop() {
        std::vector<std::thread> ioThreads;
        std::shared_ptr<asio::thread_pool> workers;
        {
            std::lock_guard lock(this->mImpl->mMutex);
            if (!this->mImpl->mStarted && !this->mImpl->mWork && !this->mImpl->mWorkers)
                return;
            if (this->mImpl->mWork)
                this->mImpl->mWork->reset();
            this->mImpl->mIo.stop();
            ioThreads = std::move(this->mImpl->mIoThreads);
            this->mImpl->mIoThreads.clear();
            workers = std::move(this->mImpl->mWorkers);
            this->mImpl->mStarted = false;
        }
        for (auto& thread : ioThreads)
            if (thread.joinable())
                thread.join();
        if (workers)
            workers->join();
        std::lock_guard lock(this->mImpl->mMutex);
        if (!this->mImpl->mStarted)
            this->mImpl->mWork.reset();
    }

    void AsioExecutor::postWorker(std::function<void()> fn) {
        if (!fn)
            return;
        std::lock_guard lock(this->mImpl->mMutex);
        if (!this->mImpl->mStarted || !this->mImpl->mWorkers)
            return;
        asio::post(*this->mImpl->mWorkers, std::move(fn));
    }

    void AsioExecutor::postIo(std::function<void()> fn) {
        if (!fn)
            return;
        asio::post(this->mImpl->mIo, std::move(fn));
    }

    std::shared_ptr<ITimer> AsioExecutor::schedule(std::int64_t delayMs, std::function<void()> fn) {
        auto timer = std::make_shared<executor_detail::AsioTimer>(this->mImpl->mIo, std::move(fn));
        timer->arm(delayMs);
        return timer;
    }

    std::shared_ptr<ISyncExecutor> AsioExecutorFactory::create(int ioThreads, int workerThreads) {
        return std::make_shared<AsioExecutor>(ioThreads, workerThreads);
    }
}
