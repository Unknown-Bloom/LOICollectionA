#include <atomic>
#include <memory>
#include <string>
#include <utility>

#include <sqlite3.h>

#include <SQLiteCpp/SQLiteCpp.h>

#include "LOICollectionA/data/sqlite/connection/ConnectionPool.h"
#include "LOICollectionA/data/sqlite/connection/PreparedStatements.h"
#include "LOICollectionA/data/sqlite/connection/StorageTransaction.h"

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "LOICollectionA/data/sqlite/block/WriteBatch.h"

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

        return std::unique_ptr<WriteBatch>(new WriteBatch(store, std::move(txn)));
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

    return batch;
}

WriteBatch::WriteBatch(BlockStore& store, std::unique_ptr<StorageTransaction> txn) : mStore(&store), mTxn(std::move(txn)) {}
WriteBatch::~WriteBatch() = default;

ll::Expected<BlockId> WriteBatch::append(
    BlockId parent, std::int32_t kind, std::string_view name, std::string_view payload) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    BlockId id = 0;
    auto res = mStore->implCreateBlock(*mTxn->connection(), parent, kind, name, payload, id);
    if (!res.has_value())
        return ll::makeStringError(res.error().message());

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
    auto stmt = conn.statements().ensure(
        "insertRecordRow",
        "INSERT INTO block(parent,name,kind,state,created,updated) VALUES(?,?,?,?,?,?)"
    );
    if (!stmt)
        return ll::makeStringError("prepare statement 'insertRecordRow' failed");

    ids.reserve(count);
    const std::int64_t ts = SystemUtils::getEpochMilliseconds();

    for (std::size_t i = 0; i < count; ++i) {
        stmt->reset();
        stmt->bind(1, static_cast<std::int64_t>(parent));
        stmt->bind(2, std::string());
        stmt->bind(3, kTypedRecordKind);
        stmt->bind(4, static_cast<std::int64_t>(BlockLifecycle::Active));
        stmt->bind(5, ts);
        stmt->bind(6, ts);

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
    return mStore->implUpsertRow(*mTxn->connection(), parent, name, payload);
}

ll::Expected<void> WriteBatch::setPayload(BlockId id, std::string_view payload) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    return mStore->implSetPayload(*mTxn->connection(), id, payload);
}

ll::Expected<void> WriteBatch::control(BlockId id, BlockLifecycle to) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    return mStore->implControl(*mTxn->connection(), id, to);
}

ll::Expected<void> WriteBatch::setProp(BlockId id, PropKey key, std::int64_t value) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    return mStore->implSetProp(*mTxn->connection(), id, key, PayloadType::Int, value, 0.0, {});
}

ll::Expected<void> WriteBatch::setProp(BlockId id, PropKey key, double value) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    return mStore->implSetProp(*mTxn->connection(), id, key, PayloadType::Double, 0, value, {});
}

ll::Expected<void> WriteBatch::setProp(BlockId id, PropKey key, std::string_view value) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    return mStore->implSetProp(*mTxn->connection(), id, key, PayloadType::Text, 0, 0.0, value);
}

ll::Expected<void> WriteBatch::setProp(
    BlockId id, PropKey key, PayloadType type,
    std::int64_t ival, double rval, std::string_view tval
) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    return mStore->implSetProp(*mTxn->connection(), id, key, type, ival, rval, tval);
}

ll::Expected<void> WriteBatch::exec(std::string_view sql) {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    auto& db = mTxn->connection()->database();

    int rc = db.tryExec(std::string(sql));
    if (rc != SQLITE_OK)
        return ll::makeStringError(std::string(db.getErrorMsg()));

    return {};
}

ll::Expected<void> WriteBatch::execCells(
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

ll::Expected<bool> WriteBatch::commit() {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    if (!mTxn)
        return ll::makeStringError("write batch has no transaction");

    mFinished = true;

    auto ok = mTxn->commit();
    if (ok.has_value())
        mStore->invalidateAll();

    return ok;
}

ll::Expected<bool> WriteBatch::rollback() {
    if (mFinished)
        return ll::makeStringError("write batch already finished");

    if (!mTxn)
        return ll::makeStringError("write batch has no transaction");

    mFinished = true;

    auto ok = mTxn->rollback();
    if (ok.has_value())
        mStore->invalidateAll();

    return ok;
}
