#include <algorithm>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/data/sqlite/block/BlockStore.h"

#include "LOICollectionA/data/sync/IdentityStore.h"
#include "LOICollectionA/data/sync/JsonSyncSource.h"
#include "LOICollectionA/data/sync/SqliteSyncSource.h"
#include "LOICollectionA/data/sync/SyncClock.h"
#include "LOICollectionA/data/sync/SyncDiagnostics.h"
#include "LOICollectionA/data/sync/SyncJournal.h"
#include "LOICollectionA/data/sync/SyncLog.h"
#include "LOICollectionA/data/sync/SyncRandom.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/SyncService.h"
#include "LOICollectionA/data/sync/SyncSource.h"
#include "LOICollectionA/data/sync/internal/SyncAsioExecutor.h"
#include "LOICollectionA/data/sync/internal/SyncAsioTransport.h"

namespace LOICollection::data::sync {
    namespace detail {
        TableSchema schemaOfCore(BlockStore& store, LOICollection::data::detail::TypedTableCore const& core) {
            TableSchema schema;
            schema.dataset = std::string(store.dataset());
            schema.name = std::string(core.name());
            schema.version = core.version();
            schema.typeName = std::string(core.typeName());
            schema.mode = core.mode() == TypedRowMode::Identity ? 1 : 0;
            schema.columns.reserve(core.columns().size());
            for (auto const& column : core.columns()) {
                ColumnSchema out;
                out.name = column.name;
                out.indexed = column.indexed;
                switch (column.affinity) {
                    case CellAffinity::Integer: out.affinity = ColumnAffinity::Integer; break;
                    case CellAffinity::Real: out.affinity = ColumnAffinity::Real; break;
                    case CellAffinity::Blob: out.affinity = ColumnAffinity::Blob; break;
                    default: out.affinity = ColumnAffinity::Text; break;
                }
                schema.columns.push_back(std::move(out));
            }
            return schema;
        }
    }

    struct SyncRuntime::Impl {
        SyncNodeDeps mDeps;
        IdentityStore mIdentities;
        SyncSourceRegistry mSources;
        mutable std::mutex mMutex;
        SyncConfig mConfig;
        std::filesystem::path mDataDir;
        bool mConfigured = false;
        std::unordered_map<std::string, std::unique_ptr<DatasetState>> mDatasets;
        std::shared_ptr<SyncService> mService;
        mutable std::mutex mIdentityMutex;
        std::optional<NodeIdentity> mIdentity;

        std::atomic<std::uint64_t> mApplyRows{ 0 };
        std::atomic<std::uint64_t> mApplySkipped{ 0 };
        std::atomic<std::uint64_t> mStaleRejected{ 0 };
        std::atomic<std::uint64_t> mPolicyRejected{ 0 };
        std::atomic<std::uint64_t> mJournalTrimmed{ 0 };
        std::atomic<std::uint64_t> mCellGcRows{ 0 };
        std::atomic<std::uint64_t> mSnapshotRowsSent{ 0 };
        std::atomic<std::uint64_t> mSnapshotRowsReceived{ 0 };
        std::atomic<std::uint64_t> mVerifyFailures{ 0 };
        std::atomic<std::uint64_t> mRateLimited{ 0 };
        std::atomic<std::uint64_t> mDigestMismatches{ 0 };
        std::atomic<std::uint64_t> mFenceAcquired{ 0 };
        std::atomic<std::uint64_t> mFenceRejected{ 0 };
        std::atomic<std::uint64_t> mFenceTimeouts{ 0 };
        std::atomic<std::int64_t> mLastApplyLagMs{ 0 };
        std::atomic<std::uint64_t> mLwwOverwrites{ 0 };
        std::atomic<std::uint64_t> mSnapshotBytesSent{ 0 };
        std::atomic<std::uint64_t> mSnapshotBytesReceived{ 0 };
        std::atomic<std::uint64_t> mRepairThrottled{ 0 };

        mutable std::mutex mPolicyMutex;
        std::unordered_map<std::string, SyncTablePolicy> mTablePolicies;

        explicit Impl(SyncNodeDeps deps) : mDeps(std::move(deps)) {
            if (!this->mDeps.clock)
                this->mDeps.clock = makeShared<RealSyncClock>();
            if (!this->mDeps.random)
                this->mDeps.random = makeShared<RealSyncRandom>();
            if (!this->mDeps.logSink)
                this->mDeps.logSink = makeShared<RealSyncLogSink>();
        }
    };

    SyncNodeDeps defaultSyncNodeDeps() {
        SyncNodeDeps deps;
        deps.clock = makeShared<RealSyncClock>();
        deps.random = makeShared<RealSyncRandom>();
        deps.executorFactory = makeShared<service_detail::AsioExecutorFactory>();
        deps.transportFactory = makeShared<service_detail::AsioTransportFactory>();
        deps.logSink = makeShared<RealSyncLogSink>();
        return deps;
    }

    SyncRuntime::SyncRuntime() : SyncRuntime(defaultSyncNodeDeps()) {}

    SyncRuntime::SyncRuntime(SyncNodeDeps deps)
        : mImpl(makeOwned<Impl>(std::move(deps))) {}

    SyncRuntime::~SyncRuntime() {
        this->shutdown();
    }

    SyncRuntime& SyncRuntime::getInstance() {
        static SyncRuntime instance;
        return instance;
    }

    ISyncClock& SyncRuntime::clock() const noexcept {
        return *this->mImpl->mDeps.clock;
    }

    ISyncRandom& SyncRuntime::random() const noexcept {
        return *this->mImpl->mDeps.random;
    }

    IdentityStore& SyncRuntime::identities() noexcept {
        return this->mImpl->mIdentities;
    }

    SyncSourceRegistry& SyncRuntime::sources() noexcept {
        return this->mImpl->mSources;
    }

    ISyncLogSink& SyncRuntime::logSink() const noexcept {
        return *this->mImpl->mDeps.logSink;
    }

    SyncNodeDeps const& SyncRuntime::deps() const noexcept {
        return this->mImpl->mDeps;
    }

    ll::Expected<void> SyncRuntime::configure(SyncConfig const& config, std::filesystem::path const& dataDir) {
        SyncConfig effective = config.withDefaults();
        auto validated = effective.validate();
        if (!validated.has_value())
            return ll::forwardError(validated.error());

        if (!effective.enabled) {
            std::lock_guard lock(this->mImpl->mMutex);
            this->mImpl->mConfig = effective;
            this->mImpl->mDataDir = dataDir;
            this->mImpl->mConfigured = false;
            return {};
        }

        std::vector<std::string> datasets;
        std::vector<std::string> jsonDatasets;
        datasets.reserve(effective.datasets.size());
        for (auto const& item : effective.datasets) {
            if (item.empty())
                continue;
            if (item.starts_with("json:")) {
                if (JsonSyncSource::isSupportedDataset(item)) {
                    if (std::find(jsonDatasets.begin(), jsonDatasets.end(), item) == jsonDatasets.end())
                        jsonDatasets.push_back(item);
                } else {
                    this->logWarn("DatabaseSync unknown json dataset '" + item + "', ignored");
                }
                continue;
            }
            if (item == "behaviorevent" || item == "data:behaviorevent") {
                this->logWarn("DatabaseSync dataset '" + item + "' is excluded from synchronization");
                continue;
            }
            std::string name = item;
            if (item == "settings" || item == "blacklist" || item == "mute" || item == "chat"
                || item == "market" || item == "statistics" || item == "tpa" || item == "web")
                name = "data:" + item;
            if (std::find(datasets.begin(), datasets.end(), name) == datasets.end())
                datasets.push_back(std::move(name));
        }

        std::shared_ptr<JsonSyncSource> jsonSource;
        if (!jsonDatasets.empty()) {
            jsonSource = makeShared<JsonSyncSource>(*this);
            auto opened = jsonSource->open(dataDir / "sync" / "json_sync.db");
            if (!opened.has_value()) {
                this->logError("Failed to open json sync store: " + opened.error().message());
                jsonSource->closeEngine();
                jsonSource.reset();
            }
        }

        if (effective.identityFile.empty())
            effective.identityFile = (dataDir / "sync" / "node_identity.key").string();
        if (effective.trustStoreFile.empty())
            effective.trustStoreFile = (dataDir / "sync" / "trusted_nodes.json").string();
        effective.datasets = datasets;
        if (jsonSource) {
            for (auto const& item : jsonDatasets)
                effective.datasets.push_back(item);
        }

        auto identity = this->mImpl->mIdentities.open(dataDir / "sync" / "identity.db");
        if (!identity.has_value()) {
            if (jsonSource)
                jsonSource->closeEngine();
            return ll::forwardError(identity.error());
        }

        this->mImpl->mSources.registerSource("sqlite", makeShared<SqliteSyncSource>(*this));
        if (jsonSource)
            this->mImpl->mSources.registerSource("json", jsonSource);

        std::vector<std::unique_ptr<DatasetState>> jsonStates;
        if (jsonSource) {
            for (auto const& item : jsonDatasets) {
                auto state = makeOwned<DatasetState>(this->clock());
                state->name = item;
                state->kind = "json";
                jsonSource->prepareDataset(*state);
                jsonStates.push_back(std::move(state));
            }
        }

        auto nodeCount = effective.nodes.size();
        {
            std::lock_guard lock(this->mImpl->mMutex);
            this->mImpl->mConfig = std::move(effective);
            this->mImpl->mDataDir = dataDir;
            this->mImpl->mConfigured = true;
            for (auto& state : jsonStates)
                this->mImpl->mDatasets[state->name] = std::move(state);
        }
        {
            std::lock_guard lock(this->mImpl->mPolicyMutex);
            this->mImpl->mTablePolicies.clear();
        }
        for (auto const& item : effective.tablePolicies)
            this->setTablePolicy(item.dataset, item.table, item.policy);

        if (nodeCount % 2 == 0)
            this->logWarn(
                "DatabaseSync has an even number of voters (" + std::to_string(nodeCount)
                + "), majority requires " + std::to_string(nodeCount / 2 + 1)
            );

        auto ensured = this->ensureNodeIdentity();
        if (!ensured.has_value()) {
            std::lock_guard lock(this->mImpl->mMutex);
            this->mImpl->mConfigured = false;
            return ll::forwardError(ensured.error());
        }

        return {};
    }

    std::optional<NodeIdentity> SyncRuntime::nodeIdentity() const {
        std::lock_guard lock(this->mImpl->mIdentityMutex);
        return this->mImpl->mIdentity;
    }

    ll::Expected<NodeIdentity> SyncRuntime::ensureNodeIdentity() {
        {
            std::lock_guard lock(this->mImpl->mIdentityMutex);
            if (this->mImpl->mIdentity.has_value())
                return *this->mImpl->mIdentity;
        }
        std::string path;
        {
            std::lock_guard lock(this->mImpl->mMutex);
            path = this->mImpl->mConfig.identityFile;
        }
        if (path.empty())
            path = "data/sync/node_identity.key";
        auto loaded = SyncCrypto::loadOrCreateIdentity(path, this->random());
        if (!loaded.has_value())
            return ll::forwardError(loaded.error());
        {
            std::lock_guard lock(this->mImpl->mIdentityMutex);
            if (!this->mImpl->mIdentity.has_value())
                this->mImpl->mIdentity = *loaded;
            return *this->mImpl->mIdentity;
        }
    }

    void SyncRuntime::shutdown() {
        std::shared_ptr<SyncService> service;
        {
            std::lock_guard lock(this->mImpl->mMutex);
            service = std::move(this->mImpl->mService);
        }
        if (service) {
            service->stop();
            service.reset();
        }

        if (auto jsonSrc = this->mImpl->mSources.source("json"))
            jsonSrc->shutdown();

        std::unordered_map<std::string, std::unique_ptr<DatasetState>> datasets;
        {
            std::lock_guard lock(this->mImpl->mMutex);
            datasets = std::move(this->mImpl->mDatasets);
            this->mImpl->mConfigured = false;
        }
        {
            std::lock_guard lock(this->mImpl->mIdentityMutex);
            this->mImpl->mIdentity.reset();
        }
        for (auto& [name, dataset] : datasets)
            if (dataset && dataset->store)
                dataset->store->setSyncEnabled(false);
        datasets.clear();

        {
            std::lock_guard lock(this->mImpl->mPolicyMutex);
            this->mImpl->mTablePolicies.clear();
        }
        this->mImpl->mApplyRows.store(0);
        this->mImpl->mApplySkipped.store(0);
        this->mImpl->mStaleRejected.store(0);
        this->mImpl->mPolicyRejected.store(0);
        this->mImpl->mJournalTrimmed.store(0);
        this->mImpl->mCellGcRows.store(0);
        this->mImpl->mSnapshotRowsSent.store(0);
        this->mImpl->mSnapshotRowsReceived.store(0);
        this->mImpl->mVerifyFailures.store(0);
        this->mImpl->mRateLimited.store(0);
        this->mImpl->mDigestMismatches.store(0);
        this->mImpl->mFenceAcquired.store(0);
        this->mImpl->mFenceRejected.store(0);
        this->mImpl->mFenceTimeouts.store(0);
        this->mImpl->mLastApplyLagMs.store(0);
        this->mImpl->mLwwOverwrites.store(0);
        this->mImpl->mSnapshotBytesSent.store(0);
        this->mImpl->mSnapshotBytesReceived.store(0);
        this->mImpl->mRepairThrottled.store(0);

        this->mImpl->mIdentities.close();
    }

    bool SyncRuntime::enabled() const noexcept {
        std::lock_guard lock(this->mImpl->mMutex);
        return this->mImpl->mConfigured && this->mImpl->mConfig.enabled;
    }

    SyncConfig const& SyncRuntime::config() const noexcept {
        return this->mImpl->mConfig;
    }

    std::filesystem::path const& SyncRuntime::dataDir() const noexcept {
        return this->mImpl->mDataDir;
    }

    void SyncRuntime::mountDataset(std::string_view dataset, BlockStore& store) {
        SyncConfig config;
        {
            std::lock_guard lock(this->mImpl->mMutex);
            if (!this->mImpl->mConfigured || !this->mImpl->mConfig.enabled)
                return;
            config = this->mImpl->mConfig;
        }
        if (!config.hasDataset(dataset))
            return;

        store.bindRuntime(this);
        auto ensured = journal::ensureTables(store);
        if (!ensured.has_value()) {
            this->logError("Failed to initialize sync tables for dataset '" + std::string(dataset) + "': " + ensured.error().message());
            store.setSyncEnabled(false);
            return;
        }

        auto state = makeOwned<DatasetState>(this->clock());
        state->name = std::string(dataset);
        state->store = &store;

        auto hlc = journal::loadHlc(store);
        if (hlc.has_value() && hlc->has_value())
            state->hlc.reset(**hlc);

        auto applied = journal::readApplied(store, config.nodeId);
        if (applied.has_value())
            state->lastSeq = applied.value();

        auto baseline = journal::readState(store, "baseline_ready");
        if (baseline.has_value() && baseline->has_value() && **baseline == "1")
            state->baselineReady = true;

        store.setDataset(std::string(dataset));
        store.setSyncEnabled(true);

        std::lock_guard lock(this->mImpl->mMutex);
        this->mImpl->mDatasets[std::string(dataset)] = std::move(state);
    }

    void SyncRuntime::registerTypedTable(BlockStore& store, LOICollection::data::detail::TypedTableCore const& core) {
        if (!store.syncEnabled())
            return;

        auto dataset = this->dataset(store.dataset());
        if (!dataset)
            return;

        auto schema = detail::schemaOfCore(store, core);
        {
            std::lock_guard lock(dataset->mutex);
            auto& entry = dataset->tables[std::string(core.name())];
            entry.schema = schema;
            entry.core = core;
            entry.timeFold = false;
        }

        auto written = journal::writeSchema(store, schema);
        if (!written.has_value())
            this->logError("Failed to persist schema for table '" + std::string(core.name()) + "': " + written.error().message());
    }

    void SyncRuntime::registerTimeFold(BlockStore& store, std::string_view name) {
        if (!store.syncEnabled())
            return;

        auto written = source::registerTimeFoldSchema(store, store.dataset(), name);
        if (!written.has_value())
            this->logError("Failed to register timefold schema '" + std::string(name) + "': " + written.error().message());
    }

    void SyncRuntime::claimPlayer(std::string const& xuid, std::string const& localUuid) {
        if (!this->enabled() || xuid.empty() || localUuid.empty())
            return;

        for (auto dataset : this->datasets()) {
            if (!dataset)
                continue;
            if (!dataset->store) {
                if (auto src = this->mImpl->mSources.source(dataset->kind)) {
                    if (auto claimed = src->claim(*dataset, xuid, localUuid); !claimed.has_value())
                        this->logWarn("Failed to claim json dataset '" + dataset->name + "': " + claimed.error().message());
                }
                continue;
            }
            std::vector<std::string> tables;
            {
                std::lock_guard lock(dataset->mutex);
                for (auto const& [name, entry] : dataset->tables)
                    if (!entry.timeFold && entry.schema.rowXuidSlot().has_value())
                        tables.push_back(name);
            }

            for (auto const& table : tables) {
                auto claimed = source::claimTable(*dataset, table, xuid, localUuid);
                if (!claimed.has_value())
                    this->logWarn(
                        "Failed to claim table '" + table + "' for xuid " + xuid + ": " + claimed.error().message()
                    );
            }
        }

        std::shared_ptr<SyncService> service;
        {
            std::lock_guard lock(this->mImpl->mMutex);
            service = this->mImpl->mService;
        }
        if (service)
            service->requestFence(xuid);
    }

    bool SyncRuntime::authorizePlayerWrite(std::string const& xuid, std::uint64_t& fence) {
        fence = 0;
        auto mode = this->mImpl->mConfig.playerFence.mode;
        if (mode == "Off")
            return true;
        auto svc = this->service();
        if (!svc || !svc->running())
            return true;
        auto state = svc->playerFence(xuid);
        if (!state.present || state.holder != this->mImpl->mConfig.nodeId)
            return false;
        if (mode == "Quorum" && !state.ready)
            return false;
        fence = state.fence;
        return fence != 0;
    }

    bool SyncRuntime::acceptRemoteFence(std::string const& xuid, std::uint64_t fence) {
        if (fence == 0)
            return true;
        if (this->mImpl->mConfig.playerFence.mode == "Off")
            return true;
        auto svc = this->service();
        if (!svc || !svc->running())
            return true;
        auto state = svc->playerFence(xuid);
        if (!state.present)
            return true;
        return fence >= state.fence;
    }

    observer<DatasetState> SyncRuntime::dataset(std::string_view name) noexcept {
        std::lock_guard lock(this->mImpl->mMutex);
        auto it = this->mImpl->mDatasets.find(std::string(name));
        if (it == this->mImpl->mDatasets.end())
            return {};
        return it->second.get();
    }

    std::vector<observer<DatasetState>> SyncRuntime::datasets() {
        std::vector<observer<DatasetState>> out;
        std::lock_guard lock(this->mImpl->mMutex);
        out.reserve(this->mImpl->mDatasets.size());
        for (auto const& [name, dataset] : this->mImpl->mDatasets)
            out.push_back(dataset.get());
        return out;
    }

    std::optional<TableSchema> SyncRuntime::findTableSchema(
        std::string_view datasetName, std::string_view table
    ) const {
        std::lock_guard lock(this->mImpl->mMutex);
        auto it = this->mImpl->mDatasets.find(std::string(datasetName));
        if (it == this->mImpl->mDatasets.end())
            return std::nullopt;

        if (!it->second)
            return std::nullopt;
        std::lock_guard tableLock(it->second->mutex);
        auto tableIt = it->second->tables.find(std::string(table));
        if (tableIt == it->second->tables.end())
            return std::nullopt;
        return tableIt->second.schema;
    }

    std::optional<LOICollection::data::detail::TypedTableCore> SyncRuntime::findTableCore(
        std::string_view datasetName, std::string_view table
    ) const {
        std::lock_guard lock(this->mImpl->mMutex);
        auto it = this->mImpl->mDatasets.find(std::string(datasetName));
        if (it == this->mImpl->mDatasets.end())
            return std::nullopt;

        if (!it->second)
            return std::nullopt;
        std::lock_guard tableLock(it->second->mutex);
        auto tableIt = it->second->tables.find(std::string(table));
        if (tableIt == it->second->tables.end() || !tableIt->second.core.has_value())
            return std::nullopt;
        return tableIt->second.core;
    }

    std::vector<std::pair<std::string, TableSchema>> SyncRuntime::tableList(
        std::string_view datasetName
    ) const {
        std::vector<std::pair<std::string, TableSchema>> out;
        std::lock_guard lock(this->mImpl->mMutex);
        auto it = this->mImpl->mDatasets.find(std::string(datasetName));
        if (it == this->mImpl->mDatasets.end() || !it->second)
            return out;

        std::lock_guard tableLock(it->second->mutex);
        out.reserve(it->second->tables.size());
        for (auto const& [name, entry] : it->second->tables)
            out.emplace_back(name, entry.schema);
        return out;
    }

    Seq SyncRuntime::peekNextSeq(std::string_view datasetName) {
        auto dataset = this->dataset(datasetName);
        if (!dataset)
            return 0;

        std::lock_guard lock(dataset->mutex);
        return dataset->lastSeq + 1;
    }

    void SyncRuntime::markSeqCommitted(std::string_view datasetName, Seq seq) {
        auto dataset = this->dataset(datasetName);
        if (!dataset)
            return;

        std::lock_guard lock(dataset->mutex);
        if (seq > dataset->lastSeq)
            dataset->lastSeq = seq;
    }

    Hlc SyncRuntime::nextHlc(std::string_view datasetName) {
        auto dataset = this->dataset(datasetName);
        if (!dataset)
            return Hlc{this->clock().wallMs(), 0};
        return dataset->hlc.next();
    }

    void SyncRuntime::observeHlc(std::string_view datasetName, Hlc hlc) {
        auto dataset = this->dataset(datasetName);
        if (dataset)
            (void)dataset->hlc.observe(hlc);
    }

    void SyncRuntime::onLocalCommitted(std::string_view datasetName, ChangeSet const& changeSet) {
        this->markSeqCommitted(datasetName, changeSet.seq);
        std::shared_ptr<SyncService> service;
        {
            std::lock_guard lock(this->mImpl->mMutex);
            service = this->mImpl->mService;
        }
        if (service)
            service->onLocalChange(datasetName, changeSet);
    }

    ll::Expected<void> SyncRuntime::start() {
        if (!this->enabled())
            return {};

        for (auto dataset : this->datasets()) {
            if (!dataset)
                continue;
            if (!dataset->store) {
                if (auto src = this->mImpl->mSources.source(dataset->kind)) {
                    auto initialized = src->initialize(*dataset);
                    if (!initialized.has_value())
                        this->logWarn("Baseline json dataset '" + dataset->name + "' failed: " + initialized.error().message());
                }
                continue;
            }
            std::vector<std::pair<std::string, bool>> tables;
            {
                std::lock_guard lock(dataset->mutex);
                for (auto const& [name, entry] : dataset->tables)
                    tables.emplace_back(name, entry.baseline);
            }
            for (auto const& [table, done] : tables) {
                if (done)
                    continue;
                auto baselined = source::baselineTable(*dataset, table);
                if (!baselined.has_value())
                    this->logWarn("Baseline table '" + table + "' failed: " + baselined.error().message());
            }
        }

        SyncConfig config;
        {
            std::lock_guard lock(this->mImpl->mMutex);
            if (this->mImpl->mService)
                return {};
            if (!this->mImpl->mConfigured || !this->mImpl->mConfig.enabled)
                return {};
            config = this->mImpl->mConfig;
        }

        auto service = makeShared<SyncService>(config, *this);
        auto started = service->start();
        if (!started.has_value())
            return ll::forwardError(started.error());

        bool installed = false;
        {
            std::lock_guard lock(this->mImpl->mMutex);
            if (this->mImpl->mConfigured && this->mImpl->mConfig.enabled && !this->mImpl->mService) {
                this->mImpl->mService = std::move(service);
                installed = true;
            }
        }
        if (!installed)
            service->stop();
        return {};
    }

    void SyncRuntime::stop() {
        std::shared_ptr<SyncService> service;
        {
            std::lock_guard lock(this->mImpl->mMutex);
            service = std::move(this->mImpl->mService);
        }
        if (service) {
            service->stop();
            service.reset();
        }
    }

    bool SyncRuntime::running() const noexcept {
        std::lock_guard lock(this->mImpl->mMutex);
        return this->mImpl->mService && this->mImpl->mService->running();
    }

    observer<SyncService> SyncRuntime::service() const noexcept {
        std::lock_guard lock(this->mImpl->mMutex);
        return this->mImpl->mService.get();
    }

    void SyncRuntime::logInfo(std::string_view message) {
        this->logSink().log(LogLevel::Info, message);
    }

    void SyncRuntime::logWarn(std::string_view message) {
        this->logSink().log(LogLevel::Warn, message);
    }

    void SyncRuntime::logError(std::string_view message) {
        this->logSink().log(LogLevel::Error, message);
    }

    SyncMetrics SyncRuntime::metrics() const {
        SyncMetrics out;
        out.applyRows = this->mImpl->mApplyRows.load();
        out.applySkipped = this->mImpl->mApplySkipped.load();
        out.staleRejected = this->mImpl->mStaleRejected.load();
        out.policyRejected = this->mImpl->mPolicyRejected.load();
        out.journalTrimmed = this->mImpl->mJournalTrimmed.load();
        out.cellGcRows = this->mImpl->mCellGcRows.load();
        out.snapshotRowsSent = this->mImpl->mSnapshotRowsSent.load();
        out.snapshotRowsReceived = this->mImpl->mSnapshotRowsReceived.load();
        out.verifyFailures = this->mImpl->mVerifyFailures.load();
        out.rateLimited = this->mImpl->mRateLimited.load();
        out.digestMismatches = this->mImpl->mDigestMismatches.load();
        out.fenceAcquired = this->mImpl->mFenceAcquired.load();
        out.fenceRejected = this->mImpl->mFenceRejected.load();
        out.fenceTimeouts = this->mImpl->mFenceTimeouts.load();
        out.lastApplyLagMs = this->mImpl->mLastApplyLagMs.load();
        out.lwwOverwrites = this->mImpl->mLwwOverwrites.load();
        out.snapshotBytesSent = this->mImpl->mSnapshotBytesSent.load();
        out.snapshotBytesReceived = this->mImpl->mSnapshotBytesReceived.load();
        out.repairThrottled = this->mImpl->mRepairThrottled.load();

        std::vector<observer<DatasetState>> states;
        {
            std::lock_guard lock(this->mImpl->mMutex);
            states.reserve(this->mImpl->mDatasets.size());
            for (auto const& [name, dataset] : this->mImpl->mDatasets)
                if (dataset)
                    states.push_back(dataset.get());
        }
        auto& registry = this->mImpl->mSources;
        for (auto dataset : states) {
            DatasetMetrics item;
            item.name = dataset->name;
            auto src = registry.source(dataset->kind.empty() ? std::string_view("sqlite") : std::string_view(dataset->kind));
            if (src) {
                auto applied = src->listApplied(*dataset);
                if (applied.has_value()) {
                    item.appliedVector = *applied;
                    for (auto const& [origin, seq] : applied.value()) {
                        (void)origin;
                        item.applied = std::max(item.applied, seq);
                    }
                }
                auto extents = src->journalExtents(*dataset);
                if (extents.has_value()) {
                    for (auto const& extent : extents.value()) {
                        if (extent.floorSeq > 0) {
                            item.floors += 1;
                            item.floorVector.emplace_back(extent.origin, extent.floorSeq);
                        }
                        if (extent.maxSeq >= extent.minSeq && extent.maxSeq > 0)
                            item.journalEntries += extent.maxSeq - extent.minSeq + 1;
                    }
                }
                auto cells = src->cellCount(*dataset);
                if (cells.has_value())
                    item.cellRows = cells.value();
            }
            out.datasets.push_back(std::move(item));
        }
        return out;
    }

    std::string SyncRuntime::diagnostics() const {
        std::string format;
        {
            std::lock_guard lock(this->mImpl->mMutex);
            format = this->mImpl->mConfig.diagnostics.format;
        }
        auto snapshot = this->metrics();
        if (format == "Json")
            return renderDiagnosticsJson(snapshot);
        return renderDiagnosticsText(snapshot);
    }

    std::string SyncRuntime::diagnosticsJson() const {
        return renderDiagnosticsJson(this->metrics());
    }

    ll::Expected<RowExplanation> SyncRuntime::explainRow(
        std::string_view datasetName, std::string_view table, std::string_view key
    ) const {
        observer<DatasetState> state{};
        {
            std::lock_guard lock(this->mImpl->mMutex);
            auto it = this->mImpl->mDatasets.find(std::string(datasetName));
            if (it != this->mImpl->mDatasets.end())
                state = it->second.get();
        }
        if (!state)
            return ll::makeStringError("sync dataset is not mounted: " + std::string(datasetName));
        auto src = this->mImpl->mSources.source(
            state->kind.empty() ? std::string_view("sqlite") : std::string_view(state->kind)
        );
        if (!src)
            return ll::makeStringError("sync source is not registered for dataset: " + std::string(datasetName));
        auto explained = src->explainRow(*state, table, key);
        if (!explained.has_value())
            return ll::forwardError(explained.error());
        explained->dataset = std::string(datasetName);
        explained->table = std::string(table);
        explained->key = std::string(key);
        return explained;
    }

    void SyncRuntime::setTablePolicy(
        std::string_view dataset, std::string_view table, SyncTablePolicy policy
    ) {
        std::string key;
        key.reserve(dataset.size() + table.size() + 1);
        key.append(dataset);
        key.push_back('\x1f');
        key.append(table);
        std::lock_guard lock(this->mImpl->mPolicyMutex);
        if (policy == SyncTablePolicy::Lww)
            this->mImpl->mTablePolicies.erase(key);
        else
            this->mImpl->mTablePolicies[key] = policy;
    }

    SyncTablePolicy SyncRuntime::tablePolicy(std::string_view dataset, std::string_view table) const {
        std::string key;
        key.reserve(dataset.size() + table.size() + 1);
        key.append(dataset);
        key.push_back('\x1f');
        key.append(table);
        std::lock_guard lock(this->mImpl->mPolicyMutex);
        auto it = this->mImpl->mTablePolicies.find(key);
        return it == this->mImpl->mTablePolicies.end() ? SyncTablePolicy::Lww : it->second;
    }

    NodeId SyncRuntime::tableOwner(std::string_view) const {
        std::lock_guard lock(this->mImpl->mMutex);
        NodeId owner = 0;
        for (auto const& node : this->mImpl->mConfig.nodes) {
            if (node.id == 0)
                continue;
            if (owner == 0 || node.id < owner)
                owner = node.id;
        }
        return owner == 0 ? this->mImpl->mConfig.nodeId : owner;
    }

    NodeId SyncRuntime::rowOwner(
        std::string_view dataset, std::string_view table, std::string_view key
    ) const {
        std::lock_guard lock(this->mImpl->mMutex);
        if (this->mImpl->mConfig.nodes.empty())
            return this->mImpl->mConfig.nodeId;
        NodeId best = 0;
        std::uint64_t bestScore = 0;
        for (auto const& node : this->mImpl->mConfig.nodes) {
            if (node.id == 0)
                continue;
            auto score = ownershipScore(dataset, table, key, node.id);
            if (best == 0 || score > bestScore || (score == bestScore && node.id < best)) {
                best = node.id;
                bestScore = score;
            }
        }
        return best == 0 ? this->mImpl->mConfig.nodeId : best;
    }

    void SyncRuntime::recordApplyRows(std::uint64_t count) {
        this->mImpl->mApplyRows.fetch_add(count);
    }

    void SyncRuntime::recordApplySkipped(std::uint64_t count) {
        this->mImpl->mApplySkipped.fetch_add(count);
    }

    void SyncRuntime::recordStaleRejected(std::uint64_t count) {
        this->mImpl->mStaleRejected.fetch_add(count);
    }

    void SyncRuntime::recordPolicyRejected(std::uint64_t count) {
        this->mImpl->mPolicyRejected.fetch_add(count);
    }

    void SyncRuntime::recordJournalTrimmed(std::uint64_t count) {
        this->mImpl->mJournalTrimmed.fetch_add(count);
    }

    void SyncRuntime::recordCellGcRows(std::uint64_t count) {
        this->mImpl->mCellGcRows.fetch_add(count);
    }

    void SyncRuntime::recordSnapshotRowsSent(std::uint64_t count) {
        this->mImpl->mSnapshotRowsSent.fetch_add(count);
    }

    void SyncRuntime::recordSnapshotRowsReceived(std::uint64_t count) {
        this->mImpl->mSnapshotRowsReceived.fetch_add(count);
    }

    void SyncRuntime::recordVerifyFailure(std::uint64_t count) {
        this->mImpl->mVerifyFailures.fetch_add(count);
    }

    void SyncRuntime::recordRateLimited(std::uint64_t count) {
        this->mImpl->mRateLimited.fetch_add(count);
    }

    void SyncRuntime::recordDigestMismatch(std::uint64_t count) {
        this->mImpl->mDigestMismatches.fetch_add(count);
    }

    void SyncRuntime::recordFenceAcquired(std::uint64_t count) {
        this->mImpl->mFenceAcquired.fetch_add(count);
    }

    void SyncRuntime::recordFenceRejected(std::uint64_t count) {
        this->mImpl->mFenceRejected.fetch_add(count);
    }

    void SyncRuntime::recordFenceTimeout(std::uint64_t count) {
        this->mImpl->mFenceTimeouts.fetch_add(count);
    }

    void SyncRuntime::recordApplyLagMs(std::int64_t lagMs) {
        this->mImpl->mLastApplyLagMs.store(lagMs < 0 ? 0 : lagMs);
    }

    void SyncRuntime::recordLwwOverwrites(std::uint64_t count) {
        this->mImpl->mLwwOverwrites.fetch_add(count);
    }

    void SyncRuntime::recordSnapshotBytesSent(std::uint64_t bytes) {
        this->mImpl->mSnapshotBytesSent.fetch_add(bytes);
    }

    void SyncRuntime::recordSnapshotBytesReceived(std::uint64_t bytes) {
        this->mImpl->mSnapshotBytesReceived.fetch_add(bytes);
    }

    void SyncRuntime::recordRepairThrottled(std::uint64_t count) {
        this->mImpl->mRepairThrottled.fetch_add(count);
    }
}
