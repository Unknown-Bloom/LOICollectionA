#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>
#include <ll/api/service/Bedrock.h>

#include <sodium.h>

#include <mc/world/level/Level.h>
#include <mc/world/actor/player/Player.h>

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"
#include "LOICollectionA/include/server/Plugins/wallet/WalletPlugin.h"

#include "LOICollectionA/include/server/Plugins/web/WebServer.h"
#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

#include "LOICollectionA/modules/server/Plugins/web/detail/WebSupport.h"

namespace LOICollection::server::Plugins::WebDetail {
    std::string toStd(const oatpp::String& value) {
        if (!value)
            return {};
        return std::string(value->data(), value->size());
    }

    std::string headerOf(const std::shared_ptr<IncomingRequest>& request, const char* name) {
        if (!request)
            return {};
        return toStd(request->getHeader(name));
    }

    std::string pathOf(const std::shared_ptr<IncomingRequest>& request) {
        if (!request)
            return {};
        return request->getStartingLine().path.std_str();
    }

    std::string queryOf(const std::shared_ptr<IncomingRequest>& request, const char* name, const char* fallback) {
        if (!request)
            return fallback;
        oatpp::String value = request->getQueryParameter(name);
        return value ? toStd(value) : std::string(fallback);
    }

    bool hasRequestBody(const std::shared_ptr<IncomingRequest>& request) {
        return headerOf(request, "Content-Length").find_first_not_of("0 \t") != std::string::npos;
    }

    WebDispatchOutcome dispatchError(int status, std::string code, std::string message) {
        WebDispatchOutcome outcome;
        outcome.ok = false;
        outcome.status = status;
        outcome.code = std::move(code);
        outcome.message = std::move(message);
        return outcome;
    }

    WebDispatchOutcome dispatchBody(std::string body) {
        WebDispatchOutcome outcome;
        outcome.ok = true;
        outcome.status = 200;
        outcome.body = std::move(body);
        return outcome;
    }

    WebDispatchOutcome dispatchOk() {
        WebDispatchOutcome outcome;
        outcome.ok = true;
        outcome.status = 200;
        return outcome;
    }

    void discardIdempotency(observer<WebStore> store, const std::string& key) {
        if (store)
            store->failIdempotency(key).or_else([](ll::Error) -> ll::Expected<void> { return {}; });
    }

    void saveIdempotencyResponse(observer<WebStore> store, const std::string& key, const std::string& response) {
        if (store)
            store->completeIdempotency(key, response).or_else([](ll::Error) -> ll::Expected<void> { return {}; });
    }

    std::string randomDeliveryId() {
        static bool initialized = sodium_init() >= 0;
        static_cast<void>(initialized);

        unsigned char bytes[8];
        randombytes_buf(bytes, sizeof(bytes));

        static const char* digits = "0123456789abcdef";
        std::string id;
        id.reserve(16);
        for (unsigned char byte : bytes) {
            id.push_back(digits[(byte >> 4) & 0x0F]);
            id.push_back(digits[byte & 0x0F]);
        }
        return id;
    }

    long long localNodeId(const WebRuntime& runtime) {
        return runtime.plugin
            ? runtime.plugin->getNodeId()
            : static_cast<long long>(runtime.config.ServerConfig.DatabaseSync.NodeId);
    }

    long long resolvePlayerNode(const WebRuntime& runtime, const std::string& uuid) {
        long long local = localNodeId(runtime);
        if (auto level = ll::service::getLevel(); level && level->getPlayer(mce::UUID::fromString(uuid)))
            return local;

        if (runtime.store) {
            auto found = runtime.store->findOnlineNode(uuid, SystemUtils::getEpochSeconds() - 30);
            if (found.has_value() && found.value() > 0)
                return found.value();
        }
        return 0;
    }

    std::string resolvePlayerUuid(const std::string& name) {
        if (name.empty())
            return {};

        auto level = ll::service::getLevel();
        if (!level)
            return {};

        if (auto player = level->getPlayer(name))
            return player->getUuid().asString();

        auto wallet = WalletPlugin::getShared();
        if (!wallet->isValid())
            return {};

        auto info = wallet->getPlayerInfo();
        if (!info.has_value())
            return {};

        for (const auto& [uuid, playerName] : info.value()) {
            if (playerName == name)
                return uuid;
        }
        return {};
    }
}
