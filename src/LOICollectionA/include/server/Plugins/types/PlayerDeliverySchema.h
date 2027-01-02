#pragma once

#include "LOICollectionA/data/sqlite/block/TypedTable.h"

namespace LOICollection::server::Plugins {

    using LOICollection::data::TypedTable;

    enum class PlayerDeliveryCol { id, uuid, name, type, data, source, created_at, claimed_by, claimed_at };

}

namespace LOICollection::data {

    template <>
    struct TypedColumn<LOICollection::server::Plugins::PlayerDeliveryCol> {
        using Types = std::tuple<
            std::string, std::string, std::string, std::string, std::string, std::string,
            long long, long long, long long>;
    };

}

namespace LOICollection::server::Plugins {

    using PlayerDeliveryTable = TypedTable<PlayerDeliveryCol, 1>;

}
