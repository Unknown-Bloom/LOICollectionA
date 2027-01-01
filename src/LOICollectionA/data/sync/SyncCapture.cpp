#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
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

        struct CaptureContext {
            BlockStore* store = nullptr;
            DatasetState* dataset = nullptr;
            std::string datasetName;
            std::vector<RowChange> rows;
        };

        thread_local CaptureContext* gContext = nullptr;

        void mergeRow(std::vector<RowChange>& target, RowChange&& incoming) {
            for (auto& row : target) {
                if (row.table != incoming.table || row.key != incoming.key)
                    continue;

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
                return;
            }

            target.push_back(std::move(incoming));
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
                changeSet.rows = this->mContext->rows;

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
                : mContext(&context), mSnapshot(context.rows) {}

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
                if (this->mContext)
                    this->mContext->rows = this->mSnapshot;
            }

        private:
            CaptureContext* mContext = nullptr;
            std::vector<RowChange> mSnapshot;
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

        TableSchema schema;
        bool hasSchema = false;
        {
            auto& dataset = *gContext->dataset;
            std::lock_guard lock(dataset.mutex);
            if (auto it = dataset.tables.find(std::string(table)); it != dataset.tables.end()) {
                schema = it->second.schema;
                hasSchema = true;
            }
        }

        RowChange row;
        row.table = std::string(table);
        row.key = std::string(rowKey);
        row.kind = kind;

        std::vector<BlockProp> copiedCells;
        if (kind != ChangeKind::Delete)
            copiedCells.assign(cells.begin(), cells.end());

        if (hasSchema)
            row.key = canonicalKey(SyncRuntime::getInstance(), *gContext->dataset, schema, rowKey, copiedCells);

        if (kind != ChangeKind::Delete)
            row.cells = std::move(copiedCells);

        mergeRow(gContext->rows, std::move(row));
    }
}
