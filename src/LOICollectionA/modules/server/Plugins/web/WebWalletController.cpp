#include <algorithm>
#include <any>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <ll/api/io/Logger.h>
#include <ll/api/service/Bedrock.h>

#include <mc/world/level/Level.h>
#include <mc/world/actor/player/Player.h>

#include <oatpp/macro/codegen.hpp>
#include <oatpp/web/protocol/http/incoming/Request.hpp>
#include <oatpp/web/server/api/ApiController.hpp>

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/include/server/Plugins/WebPlugin.h"
#include "LOICollectionA/include/server/Plugins/wallet/WalletPlugin.h"

#include "LOICollectionA/include/server/Plugins/web/WebAuth.h"
#include "LOICollectionA/include/server/Plugins/web/WebDispatch.h"
#include "LOICollectionA/include/server/Plugins/web/WebDto.h"
#include "LOICollectionA/include/server/Plugins/web/WebHub.h"
#include "LOICollectionA/include/server/Plugins/web/WebServer.h"
#include "LOICollectionA/include/server/Plugins/web/WebStatus.h"
#include "LOICollectionA/include/server/Plugins/web/WebStore.h"

#include "LOICollectionA/modules/server/Plugins/web/detail/WebControllers.h"
#include "LOICollectionA/modules/server/Plugins/web/detail/WebSupport.h"

namespace LOICollection::server::Plugins::WebDetail {
    namespace {
        class WebWalletController final : public oatpp::web::server::api::ApiController {
            typedef WebWalletController __ControllerType;

        public:
            WebWalletController(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
                : ApiController(mapper), mImpl(std::make_unique<Impl>(std::move(runtime), std::move(mapper))) {}

            ~WebWalletController() override;

            std::shared_ptr<OutgoingResponse> startOverview(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> finishOverview(const std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> handleLedger(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> handleBank(const std::shared_ptr<IncomingRequest>& request);

            std::shared_ptr<OutgoingResponse> startTransfer(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            );

            std::shared_ptr<OutgoingResponse> finishTransfer(const std::shared_ptr<WebDispatchSlot>& slot);

            std::shared_ptr<OutgoingResponse> startBankDeposit(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            );

            std::shared_ptr<OutgoingResponse> startBankWithdraw(
                const std::shared_ptr<IncomingRequest>& request,
                std::shared_ptr<WebDispatchSlot>& slot
            );

            std::shared_ptr<OutgoingResponse> finishBank(const std::shared_ptr<WebDispatchSlot>& slot);

        private:
            struct Impl;

            std::unique_ptr<Impl> mImpl;

        public:
#include OATPP_CODEGEN_BEGIN(ApiController)

            ENDPOINT_ASYNC("GET", "/api/overview", Overview) {
                ENDPOINT_ASYNC_INIT(Overview)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (auto immediate = controller->startOverview(request, mSlot))
                        return _return(immediate);
                    return yieldTo(&Overview::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishOverview(mSlot));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/wallet/ledger", Ledger) {
                ENDPOINT_ASYNC_INIT(Ledger)

                Action act() override {
                    return _return(controller->handleLedger(request));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/wallet/transfer", Transfer) {
                ENDPOINT_ASYNC_INIT(Transfer)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&Transfer::onBody);
                }

                Action onBody(const oatpp::String& body) {
                    if (auto immediate = controller->startTransfer(request, body, mSlot))
                        return _return(immediate);
                    return yieldTo(&Transfer::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishTransfer(mSlot));
                }
            };

            ENDPOINT_ASYNC("GET", "/api/wallet/bank", Bank) {
                ENDPOINT_ASYNC_INIT(Bank)

                Action act() override {
                    return _return(controller->handleBank(request));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/wallet/bank/deposit", BankDeposit) {
                ENDPOINT_ASYNC_INIT(BankDeposit)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&BankDeposit::onBody);
                }

                Action onBody(const oatpp::String& body) {
                    if (auto immediate = controller->startBankDeposit(request, body, mSlot))
                        return _return(immediate);
                    return yieldTo(&BankDeposit::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishBank(mSlot));
                }
            };

            ENDPOINT_ASYNC("POST", "/api/wallet/bank/withdraw", BankWithdraw) {
                ENDPOINT_ASYNC_INIT(BankWithdraw)

                std::shared_ptr<WebDispatchSlot> mSlot;

                Action act() override {
                    if (!hasRequestBody(request))
                        return onBody(oatpp::String());
                    return request->readBodyToStringAsync().callbackTo(&BankWithdraw::onBody);
                }

                Action onBody(const oatpp::String&) {
                    if (auto immediate = controller->startBankWithdraw(request, mSlot))
                        return _return(immediate);
                    return yieldTo(&BankWithdraw::awaitResult);
                }

                Action awaitResult() {
                    if (!WebDispatch::done(mSlot))
                        return WebDispatch::waitAsync(mSlot);
                    return _return(controller->finishBank(mSlot));
                }
            };

#include OATPP_CODEGEN_END(ApiController)
        };

        struct WebWalletController::Impl {
            WebApiContext context;

            Impl(WebRuntime runtime, std::shared_ptr<ObjectMapper> mapper)
                : context(std::move(runtime), std::move(mapper)) {}

            std::shared_ptr<OutgoingResponse> startOverview(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
                const auto& runtime = this->context.runtime();
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                if (!runtime.dispatch)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

                std::string uuid = auth.value().session.uuid;
                slot = runtime.dispatch->submit([runtime, uuid]() -> WebDispatchOutcome {
                    OverviewPayload payload;
                    auto wallet = WalletPlugin::getShared();
                    if (wallet->isValid()) {
                        if (auto value = wallet->getBalance(uuid); value.has_value())
                            payload.balance = value.value();
                        if (auto value = wallet->getBank(uuid); value.has_value()) {
                            payload.principal = value->principal;
                            payload.interest = value->interest;
                        }
                        if (auto value = wallet->getWealthRank(uuid); value.has_value())
                            payload.rank = value->first;
                        if (auto value = wallet->getWealthRanking(0); value.has_value())
                            payload.rankTotal = static_cast<int>(value->size());
                        if (auto value = wallet->getLedgerPage(uuid, "", 5); value.has_value())
                            payload.recent = std::move(value->entries);
                    }
                    if (runtime.plugin)
                        payload.online = runtime.plugin->getOnlineCount();

                    payload.server = collectWebServerStatus(
                        localNodeId(runtime),
                        payload.online,
                        runtime.plugin ? runtime.plugin->getUptimeSeconds() : 0,
                        runtime.config.ServerConfig.DatabaseSync.Enabled
                    );
                    payload.server.playerNodeId = resolvePlayerNode(runtime, uuid);
                    if (runtime.config.ServerConfig.DatabaseSync.Enabled && runtime.store) {
                        auto nodes = runtime.store->countOnlineNodes(SystemUtils::getEpochSeconds() - 30);
                        if (nodes.has_value())
                            payload.server.clusterOnlineNodes = std::max(1, nodes.value());
                    }
                    return dispatchPayload(std::move(payload));
                });
                return nullptr;
            }

            std::shared_ptr<OutgoingResponse> finishOverview(const std::shared_ptr<WebDispatchSlot>& slot) const {
                auto outcome = WebDispatch::take(slot);
                if (!outcome.ok)
                    return this->context.failDispatch(outcome);

                auto payload = std::any_cast<OverviewPayload>(outcome.payload);

                auto bank = WebBankData::createShared();
                bank->principal = payload.principal;
                bank->interest = payload.interest;

                auto recent = oatpp::List<oatpp::Object<WebLedgerEntry>>::createShared();
                for (const auto& entry : payload.recent)
                    recent->push_back(ledgerEntryDto(entry));

                auto server = WebServerStatusData::createShared();
                server->nodeId = payload.server.nodeId;
                server->playerNodeId = payload.server.playerNodeId;
                server->cpuPercent = payload.server.cpuPercent;
                server->memoryPercent = payload.server.memoryPercent;
                server->memoryUsedMb = payload.server.memoryUsedMb;
                server->memoryTotalMb = payload.server.memoryTotalMb;
                server->uptimeSeconds = payload.server.uptimeSeconds;
                server->onlinePlayers = payload.server.onlinePlayers;
                server->clusterOnlineNodes = payload.server.clusterOnlineNodes;
                server->syncEnabled = payload.server.syncEnabled;

                auto data = WebOverviewData::createShared();
                data->balance = payload.balance;
                data->bank = bank;
                data->rank = payload.rank;
                data->rankTotal = payload.rankTotal;
                data->online = payload.online;
                data->recentLedger = recent;
                data->server = server;

                auto dto = WebOverviewResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> handleLedger(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                auto wallet = WalletPlugin::getShared();
                if (!wallet->isValid())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Wallet module is disabled");

                std::string before = queryOf(request, "before");
                int limit = SystemUtils::toInt(queryOf(request, "limit", "20"), 20);

                auto page = wallet->getLedgerPage(auth.value().session.uuid, before, limit);
                if (!page.has_value())
                    return this->context.failWallet(page.error());

                auto entries = oatpp::List<oatpp::Object<WebLedgerEntry>>::createShared();
                for (const auto& entry : page.value().entries)
                    entries->push_back(ledgerEntryDto(entry));

                auto data = WebLedgerPageData::createShared();
                data->entries = entries;
                data->nextCursor = page.value().nextCursor.c_str();
                data->hasMore = page.value().hasMore;

                auto dto = WebLedgerPageResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> handleBank(const std::shared_ptr<IncomingRequest>& request) const {
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                auto wallet = WalletPlugin::getShared();
                if (!wallet->isValid())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Wallet module is disabled");

                auto bank = wallet->getBank(auth.value().session.uuid);
                if (!bank.has_value())
                    return this->context.failWallet(bank.error());

                auto data = WebBankData::createShared();
                data->principal = bank->principal;
                data->interest = bank->interest;

                auto dto = WebBankResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }

            std::shared_ptr<OutgoingResponse> startTransfer(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            ) {
                const auto& runtime = this->context.runtime();
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                auto wallet = WalletPlugin::getShared();
                if (!wallet->isValid() || !options.AllowTransfer)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Transfer is disabled");

                auto parsed = parseJson<WebTransferRequest>(this->context.mapper(), body);
                if (!parsed.has_value())
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

                auto dto = parsed.value();
                std::string target = toStd(dto->target);
                if (!WebAuth::isValidPlayerName(target))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid target player name");

                long long amount = dto->amount ? static_cast<long long>(*dto->amount) : 0;
                if (!WebAuth::isValidAmount(amount))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid amount");

                bool confirmed = dto->confirmed ? static_cast<bool>(*dto->confirmed) : false;
                std::string note = WebAuth::sanitizeText(toStd(dto->note), 64);

                std::string clientKey = headerOf(request, "Idempotency-Key");
                if (!WebAuth::isValidIdempotencyKey(clientKey))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid Idempotency-Key");

                const auto& session = auth.value().session;
                if (runtime.limiter) {
                    if (!runtime.limiter->allow("transfer_fast", session.tokenHash, 1.0, 0.5)
                        || !runtime.limiter->allow("transfer_min", session.tokenHash, 20.0, 20.0 / 60.0))
                        return this->context.fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");
                }

                if (!runtime.store || !runtime.dispatch)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

                long long now = SystemUtils::getEpochSeconds();
                std::string key = session.uuid + ":transfer:" + clientKey;

                auto begun = runtime.store->beginIdempotency(key, session.uuid, "transfer", now, now + 600);
                if (auto early = this->context.handleIdempotencyResult(begun))
                    return early;

                auto mapper = this->context.mapper();
                std::string uuid = session.uuid;
                std::string name = session.name;
                slot = runtime.dispatch->submit([runtime, mapper, uuid, name, target, amount, confirmed, note, key]() -> WebDispatchOutcome {
                    auto wallet = WalletPlugin::getShared();
                    if (!wallet->isValid()) {
                        discardIdempotency(runtime.store.get(), key);
                        return dispatchError(403, "module_disabled", "Wallet module is disabled");
                    }

                    std::string targetUuid = resolvePlayerUuid(target);
                    if (targetUuid.empty()) {
                        discardIdempotency(runtime.store.get(), key);
                        return dispatchError(404, "not_found", "Target player not found");
                    }

                    auto transferred = wallet->transferFrom(uuid, name, targetUuid, amount, confirmed);
                    if (!transferred.has_value()) {
                        discardIdempotency(runtime.store.get(), key);
                        return walletErrorOutcome(transferred.error(), runtime.plugin);
                    }

                    const auto& result = transferred.value();

                    auto data = WebTransferData::createShared();
                    data->amount = result.amount;
                    data->fee = result.fee;
                    data->received = result.received;
                    data->balance = result.balance;
                    data->target = result.targetUuid.c_str();
                    data->targetName = result.targetName.c_str();

                    auto response = WebTransferResponse::createShared();
                    response->ok = true;
                    response->data = data;
                    std::string responseBody = toStd(mapper->writeToString(response));

                    saveIdempotencyResponse(runtime.store.get(), key, responseBody);

                    if (runtime.plugin && runtime.plugin->getLogger()) {
                        runtime.plugin->getLogger()->info("Web transfer: from={} to={} amount={} fee={} confirmed={} note={}",
                            name, result.targetName, result.amount, result.fee, confirmed, note);
                    }

                    return dispatchBody(std::move(responseBody));
                });
                return nullptr;
            }

            std::shared_ptr<OutgoingResponse> finishTransfer(const std::shared_ptr<WebDispatchSlot>& slot) const {
                auto outcome = WebDispatch::take(slot);
                return this->context.failDispatch(outcome);
            }

            std::shared_ptr<OutgoingResponse> startBankAction(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot,
                bool deposit
            ) {
                const auto& runtime = this->context.runtime();
                auto auth = this->context.authenticate(request);
                if (!auth.has_value())
                    return this->context.failAuth(auth.error());

                const auto& options = runtime.config.ServerConfig.Plugins.Web;
                auto wallet = WalletPlugin::getShared();
                if (!wallet->isValid() || !options.AllowBank)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_403, "module_disabled", "Bank is disabled");

                const auto& session = auth.value().session;
                if (runtime.limiter && !runtime.limiter->allow("bank", session.tokenHash, 10.0, 10.0 / 60.0))
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_429, "rate_limited", "Too many requests");

                long long amount = 0;
                if (deposit) {
                    auto parsed = parseJson<WebBankDepositRequest>(this->context.mapper(), body);
                    if (!parsed.has_value())
                        return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid request body");

                    amount = parsed.value()->amount ? static_cast<long long>(*parsed.value()->amount) : 0;
                    if (!WebAuth::isValidAmount(amount))
                        return this->context.fail(oatpp::web::protocol::http::Status::CODE_400, "invalid_argument", "Invalid amount");
                }

                if (!runtime.dispatch)
                    return this->context.fail(oatpp::web::protocol::http::Status::CODE_500, "internal_error", "Internal error");

                std::string uuid = session.uuid;
                slot = runtime.dispatch->submit([runtime, uuid, amount, deposit]() -> WebDispatchOutcome {
                    auto level = ll::service::getLevel();
                    if (!level)
                        return dispatchError(500, "internal_error", "Internal error");

                    auto player = level->getPlayer(mce::UUID::fromString(uuid));
                    if (!player)
                        return dispatchError(409, "player_offline", "Player must be online for bank operations");

                    auto wallet = WalletPlugin::getShared();
                    if (deposit) {
                        auto deposited = wallet->bankDeposit(*player, amount);
                        if (!deposited.has_value())
                            return walletErrorOutcome(deposited.error(), runtime.plugin);
                    } else {
                        auto withdrawn = wallet->bankWithdraw(*player);
                        if (!withdrawn.has_value())
                            return walletErrorOutcome(withdrawn.error(), runtime.plugin);
                    }

                    auto balance = wallet->getBalance(uuid);
                    if (!balance.has_value())
                        return walletErrorOutcome(balance.error(), runtime.plugin);

                    return dispatchPayload(BankPayload{ balance.value() });
                });
                return nullptr;
            }

            std::shared_ptr<OutgoingResponse> startBankDeposit(
                const std::shared_ptr<IncomingRequest>& request,
                const oatpp::String& body,
                std::shared_ptr<WebDispatchSlot>& slot
            ) {
                return this->startBankAction(request, body, slot, true);
            }

            std::shared_ptr<OutgoingResponse> startBankWithdraw(
                const std::shared_ptr<IncomingRequest>& request,
                std::shared_ptr<WebDispatchSlot>& slot
            ) {
                return this->startBankAction(request, nullptr, slot, false);
            }

            std::shared_ptr<OutgoingResponse> finishBank(const std::shared_ptr<WebDispatchSlot>& slot) const {
                auto outcome = WebDispatch::take(slot);
                if (!outcome.ok)
                    return this->context.failDispatch(outcome);

                auto payload = std::any_cast<BankPayload>(outcome.payload);
                auto data = WebBankActionData::createShared();
                data->balance = payload.balance;

                auto dto = WebBankActionResponse::createShared();
                dto->ok = true;
                dto->data = data;
                return this->context.ok(dto);
            }
        };

        WebWalletController::~WebWalletController() = default;

        std::shared_ptr<OutgoingResponse> WebWalletController::startOverview(const std::shared_ptr<IncomingRequest>& request, std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->startOverview(request, slot);
        }

        std::shared_ptr<OutgoingResponse> WebWalletController::finishOverview(const std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->finishOverview(slot);
        }

        std::shared_ptr<OutgoingResponse> WebWalletController::handleLedger(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleLedger(request);
        }

        std::shared_ptr<OutgoingResponse> WebWalletController::handleBank(const std::shared_ptr<IncomingRequest>& request) {
            return this->mImpl->handleBank(request);
        }

        std::shared_ptr<OutgoingResponse> WebWalletController::startTransfer(
            const std::shared_ptr<IncomingRequest>& request,
            const oatpp::String& body,
            std::shared_ptr<WebDispatchSlot>& slot
        ) {
            return this->mImpl->startTransfer(request, body, slot);
        }

        std::shared_ptr<OutgoingResponse> WebWalletController::finishTransfer(const std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->finishTransfer(slot);
        }

        std::shared_ptr<OutgoingResponse> WebWalletController::startBankDeposit(
            const std::shared_ptr<IncomingRequest>& request,
            const oatpp::String& body,
            std::shared_ptr<WebDispatchSlot>& slot
        ) {
            return this->mImpl->startBankDeposit(request, body, slot);
        }

        std::shared_ptr<OutgoingResponse> WebWalletController::startBankWithdraw(
            const std::shared_ptr<IncomingRequest>& request,
            std::shared_ptr<WebDispatchSlot>& slot
        ) {
            return this->mImpl->startBankWithdraw(request, slot);
        }

        std::shared_ptr<OutgoingResponse> WebWalletController::finishBank(const std::shared_ptr<WebDispatchSlot>& slot) {
            return this->mImpl->finishBank(slot);
        }
    }

    std::shared_ptr<oatpp::web::server::api::ApiController> createWebWalletController(
        WebRuntime runtime,
        std::shared_ptr<ObjectMapper> mapper
    ) {
        return std::make_shared<WebWalletController>(std::move(runtime), std::move(mapper));
    }
}
