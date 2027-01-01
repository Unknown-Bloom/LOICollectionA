#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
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
#include "LOICollectionA/data/sync/internal/SyncFrame.h"
#include "LOICollectionA/data/sync/internal/SyncLink.h"

namespace LOICollection::data::sync {
    using namespace service_detail;

    struct SyncService::Impl {
        SyncCore mCore;
        SyncLink mLink;
        SyncControl mControl;
        SyncData mData;
        std::thread mTickThread;
        std::int64_t mLastPeriodic = 0;
        std::int64_t mLastTrim = 0;
        std::int64_t mProbeAt = 0;
        bool mProbeLogged = false;

        Impl(SyncConfig const& cfg, SyncRuntime& rt)
            : mCore(cfg, rt), mLink(mCore), mControl(mCore), mData(mCore) {
            this->mLink.bind(this->mControl, this->mData);
            this->mControl.bind(this->mLink);
            this->mData.bind(this->mLink, this->mControl);
        }

        std::int64_t nextDeadline(std::int64_t now) {
            std::int64_t deadline = this->mControl.nextDeadline(now);
            deadline = std::min(deadline, this->mLastPeriodic + kVectorIntervalMs);
            deadline = std::min(deadline, this->mLastTrim + kTrimIntervalMs);
            if (!this->mProbeLogged)
                deadline = std::min(deadline, this->mProbeAt);
            return deadline;
        }

        void tick() {
            auto now = steadyMs();
            this->mLink.checkIdle(now);
            if (!this->mProbeLogged && now >= this->mProbeAt
                && (now >= this->mProbeAt + kProbeLeaderWaitMs || this->mControl.leaderKnown())) {
                this->mProbeLogged = true;
                this->mControl.logClusterProbe();
            }

            auto tasks = this->mControl.tick(now);
            for (auto const& task : tasks) {
                if (task.target)
                    this->mLink.sendMessage(task.target, task.type, task.message);
                else
                    this->mLink.broadcast(task.type, task.message);
            }

            bool periodic = now - this->mLastPeriodic >= kVectorIntervalMs;
            if (periodic)
                this->mLastPeriodic = now;
            this->mData.dataTick(now, periodic);
            if (now - this->mLastTrim >= kTrimIntervalMs) {
                this->mLastTrim = now;
                this->mData.trimJournals(now);
            }
        }

        void tickLoop() {
            while (this->mCore.running.load() && !this->mCore.stopping.load()) {
                auto now = steadyMs();
                auto deadline = this->nextDeadline(now);
                {
                    std::unique_lock lock(this->mCore.wakeMutex);
                    if (!this->mCore.wakeFlag && this->mCore.running.load() && !this->mCore.stopping.load()) {
                        auto waitMs = deadline > now ? deadline - now : 0;
                        this->mCore.wake.wait_until(
                            lock,
                            std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs),
                            [&]() -> bool {
                                return this->mCore.wakeFlag || !this->mCore.running.load()
                                    || this->mCore.stopping.load();
                            }
                        );
                    }
                    this->mCore.wakeFlag = false;
                }
                if (!this->mCore.running.load() || this->mCore.stopping.load())
                    break;
                this->tick();
            }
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
        auto loadedIdentity = SyncCrypto::loadOrCreateIdentity(identityPath);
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
        this->mImpl->mCore.stopping.store(false);
        this->mImpl->mCore.running.store(true);
        this->mImpl->mProbeLogged = false;
        this->mImpl->mProbeAt = steadyMs() + kProbeSummaryMs;
        this->mImpl->mLastPeriodic = steadyMs();
        this->mImpl->mLastTrim = steadyMs();

        auto started = this->mImpl->mLink.start();
        if (!started.has_value()) {
            this->mImpl->mCore.running.store(false);
            this->mImpl->mCore.stopping.store(true);
            return ll::forwardError(started.error());
        }
        this->mImpl->mTickThread = std::thread([this]() -> void { this->mImpl->tickLoop(); });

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
            + std::to_string(nodes.size() / 2 + 1) + ", peers=[" + (peers.empty() ? "none" : peers) + "]"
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

        this->mImpl->mCore.stopping.store(true);
        this->mImpl->mCore.notify();

        if (this->mImpl->mTickThread.joinable())
            this->mImpl->mTickThread.join();
        this->mImpl->mLink.stop();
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

        this->mImpl->mControl.requestLease();
    }
}
