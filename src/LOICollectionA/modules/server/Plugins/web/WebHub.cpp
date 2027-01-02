#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <oatpp/core/base/Environment.hpp>
#include <oatpp/core/async/Coroutine.hpp>

#include <oatpp-websocket/AsyncConnectionHandler.hpp>
#include <oatpp-websocket/AsyncWebSocket.hpp>

#include "LOICollectionA/modules/server/Plugins/web/WebHub.h"

namespace LOICollection::server::Plugins {
    namespace WebHubDetail {
        constexpr std::size_t kMaxOutboundQueue = 64;
        constexpr std::size_t kMaxFrameBytes = 4096;
        constexpr long long kIdleSeconds = 90;

        std::string jsonEscape(const std::string& text) {
            std::string out;
            out.reserve(text.size() + 8);
            for (unsigned char c : text) {
                switch (c) {
                    case '"': out += "\\\""; break;
                    case '\\': out += "\\\\"; break;
                    case '\b': out += "\\b"; break;
                    case '\f': out += "\\f"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default:
                        if (c < 0x20) {
                            static const char* digits = "0123456789abcdef";
                            out += "\\u00";
                            out.push_back(digits[(c >> 4) & 0x0F]);
                            out.push_back(digits[c & 0x0F]);
                        } else {
                            out.push_back(static_cast<char>(c));
                        }
                }
            }
            return out;
        }

        std::string eventEnvelope(const std::string& event, const std::string& dataJson) {
            return "{\"event\":\"" + jsonEscape(event) + "\",\"data\":" + dataJson + "}";
        }

        std::string toStd(const oatpp::String& value) {
            if (!value)
                return {};
            return std::string(value->data(), value->size());
        }
    }

    class WebHubSocketListener;

    class WebHubWriter final : public oatpp::async::Coroutine<WebHubWriter> {
    public:
        WebHubWriter(std::shared_ptr<WebHub> hub, std::string connectionId, std::shared_ptr<oatpp::websocket::AsyncWebSocket> socket)
            : mHub(std::move(hub)), mConnectionId(std::move(connectionId)), mSocket(std::move(socket)) {}

        Action act() override {
            auto state = this->mHub->nextOutbound(this->mConnectionId);
            if (state.status == WebHub::OutboundState::Status::Closed)
                return finish();
            if (state.status == WebHub::OutboundState::Status::Empty)
                return Action::createWaitRepeatAction(oatpp::base::Environment::getMicroTickCount() + 20000);

            return this->mSocket->sendOneFrameTextAsync(oatpp::String(*state.payload)).next(yieldTo(&WebHubWriter::act));
        }

    private:
        std::shared_ptr<WebHub> mHub;
        std::string mConnectionId;
        std::shared_ptr<oatpp::websocket::AsyncWebSocket> mSocket;
    };

    class WebHubSocketListener final : public oatpp::websocket::AsyncWebSocket::Listener {
    public:
        WebHubSocketListener(std::weak_ptr<WebHub> hub, std::string connectionId)
            : mHub(std::move(hub)), mConnectionId(std::move(connectionId)) {}

        ~WebHubSocketListener() override {
            if (auto hub = this->mHub.lock())
                hub->removeConnection(this->mConnectionId);
        }

        CoroutineStarter onPing(const std::shared_ptr<AsyncWebSocket>& socket, const oatpp::String& message) override {
            return socket->sendPongAsync(message);
        }

        CoroutineStarter onPong(const std::shared_ptr<AsyncWebSocket>&, const oatpp::String&) override {
            return nullptr;
        }

        CoroutineStarter onClose(const std::shared_ptr<AsyncWebSocket>&, v_uint16, const oatpp::String&) override {
            if (auto hub = this->mHub.lock())
                hub->removeConnection(this->mConnectionId);
            return nullptr;
        }

        CoroutineStarter readMessage(const std::shared_ptr<AsyncWebSocket>& socket, v_uint8, p_char8 data, oatpp::v_io_size size) override {
            if (size > 0) {
                if (this->mBuffer.size() + static_cast<std::size_t>(size) > WebHubDetail::kMaxFrameBytes) {
                    if (auto hub = this->mHub.lock())
                        hub->removeConnection(this->mConnectionId);
                    return socket->sendCloseAsync(1009, "message too big");
                }
                this->mBuffer.append(reinterpret_cast<const char*>(data), static_cast<std::size_t>(size));
                return nullptr;
            }

            std::string message = std::move(this->mBuffer);
            this->mBuffer.clear();

            if (auto hub = this->mHub.lock()) {
                if (message.find("\"type\"") != std::string::npos && message.find("ping") != std::string::npos) {
                    hub->sendToConnectionPong(this->mConnectionId);
                }
            }

            return nullptr;
        }

    private:
        std::weak_ptr<WebHub> mHub;
        std::string mConnectionId;
        std::string mBuffer;
    };

    class WebHubInstanceListener final : public oatpp::websocket::AsyncConnectionHandler::SocketInstanceListener {
    public:
        explicit WebHubInstanceListener(std::weak_ptr<WebHub> hub) : mHub(std::move(hub)) {}

        void onAfterCreate_NonBlocking(const std::shared_ptr<AsyncWebSocket>& socket, const std::shared_ptr<const ParameterMap>& params) override {
            auto hub = this->mHub.lock();
            if (!hub || !params)
                return;

            auto read = [&params](const char* key) -> std::string {
                auto it = params->find(oatpp::String(key));
                if (it == params->end())
                    return {};
                return WebHubDetail::toStd(it->second);
            };

            std::string connectionId = read("id");
            std::string tokenHash = read("token");
            std::string uuid = read("uuid");
            std::string name = read("name");
            if (connectionId.empty())
                return;

            if (!hub->registerConnection(socket, connectionId, tokenHash, uuid, name))
                return;

            socket->setListener(std::make_shared<WebHubSocketListener>(this->mHub, connectionId));
        }

        void onBeforeDestroy_NonBlocking(const std::shared_ptr<AsyncWebSocket>&) override {}

    private:
        std::weak_ptr<WebHub> mHub;
    };

    struct WebHub::Impl {
        struct Connection {
            std::string id;
            std::string tokenHash;
            std::string uuid;
            std::string name;
            std::shared_ptr<oatpp::websocket::AsyncWebSocket> socket;
            std::deque<std::shared_ptr<const std::string>> outbound;
            bool closed = false;
            std::chrono::steady_clock::time_point lastActivity;
        };

        std::size_t historySize = 200;
        mutable std::recursive_mutex mutex;
        std::unordered_map<std::string, std::shared_ptr<Connection>> connections;
        std::deque<WebChatMessage> chat;
        std::shared_ptr<oatpp::async::Executor> executor;
        std::shared_ptr<oatpp::websocket::AsyncConnectionHandler> handler;
        std::function<std::string()> presenceProvider;
        std::atomic<std::uint64_t> connectionSeq{ 0 };
    };

    WebHub::WebHub(std::size_t historySize) : mImpl(std::make_unique<Impl>()) {
        this->mImpl->historySize = historySize > 0 ? historySize : 200;
    }

    WebHub::~WebHub() = default;

    void WebHub::attach(std::shared_ptr<oatpp::async::Executor> executor) {
        std::lock_guard lock(this->mImpl->mutex);
        this->mImpl->executor = std::move(executor);
        this->mImpl->handler.reset();
    }

    void WebHub::setPresenceProvider(std::function<std::string()> provider) {
        std::lock_guard lock(this->mImpl->mutex);
        this->mImpl->presenceProvider = std::move(provider);
    }

    std::shared_ptr<oatpp::websocket::AsyncConnectionHandler> WebHub::createHandler() {
        std::lock_guard lock(this->mImpl->mutex);
        if (!this->mImpl->handler) {
            this->mImpl->handler = oatpp::websocket::AsyncConnectionHandler::createShared(this->mImpl->executor);
            this->mImpl->handler->setSocketInstanceListener(std::make_shared<WebHubInstanceListener>(this->weak_from_this()));
        }
        return this->mImpl->handler;
    }

    std::string WebHub::nextConnectionId() {
        return "ws_" + std::to_string(++this->mImpl->connectionSeq);
    }

    bool WebHub::registerConnection(const std::shared_ptr<oatpp::websocket::AsyncWebSocket>& socket, const std::string& connectionId, const std::string& tokenHash, const std::string& uuid, const std::string& name) {
        if (!socket || !this->mImpl->executor)
            return false;

        std::function<std::string()> provider;
        {
            std::lock_guard lock(this->mImpl->mutex);
            provider = this->mImpl->presenceProvider;
        }

        std::string presence = provider ? provider() : std::string{};
        std::shared_ptr<const std::string> presencePayload;
        if (!presence.empty())
            presencePayload = std::make_shared<const std::string>(WebHubDetail::eventEnvelope("presence", presence));

        {
            std::lock_guard lock(this->mImpl->mutex);
            if (this->mImpl->connections.contains(connectionId))
                return false;

            auto connection = std::make_shared<Impl::Connection>();
            connection->id = connectionId;
            connection->tokenHash = tokenHash;
            connection->uuid = uuid;
            connection->name = name;
            connection->socket = socket;
            connection->lastActivity = std::chrono::steady_clock::now();
            if (presencePayload)
                connection->outbound.push_back(presencePayload);
            this->mImpl->connections.emplace(connectionId, std::move(connection));
        }

        this->mImpl->executor->execute<WebHubWriter>(this->shared_from_this(), connectionId, socket);
        return true;
    }

    void WebHub::removeConnection(const std::string& connectionId) {
        std::lock_guard lock(this->mImpl->mutex);
        if (auto it = this->mImpl->connections.find(connectionId); it != this->mImpl->connections.end()) {
            it->second->closed = true;
            it->second->outbound.clear();
            this->mImpl->connections.erase(it);
        }
    }

    void WebHub::disconnectSession(const std::string& tokenHash) {
        std::vector<std::shared_ptr<oatpp::websocket::AsyncWebSocket>> sockets;
        {
            std::lock_guard lock(this->mImpl->mutex);
            for (auto it = this->mImpl->connections.begin(); it != this->mImpl->connections.end();) {
                if (it->second->tokenHash == tokenHash) {
                    it->second->closed = true;
                    sockets.push_back(it->second->socket);
                    it = this->mImpl->connections.erase(it);
                } else {
                    ++it;
                }
            }
        }

        for (auto& socket : sockets) {
            auto connection = socket->getConnection();
            if (connection.invalidator)
                connection.invalidator->invalidate(connection.object);
        }
    }

    void WebHub::closeAll() {
        std::vector<std::shared_ptr<oatpp::websocket::AsyncWebSocket>> sockets;
        {
            std::lock_guard lock(this->mImpl->mutex);
            for (auto& [_, connection] : this->mImpl->connections) {
                connection->closed = true;
                sockets.push_back(connection->socket);
            }
            this->mImpl->connections.clear();
        }

        for (auto& socket : sockets) {
            auto connection = socket->getConnection();
            if (connection.invalidator)
                connection.invalidator->invalidate(connection.object);
        }
    }

    std::size_t WebHub::connectionCount() const {
        std::lock_guard lock(this->mImpl->mutex);
        return this->mImpl->connections.size();
    }

    std::size_t WebHub::sessionConnectionCount(const std::string& tokenHash) const {
        std::lock_guard lock(this->mImpl->mutex);
        std::size_t count = 0;
        for (const auto& [_, connection] : this->mImpl->connections) {
            if (connection->tokenHash == tokenHash)
                ++count;
        }
        return count;
    }

    void WebHub::enqueue(const std::string& connectionId, const std::shared_ptr<const std::string>& payload) {
        std::shared_ptr<oatpp::websocket::AsyncWebSocket> socket;
        {
            std::lock_guard lock(this->mImpl->mutex);
            auto it = this->mImpl->connections.find(connectionId);
            if (it == this->mImpl->connections.end() || it->second->closed)
                return;

            auto& connection = it->second;
            if (connection->outbound.size() >= WebHubDetail::kMaxOutboundQueue) {
                connection->closed = true;
                connection->outbound.clear();
                socket = connection->socket;
                this->mImpl->connections.erase(it);
            } else {
                connection->outbound.push_back(payload);
            }
        }

        if (socket) {
            auto connection = socket->getConnection();
            if (connection.invalidator)
                connection.invalidator->invalidate(connection.object);
        }
    }

    WebHub::OutboundState WebHub::nextOutbound(const std::string& connectionId) {
        OutboundState state;
        std::shared_ptr<oatpp::websocket::AsyncWebSocket> expiredSocket;
        {
            std::lock_guard lock(this->mImpl->mutex);
            auto it = this->mImpl->connections.find(connectionId);
            if (it == this->mImpl->connections.end() || it->second->closed) {
                state.status = OutboundState::Status::Closed;
                return state;
            }

            auto& connection = it->second;
            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::seconds>(now - connection->lastActivity).count() >= WebHubDetail::kIdleSeconds) {
                connection->closed = true;
                connection->outbound.clear();
                expiredSocket = connection->socket;
                this->mImpl->connections.erase(it);
                state.status = OutboundState::Status::Closed;
            } else if (connection->outbound.empty()) {
                state.status = OutboundState::Status::Empty;
                return state;
            } else {
                state.status = OutboundState::Status::Message;
                state.payload = connection->outbound.front();
                connection->outbound.pop_front();
            }
        }

        if (expiredSocket) {
            auto connection = expiredSocket->getConnection();
            if (connection.invalidator)
                connection.invalidator->invalidate(connection.object);
        }
        return state;
    }

    void WebHub::sendToConnectionPong(const std::string& connectionId) {
        auto payload = std::make_shared<const std::string>(WebHubDetail::eventEnvelope("pong", "{}"));
        this->enqueue(connectionId, payload);
    }

    void WebHub::broadcast(const std::string& event, const std::string& dataJson) {
        auto payload = std::make_shared<const std::string>(WebHubDetail::eventEnvelope(event, dataJson));
        std::vector<std::shared_ptr<oatpp::websocket::AsyncWebSocket>> dropped;
        {
            std::lock_guard lock(this->mImpl->mutex);
            for (auto it = this->mImpl->connections.begin(); it != this->mImpl->connections.end();) {
                auto& connection = it->second;
                if (connection->closed) {
                    ++it;
                    continue;
                }
                if (connection->outbound.size() >= WebHubDetail::kMaxOutboundQueue) {
                    connection->closed = true;
                    connection->outbound.clear();
                    dropped.push_back(connection->socket);
                    it = this->mImpl->connections.erase(it);
                    continue;
                }
                connection->outbound.push_back(payload);
                ++it;
            }
        }

        for (auto& socket : dropped) {
            auto connection = socket->getConnection();
            if (connection.invalidator)
                connection.invalidator->invalidate(connection.object);
        }
    }

    void WebHub::sendToUuid(const std::string& uuid, const std::string& event, const std::string& dataJson) {
        auto payload = std::make_shared<const std::string>(WebHubDetail::eventEnvelope(event, dataJson));
        std::vector<std::shared_ptr<oatpp::websocket::AsyncWebSocket>> dropped;
        {
            std::lock_guard lock(this->mImpl->mutex);
            for (auto it = this->mImpl->connections.begin(); it != this->mImpl->connections.end();) {
                auto& connection = it->second;
                if (connection->closed || connection->uuid != uuid) {
                    ++it;
                    continue;
                }
                if (connection->outbound.size() >= WebHubDetail::kMaxOutboundQueue) {
                    connection->closed = true;
                    connection->outbound.clear();
                    dropped.push_back(connection->socket);
                    it = this->mImpl->connections.erase(it);
                    continue;
                }
                connection->outbound.push_back(payload);
                ++it;
            }
        }

        for (auto& socket : dropped) {
            auto connection = socket->getConnection();
            if (connection.invalidator)
                connection.invalidator->invalidate(connection.object);
        }
    }

    void WebHub::sendToSession(const std::string& tokenHash, const std::string& event, const std::string& dataJson) {
        auto payload = std::make_shared<const std::string>(WebHubDetail::eventEnvelope(event, dataJson));
        std::vector<std::shared_ptr<oatpp::websocket::AsyncWebSocket>> dropped;
        {
            std::lock_guard lock(this->mImpl->mutex);
            for (auto it = this->mImpl->connections.begin(); it != this->mImpl->connections.end();) {
                auto& connection = it->second;
                if (connection->closed || connection->tokenHash != tokenHash) {
                    ++it;
                    continue;
                }
                if (connection->outbound.size() >= WebHubDetail::kMaxOutboundQueue) {
                    connection->closed = true;
                    connection->outbound.clear();
                    dropped.push_back(connection->socket);
                    it = this->mImpl->connections.erase(it);
                    continue;
                }
                connection->outbound.push_back(payload);
                ++it;
            }
        }

        for (auto& socket : dropped) {
            auto connection = socket->getConnection();
            if (connection.invalidator)
                connection.invalidator->invalidate(connection.object);
        }
    }

    void WebHub::appendChat(WebChatMessage message) {
        std::lock_guard lock(this->mImpl->mutex);
        this->mImpl->chat.push_back(std::move(message));
        while (this->mImpl->chat.size() > this->mImpl->historySize)
            this->mImpl->chat.pop_front();
    }

    std::vector<WebChatMessage> WebHub::history(const std::string& before, int limit) const {
        std::lock_guard lock(this->mImpl->mutex);
        std::vector<WebChatMessage> result;
        int maxItems = std::clamp(limit <= 0 ? 50 : limit, 1, 200);

        auto rbegin = this->mImpl->chat.rbegin();
        if (!before.empty()) {
            auto it = std::find_if(rbegin, this->mImpl->chat.rend(), [&before](const WebChatMessage& message) -> bool {
                return message.id == before;
            });
            if (it != this->mImpl->chat.rend())
                rbegin = it + 1;
        }

        for (auto it = rbegin; it != this->mImpl->chat.rend() && static_cast<int>(result.size()) < maxItems; ++it)
            result.push_back(*it);

        std::reverse(result.begin(), result.end());
        return result;
    }
}
