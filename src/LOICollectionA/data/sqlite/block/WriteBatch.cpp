#include <cassert>
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <mutex>
#include <vector>
#include <shared_mutex>

#include <sqlite3.h>

#include <SQLiteCpp/SQLiteCpp.h>

#include "LOICollectionA/data/sqlite/connection/ConnectionPool.h"
#include "LOICollectionA/data/sqlite/connection/PreparedStatements.h"
#include "LOICollectionA/data/sqlite/connection/StorageTransaction.h"

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/data/sqlite/block/WriteBatch.h"

#include "LOICollectionA/data/sync/SyncCapture.h"

std::string WriteBatch::nextSavepoint() {
    static std::atomic<std::uint64_t> seq{0};
    return "wb_sp_" + std::to_string(seq.fetch_add(1, std::memory_order_relaxed) + 1);
}

ll::Expected<std::unique_ptr<WriteBatch>> WriteBatch::begin(BlockStore& store) {
    ConnectionPool* pool = store.mPool.get();
    if (!pool)
        return ll::makeStringError("write batch requires a connection pool");

    if (SQLiteConnection* active = pool->activeTransaction()) {
        auto txn = std::make_unique<StorageTransaction>(
            std::shared_ptr<SQLiteConnection>(active, [](SQLiteConnection*) -> void {}),
            pool,
            WriteBatch::nextSavepoint()
        );

        auto batch = std::unique_ptr<WriteBatch>(new WriteBatch(store, std::move(txn)));
        batch->mSync = LOICollection::data::sync::beginWriteScope(store, true);
        return batch;
    }

    if (!pool->tryAcquireWrite(kAcquireTimeoutMs))
        return ll::makeStringError("timed out waiting for the database write lock");

    auto conn = store.acquire();
    if (!conn.has_value()) {
        pool->releaseWrite();
        return ll::makeStringError(conn.error().message());
    }

    std::unique_ptr<WriteBatch> batch;

    try {
        batch = std::unique_ptr<WriteBatch>(new WriteBatch(store, nullptr));
    } catch (...) {
        pool->releaseWrite();
        store.release(std::move(*conn));
        return ll::makeStringError("write batch allocation failed");
    }

    auto held = *conn;
    try {
        batch->mTxn = std::make_unique<StorageTransaction>(
            std::move(*conn), pool, StorageTransaction::WriteOwnership::Owned
        );
    } catch (...) {
        pool->unbindTransaction(held.get());
        pool->releaseWrite();
        store.release(std::move(held));
        return ll::makeStringError("begin transaction failed");
    }

    batch->mSync = LOICollection::data::sync::beginWriteScope(store, false);
    return batch;
}

WriteBatch::WriteBatch(BlockStore& store, std::unique_ptr<StorageTransaction> txn) : mStore(&store), mTxn(std::move(txn)) {}

WriteBatch::~WriteBatch() {
    if (this->mSync)
        this->mSync->abort();
}

SQLiteConnection& WriteBatch::connection() const {
    return *this->mTxn->connection();
}

void WriteBatch::assertOwner() const noexcept {
#ifndef NDEBUG
    assert(this->mOwner == std::this_thread::get_id());
#endif
}

ll::Expected<BlockId> WriteBatch::append(
    BlockId parent, std::int32_t kind, std::string_view name, std::string_view payload) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    BlockId id = 0;
    auto res = mStore->implCreateBlock(*mTxn->connection(), parent, kind, name, payload, id);
    if (!res.has_value())
        return ll::makeStringError(res.error().message());

    this->markDirtyName(parent, name);
    return id;
}

ll::Expected<std::vector<BlockId>> WriteBatch::appendRecordRows(
    BlockId parent, std::size_t count) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    std::vector<BlockId> ids;
    if (count == 0)
        return ids;

    auto& conn = *mTxn->connection();
    ids.reserve(count);
    const std::int64_t ts = SystemUtils::getEpochMilliseconds();

    const auto bindRow = [&](SQLite::Statement& stmt, int& idx) {
        stmt.bind(idx++, static_cast<std::int64_t>(parent));
        stmt.bind(idx++, std::string());
        stmt.bind(idx++, kTypedRecordKind);
        stmt.bind(idx++, static_cast<std::int64_t>(BlockLifecycle::Active));
        stmt.bind(idx++, ts);
        stmt.bind(idx++, ts);
    };

    constexpr int kReturningSince = 3035000;
    if (sqlite3_libversion_number() >= kReturningSince) {
        constexpr std::size_t kRowsPerStmt = 128;

        std::string fullSql = "INSERT INTO block(parent,name,kind,state,created,updated) VALUES ";
        for (std::size_t row = 0; row < kRowsPerStmt; ++row) {
            if (row)
                fullSql.push_back(',');
            fullSql += "(?,?,?,?,?,?)";
        }
        fullSql += " RETURNING id";
        std::string const oneSql =
            "INSERT INTO block(parent,name,kind,state,created,updated) VALUES (?,?,?,?,?,?) RETURNING id";

        auto runStatement = [&](std::string_view key, std::string const& sql, std::size_t rows) -> ll::Expected<void> {
            auto stmt = conn.statements().ensure(key, sql);
            if (!stmt)
                return ll::makeStringError("prepare statement '" + std::string(key) + "' failed");

            stmt->reset();
            stmt->clearBindings();
            int idx = 1;
            for (std::size_t row = 0; row < rows; ++row)
                bindRow(*stmt, idx);

            int rc = 0;
            while ((rc = stmt->tryExecuteStep()) == SQLITE_ROW)
                ids.emplace_back(stmt->getColumn(0).getInt64());
            stmt->reset();
            if (rc != SQLITE_DONE)
                return ll::makeStringError(std::string(conn.database().getErrorMsg()));
            return {};
        };

        std::size_t offset = 0;
        while (offset + kRowsPerStmt <= count) {
            auto done = runStatement("insertRecordRows:full", fullSql, kRowsPerStmt);
            if (!done.has_value())
                return ll::makeStringError(done.error().message());
            offset += kRowsPerStmt;
        }
        while (offset < count) {
            auto done = runStatement("insertRecordRows:one", oneSql, 1);
            if (!done.has_value())
                return ll::makeStringError(done.error().message());
            ++offset;
        }
        return ids;
    }

    auto stmt = conn.statements().ensure(
        "insertRecordRow",
        "INSERT INTO block(parent,name,kind,state,created,updated) VALUES (?,?,?,?,?,?)"
    );
    if (!stmt)
        return ll::makeStringError("prepare statement 'insertRecordRow' failed");

    for (std::size_t i = 0; i < count; ++i) {
        stmt->reset();
        int idx = 1;
        bindRow(*stmt, idx);

        int rc = stmt->tryExecuteStep();
        if (rc != SQLITE_DONE) {
            stmt->reset();
            return ll::makeStringError(std::string(conn.database().getErrorMsg()));
        }

        ids.emplace_back(static_cast<BlockId>(conn.database().getLastInsertRowid()));
    }

    stmt->reset();
    return ids;
}

ll::Expected<std::vector<BlockId>> WriteBatch::appendMany(
    BlockId parent,
    std::int32_t kind,
    std::span<const std::pair<std::string_view, std::string_view>> namePayloads
) {
    std::vector<BlockId> ids;
    ids.reserve(namePayloads.size());

    for (auto& [name, payload] : namePayloads) {
        auto id = this->append(parent, kind, name, payload);
        if (!id.has_value())
            return ll::makeStringError(id.error().message());
        ids.emplace_back(*id);
    }

    return ids;
}

ll::Expected<BlockId> WriteBatch::upsertRow(
    BlockId parent, std::string_view name, std::string_view payload
) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    auto result = mStore->implUpsertRow(*mTxn->connection(), parent, name, payload);
    if (result.has_value()) {
        this->markDirty(*result);
        this->markDirtyName(parent, name);
    }
    return result;
}

ll::Expected<void> WriteBatch::setPayload(BlockId id, std::string_view payload) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    auto result = mStore->implSetPayload(*mTxn->connection(), id, payload);
    if (result.has_value())
        this->markDirty(id);
    return result;
}

ll::Expected<void> WriteBatch::control(BlockId id, BlockLifecycle to) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    auto result = mStore->implControl(*mTxn->connection(), id, to);
    if (result.has_value())
        this->markDirty(id);
    return result;
}

ll::Expected<void> WriteBatch::setProp(BlockId id, PropKey key, std::int64_t value) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    auto result = mStore->implSetProp(*mTxn->connection(), id, key, PayloadType::Int, value, 0.0, {});
    if (result.has_value())
        this->markDirty(id);
    return result;
}

ll::Expected<void> WriteBatch::setProp(BlockId id, PropKey key, double value) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    auto result = mStore->implSetProp(*mTxn->connection(), id, key, PayloadType::Double, 0, value, {});
    if (result.has_value())
        this->markDirty(id);
    return result;
}

ll::Expected<void> WriteBatch::setProp(BlockId id, PropKey key, std::string_view value) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    auto result = mStore->implSetProp(*mTxn->connection(), id, key, PayloadType::Text, 0, 0.0, value);
    if (result.has_value())
        this->markDirty(id);
    return result;
}

ll::Expected<void> WriteBatch::setProp(
    BlockId id, PropKey key, PayloadType type,
    std::int64_t ival, double rval, std::string_view tval
) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    auto result = mStore->implSetProp(*mTxn->connection(), id, key, type, ival, rval, tval);
    if (result.has_value())
        this->markDirty(id);
    return result;
}

ll::Expected<void> WriteBatch::exec(std::string_view sql) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    auto& db = mTxn->connection()->database();

    int rc = db.tryExec(std::string(sql));
    if (rc != SQLITE_OK)
        return ll::makeStringError(std::string(db.getErrorMsg()));

    mFullInvalidate = true;
    return {};
}

ll::Expected<void> WriteBatch::execCells(
    std::string_view key, std::string_view sql, std::span<const BlockProp> params
) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    // Raw SQL may touch block/name rows, so the commit drops the shared caches.
    mFullInvalidate = true;
    return this->execCellsUntracked(key, sql, params);
}

ll::Expected<void> WriteBatch::execCellsUntracked(
    std::string_view key, std::string_view sql, std::span<const BlockProp> params
) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    auto& conn = *mTxn->connection();
    auto stmt = conn.statements().ensure(key, sql);
    if (!stmt)
        return ll::makeStringError("prepare statement '" + std::string(key) + "' failed");

    stmt->reset();
    stmt->clearBindings();

    int idx = 1;
    for (auto const& p : params) {
        if (p.type == PayloadType::Int)
            stmt->bind(idx++, static_cast<std::int64_t>(p.intValue));
        else if (p.type == PayloadType::Double)
            stmt->bind(idx++, static_cast<double>(p.realValue));
        else if (p.type == PayloadType::Blob)
            stmt->bind(idx++, p.textValue.data(), static_cast<int>(p.textValue.size()));
        else if (p.type == PayloadType::Text)
            stmt->bind(idx++, p.textValue);
        else
            stmt->bind(idx++);
    }

    int rc = stmt->tryExecuteStep();

    stmt->reset();
    if (rc != SQLITE_DONE)
        return ll::makeStringError(std::string(conn.database().getErrorMsg()));

    return {};
}

ll::Expected<std::int32_t> WriteBatch::intern(std::string_view name) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    return mStore->resolveKey(*mTxn->connection(), name);
}

ll::Expected<void> WriteBatch::link(BlockId src, BlockId dst, std::int32_t kind) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    return mStore->implLink(*mTxn->connection(), src, dst, kind);
}

void WriteBatch::markDirty(BlockId id) {
    mDirtyBlocks.emplace(id);
}

void WriteBatch::markDirtyName(BlockId parent, std::string_view name) {
    mDirtyNames.emplace_back(parent, std::string(name));
}

void WriteBatch::runInvalidation() {
    if (!mStore)
        return;

    if (mFullInvalidate) {
        mStore->invalidateAllLocked();
        return;
    }

    for (auto id : mDirtyBlocks)
        mStore->invalidateLocked(id);
    for (auto const& [parent, name] : mDirtyNames)
        mStore->invalidateNameLocked(parent, name);
}

ll::Expected<bool> WriteBatch::commit() {
    this->assertOwner();

    if (mFinished)
        return ll::makeStringError("write batch already finished");

    if (!mTxn)
        return ll::makeStringError("write batch has no transaction");

    mFinished = true;

    if (this->mSync) {
        auto prepared = this->mSync->prepare(*this->mTxn->connection());
        if (!prepared.has_value()) {
            this->mSync->abort();
            (void)this->mTxn->rollback();
            return ll::makeStringError(prepared.error().message());
        }
    }

    std::vector<std::unique_lock<std::shared_mutex>> gates;
    if (mStore)
        gates = mStore->mGate.lockAll();

    auto ok = mTxn->commit();
    if (ok.has_value()) {
        if (this->mSync)
            this->mSync->commit();
        this->runInvalidation();
    } else if (this->mSync) {
        this->mSync->abort();
    }

    return ok;
}

ll::Expected<bool> WriteBatch::rollback() {
    this->assertOwner();

    if (mFinished)
        return ll::makeStringError("write batch already finished");

    if (!mTxn)
        return ll::makeStringError("write batch has no transaction");

    mFinished = true;

    std::vector<std::unique_lock<std::shared_mutex>> gates;
    if (mStore)
        gates = mStore->mGate.lockAll();

    auto ok = mTxn->rollback();
    if (ok.has_value()) {
        if (this->mSync)
            this->mSync->abort();
        this->runInvalidation();
    }

    return ok;
}
