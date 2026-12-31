#pragma once

#include "LOICollectionA/data/sqlite/block/TypedTable.h"

namespace LOICollection::server::Plugins {

    using LOICollection::data::TypedTable;

    enum class PvpCol { name, enable, xuid };

}

namespace LOICollection::data {

    template <>
    struct TypedColumn<LOICollection::server::Plugins::PvpCol> {
        using Types = std::tuple<std::string, bool, std::string>;
    };

}

namespace LOICollection::server::Plugins {

    using PvpTable = TypedTable<PvpCol, 1>;

}
