#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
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

#include "LOICollectionA/frontend/ir/ChunkSerializer.h"
#include "LOICollectionA/frontend/ir/Compiler.h"
#include "LOICollectionA/frontend/ir/CycleCollector.h"
#include "LOICollectionA/frontend/ir/Lir.h"
#include "LOICollectionA/frontend/ir/Optimizer.h"
#include "LOICollectionA/frontend/ir/VM.h"
#include "LOICollectionA/frontend/sandbox/SandboxBudget.h"
#include "LOICollectionA/frontend/storage/ScriptStorage.h"

using namespace LOICollection::frontend;

namespace frontend_benchmark_test {
    std::shared_ptr<ir::Chunk> compileProgram(const std::string& source, bool optimize = true) {
        DiagnosticEngine diagnostics;

        Lexer  lexer(source, diagnostics);
        Parser parser(lexer, diagnostics);

        auto ast = parser.parse();
        if (diagnostics.hasErrors() || !ast || ast->getType() != ASTNode::Type::Program)
            return nullptr;

        if (!ComponentExpander::expand(static_cast<ProgramNode&>(*ast), diagnostics) || diagnostics.hasErrors())
            return nullptr;

        SemanticAnalyzer analyzer(diagnostics);
        analyzer.analyze(static_cast<ProgramNode&>(*ast));
        if (diagnostics.hasErrors())
            return nullptr;

        auto chunk = std::make_shared<ir::Chunk>(ir::Compiler(diagnostics).compile(*ast));
        if (diagnostics.hasErrors())
            return nullptr;

        if (optimize) {
            ir::Optimizer optimizer;
            optimizer.optimize(*chunk);
        }

        return chunk;
    }

    sandbox::SandboxBudget largeBudget() {
        sandbox::SandboxBudget budget;
        budget.maxInstructions  = 100'000'000;
        budget.maxWallTime      = std::chrono::milliseconds(30'000);
        budget.maxFrames        = 100'000;
        budget.maxObjectCount   = 1'000'000;
        budget.maxArrayElements = 1'000'000;
        budget.maxStringBytes   = 16 << 20;
        budget.maxTotalBytes    = 256 << 20;
        return budget;
    }

    std::string runChunk(const std::shared_ptr<ir::Chunk>& chunk) {
        DiagnosticEngine diagnostics;
        ir::VM           vm(diagnostics);
        vm.setBudget(largeBudget());

        auto result = vm.run(chunk, {});
        if (diagnostics.hasErrors())
            return "ERROR: " + diagnostics.getErrorMessage();

        return ir::VM::valueToString(result);
    }

    std::string generatedProgram(int functionCount) {
        std::string source;
        source.reserve(static_cast<std::size_t>(functionCount) * 140 + 128);

        for (int i = 0; i < functionCount; ++i) {
            const std::string index = std::to_string(i);

            source += "func bench" + index + "(a: int, b: int) -> int {\n";
            source += "    let s = a * " + std::to_string(i % 7 + 2) + " + b;\n";
            source += "    let i = 0;\n";
            source += "    while (i < 3) [\n";
            source += "        s = s + i * 2 + " + index + ";\n";
            source += "        i = i + 1;\n";
            source += "    ]\n";
            source += "    return s;\n";
            source += "}\n";
        }

        source += "bench" + std::to_string(functionCount - 1) + "(1, 2)\n";
        return source;
    }

    const std::string& arithmeticLoopSource() {
        static const std::string source = R"(
            let limit = 2000;
            func work(n: int) -> int {
                let s = 0;
                let i = 0;
                while (i < n) [
                    s = s + i * 3 + i % 7 - i % 3 + i % 11;
                    i = i + 1;
                ]
                return s;
            }
            work(limit)
        )";

        return source;
    }

    const std::string& objectMethodSource() {
        static const std::string source = R"(
            class Counter {
            public:
                v = 0;
                Counter(v0: int) { this.v = v0; }
                func add(k: int) -> int { this.v = this.v + k; return this.v; }
                func get() -> int { return this.v; }
            }
            let limit = 400;
            func run(n: int) -> int {
                let c = new Counter(1);
                let i = 0;
                let s = 0;
                while (i < n) [
                    s = s + c.add(2) + c.get();
                    i = i + 1;
                ]
                return s;
            }
            run(limit)
        )";

        return source;
    }

    const std::string& arrayChurnSource() {
        static const std::string source = R"(
            let limit = 300;
            func churn(n: int) -> int {
                let total = 0;
                let i = 0;
                while (i < n) [
                    let a = [i, i + 1, i + 2];
                    a[1] = a[0] + a[2];
                    let s = "v" + a[1];
                    total = total + a[1] + s.length();
                    i = i + 1;
                ]
                return total;
            }
            churn(limit)
        )";

        return source;
    }

    const std::string& recursionSource() {
        static const std::string source = R"(
            let seed = 18;
            func fib(n: int) -> int {
                if (n < 2) [ return n; ]
                return fib(n - 1) + fib(n - 2);
            }
            fib(seed)
        )";

        return source;
    }

    const std::string& serializationSource() {
        static const std::string source = R"(
            class Point {
            public:
                x = 0;
                y = 0;
                Point(x0: int, y0: int) { this.x = x0; this.y = y0; }
                func sum() -> int { return this.x + this.y; }
            }
            let seed = 3;
            func build(n: int) -> int {
                let p = new Point(seed, seed + 1);
                let total = 0;
                let i = 0;
                while (i < n) [
                    total = total + p.sum() + i;
                    i = i + 1;
                ]
                return total;
            }
            build(12)
        )";

        return source;
    }
}

TEST(LexerBenchmarkTest, LexGeneratedProgram) {
    const std::string source = frontend_benchmark_test::generatedProgram(200);

    std::size_t tokens = 0;

    test_support::benchmark("Lexer.lexProgram", 20, [&](std::size_t) {
        DiagnosticEngine diagnostics;
        Lexer            lexer(source, diagnostics);

        for (;;) {
            auto token = lexer.getNextToken();
            ++tokens;
            if (token.type == TokenType::TOKEN_EOF)
                break;
        }
    });

    EXPECT_GT(tokens, 20'000u);
}

TEST(ParserBenchmarkTest, ParseGeneratedProgram) {
    const std::string source = frontend_benchmark_test::generatedProgram(120);

    std::size_t parsed = 0;

    test_support::benchmark("Parser.parseProgram", 10, [&](std::size_t) {
        DiagnosticEngine diagnostics;
        Lexer            lexer(source, diagnostics);
        Parser           parser(lexer, diagnostics);

        auto ast = parser.parse();
        if (!diagnostics.hasErrors() && ast)
            ++parsed;
    });

    EXPECT_EQ(parsed, 10u);
}

TEST(FrontendCompileBenchmarkTest, CompileGeneratedProgram) {
    const std::string source = frontend_benchmark_test::generatedProgram(100);

    std::size_t compiled = 0;

    test_support::benchmark("Frontend.compileProgram", 10, [&](std::size_t) {
        auto chunk = frontend_benchmark_test::compileProgram(source, false);
        if (chunk)
            ++compiled;
    });

    EXPECT_EQ(compiled, 10u);
}

TEST(OptimizerBenchmarkTest, OptimizeGeneratedProgram) {
    const std::string source = frontend_benchmark_test::generatedProgram(100);

    std::vector<std::shared_ptr<ir::Chunk>> chunks;
    chunks.reserve(10);

    for (int i = 0; i < 10; ++i) {
        auto chunk = frontend_benchmark_test::compileProgram(source, false);
        ASSERT_NE(chunk, nullptr);
        chunks.push_back(std::move(chunk));
    }

    test_support::benchmark("Optimizer.optimizeProgram", chunks.size(), [&](std::size_t i) {
        ir::Optimizer optimizer;
        optimizer.optimize(*chunks[i]);
    });

    DiagnosticEngine diagnostics;
    ir::VM           vm(diagnostics);
    vm.setBudget(frontend_benchmark_test::largeBudget());

    auto result = vm.run(chunks.back(), {});
    EXPECT_FALSE(diagnostics.hasErrors());
    EXPECT_EQ(ir::VM::valueToString(result), "308");
}

TEST(VMBenchmarkTest, ArithmeticLoop) {
    auto chunk = frontend_benchmark_test::compileProgram(frontend_benchmark_test::arithmeticLoopSource());
    ASSERT_NE(chunk, nullptr);

    const std::string expected = frontend_benchmark_test::runChunk(chunk);
    ASSERT_FALSE(expected.rfind("ERROR", 0) == 0) << expected;

    DiagnosticEngine diagnostics;
    ir::VM           vm(diagnostics);
    vm.setBudget(frontend_benchmark_test::largeBudget());

    std::size_t failures = 0;

    test_support::benchmark("VM.arithmeticLoop", 100, [&](std::size_t) {
        auto result = vm.run(chunk, {});
        if (diagnostics.hasErrors() || ir::VM::valueToString(result) != expected)
            ++failures;
    });

    EXPECT_EQ(failures, 0u);
}

TEST(VMBenchmarkTest, ObjectMethodCalls) {
    auto chunk = frontend_benchmark_test::compileProgram(frontend_benchmark_test::objectMethodSource());
    ASSERT_NE(chunk, nullptr);

    const std::string expected = frontend_benchmark_test::runChunk(chunk);
    ASSERT_FALSE(expected.rfind("ERROR", 0) == 0) << expected;

    DiagnosticEngine diagnostics;
    ir::VM           vm(diagnostics);
    vm.setBudget(frontend_benchmark_test::largeBudget());

    std::size_t failures = 0;

    test_support::benchmark("VM.objectMethodCalls", 50, [&](std::size_t) {
        auto result = vm.run(chunk, {});
        if (diagnostics.hasErrors() || ir::VM::valueToString(result) != expected)
            ++failures;
    });

    EXPECT_EQ(failures, 0u);
}

TEST(VMBenchmarkTest, ArrayAndStringChurn) {
    auto chunk = frontend_benchmark_test::compileProgram(frontend_benchmark_test::arrayChurnSource());
    ASSERT_NE(chunk, nullptr);

    const std::string expected = frontend_benchmark_test::runChunk(chunk);
    ASSERT_FALSE(expected.rfind("ERROR", 0) == 0) << expected;

    DiagnosticEngine diagnostics;
    ir::VM           vm(diagnostics);
    vm.setBudget(frontend_benchmark_test::largeBudget());

    std::size_t failures = 0;

    test_support::benchmark("VM.arrayAndStringChurn", 30, [&](std::size_t) {
        auto result = vm.run(chunk, {});
        if (diagnostics.hasErrors() || ir::VM::valueToString(result) != expected)
            ++failures;
    });

    EXPECT_EQ(failures, 0u);
}

TEST(VMBenchmarkTest, RecursiveCalls) {
    auto chunk = frontend_benchmark_test::compileProgram(frontend_benchmark_test::recursionSource());
    ASSERT_NE(chunk, nullptr);

    const std::string expected = frontend_benchmark_test::runChunk(chunk);
    ASSERT_EQ(expected, "2584");

    DiagnosticEngine diagnostics;
    ir::VM           vm(diagnostics);
    vm.setBudget(frontend_benchmark_test::largeBudget());

    std::size_t failures = 0;

    test_support::benchmark("VM.recursiveCalls", 30, [&](std::size_t) {
        auto result = vm.run(chunk, {});
        if (diagnostics.hasErrors() || ir::VM::valueToString(result) != expected)
            ++failures;
    });

    EXPECT_EQ(failures, 0u);
}

TEST(ChunkSerializerBenchmarkTest, SerializeAndDeserialize) {
    auto chunk = frontend_benchmark_test::compileProgram(frontend_benchmark_test::serializationSource());
    ASSERT_NE(chunk, nullptr);

    ir::ChunkSerializer::Header header;
    header.scriptId       = "benchmark.script";
    header.abiFingerprint = std::string(32, 'A');

    auto blob = ir::ChunkSerializer::serialize(*chunk, header);
    ASSERT_TRUE(blob.has_value());

    std::size_t failures = 0;

    test_support::benchmark("ChunkSerializer.serialize", 200, [&](std::size_t) {
        if (!ir::ChunkSerializer::serialize(*chunk, header).has_value())
            ++failures;
    });

    test_support::benchmark("ChunkSerializer.deserialize", 200, [&](std::size_t) {
        auto restored = ir::ChunkSerializer::deserialize(*blob, header);
        if (!restored.has_value())
            ++failures;
    });

    EXPECT_EQ(failures, 0u);

    auto restored = ir::ChunkSerializer::deserialize(*blob, header);
    ASSERT_TRUE(restored.has_value());

    auto restoredChunk = std::make_shared<ir::Chunk>(std::move(*restored));
    EXPECT_EQ(frontend_benchmark_test::runChunk(restoredChunk), frontend_benchmark_test::runChunk(chunk));
}

TEST(CycleCollectorBenchmarkTest, CollectCyclicGraphs) {
    constexpr std::size_t kCollectors = 40;
    constexpr std::size_t kPairs      = 64;

    std::vector<std::unique_ptr<ir::CycleCollector>> collectors;
    collectors.reserve(kCollectors);

    for (std::size_t c = 0; c < kCollectors; ++c) {
        auto collector = std::make_unique<ir::CycleCollector>();

        for (std::size_t i = 0; i < kPairs; ++i) {
            auto first  = std::make_shared<Object>();
            auto second = std::make_shared<Object>();

            first->addField("next", second);
            second->addField("next", first);

            collector->track(first);
            collector->track(second);
        }

        collector->noteReferenceStore();
        collectors.push_back(std::move(collector));
    }

    std::size_t reclaimed = 0;

    test_support::benchmark("CycleCollector.collectPairs", kCollectors, [&](std::size_t i) { reclaimed += collectors[i]->collect(); });

    EXPECT_EQ(reclaimed, kCollectors * kPairs * 2);
}

TEST(ScriptStorageBenchmarkTest, GetSetAndHas) {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "loicollectiona-benchmark-script-storage";
    std::filesystem::remove_all(root);

    {
        storage::ScriptStorage storage(root);

        std::vector<std::string> keys;
        keys.reserve(64);

        for (int i = 0; i < 64; ++i) {
            auto key = "key" + std::to_string(i);
            ASSERT_TRUE(storage.set("bench", key, i).has_value());
            keys.push_back(std::move(key));
        }

        std::size_t failures = 0;

        test_support::benchmark("ScriptStorage.get", 2'000, [&](std::size_t i) {
            auto value = storage.get("bench", keys[i % keys.size()]);
            if (!value || !std::holds_alternative<int>(*value))
                ++failures;
        });

        test_support::benchmark("ScriptStorage.has", 2'000, [&](std::size_t i) {
            auto present = storage.has("bench", keys[i % keys.size()]);
            if (!present || !*present)
                ++failures;
        });

        test_support::benchmark("ScriptStorage.set", 50, [&](std::size_t i) {
            if (!storage.set("bench", "hot", static_cast<int>(i)).has_value())
                ++failures;
        });

        EXPECT_EQ(failures, 0u);
    }

    std::filesystem::remove_all(root);
}
