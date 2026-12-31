#pragma once

#include <span>
#include <thread>
#include <string>
#include <unordered_set>
#include <memory>
#include <vector>
#include <utility>
#include <string_view>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Macro.h"
#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/sqlite/block/BlockStore.h"
#include "LOICollectionA/data/sqlite/block/Payload.h"
#include "LOICollectionA/data/sync/SyncCapture.h"

class StorageTransaction;

class WriteBatch {
public:
    LOICOLLECTION_A_API ~WriteBatch();

    WriteBatch(WriteBatch const&) = delete;
    WriteBatch& operator=(WriteBatch const&) = delete;
    WriteBatch(WriteBatch&&) = delete;
    WriteBatch& operator=(WriteBatch&&) = delete;

    LOICOLLECTION_A_NDAPI static ll::Expected<std::unique_ptr<WriteBatch>> begin(BlockStore& store);

    LOICOLLECTION_A_NDAPI ll::Expected<BlockId> append(
        BlockId parent, std::int32_t kind, std::string_view name, std::string_view payload = {}
    );

    LOICOLLECTION_A_NDAPI ll::Expected<std::vector<BlockId>> appendRecordRows(
        BlockId parent, std::size_t count
    );

    LOICOLLECTION_A_NDAPI ll::Expected<std::vector<BlockId>> appendMany(
        BlockId parent,
        std::int32_t kind,
        std::span<const std::pair<std::string_view, std::string_view>> namePayloads
    );

    LOICOLLECTION_A_NDAPI ll::Expected<BlockId> upsertRow(
        BlockId parent, std::string_view name, std::string_view payload = {}
    );

    LOICOLLECTION_A_NDAPI ll::Expected<void> setPayload(BlockId id, std::string_view payload);

    LOICOLLECTION_A_NDAPI ll::Expected<void> control(BlockId id, BlockLifecycle to);

    LOICOLLECTION_A_NDAPI ll::Expected<void> setProp(BlockId id, PropKey key, std::int64_t value);
    LOICOLLECTION_A_NDAPI ll::Expected<void> setProp(BlockId id, PropKey key, double value);
    LOICOLLECTION_A_NDAPI ll::Expected<void> setProp(BlockId id, PropKey key, std::string_view value);
    LOICOLLECTION_A_NDAPI ll::Expected<void> setProp(
        BlockId id, PropKey key, PayloadType type,
        std::int64_t ival, double rval, std::string_view tval
    );

    LOICOLLECTION_A_NDAPI ll::Expected<void> exec(std::string_view sql);

    LOICOLLECTION_A_NDAPI ll::Expected<void> execCells(
        std::string_view key, std::string_view sql, std::span<const BlockProp> params
    );

    // Writes only rows outside the block/name caches (e.g. typed side tables).
    // The shared BlockRecord cache is left untouched, so commit() keeps cached rows.
    LOICOLLECTION_A_NDAPI ll::Expected<void> execCellsUntracked(
        std::string_view key, std::string_view sql, std::span<const BlockProp> params
    );

    LOICOLLECTION_A_NDAPI ll::Expected<std::int32_t> intern(std::string_view name);

    LOICOLLECTION_A_NDAPI ll::Expected<void> link(BlockId src, BlockId dst, std::int32_t kind);

    LOICOLLECTION_A_NDAPI ll::Expected<bool> commit();
    LOICOLLECTION_A_NDAPI ll::Expected<bool> rollback();

    LOICOLLECTION_A_NDAPI SQLiteConnection& connection() const;

private:
    explicit WriteBatch(BlockStore& store, std::unique_ptr<StorageTransaction> txn);

    void assertOwner() const noexcept;

    static std::string nextSavepoint();

    observer<BlockStore> mStore = nullptr;
    std::unique_ptr<StorageTransaction> mTxn;

    static constexpr int kAcquireTimeoutMs = 5000;

    void markDirty(BlockId id);
    void markDirtyName(BlockId parent, std::string_view name);
    void runInvalidation();

    std::unordered_set<BlockId> mDirtyBlocks;
    std::vector<std::pair<BlockId, std::string>> mDirtyNames;
    bool mFullInvalidate = false;
    bool mFinished = false;

    std::thread::id mOwner = std::this_thread::get_id();

    std::unique_ptr<LOICollection::data::sync::CaptureScope> mSync = nullptr;
};
