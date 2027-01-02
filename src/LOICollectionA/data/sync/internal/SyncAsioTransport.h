#pragma once

#include <memory>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/internal/SyncTransport.h"

namespace LOICollection::data::sync::service_detail {
    class AsioTransport final : public ISyncTransport {
    public:
        LOICOLLECTION_A_API AsioTransport();
        LOICOLLECTION_A_API ~AsioTransport() override;

        LOICOLLECTION_A_API ll::Expected<void> start(
            std::string const& address, std::uint16_t port, AcceptHandler onAccept
        ) override;
        LOICOLLECTION_A_API void dial(std::string const& address, std::uint16_t port, DialHandler onDone) override;
        LOICOLLECTION_A_API void stop() override;

    private:
        struct Impl;
        std::shared_ptr<Impl> mImpl;
    };

    class AsioTransportFactory final : public ISyncTransportFactory {
    public:
        LOICOLLECTION_A_API std::shared_ptr<ISyncTransport> create() override;
    };
}
