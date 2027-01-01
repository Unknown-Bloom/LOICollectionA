#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <ll/api/Expected.h>

#include "LOICollectionA/data/sqlite/block/BlockStore.h"
#include "LOICollectionA/data/sqlite/block/TypedTable.h"
#include "LOICollectionA/data/sqlite/connection/ConnectionPool.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/SyncSource.h"

#include "Sandbox.h"
#include "SandboxClock.h"
#include "SandboxExecutor.h"
#include "SandboxLog.h"
#include "SandboxNetwork.h"
#include "SandboxRandom.h"
#include "SandboxScheduler.h"
#include "SandboxSupport.h"

namespace loic::test {
    namespace {
        constexpr std::size_t kSandboxColumns = 128;

        std::size_t sandboxColumnSlot(std::string_view field) noexcept {
            std::uint64_t hash = 1469598103934665603ull;
            for (unsigned char ch : field) {
                hash ^= ch;
                hash *= 1099511628211ull;
            }
            return static_cast<std::size_t>(hash % kSandboxColumns);
        }

        std::string sandboxColumnName(std::string_view field) {
            return "f" + std::to_string(sandboxColumnSlot(field));
        }

        LOICollection::data::detail::TypedTableCore::Spec sandboxTableSpec(std::string const& name) {
            LOICollection::data::detail::TypedTableCore::Spec spec;
            spec.name = name;
            spec.version = 1;
            spec.typeName = name;
            spec.mode = LOICollection::data::TypedRowMode::Named;
            spec.columns.reserve(kSandboxColumns);
            for (std::size_t index = 0; index < kSandboxColumns; ++index) {
                spec.columns.push_back(LOICollection::data::detail::TypedTableCore::Column{
                    "f" + std::to_string(index), LOICollection::data::CellAffinity::Text, false
                });
            }
            return spec;
        }

        std::uint64_t fnvUpdate(std::uint64_t hash, std::string_view text) {
            for (unsigned char ch : text) {
                hash ^= ch;
                hash *= 1099511628211ull;
            }
            return hash;
        }

        std::uint16_t allocateBasePort(std::size_t nodeCount) {
            static std::atomic<std::uint32_t> nextPort{ 25000 };
            auto span = static_cast<std::uint32_t>(nodeCount) + 2;
            auto base = nextPort.fetch_add(span, std::memory_order_relaxed);
            if (base + span >= 65535) {
                nextPort.store(25000, std::memory_order_relaxed);
                base = 25000;
            }
            return static_cast<std::uint16_t>(base);
        }

        std::string datasetFileName(std::string const& dataset) {
            auto separator = dataset.find(':');
            auto base = separator == std::string::npos ? dataset : dataset.substr(separator + 1);
            std::string out;
            for (unsigned char ch : base) {
                if (std::isalnum(ch) || ch == '_' || ch == '-')
                    out.push_back(static_cast<char>(ch));
                else
                    out.push_back('_');
            }
            if (out.empty())
                out = "dataset";
            return out + ".db";
        }

        std::string readTextFile(std::filesystem::path const& path) {
            std::ifstream input(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
        }

        void writeTextFile(std::filesystem::path const& path, std::string const& content) {
            std::ofstream output(path, std::ios::binary | std::ios::trunc);
            output.write(content.data(), static_cast<std::streamsize>(content.size()));
        }
    }

    struct Sandbox::Impl {
        struct DatasetSlot {
            std::string name;
            std::shared_ptr<ConnectionPool> pool;
            std::unique_ptr<BlockStore> store;
            std::unordered_map<std::string, LOICollection::data::detail::TypedTableCore> tables;
        };

        struct NodeSlot {
            NodeId id = 0;
            std::uint16_t port = 0;
            std::string identityFile;
            std::filesystem::path dir;
            std::shared_ptr<SandboxNodeContext> context;
            std::unordered_map<std::string, std::unique_ptr<DatasetSlot>> datasets;
            std::unique_ptr<LOICollection::data::sync::SyncRuntime> runtime;
        };

        SandboxOptions options;
        std::unique_ptr<TempDir> temp;
        SandboxScheduler scheduler;
        SandboxLog logs;
        std::shared_ptr<SandboxClock> clock;
        std::shared_ptr<SandboxRandom> random;
        SandboxNetwork network;
        std::vector<NodeSlot> nodes;

        explicit Impl(SandboxOptions const& opts)
            : options(opts),
              temp(std::make_unique<TempDir>()),
              scheduler(opts.strict),
              clock(std::make_shared<SandboxClock>(scheduler)),
              random(std::make_shared<SandboxRandom>(scheduler, opts.seed)),
              network(scheduler, *random) {
            if (this->options.nodeCount == 0)
                throw std::runtime_error("sandbox requires at least one node");
            if (this->options.datasets.empty())
                this->options.datasets.push_back(std::string(kSandboxDataset));
            auto basePort = allocateBasePort(this->options.nodeCount);
            this->nodes.reserve(this->options.nodeCount);
            for (std::size_t index = 1; index <= this->options.nodeCount; ++index) {
                auto id = static_cast<NodeId>(index);
                NodeSlot slot;
                slot.id = id;
                slot.dir = this->temp->path() / ("node" + std::to_string(index));
                std::error_code ec;
                std::filesystem::create_directories(slot.dir / "sync", ec);
                auto config = makeSandboxNodeConfig(id, this->options.nodeCount, basePort);
                config.datasets = this->options.datasets;
                config.identityFile = (slot.dir / "sync" / "node_identity.key").string();
                config.trustStoreFile = (slot.dir / "sync" / "trusted_nodes.json").string();
                if (this->options.configureNodes)
                    this->options.configureNodes(config);
                slot.port = config.port;
                slot.identityFile = config.identityFile;

                this->scheduler.runInline(id, [&]() -> void {
                    auto loaded = LOICollection::data::sync::SyncCrypto::loadOrCreateIdentity(
                        config.identityFile, *this->random
                    );
                    if (!loaded.has_value())
                        throw std::runtime_error(loaded.error().message());
                });

                slot.context = std::make_shared<SandboxNodeContext>();
                slot.context->scheduler = &this->scheduler;
                slot.context->random = this->random.get();
                slot.context->network = &this->network;
                slot.context->nodeId = id;

                LOICollection::data::sync::SyncNodeDeps deps;
                deps.clock = this->clock;
                deps.random = this->random;
                deps.executorFactory = std::make_shared<SandboxExecutorFactory>(slot.context);
                deps.transportFactory = std::make_shared<SandboxTransportFactory>(slot.context);
                deps.logSink = std::make_shared<SandboxLogSink>(this->logs, id);
                slot.runtime = std::make_unique<LOICollection::data::sync::SyncRuntime>(deps);

                this->scheduler.runInline(id, [&]() -> void {
                    auto configured = slot.runtime->configure(config, slot.dir);
                    if (!configured.has_value())
                        throw std::runtime_error(configured.error().message());
                    std::unordered_set<std::string> usedFiles;
                    for (std::size_t datasetIndex = 0; datasetIndex < this->options.datasets.size(); ++datasetIndex) {
                        auto const& datasetName = this->options.datasets[datasetIndex];
                        auto fileName = datasetFileName(datasetName);
                        if (usedFiles.contains(fileName)) {
                            fileName = "dataset_" + std::to_string(datasetIndex) + "_" + fileName;
                        }
                        usedFiles.insert(fileName);
                        auto dataset = std::make_unique<DatasetSlot>();
                        dataset->name = datasetName;
                        auto createdPool = ConnectionPool::create(
                            (slot.dir / fileName).string(), 2
                        );
                        if (!createdPool.has_value())
                            throw std::runtime_error(createdPool.error().message());
                        dataset->pool = *createdPool;
                        auto createdStore = BlockStore::create(dataset->pool);
                        if (!createdStore.has_value())
                            throw std::runtime_error(createdStore.error().message());
                        dataset->store = std::move(*createdStore);
                        slot.runtime->mountDataset(datasetName, *dataset->store);
                        slot.datasets.emplace(datasetName, std::move(dataset));
                    }
                });
                this->nodes.push_back(std::move(slot));
            }
            this->network.setIdentitySwapHandler([this](NodeId first, NodeId second) -> void {
                auto& firstSlot = this->slot(first);
                auto& secondSlot = this->slot(second);
                auto firstContent = readTextFile(firstSlot.identityFile);
                auto secondContent = readTextFile(secondSlot.identityFile);
                writeTextFile(firstSlot.identityFile, secondContent);
                writeTextFile(secondSlot.identityFile, firstContent);
            });
        }

        ~Impl() {
            for (auto& slot : this->nodes) {
                if (!slot.runtime)
                    continue;
                try {
                    this->scheduler.runInline(slot.id, [&]() -> void {
                        slot.runtime->shutdown();
                    });
                } catch (...) {
                }
            }
            this->nodes.clear();
        }

        NodeSlot& slot(NodeId id) {
            if (id == 0 || id > this->nodes.size())
                throw std::out_of_range("sandbox node id out of range");
            return this->nodes[static_cast<std::size_t>(id - 1)];
        }

        DatasetSlot& datasetSlot(NodeSlot& node, std::string_view dataset) {
            auto found = node.datasets.find(std::string(dataset));
            if (found == node.datasets.end())
                throw std::out_of_range("sandbox dataset is not configured: " + std::string(dataset));
            return *found->second;
        }

        void ensureTable(std::string_view dataset, std::string_view table) {
            auto datasetName = std::string(dataset);
            auto tableName = std::string(table);
            if (this->nodes.empty())
                return;
            if (this->datasetSlot(this->nodes.front(), datasetName).tables.contains(tableName))
                return;
            this->scheduler.runInline(0, [&]() -> void {
                for (auto& slot : this->nodes) {
                    auto& current = this->datasetSlot(slot, datasetName);
                    if (current.tables.contains(tableName))
                        continue;
                    auto opened = LOICollection::data::detail::TypedTableCore::open(
                        *current.store, sandboxTableSpec(tableName)
                    );
                    if (!opened.has_value())
                        throw std::runtime_error(opened.error().message());
                    current.tables.emplace(tableName, std::move(*opened));
                }
            });
        }

        std::string rowState(NodeSlot& slot, std::string_view dataset) {
            auto& current = this->datasetSlot(slot, dataset);
            std::vector<std::string> tableNames;
            tableNames.reserve(current.tables.size());
            for (auto const& [name, core] : current.tables) {
                (void)core;
                tableNames.push_back(name);
            }
            std::sort(tableNames.begin(), tableNames.end());
            std::string out;
            for (auto const& tableName : tableNames) {
                auto& core = current.tables.at(tableName);
                auto rows = core.listRows();
                if (!rows.has_value())
                    return {};
                auto keys = std::move(*rows);
                std::sort(keys.begin(), keys.end());
                out += "T:" + tableName + ";";
                for (auto const& key : keys) {
                    auto cells = core.getRowMap(key);
                    if (!cells.has_value())
                        return {};
                    std::vector<std::pair<std::string, std::string>> sorted(
                        cells->begin(), cells->end()
                    );
                    std::sort(sorted.begin(), sorted.end());
                    out += "R:" + key + "{";
                    for (auto const& [column, value] : sorted)
                        out += column + "=" + value + ",";
                    out += "}";
                }
            }
            return out;
        }
    };

    Sandbox::Sandbox(SandboxOptions const& options) : mImpl(std::make_unique<Impl>(options)) {}

    Sandbox::~Sandbox() {
        if (!this->mImpl)
            return;
        this->mImpl.reset();
    }

    void Sandbox::start() {
        for (auto& slot : this->mImpl->nodes)
            this->startNode(slot.id);
    }

    void Sandbox::startNode(NodeId id) {
        auto& slot = this->mImpl->slot(id);
        this->mImpl->scheduler.runInline(id, [&]() -> void {
            if (slot.runtime->running())
                return;
            auto started = slot.runtime->start();
            if (!started.has_value())
                throw std::runtime_error(started.error().message());
            this->mImpl->scheduler.recordEvent(id, "node.start", "");
        });
    }

    LOICollection::data::sync::SyncRuntime& Sandbox::runtime(NodeId id) {
        return *this->mImpl->slot(id).runtime;
    }

    SandboxNetwork& Sandbox::network() {
        return this->mImpl->network;
    }

    SandboxScheduler& Sandbox::scheduler() {
        return this->mImpl->scheduler;
    }

    SandboxLog& Sandbox::logs() {
        return this->mImpl->logs;
    }

    void Sandbox::stopNode(NodeId id) {
        auto& slot = this->mImpl->slot(id);
        this->mImpl->scheduler.runInline(id, [&]() -> void {
            slot.runtime->stop();
            this->mImpl->scheduler.recordEvent(id, "node.stop", "");
        });
    }

    void Sandbox::restartNode(NodeId id) {
        auto& slot = this->mImpl->slot(id);
        this->mImpl->scheduler.runInline(id, [&]() -> void {
            auto started = slot.runtime->start();
            if (!started.has_value())
                throw std::runtime_error(started.error().message());
            this->mImpl->scheduler.recordEvent(id, "node.restart", "");
        });
    }

    void Sandbox::runFor(std::int64_t ms) {
        this->mImpl->scheduler.runFor(ms);
    }

    bool Sandbox::converged() {
        if (this->mImpl->nodes.empty())
            return true;
        for (auto const& datasetName : this->mImpl->options.datasets) {
            bool haveBaseline = false;
            std::string baselineState;
            std::vector<std::pair<LOICollection::data::sync::OriginId, LOICollection::data::sync::Seq>>
                baselineVector;
            for (auto& slot : this->mImpl->nodes) {
                auto metrics = slot.runtime->metrics();
                std::vector<std::pair<LOICollection::data::sync::OriginId, LOICollection::data::sync::Seq>>
                    applied;
                for (auto const& dataset : metrics.datasets) {
                    if (dataset.name != datasetName)
                        continue;
                    applied = dataset.appliedVector;
                    break;
                }
                std::sort(applied.begin(), applied.end());
                auto state = this->mImpl->rowState(slot, datasetName);
                if (!haveBaseline) {
                    haveBaseline = true;
                    baselineVector = std::move(applied);
                    baselineState = std::move(state);
                    continue;
                }
                if (applied != baselineVector || state != baselineState)
                    return false;
            }
        }
        return true;
    }

    bool Sandbox::waitConverged(std::int64_t maxMs) {
        if (this->converged())
            return true;
        std::int64_t elapsed = 0;
        while (elapsed < maxMs) {
            auto step = std::min<std::int64_t>(25, maxMs - elapsed);
            this->runFor(step);
            elapsed += step;
            if (this->converged())
                return true;
        }
        return false;
    }

    void Sandbox::upsert(
        NodeId id, std::string_view table, std::string_view key,
        std::string_view field, std::string_view value
    ) {
        this->upsertIn(id, kSandboxDataset, table, key, field, value);
    }

    void Sandbox::upsertIn(
        NodeId id, std::string_view dataset, std::string_view table,
        std::string_view key, std::string_view field, std::string_view value
    ) {
        auto datasetName = std::string(dataset);
        this->mImpl->ensureTable(datasetName, table);
        auto& slot = this->mImpl->slot(id);
        this->mImpl->scheduler.runInline(id, [&]() -> void {
            auto& current = this->mImpl->datasetSlot(slot, datasetName);
            auto& core = current.tables.at(std::string(table));
            LOICollection::data::RowAccessor cells;
            cells[sandboxColumnName(field)] = std::string(value);
            auto result = core.setRowMap(key, cells);
            if (!result.has_value())
                throw std::runtime_error(result.error().message());
            this->mImpl->scheduler.recordEvent(
                id, "sandbox.upsert",
                datasetName + "/" + std::string(table) + "/" + std::string(key) + "/" + std::string(field)
            );
        });
    }

    std::optional<std::string> Sandbox::read(
        NodeId id, std::string_view table, std::string_view key, std::string_view field
    ) {
        return this->readIn(id, kSandboxDataset, table, key, field);
    }

    std::optional<std::string> Sandbox::readIn(
        NodeId id, std::string_view dataset, std::string_view table,
        std::string_view key, std::string_view field
    ) {
        auto datasetName = std::string(dataset);
        this->mImpl->ensureTable(datasetName, table);
        auto& slot = this->mImpl->slot(id);
        std::optional<std::string> out;
        this->mImpl->scheduler.runInline(id, [&]() -> void {
            auto& current = this->mImpl->datasetSlot(slot, datasetName);
            auto& core = current.tables.at(std::string(table));
            auto cells = core.getRowMap(key);
            if (!cells.has_value())
                throw std::runtime_error(cells.error().message());
            auto found = cells->find(sandboxColumnName(field));
            if (found != cells->end())
                out = found->second;
        });
        return out;
    }

    bool Sandbox::trimJournal(
        NodeId id, std::string_view dataset,
        LOICollection::data::sync::OriginId origin,
        LOICollection::data::sync::Seq upTo
    ) {
        auto& slot = this->mImpl->slot(id);
        bool trimmed = false;
        std::string error;
        this->mImpl->scheduler.runInline(id, [&]() -> void {
            auto& runtime = *slot.runtime;
            auto* state = runtime.dataset(dataset);
            if (!state) {
                error = "sandbox dataset is not mounted: " + std::string(dataset);
                return;
            }
            auto source = runtime.sources().source("sqlite");
            if (!source) {
                error = "sqlite sync source is not registered";
                return;
            }
            auto result = source->trimJournal(*state, origin, upTo);
            if (!result.has_value()) {
                error = result.error().message();
                return;
            }
            trimmed = result->has_value();
        });
        if (!error.empty())
            throw std::runtime_error(error);
        return trimmed;
    }

    std::filesystem::path Sandbox::nodeDir(NodeId id) const {
        return this->mImpl->slot(id).dir;
    }

    std::uint16_t Sandbox::port(NodeId id) const {
        return this->mImpl->slot(id).port;
    }

    std::size_t Sandbox::messageCount() const noexcept {
        std::size_t count = 0;
        for (auto const& event : this->mImpl->scheduler.events())
            if (event.type == "net.send")
                ++count;
        return count;
    }

    std::size_t Sandbox::nodeCount() const noexcept {
        return this->mImpl ? this->mImpl->nodes.size() : 0;
    }

    std::string Sandbox::eventLogHash() const {
        std::uint64_t hash = 1469598103934665603ull;
        for (auto const& event : this->mImpl->scheduler.events()) {
            hash = fnvUpdate(hash, std::to_string(event.timeMs));
            hash = fnvUpdate(hash, ":");
            hash = fnvUpdate(hash, std::to_string(event.nodeId));
            hash = fnvUpdate(hash, ":");
            hash = fnvUpdate(hash, event.type);
            hash = fnvUpdate(hash, ":");
            hash = fnvUpdate(hash, event.key);
            hash = fnvUpdate(hash, "\n");
        }
        static constexpr char digits[] = "0123456789abcdef";
        std::string out(16, '0');
        for (int index = 15; index >= 0; --index) {
            out[static_cast<std::size_t>(index)] = digits[hash & 0xf];
            hash >>= 4;
        }
        return out;
    }
}
