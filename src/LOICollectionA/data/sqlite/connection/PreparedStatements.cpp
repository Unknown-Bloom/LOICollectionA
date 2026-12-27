#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

#include <SQLiteCpp/SQLiteCpp.h>

#include "LOICollectionA/data/sqlite/connection/PreparedStatements.h"

namespace LOICollection::data::detail {
    using StatementSpec = std::pair<std::string_view, std::string_view>;

    constexpr std::size_t kMaxDynamicStatements = 1024;

    constexpr auto kCatalog = std::to_array<StatementSpec>({
        { "insertBlock",
            "INSERT INTO block(parent,name,kind,state,payload,created,updated) VALUES(?,?,?,?,?,?,?)" },
        { "upsertRow",
            "INSERT INTO block(parent,name,kind,state,payload,created,updated) VALUES(?,?,?,?,?,?,?) "
            "ON CONFLICT(parent,name) WHERE kind=1000000000 "
            "DO UPDATE SET payload=excluded.payload,state=excluded.state,updated=excluded.updated "
            "RETURNING id" },
        { "getBlockById",
            "SELECT parent,name,kind,state,created,updated,payload FROM block WHERE id=?" },
        { "getBlockByName",
            "SELECT id,parent,name,kind,state,created,updated,payload FROM block WHERE parent=? AND name=? AND state < 8 LIMIT 1" },
        { "getIdByName", "SELECT id FROM block WHERE parent=? AND name=? AND state < 8 LIMIT 1" },
        { "updateState",
            "UPDATE block SET state=?,updated=? WHERE id=?" },
        { "setPayload",
            "UPDATE block SET payload=?,updated=? WHERE id=?" },
        { "listChildren",
            "SELECT id FROM block WHERE parent=? AND state < 8 ORDER BY id LIMIT ?" },
        { "listChildrenKind",
            "SELECT id FROM block WHERE parent=? AND kind=? AND state < 8 ORDER BY id LIMIT ?" },
        { "getChildrenFull",
            "SELECT id,parent,name,kind,state,created,updated,payload FROM block "
            "WHERE parent=? AND state < 8 ORDER BY id LIMIT ?" },
        { "getChildrenFullKind",
            "SELECT id,parent,name,kind,state,created,updated,payload FROM block "
            "WHERE parent=? AND kind=? AND state < 8 ORDER BY id LIMIT ?" },
        { "listChildNames",
            "SELECT id,name FROM block WHERE parent=? AND state < 8 ORDER BY id" },
        { "getState", "SELECT state FROM block WHERE id=?" },
        { "countChildren",
            "SELECT COUNT(*) FROM block WHERE parent=? AND state < 8" },
        { "countChildrenKind",
            "SELECT COUNT(*) FROM block WHERE parent=? AND kind=? AND state < 8" },
        { "deletePropsByBlock", "DELETE FROM prop WHERE block_id=?" },
        { "getPropsByBlock", "SELECT key,type,ival,rval,tval FROM prop WHERE block_id=?" },
        { "insertProp",
            "INSERT INTO prop(block_id,key,type,ival,rval,tval) VALUES(?,?,?,?,?,?) "
            "ON CONFLICT(block_id,key) DO UPDATE SET type=excluded.type,ival=excluded.ival,rval=excluded.rval,tval=excluded.tval" },
        { "deleteProp", "DELETE FROM prop WHERE block_id=? AND key=?" },
        { "queryPropText",
            "SELECT DISTINCT b.id FROM block b JOIN prop p ON p.block_id=b.id "
            "WHERE p.key=? AND p.type=3 AND p.tval=? AND b.state < 8 ORDER BY b.id LIMIT ?" },
        { "queryPropInt",
            "SELECT DISTINCT b.id FROM block b JOIN prop p ON p.block_id=b.id "
            "WHERE p.key=? AND p.type=1 AND p.ival>=? AND p.ival<=? AND b.state < 8 ORDER BY b.id LIMIT ?" },
        { "queryPropIntUnder",
            "SELECT DISTINCT b.id FROM block b JOIN prop p ON p.block_id=b.id "
            "WHERE p.key=? AND p.type=1 AND p.ival>=? AND p.ival<=? AND b.parent=? AND b.state < 8 ORDER BY b.id LIMIT ?" },
        { "queryPropTextUnder",
            "SELECT DISTINCT b.id FROM block b JOIN prop p ON p.block_id=b.id "
            "WHERE p.key=? AND p.type=3 AND p.tval=? AND b.parent=? AND b.state < 8 ORDER BY b.id LIMIT ?" },
        { "queryPropTextUnderNames",
            "SELECT b.id, b.name FROM block b JOIN prop p ON p.block_id=b.id "
            "WHERE p.key=? AND p.type=3 AND p.tval=? AND b.parent=? AND b.state < 8 ORDER BY b.id LIMIT ?" },
        { "insertDict", "INSERT INTO dict(name) VALUES(?) ON CONFLICT(name) DO NOTHING" },
        { "getDictId", "SELECT id FROM dict WHERE name=?" },
        { "getDictName", "SELECT name FROM dict WHERE id=?" },
        { "insertLink", "INSERT OR IGNORE INTO link(src,dst,kind) VALUES(?,?,?)" },
        { "deleteLink", "DELETE FROM link WHERE src=? AND dst=? AND kind=?" },
        { "linksBySrc", "SELECT dst FROM link WHERE src=? AND (?=-1 OR kind=?) ORDER BY dst" },
        { "linksByDst", "SELECT src FROM link WHERE dst=? AND (?=-1 OR kind=?) ORDER BY src" },
        { "getMeta", "SELECT value FROM meta WHERE key=?" },
        { "setMeta", "INSERT INTO meta(key,value) VALUES(?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value" },
        { "delMeta", "DELETE FROM meta WHERE key=?" },
    });
}

using namespace LOICollection::data::detail;

PreparedStatements::PreparedStatements(SQLite::Database& db) : mDb(db) {}

PreparedStatements::~PreparedStatements() = default;

observer<SQLite::Statement> PreparedStatements::ensure(std::string_view name, std::string_view sql) noexcept {
    auto it = mStatements.find(name);
    if (it != mStatements.end()) {
        if (it->second.sql == sql)
            return it->second.statement.get();

        std::unique_ptr<SQLite::Statement> stmt;
        std::string replacement;
        try {
            stmt = std::make_unique<SQLite::Statement>(mDb, std::string(sql));
            replacement.assign(sql);
        } catch (...) {
            return nullptr;
        }

        auto* ref = stmt.get();
        it->second.statement = std::move(stmt);
        it->second.sql = std::move(replacement);

        return ref;
    }

    if (mStatements.size() >= kMaxDynamicStatements)
        return nullptr;

    std::unique_ptr<SQLite::Statement> stmt;
    try {
        stmt = std::make_unique<SQLite::Statement>(mDb, std::string(sql));
    } catch (...) {
        return nullptr;
    }

    auto* ref = stmt.get();

    try {
        mStatements.emplace(std::string(name), Entry{std::move(stmt), std::string(sql)});
    } catch (...) {
        return nullptr;
    }

    return ref;
}

observer<SQLite::Statement> PreparedStatements::get(std::string_view name) noexcept {
    if (auto it = mCatalog.find(name); it != mCatalog.end())
        return it->second.statement.get();

    for (const auto& [n, sql] : kCatalog) {
        if (n != name)
            continue;

        std::unique_ptr<SQLite::Statement> stmt;
        try {
            stmt = std::make_unique<SQLite::Statement>(mDb, std::string(sql));
        } catch (...) {
            return nullptr;
        }

        auto* ref = stmt.get();

        try {
            mCatalog.emplace(n, Entry{std::move(stmt), std::string(sql)});
        } catch (...) {
            return nullptr;
        }

        return ref;
    }

    return nullptr;
}

void PreparedStatements::resetAll() {
    for (auto& [name, entry] : mStatements)
        if (entry.statement)
            entry.statement->reset();

    for (auto& [name, entry] : mCatalog)
        if (entry.statement)
            entry.statement->reset();
}