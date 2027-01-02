#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/data/sync/internal/SyncCore.h"
#include "LOICollectionA/data/sync/internal/SyncFrame.h"
#include "LOICollectionA/data/sync/internal/SyncTransport.h"

namespace LOICollection::data::sync::service_detail {
    class SyncControl;
    class SyncData;

    class SyncLink {
    public:
        LOICOLLECTION_A_API explicit SyncLink(SyncCore& core);
        LOICOLLECTION_A_API ~SyncLink();

        LOICOLLECTION_A_API void bind(SyncControl& control, SyncData& data);

        LOICOLLECTION_A_API ll::Expected<void> start();
        LOICOLLECTION_A_API void stop();
        LOICOLLECTION_A_API void accept(std::shared_ptr<ISyncSocket> socket, std::string const& remoteIp);

        LOICOLLECTION_A_API std::vector<std::shared_ptr<Connection>> connectionSnapshot();
        LOICOLLECTION_A_API std::shared_ptr<Connection> connectionFor(NodeId node);

        LOICOLLECTION_A_API void sendMessage(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message
        );
        LOICOLLECTION_A_API void sendMessage(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage&& message
        );
        LOICOLLECTION_A_API void broadcast(MessageType type, SyncMessage const& message);
        LOICOLLECTION_A_API void sendRouted(NodeId target, MessageType type, SyncMessage const& message);
        LOICOLLECTION_A_API void sendReply(
            std::shared_ptr<Connection> const& conn, MessageType type, SyncMessage const& message,
            SyncMessage const& request
        );
        LOICOLLECTION_A_API void sendPackTo(std::shared_ptr<Connection> const& conn, std::string_view pack);
        LOICOLLECTION_A_API void broadcastPack(std::string const& pack);
        LOICOLLECTION_A_API void forwardPack(std::string const& pack, NodeId excludeNode);
        LOICOLLECTION_A_API void checkIdle(int64_t now);

    private:
        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
