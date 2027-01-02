#pragma once

#include "LOICollectionA/data/sqlite/block/TypedTable.h"

namespace LOICollection::server::Plugins {

    using LOICollection::data::TypedTable;

    enum class WebBindCol { code_hash, uuid, name, expire_at, attempts, created_at };
    enum class WebSessionCol { token_hash, uuid, name, created_at, expire_at, last_seen_at };
    enum class WebIdempotencyCol { key, uuid, action, state, response, created_at, expire_at };
    enum class WebDeliveryCol { id, uuid, name, item_data, source, created_at, node_id };
    enum class WebNodePresenceCol { node_id, online, players, updated_at };

}

namespace LOICollection::data {

    template <>
    struct TypedColumn<LOICollection::server::Plugins::WebBindCol> {
        using Types = std::tuple<std::string, std::string, std::string, long long, long long, long long>;
    };
    template <>
    struct TypedColumn<LOICollection::server::Plugins::WebSessionCol> {
        using Types = std::tuple<std::string, std::string, std::string, long long, long long, long long>;
    };
    template <>
    struct TypedColumn<LOICollection::server::Plugins::WebIdempotencyCol> {
        using Types = std::tuple<std::string, std::string, std::string, std::string, std::string, long long, long long>;
    };
    template <>
    struct TypedColumn<LOICollection::server::Plugins::WebDeliveryCol> {
        using Types = std::tuple<std::string, std::string, std::string, std::string, std::string, long long, long long>;
    };
    template <>
    struct TypedColumn<LOICollection::server::Plugins::WebNodePresenceCol> {
        using Types = std::tuple<long long, long long, std::string, long long>;
    };

}

namespace LOICollection::server::Plugins {

    using WebBindTable = TypedTable<WebBindCol, 1>;
    using WebSessionTable = TypedTable<WebSessionCol, 1>;
    using WebIdempotencyTable = TypedTable<WebIdempotencyCol, 1>;
    using WebDeliveryTable = TypedTable<WebDeliveryCol, 1>;
    using WebNodePresenceTable = TypedTable<WebNodePresenceCol, 1>;

}
