#pragma once

#include "LOICollectionA/data/sqlite/block/TypedTable.h"

namespace LOICollection::server::Plugins {

    using LOICollection::data::TypedTable;

    enum class WebBindCol { code_hash, uuid, name, expire_at, attempts, created_at, admin };
    enum class WebSessionCol { token_hash, uuid, name, created_at, expire_at, last_seen_at, admin };
    enum class WebIdempotencyCol { key, uuid, action, state, response, created_at, expire_at };
    enum class WebAuditCol { id, time, actor_uuid, actor_name, action, target, detail };
    enum class WebBindAttemptCol { key, failures, locked_until, updated_at };

}

namespace LOICollection::data {

    template <>
    struct TypedColumn<LOICollection::server::Plugins::WebBindCol> {
        using Types = std::tuple<std::string, std::string, std::string, long long, long long, long long, long long>;
    };
    template <>
    struct TypedColumn<LOICollection::server::Plugins::WebSessionCol> {
        using Types = std::tuple<std::string, std::string, std::string, long long, long long, long long, long long>;
    };
    template <>
    struct TypedColumn<LOICollection::server::Plugins::WebIdempotencyCol> {
        using Types = std::tuple<std::string, std::string, std::string, std::string, std::string, long long, long long>;
    };
    template <>
    struct TypedColumn<LOICollection::server::Plugins::WebAuditCol> {
        using Types = std::tuple<std::string, long long, std::string, std::string, std::string, std::string, std::string>;
    };
    template <>
    struct TypedColumn<LOICollection::server::Plugins::WebBindAttemptCol> {
        using Types = std::tuple<std::string, long long, long long, long long>;
    };

}

namespace LOICollection::server::Plugins {

    using WebBindTable = TypedTable<WebBindCol, 1>;
    using WebSessionTable = TypedTable<WebSessionCol, 1>;
    using WebIdempotencyTable = TypedTable<WebIdempotencyCol, 1>;
    using WebAuditTable = TypedTable<WebAuditCol, 1>;
    using WebBindAttemptTable = TypedTable<WebBindAttemptCol, 1>;

}
