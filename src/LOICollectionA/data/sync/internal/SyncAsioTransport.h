#pragma once

#include <memory>

#include "LOICollectionA/data/sync/internal/SyncTransport.h"

namespace LOICollection::data::sync::service_detail {
    class AsioTransport final : public ISyncTransport {
    public:
        AsioTransport();
        ~AsioTransport() override;

        ll::Expected<void> start(
            std::string const& address, std::uint16_t port, AcceptHandler onAccept
        ) override;
        void dial(std::string const& address, std::uint16_t port, DialHandler onDone) override;
        void stop() override;

    private:
        struct Impl;
        std::shared_ptr<Impl> mImpl;
    };

    class AsioTransportFactory final : public ISyncTransportFactory {
    public:
        std::shared_ptr<ISyncTransport> create() override;
    };
}
