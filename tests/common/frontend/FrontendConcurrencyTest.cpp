#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <latch>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "common/TestSupport.h"

#include "LOICollectionA/frontend/ComponentExpander.h"
#include "LOICollectionA/frontend/DiagnosticEngine.h"
#include "LOICollectionA/frontend/Lexer.h"
#include "LOICollectionA/frontend/Parser.h"
#include "LOICollectionA/frontend/SemanticAnalyzer.h"

#include "LOICollectionA/frontend/ir/ChunkCache.h"
#include "LOICollectionA/frontend/ir/Compiler.h"
#include "LOICollectionA/frontend/ir/CycleCollector.h"
#include "LOICollectionA/frontend/ir/Lir.h"
#include "LOICollectionA/frontend/ir/Optimizer.h"
#include "LOICollectionA/frontend/ir/VM.h"
#include "LOICollectionA/frontend/runtime/ScriptHeap.h"
#include "LOICollectionA/frontend/runtime/ScriptVMRegistry.h"
#include "LOICollectionA/frontend/storage/ScriptStorage.h"

using namespace LOICollection::frontend;

namespace frontend_concurrency_test {
    std::string expectedSumProgram(int n) {
        return "func compute(n: int) -> int {\n"
               "    let s = 0;\n"
               "    let i = 0;\n"
               "    while (i < n) [\n"
               "        s = s + i;\n"
               "        i = i + 1;\n"
               "    ]\n"
               "    return s;\n"
               "}\n"
               "compute("
             + std::to_string(n) + ")\n";
    }

    std::string classUsageProgram(int n) {
        return "class Box {\n"
               "public:\n"
               "    v = 0;\n"
               "    Box(v0: int) { this.v = v0; }\n"
               "    func bump(k: int) -> int { this.v = this.v + k; return this.v; }\n"
               "}\n"
               "func run(n: int) -> int {\n"
               "    let box = new Box(0);\n"
               "    let i = 0;\n"
               "    let total = 0;\n"
               "    while (i < n) [\n"
               "        let a = [i, i + 1];\n"
               "        total = total + box.bump(1) + a.length();\n"
               "        i = i + 1;\n"
               "    ]\n"
               "    return total;\n"
               "}\n"
               "run("
             + std::to_string(n) + ")\n";
    }

    std::string execute(const std::string& source) {
        DiagnosticEngine diagnostics;

        Lexer  lexer(source, diagnostics);
        Parser parser(lexer, diagnostics);
        auto   ast = parser.parse();
        if (diagnostics.hasErrors() || !ast || ast->getType() != ASTNode::Type::Program)
            return "COMPILE ERROR: " + diagnostics.getErrorMessage();

        if (!ComponentExpander::expand(static_cast<ProgramNode&>(*ast), diagnostics) || diagnostics.hasErrors())
            return "COMPILE ERROR: " + diagnostics.getErrorMessage();

        SemanticAnalyzer analyzer(diagnostics);
        analyzer.analyze(static_cast<ProgramNode&>(*ast));
        if (diagnostics.hasErrors())
            return "COMPILE ERROR: " + diagnostics.getErrorMessage();

        auto chunk = std::make_shared<ir::Chunk>(ir::Compiler(diagnostics).compile(*ast));
        if (diagnostics.hasErrors())
            return "COMPILE ERROR: " + diagnostics.getErrorMessage();

        ir::Optimizer optimizer;
        optimizer.optimize(*chunk);

        ir::VM vm(diagnostics);
        auto   result = vm.run(chunk, {});
        if (diagnostics.hasErrors())
            return "RUNTIME ERROR: " + diagnostics.getErrorMessage();

        return ir::VM::valueToString(result);
    }
}

TEST(ScriptVMRegistryConcurrencyTest, ConcurrentLookupCreatesOneInstancePerOwner) {
    auto& registry = runtime::ScriptVMRegistry::getInstance();
    registry.releaseAll();

    constexpr std::size_t           kThreads = 8;
    std::vector<runtime::ScriptVM*> seen(kThreads, nullptr);
    std::atomic<int>                failures = 0;

    test_support::runConcurrently(kThreads, [&](std::size_t thread) {
        for (int i = 0; i < 100; ++i) {
            auto vm = registry.tryGetOrCreate("conc.vm", "owner");
            if (!vm) {
                failures.fetch_add(1, std::memory_order_relaxed);
                return;
            }

            seen[thread] = vm.get();
        }
    });

    EXPECT_EQ(failures.load(), 0);

    for (std::size_t thread = 1; thread < kThreads; ++thread)
        EXPECT_EQ(seen[thread], seen[0]);

    auto retained = registry.tryGetOrCreate("conc.vm", "owner");
    ASSERT_NE(retained, nullptr);
    EXPECT_EQ(retained.get(), seen[0]);

    registry.release("conc.vm", "owner");

    auto recreated = registry.tryGetOrCreate("conc.vm", "owner");
    ASSERT_NE(recreated, nullptr);
    EXPECT_NE(recreated.get(), retained.get());

    registry.releaseAll();
}

TEST(ScriptVMRegistryConcurrencyTest, ConcurrentReleaseAndLookupStayConsistent) {
    auto& registry = runtime::ScriptVMRegistry::getInstance();
    registry.releaseAll();

    std::atomic<int> failures = 0;

    test_support::runConcurrently(8, [&](std::size_t thread) {
        const std::string scriptId = "conc.script." + std::to_string(thread % 3);
        const std::string ownerId  = "conc.owner." + std::to_string(thread % 4);

        for (int i = 0; i < 400; ++i) {
            if (thread == 5) {
                registry.releaseOwner("conc.owner." + std::to_string(i % 4));
                continue;
            }

            if (thread == 6) {
                registry.releaseScript("conc.script." + std::to_string(i % 3));
                continue;
            }

            if (thread == 7) {
                if (i % 16 == 0)
                    registry.releaseAll();
                continue;
            }

            auto vm = registry.tryGetOrCreate(scriptId, ownerId);
            if (!vm || vm->scriptId() != scriptId || vm->ownerId() != ownerId) {
                failures.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            if (i % 7 == 0)
                registry.release(scriptId, ownerId);
        }
    });

    EXPECT_EQ(failures.load(), 0);

    registry.releaseAll();
}

TEST(ScriptHeapRegistryConcurrencyTest, ConcurrentLookupSharesOneHeapPerScript) {
    auto& registry = runtime::ScriptHeapRegistry::getInstance();
    registry.releaseAll();

    constexpr std::size_t                            kThreads = 8;
    std::vector<std::shared_ptr<ir::CycleCollector>> seen(kThreads);
    std::atomic<int>                                 failures = 0;

    test_support::runConcurrently(kThreads, [&](std::size_t thread) {
        for (int i = 0; i < 100; ++i) {
            auto heap = registry.forScript("conc.heap");
            if (!heap) {
                failures.fetch_add(1, std::memory_order_relaxed);
                return;
            }

            seen[thread] = std::move(heap);
        }
    });

    EXPECT_EQ(failures.load(), 0);

    for (std::size_t thread = 1; thread < kThreads; ++thread)
        EXPECT_EQ(seen[thread], seen[0]);

    test_support::runConcurrently(8, [&](std::size_t thread) {
        for (int i = 0; i < 200; ++i) {
            if (thread == 6) {
                registry.release("conc.heap." + std::to_string(i % 8));
                continue;
            }

            if (thread == 7) {
                if (i % 25 == 0)
                    registry.releaseAll();
                continue;
            }

            if (!registry.forScript("conc.heap." + std::to_string(thread)))
                failures.fetch_add(1, std::memory_order_relaxed);
        }
    });

    EXPECT_EQ(failures.load(), 0);

    registry.releaseAll();
}

TEST(ScriptHeapRegistryConcurrencyTest, SharedHeapTracksFromMultipleThreads) {
    auto& registry = runtime::ScriptHeapRegistry::getInstance();
    registry.releaseAll();

    auto heap = registry.forScript("conc.track");
    ASSERT_NE(heap, nullptr);

    constexpr std::size_t kThreads        = 4;
    constexpr int         kPairsPerThread = 100;

    test_support::runConcurrently(kThreads, [&](std::size_t) {
        for (int i = 0; i < kPairsPerThread; ++i) {
            auto first  = std::make_shared<Object>();
            auto second = std::make_shared<Object>();

            first->addField("next", second);
            second->addField("next", first);

            heap->track(first);
            heap->track(second);
        }
    });

    heap->noteReferenceStore();

    EXPECT_EQ(heap->tracked(), kThreads * kPairsPerThread * 2);
    EXPECT_EQ(heap->collect(), kThreads * kPairsPerThread * 2);
    EXPECT_EQ(heap->tracked(), 0u);

    registry.releaseAll();
}

TEST(ChunkCacheRegistryConcurrencyTest, ConcurrentLookupAndReleaseStaySafe) {
    auto& registry = ir::ChunkCacheRegistry::getInstance();
    registry.releaseAll();

    constexpr std::size_t                        kThreads = 8;
    auto                                         shared   = std::make_shared<ir::Chunk>();
    std::vector<std::shared_ptr<ir::ChunkCache>> seen(kThreads);
    std::atomic<int>                             failures = 0;

    test_support::runConcurrently(kThreads, [&](std::size_t thread) {
        for (int i = 0; i < 100; ++i) {
            auto cache = registry.forChunk(shared.get());
            if (!cache) {
                failures.fetch_add(1, std::memory_order_relaxed);
                return;
            }

            seen[thread] = std::move(cache);
        }
    });

    EXPECT_EQ(failures.load(), 0);

    for (std::size_t thread = 1; thread < kThreads; ++thread)
        EXPECT_EQ(seen[thread], seen[0]);

    test_support::runConcurrently(kThreads, [&](std::size_t thread) {
        for (int i = 0; i < 100; ++i) {
            auto chunk = std::make_shared<ir::Chunk>();
            auto cache = registry.forChunk(chunk.get());
            if (!cache) {
                failures.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            if (thread == 5 && i % 4 == 0)
                registry.release(chunk.get());
            if (thread == 6 && i % 16 == 0)
                registry.releaseAll();
        }
    });

    EXPECT_EQ(failures.load(), 0);

    registry.releaseAll();
}

TEST(ScriptStorageConcurrencyTest, ConcurrentReadsWritesAndReloadsStayValid) {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "loicollectiona-concurrency-script-storage";
    std::filesystem::remove_all(root);

    {
        storage::ScriptStorage storage(root);
        std::atomic<int>       failures = 0;

        test_support::runConcurrently(8, [&](std::size_t thread) {
            const std::string scriptId = "script" + std::to_string(thread % 4);
            const std::string playerId = "player" + std::to_string(thread % 3);

            for (int i = 0; i < 40; ++i) {
                const std::string key = "key" + std::to_string(thread) + "_" + std::to_string(i % 4);

                if (thread % 2 == 0) {
                    if (!storage.set(scriptId, key, static_cast<int>(i)).has_value())
                        failures.fetch_add(1, std::memory_order_relaxed);
                    if (!storage.playerSet(playerId, scriptId, key, static_cast<int>(i)).has_value())
                        failures.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }

                auto value = storage.get(scriptId, "key0_" + std::to_string(i % 4));
                if (value && !std::holds_alternative<int>(*value) && !std::holds_alternative<std::monostate>(*value))
                    failures.fetch_add(1, std::memory_order_relaxed);

                auto present = storage.has(scriptId, key);
                if (!present)
                    failures.fetch_add(1, std::memory_order_relaxed);

                auto keys = storage.keys(scriptId);
                if (!keys)
                    failures.fetch_add(1, std::memory_order_relaxed);

                auto playerValue = storage.playerGet(playerId, scriptId, key);
                if (!playerValue)
                    failures.fetch_add(1, std::memory_order_relaxed);

                if (i % 10 == 0 && !storage.remove(scriptId, key).has_value())
                    failures.fetch_add(1, std::memory_order_relaxed);
            }
        });

        EXPECT_EQ(failures.load(), 0);

        for (std::size_t thread = 0; thread < 8; thread += 2) {
            const std::string scriptId = "script" + std::to_string(thread % 4);
            const std::string playerId = "player" + std::to_string(thread % 3);

            for (int i = 0; i < 4; ++i) {
                const std::string key   = "key" + std::to_string(thread) + "_" + std::to_string(i);
                auto              value = storage.get(scriptId, key);
                ASSERT_TRUE(value.has_value());
                EXPECT_TRUE(std::holds_alternative<int>(*value));

                auto playerValue = storage.playerGet(playerId, scriptId, key);
                ASSERT_TRUE(playerValue.has_value());
                EXPECT_TRUE(std::holds_alternative<int>(*playerValue));
            }
        }
    }

    {
        storage::ScriptStorage reloaded(root);

        for (std::size_t thread = 0; thread < 8; thread += 2) {
            const std::string scriptId = "script" + std::to_string(thread % 4);
            const std::string playerId = "player" + std::to_string(thread % 3);

            for (int i = 0; i < 4; ++i) {
                const std::string key = "key" + std::to_string(thread) + "_" + std::to_string(i);

                auto value = reloaded.get(scriptId, key);
                ASSERT_TRUE(value.has_value());
                EXPECT_TRUE(std::holds_alternative<int>(*value));

                auto playerValue = reloaded.playerGet(playerId, scriptId, key);
                ASSERT_TRUE(playerValue.has_value());
                EXPECT_TRUE(std::holds_alternative<int>(*playerValue));
            }
        }
    }

    std::filesystem::remove_all(root);
}

TEST(FrontendConcurrencyTest, ParallelPipelinesStayIsolated) {
    constexpr std::size_t kThreads = 6;
    constexpr int         kRounds  = 15;

    std::atomic<int> failures = 0;

    test_support::runConcurrently(kThreads, [&](std::size_t thread) {
        for (int round = 0; round < kRounds; ++round) {
            const int n        = static_cast<int>(thread) + 10 + (round % 3);
            const int expected = n * (n - 1) / 2;

            const std::string actual = frontend_concurrency_test::execute(frontend_concurrency_test::expectedSumProgram(n));

            if (actual != std::to_string(expected))
                failures.fetch_add(1, std::memory_order_relaxed);
        }
    });

    EXPECT_EQ(failures.load(), 0);
}

TEST(FrontendConcurrencyTest, ParallelNativeCallbackUsageStaysConsistent) {
    constexpr std::size_t kThreads = 6;
    constexpr int         kRounds  = 10;

    std::atomic<int> failures = 0;

    test_support::runConcurrently(kThreads, [&](std::size_t thread) {
        for (int round = 0; round < kRounds; ++round) {
            const int n        = 8 + static_cast<int>(thread) + round;
            const int expected = n * (n + 1) / 2 + 2 * n;

            const std::string actual = frontend_concurrency_test::execute(frontend_concurrency_test::classUsageProgram(n));

            if (actual != std::to_string(expected))
                failures.fetch_add(1, std::memory_order_relaxed);
        }
    });

    EXPECT_EQ(failures.load(), 0);
}
