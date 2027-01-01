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
        syncConfig.playerShards = config.PlayerShards;
        syncConfig.tree.maxDepth = config.Tree.MaxDepth;
        syncConfig.tree.maxChildren = config.Tree.MaxChildren;
        syncConfig.election.heartbeatMs = config.Election.HeartbeatMs;
        syncConfig.election.electionTimeoutMinMs = config.Election.ElectionTimeoutMinMs;
        syncConfig.election.electionTimeoutMaxMs = config.Election.ElectionTimeoutMaxMs;
        syncConfig.election.leaseTtlMs = config.Election.LeaseTtlMs;
        syncConfig.journal.retentionHours = config.Journal.RetentionHours;
        syncConfig.journal.maxEntries = config.Journal.MaxEntries;
        syncConfig.journal.offlineGraceMinutes = config.Journal.OfflineGraceMinutes;
        syncConfig.transport.flushIntervalMs = config.Transport.FlushIntervalMs;
        syncConfig.transport.batchBytes = config.Transport.BatchBytes;
        syncConfig.transport.maxFrameBytes = static_cast<std::size_t>(config.Transport.MaxFrameBytes);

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
    }

    void DatabaseSyncDriver::stop() {
        if (this->mPlayerJoinListener) {
            ll::event::EventBus::getInstance().removeListener(this->mPlayerJoinListener);
            this->mPlayerJoinListener.reset();
        }

        data::sync::SyncRuntime::getInstance().stop();
    }

    void DatabaseSyncDriver::shutdown() {
        if (this->mPlayerJoinListener) {
            ll::event::EventBus::getInstance().removeListener(this->mPlayerJoinListener);
            this->mPlayerJoinListener.reset();
        }

        data::sync::SyncRuntime::getInstance().shutdown();
    }
}
