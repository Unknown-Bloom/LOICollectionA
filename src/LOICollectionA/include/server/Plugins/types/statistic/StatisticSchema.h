#pragma once

#include "LOICollectionA/data/sqlite/block/TypedTable.h"

namespace LOICollection::server::Plugins {

    using LOICollection::data::TypedTable;

    enum class StatisticsCol {
        onlinetime,
        kill,
        death,
        place,
        destroy,
        respawn,
        joins,
        walkDistance,
        sprintDistance,
        sneakDistance,
        swimDistance,
        flyDistance,
        fallDistance,
        jump,
        sneakTime,
        sprintTime,
        flyTime,
        playerKills,
        damageDealt,
        damageTaken,
        attacks,
        itemUsed,
        itemPickedUp,
        blockInteract,
        chestOpened,
        barrelOpened,
        enderChestOpened,
        shulkerBoxOpened,
        craftingTableUsed,
        furnaceUsed,
        blastFurnaceUsed,
        smokerUsed,
        enchantingTableUsed,
        anvilUsed,
        beaconUsed,
        brewingStandUsed,
        lecternUsed,
        loomUsed,
        smithingTableUsed,
        stonecutterUsed,
        cartographyTableUsed,
        grindstoneUsed,
        composterUsed,
        campfireUsed,
        bedUsed,
        cakeEaten,
        xpGained,
        chatMessages,
        commandsExecuted,
        xuid
    };

}

namespace LOICollection::data {

    template <>
    struct TypedColumn<LOICollection::server::Plugins::StatisticsCol> {
        using Types = std::tuple<
            int, int, int, int, int, int, int,
            int, int, int, int, int, int, int,
            int, int, int, int, int, int, int,
            int, int, int, int, int, int, int,
            int, int, int, int, int, int, int,
            int, int, int, int, int, int, int,
            int, int, int, int, int, int, int,
            std::string
        >;
    };

}

namespace LOICollection::server::Plugins {

    using StatisticsTable = TypedTable<StatisticsCol, 1>;

}
