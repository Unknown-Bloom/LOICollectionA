#pragma once

#include "LOICollectionA/data/sqlite/block/TypedTable.h"

namespace LOICollection::server::Plugins {

    using LOICollection::data::TypedTable;

    enum class NoticeCol { name, close, xuid };

}

namespace LOICollection::data {

    template <>
    struct TypedColumn<LOICollection::server::Plugins::NoticeCol> {
        using Types = std::tuple<std::string, bool, std::string>;
    };

}

namespace LOICollection::server::Plugins {

    using NoticeTable = TypedTable<NoticeCol, 1>;

}
