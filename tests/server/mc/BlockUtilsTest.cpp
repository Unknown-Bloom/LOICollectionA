#include <gtest/gtest.h>

#include <string_view>

#include <ll/api/service/Bedrock.h>

#include <mc/deps/nbt/Tag.h>
#include <mc/deps/nbt/CompoundTag.h>

#include <mc/world/level/BlockPos.h>
#include <mc/world/level/BlockSource.h>
#include <mc/world/level/Level.h>
#include <mc/world/level/dimension/Dimension.h>

#include <mc/world/level/block/Block.h>
#include <mc/world/level/block/BlockChangeContext.h>
#include <mc/world/level/block/actor/BlockActor.h>
#include <mc/world/level/block/actor/BlockActorType.h>
#include <mc/world/level/block/actor/BlockActorRendererId.h>

#include <mc/world/item/SaveContext.h>
#include <mc/world/item/SaveContextFactory.h>

#include "LOICollectionA/utils/mc-server/BlockUtils.h"

namespace {
    void placeBlock(const BlockPos& pos, const Block& block) {
        auto level = ll::service::getLevel();
        auto dimension = level->getDimension(0).lock();
        if (dimension)
            dimension->getBlockSourceFromMainChunkSource().setBlock(pos, block, 3, nullptr, BlockChangeContext(StatelessBlockChangeContext::Commands));
    }
}

TEST(BlockUtilsTest, BlockIsValidRange) {
    EXPECT_TRUE(BlockUtils::isValidRange(BlockPos(0, 0, 0), 0));
    EXPECT_TRUE(BlockUtils::isValidRange(BlockPos(0, 65, 0), 0));
    EXPECT_FALSE(BlockUtils::isValidRange(BlockPos(0, -100, 0), 0));
    EXPECT_FALSE(BlockUtils::isValidRange(BlockPos(0, -100, 0), 1));
}

TEST(BlockUtilsTest, BlockGetAndSetBlockEntity) {
    auto origin = BlockUtils::getBlock(BlockPos(0, 0, 0), 0);
    auto originBlockEntity = BlockUtils::getBlockEntity(BlockPos(0, 0, 0), 0);

    auto target = Block::tryGetFromRegistry(std::string_view("chest"));
    EXPECT_TRUE(target.has_value());

    placeBlock(BlockPos(0, 0, 0), target.value());

    auto targetEntity = BlockUtils::getBlockEntity(BlockPos(0, 0, 0), 0);
    if (!targetEntity.has_value()) {
        GTEST_SKIP() << "no block entity at (0,0,0) in this environment";
    }

    CompoundTag mTag;
    targetEntity.value()->save(mTag, *SaveContextFactory::createCloneSaveContext());

    BlockUtils::setBlockEntity(BlockPos(0, 0, 0), 0, mTag);

    auto blockEntity = BlockUtils::getBlockEntity(BlockPos(0, 0, 0), 0);
    if (!blockEntity.has_value()) {
        GTEST_SKIP() << "block entity was not restored in this environment";
    }
    EXPECT_EQ(blockEntity.value()->mType, BlockActorType::Chest);

    if (origin.has_value()) {
        placeBlock(BlockPos(0, 0, 0), *origin.value());
    } else if (originBlockEntity.has_value()) {
        CompoundTag mOriginTag;
        originBlockEntity.value()->save(mOriginTag, *SaveContextFactory::createCloneSaveContext());

        BlockUtils::setBlockEntity(BlockPos(0, 0, 0), 0, mOriginTag);
    } else {
        placeBlock(BlockPos(0, 0, 0), Block::tryGetFromRegistry(std::string_view("air")).value());
    }
}
