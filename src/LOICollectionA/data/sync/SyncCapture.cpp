#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "LOICollectionA/data/sqlite/block/BlockStore.h"
#include "LOICollectionA/data/sqlite/connection/PreparedStatements.h"

#include "LOICollectionA/data/sync/IdentityStore.h"
#include "LOICollectionA/data/sync/SyncCapture.h"
#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncJournal.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"

namespace LOICollection::data::sync {
    namespace detail {
        thread_local int gApplyDepth = 0;

        struct TransparentHash {
            using is_transparent = void;

            std::size_t operator()(std::string_view value) const noexcept {
                return std::hash<std::string_view>{}(value);
            }

            std::size_t operator()(std::string const& value) const noexcept {
                return std::hash<std::string_view>{}(value);
            }
        };

        struct CaptureContext {
            BlockStore* store = nullptr;
            DatasetState* dataset = nullptr;
            std::string datasetName;
            std::vector<RowChange> rows;
            std::unordered_map<std::string, std::size_t, TransparentHash, std::equal_to<>> rowIndex;
            std::unordered_map<std::string, std::optional<TableSchema>, TransparentHash, std::equal_to<>>
                schemas;
        };

        thread_local CaptureContext* gContext = nullptr;

        std::string rowIndexKey(std::string_view table, std::string_view key) {
            std::string out;
            out.reserve(table.size() + key.size() + 1);
            out.append(table);
            out.push_back('\x1f');
            out.append(key);
            return out;
        }

        void mergeRow(CaptureContext& context, RowChange&& incoming) {
            auto indexKey = rowIndexKey(incoming.table, incoming.key);
            auto indexed = context.rowIndex.find(indexKey);
            if (indexed == context.rowIndex.end()) {
                context.rowIndex.emplace(std::move(indexKey), context.rows.size());
                context.rows.push_back(std::move(incoming));
                return;
            }

            auto& row = context.rows[indexed->second];
            if (incoming.kind == ChangeKind::Delete) {
                row.kind = ChangeKind::Delete;
                row.cells.clear();
                return;
            }

            if (row.kind == ChangeKind::Delete)
                row.kind = incoming.kind;
            if (incoming.kind == ChangeKind::Clear) {
                row.kind = ChangeKind::Clear;
                row.cells.clear();
                return;
            }

            for (auto const& cell : incoming.cells) {
                bool replaced = false;
                for (auto& current : row.cells) {
                    if (current.key == cell.key) {
                        current = cell;
                        replaced = true;
                        break;
                    }
                }
                if (!replaced)
                    row.cells.push_back(cell);
            }
        }

        std::optional<std::string> cellText(BlockProp const& cell) {
            if (cell.type == PayloadType::Text || cell.type == PayloadType::Blob)
                return cell.textValue;
            return std::nullopt;
        }

        std::string canonicalKey(
            SyncRuntime& runtime, DatasetState& dataset, TableSchema const& schema,
            std::string_view rowKey, std::vector<BlockProp> const& cells
        ) {
            auto rowSlot = schema.rowXuidSlot();
            if (!rowSlot.has_value())
                return std::string(rowKey);

            std::optional<std::string> xuid;
            for (auto const& cell : cells) {
                if (cell.key == static_cast<PropKey>(*rowSlot)) {
                    auto text = cellText(cell);
                    if (text.has_value() && !text->empty())
                        xuid = text;
                }
            }
            if (!xuid.has_value())
                xuid = IdentityStore::getInstance().xuidOf(rowKey);

            if (xuid.has_value() && !xuid->empty()) {
                auto key = IdentityStore::canonicalKey(*xuid);
                if (runtime.enabled())
                    return key;
            }
            return IdentityStore::localKey(runtime.config().nodeId, rowKey);
        }

        class OuterScope final : public CaptureScope {
        public:
            OuterScope(BlockStore& store, DatasetState& dataset)
                : mContext(std::make_unique<CaptureContext>()) {
                this->mContext->store = &store;
                this->mContext->dataset = &dataset;
                this->mContext->datasetName = dataset.name;
                gContext = this->mContext.get();
            }

            ~OuterScope() override {
                if (gContext == this->mContext.get())
                    gContext = nullptr;
            }

            ll::Expected<void> prepare(SQLiteConnection& conn) override {
                if (this->mPrepared)
                    return {};
                if (this->mContext->rows.empty())
                    return {};

                auto& runtime = SyncRuntime::getInstance();
                auto& dataset = *this->mContext->dataset;
                ChangeSet changeSet;
                changeSet.origin = runtime.config().nodeId;
                changeSet.seq = runtime.peekNextSeq(dataset.name);
                changeSet.hlc = runtime.nextHlc(dataset.name);
                changeSet.rows = std::move(this->mContext->rows);

                auto identity = runtime.ensureNodeIdentity();
                if (!identity.has_value())
                    return ll::forwardError(identity.error());
                signChangeSet(dataset.name, changeSet, *identity);

                auto encoded = encodeChangeSet(changeSet);
                if (!encoded.has_value())
                    return ll::forwardError(encoded.error());

                auto written = journal::writeChangeSet(conn, changeSet, *encoded);
                if (!written.has_value())
                    return ll::forwardError(written.error());

                auto saved = journal::saveHlc(conn, changeSet.hlc);
                if (!saved.has_value())
                    return ll::forwardError(saved.error());

                auto applied = journal::writeApplied(conn, changeSet.origin, changeSet.seq);
                if (!applied.has_value())
                    return ll::forwardError(applied.error());

                this->mChangeSet = std::move(changeSet);
                this->mPrepared = true;
                return {};
            }

            void commit() override {
                if (!this->mPrepared)
                    return;
                this->mPrepared = false;
                SyncRuntime::getInstance().onLocalCommitted(this->mContext->datasetName, this->mChangeSet);
            }

            void abort() noexcept override {
                this->mPrepared = false;
            }

        private:
            std::unique_ptr<CaptureContext> mContext;
            ChangeSet mChangeSet;
            bool mPrepared = false;
        };

        class NestedScope final : public CaptureScope {
        public:
            explicit NestedScope(CaptureContext& context)
                : mContext(&context), mSnapshot(context.rows), mIndex(context.rowIndex) {}

            ~NestedScope() override {
                if (!this->mFinished)
                    this->abort();
            }

            ll::Expected<void> prepare(SQLiteConnection&) override { return {}; }

            void commit() override {
                this->mFinished = true;
            }

            void abort() noexcept override {
                if (this->mFinished)
                    return;
                this->mFinished = true;
                if (this->mContext) {
                    this->mContext->rows = this->mSnapshot;
                    this->mContext->rowIndex = this->mIndex;
                }
            }

        private:
            CaptureContext* mContext = nullptr;
            std::vector<RowChange> mSnapshot;
            std::unordered_map<std::string, std::size_t, TransparentHash, std::equal_to<>> mIndex;
            bool mFinished = false;
        };
    }

    using namespace detail;

    ApplyGuard::ApplyGuard() noexcept {
        ++gApplyDepth;
    }

    ApplyGuard::~ApplyGuard() {
        --gApplyDepth;
    }

    bool applying() noexcept {
        return gApplyDepth > 0;
    }

    std::unique_ptr<CaptureScope> beginWriteScope(BlockStore& store, bool nested) {
        if (!store.syncEnabled() || applying())
            return nullptr;

        if (nested) {
            if (gContext == nullptr || gContext->store != &store)
                return nullptr;
            return std::make_unique<NestedScope>(*gContext);
        }

        auto* dataset = SyncRuntime::getInstance().dataset(store.dataset());
        if (dataset == nullptr)
            return nullptr;

        return std::make_unique<OuterScope>(store, *dataset);
    }

    void recordRow(
        BlockStore& store, std::string_view table, std::string_view rowKey,
        ChangeKind kind, std::span<const BlockProp> cells
    ) {
        if (!store.syncEnabled() || applying())
            return;
        if (gContext == nullptr || gContext->store != &store)
            return;

        auto& context = *gContext;
        if (SyncRuntime::getInstance().tablePolicy(context.datasetName, table)
            == SyncTablePolicy::LocalOnly)
            return;
        auto cached = context.schemas.find(table);
        if (cached == context.schemas.end()) {
            std::optional<TableSchema> schema;
            {
                auto& dataset = *context.dataset;
                std::lock_guard lock(dataset.mutex);
                if (auto it = dataset.tables.find(std::string(table)); it != dataset.tables.end())
                    schema = it->second.schema;
            }
            cached = context.schemas.emplace(std::string(table), std::move(schema)).first;
        }

        RowChange row;
        row.table = std::string(table);
        row.key = std::string(rowKey);
        row.kind = kind;

        if (kind != ChangeKind::Delete)
            row.cells.assign(cells.begin(), cells.end());

        if (cached->second.has_value())
            row.key = canonicalKey(
                SyncRuntime::getInstance(), *context.dataset, *cached->second, rowKey, row.cells
            );

        mergeRow(context, std::move(row));
    }
}
