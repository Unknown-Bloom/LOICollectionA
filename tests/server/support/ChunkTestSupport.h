#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include <ll/api/Expected.h>

class Block;
class LevelChunk;

namespace LOICollection::test {
    struct TestChunk {
        std::shared_ptr<LevelChunk> chunk;
        short minHeight = 0;
        short maxHeight = 0;
        int chunkX = 0;
        int chunkZ = 0;

        [[nodiscard]] int worldX(int localX) const noexcept {
            return this->chunkX * 16 + localX;
        }

        [[nodiscard]] int worldZ(int localZ) const noexcept {
            return this->chunkZ * 16 + localZ;
        }
    };

    class ChunkTestSupport {
    public:
        [[nodiscard]] static ll::Expected<TestChunk> loadChunk(int dimension, int chunkX, int chunkZ);

        [[nodiscard]] static Block const& getBlock(TestChunk const& chunk, int x, int y, int z);
        static void setBlock(TestChunk const& chunk, int x, int y, int z, Block const& block);
        static bool setBlockFromSnbt(TestChunk const& chunk, int x, int y, int z, std::string_view snbt);
        [[nodiscard]] static bool hasBlockEntity(TestChunk const& chunk, int x, int y, int z);

        [[nodiscard]] static std::uint64_t blockHash(Block const& block);
        [[nodiscard]] static std::string blockSnbt(Block const& block);
        [[nodiscard]] static Block const* findBlock(std::string_view name);
    };
}
