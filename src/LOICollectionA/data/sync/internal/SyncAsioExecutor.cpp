#include <chrono>
#include <exception>
#include <string>
#include <utility>

#include "LOICollectionA/data/sync/internal/SyncAsioExecutor.h"

namespace LOICollection::data::sync::service_detail {
    namespace {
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
                asio::error_code ec;
                this->mTimer.cancel(ec);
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

    AsioExecutor::AsioExecutor(int ioThreads, int workerThreads)
        : mIoThreadCount(ioThreads > 0 ? ioThreads : 2),
          mWorkerThreadCount(workerThreads > 0 ? workerThreads : 4) {}

    AsioExecutor::~AsioExecutor() {
        this->stop();
    }

    ll::Expected<void> AsioExecutor::start() {
        std::lock_guard lock(this->mMutex);
        if (this->mStarted)
            return {};
        try {
            this->mIo.restart();
            this->mWork = std::make_unique<asio::executor_work_guard<asio::io_context::executor_type>>(
                asio::make_work_guard(this->mIo)
            );
            this->mWorkers = std::make_shared<asio::thread_pool>(
                static_cast<std::size_t>(this->mWorkerThreadCount)
            );
            for (int i = 0; i < this->mIoThreadCount; ++i)
                this->mIoThreads.emplace_back([this]() -> void { this->mIo.run(); });
            this->mStarted = true;
        } catch (std::exception const& e) {
            if (this->mWork)
                this->mWork->reset();
            this->mIo.stop();
            for (auto& thread : this->mIoThreads)
                if (thread.joinable())
                    thread.join();
            this->mIoThreads.clear();
            if (this->mWorkers) {
                this->mWorkers->join();
                this->mWorkers.reset();
            }
            this->mWork.reset();
            this->mStarted = false;
            return ll::makeStringError(std::string("database sync executor start failed: ") + e.what());
        }
        return {};
    }

    void AsioExecutor::stop() {
        std::vector<std::thread> ioThreads;
        std::shared_ptr<asio::thread_pool> workers;
        {
            std::lock_guard lock(this->mMutex);
            if (!this->mStarted && !this->mWork && !this->mWorkers)
                return;
            if (this->mWork)
                this->mWork->reset();
            this->mIo.stop();
            ioThreads = std::move(this->mIoThreads);
            this->mIoThreads.clear();
            workers = std::move(this->mWorkers);
            this->mStarted = false;
        }
        for (auto& thread : ioThreads)
            if (thread.joinable())
                thread.join();
        if (workers)
            workers->join();
        std::lock_guard lock(this->mMutex);
        if (!this->mStarted)
            this->mWork.reset();
    }

    void AsioExecutor::postWorker(std::function<void()> fn) {
        if (!fn)
            return;
        std::lock_guard lock(this->mMutex);
        if (!this->mStarted || !this->mWorkers)
            return;
        asio::post(*this->mWorkers, std::move(fn));
    }

    void AsioExecutor::postIo(std::function<void()> fn) {
        if (!fn)
            return;
        asio::post(this->mIo, std::move(fn));
    }

    std::shared_ptr<ITimer> AsioExecutor::schedule(std::int64_t delayMs, std::function<void()> fn) {
        auto timer = std::make_shared<AsioTimer>(this->mIo, std::move(fn));
        timer->arm(delayMs);
        return timer;
    }

    std::shared_ptr<ISyncExecutor> AsioExecutorFactory::create(int ioThreads, int workerThreads) {
        return std::make_shared<AsioExecutor>(ioThreads, workerThreads);
    }
}
