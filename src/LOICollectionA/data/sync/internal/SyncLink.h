#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/data/sync/internal/SyncCore.h"
#include "LOICollectionA/data/sync/internal/SyncFrame.h"
#include "LOICollectionA/data/sync/internal/SyncTransport.h"

namespace LOICollection::data::sync::service_detail {
    class SyncControl;
    class SyncData;

    class SyncLink {
    public:
        explicit SyncLink(SyncCore& core);
        ~SyncLink();

        void bind(SyncControl& control, SyncData& data);

        ll::Expected<void> start();
        void stop();
        void accept(std::shared_ptr<ISyncSocket> socket, std::string const& remoteIp);

        std::vector<std::shared_ptr<Connection>> connectionSnapshot();
        std::shared_ptr<Connection> connectionFor(NodeId node);

        void sendMessage(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message
        );
        void sendMessage(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage&& message
        );
        void broadcast(MessageType type, SyncMessage const& message);
        void sendRouted(NodeId target, MessageType type, SyncMessage const& message);
        void sendReply(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message,
            SyncMessage const& request
        );
        void sendPackTo(std::shared_ptr<Connection> const& conn, std::string_view pack);
        void broadcastPack(std::string const& pack);
        void forwardPack(std::string const& pack, NodeId excludeNode);
        void checkIdle(int64_t now);

    private:
        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
