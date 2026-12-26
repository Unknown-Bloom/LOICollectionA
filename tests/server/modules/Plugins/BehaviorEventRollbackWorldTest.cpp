#include <gtest/gtest.h>

#include <array>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <ll/api/io/Logger.h>
#include <ll/api/service/Bedrock.h>
#include <ll/api/thread/ServerThreadExecutor.h>

#include <mc/deps/core/math/Vec3.h>

#include <mc/world/level/Level.h>
#include <mc/world/level/block/Block.h>
#include <mc/world/level/chunk/LevelChunk.h>

#include "LOICollectionA/ConfigPlugin.h"

#include "LOICollectionA/base/ServiceProvider.h"
#include "LOICollectionA/base/Wrapper.h"

#include "LOICollectionA/include/server/Plugins/behaviorevent/BehaviorEventLog.h"
#include "LOICollectionA/include/server/Plugins/behaviorevent/BehaviorEventPlugin.h"

#include "LOICollectionA/modules/server/Plugins/behaviorevent/BehaviorEventBacktrack.h"

#include "LOICollectionA/utils/core/SystemUtils.h"

#include "common/coro/MockExecutor.h"
#include "server/support/ChunkTestSupport.h"

using namespace LOICollection::server::Plugins;
using LOICollection::test::ChunkTestSupport;
using LOICollection::test::TestChunk;

namespace {
    using Position = std::array<int, 3>;

    class RollbackWorldBlockGuard {
    public:
        struct Saved {
            TestChunk chunk;
            int x = 0;
            int y = 0;
            int z = 0;
            std::string snbt;
        };

        void save(TestChunk const& chunk, int x, int y, int z) {
            this->saved.push_back(Saved{
                chunk, x, y, z,
                ChunkTestSupport::blockSnbt(ChunkTestSupport::getBlock(chunk, x, y, z))
            });
        }

        bool restoreAll() {
            bool restored = true;

            for (auto it = this->saved.rbegin(); it != this->saved.rend(); ++it) {
                restored = ChunkTestSupport::setBlockFromSnbt(it->chunk, it->x, it->y, it->z, it->snbt) && restored;
            }

            this->saved.clear();
            return restored;
        }

        ~RollbackWorldBlockGuard() {
            if (!this->saved.empty())
                (void)this->restoreAll();
        }

    private:
        std::vector<Saved> saved;
    };

    struct RollbackWorldSample {
        TestChunk chunk;
        int x = 0;
        int y = 0;
        int z = 0;
        std::uint64_t originalHash = 0;
    };

    std::vector<std::pair<int, int>> rollbackWorldChunks() {
        std::vector<std::pair<int, int>> chunks;
        for (int i = 1; i <= 20; ++i)
            chunks.emplace_back(i, 0);
        for (int i = 1; i <= 30; ++i)
            chunks.emplace_back(0, i);
        for (int i = 1; i <= 50; ++i)
            chunks.emplace_back(i, i);
        return chunks;
    }
}

class BehaviorEventRollbackWorldTest : public testing::Test {
protected:
    void SetUp() override {
        this->mPlugin = BehaviorEventPlugin::getShared();
        if (!this->mPlugin->isValid())
            GTEST_SKIP() << "BehaviorEventPlugin is not valid";

        this->mConfig = ServiceProvider::getInstance()
            .getService<ReadOnlyWrapper<Config::C_Config>>("Config")
            ->get()
            .ServerConfig.Plugins.BehaviorEvent;

        if (!this->mConfig.ModuleEnabled
            || !this->mConfig.Events.onBlockExplode.ModuleEnabled
            || !this->mConfig.Events.onBlockExplode.RecordDatabase) {
            GTEST_SKIP() << "BehaviorEvent block explode recording is disabled";
        }

        auto cleaned = this->mPlugin->clean(0);
        ASSERT_TRUE(cleaned.has_value()) << cleaned.error().message();

        this->mExecutor = std::make_unique<MockExecutor>();
        this->mPrepared = true;
        ASSERT_TRUE(this->mPlugin->setExecutor(*this->mExecutor).has_value());

        for (char const* name : {
            "minecraft:air",
            "minecraft:stone",
            "minecraft:dirt",
            "minecraft:sand",
            "minecraft:gravel",
            "minecraft:cobblestone",
            "minecraft:glass"
        }) {
            if (auto* block = ChunkTestSupport::findBlock(name); block)
                this->mReplacementBlocks.push_back(block);
        }
    }

    void TearDown() override {
        if (!this->mPrepared)
            return;

        if (this->mExecutor) {
            this->mExecutor->advanceTime(std::chrono::minutes(std::max(this->mConfig.RefreshIntervalInMinutes, 1)));
        }

        EXPECT_TRUE(this->mGuard.restoreAll()) << "Unable to restore test blocks";

        EXPECT_TRUE(this->mPlugin->setExecutor(ll::thread::ServerThreadExecutor::getDefault()).has_value());
        EXPECT_TRUE(this->mPlugin->clean(0).has_value());

        this->mExecutor.reset();
        this->mPrepared = false;
    }

    std::optional<BlockId> writeOperableEvent(
        std::string const& name,
        int x,
        int y,
        int z,
        Block const& block,
        std::int64_t timestamp,
        std::int64_t order
    ) {
        auto event = this->mPlugin->getBasicEvent(name, "Operable", Vec3(static_cast<double>(x), static_cast<double>(y), static_cast<double>(z)), 0);
        if (!event.has_value()) {
            EXPECT_TRUE(event.has_value()) << event.error().message();
            return std::nullopt;
        }

        event.value().eventEpoch = timestamp;
        event.value().eventOrder = order;
        event.value().extendedFields.emplace_back("event_operable", ChunkTestSupport::blockSnbt(block));

        auto id = this->mPlugin->write(event.value());
        if (!id.has_value()) {
            EXPECT_TRUE(id.has_value()) << id.error().message();
            return std::nullopt;
        }

        return SystemUtils::toLongLong(id.value());
    }

    std::optional<std::array<BlockId, 3>> buildTimeline(
        TestChunk const& chunk,
        Position const& position,
        Block const& s0,
        Block const& s1,
        Block const& s2,
        Block const& s3,
        std::int64_t timestamp,
        std::int64_t order
    ) {
        auto first = this->writeOperableEvent(
            "RollbackOrder", chunk.worldX(position[0]), position[1], chunk.worldZ(position[2]), s0, timestamp, order
        );
        if (!first.has_value())
            return std::nullopt;

        ChunkTestSupport::setBlock(chunk, position[0], position[1], position[2], s1);

        auto second = this->writeOperableEvent(
            "RollbackOrder", chunk.worldX(position[0]), position[1], chunk.worldZ(position[2]), s1, timestamp + 1, order + 1
        );
        if (!second.has_value())
            return std::nullopt;

        ChunkTestSupport::setBlock(chunk, position[0], position[1], position[2], s2);

        auto third = this->writeOperableEvent(
            "RollbackOrder", chunk.worldX(position[0]), position[1], chunk.worldZ(position[2]), s2, timestamp + 2, order + 2
        );
        if (!third.has_value())
            return std::nullopt;

        ChunkTestSupport::setBlock(chunk, position[0], position[1], position[2], s3);
        return std::array<BlockId, 3>{ *first, *second, *third };
    }

    std::vector<RollbackWorldSample> selectSamples(TestChunk const& chunk, std::size_t count, std::mt19937& rng) {
        struct Candidate {
            int x = 0;
            int y = 0;
            int z = 0;
        };

        std::vector<Candidate> candidates;

        for (int y = chunk.minHeight; y < chunk.maxHeight; ++y) {
            for (int x = 0; x < 16; ++x) {
                for (int z = 0; z < 16; ++z) {
                    if (!ChunkTestSupport::getBlock(chunk, x, y, z).isAir())
                        candidates.push_back(Candidate{ x, y, z });
                }
            }
        }

        std::shuffle(candidates.begin(), candidates.end(), rng);

        std::vector<RollbackWorldSample> samples;
        samples.reserve(count);

        for (auto const& candidate : candidates) {
            if (ChunkTestSupport::hasBlockEntity(chunk, candidate.x, candidate.y, candidate.z))
                continue;

            auto const& block = ChunkTestSupport::getBlock(chunk, candidate.x, candidate.y, candidate.z);
            this->mGuard.save(chunk, candidate.x, candidate.y, candidate.z);
            samples.push_back(RollbackWorldSample{
                chunk,
                candidate.x,
                candidate.y,
                candidate.z,
                ChunkTestSupport::blockHash(block)
            });

            if (samples.size() == count)
                break;
        }

        return samples;
    }

    void recordAndMutate(RollbackWorldSample const& sample, Block const& target) {
        auto const& current = ChunkTestSupport::getBlock(sample.chunk, sample.x, sample.y, sample.z);

        auto event = this->mPlugin->getBasicEvent(
            "BlockExplode",
            "Operable",
            Vec3(
                static_cast<double>(sample.chunk.worldX(sample.x)),
                static_cast<double>(sample.y),
                static_cast<double>(sample.chunk.worldZ(sample.z))
            ),
            0
        );
        ASSERT_TRUE(event.has_value()) << event.error().message();
        event.value().extendedFields.emplace_back("event_operable", ChunkTestSupport::blockSnbt(current));

        auto id = this->mPlugin->write(event.value());
        ASSERT_TRUE(id.has_value()) << id.error().message();

        ChunkTestSupport::setBlock(sample.chunk, sample.x, sample.y, sample.z, target);
    }

    Block const& chooseMutation(RollbackWorldSample const& sample, std::mt19937& rng, Block const& air) {
        if (rng() % 2 == 0)
            return air;

        std::vector<Block const*> candidates;
        for (auto* block : this->mReplacementBlocks) {
            if (ChunkTestSupport::blockHash(*block) != sample.originalHash && !block->isAir())
                candidates.push_back(block);
        }

        if (candidates.empty())
            return air;

        return *candidates[rng() % candidates.size()];
    }

    std::size_t verifySamples(std::vector<RollbackWorldSample> const& samples) {
        std::size_t mismatches = 0;

        for (auto const& sample : samples) {
            auto current = ChunkTestSupport::blockHash(
                ChunkTestSupport::getBlock(sample.chunk, sample.x, sample.y, sample.z)
            );
            if (current == sample.originalHash)
                continue;

            ++mismatches;
            if (mismatches <= 5) {
                EXPECT_EQ(current, sample.originalHash)
                    << "block mismatch at (" << sample.x << ", " << sample.y << ", " << sample.z << ")";
            }
        }

        return mismatches;
    }

    std::vector<BlockId> publishedEventIds() {
        auto ids = this->mPlugin->getBehaviorEventLog()->byName("BlockExplode", 0);
        if (!ids.has_value()) {
            EXPECT_TRUE(ids.has_value()) << ids.error().message();
            return {};
        }

        return std::move(*ids);
    }

    struct BacktrackMeasurement {
        BehaviorEventBacktrackSummary summary;
        std::int64_t wallMicros = 0;
    };

    ll::Expected<BacktrackMeasurement> measureBacktrack(std::span<const BlockId> ids) {
        auto started = std::chrono::steady_clock::now();
        auto summary = BehaviorEventBacktrack::run(*this->mPlugin->getBehaviorEventLog(), ids, this->mPlugin->getLogger());
        auto wallMicros = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started
        ).count();

        if (!summary.has_value())
            return ll::makeStringError(summary.error().message());

        return BacktrackMeasurement{ *summary, wallMicros };
    }

    void reportBenchmark(std::string_view name, std::vector<BacktrackMeasurement> measurements) {
        ASSERT_FALSE(measurements.empty());

        std::ranges::sort(measurements, {}, &BacktrackMeasurement::wallMicros);
        auto const& selected = measurements[measurements.size() / 2];
        auto const& summary = selected.summary;

        auto seconds = static_cast<double>(std::max<std::int64_t>(selected.wallMicros, 1)) / 1'000'000.0;
        auto eventsPerSecond = static_cast<double>(summary.events) / seconds;
        auto blocksPerSecond = static_cast<double>(summary.restore.blocks) / seconds;

        auto line = std::format(
            "[Benchmark] {}: rounds={} events={} targets={} blocks={} batches={} sub_chunks={} packets={} database_ms={} apply_ms={} elapsed_ms={} wall_ms={:.3f} events_per_second={:.1f} blocks_per_second={:.1f}",
            name,
            measurements.size(),
            summary.events,
            summary.restore.targets,
            summary.restore.blocks,
            summary.batches,
            summary.restore.subChunks,
            summary.restore.packets,
            summary.databaseMs,
            summary.applyMs,
            summary.elapsedMs,
            selected.wallMicros / 1000.0,
            eventsPerSecond,
            blocksPerSecond
        );
        this->mPlugin->getLogger()->info("{}", line);

        RecordProperty("benchmark", std::string(name));
        RecordProperty("rounds", std::to_string(measurements.size()));
        RecordProperty("events", std::to_string(summary.events));
        RecordProperty("targets", std::to_string(summary.restore.targets));
        RecordProperty("blocks", std::to_string(summary.restore.blocks));
        RecordProperty("batches", std::to_string(summary.batches));
        RecordProperty("sub_chunks", std::to_string(summary.restore.subChunks));
        RecordProperty("packets", std::to_string(summary.restore.packets));
        RecordProperty("database_ms", std::to_string(summary.databaseMs));
        RecordProperty("apply_ms", std::to_string(summary.applyMs));
        RecordProperty("elapsed_ms", std::to_string(summary.elapsedMs));
        RecordProperty("wall_ms", std::format("{:.3f}", selected.wallMicros / 1000.0));
        RecordProperty("events_per_second", std::format("{:.1f}", eventsPerSecond));
        RecordProperty("blocks_per_second", std::format("{:.1f}", blocksPerSecond));
    }

protected:
    std::shared_ptr<BehaviorEventPlugin> mPlugin;
    std::unique_ptr<MockExecutor> mExecutor;
    Config::C_BehaviorEvent mConfig;
    RollbackWorldBlockGuard mGuard;
    std::vector<Block const*> mReplacementBlocks;
    bool mPrepared = false;
};

TEST_F(BehaviorEventRollbackWorldTest, SingleTimelineRestoresStateAtSelectedEventTime) {
    auto loaded = ChunkTestSupport::loadChunk(0, 0, 0);
    ASSERT_TRUE(loaded.has_value()) << loaded.error().message();

    auto chunk = *loaded;

    auto* stone = ChunkTestSupport::findBlock("minecraft:stone");
    auto* dirt = ChunkTestSupport::findBlock("minecraft:dirt");
    auto* sand = ChunkTestSupport::findBlock("minecraft:sand");
    auto* gravel = ChunkTestSupport::findBlock("minecraft:gravel");
    auto* air = ChunkTestSupport::findBlock("minecraft:air");

    ASSERT_NE(stone, nullptr);
    ASSERT_NE(dirt, nullptr);
    ASSERT_NE(sand, nullptr);
    ASSERT_NE(gravel, nullptr);
    ASSERT_NE(air, nullptr);

    ASSERT_NE(ChunkTestSupport::blockHash(*stone), ChunkTestSupport::blockHash(*dirt));
    ASSERT_NE(ChunkTestSupport::blockHash(*stone), ChunkTestSupport::blockHash(*sand));
    ASSERT_NE(ChunkTestSupport::blockHash(*stone), ChunkTestSupport::blockHash(*gravel));
    ASSERT_NE(ChunkTestSupport::blockHash(*dirt), ChunkTestSupport::blockHash(*sand));
    ASSERT_NE(ChunkTestSupport::blockHash(*dirt), ChunkTestSupport::blockHash(*gravel));
    ASSERT_NE(ChunkTestSupport::blockHash(*sand), ChunkTestSupport::blockHash(*gravel));

    std::vector<Position> positions;
    for (int y = chunk.maxHeight - 1; y >= chunk.minHeight && positions.size() < 6; --y) {
        for (int x = 0; x < 16 && positions.size() < 6; ++x) {
            for (int z = 0; z < 16 && positions.size() < 6; ++z) {
                if (ChunkTestSupport::getBlock(chunk, x, y, z).isAir())
                    positions.emplace_back(Position{ x, y, z });
            }
        }
    }
    ASSERT_EQ(positions.size(), 6u);

    for (auto const& position : positions)
        this->mGuard.save(chunk, position[0], position[1], position[2]);

    for (std::size_t index = 0; index < 5; ++index) {
        auto const& position = positions[index];
        ChunkTestSupport::setBlock(chunk, position[0], position[1], position[2], *stone);
    }

    auto const airHash = ChunkTestSupport::blockHash(*air);
    auto const epoch = SystemUtils::getEpochSeconds();

    for (std::size_t index = 0; index < 4; ++index) {
        auto const& position = positions[index];
        auto ids = this->buildTimeline(
            chunk, position, *stone, *dirt, *sand, *gravel,
            epoch - 30 + static_cast<std::int64_t>(index) * 10,
            1000 + static_cast<std::int64_t>(index) * 100
        );
        ASSERT_TRUE(ids.has_value());

        std::vector<BlockId> selected;
        Block const* expected = nullptr;

        if (index == 0) {
            selected = { ids->at(2) };
            expected = sand;
        } else if (index == 1) {
            selected = { ids->at(1) };
            expected = dirt;
        } else if (index == 2) {
            selected = { ids->at(0) };
            expected = stone;
        } else {
            selected = { ids->at(0), ids->at(1), ids->at(2) };
            expected = stone;
        }

        auto reverted = BehaviorEventBacktrack::run(
            *this->mPlugin->getBehaviorEventLog(),
            selected,
            this->mPlugin->getLogger()
        );
        ASSERT_TRUE(reverted.has_value()) << reverted.error().message();

        auto const& current = ChunkTestSupport::getBlock(chunk, position[0], position[1], position[2]);
        EXPECT_EQ(ChunkTestSupport::blockHash(current), ChunkTestSupport::blockHash(*expected))
            << "position index " << index;
    }

    {
        auto const& position = positions[4];

        auto firstEvent = this->mPlugin->getBasicEvent(
            "RollbackOrder",
            "Operable",
            Vec3(
                static_cast<double>(chunk.worldX(position[0])),
                static_cast<double>(position[1]),
                static_cast<double>(chunk.worldZ(position[2]))
            ),
            0
        );
        ASSERT_TRUE(firstEvent.has_value());
        firstEvent.value().eventEpoch = epoch - 1;
        firstEvent.value().eventOrder = 5400;
        firstEvent.value().extendedFields.emplace_back("event_operable", ChunkTestSupport::blockSnbt(*stone));

        ChunkTestSupport::setBlock(chunk, position[0], position[1], position[2], *dirt);

        auto secondId = this->writeOperableEvent(
            "RollbackOrder",
            chunk.worldX(position[0]),
            position[1],
            chunk.worldZ(position[2]),
            *dirt,
            epoch - 10,
            5500
        );
        ASSERT_TRUE(secondId.has_value());

        ChunkTestSupport::setBlock(chunk, position[0], position[1], position[2], *sand);

        auto firstId = this->mPlugin->write(firstEvent.value());
        ASSERT_TRUE(firstId.has_value()) << firstId.error().message();

        auto firstBlockId = SystemUtils::toLongLong(firstId.value());

        auto reverted = BehaviorEventBacktrack::run(
            *this->mPlugin->getBehaviorEventLog(),
            std::array<BlockId, 2>{ firstBlockId, *secondId },
            this->mPlugin->getLogger()
        );
        ASSERT_TRUE(reverted.has_value()) << reverted.error().message();

        auto const& current = ChunkTestSupport::getBlock(chunk, position[0], position[1], position[2]);
        EXPECT_EQ(ChunkTestSupport::blockHash(current), ChunkTestSupport::blockHash(*stone));
    }

    auto const& control = positions[5];
    auto const& controlBlock = ChunkTestSupport::getBlock(chunk, control[0], control[1], control[2]);
    EXPECT_EQ(ChunkTestSupport::blockHash(controlBlock), airHash);
}

TEST_F(BehaviorEventRollbackWorldTest, MultipleChunksRestoreAllSampledBlocks) {
    auto chunks = rollbackWorldChunks();

    ASSERT_EQ(chunks.size(), 100u);

    auto* air = ChunkTestSupport::findBlock("minecraft:air");
    ASSERT_NE(air, nullptr);

    std::mt19937 rng(0x5EED2026);
    std::vector<RollbackWorldSample> samples;
    samples.reserve(10000);

    for (auto const& [chunkX, chunkZ] : chunks) {
        auto loaded = ChunkTestSupport::loadChunk(0, chunkX, chunkZ);
        ASSERT_TRUE(loaded.has_value()) << loaded.error().message();

        auto selected = this->selectSamples(*loaded, 100, rng);
        ASSERT_EQ(selected.size(), 100u)
            << "not enough sample blocks in chunk (" << chunkX << ", " << chunkZ << ")";

        for (auto const& sample : selected) {
            auto const& target = this->chooseMutation(sample, rng, *air);
            this->recordAndMutate(sample, target);
            samples.push_back(sample);
        }
    }

    ASSERT_EQ(samples.size(), 10000u);

    this->mExecutor->advanceTime(std::chrono::minutes(std::max(this->mConfig.RefreshIntervalInMinutes, 1)));

    auto ids = this->publishedEventIds();
    ASSERT_EQ(ids.size(), samples.size());

    auto summary = BehaviorEventBacktrack::run(
        *this->mPlugin->getBehaviorEventLog(),
        ids,
        this->mPlugin->getLogger()
    );
    ASSERT_TRUE(summary.has_value()) << summary.error().message();

    EXPECT_EQ(summary->events, samples.size());
    EXPECT_EQ(summary->restore.blocks, samples.size());
    EXPECT_EQ(summary->restore.skipped, 0u);
    EXPECT_TRUE(summary->restore.retained.empty());
    EXPECT_GT(summary->restore.packets, 0u);
    EXPECT_EQ(this->verifySamples(samples), 0u);
}

TEST_F(BehaviorEventRollbackWorldTest, SingleChunkRestoresAllSampledBlocks) {
    auto loaded = ChunkTestSupport::loadChunk(0, 0, 0);
    ASSERT_TRUE(loaded.has_value()) << loaded.error().message();

    auto* air = ChunkTestSupport::findBlock("minecraft:air");
    ASSERT_NE(air, nullptr);

    std::mt19937 rng(0xC0FFEE26);
    auto samples = this->selectSamples(*loaded, 3000, rng);
    ASSERT_EQ(samples.size(), 3000u);

    for (auto const& sample : samples) {
        auto const& target = this->chooseMutation(sample, rng, *air);
        this->recordAndMutate(sample, target);
    }

    this->mExecutor->advanceTime(std::chrono::minutes(std::max(this->mConfig.RefreshIntervalInMinutes, 1)));

    auto ids = this->publishedEventIds();
    ASSERT_EQ(ids.size(), samples.size());

    auto summary = BehaviorEventBacktrack::run(
        *this->mPlugin->getBehaviorEventLog(),
        ids,
        this->mPlugin->getLogger()
    );
    ASSERT_TRUE(summary.has_value()) << summary.error().message();

    EXPECT_EQ(summary->events, samples.size());
    EXPECT_EQ(summary->restore.blocks, samples.size());
    EXPECT_EQ(summary->restore.skipped, 0u);
    EXPECT_TRUE(summary->restore.retained.empty());
    EXPECT_GT(summary->restore.packets, 0u);
    EXPECT_EQ(this->verifySamples(samples), 0u);
}

TEST_F(BehaviorEventRollbackWorldTest, BenchmarkMultiChunkRestore) {
    constexpr std::size_t kBlocksPerChunk = 100;
    constexpr int kRounds = 3;

    auto chunks = rollbackWorldChunks();
    ASSERT_EQ(chunks.size(), 100u);

    auto* air = ChunkTestSupport::findBlock("minecraft:air");
    ASSERT_NE(air, nullptr);

    std::mt19937 rng(0xBE2C4001);
    std::vector<RollbackWorldSample> samples;
    samples.reserve(chunks.size() * kBlocksPerChunk);

    for (auto const& [chunkX, chunkZ] : chunks) {
        auto loaded = ChunkTestSupport::loadChunk(0, chunkX, chunkZ);
        ASSERT_TRUE(loaded.has_value()) << loaded.error().message();

        auto selected = this->selectSamples(*loaded, kBlocksPerChunk, rng);
        ASSERT_EQ(selected.size(), kBlocksPerChunk);

        samples.insert(samples.end(), selected.begin(), selected.end());
    }

    std::vector<BacktrackMeasurement> measurements;
    measurements.reserve(kRounds);

    for (int round = 0; round < kRounds; ++round) {
        std::mt19937 mutationRng(0xBE2C4100 + round);

        for (auto const& sample : samples) {
            auto const& target = this->chooseMutation(sample, mutationRng, *air);
            this->recordAndMutate(sample, target);
        }

        this->mExecutor->advanceTime(std::chrono::minutes(std::max(this->mConfig.RefreshIntervalInMinutes, 1)));

        auto ids = this->publishedEventIds();
        ASSERT_EQ(ids.size(), samples.size());

        auto measured = this->measureBacktrack(ids);
        ASSERT_TRUE(measured.has_value()) << measured.error().message();

        auto const& summary = measured->summary;
        EXPECT_EQ(summary.events, samples.size());
        EXPECT_EQ(summary.restore.blocks, samples.size());
        EXPECT_EQ(summary.restore.skipped, 0u);
        EXPECT_TRUE(summary.restore.retained.empty());
        EXPECT_GT(summary.restore.packets, 0u);
        EXPECT_EQ(this->verifySamples(samples), 0u);

        measurements.emplace_back(*measured);
    }

    this->reportBenchmark("multi_chunk_100x100", std::move(measurements));
}

TEST_F(BehaviorEventRollbackWorldTest, BenchmarkSingleChunkRestore) {
    constexpr std::size_t kBlocks = 3000;
    constexpr int kRounds = 5;

    auto loaded = ChunkTestSupport::loadChunk(0, 0, 0);
    ASSERT_TRUE(loaded.has_value()) << loaded.error().message();

    auto* air = ChunkTestSupport::findBlock("minecraft:air");
    ASSERT_NE(air, nullptr);

    std::mt19937 rng(0xBE2C4002);
    auto samples = this->selectSamples(*loaded, kBlocks, rng);
    ASSERT_EQ(samples.size(), kBlocks);

    std::vector<BacktrackMeasurement> measurements;
    measurements.reserve(kRounds);

    for (int round = 0; round < kRounds; ++round) {
        std::mt19937 mutationRng(0xBE2C4200 + round);

        for (auto const& sample : samples) {
            auto const& target = this->chooseMutation(sample, mutationRng, *air);
            this->recordAndMutate(sample, target);
        }

        this->mExecutor->advanceTime(std::chrono::minutes(std::max(this->mConfig.RefreshIntervalInMinutes, 1)));

        auto ids = this->publishedEventIds();
        ASSERT_EQ(ids.size(), samples.size());

        auto measured = this->measureBacktrack(ids);
        ASSERT_TRUE(measured.has_value()) << measured.error().message();

        auto const& summary = measured->summary;
        EXPECT_EQ(summary.events, samples.size());
        EXPECT_EQ(summary.restore.blocks, samples.size());
        EXPECT_EQ(summary.restore.skipped, 0u);
        EXPECT_TRUE(summary.restore.retained.empty());
        EXPECT_GT(summary.restore.packets, 0u);
        EXPECT_EQ(this->verifySamples(samples), 0u);

        measurements.emplace_back(*measured);
    }

    this->reportBenchmark("single_chunk_3000", std::move(measurements));
}
