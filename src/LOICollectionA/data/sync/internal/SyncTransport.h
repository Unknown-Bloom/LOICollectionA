#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include <ll/api/Expected.h>

namespace LOICollection::data::sync::service_detail {
    class ISyncSocket {
    public:
        virtual ~ISyncSocket() = default;

        virtual std::int64_t readSome(char* data, std::size_t size) = 0;
        virtual std::int64_t writeSome(char const* data, std::size_t size) = 0;
        virtual void close() = 0;
        virtual bool isOpen() const = 0;
        virtual std::string remoteAddress() const = 0;
    };

    class ISyncTransport {
    public:
        using AcceptHandler = std::function<void(std::shared_ptr<ISyncSocket>, std::string const& remoteIp)>;
        using DialHandler = std::function<void(std::shared_ptr<ISyncSocket>, std::string const& error)>;

        virtual ~ISyncTransport() = default;

        virtual ll::Expected<void> start(
            std::string const& address, std::uint16_t port, AcceptHandler onAccept
        ) = 0;
        virtual void dial(std::string const& address, std::uint16_t port, DialHandler onDone) = 0;
        virtual void stop() = 0;
    };

    class ISyncTransportFactory {
    public:
        virtual ~ISyncTransportFactory() = default;

        virtual std::shared_ptr<ISyncTransport> create() = 0;
    };
}
