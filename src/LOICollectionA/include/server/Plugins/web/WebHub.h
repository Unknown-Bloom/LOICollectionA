#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "LOICollectionA/base/Macro.h"

namespace oatpp::async {
    class Executor;
}

namespace oatpp::websocket {
    class AsyncConnectionHandler;
    class AsyncWebSocket;
}

namespace LOICollection::server::Plugins {
    struct WebChatMessage {
        std::string id;
        std::string uuid;
        std::string name;
        std::string content;
        std::string formatted;
        long long time = 0;
    };

    class WebHub : public std::enable_shared_from_this<WebHub> {
    public:
        explicit WebHub(std::size_t historySize);

        ~WebHub();

        WebHub(WebHub const&) = delete;
        WebHub(WebHub&&) = delete;
        WebHub& operator=(WebHub const&) = delete;
        WebHub& operator=(WebHub&&) = delete;

    public:
        LOICOLLECTION_A_NDAPI void attach(std::shared_ptr<oatpp::async::Executor> executor);

        LOICOLLECTION_A_NDAPI void setPresenceProvider(std::function<std::string()> provider);

        LOICOLLECTION_A_NDAPI std::shared_ptr<oatpp::websocket::AsyncConnectionHandler> createHandler();

        LOICOLLECTION_A_NDAPI std::string nextConnectionId();

        LOICOLLECTION_A_NDAPI bool registerConnection(const std::shared_ptr<oatpp::websocket::AsyncWebSocket>& socket, const std::string& connectionId, const std::string& tokenHash, const std::string& uuid, const std::string& name);

        LOICOLLECTION_A_NDAPI void removeConnection(const std::string& connectionId);

        LOICOLLECTION_A_NDAPI void disconnectSession(const std::string& tokenHash);

        LOICOLLECTION_A_NDAPI void closeAll();

        LOICOLLECTION_A_NDAPI std::size_t connectionCount() const;

        LOICOLLECTION_A_NDAPI std::size_t sessionConnectionCount(const std::string& tokenHash) const;

        LOICOLLECTION_A_NDAPI void broadcast(const std::string& event, const std::string& dataJson);

        LOICOLLECTION_A_NDAPI void sendToUuid(const std::string& uuid, const std::string& event, const std::string& dataJson);

        LOICOLLECTION_A_NDAPI void sendToSession(const std::string& tokenHash, const std::string& event, const std::string& dataJson);

        LOICOLLECTION_A_NDAPI void appendChat(WebChatMessage message);

        LOICOLLECTION_A_NDAPI void publishChat(WebChatMessage message);

        LOICOLLECTION_A_NDAPI std::vector<WebChatMessage> history(const std::string& before, int limit) const;

        LOICOLLECTION_A_NDAPI void sendToConnectionPong(const std::string& connectionId);

    private:
        struct OutboundState {
            enum class Status {
                Message,
                Empty,
                Closed
            } status = Status::Closed;
            std::shared_ptr<const std::string> payload;
        };

        OutboundState nextOutbound(const std::string& connectionId);

        void enqueue(const std::string& connectionId, const std::shared_ptr<const std::string>& payload);

        void touchConnection(const std::string& connectionId);

        friend class WebHubWriter;
        friend class WebHubSocketListener;

        struct Impl;
        std::unique_ptr<Impl> mImpl;
    };
}
