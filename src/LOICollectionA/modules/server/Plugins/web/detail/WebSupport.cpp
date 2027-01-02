#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>
#include <ll/api/service/Bedrock.h>

#include <mc/world/level/Level.h>
#include <mc/world/actor/player/Player.h>

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"
#include "LOICollectionA/include/server/Plugins/wallet/WalletPlugin.h"

#include "LOICollectionA/include/server/Plugins/web/WebServer.h"
#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

#include "LOICollectionA/include/server/Plugins/web/detail/WebSupport.h"

namespace LOICollection::server::Plugins::WebDetail {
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
        return WebDispatchOutcome{ .ok = false, .status = status, .code = std::move(code), .message = std::move(message) };
    }

    WebDispatchOutcome dispatchBody(std::string body) {
        return WebDispatchOutcome{ .ok = true, .status = 200, .body = std::move(body) };
    }

    WebDispatchOutcome dispatchOk() {
        return WebDispatchOutcome{ .ok = true, .status = 200 };
    }

    void discardIdempotency(observer<WebStore> store, const std::string& key) {
        if (store)
            store->failIdempotency(key).or_else([](ll::Error) -> ll::Expected<void> { return {}; });
    }

    void saveIdempotencyResponse(observer<WebStore> store, const std::string& key, const std::string& response) {
        if (store)
            store->completeIdempotency(key, response).or_else([](ll::Error) -> ll::Expected<void> { return {}; });
    }

    long long localNodeId(const WebRuntime& runtime) {
        return runtime.plugin
            ? runtime.plugin->getNodeId()
            : static_cast<long long>(runtime.config.ServerConfig.DatabaseSync.NodeId);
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
