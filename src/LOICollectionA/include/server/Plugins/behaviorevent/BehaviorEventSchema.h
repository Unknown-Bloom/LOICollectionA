#pragma once

#include <cstdint>
#include <tuple>

#include "LOICollectionA/data/sqlite/block/TypedTable.h"

namespace LOICollection::server::Plugins {
    enum class BehaviorEventCol {
        name,
        type,
        timestamp,
        order,
        actor,
        dimension,
        posX,
        posY,
        posZ,
        data,
        block,
        entity
    };
}

namespace LOICollection::data {
    template <>
    struct TypedColumn<LOICollection::server::Plugins::BehaviorEventCol> {
        using Types = std::tuple<
            std::int64_t,
            std::int64_t,
            std::int64_t,
            std::int64_t,
            std::int64_t,
            std::int64_t,
            std::int64_t,
            std::int64_t,
            std::int64_t,
            Blob,
            Blob,
            Blob
        >;
    };

    template <>
    struct TypedIndexPolicy<LOICollection::server::Plugins::BehaviorEventCol> {
        static constexpr auto kIndexed = makeIndexed<
            LOICollection::server::Plugins::BehaviorEventCol,
            LOICollection::server::Plugins::BehaviorEventCol::name,
            LOICollection::server::Plugins::BehaviorEventCol::type,
            LOICollection::server::Plugins::BehaviorEventCol::timestamp,
            LOICollection::server::Plugins::BehaviorEventCol::actor,
            LOICollection::server::Plugins::BehaviorEventCol::dimension,
            LOICollection::server::Plugins::BehaviorEventCol::posX,
            LOICollection::server::Plugins::BehaviorEventCol::posY,
            LOICollection::server::Plugins::BehaviorEventCol::posZ
        >();
    };
}
