#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include <asio.hpp>

#include "LOICollectionA/data/sync/internal/SyncAsioTransport.h"

namespace LOICollection::data::sync::service_detail {
    namespace transport_detail {
        constexpr int kConnectTimeoutMs = 3000;
        constexpr int kAcceptRetryMs = 100;

        bool transient(asio::error_code const& ec) {
            return ec == asio::error::would_block || ec == asio::error::try_again
                || ec == asio::error::in_progress;
        }

        class AsioSocket final : public ISyncSocket {
        public:
            explicit AsioSocket(asio::ip::tcp::socket socket)
                : mSocket(std::move(socket)), mRemoteAddress(remoteText(this->mSocket)) {}

            std::int64_t readSome(char* data, std::size_t size) override {
                if (!data || size == 0)
                    return 0;
                std::lock_guard lock(this->mMutex);
                if (!this->mSocket.is_open())
                    return -1;
                asio::error_code ec;
                auto count = this->mSocket.read_some(asio::buffer(data, size), ec);
                if (!ec)
                    return static_cast<std::int64_t>(count);
                return transient(ec) ? 0 : -1;
            }

            std::int64_t writeSome(char const* data, std::size_t size) override {
                if (!data || size == 0)
                    return 0;
                std::lock_guard lock(this->mMutex);
                if (!this->mSocket.is_open())
                    return -1;
                asio::error_code ec;
                auto count = this->mSocket.write_some(asio::buffer(data, size), ec);
                if (!ec)
                    return static_cast<std::int64_t>(count);
                return transient(ec) ? 0 : -1;
            }

            void close() override {
                std::lock_guard lock(this->mMutex);
                asio::error_code ec;
                if (this->mSocket.is_open()) {
                    this->mSocket.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
                    this->mSocket.close(ec);
                }
            }

            bool isOpen() const override {
                std::lock_guard lock(this->mMutex);
                return this->mSocket.is_open();
            }

            std::string remoteAddress() const override {
                return this->mRemoteAddress;
            }

        private:
            static std::string remoteText(asio::ip::tcp::socket& socket) {
                asio::error_code ec;
                auto endpoint = socket.remote_endpoint(ec);
                if (ec)
                    return {};
                return endpoint.address().to_string();
            }

            mutable std::mutex mMutex;
            asio::ip::tcp::socket mSocket;
            std::string mRemoteAddress;
        };
    }

    using namespace transport_detail;

    struct AsioTransport::Impl {
        asio::io_context io;
        std::unique_ptr<asio::executor_work_guard<asio::io_context::executor_type>> work;
        std::thread thread;
        std::shared_ptr<asio::ip::tcp::acceptor> acceptor;
        ISyncTransport::AcceptHandler onAccept;
        std::atomic<bool> running{ false };

        void startAccept() {
            if (!this->running.load() || !this->acceptor)
                return;
            auto* self = this;
            this->acceptor->async_accept([self](asio::error_code ec, asio::ip::tcp::socket socket) -> void {
                self->handleAccept(ec, std::move(socket));
            });
        }

        void handleAccept(asio::error_code ec, asio::ip::tcp::socket socket) {
            if (!this->running.load()) {
                if (socket.is_open()) {
                    asio::error_code ignored;
                    socket.close(ignored);
                }
                return;
            }
            if (ec) {
                if (ec != asio::error::operation_aborted && this->acceptor) {
                    auto timer = std::make_shared<asio::steady_timer>(this->io);
                    timer->expires_after(std::chrono::milliseconds(kAcceptRetryMs));
                    auto* self = this;
                    timer->async_wait([self, timer](asio::error_code waitEc) -> void {
                        (void)timer;
                        if (!waitEc && self->running.load())
                            self->startAccept();
                    });
                }
                return;
            }
            asio::error_code ignored;
            socket.non_blocking(true, ignored);
            auto wrapped = std::make_shared<AsioSocket>(std::move(socket));
            auto remoteIp = wrapped->remoteAddress();
            auto handler = this->onAccept;
            this->startAccept();
            if (handler)
                handler(std::move(wrapped), remoteIp);
        }

        void dial(std::string address, std::uint16_t port, ISyncTransport::DialHandler onDone) {
            if (!this->running.load()) {
                if (onDone)
                    onDone({}, "database sync transport is not running");
                return;
            }
            asio::error_code ec;
            auto parsed = asio::ip::make_address(address, ec);
            if (!ec) {
                this->connect(asio::ip::tcp::endpoint(parsed, port), std::move(onDone));
                return;
            }
            auto resolver = std::make_shared<asio::ip::tcp::resolver>(this->io);
            auto* self = this;
            resolver->async_resolve(
                address, std::to_string(port),
                [self, resolver, onDone = std::move(onDone)](
                    asio::error_code resolveEc, asio::ip::tcp::resolver::results_type results
                ) mutable -> void {
                    (void)resolver;
                    if (resolveEc || results.empty() || !self->running.load()) {
                        if (onDone)
                            onDone({}, "database sync resolve failed: " + resolveEc.message());
                        return;
                    }
                    self->connect(results.begin()->endpoint(), std::move(onDone));
                }
            );
        }

        struct DialState {
            std::shared_ptr<asio::ip::tcp::socket> socket;
            std::shared_ptr<asio::steady_timer> timer;
            ISyncTransport::DialHandler onDone;
            bool completed = false;
        };

        void finishDial(
            std::shared_ptr<DialState> const& state, std::shared_ptr<ISyncSocket> socket,
            std::string const& error
        ) {
            if (state->completed)
                return;
            state->completed = true;
            if (state->timer)
                state->timer->cancel();
            auto handler = std::move(state->onDone);
            if (handler)
                handler(std::move(socket), error);
        }

        void connect(asio::ip::tcp::endpoint endpoint, ISyncTransport::DialHandler onDone) {
            auto state = std::make_shared<DialState>();
            state->socket = std::make_shared<asio::ip::tcp::socket>(this->io);
            state->timer = std::make_shared<asio::steady_timer>(this->io);
            state->onDone = std::move(onDone);
            asio::error_code openEc;
            state->socket->open(endpoint.protocol(), openEc);
            if (openEc) {
                auto error = "database sync connect failed: " + openEc.message();
                this->finishDial(state, {}, error);
                return;
            }
            state->timer->expires_after(std::chrono::milliseconds(kConnectTimeoutMs));
            auto* self = this;
            state->timer->async_wait([self, state](asio::error_code waitEc) -> void {
                if (waitEc)
                    return;
                asio::error_code closeEc;
                if (state->socket && state->socket->is_open())
                    state->socket->close(closeEc);
                self->finishDial(state, {}, "database sync connect timeout");
            });
            state->socket->async_connect(endpoint, [self, state](asio::error_code connectEc) -> void {
                if (state->completed)
                    return;
                if (connectEc || !self->running.load()) {
                    asio::error_code closeEc;
                    if (state->socket && state->socket->is_open())
                        state->socket->close(closeEc);
                    self->finishDial(state, {}, "database sync connect failed: " + connectEc.message());
                    return;
                }
                asio::error_code ignored;
                state->socket->non_blocking(true, ignored);
                auto wrapped = std::make_shared<AsioSocket>(std::move(*state->socket));
                self->finishDial(state, std::move(wrapped), {});
            });
        }
    };

    AsioTransport::AsioTransport() : mImpl(std::make_shared<Impl>()) {}

    AsioTransport::~AsioTransport() {
        this->stop();
    }

    ll::Expected<void> AsioTransport::start(
        std::string const& address, std::uint16_t port, AcceptHandler onAccept
    ) {
        auto& impl = *this->mImpl;
        asio::error_code ec;
        auto parsed = asio::ip::make_address(address, ec);
        if (ec)
            return ll::makeStringError("invalid database sync bind address: " + address);
        if (impl.running.exchange(true))
            return {};
        auto acceptor = std::make_shared<asio::ip::tcp::acceptor>(impl.io);
        auto protocol = parsed.is_v6() ? asio::ip::tcp::v6() : asio::ip::tcp::v4();
        acceptor->open(protocol, ec);
        if (!ec)
            ec = acceptor->set_option(asio::socket_base::reuse_address(true), ec);
        if (!ec)
            acceptor->bind(asio::ip::tcp::endpoint(parsed, port), ec);
        if (!ec)
            ec = acceptor->listen(asio::socket_base::max_listen_connections, ec);
        if (ec) {
            impl.running.store(false);
            return ll::makeStringError("database sync listen failed: " + ec.message());
        }
        impl.acceptor = std::move(acceptor);
        impl.onAccept = std::move(onAccept);
        impl.work = std::make_unique<asio::executor_work_guard<asio::io_context::executor_type>>(
            asio::make_work_guard(impl.io)
        );
        impl.thread = std::thread([&impl]() -> void { impl.io.run(); });
        impl.startAccept();
        return {};
    }

    void AsioTransport::dial(std::string const& address, std::uint16_t port, DialHandler onDone) {
        auto impl = this->mImpl;
        if (!impl->running.load()) {
            if (onDone)
                onDone({}, "database sync transport is not running");
            return;
        }
        asio::post(impl->io, [impl, address, port, onDone = std::move(onDone)]() mutable -> void {
            impl->dial(address, port, std::move(onDone));
        });
    }

    void AsioTransport::stop() {
        if (!this->mImpl)
            return;
        auto& impl = *this->mImpl;
        if (!impl.running.exchange(false))
            return;
        if (impl.acceptor) {
            asio::error_code ec;
            impl.acceptor->close(ec);
        }
        if (impl.work)
            impl.work->reset();
        impl.io.stop();
        if (impl.thread.joinable())
            impl.thread.join();
        impl.acceptor.reset();
        impl.onAccept = {};
        impl.io.restart();
    }

    std::shared_ptr<ISyncTransport> AsioTransportFactory::create() {
        return std::make_shared<AsioTransport>();
    }
}
