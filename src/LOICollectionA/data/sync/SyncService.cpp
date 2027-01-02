#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/SyncService.h"
#include "LOICollectionA/data/sync/internal/SyncControl.h"
#include "LOICollectionA/data/sync/internal/SyncCore.h"
#include "LOICollectionA/data/sync/internal/SyncData.h"
#include "LOICollectionA/data/sync/internal/SyncExecutor.h"
#include "LOICollectionA/data/sync/internal/SyncFrame.h"
#include "LOICollectionA/data/sync/internal/SyncLink.h"
#include "LOICollectionA/data/sync/internal/SyncTransport.h"

namespace LOICollection::data::sync {
    using namespace service_detail;

    struct SyncService::Impl {
        SyncCore mCore;
        SyncLink mLink;
        SyncControl mControl;
        SyncData mData;

        Impl(SyncConfig const& cfg, SyncRuntime& rt)
            : mCore(cfg, rt), mLink(mCore), mControl(mCore), mData(mCore) {
            this->mLink.bind(this->mControl, this->mData);
            this->mControl.bind(this->mLink);
            this->mData.bind(this->mLink, this->mControl);
        }
    };

    SyncService::SyncService(SyncConfig const& config, SyncRuntime& runtime)
        : mImpl(makeOwned<Impl>(config, runtime)) {}

    SyncService::~SyncService() {
        this->stop();
    }

    ll::Expected<void> SyncService::start() {
        if (this->mImpl->mCore.running.load())
            return {};

        SyncCrypto::ensureInitialized();
        auto identityPath = this->mImpl->mCore.config.identityFile;
        if (identityPath.empty())
            identityPath = "data/sync/node_identity.key";
        auto loadedIdentity = SyncCrypto::loadOrCreateIdentity(
            identityPath, this->mImpl->mCore.runtime.random()
        );
        if (!loadedIdentity.has_value())
            return ll::forwardError(loadedIdentity.error());
        this->mImpl->mCore.identity = *loadedIdentity;

        auto trustPath = this->mImpl->mCore.config.trustStoreFile;
        if (trustPath.empty())
            trustPath = "data/sync/trusted_nodes.json";
        auto loadedTrust = this->mImpl->mCore.trustStore.load(trustPath);
        if (!loadedTrust.has_value())
            return ll::forwardError(loadedTrust.error());

        this->mImpl->mCore.pskKey = derivePskKey(this->mImpl->mCore.config.secret);
        this->mImpl->mCore.runtime.logInfo(
            "DatabaseSync node Ed25519 public key: "
            + SyncCrypto::toHex(
                this->mImpl->mCore.identity.publicKey.data(),
                this->mImpl->mCore.identity.publicKey.size()
            )
        );

        this->mImpl->mControl.reset();
        auto const& deps = this->mImpl->mCore.runtime.deps();
        if (!deps.executorFactory || !deps.transportFactory) {
            this->mImpl->mCore.running.store(false);
            this->mImpl->mCore.stopping.store(true);
            return ll::makeStringError("database sync executor or transport factory is missing");
        }

        auto executor = deps.executorFactory->create(
            this->mImpl->mCore.config.transport.ioThreads,
            this->mImpl->mCore.config.transport.workerThreads
        );
        auto transport = deps.transportFactory->create();
        if (!executor || !transport) {
            this->mImpl->mCore.running.store(false);
            this->mImpl->mCore.stopping.store(true);
            return ll::makeStringError("database sync executor or transport creation failed");
        }
        auto executorStarted = executor->start();
        if (!executorStarted.has_value()) {
            this->mImpl->mCore.running.store(false);
            this->mImpl->mCore.stopping.store(true);
            return ll::forwardError(executorStarted.error());
        }

        this->mImpl->mCore.executor = executor;
        this->mImpl->mCore.transport = transport;
        this->mImpl->mCore.stopping.store(false);
        this->mImpl->mCore.running.store(true);

        auto transportStarted = transport->start(
            this->mImpl->mCore.config.bindAddress,
            this->mImpl->mCore.config.port,
            [this](std::shared_ptr<ISyncSocket> socket, std::string const& remoteIp) -> void {
                this->mImpl->mLink.accept(std::move(socket), remoteIp);
            }
        );
        if (!transportStarted.has_value()) {
            this->mImpl->mCore.running.store(false);
            this->mImpl->mCore.stopping.store(true);
            transport->stop();
            executor->stop();
            this->mImpl->mCore.transport.reset();
            this->mImpl->mCore.executor.reset();
            return ll::forwardError(transportStarted.error());
        }

        auto started = this->mImpl->mLink.start();
        if (!started.has_value()) {
            this->mImpl->mCore.running.store(false);
            this->mImpl->mCore.stopping.store(true);
            this->mImpl->mLink.stop();
            transport->stop();
            executor->stop();
            this->mImpl->mCore.transport.reset();
            this->mImpl->mCore.executor.reset();
            return ll::forwardError(started.error());
        }

        auto const& nodes = this->mImpl->mCore.config.nodes;
        std::string peers;
        for (auto const& node : nodes) {
            if (node.id == this->mImpl->mCore.config.nodeId)
                continue;
            if (!peers.empty())
                peers += ", ";
            peers += "node " + std::to_string(node.id) + "@" + node.address + ":"
                + std::to_string(node.port);
        }
        this->mImpl->mCore.runtime.logInfo(
            "DatabaseSync cluster: node " + std::to_string(this->mImpl->mCore.config.nodeId) + " of "
            + std::to_string(nodes.empty() ? 1 : nodes.size()) + ", quorum "
            + std::to_string(nodes.size() / 2 + 1) + ", fanout "
            + std::to_string(this->mImpl->mCore.config.spine.fanout) + ", peers=["
            + (peers.empty() ? "none" : peers) + "]"
        );
        this->mImpl->mCore.runtime.logInfo(
            "DatabaseSync listening on " + this->mImpl->mCore.config.bindAddress + ":"
            + std::to_string(this->mImpl->mCore.config.port) + " as node "
            + std::to_string(this->mImpl->mCore.config.nodeId)
        );

        return {};
    }

    void SyncService::stop() {
        if (!this->mImpl)
            return;
        if (!this->mImpl->mCore.running.exchange(false))
            return;

        this->mImpl->mLink.stop();
        if (this->mImpl->mCore.transport) {
            this->mImpl->mCore.transport->stop();
            this->mImpl->mCore.transport.reset();
        }
        if (this->mImpl->mCore.executor) {
            this->mImpl->mCore.executor->stop();
            this->mImpl->mCore.executor.reset();
        }
        this->mImpl->mCore.runtime.logInfo("DatabaseSync stopped");
    }

    bool SyncService::running() const noexcept {
        return this->mImpl && this->mImpl->mCore.running.load();
    }

    void SyncService::onLocalChange(std::string_view dataset, ChangeSet const& changeSet) {
        if (!this->mImpl || !this->mImpl->mCore.running.load())
            return;
        this->mImpl->mData.onLocalChange(dataset, changeSet);
    }

    void SyncService::requestLease() {
        if (!this->mImpl || !this->mImpl->mCore.running.load())
            return;
    }

    void SyncService::requestFence(std::string const& xuid) {
        if (!this->mImpl || !this->mImpl->mCore.running.load())
            return;
        this->mImpl->mControl.requestFence(xuid);
    }

    PlayerFenceView SyncService::playerFence(std::string const& xuid) const {
        PlayerFenceView out;
        if (!this->mImpl || !this->mImpl->mCore.running.load() || xuid.empty())
            return out;
        auto state = this->mImpl->mControl.fenceState(xuid);
        out.present = state.present;
        out.fence = state.fence;
        out.holder = state.holder;
        out.ready = state.ready;
        return out;
    }
}
