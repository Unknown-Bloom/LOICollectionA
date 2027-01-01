#include <atomic>
#include <chrono>
#include <string>
#include <utility>
#include <filesystem>

#include <ll/api/Expected.h>
#include <ll/api/event/EventBus.h>
#include <ll/api/event/player/PlayerJoinEvent.h>
#include <ll/api/io/Logger.h>
#include <ll/api/io/LoggerRegistry.h>

#include <mc/world/actor/player/Player.h>

#include "LOICollectionA/ConfigPlugin.h"
#include "LOICollectionA/include/DatabaseSyncDriver.h"

#include "LOICollectionA/data/sync/IdentityStore.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"

namespace LOICollection {
    void DatabaseSyncDriver::configure(::Config::C_DatabaseSync const& config, std::filesystem::path const& dataDir) {
        if (!config.Enabled)
            return;

        auto logger = ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA");

        this->mDiagnosticsIntervalSeconds = config.Diagnostics.IntervalSeconds;
        this->mDiagnosticsAlertThrottleSeconds = config.Diagnostics.AlertThrottleSeconds;
        this->mDiagnosticsLagWarnMs = config.Diagnostics.LagWarnMs;

        data::sync::SyncConfig syncConfig;
        syncConfig.enabled = config.Enabled;
        syncConfig.nodeId = config.NodeId;
        syncConfig.bindAddress = config.BindAddress;
        syncConfig.port = config.Port;
        syncConfig.secret = config.Secret;
        syncConfig.trustOnFirstUse = config.TrustOnFirstUse;
        syncConfig.handshakeTimeoutMs = config.HandshakeTimeoutMs;
        syncConfig.maxConcurrentHandshakes = config.MaxConcurrentHandshakes;
        syncConfig.handshakeClockSkewMs = config.HandshakeClockSkewMs;
        syncConfig.maxHlcSkewMs = config.MaxHlcSkewMs;
        syncConfig.datasets = config.Datasets;
        syncConfig.tree.maxDepth = config.Tree.MaxDepth;
        syncConfig.tree.maxChildren = config.Tree.MaxChildren;
        syncConfig.election.heartbeatMs = config.Election.HeartbeatMs;
        syncConfig.election.electionTimeoutMinMs = config.Election.ElectionTimeoutMinMs;
        syncConfig.election.electionTimeoutMaxMs = config.Election.ElectionTimeoutMaxMs;
        syncConfig.election.leaseTtlMs = config.Election.LeaseTtlMs;
        syncConfig.journal.retentionHours = config.Journal.RetentionHours;
        syncConfig.journal.maxEntries = config.Journal.MaxEntries;
        syncConfig.journal.offlineGraceMinutes = config.Journal.OfflineGraceMinutes;
        syncConfig.transport.batchBytes = config.Transport.BatchBytes;
        syncConfig.transport.maxFrameBytes = static_cast<std::size_t>(config.Transport.MaxFrameBytes);
        syncConfig.transport.batchWindowMs = config.Transport.BatchWindowMs;
        syncConfig.transport.maxBatchLeaves = static_cast<std::size_t>(
            config.Transport.MaxBatchLeaves > 0 ? config.Transport.MaxBatchLeaves : 128
        );
        syncConfig.transport.packBytes = static_cast<std::size_t>(
            config.Transport.PackBytes > 0 ? config.Transport.PackBytes : 1048576
        );
        syncConfig.transport.ioThreads = config.Transport.IoThreads;
        syncConfig.transport.workerThreads = config.Transport.WorkerThreads;
        syncConfig.transport.queueBytes = static_cast<std::size_t>(
            config.Transport.QueueBytes > 0 ? config.Transport.QueueBytes : 4194304
        );
        syncConfig.transport.frameDeadlineMs = config.Transport.FrameDeadlineMs;
        syncConfig.transport.writeStallMs = config.Transport.WriteStallMs;
        syncConfig.transport.durableWrites = config.Transport.DurableWrites;
        syncConfig.spine.fanout = config.Spine.Fanout;
        syncConfig.spine.maxHops = config.Spine.MaxHops;
        syncConfig.spine.floodDedupEntries = static_cast<std::size_t>(
            config.Spine.FloodDedupEntries > 0 ? config.Spine.FloodDedupEntries : 4096
        );
        syncConfig.repair.digestIntervalSeconds = config.Repair.DigestIntervalSeconds;
        syncConfig.repair.snapshotPageBytes = static_cast<std::size_t>(
            config.Repair.SnapshotPageBytes > 0 ? config.Repair.SnapshotPageBytes : 262144
        );
        syncConfig.repair.snapshotStageBytes = static_cast<std::size_t>(
            config.Repair.SnapshotStageBytes > 0 ? config.Repair.SnapshotStageBytes : 67108864
        );
        syncConfig.repair.snapshotResumeWindowMs = config.Repair.SnapshotResumeWindowMs;
        syncConfig.repair.maxInboundSnapshots = config.Repair.MaxInboundSnapshots;
        syncConfig.repair.maxInboundSnapshotBytesPerSecond = static_cast<std::int64_t>(
            config.Repair.MaxInboundSnapshotBytesPerSecond
        );
        syncConfig.repair.installSnapshot = config.Repair.InstallSnapshot;
        syncConfig.playerFence.mode = config.PlayerFence.Mode;
        syncConfig.playerFence.timeoutMs = config.PlayerFence.TimeoutMs;
        syncConfig.playerFence.batchWindowMs = config.PlayerFence.BatchWindowMs;
        syncConfig.diagnostics.intervalSeconds = config.Diagnostics.IntervalSeconds;
        syncConfig.diagnostics.alertThrottleSeconds = config.Diagnostics.AlertThrottleSeconds;
        syncConfig.diagnostics.lagWarnMs = config.Diagnostics.LagWarnMs;
        syncConfig.diagnostics.format = config.Diagnostics.Format;
        syncConfig.tablePolicies.reserve(config.Policies.size());
        for (auto const& item : config.Policies) {
            data::sync::SyncTablePolicyConfig policy;
            policy.dataset = item.Dataset;
            policy.table = item.Table;
            if (item.Policy == "SingleWriter")
                policy.policy = data::sync::SyncTablePolicy::SingleWriter;
            else if (item.Policy == "LocalOnly")
                policy.policy = data::sync::SyncTablePolicy::LocalOnly;
            else if (item.Policy == "KeyOwner")
                policy.policy = data::sync::SyncTablePolicy::KeyOwner;
            else
                policy.policy = data::sync::SyncTablePolicy::Lww;
            syncConfig.tablePolicies.push_back(std::move(policy));
        }

        syncConfig.nodes.reserve(config.Nodes.size());
        for (auto const& node : config.Nodes) {
            data::sync::SyncNodeConfig entry;
            entry.id = node.NodeId;
            entry.address = node.Address;
            entry.port = node.Port;
            entry.publicKey = node.PublicKey;
            syncConfig.nodes.push_back(std::move(entry));
        }

        auto configured = data::sync::SyncRuntime::getInstance().configure(syncConfig, dataDir);
        if (!configured.has_value()) {
            configured.error().log(*logger);
            logger->error("DatabaseSync configuration is invalid, synchronization is disabled.");
        } else {
            logger->info("Initialization of database synchronization completed.");
        }
    }

    void DatabaseSyncDriver::start() {
        auto logger = ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA");

        if (!this->mPlayerJoinListener) {
            this->mPlayerJoinListener = ll::event::EventBus::getInstance()
                .emplaceListener<ll::event::PlayerJoinEvent>([](ll::event::PlayerJoinEvent& event) -> void {
                    auto& runtime = data::sync::SyncRuntime::getInstance();
                    if (!runtime.enabled())
                        return;

                    Player& player = event.self();
                    if (player.isSimulatedPlayer())
                        return;

                    std::string xuid(player.getXuid());
                    if (xuid.empty())
                        return;

                    std::string uuid = player.getUuid().asString();
                    data::sync::IdentityStore::getInstance().record(
                        uuid, xuid, std::string(player.getRealName()), true
                    );
                    runtime.claimPlayer(xuid, uuid);
                });
        }

        if (auto started = data::sync::SyncRuntime::getInstance().start(); !started.has_value())
            started.error().log(*logger);
        else
            this->startDiagnostics();
    }

    void DatabaseSyncDriver::startDiagnostics() {
        if (!data::sync::SyncRuntime::getInstance().enabled())
            return;
        this->stopDiagnostics();
        int intervalSeconds = this->mDiagnosticsIntervalSeconds > 0
            ? this->mDiagnosticsIntervalSeconds : 60;
        int throttleSeconds = this->mDiagnosticsAlertThrottleSeconds > 0
            ? this->mDiagnosticsAlertThrottleSeconds : 0;
        int lagWarnMs = this->mDiagnosticsLagWarnMs;
        {
            std::lock_guard lock(this->mDiagnosticsMutex);
            this->mDiagnosticsStop = false;
        }
        this->mDiagnosticsThread = std::thread(
            [this, intervalSeconds, throttleSeconds, lagWarnMs]() -> void {
                auto logger = ll::io::LoggerRegistry::getInstance().getOrCreate("LOICollectionA");
                std::uint64_t lastVerifyFailures = 0;
                std::uint64_t lastRateLimited = 0;
                bool lagWarned = false;
                bool pendingAlert = false;
                auto lastAlert = std::chrono::steady_clock::time_point::min();
                for (;;) {
                    auto next = std::chrono::steady_clock::now()
                        + std::chrono::seconds(intervalSeconds);
                    {
                        std::unique_lock lock(this->mDiagnosticsMutex);
                        if (this->mDiagnosticsCv.wait_until(
                                lock, next, [this]() -> bool { return this->mDiagnosticsStop; }
                            ))
                            break;
                    }
                    auto& runtime = data::sync::SyncRuntime::getInstance();
                    if (!runtime.running())
                        continue;
                    auto metrics = runtime.metrics();
                    logger->info("{}", runtime.diagnostics());
                    auto now = std::chrono::steady_clock::now();
                    bool newFailure = metrics.verifyFailures > lastVerifyFailures;
                    bool newRateLimit = metrics.rateLimited > lastRateLimited;
                    bool lagHigh = lagWarnMs >= 0 && metrics.lastApplyLagMs > lagWarnMs;
                    bool lagCrossed = lagHigh && !lagWarned;
                    lastVerifyFailures = metrics.verifyFailures;
                    lastRateLimited = metrics.rateLimited;
                    lagWarned = lagHigh;
                    if (newFailure || newRateLimit || lagCrossed)
                        pendingAlert = true;
                    if (!pendingAlert)
                        continue;
                    if (throttleSeconds > 0 && lastAlert != std::chrono::steady_clock::time_point::min()
                        && now - lastAlert < std::chrono::seconds(throttleSeconds))
                        continue;
                    pendingAlert = false;
                    lastAlert = now;
                    logger->warn(
                        "DatabaseSync diagnostics alert: verifyFailures={} rateLimited={} lastApplyLagMs={} "
                        "lwwOverwrites={} repairThrottled={}",
                        metrics.verifyFailures, metrics.rateLimited, metrics.lastApplyLagMs,
                        metrics.lwwOverwrites, metrics.repairThrottled
                    );
                }
            }
        );
    }

    void DatabaseSyncDriver::stopDiagnostics() {
        {
            std::lock_guard lock(this->mDiagnosticsMutex);
            this->mDiagnosticsStop = true;
        }
        this->mDiagnosticsCv.notify_all();
        if (this->mDiagnosticsThread.joinable())
            this->mDiagnosticsThread.join();
    }

    void DatabaseSyncDriver::stop() {
        this->stopDiagnostics();
        if (this->mPlayerJoinListener) {
            ll::event::EventBus::getInstance().removeListener(this->mPlayerJoinListener);
            this->mPlayerJoinListener.reset();
        }

        data::sync::SyncRuntime::getInstance().stop();
    }

    void DatabaseSyncDriver::shutdown() {
        this->stopDiagnostics();
        if (this->mPlayerJoinListener) {
            ll::event::EventBus::getInstance().removeListener(this->mPlayerJoinListener);
            this->mPlayerJoinListener.reset();
        }

        data::sync::SyncRuntime::getInstance().shutdown();
    }
}
