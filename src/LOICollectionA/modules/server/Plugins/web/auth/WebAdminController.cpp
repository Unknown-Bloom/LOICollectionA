#include <algorithm>
#include <memory>
#include <string>
#include <utility>

#include <oatpp/macro/codegen.hpp>
#include <oatpp/web/protocol/http/incoming/Request.hpp>
#include <oatpp/web/server/api/ApiController.hpp>

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"

#include "LOICollectionA/include/server/Plugins/web/WebAuth.h"
#include "LOICollectionA/include/server/Plugins/web/WebDto.h"
#include "LOICollectionA/include/server/Plugins/web/WebHub.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"
#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

#include "LOICollectionA/include/server/Plugins/web/detail/WebControllers.h"
#include "LOICollectionA/include/server/Plugins/web/detail/WebSupport.h"

namespace LOICollection::server::Plugins::WebDetail {
    namespace WebAdminControllerDetail {
        class WebAdminController final : public oatpp::web::server::api::ApiController {
            typedef WebAdminController __ControllerType;

        public:
            WebAdminController(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper);

            ~WebAdminController() override;

            std::shared_ptr<OutgoingResponse> handleSessions(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> handleRevokeSession(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> handleRevokePlayer(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> handleAudit(const std::shared_ptr<IncomingRequest>& request);

        private:
            struct Impl;

            std::unique_ptr<Impl> mImpl;

        public:
#include OATPP_CODEGEN_BEGIN(ApiController)

            ENDPOINT_ASYNC("GET", "/api/admin/sessions", AdminSessions) {
                ENDPOINT_ASYNC_INIT(AdminSessions)

                Action act() override {
                    return _return(controller->handleSessions(request));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/admin/sessions/{id}/revoke", AdminRevokeSession) {
                ENDPOINT_ASYNC_INIT(AdminRevokeSession)

                Action act() override {
                    return _return(controller->handleRevokeSession(request));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/admin/players/{uuid}/revoke", AdminRevokePlayer) {
                ENDPOINT_ASYNC_INIT(AdminRevokePlayer)

                Action act() override {
                    return _return(controller->handleRevokePlayer(request));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/admin/audit", AdminAudit) {
                ENDPOINT_ASYNC_INIT(AdminAudit)

                Action act() override {
                    return _return(controller->handleAudit(request));
                }
            };

#include OATPP_CODEGEN_END(ApiController)
        };

        struct WebAdminController::Impl {
            WebApiContext context;

            Impl(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
                : context(std::move(runtime), std::move(mapper)) {}

            bool requireAdmin(const AuthContext& auth) const {
                return auth.session.admin;
            }

            void appendAudit(const WebSession& actor, const std::string& action, const std::string& target, const std::string& detail) {
                const auto& runtime = this->context.runtime();
                if (!runtime.store)
                    return;
                static_cast<void>(runtime.store->appendAudit(WebAuditEntry{
                    .time = SystemUtils::getEpochSeconds(),
                    .actorUuid = actor.uuid,
                    .actorName = actor.name,
                    .action = action,
                    .target = target,
                    .detail = detail,
                }));
            }

            std::shared_ptr<OutgoingResponse> handleSessions(const std::shared_ptr<IncomingRequest>& request) {
                const auto& runtime = this->context.runtime();
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());
                if (!this->requireAdmin(auth.value()))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "forbidden", "Admin required");
                if (!runtime.store)
                    return this->context.failInternal();

                auto stored = runtime.store->listSessions();
                if (!stored.has_value())
                    return this->context.failInternal();

                auto sessions = oatpp::List<oatpp::Object<WebAdminSession>>::createShared();
                long long now = SystemUtils::getEpochSeconds();
                for (const auto& session : stored.value()) {
                    if (session.expireAt > 0 && session.expireAt <= now)
                        continue;
                    auto entry = WebAdminSession::createShared();
                    entry->id = session.tokenHash.c_str();
                    entry->uuid = session.uuid.c_str();
                    entry->name = session.name.c_str();
                    entry->admin = session.admin;
                    entry->online = runtime.plugin ? runtime.plugin->isPlayerOnline(session.uuid) : false;
                    entry->createdAt = session.createdAt;
                    entry->expireAt = session.expireAt;
                    entry->lastSeenAt = session.lastSeenAt;
                    sessions->push_back(entry);
                }

                auto data = WebAdminSessionsData::createShared();
                data->sessions = sessions;

                auto dto = WebAdminSessionsResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> handleRevokeSession(const std::shared_ptr<IncomingRequest>& request) {
                const auto& runtime = this->context.runtime();
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());
                if (!this->requireAdmin(auth.value()))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "forbidden", "Admin required");
                if (!runtime.store)
                    return this->context.failInternal();

                std::string id = toStd(request->getPathVariable("id"));
                if (id.size() != 64 || !WebAuth::isValidListingId(id))
                    return this->context.failInvalid("Invalid session id");

                auto stored = runtime.store->getSession(id);
                if (!stored.has_value())
                    return this->context.failInternal();
                if (!stored->has_value())
                    return this->context.failNotFound("Session not found");

                std::string uuid = stored->value().uuid;
                auto removed = runtime.store->deleteSession(id);
                if (!removed.has_value())
                    return this->context.failInternal();

                if (runtime.hub)
                    runtime.hub->disconnectSession(id);

                this->appendAudit(auth.value().session, "admin.revoke_session", uuid, "session=" + id);

                auto data = WebAdminRevokeData::createShared();
                data->revoked = 1;
                auto dto = WebAdminRevokeResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> handleRevokePlayer(const std::shared_ptr<IncomingRequest>& request) {
                const auto& runtime = this->context.runtime();
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());
                if (!this->requireAdmin(auth.value()))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "forbidden", "Admin required");
                if (!runtime.store)
                    return this->context.failInternal();

                std::string uuid = toStd(request->getPathVariable("uuid"));
                if (uuid.empty() || uuid.size() > 64 || !WebAuth::isValidListingId(uuid))
                    return this->context.failInvalid("Invalid player uuid");

                auto removed = runtime.store->deleteSessionsByUuid(uuid);
                if (!removed.has_value())
                    return this->context.failInternal();

                if (runtime.hub) {
                    for (const auto& tokenHash : removed.value())
                        runtime.hub->disconnectSession(tokenHash);
                }

                this->appendAudit(auth.value().session, "admin.revoke_player", uuid, "sessions=" + std::to_string(removed.value().size()));

                auto data = WebAdminRevokeData::createShared();
                data->revoked = static_cast<int>(removed.value().size());
                auto dto = WebAdminRevokeResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> handleAudit(const std::shared_ptr<IncomingRequest>& request) {
                const auto& runtime = this->context.runtime();
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());
                if (!this->requireAdmin(auth.value()))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "forbidden", "Admin required");
                if (!runtime.store)
                    return this->context.failInternal();

                std::string before = queryOf(request, "before");
                if (!before.empty() && !WebAuth::isValidListingId(before))
                    return this->context.failInvalid("Invalid cursor");
                int limit = std::clamp(SystemUtils::toInt(queryOf(request, "limit", "50"), 50), 1, 100);

                auto entries = runtime.store->listAudit(before, limit);
                if (!entries.has_value())
                    return this->context.failInternal();

                auto list = oatpp::List<oatpp::Object<WebAdminAuditEntry>>::createShared();
                for (const auto& entry : entries.value()) {
                    auto dto = WebAdminAuditEntry::createShared();
                    dto->id = entry.id.c_str();
                    dto->time = entry.time;
                    dto->actorUuid = entry.actorUuid.c_str();
                    dto->actorName = entry.actorName.c_str();
                    dto->action = entry.action.c_str();
                    dto->target = entry.target.c_str();
                    dto->detail = entry.detail.c_str();
                    list->push_back(dto);
                }

                auto data = WebAdminAuditData::createShared();
                data->entries = list;
                auto dto = WebAdminAuditResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }
        };

        WebAdminController::WebAdminController(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
            : ApiController(mapper), mImpl(std::make_unique<Impl>(std::move(runtime), std::move(mapper))) {}

        WebAdminController::~WebAdminController() = default;

        std::shared_ptr<OutgoingResponse> WebAdminController::handleSessions(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleSessions(request);
        }

        std::shared_ptr<OutgoingResponse> WebAdminController::handleRevokeSession(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleRevokeSession(request);
        }

        std::shared_ptr<OutgoingResponse> WebAdminController::handleRevokePlayer(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleRevokePlayer(request);
        }

        std::shared_ptr<OutgoingResponse> WebAdminController::handleAudit(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleAudit(request);
        }
    }

    std::shared_ptr<oatpp::web::server::api::ApiController> createWebAdminController(
        WebRuntime runtime,
        std::shared_ptr<ObjectMapper> mapper
    ) {
        return std::make_shared<WebAdminControllerDetail::WebAdminController>(std::move(runtime), std::move(mapper));
    }
}
